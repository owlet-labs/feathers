# Device UI guide

How to compose a device's card and expanded window. `mock/feathers-ui-mock.html` sets the look (palette,
type) and the tokens are generated from it; this page sets layout and control choice.

## Guiding principle
**Screen space is precious, and the way into a device should be intuitive, implied by the layout itself.**

- A first-time user should see where to start and what acts on what, without a manual or a tooltip.
- Layout carries that: the hero draws the eye, neighbours are related, and the order follows the signal or
  the order you would reach for things.
- Where saving space and reading easily conflict, keep the version that reads easily and save space elsewhere.

## Before writing layout code
Write these two down first in `CONCEPT.md` beside the device's code (such as `src/fx/drum/CONCEPT.md`), so they
can be corrected before anything is built:
- **Control concept:** what you take the player to be controlling, and how the controls relate to it (what is
  the source, what bends it, what only shapes the result).
- **Main usage story:** the thing most often done with this device, as a few steps from opening it to being
  satisfied. The layout should make those steps the easy path.

`CONCEPT.md` is committed with the code and kept true to it: a change that alters how the device is used
updates it in the same commit. The concept and story are the device's intent, so they change only on explicit
direction. If a task conflicts with them, ask; do not rewrite them to fit what you built.

1. If the request names something to match ("like the effects lane"), open it, render it, and write down the
   match as concrete properties: axis, edge, collapsed size. That thing is the specification.
2. Name the card's **hero**: the one picture or control a player looks at first.
3. Sketch two or three layouts that differ in structure, not just spacing, and have one picked.

## Geometry
- A card is 216 x 336 logical pixels (`kCardUnitWidth`, `kCardUnitHeight`), head 24 px. Shorter cards pad;
  taller ones scroll. Design to fit without scrolling.
- Most cards use 10 px padding and 8 px row gap; most windows 14 px and 10 px. No other
  spacing values without a reason in the code.
- Type sizes come from `theme.h` (`kKnobLabelSize`, `kKnobReadoutSize`, `kControlSize`, `kReadoutSize`).
  Never a literal size.

## Composition
- Build around a visualizer where the device has anything to show. No flat grid of equal knobs.
- Put a control where it acts: a handle on the plot for what the plot draws. A knob may duplicate a handle
  when the handle cannot yet take modulation; remove the knob only once the handle can.
- A handle stays where its set value puts it; a played note never moves it. Where the note puts the thing
  (key tracking) is a ghost (`drawKeyGhost`): a faint dashed line, no handle, not grabbable. Readouts name
  the set value; the tracked Hz may sit with the ghost. A drag maps pointer to value with no note in it.
- Size follows importance: the more a parameter matters, the larger its format. In order: the
  plot or one large control (the hero); knobs; then pills, chips and boxes.
- Related parameters sit together, as a row, a boxed group, or a cluster widget of their own where the
  relationship is worth drawing (a pad for two axes, a plot with handles, a stack of pills).
- Minimize empty rows. Close them up, or give the height to the hero. A row holding one small control should
  join its neighbour. Cards shorter than the unit still pad at the bottom.

## Shared control surfaces
Never reimplement a control surface. A terrain or XY pad and its cluster of controls, and anything like it,
carries from device to device so it is learned once.

- Use the existing component, with the same controls, the same places, the same gestures and the same names.
- A device that needs less leaves a control out; it does not move or rename the rest.
- A device that needs more extends the shared component, so the others can offer it too.
- If there is only a device's private copy, lift it into a shared widget before using it a second time.

## Which control
| The setting is | Use |
|---|---|
| a continuous amount that matters | `Knob` |
| a number you aim for (time, rate, frequency) | `ValueBox` |
| on/off plus an amount | `FaderPill` |
| on/off | `SwitchChip` |
| a few choices that all fit on the face | `SegmentedControl` |
| more choices | `ValueBox` with `showChoiceMenu()` |
| an amount beside a tall plot, with no room for a knob | `VerticalFader` |

A control shows its choices before one is applied, so no control that cycles through values on click.
Reuse a widget before drawing a new one.

**A setting with kinds is a kind and a value per kind, never one knob whose travel crosses kinds.** When a control picks
among kinds (a filter's type, a material, a kind of dirt) and each kind has its own amount, declare the kind as a
Choice with `modeCell` and give every kind its own value control gated on it (`ModeValueCell` seats them as one knob).
Each value is unbounded, a drag window heard as a sweep that goes there and back, so turning it never runs off an
end and never rolls into the next kind; switching kinds keeps each kind's own setting. Marble Run's Clack Material and
Candle's noise Filter and Grit are the pattern. A zoned knob (`zones`), where one value's travel is cut into kinds, is
only for a coordinate whose zones are meant to be walked through in one gesture.

## Honesty
- A control is enabled only if it changes sound through a real parameter. Check the engine.
- Greyed means something on the same face would wake it. A control only an engine switch could wake is not
  drawn.

## Master section
Every window ends in one shared strip along the bottom, in a fixed order. A device shows only what it has, and
the last slot is always the one reached for most.

| Device type | Left to right |
|---|---|
| Effects | High pass, Sub Thru, Width, Wet gain, **Mix** |
| Sound sources | High pass, Width, Pan, **Level** |

A knob whose name is a switch (`NameChip`, `plugin/ui/name_chip.h`) puts a switch chip where the knob prints
its name: the name on it, lit while on. Use it for an on/off that belongs to one knob, to save a cell. A mixer
channel's on/off is one: off, its level greys and the engine skips that channel's work. Mix's Dub is another: the
chip reads Mix, and pressed it lights and reads Dub. Under Dub the dry stays whole and Mix sets how much wet goes in
beside it, as a send (the Delay's Dub). The chip is the knob's child: the knob keeps every drag on its face, and the
chip takes a press on the name.

High pass and Sub Thru share one cell: a fader pill for the corner, its value printed at the pill's end, and the
Sub Thru chip under it. Sub Thru is greyed while there is no filter or no dry to give back. Wax's window does this;
the other devices still use the two-cell knob and chip, and move to the one cell when their windows are next laid
out.

## Terrain traits
A trait bends the terrain's value and overrides it completely at either end of its travel. Show traits as
compact pills that make visible the terrain's own value, the bend, and the result, with the untouched state
reading as untouched.

## Card and window
- The window offers every control the card does, in every state. The card is the subset worth glancing at.
- The device's enable is one chip in the window header, never in the body.
- A window has its own layout: a larger hero and labelled groups, not the card stretched.
- The window is clamped, not scrolled: a geometry case must show every control inside the size it asks for.

## Check before handing off
**Clipping checks are required**, as test cases and not only by eye. Keep them small: one shared checker walks
the widget tree, and each device adds only its list of states. No per-control assertions. For the card and
window, in every state that changes what is drawn (each kind or mode, folded, inside a rack or chain):
- every element lies inside its parent, and inside the window's size;
- no two elements overlap unless one is drawn on the other by design;
- every label and readout fits its box, at its longest value, at 1x and at a high display scale.

Capture the card and the window (see the capture recipe), then look for:
- clipped or colliding text, at 1x and at a high display scale;
- more than one thing competing to be the hero;
- empty rows, or an empty region next to a crowded one;
- two widgets that look alike and behave differently;
- the folded card, and the card inside a rack or chain.

A capture shows layout only. Open, close, delete, disable and Escape need scripted checks.
