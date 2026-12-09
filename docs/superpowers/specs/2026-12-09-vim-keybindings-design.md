# Native vim keybindings for Ladybird — design

Status: draft for approval · 2026-12-09 · branch `vim-keybindings`

## Why

The owner of this project browses with vim keys and has done so since Vimperator/Pentadactyl. Today that means a
Firefox add-on (Vimium), which is slow and unreliable in exactly the ways an add-on can't fix:

- Pages that auto-focus a text input steal every key, so the bindings stop working.
- Page shortcuts conflict with the bindings (the current Vimium config carries ~30 per-site exclusion rules).
- Hint mode is sluggish because it runs as injected JavaScript.

Ladybird lets this live in the browser itself, at the C++ level, where the browser — not the page — decides who
gets a key. The goal is a **first-class, opt-in vim mode** good enough to show the Ladybird maintainers.

### Delivery reality

Ladybird does not accept pull requests from non-maintainers (`CONTRIBUTING.md`). So the deliverable is:

1. A small, clean, self-contained implementation on a fork branch that a maintainer could read in one sitting.
2. A short demo (video/GIF + write-up) posted as a **design discussion** on the Ladybird Discord.
3. If they don't adopt it, the fork is kept rebased on `master` and the planned keys are added over time.

## The model (what "fully in control" means)

