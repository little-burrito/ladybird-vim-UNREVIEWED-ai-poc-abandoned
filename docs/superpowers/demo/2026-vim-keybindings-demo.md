# Native vim keybindings for Ladybird: design proposal and demo

> [!WARNING]
> **Experimental, AI-written proof of concept. Unreviewed and unmaintained.** Claude (an AI model) wrote all of this
> code. The fork's owner has not read or reviewed it and does not plan to work on it further. It exists only to show
> the idea. Don't build on it or rely on it.

This is an opt-in vim mode built into the browser at the C++ level, the way Vimperator/Pentadactyl used to be, not as
an extension. It is **off by default**, and with it off Ladybird behaves like upstream. It lives on the
`unreviewed-ai-poc-vim-keybindings` fork branch, ready for a design discussion.

## What it does

| Key | Action |
|---|---|
| `j` / `k` | Scroll down / up. Counts work (`5j`) |
| arrows, PgUp/PgDn, Home/End, Space | Scroll as usual, also in Normal mode |
| `f` | Hints: click the element, focus the field, or pick a scroll box |
| `F` | Hints: open the link in a new background tab |
| `i` | Insert mode: keys go to the page |
| `Esc` | Back to Normal mode. Also cancels hints and pending counts |

- **Normal mode: the browser owns every key.** A page that autofocuses a search field does not steal `j`. The page
  never sees the keys vim consumes.
- **It works on every page,** including `about:settings`, `about:blank`, the new-tab page and local files. Pages
  without a site follow the global switch.
- **Insert mode only comes from the user:** a click, `i`, or a hint on a field. Autofocus never counts. Esc or blur
  returns to Normal mode.
- **Hints cover links, text fields, scroll boxes and iframes,** and each kind has its own label style. Picking a
  scroll box flashes it briefly and makes it the target for `j`/`k`. Hint targets are collected natively from the
  layout tree, and the UI draws the overlay.
- **Settings:** a global switch in `about:settings`, a per-site toggle in the site settings popover, and a
  Normal/Insert pill in the location bar.

## Why native

As an extension, vim keys lose to pages: an autofocused input takes every key, page shortcuts clash (my Vimium
config has about 30 per-site exclusions), and hints are slow injected JavaScript. In the browser, the browser decides
who gets a key before the page does.

## Architecture in five lines

1. `WebView::VimController` (pure, unit-tested) is a mode and key-sequence state machine. Counts and multi-key
   sequences are supported from day one.
2. `ViewImplementation` gates every key event: Normal-mode keys never reach WebContent, and other keys pass through
   unchanged.
3. WebContent reports focus changes the user caused, so Insert mode follows clicks and not autofocus, and it collects
   hint targets.
4. Scrolling goes through the compositor's keyboard scroll path. When the compositor has no usable scroll state (for
   example just after a load), it reports back and WebContent's own browser keyboard scroll takes over.
5. Qt draws the hint overlay and the mode pill. Settings live in `WebView::Settings`, alongside the existing per-site
   settings.

## Size

About 2,550 lines of code and 1,750 lines of tests over 89 files, in 29 commits. By area:

- LibWebView: ~1,000
- LibWeb: ~565 (hint targets, user-focus reporting)
- UI/Qt: ~430
- Compositor: ~280
- Settings page: ~70
- WebContent/Hub/IPC: ~150

Tests: `TestVimController`, `TestVimHintLabels`, `TestVimKeybindingsSettings`, `TestVimKeyGate` (which drives a real
WebContent), compositor unit tests, and `Text/input/vim-*` test-web pages. The full `./Meta/ladybird.py test`
suite passes.

## Known gaps

- Esc does not stop middle-click autoscroll.
- Ctrl/Cmd+Up/Down no longer scroll in Normal mode.
- Links inside cross-process iframes get no hints, though the iframe itself can be picked and scrolled.
- Click listeners on html/body covering 90% or more of the viewport are skipped as hint targets, so some modal
  backdrops get no hint.
- When Esc leaves fullscreen, a pending count is kept.
- A crash in a cross-process iframe does not reset Hint mode.
- Insert mode is not entered for a remote iframe that already has focus.
- Held-down `j` may look choppy, and hints click without a hover first.
- The pill uses a generic icon and does not fade.
- Esc then `j` within a frame of a DOM change can, rarely, still scroll a stale target, because the stale-state
  barrier is asynchronous.

## Planned keys (designed for, not built)

- **Scrolling:** `h`/`l`, `gg`/`G`, `Ctrl-d`/`Ctrl-u`, `Ctrl-e`/`Ctrl-y`.
- **Page:** `r`/`R` reload, `yy` copy URL, `gi` first input.
- **URL:** `gu`/`gU` up a level / site root, `ga`/`gx` increment/decrement the last number in the URL.
- **History and tabs:** `H`/`L` back/forward, `J`/`K` previous/next tab, `x`/`X` close/restore tab, `t` new tab,
  `o` focus the address bar.
- **Find and marks:** `/`, `n`, `N`, marks, and `?` for help.
- **Next/previous page** by link-text patterns.
- **A user key config file** with Vimium's `map`/`unmap` syntax. Personal remaps go there and never into the
  defaults.

## Demo

A screen capture is to come. It will show:

1. An autofocused search page where `j` still scrolls.
2. `i`, typing, then Esc.
3. `f` hints for each kind, with a picked scroll box.
4. `F` opening a background tab.
5. The per-site toggle.
