# FM source (the Oscillator): concept

> DRAFT, written from the code as it stands. It is the device's intent, so it changes only on explicit
> direction, and is to be confirmed or corrected before it is relied on.

## Control concept

The FM source is one voice's sound-maker inside an FM lane. A lane holds one source, and the lane's
sources can modulate each other (the rack's routing), so a source is both something you hear and
something that bends its neighbours.

- **What it is:** a pitched oscillator whose *kind* says where its sound comes from: Basic Shapes
  (a mix of sine, triangle, saw and square), Noise, Sub, Wavetable, or Sample (a file).
- **What sets its pitch:** the note, shifted by the pitch cells (Octave, Semitones, the harmonic
  ratio, Coarse, Fine). A Sample adds its own play style: Keyed (the note sets the pitch, by as much
  as Key Follow says), Fixed (the note is ignored, the pitch cells still apply), Raw (no pitch at all).
- **What bends it:** the phase warps under the controls, the stack's detune and spread, and anything
  routed in. The warps shape the cycle; the stack makes copies of it; routes move any modulatable
  control.
- **What only shapes the result:** Level (and its ears), the start phase, and, for a Sample, its
  region (Start, End, loop points, fades, speed, reverse).
- **The hero:** the picture of what the kind plays: the wave mix, the table's surface, or the file's
  waveform with its markers. Controls sit on or under it.

## Main usage story

1. Add an oscillator to a lane (it makes sound as soon as it is on).
2. Pick its kind. For a sample, drop a file on the plot or press Load.
3. Set the part of the file that plays (Start, End) and, if wanted, a loop; hear it at the played key.
4. Choose how the key treats it: keep it keyed, play every key at one pitch (Fixed), or play the file
   as it is (Raw), then tune it with the pitch cells where they apply.
5. Shape it: a warp for colour, the stack for width, Level for balance with the other sources.
6. Route another source into a control (an envelope into Level, a neighbour into a warp's Amount) to
   make it move.

## What to ask before changing it

- A control only appears for the kind that uses it; one a mode makes idle is greyed with its reason,
  not hidden (Key Follow outside Keyed, the pitch cells in Raw).
- Every control on the card is also in the window.
