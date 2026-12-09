/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibTest/TestCase.h>
#include <LibWebView/VimController.h>

using namespace WebView;
using Web::UIEvents::KeyCode;
using Web::UIEvents::KeyModifier;

static Web::KeyEvent make_event(Web::KeyEvent::Type type, KeyCode key, u32 code_point, bool repeat = false, KeyModifier modifiers = KeyModifier::Mod_None)
{
    Web::KeyEvent event;
    event.type = type;
    event.key = key;
    event.code_point = code_point;
    event.repeat = repeat;
    event.modifiers = modifiers;
    return event;
}

static VimKeyResult press(VimController& controller, KeyCode key, u32 code_point, bool repeat = false, KeyModifier modifiers = KeyModifier::Mod_None)
{
    return controller.handle_key_event(make_event(Web::KeyEvent::Type::KeyDown, key, code_point, repeat, modifiers));
}

static VimKeyResult release(VimController& controller, KeyCode key, u32 code_point)
{
    return controller.handle_key_event(make_event(Web::KeyEvent::Type::KeyUp, key, code_point));
}

static Vector<String> labels(Vector<StringView> const& views)
{
    Vector<String> result;
    for (auto view : views)
        result.append(MUST(String::from_utf8(view)));
    return result;
}

TEST_CASE(starts_in_normal)
{
    VimController controller;
    EXPECT(controller.mode() == VimMode::Normal);
    EXPECT(!controller.should_pass_input_method_commit());
}

TEST_CASE(j_scrolls_down_once)
{
    VimController controller;
    auto result = press(controller, KeyCode::Key_J, 'j');
    EXPECT(result.disposition == VimKeyDisposition::Swallow);
    EXPECT_EQ(result.commands.size(), 1u);
    EXPECT(result.commands[0].type == VimCommand::Type::ScrollDown);
    EXPECT_EQ(result.commands[0].count, 1u);
}

TEST_CASE(count_prefix_5j_scrolls_5)
{
    VimController controller;
    auto digit = press(controller, KeyCode::Key_5, '5');
    EXPECT(digit.disposition == VimKeyDisposition::Swallow);
    EXPECT(digit.commands.is_empty());
    auto result = press(controller, KeyCode::Key_J, 'j');
    EXPECT_EQ(result.commands.size(), 1u);
    EXPECT(result.commands[0].type == VimCommand::Type::ScrollDown);
    EXPECT_EQ(result.commands[0].count, 5u);
    auto next = press(controller, KeyCode::Key_J, 'j');
    EXPECT_EQ(next.commands[0].count, 1u);
}

TEST_CASE(repeat_keydown_scrolls_each_time)
{
    VimController controller;
    auto first = press(controller, KeyCode::Key_J, 'j', false);
    auto second = press(controller, KeyCode::Key_J, 'j', true);
    EXPECT_EQ(first.commands.size(), 1u);
    EXPECT_EQ(second.commands.size(), 1u);
    EXPECT(first.commands[0].type == VimCommand::Type::ScrollDown);
    EXPECT(second.commands[0].type == VimCommand::Type::ScrollDown);
}

TEST_CASE(unbound_key_swallowed_in_normal)
{
    VimController controller;
    auto result = press(controller, KeyCode::Key_X, 'x');
    EXPECT(result.disposition == VimKeyDisposition::Swallow);
    EXPECT(result.commands.is_empty());
    EXPECT(controller.mode() == VimMode::Normal);
}

TEST_CASE(i_enters_insert)
{
    VimController controller;
    Vector<VimMode> changes;
    controller.on_mode_change = [&](VimMode mode) { changes.append(mode); };
    auto result = press(controller, KeyCode::Key_I, 'i');
    EXPECT(result.disposition == VimKeyDisposition::Swallow);
    EXPECT(controller.mode() == VimMode::Insert);
    EXPECT(controller.should_pass_input_method_commit());
    EXPECT_EQ(changes.size(), 1u);
    EXPECT(changes[0] == VimMode::Insert);
}

TEST_CASE(insert_passes_keys)
{
    VimController controller;
    press(controller, KeyCode::Key_I, 'i');
    auto result = press(controller, KeyCode::Key_J, 'j');
    EXPECT(result.disposition == VimKeyDisposition::PassToPage);
    EXPECT(result.commands.is_empty());
    EXPECT(release(controller, KeyCode::Key_J, 'j').disposition == VimKeyDisposition::PassToPage);
}

