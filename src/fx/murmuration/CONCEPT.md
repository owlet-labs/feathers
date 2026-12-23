# Murmuration — concept

## Control concept
The player is controlling **a flock of birds made of their own sound**. Each bird plays the input back — as
overlapping grains, or as one sliding tap — and where the bird is decides how it plays: across is pan, up is
pitch, distance in depth is delay. A gathered flock is the dry sound; a scattered one is a moving cloud.

- **The source** is the input, written to a short buffer the birds read. Roost freezes it.
- **What moves the flock** (the hero's behaviour): Cohesion (how tightly the birds keep together, and how loose a
  cloud they make when left alone), Reaction (how far a hit throws them), Regroup (how long they take to come home).
  The predator — an onset detector on the input — is what throws them; it has no control of its own. Two more
  roads throw them as a hit does, both Marble Run's: the Trig (the house trigger — a rise from a route, or a press
  on the window's pad) and Notes (off by default: every note played into the lane, on its own sample, so a
  pattern's steps scatter the flock). Neither is heard by the predator, which stays armed.
- **What the flock's position means**: Wingspan (how far across becomes pan), Altitude (how far up becomes
  pitch), Depth (how far back becomes delay), Distance (how much further back also sounds further away).
- **How each bird plays**: Mode (Grains or Taps), and in Grains, Grain Size, Envelope, Steps (height's pitch
  free, in semitones, or in fifths and octaves), Reverse (how many grains play backwards) and Harmonics (each grain
  heated through a saturator of its own — every grain a different drive and odd/even tilt, so the cloud glitters
  rather than distorts as one), Swoop (each grain's pitch bending over its life, up or down, every grain its own) and
  Ratchet (a share of grains stuttering their first slice before playing on), Size Var (how far each grain's length
  strays from Grain Size) and Twin Var (how far each grain retunes its bird's twin) — both a log-Laplace spread: most
  grains near the setting, a few far from it.
- **What only shapes the result**: Linger (how long the cloud lives on while the flock is in the air — it feeds
  itself until the birds settle) and what each pass round that loop does to the pitch: Arp (a Shimmer interval, or a
  little arpeggio climbing or falling from each hit — each family keeping its own value) at Sync's division of the
  beat or Rate's free speed; Regen (a constant echo
  round the same loop — clean when the flock is gathered; at its top the loop sustains) with its Tone, and Startle
  (whether loud echoes startle the flock again); Motion (each bird's own movement — Tremolo, Vibrato, Swirl,
  Flutter or Glint — each kind with its own unbounded coordinate: 0 is still, and turning it walks a bank of phi
  triangles through how much the birds move, how far out of step, how unlike each other, and the wave's shape; every
  bird at its own golden-ratio place in that, so no two sound alike) and its Rate and Depth; Twin (every bird's twin,
  a moment behind it and singing back into itself — a comb, so each bird rings at a note of its own) with its Pitch
  (the twins' note — or with Key on, the note you play, Semis from it) and Spread (how far apart the birds' notes are tuned, each at its golden-ratio place within an
  octave either side); HP Wet and Sub Thru (the house's highpass on the flock, after it and inside the mix — Sub
  Thru gives the dry's own low end back, so the kick stays whole at any Mix); Mix, Flock
  (how many birds), Seed (which flock).

The flock itself, drawn live from the engine, is the card's hero: what the player watches is what they hear.

## Main usage story
1. Put Murmuration on a drum bus or a lead, around half Mix.
2. Play: each hit scatters the flock — the sound blooms out across stereo, pitch and time — and folds back into
   the dry sound as the birds regroup. The picture shows the scatter and the return.
   To scatter it from a pattern instead, put the pattern before it in the lane and turn on **Notes** in the window,
   or route a trigger into **Trig**.
3. Set how big the explosion is with **Reaction**, how long it takes to come back with **Regroup**, and how long the
   cloud keeps sounding while the birds are in the air with **Linger**.
4. Shape what the scatter sounds like with **Altitude**, **Wingspan** and **Depth** (pitch spray, stereo spread,
   smear in time) and **Distance** (how far away the late birds sound), and the grain's character with
   **Grain Size** and **Envelope** — or switch to **Taps** for a tape-warble bloom.
5. For a riser, automate **Cohesion** down over a few bars so the sound comes apart into a cloud, and snap it
   back at the drop. For a held texture, press **Roost**.
6. For little arps on the tail, raise **Linger** and pick an **Arp** family, synced to the song: each hit's cloud
   climbs a few notes of it as it lingers.
7. For echoes, raise **Regen**: gathered, a clean synced delay; scattered, an echoing cloud — and with **Startle**
   on, one that keeps startling itself. Regen at the top sustains like a delay past 100%. **Tone** darkens or brightens each echo. For harmonised spray, set **Steps** to fifths and octaves; for
   reverse swells, raise **Reverse**; for grit that differs grain to grain, raise **Harmonics**; for a dawn chorus of chirps, **Swoop**; for glitching,
   stuttering birds, **Ratchet**.
8. To tell the birds apart, pick a **Motion** and turn its value up from 0: a flock that tremolos, wavers, swirls,
   flutters or glints, every bird out of step with the rest; **Depth** sets how much of it you hear — and keep turning to find other flocks of it.
9. For a ringing, pitched flock, raise **Twin**: every bird sings through its own comb, tuned round **Pitch** and
   spread apart by **Spread** — a chord-cluster shimmer on the scatter, a single resonant note with Spread at 0.
10. On a drum bus, raise **HP Wet** to keep the flock out of the low end, and turn **Sub Thru** on so the kick's sub
   comes through whole at any Mix.
