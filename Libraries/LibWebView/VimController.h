/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Function.h>
#include <AK/HashMap.h>
#include <AK/Optional.h>
#include <AK/String.h>
#include <AK/Types.h>
#include <AK/Vector.h>
#include <LibWebCommon/Page/InputEvent.h>
#include <LibWebView/Export.h>

namespace WebView {

enum class VimMode : u8 {
    Normal,
    Insert,
    Hint,
};

enum class VimHintAction : u8 {
    Activate,
    OpenInNewTab,
};

struct VimCommand {
    enum class Type : u8 {
        ScrollDown,
        ScrollUp,
        StartHints,
        ActivateHint,
        CancelHints,
        UpdateHintFilter,
        StopLoading,
        ClearScrollTarget,
        // Scrolls as the browser's own scroll key would, such as an arrow key or Page Down.
        KeyboardScroll,
    };

    Type type;
    u32 count { 1 };
    VimHintAction hint_action { VimHintAction::Activate };
    String hint_label {}; // ActivateHint / UpdateHintFilter: typed prefix
    Web::UIEvents::KeyCode scroll_key { Web::UIEvents::KeyCode::Key_Invalid }; // KeyboardScroll
};

enum class VimKeyDisposition : u8 {
    PassToPage,
    // Neither the page nor the browser gets the key, which vim keybindings keep for themselves.
    Swallow,
    // The page doesn't get the key, but the browser handles it as one the page left unhandled, for its own shortcuts.
    SwallowFromPage,
};

struct VimKeyResult {
    VimKeyDisposition disposition;
    Vector<VimCommand> commands;
};

// Pure mode and key logic for vim keybindings. It performs no IPC; the owner forwards a key to the page based on the
// returned disposition and executes the returned commands.
// NB: A key leaves hint mode with CancelHints or ActivateHint, but did_focus_editable_by_user() and reset() leave it with
//     neither. The owner hides the hints on any change away from VimMode::Hint that on_mode_change reports.
class WEBVIEW_API VimController {
public:
    AK_ALLOC_WITH_KMALLOC;

    VimMode mode() const { return m_mode; }

    VimKeyResult handle_key_event(Web::KeyEvent const&);
    // How the keydown that this keyup releases was swallowed, if it was; it forgets that key. The owner asks this even
    // while vim keybindings are off, so a release never leaks to the page.
    Optional<VimKeyDisposition> consume_swallowed_keyup(Web::KeyEvent const&);
    bool should_pass_input_method_commit() const { return m_mode == VimMode::Insert; }

    void set_hint_labels(Vector<String>);

    void did_focus_editable_by_user();
    void did_blur_editable();
    void reset();

    Function<void(VimMode)> on_mode_change;

private:
    VimKeyResult handle_normal_key_down(Web::KeyEvent const&);
    VimKeyResult handle_insert_key_down(Web::KeyEvent const&);
    VimKeyResult handle_hint_key_down(Web::KeyEvent const&);

    void set_mode(VimMode);
    void clear_pending();
    String hint_filter() const;

    VimMode m_mode { VimMode::Normal };

    // Normal mode: digits typed so far, and the keys of a partially typed multi-key binding.
    u32 m_count { 0 };
    Vector<u32> m_pending_sequence;

    // Hint mode.
    Vector<String> m_hint_labels;
    Vector<u32> m_hint_typed;
    bool m_hint_labels_set { false };
    VimHintAction m_hint_action { VimHintAction::Activate };

    // Key codes whose keydown we swallowed, so the matching keyup is swallowed the same way.
    // NB: reset() keeps these, since a key that navigates or focuses is still held down when the mode resets.
    HashMap<u64, VimKeyDisposition> m_swallowed_keys;
};

}
