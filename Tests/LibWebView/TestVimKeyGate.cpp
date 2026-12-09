/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "HeadlessTest.h"
#include "PageServer.h"
#include <AK/LexicalPath.h>
#include <AK/String.h>
#include <AK/Utf16String.h>
#include <LibCore/EventLoop.h>
#include <LibCore/File.h>
#include <LibCore/Timer.h>
#include <LibGfx/SystemTheme.h>
#include <LibTest/TemporaryDirectory.h>
#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <LibWebCommon/Page/InputEvent.h>
#include <LibWebCommon/UIEvents/KeyCode.h>
#include <LibWebCommon/UIEvents/MouseButton.h>
#include <LibWebView/Application.h>
#include <LibWebView/CanonicalTraversable.h>
#include <LibWebView/HeadlessWebView.h>
#include <LibWebView/Utilities.h>
#include <LibWebView/VimController.h>
#include <LibWebView/WebContentPage.h>

// With vim keybindings on, the browser owns every key in normal mode: the page sees no keydown, keyup or input, even
// with a field focused. Only the user enters insert mode, by clicking into a field or pressing i. A page focusing a
// field leaves the mode alone, but blurring it, or a new top-level load, returns to normal mode. And with the setting
// off, or the site turned off, the page gets every key as before, except the release of a key pressed while it was on.

namespace {

// The page titles itself with the events it saw and the field's value after each key event or input, and on focus.
#define VIM_KEY_GATE_PAGE(autofocus) \
    "<!DOCTYPE html>" \
    "<input id=\"field\" " autofocus " style=\"position:fixed;left:0;top:0;width:400px;height:100px\">" \
    "<script>" \
    "const log = [];" \
    "function report() { document.title = log.join(\" \") + \"|\" + field.value; }" \
    "for (const type of [\"keydown\", \"keyup\", \"input\"])" \
    "    addEventListener(type, () => { log.push(type); report(); }, true);" \
    "field.addEventListener(\"focus\", () => { document.title = \"focused\"; });" \
    "function probe(n) { document.title = n + \"|\" + log.join(\" \") + \"|\" + field.value; }" \
    "</script>"

constexpr auto autofocus_page = VIM_KEY_GATE_PAGE("autofocus") ""sv;
constexpr auto plain_page = VIM_KEY_GATE_PAGE("") ""sv;
// The page also reports how far it has scrolled.
#define VIM_KEY_GATE_TALL_PAGE(autofocus) \
    VIM_KEY_GATE_PAGE(autofocus) \
    "<div style=\"height:10000px\"></div>" \
    "<script>function probe_scroll(n) { document.title = n + \"|\" + scrollY; }</script>"

constexpr auto tall_page = VIM_KEY_GATE_TALL_PAGE("") ""sv;
constexpr auto tall_autofocus_page = VIM_KEY_GATE_TALL_PAGE("autofocus") ""sv;

// How far a press of an arrow key scrolls, as EventHandler and the compositor scroll for it.
constexpr i32 arrow_key_scroll_distance = 100;
// A tall page with a tall frame of the same process, which it focuses once loaded. The frame tells the page the key
// events it sees, and the page reports how far the frame has scrolled.
constexpr auto tall_frame_page = VIM_KEY_GATE_PAGE("")
    "<iframe id=\"frame\" style=\"display:block;margin-top:120px;width:400px;height:200px\" srcdoc=\""
    "<div style='height:10000px'></div>"
    "<script>"
    "for (const type of ['keydown', 'keyup', 'input'])"
    "    addEventListener(type, () => parent.note(type), true);"
    "</script>\"></iframe>"
    "<div id=\"scroller\" style=\"margin-top:10px;width:400px;height:100px;overflow:auto\"><div style=\"height:1000px\"></div></div>"
    "<div style=\"height:10000px\"></div>"
    "<script>"
    "function note(type) { log.push(type); report(); }"
    "function probe_scroll(n) { document.title = n + \"|\" + scrollY; }"
    "function probe_frame_scroll(n) { document.title = n + \"|\" + frame.contentWindow.scrollY; }"
    "function probe_scroller_scroll(n) { document.title = n + \"|\" + scroller.scrollTop; }"
    "function pick_scroller() {"
    "    const targets = JSON.parse(internals.vimHintTargets());"
    "    internals.activateVimHintTarget(targets.findIndex(target => target.element === \"div#scroller\"), false);"
    "    document.title = \"scroller picked, frame focused: \" + (document.activeElement === frame);"
    "}"
    "frame.addEventListener(\"load\", () => { frame.focus(); document.title = \"frame focused\"; });"
    "</script>"sv;

// A tall page with a tall frame of another site, so of another process, alone, so its hint is s. The frame tells the
// page how far it has scrolled when asked.
constexpr auto cross_site_frame_page = "<!DOCTYPE html>"
    "<iframe id=\"frame\" style=\"display:block;width:400px;height:200px\"></iframe>"
    "<div style=\"height:10000px\"></div>"
    "<script>"
    "addEventListener(\"message\", event => { document.title = event.data; });"
    "function probe_scroll(n) { document.title = n + \"|\" + scrollY; }"
    "function probe_frame_scroll(n) { frame.contentWindow.postMessage(n, \"*\"); }"
    "function wait_for_frame_focus() {"
    "    if (document.activeElement === frame)"
    "        document.title = \"frame focused\";"
    "    else"
    "        setTimeout(wait_for_frame_focus, 10);"
    "}"
    "frame.addEventListener(\"load\", () => { document.title = \"frame loaded\"; });"
    "frame.src = location.protocol + \"//localhost:\" + location.port + \"/cross-site-tall\";"
    "</script>"sv;

constexpr auto cross_site_tall_page = "<!DOCTYPE html>"
    "<div style=\"height:10000px\"></div>"
    "<script>addEventListener(\"message\", event => parent.postMessage(event.data + \"|\" + scrollY, \"*\"));</script>"sv;

// Two links side by side over a field, so their hints are s, a and d, in that order.
constexpr auto hints_page = "<!DOCTYPE html>"
    "<a id=\"first\" href=\"/plain\" style=\"position:absolute;left:10px;top:10px\">first</a>"
    "<a id=\"second\" href=\"/autofocus\" style=\"position:absolute;left:200px;top:10px\">second</a>"
    "<input id=\"field\" style=\"position:absolute;left:10px;top:200px;width:200px\">"sv;

// A link that opens in a new tab, alone, so its hint is s.
constexpr auto blank_hint_page = "<!DOCTYPE html>"
    "<a href=\"/autofocus\" target=\"_blank\" style=\"position:absolute;left:10px;top:10px\">blank</a>"sv;

// A page that can make itself fullscreen, and reports when it has entered and left fullscreen.
constexpr auto fullscreen_page = VIM_KEY_GATE_PAGE("")
    "<script>"
    "function enter_fullscreen() {"
    "    internals.grantTransientActivation();"
    "    document.documentElement.requestFullscreen().then(() => { document.title = \"fullscreen\"; });"
    "}"
    "document.addEventListener(\"fullscreenchange\", () => {"
    "    if (!document.fullscreenElement)"
    "        document.title = \"left fullscreen\";"
    "});"
    "</script>"sv;

#undef VIM_KEY_GATE_TALL_PAGE
#undef VIM_KEY_GATE_PAGE

void spin_until(StringView what, Function<bool()> condition)
{
    auto deadline = Core::Timer::create_single_shot(AK::Duration::from_seconds(30), [] { });
    deadline->start();
    Core::EventLoop::current().spin_until([&] { return condition() || !deadline->is_active(); });
    if (!condition()) {
        warnln("FAIL: {} did not happen within 30 seconds", what);
        VERIFY_NOT_REACHED();
    }
}

// Out of test mode, a page can't synthesize input that the browser takes for the user's own, so only input the view
// delivered, or grants as delivered, opens a link in a new tab.
class UserInputOnlyApplication : public Test::HeadlessApplication {
    WEB_VIEW_APPLICATION(UserInputOnlyApplication)

public:
    explicit UserInputOnlyApplication(Optional<ByteString> ladybird_binary_path)
        : Test::HeadlessApplication(move(ladybird_binary_path))
    {
    }

