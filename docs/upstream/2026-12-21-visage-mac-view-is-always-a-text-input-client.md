# visage macOS: the plugin view is always a text-input client, so macOS draws its Caps Lock HUD over the editor

**Filed:** not yet — needs the maintainer's go (see `docs/upstream/README.md`).
**Status here:** worked around in the fork (below). **REVISIT** — see the last section.

**Repo:** github.com/VitalAudio/visage, `visage_windowing/macos/windowing_macos.mm`

---

## Summary

Since `836247b` ("Fixed IME, dead key and accent menu text input on macOS", 2026-10-19) `VisageAppView`
conforms to `NSTextInputClient` and accepts first responder for its whole life. While it is first
responder, macOS treats the plugin window as a live text field, so toggling Caps Lock draws the system's
Caps Lock indicator over the editor. Observed in Bitwig on macOS with Feathers; Serum and Bitwig's own
views, which are not text-input clients, do not show it. Any visage plugin on macOS presumably does the
same (not checked on stock visage).

## Why it shows over a knob

The HUD is anchored to the client's caret. `firstRectForCharacterRange:` returns `text_input_screen_position`,
which `mouseDown:` sets to the mouse location. So the indicator appears wherever the user last clicked or
dragged, typically a knob, and not at all if nothing has been clicked (a plugin with no controls never shows
it). Inferred from the code, not observed.

## What did not work

Overriding `-inputContext` to return `nil` unless a text field is being edited. It removed the popup,
and it made the host's own tooltips for elements *behind* the plugin window show above it, as if the
plugin window were transparent to the host's mouse tracking. Confirmed by A/B (override on: popup gone,
tooltips through; override off: popup back, tooltips gone). Mechanism not found. The likely cause is that
the view still conforms to `NSTextInputClient` while reporting no context, an inconsistent state.

## What the fork does now (visage `2a413d1`)

`-syncInputContext` calls `[context deactivate]` at rest and `[context activate]` while
`hasActiveTextEntry()` or marked text. It runs from `updateFocus`, `keyDown:` (before and after),
`flagsChanged:`, and `mouseDown:`/`mouseUp:`. Caps popup gone, tooltips not showing through, typing in
text fields still works (tested by hand in Bitwig; not covered by an automated test).

## REVISIT

The deactivate-at-rest patch works but is not the design we would choose. Two cleaner routes, neither tried:

1. **A separate text-input view.** The main view stops conforming to `NSTextInputClient`. A small hidden
   view that does conform takes first responder only while a text field is edited and hands it back.
   IME, dead keys and the accent menu keep working. Needs a focus handoff that does not fire
   `handleFocusLost` (`resignFirstResponder` and `updateFocus` would have to treat the proxy as part of
   the main view). The earlier worry that a non-conforming view reproduces the tooltip problem is
   unproven: a non-conforming view is the ordinary state of most plugin windows.
2. **No text input client at all** (the design before `836247b`): simplest, but text fields lose IME,
   dead keys and the accent menu.

Replacing the patch is local: `-syncInputContext` and its call sites live in `windowing_macos.mm` only,
and nothing else depends on them except `Window::hasActiveTextEntry()`, which exists anyway.

## Where it is

Pushed 2026-12-21 to `owlet-labs/visage` as the branch `feathers-mac-no-idle-text-context` (`62f3b40`, then
`2a413d1`, on top of `fe6440b`). Both commits are kept, abandoned nil-context one included, because the
gitlinks in `d3d33449` and `b642983a` name them and must stay resolvable. `feathers-vendor`, which
`docs/upstream/README.md` calls the living branch, is stale on the fork (2026-10-06, `cae3839`, 622
commits behind and not an ancestor), so it was not used. The pinned `fe6440b` is on
`feathers-v1-mac-drag-url` and the `feathers-xdnd-*` branches. If the fork has a new living branch, merge
this one into it.