TEST_CASE(escape_leaves_insert_and_is_swallowed)
{
    VimController controller;
    press(controller, KeyCode::Key_I, 'i');
    auto result = press(controller, KeyCode::Key_Escape, 0);
    EXPECT(result.disposition == VimKeyDisposition::Swallow);
    EXPECT(controller.mode() == VimMode::Normal);
    EXPECT(release(controller, KeyCode::Key_Escape, 0).disposition == VimKeyDisposition::Swallow);
}

TEST_CASE(keyup_of_swallowed_keydown_is_swallowed)
{
    VimController controller;
    press(controller, KeyCode::Key_I, 'i');
    EXPECT(controller.mode() == VimMode::Insert);
    EXPECT(release(controller, KeyCode::Key_I, 'i').disposition == VimKeyDisposition::Swallow);
}

TEST_CASE(unbound_modified_and_non_text_keys_are_left_to_the_browser)
{
    VimController controller;
    auto shortcut = press(controller, KeyCode::Key_R, 'r', false, KeyModifier::Mod_Ctrl);
    EXPECT(shortcut.disposition == VimKeyDisposition::SwallowFromPage);
    EXPECT(shortcut.commands.is_empty());
    EXPECT(release(controller, KeyCode::Key_R, 'r').disposition == VimKeyDisposition::SwallowFromPage);

    EXPECT(press(controller, KeyCode::Key_F5, 0).disposition == VimKeyDisposition::SwallowFromPage);

    // Bound and unbound plain keys, and Escape, stay with vim keybindings, and so do their releases.
    EXPECT(press(controller, KeyCode::Key_X, 'x').disposition == VimKeyDisposition::Swallow);
    EXPECT(release(controller, KeyCode::Key_X, 'x').disposition == VimKeyDisposition::Swallow);
    EXPECT(press(controller, KeyCode::Key_J, 'j').disposition == VimKeyDisposition::Swallow);
    EXPECT(release(controller, KeyCode::Key_J, 'j').disposition == VimKeyDisposition::Swallow);
    EXPECT(press(controller, KeyCode::Key_Escape, 0).disposition == VimKeyDisposition::Swallow);

    // In hint mode too.
    press(controller, KeyCode::Key_F, 'f');
    EXPECT(controller.mode() == VimMode::Hint);
    EXPECT(press(controller, KeyCode::Key_L, 'l', false, KeyModifier::Mod_Ctrl).disposition == VimKeyDisposition::SwallowFromPage);
}

TEST_CASE(consume_swallowed_keyup_forgets_the_key)
{
    VimController controller;
    press(controller, KeyCode::Key_A, 'a');
    auto keyup = make_event(Web::KeyEvent::Type::KeyUp, KeyCode::Key_A, 'a');
    EXPECT(controller.consume_swallowed_keyup(keyup) == VimKeyDisposition::Swallow);
    EXPECT(!controller.consume_swallowed_keyup(keyup).has_value());
    EXPECT(!controller.consume_swallowed_keyup(make_event(Web::KeyEvent::Type::KeyUp, KeyCode::Key_B, 'b')).has_value());
}

TEST_CASE(f_starts_hints)
{
    VimController controller;
    auto result = press(controller, KeyCode::Key_F, 'f');
    EXPECT_EQ(result.commands.size(), 1u);
    EXPECT(result.commands[0].type == VimCommand::Type::StartHints);
    EXPECT(result.commands[0].hint_action == VimHintAction::Activate);
    EXPECT(controller.mode() == VimMode::Hint);
}

TEST_CASE(F_starts_hints_new_tab)
{
    VimController controller;
    auto result = press(controller, KeyCode::Key_F, 'F', false, KeyModifier::Mod_Shift);
    EXPECT_EQ(result.commands.size(), 1u);
    EXPECT(result.commands[0].type == VimCommand::Type::StartHints);
    EXPECT(result.commands[0].hint_action == VimHintAction::OpenInNewTab);
    EXPECT(controller.mode() == VimMode::Hint);
}

TEST_CASE(hint_prefix_narrows_then_activates)
{
    VimController controller;
    press(controller, KeyCode::Key_F, 'f');
    controller.set_hint_labels(labels({ "sa"sv, "sd"sv, "f"sv }));

    auto first = press(controller, KeyCode::Key_S, 's');
    EXPECT(first.disposition == VimKeyDisposition::Swallow);
    EXPECT_EQ(first.commands.size(), 1u);
    EXPECT(first.commands[0].type == VimCommand::Type::UpdateHintFilter);
    EXPECT_EQ(first.commands[0].hint_label, "s"sv);
    EXPECT(controller.mode() == VimMode::Hint);

    auto second = press(controller, KeyCode::Key_D, 'd');
    EXPECT_EQ(second.commands.size(), 1u);
    EXPECT(second.commands[0].type == VimCommand::Type::ActivateHint);
    EXPECT_EQ(second.commands[0].hint_label, "sd"sv);
    EXPECT(second.commands[0].hint_action == VimHintAction::Activate);
    EXPECT(controller.mode() == VimMode::Normal);
}