    virtual void create_platform_options(WebView::BrowserOptions& browser_options, WebView::RequestServerOptions&, WebView::WebContentOptions& web_content_options) override
    {
        browser_options.headless_mode = WebView::HeadlessMode::Test;
        browser_options.disable_sql_database = WebView::DisableSQLDatabase::Yes;
        web_content_options.is_test_mode = WebView::IsTestMode::No;
    }
};

class TestFixture {
public:
    enum class Vim : u8 {
        Off,
        On,
    };

    enum class Input : u8 {
        MaySynthesize,
        UserOnly,
    };

    TestFixture(StringView name, Vim vim, Input input = Input::MaySynthesize)
        : m_environment(name)
        , m_application(create_application(m_environment, input))
        , m_server([](StringView path) { return Test::PageResponse { .body = path == "/autofocus"sv ? autofocus_page : path == "/tall"sv ? tall_page : path == "/tall-autofocus"sv ? tall_autofocus_page : path == "/tall-frame"sv ? tall_frame_page : path == "/hints"sv ? hints_page : path == "/blank-hint"sv ? blank_hint_page : path == "/cross-site-frame"sv ? cross_site_frame_page : path == "/cross-site-tall"sv ? cross_site_tall_page : path == "/fullscreen"sv ? fullscreen_page : plain_page, .hold = path == "/held"sv }; })
    {
        WebView::Application::settings().set_vim_keybindings_enabled(vim == Vim::On);

        auto theme = MUST(Gfx::load_system_theme(LexicalPath::join(WebView::s_ladybird_resource_root, "themes"sv, "Default.ini"sv).string()));
        m_view = WebView::HeadlessWebView::create(move(theme), { 800, 600 });
        m_view->on_title_change = [this](Utf16String const& title) { m_title = title.to_utf8(); };
    }

    WebView::HeadlessWebView& view() { return *m_view; }
    Test::PageServer& server() { return m_server; }

    URL::URL url(StringView path) const { return m_server.url("127.0.0.1"sv, path); }

    void load(StringView path)
    {
        load_url(url(path));
    }

    void load_url(URL::URL const& url)
    {
        IGNORE_USE_IN_ESCAPING_LAMBDA bool loaded = false;
        m_view->on_load_finish = [&](URL::URL const& loaded_url) { loaded |= loaded_url == url; };
        m_view->load_from_browser_ui(url);
        spin_until("the page load"sv, [&] { return loaded; });
        m_view->on_load_finish = nullptr;
    }

    void wait_for_title(StringView expected)
    {
        spin_until(ByteString::formatted("the title '{}'", expected), [&] { return m_title == expected; });
    }

    // The events the page has seen and the field's value, once every input before the probe has reached the page.
    String probe()
    {
        auto n = ++m_probes;
        m_view->run_javascript(MUST(String::formatted("probe({})", n)));
        auto prefix = MUST(String::formatted("{}|", n));
        spin_until("the probe"sv, [&] { return m_title.starts_with_bytes(prefix.bytes_as_string_view()); });
        return MUST(m_title.substring_from_byte_offset(prefix.bytes().size()));
    }

    // How far the page, or what the probe function reports on, has scrolled, once the scroll starts past the given
    // offset and then comes to rest.
    i32 settled_scroll_y(i32 past, StringView probe_function = "probe_scroll"sv)
    {
        auto previous = scroll_y(probe_function);
        for (auto attempt = 0; attempt < 120; ++attempt) {
            pause(AK::Duration::from_milliseconds(250));
            auto current = scroll_y(probe_function);
            if (current > past && current == previous)
                return current;
            previous = current;
        }
        warnln("FAIL: the page did not scroll past {} and come to rest", past);
        VERIFY_NOT_REACHED();
    }

