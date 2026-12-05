# Opt-in level 1: parameter modulation display

For a plugin developer. Level 1 lets a host tell your plugin how each of your parameters is being modulated, so your own editor can draw it on your own controls, and lets the user pick a parameter in your editor while the host is assigning a modulation source. It is stable: see "What stable promises" below.

## What it gives you

For each parameter id, a record:

- **mapped**: a host control drives this parameter.
- **modulated** and the **reach**: how far the host's modulation can move it, as a signed offset from the base, in your parameter's units (`reach_lo`, `reach_hi`) and as fractions of its declared range (`reach_lo_norm`, `reach_hi_norm`). The usual drawing is a ring or a band over the control, from the base plus the low end to the base plus the high end.
- **assigning** and **assignable**: the host is waiting for the user to pick a parameter, and a click on this one would bind it. The usual drawing is a glow.
- optionally the **base** value and the **live offset** now, and, for a parameter you declare stereo, the offset each ear is given.

It also gives you the host's colours for these marks, a `generation` number that moves whenever anything you would draw changes (poll it, re-read only when it moved), and two calls for the user's hand: a click and a drag.

Without the extension, or when the host has nothing to say, every read returns a quiet record and you draw what you draw today.

## The id, and what stable promises

The id you ask the host for is

    com.owletrecords.opt-in.param-mod-display.v1

(for CLAP, pass it to `clap_host.get_extension`). Stable means: the host keeps answering this id through the 0.x line and one major version after. The table and the record start with a `size` and only ever grow at the end; a reader takes no more than the writer wrote, and a field past what the writer wrote is zero. A change of meaning is a new id (`.v2`), never an edit of this one. Read each entry only if it lies inside the table's `size` and is not null; the helpers below do.

## The C++ path

The SDK is header-only and MIT. Include the guest helper and the draw helper:

```cpp
#include "guest/param_mod_display_guest.h"
#include "guest/param_mod_display_draw.h"

// at plugin init, with the host the plugin was given
const optin_host_param_mod_display* ext = optin_param_mod_display_from_clap(host); // null: nothing to do

// each frame, for one dial whose position is the parameter's normalised value
optin_param_mod_display d;
optin_pmd_read(ext, paramId, &d);                       // always leaves d whole
float lo, hi;
if (optin_pmd_reach_span(baseNorm, &d, &lo, &hi)) {     // dial positions 0..1, lo <= hi
    float from, to;
    optin_pmd_arc(lo, hi, &from, &to);                  // radians, for a rotary
    // draw the ring from `from` to `to` in the host's colour (below)
}
const float glow = optin_pmd_glow(d.flags);             // 0..1: strongest where a click would bind
optin_param_mod_display_colors colours{};
(void)optin_pmd_colors(ext, &colours);                  // falls back to the SDK's own colours
```

`optin_pmd_read_many` reads every dial from one snapshot. `optin_pmd_reach_span_mapped` does the same for a dial that draws in its own mapping (a dB scale over a linear gain, say): you give it a function from a value to a dial position. `optin_pmd_track_span` is the straight-slider equivalent. The draw helpers compute geometry and give you numbers; they draw nothing, so they fit any toolkit.

## The Rust path

The `optin-guest` crate (`libs/feathers-device-sdk/rust/optin-guest`) has no dependencies and no framework:

```rust
use optin_guest::{DragPhase, HostDisplay};

// at init: `host_get_extension` is the host's own, called with the host pointer
let display = unsafe { HostDisplay::find(|id| host_get_extension(id)) }; // Option<HostDisplay>

// each frame
if let Some(display) = display {
    let d = display.read(param_id);                 // a quiet record if the host has nothing to say
    if let Some((lo, hi)) = d.reach_span(base_norm) { /* draw the ring */ }
    let glow = d.glow();                            // 0..1
    let (colours, from_host) = display.colors();
}
```

`find` asks for the stable id first and then for the drafts before it, so a plugin works against a host that still answers only an earlier one.

## What your editor must do with the hand

- **Press** on a control: call `assign_click` (C: `optin_pmd_assign_click`; Rust: `assign_click`) first. If it returns true the click is the host's: start no value edit, send no gesture. If it returns false, handle the press as you always would.
- **Drag**: if you want the user to be able to set how much the host's source moves the parameter, call `assign_drag` with `BEGIN` on the press, `MOVE` as the pointer goes and `END` on release; `travel` is how far the whole drag has come as a share of the parameter's range, up positive (0 on `BEGIN`). If `BEGIN` returns true the drag is the host's and you move no value for it. A press taken by `assign_drag` is not also sent to `assign_click`.
- **Alt**: the host may suspend assigning while its own key is held (the flags go and the calls answer false). That is the host's behaviour; do what the flags and the answers say, and do not look at the key yourself.
- **The base rule**: if your control is drawn from the `base` in the record rather than from the value you last set, say so once per parameter with `draws_from_base`. The host may then keep sending base + offset as values while the user's hand is on the control, taking the gesture values you output as the new base. So while a hand is on it, do not move your control from a value event you receive, and output only what the hand sets, never a value you were sent. A plugin that has not said so is sent nothing over its hand. `base` and `live_offset` are absent when the host modulates through CLAP `param_mod` (use your own value then).
- **Threads**: every call may be made from your editor's own thread; none allocates, blocks for long or calls back. Never call from the audio thread.

## Testing without Feathers

- The `optin-guest` crate's tests (`cargo test --manifest-path libs/feathers-device-sdk/rust/optin-guest/Cargo.toml`) run its behaviour against a fake host and check the layout of every struct against the C header text and, where a C compiler is present, against what it compiles. Copy the fake host from `tests/behaviour.rs` to test your own plugin's drawing and click paths.
- The repository's probe plugin (`tests/fixtures/clap_probe`) is a minimal CLAP plugin that asks a host for this extension and reports what it was given, including the clicks it sent and whether they were taken; read it for the exact call order a plugin makes.
- A plugin that finds no extension must look and behave exactly as it did before you added level 1: build that case first.

## Licence

The headers and the crate are MIT, each file carrying the SPDX line. A plugin that talks to Feathers only through CLAP and these headers is covered by the additional permission in `LICENSE-EXCEPTION.md` at the root of the repository; its own licence is its own.

## Levels 2 and 3

Level 2 (a plugin's own modulation outputs) and level 3 (controls a plugin declares by key, with their own display and events) are **alpha**. Their ids end in `.draft/<n>`, they may change without notice, and a plugin built against an earlier draft gets no fallback. Do not ship against them yet. Level 1 does not need them.