TEST_CASE(hint_no_match_cancels)
{
    VimController controller;
    press(controller, KeyCode::Key_F, 'f');
    controller.set_hint_labels(labels({ "sa"sv, "sd"sv }));
    auto result = press(controller, KeyCode::Key_Z, 'z');
    EXPECT(result.disposition == VimKeyDisposition::Swallow);
    EXPECT_EQ(result.commands.size(), 1u);
    EXPECT(result.commands[0].type == VimCommand::Type::CancelHints);
    EXPECT(controller.mode() == VimMode::Normal);
}

TEST_CASE(hint_backspace)
{
    VimController controller;
    press(controller, KeyCode::Key_F, 'f');
    controller.set_hint_labels(labels({ "sa"sv, "sd"sv, "f"sv }));
    press(controller, KeyCode::Key_S, 's');
    auto result = press(controller, KeyCode::Key_Backspace, 0);
    EXPECT_EQ(result.commands.size(), 1u);
    EXPECT(result.commands[0].type == VimCommand::Type::UpdateHintFilter);
    EXPECT_EQ(result.commands[0].hint_label, ""sv);
    EXPECT(controller.mode() == VimMode::Hint);

    // The filter is empty again, so "s" narrows as before.
    auto again = press(controller, KeyCode::Key_S, 's');
    EXPECT_EQ(again.commands[0].hint_label, "s"sv);
}

TEST_CASE(escape_cancels_hints)
{
    VimController controller;
    press(controller, KeyCode::Key_F, 'f');
    auto result = press(controller, KeyCode::Key_Escape, 0);
    EXPECT(result.disposition == VimKeyDisposition::Swallow);
    EXPECT_EQ(result.commands.size(), 1u);
    EXPECT(result.commands[0].type == VimCommand::Type::CancelHints);
    EXPECT(controller.mode() == VimMode::Normal);
}

TEST_CASE(escape_in_normal_mode_requests_stop_loading)
{
    VimController controller;
    auto result = press(controller, KeyCode::Key_Escape, 0);
    EXPECT(result.disposition == VimKeyDisposition::Swallow);
    EXPECT_EQ(result.commands.size(), 2u);
    EXPECT(result.commands[0].type == VimCommand::Type::StopLoading);
    EXPECT(result.commands[1].type == VimCommand::Type::ClearScrollTarget);
}

TEST_CASE(escape_with_pending_count_only_clears_it)
{
    VimController controller;
    press(controller, KeyCode::Key_5, '5');
    auto escape = press(controller, KeyCode::Key_Escape, 0);
    EXPECT(escape.commands.is_empty());
    auto result = press(controller, KeyCode::Key_J, 'j');
    EXPECT_EQ(result.commands[0].count, 1u);
}

TEST_CASE(blur_returns_to_normal)
{
    VimController controller;
    press(controller, KeyCode::Key_I, 'i');
    controller.did_blur_editable();
    EXPECT(controller.mode() == VimMode::Normal);
}

TEST_CASE(user_focus_enters_insert_and_cancels_hints)
{
    VimController controller;
    controller.did_focus_editable_by_user();
    EXPECT(controller.mode() == VimMode::Insert);

    controller.did_blur_editable();
    press(controller, KeyCode::Key_F, 'f');
    EXPECT(controller.mode() == VimMode::Hint);
    controller.did_focus_editable_by_user();
    EXPECT(controller.mode() == VimMode::Insert);
}

TEST_CASE(reset_clears_count_and_mode)
{
    VimController controller;
    press(controller, KeyCode::Key_5, '5');
    press(controller, KeyCode::Key_I, 'i');
    controller.reset();
    EXPECT(controller.mode() == VimMode::Normal);
    auto result = press(controller, KeyCode::Key_J, 'j');
    EXPECT_EQ(result.commands[0].count, 1u);
}

