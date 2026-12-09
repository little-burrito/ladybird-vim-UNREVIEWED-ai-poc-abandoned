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
#include <LibCore/Timer.h>
#include <LibGfx/SystemTheme.h>
#include <LibTest/TestCase.h>
#include <LibWebCommon/Page/InputEvent.h>
#include <LibWebCommon/UIEvents/KeyCode.h>
#include <LibWebCommon/UIEvents/MouseButton.h>
#include <LibWebView/Application.h>
#include <LibWebView/HeadlessWebView.h>
#include <LibWebView/Utilities.h>
#include <LibWebView/VimController.h>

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

class TestFixture {
public:
    enum class Vim : u8 {
        Off,
        On,
    };

    TestFixture(StringView name, Vim vim)
        : m_environment(name)
        , m_application(MUST(m_environment.create_application()))
        , m_server([](StringView path) { return Test::PageResponse { .body = path == "/autofocus"sv ? autofocus_page : path == "/tall"sv ? tall_page : path == "/tall-autofocus"sv ? tall_autofocus_page : plain_page, .hold = path == "/held"sv }; })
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
        auto url = this->url(path);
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

    // How far the page has scrolled, once the scroll starts past the given offset and then comes to rest.
    i32 settled_scroll_y(i32 past)
    {
        auto previous = scroll_y();
        for (auto attempt = 0; attempt < 120; ++attempt) {
            pause(AK::Duration::from_milliseconds(250));
            auto current = scroll_y();
            if (current > past && current == previous)
                return current;
            previous = current;
        }
        warnln("FAIL: the page did not scroll past {} and come to rest", past);
        VERIFY_NOT_REACHED();
    }

private:
    i32 scroll_y()
    {
        auto n = ++m_probes;
        m_view->run_javascript(MUST(String::formatted("probe_scroll({})", n)));
        auto prefix = MUST(String::formatted("{}|", n));
        spin_until("the scroll probe"sv, [&] { return m_title.starts_with_bytes(prefix.bytes_as_string_view()); });
        // NB: A scroll offset is fractional while a smooth scroll runs.
        return static_cast<i32>(m_title.bytes_as_string_view().substring_view(prefix.bytes().size()).to_number<double>().value());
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

void click_field(WebView::ViewImplementation& view)
{
    Web::DevicePixelPoint position { 100, 50 };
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

void wait_for_mode(WebView::ViewImplementation& view, WebView::VimMode mode)
{
    spin_until("the vim mode change"sv, [&] { return view.vim_mode() == mode; });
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
