# Native Vim Keybindings (v1 demo slice) Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** An opt-in vim mode for Ladybird where the browser owns every key in normal mode, with `j`/`k` scrolling, `f`/`F` hints (links, editables, scrollables), `i`/`Esc`, a per-site toggle and a mode indicator.

**Architecture:** A pure-logic `VimController` per view lives in `LibWebView` and runs in the **Hub** process, gating keys in `ViewImplementation` before they are sent to WebContent. WebContent answers two kinds of question (hint targets, activate target) and reports user-driven editable focus/blur. A new compositor message scrolls like an arrow key without dispatching a key to the page. The Qt UI only draws hint labels and the mode indicator from state Hub pushes.

**Tech Stack:** C++23 (AK/LibWeb/LibWebView/LibIPC), Rust (compositor), Qt 6, LibTest `TEST_CASE`, LibWeb text tests, `cargo test` via CMake.

**Spec:** `docs/superpowers/specs/2026-12-09-vim-keybindings-design.md` — read it first; this plan argues from it.

## Global Constraints

- **Do not build or run anything until the owner says the disk is ready.** Until then, write code and tests from reading the source; every "Run" step is deferred to Task 10 and must be marked "deferred" in your report, never "passed".
- Feature is **off by default** (`vim_keybindings_enabled = false`). With it off, behavior must be byte-for-byte today's.
- In normal mode the page receives **no** key events (keydown, keyup, keypress, input, IME commits) for the view.
- No reserved "panic key": the only escape from vim mode on a site is the site settings toggle.
- Match keys by the **character produced** (`KeyEvent::code_point`), never by physical key code, except `Esc` (`KeyCode::Key_Escape`). Owner uses a Swedish layout.
- v1 bindings exactly: `j` scroll down, `k` scroll up, `f` hints (current tab), `F` hints (new background tab), `i` insert mode, `Esc` leave insert / cancel hints / clear pending. Counts (`5j`) supported by the parser.
- Hint label alphabet: `sadfjklewcmpgh`. Hint kinds visually distinct: link/clickable, editable, scrollable.
- Settings keys: JSON object `"vimKeybindings": { "enabled": bool, "disabledSites": [string] }`; site key = `Web::content_blocking_site(url)` / `Web::canonical_content_blocking_host` (reuse, don't duplicate).
- Ladybird style: `Documentation/CodingStyle.md`, `Patterns.md`, `LibWebPatterns.md`. Commit subjects `Area: Imperative message` (e.g. `LibWebView: Add VimController`). End every commit message with `Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>`.
- Keep the diff small and isolated; no drive-by refactors.

## Review Focus

1. **Key repeat:** holding `j` sends repeated keydowns; each must scroll (no "pending sequence" swallowing repeats). → Task 2 test `repeat_keydown_scrolls_each_time`.
2. **Keyup leakage:** the keyup for a keydown the controller swallowed (e.g. the `i` that entered insert mode, or the `Esc` that left it) must not reach the page. → Task 2 test `keyup_of_swallowed_keydown_is_swallowed`; Task 4 headless test.
3. **Dead keys / IME in normal mode:** on a Swedish layout `¨` and `´` go through the input-method commit path; in normal mode with an autofocused field, nothing may be inserted. → Task 4 test `ime_commit_dropped_in_normal_mode`.
4. **Clicking a `<label>`** for a text input focuses it with `FocusTrigger::Other` today; the user expects insert mode. → Task 3 fix + test.
5. **`Esc` while loading:** in insert mode `Esc` leaves insert mode and does not stop the load; in normal mode with nothing pending it still stops loading. → Task 2 test `escape_in_normal_mode_requests_stop_loading`, Task 4 Qt change.

---

### Task 1: Settings — enabled flag and per-site disabled list

**Files:**
- Modify: `Libraries/LibWebView/Settings.h` (`SettingsObserver` ~:204-227, `SettingsData` ~:262, API ~:384-389)
- Modify: `Libraries/LibWebView/Settings.cpp` (keys ~:100, `load_from_json` ~:577, `replace_with_json` ~:662-714, `serialize_json` ~:1003, setters ~:1651-1685)
- Test: `Tests/LibWebView/TestVimKeybindingsSettings.cpp` (add to `TEST_SOURCES` in `Tests/LibWebView/CMakeLists.txt`)

**Interfaces:**
- Produces:
  - `bool Settings::vim_keybindings_enabled() const`
  - `void Settings::set_vim_keybindings_enabled(bool)`
  - `HashTable<String> const& Settings::vim_keybindings_disabled_sites() const`
  - `bool Settings::vim_keybindings_enabled_for_site(StringView site) const` — false if globally disabled; invalid host → same as global
  - `ErrorOr<void> Settings::set_vim_keybindings_enabled_for_site(StringView site, bool enabled)`
  - `virtual void SettingsObserver::vim_keybindings_settings_changed() { }`

Mirror the content blocker exactly (canonicalize with `Web::canonical_content_blocking_host`, persist, notify observers, new `changed("vimKeybindings")` line in `replace_with_json`).

- [ ] **Step 1: Write failing tests**: `default_is_disabled` (`!vim_keybindings_enabled()`, `!vim_keybindings_enabled_for_site("example.com")`); `enabled_applies_to_all_sites`; `disabled_site_is_excluded` (enable, `set_..._for_site("Example.COM.", false)` → `!enabled_for_site("example.com")`, `enabled_for_site("other.org")`); `json_round_trip` (serialize → `load_from_json` preserves both fields); `observer_notified_on_change`. Base the fixture on how existing Settings tests construct `Settings` (search `Tests/LibWebView` for one; if none, construct from JSON via the same entry point `Application` uses).
- [ ] **Step 2: Run** `ctest -R TestLibWebView` → expect FAIL (missing members). *(Deferred to Task 10 while the build gate is closed.)*
- [ ] **Step 3: Implement** per Interfaces.
- [ ] **Step 4: Run** same → PASS. *(Deferred.)*
- [ ] **Step 5: Commit** `LibWebView: Add vim keybindings settings`

---

### Task 2: VimController — pure mode and key logic

**Files:**
- Create: `Libraries/LibWebView/VimController.h`, `Libraries/LibWebView/VimController.cpp` (add to `Libraries/LibWebView/CMakeLists.txt`)
- Test: `Tests/LibWebView/TestVimController.cpp` (`TEST_SOURCES`)

**Interfaces:**
- Produces (namespace `WebView`):
  ```cpp
  enum class VimMode : u8 { Normal, Insert, Hint };
  enum class VimHintAction : u8 { Activate, OpenInNewTab };
  struct VimCommand {
      enum class Type : u8 { ScrollDown, ScrollUp, StartHints, ActivateHint, CancelHints, UpdateHintFilter, StopLoading, ClearScrollTarget };
      Type type;
      u32 count { 1 };
      VimHintAction hint_action { VimHintAction::Activate };
      String hint_label {};   // ActivateHint / UpdateHintFilter: typed prefix
  };
  enum class VimKeyDisposition : u8 { PassToPage, Swallow };
  struct VimKeyResult { VimKeyDisposition disposition; Vector<VimCommand> commands; };

  class VimController {
  public:
      VimMode mode() const;
      VimKeyResult handle_key_event(Web::KeyEvent const&);       // keydown and keyup
      bool should_pass_input_method_commit() const;              // true only in Insert
      void set_hint_labels(Vector<String>);                      // labels currently shown, for prefix matching
      void did_focus_editable_by_user();                         // → Insert (cancels hints)
      void did_blur_editable();                                  // Insert → Normal
      void reset();                                              // → Normal, clear pending/count/labels (navigation)
      Function<void(VimMode)> on_mode_change;
  };
  ```
- Rules (from spec): Normal swallows every key; Insert passes every key except `Esc` (→ Normal, swallowed); Hint swallows every key, label chars narrow, unique match → `ActivateHint` + mode Normal, no match left → `CancelHints`, `Backspace` removes one char, `Esc` → `CancelHints`. Digits `1-9` then `0-9` build a count in Normal (`0` alone is unbound). `Esc` in Normal with nothing pending → `StopLoading` then `ClearScrollTarget` (the Hub ignores `StopLoading` when not loading). `Esc` with a pending count/sequence only clears it. Keyups: swallow iff the matching keydown was swallowed (track by key code); in Insert, pass keyups whose keydown was passed.

- [ ] **Step 1: Write failing tests**: `starts_in_normal`; `j_scrolls_down_once`; `count_prefix_5j_scrolls_5`; `repeat_keydown_scrolls_each_time` (two `j` keydowns with `repeat=true` → two `ScrollDown`); `unbound_key_swallowed_in_normal`; `i_enters_insert`; `insert_passes_keys`; `escape_leaves_insert_and_is_swallowed`; `keyup_of_swallowed_keydown_is_swallowed` (keydown `i` → Insert; keyup `i` → `Swallow`); `f_starts_hints` (`StartHints`, `Activate`, mode `Hint`); `F_starts_hints_new_tab`; `hint_prefix_narrows_then_activates` (labels `{"sa","sd","f"}`: `s` → `UpdateHintFilter "s"`, `d` → `ActivateHint "sd"`, mode Normal); `hint_no_match_cancels`; `hint_backspace`; `escape_cancels_hints`; `escape_in_normal_mode_requests_stop_loading` (commands `StopLoading`, `ClearScrollTarget`); `escape_with_pending_count_only_clears_it`; `blur_returns_to_normal`; `user_focus_enters_insert_and_cancels_hints`; `reset_clears_count_and_mode`; `swedish_letters_are_plain_characters` (`å` keydown in Normal → `Swallow`, no command).
- [ ] **Step 2: Run** → FAIL. *(Deferred.)*
- [ ] **Step 3: Implement.** Binding table is a small static array `{ sequence, command }` keyed by code-point string, so later multi-key bindings (`gg`) slot in via a pending-sequence buffer that's already there.
- [ ] **Step 4: Run** → PASS. *(Deferred.)*
- [ ] **Step 5: Commit** `LibWebView: Add VimController`

---

### Task 3: WebContent — report user-driven editable focus and blur

**Files:**
- Modify: `Libraries/LibWeb/DOM/Document.cpp` (`set_focused_area`, ~:4450-4492)
- Modify: `Libraries/LibWeb/Page/Page.h` (new `PageClient` virtual next to `page_did_focus_web_authentication_field` ~:1133)
- Modify: `Services/WebContent/PageClient.{h,cpp}`, `Services/WebContent/WebContentClient.ipc` (near :292)
- Modify: `Libraries/LibWebView/WebContentPage.{h,cpp}` (handler near :2579 precedent)
- Modify: `Libraries/LibWeb/Rust/src/html/label.rs` (~:172) — label activation from a trusted click focuses with `FocusTrigger::Click`
- Modify: `Libraries/LibWeb/Internals/Internals.{idl,h,cpp}` — test hook
- Test: `Tests/LibWeb/Text/input/vim-editable-focus-notifications.html` + `Tests/LibWeb/Text/expected/vim-editable-focus-notifications.txt` (create with `./Tests/LibWeb/add_libweb_test.py vim-editable-focus-notifications Text`)

**Interfaces:**
- Produces:
  - `virtual void PageClient::page_did_change_editable_focus(bool blurred_editable, bool focused_editable_by_user) { }`
  - IPC `WebContentClient.ipc`: `did_change_editable_focus(Web::PageId page_id, bool blurred_editable, bool focused_editable_by_user) =|`
  - `WebContentPage` forwards to `ViewImplementation::did_change_editable_focus(bool blurred_editable, bool focused_editable_by_user)` (declared here, body in Task 4; give it an empty body now).
  - Internals: `internals.editableFocusLog()` returns the list of notifications recorded since the last call, as strings `"blur"` / `"focus-by-user"` (record in `Page` only in test mode).
- "Editable" = `Node::is_editable_or_editing_host()` or a `FormAssociatedTextControlElement` whose input `can_have_text_editing_cursor()` and is mutable (reuse `WebDriver::is_element_editable` if it links cleanly from DOM; otherwise inline the same checks).
- "By user" = `document().last_focus_trigger()` is `Click` or `Key` (the `web_authentication_field_received_focus` precedent at `FormAssociatedElement.cpp:342`).
- Notify once per `set_focused_area` call, after focus is updated; only when at least one flag is true.

- [ ] **Step 1: Write failing test** (expected output in order): `input.focus()` from script → nothing; `internals.click` on input → `focus-by-user`; `input.blur()` → `blur`; `internals.click` on `<label for=input>` → `focus-by-user`; script moves focus from input A to input B → `blur` only; `internals.click` on contenteditable div → `focus-by-user`; page with `<input autofocus>` → nothing.
- [ ] **Step 2: Run** `./Meta/ladybird.py run test-web -f Text/input/vim-editable-focus-notifications.html` → FAIL. *(Deferred.)*
- [ ] **Step 3: Implement** hook, PageClient → IPC → WebContentPage, label trigger fix (only when the activating event `is_trusted()`).
- [ ] **Step 4: Run** → PASS; also run `Text/input/input-click-to-unfocus.html` and `focus-shouldIndicateFocus.html` to confirm no regression. *(Deferred.)*
- [ ] **Step 5: Commit** `LibWeb+WebContent: Report user-driven focus changes of editable elements`

---

### Task 4: Hub key gate — wire VimController into ViewImplementation

**Files:**
- Modify: `Libraries/LibWebView/ViewImplementation.{h,cpp}` — own `OwnPtr<VimController>`; gate in `enqueue_input_event` (`.cpp:1574`); IME commit path (`commit_text_from_input_method` / `set_marked_text_from_input_method`); `did_change_editable_focus`; reset on top-level `on_load_start` (`begin_top_level_load`, `WebContentPage.cpp:569`); observe `vim_keybindings_settings_changed`
- Modify: `Services/Hub/HubClient.ipc` (`Hub::ViewState` :217 — add `WebView::VimMode vim_mode` and `bool vim_active`), `Services/Hub/View.cpp` (`current_state()` :744)
- Modify: `UI/Qt/WebContentView.cpp` (`keyPressEvent` :787) — when `vim_active`, skip the "Escape while loading → stop" branch and enqueue instead (Hub decides via `StopLoading`)
- Test: `Tests/LibWebView/TestVimKeyGate.cpp` (`HEADLESS_TEST_SOURCES`; pattern: `TestLinkHoverStatus.cpp`, `TestInputMethodState.cpp`)

**Interfaces:**
- Consumes: Task 1 settings API; Task 2 `VimController`; Task 3 `did_change_editable_focus`.
- Produces:
  - `bool ViewImplementation::vim_active() const` — setting on **and**, if the URL is http(s), enabled for the current top-level site. A page without a site follows the global setting alone.
  - `VimMode ViewImplementation::vim_mode() const`
  - `virtual void ViewImplementation::did_execute_vim_command(VimCommand const&)` — dispatch point Tasks 5–7 fill in. `StopLoading` → `stop_loading()` if loading. `ClearScrollTarget` → `async_clear_hint_scroll_target` (wired in Task 7 once Task 6's IPC exists).
  - When `vim_active()` is false the gate is skipped entirely (no behavior change).

- [ ] **Step 1: Write failing headless tests** (enable setting in the test's `Application` settings; page logs `keydown`/`keyup`/`input` events to a JS array read back with `run_javascript`): `autofocus_page_gets_no_keys` (`<input autofocus>`; send `a`,`j`,`Esc` → log empty, input value empty); `click_into_input_enters_insert_and_page_gets_keys` (mouse click on input → `vim_mode()==Insert`; type `ab` → value `ab`); `escape_returns_to_normal_and_is_not_delivered`; `keyup_after_i_not_delivered`; `script_blur_returns_to_normal`; `script_focus_does_not_enter_insert`; `ime_commit_dropped_in_normal_mode` (commit `¨` with autofocused input → value empty); `disabled_site_passes_keys` (site disabled → `keydown` logged); `setting_off_passes_keys`; `navigation_resets_to_normal`.
- [ ] **Step 2: Run** `ctest -R TestLibWebView` → FAIL. *(Deferred.)*
- [ ] **Step 3: Implement** gate, ViewState push (`push_state_to_ui()` on mode change), Qt Esc tweak.
- [ ] **Step 4: Run** → PASS. *(Deferred.)*
- [ ] **Step 5: Commit** `LibWebView+Hub+UI/Qt: Gate keys through VimController`

---

### Task 5: Scroll without dispatching a key (`j`/`k`, counts)

**Files:**
- Modify: `Services/Compositor/CompositorPresentationServer.ipc` (:7 neighbour)
- Modify: `Services/Compositor/Rust/src/core/messages.rs` (Stub impl ~:1070), `Services/Compositor/Rust/src/core/input.rs` (next to `handle_and_dispatch_key_event` :42)
- Modify: `Libraries/LibWebView/Application.{h,cpp}` (next to `handle_and_dispatch_key_event_in_compositor` :1714), `Libraries/LibWebView/WebContentPage.{h,cpp}` (:616 neighbour)
- Modify: `Libraries/LibWebView/ViewImplementation.cpp` (`did_execute_vim_command` for `ScrollDown`/`ScrollUp`)
- Test: inline `#[cfg(test)]` in `input.rs` (or `context_state/keys_and_pointer.rs` if `CompositorCore` can't be built in tests); headless test added to `TestVimKeyGate.cpp`

**Interfaces:**
- Produces:
  - IPC: `[RustReceiver] perform_keyboard_scroll(Web::CompositorContextId context_id, Web::KeyEvent event) =|`
  - Rust: `CompositorCore::perform_keyboard_scroll(&self, context_id, event: KeyEvent, now: MonotonicTime)` — the scroll half of `handle_and_dispatch_key_event` (end momentum, `handle_key_event`, `apply_context_update_result`, `publish_pending_async_scroll_updates`); **no** `dispatch_key_event_to_web_content`, **no** `DidDispatchInputEvent`.
  - C++: `bool Application::perform_keyboard_scroll_in_compositor(Web::CompositorContextId, Web::KeyEvent const&)`, `bool WebContentPage::perform_keyboard_scroll(Web::KeyEvent const&)`.
- `ScrollDown`/`ScrollUp` with count N sends N synthetic `ArrowDown`/`ArrowUp` keydowns (step = existing `arrow_key_scroll_distance`, 100 CSS px). If the compositor path isn't available for the page (`can_send_compositor_process_ipc` false), fall back to nothing and log once — never to sending a key to the page.

- [ ] **Step 1: Write failing tests**: Rust `perform_keyboard_scroll_scrolls_without_dispatch` (scroll offset increases; no key event dispatched — use the test stubs gated at `lib.rs:50`); headless `j_scrolls_page_and_page_sees_no_key` (tall page; `j` → `scrollY > 0` after animation settles; key log empty), `count_5j_scrolls_further_than_j`.
- [ ] **Step 2: Run** `cmake --build Build/release --target compositor_core-test` and `ctest -R TestLibWebView` → FAIL. *(Deferred.)*
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run** → PASS. *(Deferred.)*
- [ ] **Step 5: Commit** `Compositor+LibWebView: Scroll for vim keys without dispatching a key event`

---

### Task 6: WebContent — collect and activate hint targets

**Files:**
- Create: `Libraries/LibWeb/Page/HintTargets.{h,cpp}` (add to `Libraries/LibWeb/CMakeLists.txt`)
- Create: `Libraries/LibWebCommon/WebView/HintTarget.{h,ipc}` (`[ExistingCpp]` style, register with `compile_ipc` in `Libraries/LibWebCommon/CMakeLists.txt` like `DictionaryLookup.ipc` at :153)
- Modify: `Services/WebContent/WebContentServer.ipc`, `WebContentClient.ipc`, `ConnectionFromClient.{h,cpp}`
- Modify: `Libraries/LibWeb/Page/EventHandler.{h,cpp}` — keyboard scroll target override (published in `KeyboardScrollState.target`, ~:2050-2070)
- Modify: `Libraries/LibWeb/Internals/Internals.{idl,h,cpp}` — `internals.vimHintTargets()` (JSON) and `internals.activateVimHintTarget(index, newTab)`
- Test: `Tests/LibWeb/Text/input/vim-hint-targets.html` + expected

**Interfaces:**
- Produces:
  ```cpp
  namespace WebView {
  enum class HintTargetKind : u8 { Clickable, Editable, Scrollable };
  struct HintTarget { Web::UniqueNodeID node_id; HintTargetKind kind; Web::DevicePixelRect rect; bool is_link; };
  }
  ```
  - LibWeb: `Vector<WebView::HintTarget> Web::collect_hint_targets(Page&)`; `void Web::activate_hint_target(Page&, UniqueNodeID, bool open_in_new_tab)`; `void Web::clear_hint_scroll_target(Page&)`.
  - IPC: `WebContentServer.ipc` `collect_hint_targets(Web::PageId page_id, u64 request_id) =|`, `activate_hint_target(Web::PageId page_id, Web::UniqueNodeID node_id, bool open_in_new_tab) =|`, `clear_hint_scroll_target(Web::PageId page_id) =|`; `WebContentClient.ipc` `did_collect_hint_targets(Web::PageId page_id, u64 request_id, Vector<WebView::HintTarget> targets) =|`. (LibWeb takes `bool open_in_new_tab`; `VimHintAction` stays in LibWebView and Hub maps it.)
- Collection: walk the hosted focused navigable's document (and same-process child documents, offsetting rects) under `Layout::ForcedReadScope`; include an element if it has a committed box, `visible_rect_in_containing_blocks` is non-empty and intersects the viewport, it isn't inert/disabled, and the center hit-test returns it or a descendant. Clickable = `keyboard_activation_target`-style list (links, buttons, form controls, summary, `role=button|link`, elements with click listeners); Editable = Task 3's predicate; Scrollable = `could_be_scrolled_by_wheel_event` (excluding the root viewport) or an iframe whose content navigable is remote. Rect = visible part, in device pixels.
- Activation: Clickable/`Activate` → `page.handle_mousedown`/`handle_mouseup` at the rect's center (real trusted click, `FocusTrigger::Click`, so Task 3 enters insert for editables automatically); `OpenInNewTab` on a link → `EventHandler::run_activation_behavior(node, middle button)`; on non-link behaves like `Activate`. Editable → `HTML::run_focusing_steps(el, nullptr, FocusTrigger::Key)`. Scrollable → set the EventHandler keyboard scroll target override to that box and republish `KeyboardScrollState`; override cleared on navigation, by `clear_hint_scroll_target`, and when the node is gone. Unknown/stale `node_id` → no-op.

- [ ] **Step 1: Write failing test** printing targets as `kind tag#id` sorted by position: a link, a button, an `<input type=text>`, an `<input type=checkbox>` (Clickable), a contenteditable div (Editable), an `overflow:auto` div with overflowing content (Scrollable), a link scrolled out of the viewport (absent), a `visibility:hidden` button (absent), a link covered by another element (absent), a disabled button (absent). Then `activateVimHintTarget` on the scrollable and `internals.sendKey`-free check that `KeyboardScrollState` target changed (expose via the same Internals hook as a string), and on the text input → `document.activeElement === input`.
- [ ] **Step 2: Run** `./Meta/ladybird.py run test-web -f Text/input/vim-hint-targets.html` → FAIL. *(Deferred.)*
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run** → PASS. *(Deferred.)*
- [ ] **Step 5: Commit** `LibWeb+WebContent: Collect and activate vim hint targets`

---

### Task 7: Hint mode end to end — labels in Hub, overlay in Qt

**Files:**
- Create: `Libraries/LibWebView/VimHintLabels.{h,cpp}`
- Modify: `Libraries/LibWebView/ViewImplementation.{h,cpp}` (`StartHints` → `collect_hint_targets` request, pending-request map like `m_pending_selected_text_requests`; labels → `VimController::set_hint_labels`; `UpdateHintFilter`/`ActivateHint`/`CancelHints`; cancel hints on wheel input and on load start)
- Modify: `Services/Hub/HubClient.ipc` + `Services/Hub/View.cpp` — `view_vim_hints_changed(u64 view_id, Vector<WebView::VimHintLabel> labels, String typed_prefix) =|` (empty vector = hide)
- Create: `UI/Qt/VimHintOverlay.{h,cpp}`; Modify: `UI/Qt/HubConnection.{h,cpp}`, `UI/Qt/RemoteView.{h,cpp}`, `UI/Qt/WebContentView.{h,cpp}`, `UI/Qt/CMakeLists.txt`
- Test: `Tests/LibWebView/TestVimHintLabels.cpp` (`TEST_SOURCES`); headless cases in `TestVimKeyGate.cpp`

**Interfaces:**
- Consumes: Task 2 commands, Task 6 IPC and `HintTarget`.
- Produces:
  - `Vector<String> WebView::generate_vim_hint_labels(size_t count, StringView alphabet = "sadfjklewcmpgh"sv)` — prefix-free, all labels as short as possible, earlier targets (top-left first) get the shorter labels.
  - `struct WebView::VimHintLabel { String label; WebView::HintTargetKind kind; Web::DevicePixelRect rect; }` (IPC-encodable, same `.ipc` as `HintTarget`).
- Overlay: a floating surface (`WebContentView::add_floating_surface`, the FindInPageWidget precedent — **not** `overlays()`, which stops page presentation). Transparent for mouse input; draws one pill per label at the rect's top-left, mapping device → logical pixels with `devicePixelRatio()`; typed prefix dimmed; three styles by kind (exact colours are the builder's call; legible in light and dark).

- [ ] **Step 1: Write failing tests**: labels — `zero_targets`, `fewer_than_alphabet_single_char`, `prefix_free_for_100`, `shortest_possible_for_200`; headless — `f_then_label_follows_link` (two links; `f`, type the first label → navigates to first link's href), `f_on_input_enters_insert`, `F_opens_background_tab` (new web view requested, current URL unchanged), `escape_cancels_hints_and_hides_labels`, `wheel_cancels_hints`.
- [ ] **Step 2: Run** → FAIL. *(Deferred.)*
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run** → PASS. *(Deferred; overlay drawing is verified manually in Task 10.)*
- [ ] **Step 5: Commit** `LibWebView+Hub+UI/Qt: Add vim hint mode`

---

### Task 8: Chrome — settings page, site toggle, mode indicator

**Files:**
- Modify: `Libraries/LibWebView/WebUI/SettingsUI.{h,cpp}` (`register_interfaces` :82 — `"setVimKeybindingsEnabled"`, `"setVimKeybindingsEnabledForSite"`; override `vim_keybindings_settings_changed` → `broadcast_settings_change()`)
- Modify: `Base/res/ladybird/about-pages/settings.html` (switch + disabled-sites list; place it in the most fitting existing tab, likely `browsing-behavior`), Create: `Base/res/ladybird/about-pages/settings/vim-keybindings.js` (copy `blocking.js` row builder / `loadSettings`), `<script>` include ~:1846
- Modify: `UI/Qt/SiteSettingsPopover.{h,cpp}` (new row after the content-blocking row, cpp ~:264; `Function<void(bool)> on_vim_keybindings_toggle`; state from `Site`), `UI/Qt/Tab.cpp` (`show_site_settings_popover` :1695 — write `set_vim_keybindings_enabled_for_site`, no reload needed)
- Modify: `UI/Qt/LocationEdit.{h,cpp}` — `m_vim_mode_indicator` (text pill like `m_zoom_indicator_button`, :412) showing `NORMAL`/`INSERT`/`HINT`, hidden when `!vim_active`; positioned in `update_trailing_item_positions` (:1174), margin in `trailing_text_margin` (:1228); click → `on_site_settings_requested`
- Modify: `UI/Qt/Tab.cpp` — update indicator from `ViewState.vim_mode`/`vim_active`

**Interfaces:**
- Consumes: Task 1 settings API; Task 4 `ViewState.vim_mode`, `vim_active`.
- Site row hidden when the global setting is off; disabled (greyed) and shown on for non-http(s) pages, which follow the global setting, reusing `explanation_for_page_without_site`.

- [ ] **Step 1:** No automated UI tests exist for these Qt widgets; write the manual checks into Task 10's checklist instead. For SettingsUI, add a case to `TestVimKeybindingsSettings.cpp` only if SettingsUI handlers are reachable without a WebUI page; otherwise manual.
- [ ] **Step 2: Implement.**
- [ ] **Step 3: Commit** `UI/Qt+LibWebView: Add vim keybindings settings and mode indicator`

---

### Task 9: Cross-process iframes as one scrollable hint (stretch)

**Files:** `Libraries/LibWeb/Page/HintTargets.cpp`, possibly `Libraries/LibWebView/ViewImplementation.cpp`

Remote iframes are already listed as Scrollable by Task 6. Activation must make the iframe's own process own keyboard scrolling: focus it via `run_focusing_steps(iframe, nullptr, FocusTrigger::Key)` (which calls `request_focusing_steps_for_remote_navigable`) and confirm `perform_keyboard_scroll` reaches the compositor context of the focused navigable. **If that routing isn't straightforward from reading the code, stop: drop remote iframes from collection, note it in the demo write-up as future work, and commit nothing for this task.**

- [ ] **Step 1:** Add headless test `scrollable_hint_into_cross_site_iframe_scrolls_it` (needs two origins; check how existing site-isolation tests set that up).
- [ ] **Step 2–4:** Implement, run (deferred), commit `LibWeb+LibWebView: Let vim scroll keys reach a hinted cross-site iframe`.

---

### Task 10: Build gate, full verification, demo checklist

**Only start when the owner says the disk is ready.**

- [ ] **Step 1:** `./Meta/ladybird.py build` (Release). Fix compile errors task by task, amending each task's commit (`git commit --fixup` + `git rebase --autosquash master` without `-i`: use `GIT_SEQUENCE_EDITOR=:`).
- [ ] **Step 2:** Run every deferred step in order: `ctest -R TestLibWebView`, `cmake --build Build/release --target compositor_core-test`, `./Meta/ladybird.py run test-web -f Text/input/vim-*`. Then the full `./Meta/ladybird.py test` to check for regressions with the feature off. Report real output.
- [ ] **Step 3: Manual demo checklist** (`./Meta/ladybird.py run`): enable in `about:settings`; site with autofocused search (e.g. a search engine homepage) → `j`/`k` scroll, typing does nothing; click the field → INSERT shown, typing works, `Enter` → NORMAL; `f` on a long article — labels appear instantly, three styles visible, follow a link, `F` opens background tab; `f` into a scrollable sidebar then `j`; Swedish `å`, `¨`, `´` in normal mode do nothing; toggle off for a game site via the indicator → page gets `Esc`; feature off → everything as before.
- [ ] **Step 4:** Write `docs/superpowers/demo/2026-vim-keybindings-demo.md`: what it does, why native (the add-on problems), architecture in five lines, the diff stat, known gaps, planned keys. Record a short screen capture for the Discord post (owner does the recording).
- [ ] **Step 5: Commit** fixups and the demo notes.