TEST_CASE(swedish_letters_are_plain_characters)
{
    VimController controller;
    auto result = press(controller, KeyCode::Key_Invalid, 0xE5);
    EXPECT(result.disposition == VimKeyDisposition::Swallow);
    EXPECT(result.commands.is_empty());
    EXPECT(controller.mode() == VimMode::Normal);
}

TEST_CASE(simultaneous_unmapped_keys_keyups_are_swallowed)
{
    VimController controller;
    press(controller, KeyCode::Key_Invalid, 0xE5);
    press(controller, KeyCode::Key_Invalid, 0xE4);
    EXPECT(release(controller, KeyCode::Key_Invalid, 0xE5).disposition == VimKeyDisposition::Swallow);
    EXPECT(release(controller, KeyCode::Key_Invalid, 0xE4).disposition == VimKeyDisposition::Swallow);
}

TEST_CASE(characters_before_hint_labels_arrive_are_ignored)
{
    VimController controller;
    press(controller, KeyCode::Key_F, 'f');
    auto early = press(controller, KeyCode::Key_S, 's');
    EXPECT(early.disposition == VimKeyDisposition::Swallow);
    EXPECT(early.commands.is_empty());
    EXPECT(controller.mode() == VimMode::Hint);

    controller.set_hint_labels(labels({ "sa"sv, "sd"sv }));
    auto result = press(controller, KeyCode::Key_S, 's');
    EXPECT_EQ(result.commands[0].hint_label, "s"sv);
}

TEST_CASE(empty_label_set_cancels_on_next_character)
{
    VimController controller;
    press(controller, KeyCode::Key_F, 'f');
    controller.set_hint_labels({});
    auto result = press(controller, KeyCode::Key_S, 's');
    EXPECT_EQ(result.commands.size(), 1u);
    EXPECT(result.commands[0].type == VimCommand::Type::CancelHints);
    EXPECT(controller.mode() == VimMode::Normal);
}

TEST_CASE(browser_scroll_keys_scroll_in_normal_mode)
{
    VimController controller;
    auto expect_scroll = [&](KeyCode key, u32 code_point, KeyModifier modifiers, KeyCode scroll_key) {
        auto result = press(controller, key, code_point, false, modifiers);
        EXPECT(result.disposition == VimKeyDisposition::Swallow);
        EXPECT_EQ(result.commands.size(), 1u);
        EXPECT(result.commands[0].type == VimCommand::Type::KeyboardScroll);
        EXPECT(result.commands[0].scroll_key == scroll_key);
        EXPECT(release(controller, key, code_point).disposition == VimKeyDisposition::Swallow);
    };
    for (auto key : { KeyCode::Key_Up, KeyCode::Key_Down, KeyCode::Key_Left, KeyCode::Key_Right, KeyCode::Key_PageUp, KeyCode::Key_PageDown, KeyCode::Key_Home, KeyCode::Key_End })
        expect_scroll(key, 0, KeyModifier::Mod_None, key);
    expect_scroll(KeyCode::Key_Down, 0, KeyModifier::Mod_Keypad, KeyCode::Key_Down);
    expect_scroll(KeyCode::Key_Space, ' ', KeyModifier::Mod_None, KeyCode::Key_PageDown);
    expect_scroll(KeyCode::Key_Space, ' ', KeyModifier::Mod_Shift, KeyCode::Key_PageUp);
    EXPECT(controller.mode() == VimMode::Normal);

    // A count applies, as it does to j.
    press(controller, KeyCode::Key_3, '3');
    auto counted = press(controller, KeyCode::Key_Down, 0);
    EXPECT_EQ(counted.commands.size(), 1u);
    EXPECT_EQ(counted.commands[0].count, 3u);

    // Modified scroll keys, Tab and Enter stay out of the page without scrolling.
    auto modified = press(controller, KeyCode::Key_Left, 0, false, KeyModifier::Mod_Alt);
    EXPECT(modified.disposition == VimKeyDisposition::SwallowFromPage);
    EXPECT(modified.commands.is_empty());
    EXPECT(press(controller, KeyCode::Key_Tab, '\t').commands.is_empty());
    EXPECT(press(controller, KeyCode::Key_Return, '\n').commands.is_empty());
}

TEST_CASE(browser_scroll_keys_pass_in_insert_mode)
{
    VimController controller;
    press(controller, KeyCode::Key_I, 'i');
    EXPECT(press(controller, KeyCode::Key_Down, 0).disposition == VimKeyDisposition::PassToPage);
    EXPECT(press(controller, KeyCode::Key_Space, ' ').disposition == VimKeyDisposition::PassToPage);
}