    i32 scroll_y(StringView probe_function = "probe_scroll"sv)
    {
        // NB: A scroll offset is fractional while a smooth scroll runs.
        return static_cast<i32>(probe_with(probe_function).to_number<double>().value());
    }

    // What the probe function reports, once every input before the probe has reached the page.
    String probe_with(StringView probe_function)
    {
        auto n = ++m_probes;
        m_view->run_javascript(MUST(String::formatted("{}({})", probe_function, n)));
        auto prefix = MUST(String::formatted("{}|", n));
        spin_until("the probe"sv, [&] { return m_title.starts_with_bytes(prefix.bytes_as_string_view()); });
        return MUST(m_title.substring_from_byte_offset(prefix.bytes().size()));
    }

private:
    static NonnullOwnPtr<Test::HeadlessApplication> create_application(Test::HeadlessTestEnvironment& environment, Input input)
    {
        if (input == Input::UserOnly)
            return MUST(environment.create_application<UserInputOnlyApplication>());
        return MUST(environment.create_application());
    }

    static void pause(AK::Duration duration)
    {
        IGNORE_USE_IN_ESCAPING_LAMBDA bool elapsed = false;
        auto timer = Core::Timer::create_single_shot(duration, [&] { elapsed = true; });
        timer->start();
        spin_until("the pause"sv, [&] { return elapsed; });
    }

    Test::HeadlessTestEnvironment m_environment;
    NonnullOwnPtr<Test::HeadlessApplication> m_application;
    Test::PageServer m_server;
    OwnPtr<WebView::HeadlessWebView> m_view;
    String m_title;
    u32 m_probes { 0 };
};

void send_key(WebView::ViewImplementation& view, Web::KeyEvent::Type type, Web::UIEvents::KeyCode key, u32 code_point, bool repeat = false, Web::UIEvents::KeyModifier modifiers = Web::UIEvents::KeyModifier::Mod_None)
{
    view.enqueue_input_event(Web::KeyEvent {
        .type = type,
        .key = key,
        .modifiers = modifiers,
        .code_point = code_point,
        .repeat = repeat,
        .should_insert_text = type == Web::KeyEvent::Type::KeyDown && code_point != 0 && modifiers == Web::UIEvents::KeyModifier::Mod_None,
    });
}

void press_key(WebView::ViewImplementation& view, Web::UIEvents::KeyCode key, u32 code_point)
{
    send_key(view, Web::KeyEvent::Type::KeyDown, key, code_point);
    send_key(view, Web::KeyEvent::Type::KeyUp, key, code_point);
}

void press_escape(WebView::ViewImplementation& view)
{
    press_key(view, Web::UIEvents::KeyCode::Key_Escape, 0);
}

void click_at(WebView::ViewImplementation& view, Web::DevicePixelPoint position)
{
    view.enqueue_input_event(Web::MouseEvent {
        .type = Web::MouseEvent::Type::MouseDown,
        .position = position,
        .screen_position = position,
        .button = Web::UIEvents::MouseButton::Primary,
        .buttons = Web::UIEvents::MouseButton::Primary,
        .click_count = 1,
        .browser_data = nullptr,
    });
    view.enqueue_input_event(Web::MouseEvent {
        .type = Web::MouseEvent::Type::MouseUp,
        .position = position,
        .screen_position = position,
        .button = Web::UIEvents::MouseButton::Primary,
        .click_count = 1,
        .browser_data = nullptr,
    });
}

void click_field(WebView::ViewImplementation& view)
{
    click_at(view, { 100, 50 });
}

void wait_for_mode(WebView::ViewImplementation& view, WebView::VimMode mode)
{
    spin_until("the vim mode change"sv, [&] { return view.vim_mode() == mode; });
}

// Records each set of hints the view shows, where no labels hide them.
struct HintRecorder {
    explicit HintRecorder(WebView::ViewImplementation& view)
    {
        view.on_vim_hints_change = [this](Vector<WebView::VimHintLabel> const& labels, String const&) {
            updates.append({});
            for (auto const& label : labels)
                updates.last().append(label.label);
        };
    }

    bool showing() const { return !updates.is_empty() && !updates.last().is_empty(); }

    Vector<Vector<String>> updates;
};

void start_hints(WebView::ViewImplementation& view, HintRecorder& hints, bool open_in_new_tab = false)
{
    if (open_in_new_tab) {
        send_key(view, Web::KeyEvent::Type::KeyDown, Web::UIEvents::KeyCode::Key_F, 'F', false, Web::UIEvents::KeyModifier::Mod_Shift);
        send_key(view, Web::KeyEvent::Type::KeyUp, Web::UIEvents::KeyCode::Key_F, 'F', false, Web::UIEvents::KeyModifier::Mod_Shift);
    } else {
        press_key(view, Web::UIEvents::KeyCode::Key_F, 'f');
    }
    EXPECT(view.vim_mode() == WebView::VimMode::Hint);
    spin_until("the hints"sv, [&] { return hints.showing(); });
    EXPECT_EQ(hints.updates.last(), (Vector<String> { "s"_string, "a"_string, "d"_string }));
}

void type_hint(WebView::ViewImplementation& view, StringView label)
{
    for (auto character : label)
        press_key(view, static_cast<Web::UIEvents::KeyCode>(Web::UIEvents::KeyCode::Key_A + (character - 'a')), character);
}

void expect_probe(TestFixture& fixture, StringView expected)
{
    auto result = fixture.probe();
    if (result != expected) {
        warnln("FAIL: the page reported '{}', expected '{}'", result, expected);
        VERIFY_NOT_REACHED();
    }
}

}

