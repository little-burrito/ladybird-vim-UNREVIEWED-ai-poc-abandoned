/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Array.h>
#include <AK/Optional.h>
#include <AK/StringBuilder.h>
#include <AK/Utf8View.h>
#include <LibWebView/VimController.h>

namespace WebView {

namespace {

struct VimBinding {
    StringView sequence; // Code points typed, e.g. "j" or (later) "gg".
    VimCommand::Type type;
    VimHintAction hint_action { VimHintAction::Activate };
    bool enters_insert { false }; // Internal: switches mode instead of producing a command.
};

constexpr auto s_bindings = to_array<VimBinding>({
    { "j"sv, VimCommand::Type::ScrollDown },
    { "k"sv, VimCommand::Type::ScrollUp },
    { "f"sv, VimCommand::Type::StartHints, VimHintAction::Activate },
    { "F"sv, VimCommand::Type::StartHints, VimHintAction::OpenInNewTab },
    { "i"sv, VimCommand::Type::StartHints, VimHintAction::Activate, true },
});

// Identifies a physical key so a keyup can be matched with its keydown. Unmapped keys (e.g. a, a-ring) arrive as
// Key_Invalid, so fall back to the physical key and finally to the code point.
u64 key_identity(Web::KeyEvent const& event)
{
    if (event.key != Web::UIEvents::KeyCode::Key_Invalid)
        return static_cast<u64>(event.key);
    if (event.physical_key != Web::UIEvents::KeyCode::Key_Invalid)
        return (static_cast<u64>(1) << 32) | static_cast<u64>(event.physical_key);
    return (static_cast<u64>(2) << 32) | event.code_point;
}

String code_points_to_string(Vector<u32> const& code_points)
{
    StringBuilder builder;
    for (auto code_point : code_points)
        builder.append_code_point(code_point);
    return builder.to_string_without_validation();
}

bool starts_with_code_points(StringView sequence, Vector<u32> const& prefix)
{
    auto sequence_code_points = Utf8View(sequence);
    auto it = sequence_code_points.begin();
    for (auto code_point : prefix) {
        if (it == sequence_code_points.end() || *it != code_point)
            return false;
        ++it;
    }
    return true;
}

bool equals_code_points(StringView sequence, Vector<u32> const& code_points)
{
    return starts_with_code_points(sequence, code_points) && Utf8View(sequence).length() == code_points.size();
}

// The key the browser scrolls with for a plain scroll key, which stays the browser's own in normal mode.
// NB: Space, matched by the space it types, scrolls as Page Down does, and Shift+Space as Page Up, as both pairs scroll
//     a page alike.
Optional<Web::UIEvents::KeyCode> browser_scroll_key(Web::KeyEvent const& event)
{
    auto modifiers = static_cast<u32>(event.modifiers) & ~static_cast<u32>(Web::UIEvents::KeyModifier::Mod_Keypad);
    if (event.code_point == ' ') {
        if (modifiers == Web::UIEvents::KeyModifier::Mod_None)
            return Web::UIEvents::KeyCode::Key_PageDown;
        if (modifiers == Web::UIEvents::KeyModifier::Mod_Shift)
            return Web::UIEvents::KeyCode::Key_PageUp;
        return {};
    }
    if (modifiers != Web::UIEvents::KeyModifier::Mod_None)
        return {};
    switch (event.key) {
    case Web::UIEvents::KeyCode::Key_Up:
    case Web::UIEvents::KeyCode::Key_Down:
    case Web::UIEvents::KeyCode::Key_Left:
    case Web::UIEvents::KeyCode::Key_Right:
    case Web::UIEvents::KeyCode::Key_PageUp:
    case Web::UIEvents::KeyCode::Key_PageDown:
    case Web::UIEvents::KeyCode::Key_Home:
    case Web::UIEvents::KeyCode::Key_End:
        return event.key;
    default:
        return {};
    }
}

}

VimKeyResult VimController::handle_key_event(Web::KeyEvent const& event)
{
    auto key = key_identity(event);

    if (event.type == Web::KeyEvent::Type::KeyUp) {
        if (auto disposition = consume_swallowed_keyup(event); disposition.has_value())
            return { *disposition, {} };
        return { VimKeyDisposition::PassToPage, {} };
    }

    VimKeyResult result { VimKeyDisposition::Swallow, {} };
    switch (m_mode) {
    case VimMode::Normal:
        result = handle_normal_key_down(event);
        break;
    case VimMode::Insert:
        result = handle_insert_key_down(event);
        break;
    case VimMode::Hint:
        result = handle_hint_key_down(event);
        break;
    }

    // NB: A held i repeats in insert mode, so the field gets the repeated i's, as in vim.
    if (result.disposition == VimKeyDisposition::PassToPage)
        m_swallowed_keys.remove(key);
    else
        m_swallowed_keys.set(key, result.disposition);
    return result;
}

VimKeyResult VimController::handle_normal_key_down(Web::KeyEvent const& event)
{
    VimKeyResult result { VimKeyDisposition::Swallow, {} };

    if (event.key == Web::UIEvents::KeyCode::Key_Escape) {
        if (m_count != 0 || !m_pending_sequence.is_empty()) {
            clear_pending();
        } else {
            result.commands.append({ .type = VimCommand::Type::StopLoading });
            result.commands.append({ .type = VimCommand::Type::ClearScrollTarget });
        }
        return result;
    }

    // The browser's scroll keys scroll, as they would on a page that leaves them unhandled.
    // NB: The page never sees them, so a focused button doesn't take Space and a focused field doesn't take the arrows.
    if (auto scroll_key = browser_scroll_key(event); scroll_key.has_value()) {
        VimCommand command { .type = VimCommand::Type::KeyboardScroll, .count = max(m_count, 1u), .scroll_key = *scroll_key };
        clear_pending();
        result.commands.append(move(command));
        return result;
    }

    // Bindings only match plain or Shift-modified keys. Other modified keys, and keys that type nothing, are kept from
    // the page but left to the browser's shortcuts.
    auto non_shift_modifiers = static_cast<u32>(event.modifiers) & ~static_cast<u32>(Web::UIEvents::KeyModifier::Mod_Shift);
    if (non_shift_modifiers != 0 || event.code_point == 0) {
        clear_pending();
        result.disposition = VimKeyDisposition::SwallowFromPage;
        return result;
    }

    auto code_point = event.code_point;

    // Digits build a count: 1-9 start it, 0 extends it. A lone 0 is unbound.
    if (m_pending_sequence.is_empty() && code_point >= '0' && code_point <= '9' && (code_point != '0' || m_count != 0)) {
        m_count = min(m_count * 10 + (code_point - '0'), 99999u);
        return result;
    }

    m_pending_sequence.append(code_point);

    for (auto const& binding : s_bindings) {
        if (!equals_code_points(binding.sequence, m_pending_sequence))
            continue;

        if (binding.enters_insert) {
            clear_pending();
            set_mode(VimMode::Insert);
            return result;
        }

        VimCommand command { .type = binding.type, .count = max(m_count, 1u), .hint_action = binding.hint_action };
        clear_pending();

        if (command.type == VimCommand::Type::StartHints) {
            command.count = 1;
            m_hint_action = command.hint_action;
            m_hint_typed.clear();
            m_hint_labels.clear();
            m_hint_labels_set = false;
            set_mode(VimMode::Hint);
        }
        result.commands.append(move(command));
        return result;
    }

    // Keep the sequence only if a longer binding could still match it.
    bool is_prefix = false;
    for (auto const& binding : s_bindings) {
        if (starts_with_code_points(binding.sequence, m_pending_sequence)) {
            is_prefix = true;
            break;
        }
    }
    if (!is_prefix)
        clear_pending();

    return result;
}

VimKeyResult VimController::handle_insert_key_down(Web::KeyEvent const& event)
{
    if (event.key == Web::UIEvents::KeyCode::Key_Escape) {
        set_mode(VimMode::Normal);
        return { VimKeyDisposition::Swallow, {} };
    }
    return { VimKeyDisposition::PassToPage, {} };
}

VimKeyResult VimController::handle_hint_key_down(Web::KeyEvent const& event)
{
    VimKeyResult result { VimKeyDisposition::Swallow, {} };

    auto cancel = [&] {
        m_hint_typed.clear();
        m_hint_labels.clear();
        set_mode(VimMode::Normal);
        result.commands.append({ .type = VimCommand::Type::CancelHints });
    };

    if (event.key == Web::UIEvents::KeyCode::Key_Escape) {
        cancel();
        return result;
    }

    if (event.key == Web::UIEvents::KeyCode::Key_Backspace) {
        if (!m_hint_typed.is_empty()) {
            m_hint_typed.take_last();
            result.commands.append({ .type = VimCommand::Type::UpdateHintFilter, .hint_label = hint_filter() });
        }
        return result;
    }

    auto non_shift_modifiers = static_cast<u32>(event.modifiers) & ~static_cast<u32>(Web::UIEvents::KeyModifier::Mod_Shift);
    if (non_shift_modifiers != 0 || event.code_point == 0) {
        result.disposition = VimKeyDisposition::SwallowFromPage;
        return result;
    }

    // Labels arrive asynchronously after StartHints. Until then there is nothing to match against.
    if (!m_hint_labels_set)
        return result;

    auto candidate = m_hint_typed;
    candidate.append(event.code_point);

    Optional<size_t> first_match;
    size_t match_count = 0;
    Optional<size_t> exact_match;
    for (size_t i = 0; i < m_hint_labels.size(); ++i) {
        auto label = m_hint_labels[i].bytes_as_string_view();
        if (!starts_with_code_points(label, candidate))
            continue;
        ++match_count;
        if (!first_match.has_value())
            first_match = i;
        if (equals_code_points(label, candidate))
            exact_match = i;
    }

    if (match_count == 0) {
        cancel();
        return result;
    }

    if (exact_match.has_value() || match_count == 1) {
        auto index = exact_match.has_value() ? *exact_match : *first_match;
        auto label = m_hint_labels[index];
        auto action = m_hint_action;
        m_hint_typed.clear();
        m_hint_labels.clear();
        set_mode(VimMode::Normal);
        result.commands.append({ .type = VimCommand::Type::ActivateHint, .hint_action = action, .hint_label = move(label) });
        return result;
    }

    m_hint_typed = move(candidate);
    result.commands.append({ .type = VimCommand::Type::UpdateHintFilter, .hint_label = hint_filter() });
    return result;
}

Optional<VimKeyDisposition> VimController::consume_swallowed_keyup(Web::KeyEvent const& event)
{
    return m_swallowed_keys.take(key_identity(event));
}

void VimController::set_hint_labels(Vector<String> labels)
{
    m_hint_labels = move(labels);
    m_hint_labels_set = true;
}

void VimController::did_focus_editable_by_user()
{
    clear_pending();
    m_hint_typed.clear();
    m_hint_labels.clear();
    set_mode(VimMode::Insert);
}

void VimController::did_blur_editable()
{
    if (m_mode == VimMode::Insert)
        set_mode(VimMode::Normal);
}

void VimController::reset()
{
    clear_pending();
    m_hint_typed.clear();
    m_hint_labels.clear();
    set_mode(VimMode::Normal);
}

void VimController::set_mode(VimMode mode)
{
    if (m_mode == mode)
        return;
    m_mode = mode;
    if (on_mode_change)
        on_mode_change(mode);
}

void VimController::clear_pending()
{
    m_count = 0;
    m_pending_sequence.clear();
}

String VimController::hint_filter() const
{
    return code_points_to_string(m_hint_typed);
}

}