- **Off by default.** Nothing changes for anyone who doesn't enable it in `about:settings`.
- **Normal mode** is where you start. The browser owns *every* key. The page receives no key events at all —
  not keydown, not keyup, not input — even if it has focused a text field. Unbound keys are swallowed, not passed on.
  Application shortcuts that Qt handles before the view (Cmd/Ctrl menu shortcuts like new tab, focus address bar)
  keep working as today. *(Builder's note: verify which of these reach the view at all.)*
- **Insert mode**: every key goes to the page exactly as Ladybird does today, until `Esc`. `Esc` is the only key the
  browser takes back in insert mode, and it is not delivered to the page.
- **Entering insert mode** happens only by user action:
  - pressing `i` (or `gi`, later),
  - clicking into an editable element with the mouse,
  - picking an editable element with a hint.
  A page focusing an element on its own (autofocus, `element.focus()`) **never** enters insert mode. The page may
  still move focus and show a caret; it just doesn't get keys.
- **Leaving insert mode** (owner's rule: *keyboard ownership follows the focused field*):
  - `Esc`;
  - **the focused editable element is blurred, for any reason**: the user clicked elsewhere, the page blurred it
    (e.g. after Enter in a search box), the element was removed, or focus moved to something non-editable;
  - in insert mode, focus moving from one editable element to another (e.g. Tab between form fields) keeps insert
    mode, since the user is driving it.
  The page can never put you *into* insert mode, but can always let you out — the safe direction.
- **Navigation**: (my call) a full top-level navigation returns the tab to normal mode. Same-document navigations
  (`pushState`, fragment changes) do not change the mode by themselves; the blur rule covers the common case of a
  single-page app's search box. Mode is per tab.
- **Turning it off for a site**: there is *no* reserved key — any key might be needed by some page (games need
  `Esc` too). Instead the **existing site settings popover in the address bar** (`Tab::show_site_settings_popover`,
  `UI/Qt/Tab.cpp`) gets a "Vim keybindings" toggle for the current site. When off for a site, that site behaves as
  if the feature were disabled. The site list is visible/editable in `about:settings`. A page without a site — the
  browser's own pages (`about:settings`, `about:blank`, the new-tab page), `file:` URLs — follows the global setting
  alone: the bindings work there whenever they're on, and the popover offers no toggle that can't be saved.
- **Mode indicator** (my call): a small, unobtrusive indicator in the address bar showing `NORMAL` / `INSERT` / off,
  so the user always knows who owns the keys. Clicking it opens the same site settings popover.

## Scope

### v1 — the demo slice (build this)

| Key | Action |
|---|---|
| `j` / `k` | Scroll down / up one step |
| `f` | Hint mode: activate in current tab |
| `F` | Hint mode: open link in new background tab |
| `i` | Enter insert mode |
| `Esc` | Leave insert mode / cancel hint mode / clear pending keys |

Plus: the global setting, the per-site toggle in the site settings popover, the mode indicator, and the
normal/insert key gate described above.

Count prefixes (`5j`) and multi-key sequences are **designed in** from day one (the key-sequence parser supports
them) even though v1 only binds single keys, so later keys don't require reworking the parser.

### Hint mode

- On `f`, the page process returns all **hint targets** in the visible viewport, each with a kind:
  - **link / clickable** (links, buttons, elements with click handlers or interactive roles, form controls),
  - **editable** (text inputs, textareas, contenteditable),
  - **scrollable** (scroll containers and iframes that can scroll).
- The UI draws labels over the page. Each kind has a visually distinct label style so a scrollable area is never
  mistaken for a link (e.g. different color/shape — exact look left to the builder, readable in light and dark).
- Labels use home-row characters (Vimium-style alphabet, e.g. `sadfjklewcmpgh`), shortest labels first.
  *(The builder picks the exact algorithm; it must not depend on the user's keyboard layout producing ASCII —
  the owner types on a Swedish layout.)*
- Typing narrows the labels; a unique match activates immediately. `Esc` cancels. `Backspace` undoes one char.
- Activation by kind:
  - link/clickable → a real click on the element (`f`), or open the link in a new background tab (`F`; for
    non-links `F` behaves like `f`).
  - editable → focus the element and **enter insert mode**.
  - scrollable → make it the **scroll target** for `j`/`k` in this tab, until `Esc` or another scrollable is picked
    or the page navigates. Visually mark the selected container briefly.
- Speed is the point: the target collection is native C++ over the layout tree, not JavaScript, and the overlay is
  drawn by the UI process. Target: labels visible within one frame on typical pages.

### Planned later (designed for, not built in v1)

Defaults, all overridable:

- Scrolling: `h`/`l`, `gg`/`G`, `Ctrl-d`/`Ctrl-u` half page, `Ctrl-e`/`Ctrl-y` one line.
- Page: `r` reload, `R` hard reload (bypass cache), `yy` copy URL, `gi` first text input.
- URL: `gu` up one path level, `gU` site root, `ga`/`gx` increment/decrement the last number in the URL
  (with count: `5ga`).
- History/tabs: `H`/`L` back/forward, `J`/`K` previous/next tab, `x`/`X` close/restore tab, `t` new tab,
  `yt` duplicate tab, `o` focus address bar.
- Find: `/`, `n`, `N`. Marks: `m`, `'`. `?` help listing all bindings.
- Next/previous page by link-text patterns (owner uses Swedish patterns: `nästa`, `vidare`, `bakåt`, `tillbaka`).
- Pin / mute tab, move tab left/right.

**User key config file**: a plain-text file in the Ladybird config directory using Vimium's
`map <key> <command>` / `unmap <key>` syntax, so the owner can paste their existing block. User mappings override
defaults and are never touched by updates. Defaults ship only the defaults — the owner's personal remaps
(`a`/`s` scroll, `q`/`w` tabs, `-` find, `<`/`>` history, `d`/`u` half page, etc.) live in their file.
Command names follow Vimium's where one exists (`scrollDown`, `nextTab`, `goBack`, …).

### Non-goals

- WebExtension compatibility or running Vimium itself.
- Visual mode, caret mode, an ex `:` command line, scripting/rc logic beyond `map`/`unmap` — maybe someday, not now.
- Changing behavior for users who haven't enabled the setting.

### Anti-goals (would make this a failure even if it "works")

- Any path where a page can receive a key in normal mode, or steal the bindings by focusing something.
- Implementing hints or the gate via injected JavaScript.
- A sprawling diff that a maintainer can't review in one sitting.
- A reserved "panic key" taken away from all pages.

## Approaches considered

- **A. Mode logic in the UI process; WebContent only answers questions — chosen.** A platform-neutral
  controller in `LibWebView` owns modes, key sequences and counts. The Qt view consults it before forwarding any
  key (the hook already exists: `WebContentView::keyPressEvent`, `UI/Qt/WebContentView.cpp:787`, where the node
  picker and compositor layer picker already swallow keys). WebContent gets new messages to list hint targets and
  activate one. The UI draws the hint overlay. Most plumbing (UI → Hub → WebContent), but it fits Ladybird's
  architecture, keeps the sandboxed renderer dumb, and makes "the page never sees the key" true by construction.
  Chosen by the owner.
- **B. Gate inside WebContent, hints painted into the page.** Less plumbing and cross-process iframes nearly free,
  but mode state is split across renderers, every key round-trips before acting, and browser features would live
  in the sandboxed renderer. Rejected.
- **C. UI process plus injected JavaScript for hints.** Fastest to hack, but reproduces the add-on's slowness and
  page interference. Rejected.

## How it fits the code (approach A)

Process path: **UI** (Qt, `UI/Qt`) ↔ **Hub** (`Services/Hub/HubServer.ipc`, `HubClient.ipc`) ↔ **WebContent**
(`Services/WebContent/WebContentServer.ipc`, `WebContentClient.ipc`), plus the **Compositor**
(`Services/Compositor`, Rust). The node picker (`view_node_picker_*` in `HubServer.ipc`,
`ViewImplementation::start_node_picker`) is the end-to-end template to copy.

> **Correction after code research:** `WebView::ViewImplementation` runs in the **Hub** process (`Hub::View`
> derives from it), not in the Qt UI process, which only holds a proxy (`UI/Qt/RemoteView`). So the controller and
> the key gate live in Hub. This keeps the spirit of approach A — the browser, not the page, decides — and makes the
> logic UI-toolkit-independent and testable with the existing headless harness. The Qt UI only draws hint labels
> and the mode indicator from state Hub pushes to it.

- **Controller** (`Libraries/LibWebView`, new, e.g. `VimController`): one per view. Holds mode
  (normal/insert/hint/disabled), pending key sequence and count, the scroll target, and the binding table.
  Pure logic, unit-testable without a window. `ViewImplementation` owns it.
- **Key gate** (Hub: `ViewImplementation::enqueue_input_event`, plus the input-method commit path): asks the
  controller first. In normal/hint mode the event is consumed and never enqueued. In insert mode it flows as today,
  except `Esc`.
- **Focus → mode** (WebContent → UI notifications, relayed by Hub): WebContent reports
  (a) an editable element gained focus *as a result of user input* (mouse click, or Tab in insert mode) → enter
  insert mode; must not fire for script-initiated focus (`autofocus`, `element.focus()`);
  (b) the focused editable element lost focus *for any reason* → leave insert mode.
  The UI never needs to know what is under the mouse.
- **Hint targets** (new WebContent message, relayed by Hub): returns `{ id, rect in viewport device pixels, kind,
  is_link, href? }` for visible targets. Implemented in WebContent over the layout/paintable tree. Activation
  message takes `{ id, action }` and performs a trusted click / focus / sets scroll target. Ids are only valid for
  one hint session; stale ids fail safely.
- **Scrolling without the page seeing a key**: the compositor's existing keyboard scroll
  (`handle_and_dispatch_key_event` in `Services/Compositor/Rust/src/core/input.rs`) also dispatches the key event
  to the page, so `j`/`k` must not go through it as fake arrow keys. Add a compositor message such as
  "scroll by delta in this box (or the default box)", reusing the compositor's existing smooth/momentum scroll
  machinery, that dispatches no key event. The page sees only the resulting `scroll` events, as with any user scroll.
- **Overlay** (`UI/Qt`, new widget over the view): draws hint labels. `ScreenshotSelectionOverlay` is the
  precedent for an overlay on `WebContentView`. Must track scroll/resize (simplest: cancel hint mode on scroll).
- **Settings** (`Libraries/LibWebView/Settings.{h,cpp}`): `vim_keybindings_enabled` (default false) and
  `vim_keybindings_disabled_sites`, modelled exactly on the content blocker's `enabled` +
  `disabled_sites` + `*_enabled_for_site` (same file). Exposed in `about:settings`
  (`Base/res/ladybird/about-pages/settings/*.js`, `Libraries/LibWebView/WebUI/SettingsUI.cpp`) and in
  `SiteSettingsPopover`.
- **Cross-process iframes** (my call for v1): hints are collected from the top-level document's process and any
  same-process iframes. A cross-process iframe appears as one **scrollable** hint (so you can still `f` into it
  and scroll it); hinting links *inside* it is deferred.

## Testing

- Unit tests for the controller: mode transitions, key sequences, counts, `Esc` behavior, disabled sites.
- LibWeb tests (`Tests/LibWeb`) for hint-target collection: kinds, visibility clipping, scrollable detection.
- A test that a page with `autofocus` and a keydown listener receives **no** key events in normal mode, using the
  existing headless harness (`Tests/LibWebView/HeadlessTest.*`). Also: blur by script returns to normal mode;
  script focus does not enter insert mode.
- Manual demo checklist on real sites, including ones from the owner's old exclusion list (Google Docs, Miro,
  a browser game) to show the site toggle.

## Left to the builder

- Exact class/file names, IPC message names and shapes.
- Hint label alphabet/algorithm, overlay visuals (within the "kinds look distinct" rule).
- Scroll step size for `j`/`k` (match the arrow-key step).
- Mode indicator's exact look and placement in the address bar.
- How to split the work into reviewable commits (Ladybird style: one logical change per commit, `Area: Message`).
- Follow `Documentation/CodingStyle.md`, `Patterns.md`, `LibWebPatterns.md`.

## Constraints

- Build machine: macOS, Xcode 26+. Disk is ~97% full; the owner is freeing space. **Do not build until the owner
  says so.** Until then, work proceeds by reading the code, static reasoning, and writing code and tests that will
  be compiled and run once building is allowed. The plan must put the first build (and fixing what it surfaces) as
  an explicit step, not assume earlier steps compiled.
- Upstream moves daily; keep the diff small and isolated to rebase easily.