TEST_CASE(autofocus_page_gets_no_keys)
{
    TestFixture fixture { "TestVimKeyGateAutofocus"sv, TestFixture::Vim::On };
    auto& view = fixture.view();
    fixture.load("/autofocus"sv);
    fixture.wait_for_title("focused"sv);
    EXPECT(view.vim_active());
    EXPECT(view.vim_mode() == WebView::VimMode::Normal);

    press_key(view, Web::UIEvents::KeyCode::Key_A, 'a');
    press_key(view, Web::UIEvents::KeyCode::Key_J, 'j');
    send_key(view, Web::KeyEvent::Type::KeyDown, Web::UIEvents::KeyCode::Key_J, 'j');
    send_key(view, Web::KeyEvent::Type::KeyDown, Web::UIEvents::KeyCode::Key_J, 'j', true);
    send_key(view, Web::KeyEvent::Type::KeyUp, Web::UIEvents::KeyCode::Key_J, 'j');
    press_escape(view);

    EXPECT(view.vim_mode() == WebView::VimMode::Normal);
    expect_probe(fixture, "|"sv);
}

TEST_CASE(click_into_input_enters_insert_and_page_gets_keys)
{
    TestFixture fixture { "TestVimKeyGateClick"sv, TestFixture::Vim::On };
    auto& view = fixture.view();
    fixture.load("/plain"sv);

    click_field(view);
    wait_for_mode(view, WebView::VimMode::Insert);

    press_key(view, Web::UIEvents::KeyCode::Key_A, 'a');
    press_key(view, Web::UIEvents::KeyCode::Key_B, 'b');
    fixture.wait_for_title("keydown input keyup keydown input keyup|ab"sv);
}

TEST_CASE(escape_returns_to_normal_and_is_not_delivered)
{
    TestFixture fixture { "TestVimKeyGateEscape"sv, TestFixture::Vim::On };
    auto& view = fixture.view();
    fixture.load("/plain"sv);

    click_field(view);
    wait_for_mode(view, WebView::VimMode::Insert);
    press_key(view, Web::UIEvents::KeyCode::Key_A, 'a');
    fixture.wait_for_title("keydown input keyup|a"sv);

    // The gate decides as the key comes in, so the mode changes at once.
    press_escape(view);
    EXPECT(view.vim_mode() == WebView::VimMode::Normal);

    press_key(view, Web::UIEvents::KeyCode::Key_B, 'b');
    expect_probe(fixture, "keydown input keyup|a"sv);
}

TEST_CASE(keyup_after_i_not_delivered)
{
    TestFixture fixture { "TestVimKeyGateKeyUpAfterI"sv, TestFixture::Vim::On };
    auto& view = fixture.view();
    fixture.load("/autofocus"sv);
    fixture.wait_for_title("focused"sv);

    // The press of i enters insert mode, and its release, which comes in insert mode, still doesn't reach the page.
    send_key(view, Web::KeyEvent::Type::KeyDown, Web::UIEvents::KeyCode::Key_I, 'i');
    EXPECT(view.vim_mode() == WebView::VimMode::Insert);
    send_key(view, Web::KeyEvent::Type::KeyUp, Web::UIEvents::KeyCode::Key_I, 'i');

    press_key(view, Web::UIEvents::KeyCode::Key_A, 'a');
    fixture.wait_for_title("keydown input keyup|a"sv);
}

TEST_CASE(keyup_after_vim_disabled_mid_press_not_delivered)
{
    TestFixture fixture { "TestVimKeyGateDisabledMidPress"sv, TestFixture::Vim::On };
    auto& view = fixture.view();
    fixture.load("/autofocus"sv);
    fixture.wait_for_title("focused"sv);

    // The press of a is kept in normal mode. Its release comes after vim keybindings are off, and is kept too.
    send_key(view, Web::KeyEvent::Type::KeyDown, Web::UIEvents::KeyCode::Key_A, 'a');
    WebView::Application::settings().set_vim_keybindings_enabled(false);
    EXPECT(!view.vim_active());
    send_key(view, Web::KeyEvent::Type::KeyUp, Web::UIEvents::KeyCode::Key_A, 'a');

    press_key(view, Web::UIEvents::KeyCode::Key_B, 'b');
    fixture.wait_for_title("keydown input keyup|b"sv);
}

TEST_CASE(script_blur_returns_to_normal)
{
    TestFixture fixture { "TestVimKeyGateScriptBlur"sv, TestFixture::Vim::On };
    auto& view = fixture.view();
    fixture.load("/plain"sv);

    click_field(view);
    wait_for_mode(view, WebView::VimMode::Insert);

    view.run_javascript("field.blur()"_string);
    wait_for_mode(view, WebView::VimMode::Normal);

    press_key(view, Web::UIEvents::KeyCode::Key_A, 'a');
    expect_probe(fixture, "|"sv);
}

TEST_CASE(script_focus_does_not_enter_insert)
{
    TestFixture fixture { "TestVimKeyGateScriptFocus"sv, TestFixture::Vim::On };
    auto& view = fixture.view();
    fixture.load("/plain"sv);

    view.run_javascript("field.focus()"_string);
    fixture.wait_for_title("focused"sv);
    // WebContent reports focus changes before it handles the probe, so a report of focus by the user would be in.
    expect_probe(fixture, "|"sv);
    EXPECT(view.vim_mode() == WebView::VimMode::Normal);

    press_key(view, Web::UIEvents::KeyCode::Key_A, 'a');
    expect_probe(fixture, "|"sv);
}

TEST_CASE(ime_commit_dropped_in_normal_mode)
{
    TestFixture fixture { "TestVimKeyGateInputMethod"sv, TestFixture::Vim::On };
    auto& view = fixture.view();
    fixture.load("/autofocus"sv);
    fixture.wait_for_title("focused"sv);

    view.set_marked_text_from_input_method("¨"_utf16);
    view.commit_text_from_input_method("¨"_utf16);
    expect_probe(fixture, "|"sv);
}

