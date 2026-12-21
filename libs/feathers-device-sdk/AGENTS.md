# Adopting the Feathers opt-in in a plugin: notes for coding agents

You are adding Feathers support to a CLAP or VST3 plugin, so that when Feathers hosts it, the plugin's own editor
shows Feathers' modulation on its own controls and the user can assign modulation from inside it. This file is a
checklist. The source of truth is the guide, [`docs/sdk/opt-in-level-1.md`](../../docs/sdk/opt-in-level-1.md): read
it before you write code, and prefer it wherever the two seem to differ.

Everything here is MIT-licensed. Do not copy anything from Feathers itself (`src/`, which is GPL-3.0-or-later): a
plugin needs only the headers or the crate in this directory.

## 1. Choose what to adopt

| Part | Status | Use it? |
|---|---|---|
| Level 1: the host's modulation display, a click to assign, a drag to set the amount. Id `com.owletrecords.opt-in.param-mod-display.v1` | **Stable** | Yes. This is what this file is about. |
| Level 1 over VST3 (`include/guest/param_mod_display_vst3.h`) | **Draft**: its id ends in `vst3-draft<n>` and may change | Only if you accept rebuilding when it changes. Do not ship against it yet. |
| Levels 2 and 3: a plugin's own modulation outputs; controls declared by key | **Alpha**: ids end in `.draft/<n>`, no fallback for an older draft | No, not for a shipping plugin. Level 1 does not need them. |

"Stable" means the host keeps answering the v1 id through the 0.x line and one major version after. Its tables
only ever grow at the end; a change of meaning becomes a new id, never an edit of this one.

## 2. Choose a road

- **C or C++**: `include/guest/param_mod_display.h` (the contract), `param_mod_display_guest.h` (readers and the
  hand calls), and optionally `param_mod_display_draw.h` (drawing helpers for a rotary control). Header-only, C99
  for the contract.
- **Rust**: the `optin-guest` crate in `rust/optin-guest`. It has no dependencies and no framework: give it the
  host's `get_extension` and it does the rest. Your framework must let the plugin reach the CLAP host and look up a
  host extension; if it does not, that is the first thing to solve, not something to work around.

## 3. Wire it in

1. **At init, on the main thread**, ask the host for the table (C++: `optin_param_mod_display_from_clap(host)`;
   Rust: `HostDisplay::find`). Null or none means the host offers nothing.
2. **Build the "no extension" case first** and prove the plugin looks and behaves exactly as it did before.
3. **Each frame**, poll `generation`; when it moved, re-read the record for each parameter you draw, by its CLAP
   parameter id.
4. **Draw**: a ring or band for the reach, a glow while the host is assigning (strongest where a click would bind),
   and the modulated value if the record has one. Use the host's colours from the table.
5. **The hand**, exactly as the guide's "What your editor must do with the hand" says:
   - on a press, call `assign_click` first; if it returns true the press is the host's: start no edit, send no
     gesture;
   - if you support setting the amount by dragging, call `assign_drag` with BEGIN, MOVE and END, with `travel` as
     a share of the range the control shows, in the control's own drag direction and distance; if BEGIN returns
     true, move no value for that drag;
   - do not watch the host's suspend key yourself; obey the flags and the answers;
   - if your control is drawn from the record's `base`, say so once per parameter with `draws_from_base`, and then
     never move the control from a value event while a hand is on it, and output only what the hand sets.

## 4. Rules that break plugins

- Never call any of it from the audio thread. Every call is for your editor's own thread.
- Read only entries that lie inside the table's `size` and are not null; the helpers and the crate do this for you,
  so use them and do not hand-roll the struct reads.
- Do not edit the layout of any header you vendor. If you copy the headers into your tree, copy them unchanged.
- Do not output a value you were sent back to the host as if the hand had set it.
- A plugin with no host extension must be byte-for-byte the plugin it was: same drawing, same behaviour.

## 5. Verify

- **Without Feathers**: copy the fake host from `rust/optin-guest/tests/behaviour.rs` to test your drawing and click
  paths; `cargo test --manifest-path rust/optin-guest/Cargo.toml` runs the crate's own behaviour and layout checks.
- **Compiled references**: `example/optin_level1_uptake.cpp` and `rust/optin-guest/examples/uptake.rs` are the
  code the guide quotes, and the repository's build checks the guide against them.
- **A whole plugin**: `examples/guest-demo` (a small CLAP tremolo with its own editor). Everything it adds for the
  opt-in is in `uptake.h`, and it builds without it as a plain plugin.
- **A minimal guest**: `tests/fixtures/clap_probe` asks a host for the extension and reports what it was given;
  read it for the exact call order.
- **In Feathers**: switch hosting on in Feathers' settings (it is experimental and off by default), load your plugin
  in a chain, arm a modulation source, and check the glow, the reach, a click and a drag.

## 6. Licence

The headers and the crate are MIT, each file carrying its SPDX line. A plugin that talks to Feathers only through
CLAP, VST3 and these headers is covered by the additional permission in [`LICENSE-EXCEPTION.md`](../../LICENSE-EXCEPTION.md);
its own licence remains its own.