TEST_CASE(disabled_site_passes_keys)
{
    TestFixture fixture { "TestVimKeyGateDisabledSite"sv, TestFixture::Vim::On };
    MUST(WebView::Application::settings().set_vim_keybindings_enabled_for_site("127.0.0.1"sv, false));
    auto& view = fixture.view();
    fixture.load("/autofocus"sv);
    fixture.wait_for_title("focused"sv);
    EXPECT(!view.vim_active());

    press_key(view, Web::UIEvents::KeyCode::Key_A, 'a');
    fixture.wait_for_title("keydown input keyup|a"sv);
}

TEST_CASE(setting_off_passes_keys)
{
    TestFixture fixture { "TestVimKeyGateSettingOff"sv, TestFixture::Vim::Off };
    auto& view = fixture.view();
    fixture.load("/autofocus"sv);
    fixture.wait_for_title("focused"sv);
    EXPECT(!view.vim_active());

    press_key(view, Web::UIEvents::KeyCode::Key_A, 'a');
    fixture.wait_for_title("keydown input keyup|a"sv);
}

TEST_CASE(other_site_setting_change_keeps_insert)
{
    TestFixture fixture { "TestVimKeyGateOtherSiteSetting"sv, TestFixture::Vim::On };
    auto& view = fixture.view();
    fixture.load("/plain"sv);

    click_field(view);
    wait_for_mode(view, WebView::VimMode::Insert);

    // Vim keybindings stay on for this view, so its mode stays too. Turning them off for its site resets it.
    MUST(WebView::Application::settings().set_vim_keybindings_enabled_for_site("example.com"sv, false));
    EXPECT(view.vim_mode() == WebView::VimMode::Insert);
    MUST(WebView::Application::settings().set_vim_keybindings_enabled_for_site("127.0.0.1"sv, false));
    EXPECT(view.vim_mode() == WebView::VimMode::Normal);
}

TEST_CASE(modified_keys_reach_browser_fallback_in_normal_mode)
{
    TestFixture fixture { "TestVimKeyGateBrowserFallback"sv, TestFixture::Vim::On };
    auto& view = fixture.view();
    fixture.load("/autofocus"sv);
    fixture.wait_for_title("focused"sv);

    Vector<Web::KeyEvent::Type> left_to_browser;
    view.on_finish_handling_key_event = [&](Web::KeyEvent const& event) {
        if (event.key == Web::UIEvents::KeyCode::Key_X)
            left_to_browser.append(event.type);
    };

    // A shortcut such as Ctrl+X goes to the browser at once, without a trip to the page. A plain key doesn't.
    send_key(view, Web::KeyEvent::Type::KeyDown, Web::UIEvents::KeyCode::Key_X, 'x', false, Web::UIEvents::KeyModifier::Mod_Ctrl);
    send_key(view, Web::KeyEvent::Type::KeyUp, Web::UIEvents::KeyCode::Key_X, 'x', false, Web::UIEvents::KeyModifier::Mod_Ctrl);
    press_key(view, Web::UIEvents::KeyCode::Key_X, 'x');
    view.on_finish_handling_key_event = nullptr;

    EXPECT_EQ(left_to_browser.size(), 2u);
    EXPECT(left_to_browser.size() == 2 && left_to_browser[0] == Web::KeyEvent::Type::KeyDown && left_to_browser[1] == Web::KeyEvent::Type::KeyUp);
    EXPECT(view.vim_mode() == WebView::VimMode::Normal);
    expect_probe(fixture, "|"sv);
}

TEST_CASE(escape_while_loading_stops_in_normal_mode)
{
    TestFixture fixture { "TestVimKeyGateEscapeStops"sv, TestFixture::Vim::On };
    auto& view = fixture.view();
    fixture.load("/plain"sv);

    view.load_from_browser_ui(fixture.url("/held"sv));
    spin_until("the held load"sv, [&] { return view.is_loading(); });

    press_escape(view);
    spin_until("the end of the stopped load"sv, [&] { return !view.is_loading(); });
    spin_until("the request's cancellation"sv, [&] { return fixture.server().held_requests_were_cancelled(); });
    EXPECT_EQ(view.url(), fixture.url("/plain"sv));
    expect_probe(fixture, "|"sv);
}

TEST_CASE(navigation_resets_to_normal)
{
    TestFixture fixture { "TestVimKeyGateNavigation"sv, TestFixture::Vim::On };
    auto& view = fixture.view();
    fixture.load("/plain"sv);

    click_field(view);
    wait_for_mode(view, WebView::VimMode::Insert);

    // The page being left reports no blur of its field, yet the new page starts in normal mode.
    fixture.load("/autofocus"sv);
    EXPECT(view.vim_mode() == WebView::VimMode::Normal);
    fixture.wait_for_title("focused"sv);

    press_key(view, Web::UIEvents::KeyCode::Key_A, 'a');
    expect_probe(fixture, "|"sv);
}

TEST_CASE(j_scrolls_page_and_page_sees_no_key)
{
    TestFixture fixture { "TestVimKeyGateScroll"sv, TestFixture::Vim::On };
    auto& view = fixture.view();
    fixture.load("/tall"sv);

    // NB: A single press scrolls once, whether the compositor or WebContent scrolls for it.
    press_key(view, Web::UIEvents::KeyCode::Key_J, 'j');
    EXPECT_EQ(fixture.settled_scroll_y(0), arrow_key_scroll_distance);
    EXPECT(view.vim_mode() == WebView::VimMode::Normal);
    expect_probe(fixture, "|"sv);
}

// The focused field would keep a real key's scroll from the compositor, but the page gets no key in normal mode.
TEST_CASE(j_scrolls_with_autofocused_field_in_normal_mode)
{
    TestFixture fixture { "TestVimKeyGateScrollAutofocus"sv, TestFixture::Vim::On };
    auto& view = fixture.view();
    fixture.load("/tall-autofocus"sv);
    fixture.wait_for_title("focused"sv);
    EXPECT(view.vim_mode() == WebView::VimMode::Normal);

    press_key(view, Web::UIEvents::KeyCode::Key_J, 'j');
    EXPECT_EQ(fixture.settled_scroll_y(0), arrow_key_scroll_distance);
    EXPECT(view.vim_mode() == WebView::VimMode::Normal);
    expect_probe(fixture, "|"sv);
}

TEST_CASE(count_5j_scrolls_further_than_j)
{
    TestFixture fixture { "TestVimKeyGateScrollCount"sv, TestFixture::Vim::On };
    auto& view = fixture.view();
    fixture.load("/tall"sv);

    press_key(view, Web::UIEvents::KeyCode::Key_J, 'j');
    auto after_j = fixture.settled_scroll_y(0);
    EXPECT_EQ(after_j, arrow_key_scroll_distance);

    press_key(view, Web::UIEvents::KeyCode::Key_5, '5');
    press_key(view, Web::UIEvents::KeyCode::Key_J, 'j');
    auto after_5j = fixture.settled_scroll_y(after_j);
    EXPECT(after_5j - after_j > after_j);
    expect_probe(fixture, "|"sv);
}

// The compositor scrolls for vim keys in the top-level document only, so a focused frame is scrolled where it's hosted.
TEST_CASE(j_scrolls_focused_same_process_iframe)
{
    TestFixture fixture { "TestVimKeyGateScrollFrame"sv, TestFixture::Vim::On };
    auto& view = fixture.view();
    fixture.load("/tall-frame"sv);
    fixture.wait_for_title("frame focused"sv);
    EXPECT(view.vim_mode() == WebView::VimMode::Normal);

    press_key(view, Web::UIEvents::KeyCode::Key_J, 'j');
    EXPECT(fixture.settled_scroll_y(0, "probe_frame_scroll"sv) > 0);
    EXPECT_EQ(fixture.scroll_y(), 0);
    EXPECT(view.vim_mode() == WebView::VimMode::Normal);
    expect_probe(fixture, "|"sv);
}

TEST_CASE(j_scrolls_picked_scroller_while_frame_is_focused)
{
    TestFixture fixture { "TestVimKeyGateScrollPickedScroller"sv, TestFixture::Vim::On };
    auto& view = fixture.view();
    fixture.load("/tall-frame"sv);
    fixture.wait_for_title("frame focused"sv);

    // Picking a box of the top-level document takes focus out of the frame, so the keys go to the box.
    view.run_javascript("pick_scroller()"_string);
    fixture.wait_for_title("scroller picked, frame focused: false"sv);

    press_key(view, Web::UIEvents::KeyCode::Key_J, 'j');
    EXPECT(fixture.settled_scroll_y(0, "probe_scroller_scroll"sv) > 0);
    EXPECT_EQ(fixture.scroll_y("probe_frame_scroll"sv), 0);
    EXPECT_EQ(fixture.scroll_y(), 0);
    EXPECT(view.vim_mode() == WebView::VimMode::Normal);
}

// The keys scroll a frame another process hosts there, once a hint has focused it.
TEST_CASE(scrollable_hint_into_cross_site_iframe_scrolls_it)
{
    TestFixture fixture { "TestVimKeyGateHintCrossSiteFrame"sv, TestFixture::Vim::On };
    auto& view = fixture.view();
    fixture.load("/cross-site-frame"sv);
    fixture.wait_for_title("frame loaded"sv);
    auto& traversable = view.traversable();
    VERIFY(traversable.children().size() == 1);
    VERIFY(!view.page().hosts_active_document_of(*traversable.children().first()));
    HintRecorder hints { view };

    press_key(view, Web::UIEvents::KeyCode::Key_F, 'f');
    spin_until("the hints"sv, [&] { return hints.showing(); });
    EXPECT_EQ(hints.updates.last(), (Vector<String> { "s"_string }));
    // The UI hears which box the keys scroll now, to show it.
    Optional<Web::DevicePixelRect> picked_scroll_target;
    view.on_vim_scroll_target_pick = [&](Web::DevicePixelRect rect) { picked_scroll_target = rect; };
    type_hint(view, "s"sv);
    EXPECT(view.vim_mode() == WebView::VimMode::Normal);
    EXPECT(picked_scroll_target.has_value() && !picked_scroll_target->is_empty());

    // The page reports the focus after asking the browser to focus the frame's process, so the browser knows of it.
    view.run_javascript("wait_for_frame_focus()"_string);
    fixture.wait_for_title("frame focused"sv);

    press_key(view, Web::UIEvents::KeyCode::Key_J, 'j');
    EXPECT(fixture.settled_scroll_y(0, "probe_frame_scroll"sv) > 0);
    EXPECT_EQ(fixture.scroll_y(), 0);
    EXPECT(view.vim_mode() == WebView::VimMode::Normal);
}

TEST_CASE(f_then_label_follows_link)
{
    TestFixture fixture { "TestVimKeyGateHintFollow"sv, TestFixture::Vim::On };
    auto& view = fixture.view();
    fixture.load("/hints"sv);
    HintRecorder hints { view };

    start_hints(view, hints);
    // Following a link picks no box to scroll.
    bool picked_scroll_target = false;
    view.on_vim_scroll_target_pick = [&](Web::DevicePixelRect) { picked_scroll_target = true; };
    type_hint(view, "s"sv);
    EXPECT(view.vim_mode() == WebView::VimMode::Normal);
    EXPECT(!hints.showing());
    EXPECT(!picked_scroll_target);
    spin_until("the link's load"sv, [&] { return view.url() == fixture.url("/plain"sv); });
}

TEST_CASE(f_on_input_enters_insert)
{
    TestFixture fixture { "TestVimKeyGateHintInput"sv, TestFixture::Vim::On };
    auto& view = fixture.view();
    fixture.load("/hints"sv);
    HintRecorder hints { view };

    // Picking a field focuses it as the user would, so its keys go to the page.
    start_hints(view, hints);
    type_hint(view, "d"sv);
    wait_for_mode(view, WebView::VimMode::Insert);
    EXPECT(!hints.showing());
    EXPECT_EQ(view.url(), fixture.url("/hints"sv));
}

// A headless browser opens what would go in a new tab in a view of its own.
static bool has_other_view_at(WebView::ViewImplementation& view, URL::URL const& url)
{
    bool found = false;
    WebView::ViewImplementation::for_each_view([&](WebView::ViewImplementation& other) {
        found |= &other != &view && other.url() == url;
        return found ? IterationDecision::Break : IterationDecision::Continue;
    });
    return found;
}

// The page never gets the key that picks the link, yet the browser takes it for the user's own press.
TEST_CASE(F_opens_background_tab)
{
    TestFixture fixture { "TestVimKeyGateHintNewTab"sv, TestFixture::Vim::On, TestFixture::Input::UserOnly };
    auto& view = fixture.view();
    fixture.load("/hints"sv);
    HintRecorder hints { view };

    start_hints(view, hints, true);
    type_hint(view, "a"sv);
    spin_until("the new tab"sv, [&] { return has_other_view_at(view, fixture.url("/autofocus"sv)); });
    EXPECT_EQ(view.url(), fixture.url("/hints"sv));
    EXPECT(view.vim_mode() == WebView::VimMode::Normal);
}

TEST_CASE(f_on_blank_target_link_opens_new_tab)
{
    TestFixture fixture { "TestVimKeyGateHintBlankTarget"sv, TestFixture::Vim::On, TestFixture::Input::UserOnly };
    auto& view = fixture.view();
    fixture.load("/blank-hint"sv);
    HintRecorder hints { view };

    press_key(view, Web::UIEvents::KeyCode::Key_F, 'f');
    spin_until("the hints"sv, [&] { return hints.showing(); });
    EXPECT_EQ(hints.updates.last(), (Vector<String> { "s"_string }));
    type_hint(view, "s"sv);
    spin_until("the new tab"sv, [&] { return has_other_view_at(view, fixture.url("/autofocus"sv)); });
    EXPECT_EQ(view.url(), fixture.url("/blank-hint"sv));
}

TEST_CASE(escape_cancels_hints_and_hides_labels)
{
    TestFixture fixture { "TestVimKeyGateHintEscape"sv, TestFixture::Vim::On };
    auto& view = fixture.view();
    fixture.load("/hints"sv);
    HintRecorder hints { view };

    start_hints(view, hints);
    press_escape(view);
    EXPECT(view.vim_mode() == WebView::VimMode::Normal);
    EXPECT(!hints.showing());
    EXPECT_EQ(hints.updates.size(), 2u);
}

TEST_CASE(wheel_cancels_hints)
{
    TestFixture fixture { "TestVimKeyGateHintWheel"sv, TestFixture::Vim::On };
    auto& view = fixture.view();
    fixture.load("/hints"sv);
    HintRecorder hints { view };

    start_hints(view, hints);
    Web::DevicePixelPoint position { 400, 300 };
    view.enqueue_input_event(Web::MouseEvent {
        .type = Web::MouseEvent::Type::MouseWheel,
        .position = position,
        .screen_position = position,
        .wheel_delta_y = 100,
        .browser_data = nullptr,
    });
    EXPECT(view.vim_mode() == WebView::VimMode::Normal);
    EXPECT(!hints.showing());
}

// A press picks what it hits rather than a hint, which lets it through to the page.
TEST_CASE(mouse_down_cancels_hints)
{
    TestFixture fixture { "TestVimKeyGateHintMouseDown"sv, TestFixture::Vim::On };
    auto& view = fixture.view();
    fixture.load("/hints"sv);
    HintRecorder hints { view };

    start_hints(view, hints);
    Web::DevicePixelPoint position { 400, 300 };
    view.enqueue_input_event(Web::MouseEvent {
        .type = Web::MouseEvent::Type::MouseDown,
        .position = position,
        .screen_position = position,
        .button = Web::UIEvents::MouseButton::Primary,
        .buttons = Web::UIEvents::MouseButton::Primary,
        .click_count = 1,
        .browser_data = nullptr,
    });
    EXPECT(view.vim_mode() == WebView::VimMode::Normal);
    EXPECT(!hints.showing());
}

// Escape never reaches the page in normal mode, so the view exits fullscreen for it, as the page would have.
TEST_CASE(escape_exits_fullscreen_in_normal_mode)
{
    TestFixture fixture { "TestVimKeyGateEscapeFullscreen"sv, TestFixture::Vim::On };
    auto& view = fixture.view();
    fixture.load("/fullscreen"sv);

    view.run_javascript("enter_fullscreen()"_string);
    fixture.wait_for_title("fullscreen"sv);
    spin_until("the fullscreen viewport"sv, [&] { return view.is_fullscreen() == Web::ViewportIsFullscreen::Yes; });
    EXPECT(view.vim_mode() == WebView::VimMode::Normal);

    press_escape(view);
    fixture.wait_for_title("left fullscreen"sv);
    EXPECT(view.vim_mode() == WebView::VimMode::Normal);
    expect_probe(fixture, "|"sv);
}

TEST_CASE(crash_cancels_hints)
{
    TestFixture fixture { "TestVimKeyGateHintCrash"sv, TestFixture::Vim::On };
    auto& view = fixture.view();
    fixture.load("/hints"sv);
    HintRecorder hints { view };

    start_hints(view, hints);
    view.debug_request("crash-current-page"sv);
    wait_for_mode(view, WebView::VimMode::Normal);
    EXPECT(!hints.showing());
}

// A page without a site, such as an internal page or a file, follows the global setting alone: it has no site to turn
// the keybindings off for.
TEST_CASE(j_scrolls_page_without_site_and_page_sees_no_key)
{
    TestFixture fixture { "TestVimKeyGateScrollWithoutSite"sv, TestFixture::Vim::On };
    auto& view = fixture.view();
    fixture.load_url(URL::about_blank());
    view.run_javascript(MUST(String::formatted("document.open(); document.write(`{}`); document.close(); document.title = \"written\";", tall_page)));
    fixture.wait_for_title("written"sv);
    EXPECT(view.vim_active());

    press_key(view, Web::UIEvents::KeyCode::Key_J, 'j');
    EXPECT_EQ(fixture.settled_scroll_y(0), arrow_key_scroll_distance);
    EXPECT(view.vim_mode() == WebView::VimMode::Normal);
    expect_probe(fixture, "|"sv);

    // The user still enters insert mode by clicking into a field, and the page then gets the keys.
    click_field(view);
    wait_for_mode(view, WebView::VimMode::Insert);
    press_key(view, Web::UIEvents::KeyCode::Key_A, 'a');
    fixture.wait_for_title("keydown input keyup|a"sv);
}

TEST_CASE(j_scrolls_file_page_and_site_setting_does_not_block_it)
{
    TestFixture fixture { "TestVimKeyGateScrollFile"sv, TestFixture::Vim::On };
    auto& view = fixture.view();
    MUST(WebView::Application::settings().set_vim_keybindings_enabled_for_site("127.0.0.1"sv, false));

    Test::TemporaryDirectory directory { "TestVimKeyGateScrollFile"sv };
    auto path = directory.path().append("tall.html"sv).string();
    auto file = MUST(Core::File::open(path, Core::File::OpenMode::Write));
    MUST(file->write_until_depleted(tall_page.bytes()));
    file->close();
    fixture.load_url(URL::create_with_file_scheme(path).release_value());
    EXPECT(view.vim_active());

    press_key(view, Web::UIEvents::KeyCode::Key_J, 'j');
    EXPECT_EQ(fixture.settled_scroll_y(0), arrow_key_scroll_distance);
    EXPECT(view.vim_mode() == WebView::VimMode::Normal);
    expect_probe(fixture, "|"sv);

    click_field(view);
    wait_for_mode(view, WebView::VimMode::Insert);
    press_key(view, Web::UIEvents::KeyCode::Key_A, 'a');
    fixture.wait_for_title("keydown input keyup|a"sv);
}

// The browser's own pages, such as about:settings, take the keybindings as any other page does.
TEST_CASE(about_settings_takes_vim_keys)
{
    TestFixture fixture { "TestVimKeyGateAboutSettings"sv, TestFixture::Vim::On };
    auto& view = fixture.view();
    fixture.load_url(URL::Parser::basic_parse("about:settings"sv).release_value());
    EXPECT(view.vim_active());
    view.run_javascript(R"~~~(
        const log = [];
        for (const type of ["keydown", "keyup", "input"])
            addEventListener(type, () => log.push(type), true);
        globalThis.probe = n => { document.title = n + "|" + log.join(" ") + "|"; };
        globalThis.probe_scroll = n => { document.title = n + "|" + scrollY; };
        globalThis.probe_max_scroll = n => { document.title = n + "|" + (document.scrollingElement.scrollHeight - innerHeight); };
        globalThis.probe_search = n => {
            const rect = document.getElementById("settings-search").getBoundingClientRect();
            document.title = n + "|" + Math.round((rect.left + rect.right) / 2) + "," + Math.round((rect.top + rect.bottom) / 2);
        };
        document.title = "probing";
    )~~~"_string);
    fixture.wait_for_title("probing"sv);

    press_key(view, Web::UIEvents::KeyCode::Key_J, 'j');
    auto scroll_y = fixture.settled_scroll_y(0);
    // NB: The page may be too short to scroll a whole step in the test's view, and its height may change as it loads
    //     its settings, so its scroll range is read once it has scrolled.
    auto max_scroll = fixture.probe_with("probe_max_scroll"sv).to_number<i32>().value();
    VERIFY(max_scroll > 0);
    EXPECT_EQ(scroll_y, min(arrow_key_scroll_distance, max_scroll));
    press_key(view, Web::UIEvents::KeyCode::Key_K, 'k');
    expect_probe(fixture, "|"sv);

    // Hints label the page's controls.
    HintRecorder hints { view };
    press_key(view, Web::UIEvents::KeyCode::Key_F, 'f');
    spin_until("the hints"sv, [&] { return hints.showing(); });
    EXPECT(hints.updates.last().size() > 1);
    press_escape(view);
    wait_for_mode(view, WebView::VimMode::Normal);

    // Clicking into the search field enters insert mode.
    view.run_javascript("scrollTo(0, 0)"_string);
    auto center = fixture.probe_with("probe_search"sv);
    auto coordinates = center.bytes_as_string_view().split_view(',');
    VERIFY(coordinates.size() == 2);
    click_at(view, { coordinates[0].to_number<int>().value(), coordinates[1].to_number<int>().value() });
    wait_for_mode(view, WebView::VimMode::Insert);
}

// The browser's own scroll keys still scroll in normal mode, without the page seeing them.
TEST_CASE(arrow_down_and_page_down_scroll_and_page_sees_no_key)
{
    TestFixture fixture { "TestVimKeyGateScrollKeys"sv, TestFixture::Vim::On };
    auto& view = fixture.view();
    fixture.load("/tall"sv);

    press_key(view, Web::UIEvents::KeyCode::Key_Down, 0);
    auto after_arrow_down = fixture.settled_scroll_y(0);

    press_key(view, Web::UIEvents::KeyCode::Key_PageDown, 0);
    auto after_page_down = fixture.settled_scroll_y(after_arrow_down);
    EXPECT(after_page_down - after_arrow_down > after_arrow_down);
    EXPECT(view.vim_mode() == WebView::VimMode::Normal);
    expect_probe(fixture, "|"sv);
}
