# Wax — concept

## Control concept
The device is **Wax**. The player is controlling **a candle made of their sound**. The wax is the sound's spectrum: every pitch in it is wax
at its own height on the candle, low notes at the base and bright ones at the top. The candle is lit, and the wax
melts and drips down. A drip clings at first, then runs, faster the further it falls. As it runs its pitch falls with
it, and it thins as it goes until it is spent. Drips that reach the base gather in a pool and ring there until they
fade. Now and then a blob breaks off: a whole clump of wax lets go at once and drops straight down without
clinging, and splatters where it lands, scattering into droplets that fly off around the head. The heat also sends a little smoke up: thin wisps of the sound rising instead of falling.

The candle has three wicks:
- **Freeze** lights on a hit. That moment's spectrum becomes a new layer of wax, which melts away in a fall of drips.
  The next hit lays new wax over whatever is still dripping.
- **Melt** never goes out. Every moment of the input is wax as it arrives, so the live sound melts continuously. The
  result is a tail that sags in pitch as it dies, like a reverb whose decay droops. It works on anything: a vocal,
  a pad, a drum bus. Its lights still do something: each one knocks a blob off the candle on demand, so a pattern
  into Trig, or the input's own hits, plays the splats.
- **Stop** is the tape-stop wick. A light brakes the sound itself, the way a tape machine runs down when it is
  switched off: speed and pitch fall together to a halt over Heat's time, hanging at first and then plunging. With
  Drip raised the sound is split into bands that each brake at their own rate, so the highs and lows stop apart, a
  spectral tape stop. The tape starts again when the light ends (the Trig falls, or for a hit after Burn's time),
  spinning back up over Restart's time, or at Restart 0 cutting straight back to the live sound.

Each drip falls at its own place around a head, the way Marble Run's Binaural places a marble: the ear away from it
hears it a little later and duller. A fall of drips is a scatter of slides around the listener, not a smear in the
middle.

- **The wick** (what becomes wax): Wick (Freeze, Melt or Stop), and what lights it (in Melt, what knocks a blob off): Marble Run's feeds, each
  its own toggle — Hits (every onset in the input), Notes (every note played into the lane, on its own sample), Clock
  (every Rate on the song's grid while sound comes in, or with Poisson at random, Rate apart on average) — and Trig (the
  house trigger, a rise from a route or a press on the pad, whatever the feeds are), and Catch (how much of the moment a
  light takes, from one instant to a short phrase averaged into one layer; Freeze only), Soak (how fast the frozen wax
  drinks in the sound still coming in, the louder the faster, so a held moment slowly becomes the passage around it and
  keeps it when the sound stops; Freeze only), and Restart (how the tape comes back
  after a Stop: a spin-up of that time, or a cut at 0; Stop only).
- **The melt** (how the wax falls): Heat (how fast drips run; a handle on the picture, the flame; in Stop the stop's
  curve — cold an even run-down, a turntable losing its power, hot it hangs on and drops at the last, and the spin
  back up the same way round), Burn (how long the
  wax lasts before it is spent; at its top, **Clock**: one step of the song's grid — the master strip's Clock, beside
  Seed, which also sets how often the Clock feed lights it — so in Freeze a moment is held to the next grid line and let
  go over a step (a light lets it go too), a melt lasts a step, and in Stop a hit holds the tape stopped to the next
  line; in Stop, captioned Hold, how long a hit, a note or the Clock holds the tape stopped — a held Trig holds it as long as it is held), Drip (how differently each part of
  the candle runs: at 0 the whole spectrum falls as one, like a slowing tape; raised, every height drips at its own
  speed and the slides cross), and Smear (how much each drip blurs as it falls, from glassy to breathy).
- **The blobs**: Blobs (how often a clump breaks off: at 0 never, raised more often — and it follows the sound
  coming in: quiet, fewer; silent, none; and an onset, as the level climbs, shakes more loose), Blob Size (how wide a clump is, from a single pitch to an octave of the
  spectrum), and Splat (how hard a blob splatters: low and it lands with a soft plop, high and it bursts into a
  spray of droplets scattered across the candle and around the head, each a short bright fleck of the blob's own
  sound).
- **The pool and the smoke**: Pool (the floor where drips gather and ring; a handle on the picture, the base's level;
  at its bottom there is no pool and drips fall out of hearing; with **Track** it follows the note you play, Pool then
  its transposition — at middle C the note itself), and Smoke (how much of the wax rises instead of falls,
  thinner and quicker to fade).
- **The flame and the record** (the candle burns beside a turntable): Flicker (how much the flame flickers: a slow,
  seeded, irregular wobble that nudges how fast the wax runs and how loud it is, and that the noise follows), Noise
  (how loud the record's noise is) and its kind, each kind keeping its own value: Crackle (dust and scratches: a
  scatter of clicks and pops of every size, a scratch that comes round again every turn of the record; its value
  ages the record from a little dust to a worn, scratched plate), Hiss (the groove's surface noise; its value its
  tone, dark to bright), Rumble (the motor and the platter, low and breathing with the turn; its value how much hum),
  Sputter (the wick spitting: short bright crackles in bursts with the flicker; its value how wet the wick is), or
  Record (all four together, its value the record's age). The noise follows the wet: the wax as it would sound with
  every fader up (in Stop, the sound going onto the tape), and the dry the mixer sends, against
  the wet's own recent peak — so a quiet wet excites it as fully as a loud one — rising by **Attack** and falling by
  **Decay** (in one cell with Play), whole at the wet's height and fading out as its tail does; in Stop it slows and stops with the platter. **Play** keeps it whole
  over silence.
- **The tone**: Filter (Open, or a Low, Band, High or Phone filter, each its own sweeping value) and Grit (Warm, Fuzz,
  Crush or Decimate, each its own sweeping value), and what they shape — On: the noise alone, or All, the whole wet,
  the wax and the noise with it, so the candle itself goes down the phone line or through the fuzz.
- **The dubplate**: Cut (how the wax was cut to the plate: the lows thinned and the highs rolled off into a narrower,
  warmer band, and the level pressed together a little, as a lacquer cut squeezes a mix), Wear (a dubplate dulls
  every time it is played: each layer of wax loses its highs faster than its lows as it ages, so a tail darkens as it
  fades), Wow (the pitch drifting, like a warped plate — a slow wow, and as it rises a faster flutter — on the wax and
  on a stopping tape), and Back (Stop only: the release is a DJ's backspin — the tape whips backwards, slowing, and
  then drops straight back in, in place of the spin-up).
- **The pool is a record.** It turns at 33 1/3 like the platter beside it, and a splat that lands on it rides round:
  in the picture its flecks are marks on the turning pool, and in the sound its droplets circle the head with the
  turn (as wide as Halo lets them). The crackle's scratches sit on the same turn.
- **The head**: Halo (how far around the head the drips scatter: at 0 they all fall in the middle, raised each takes
  its own place, late and shadowed in the far ear, and swings a little around the head as it falls).
- **The mixer**: Dry (the sound coming in, sent into the wet, through the Tone, the Cut and the Wow — in Stop onto
  the tape with the noise, so the whole record stops — and heard by the noise — up, with the candle's faders down, Wax is a vinyl simulator: your sound pressed, worn and crackling),
  then a level for each thing the candle makes — Wax (the melt itself; in Stop, the sound going onto the
  tape), Blobs (their fall), Splat (their droplets and bursts, up to four times as loud as made), Smoke, and Noise —
  each fader's level its square. Wax down and Blobs and Splat up is the blobs alone; the noise follows the wax as it would sound unfaded, and the dry sent.
  Each channel's name is its switch: off, it is not made at all, no sound and no work.
- **What only shapes the result**: HP Wet and Sub Thru (the house's highpass on the wax, after it and inside the
  mix), Mix (its name a chip: Dub keeps the dry whole and adds the wax beside it, as a send), Seed (which drips run fast and where around the head each one falls).

The picture is the candle seen from the side as a wireframe cylinder, drawn from the engine: height is pitch, one
ring per band, coloured from deep red at the base to pale gold at the top. The candle turns with the record, and each band's level is written onto it at the side nearest you and carried round, fading to a quarter each turn of the candle, so the rings show the recent past wrapping round it; the drips are streaks running down it. The flame at the top is Heat's handle and the pool
at the base is Pool's.

## Main usage story
1. Put Candle on a vocal or a pad with Wick on **Melt**, around a third Mix.
2. Play: the sound keeps its own pitch dry, and behind it the wax runs down. Each phrase leaves a tail that droops as
   it fades. Set how fast it droops with **Heat** and how long the tail lasts with **Burn**.
3. Raise **Drip** so the tail splits into crossing slides instead of falling as one, and **Halo** so those slides
   scatter around your head.
4. Raise **Blobs** for clumps that break off and drop, and **Splat** so they burst where they land: the tail gets
   sudden falls and sprays of flecks scattered around you, not only smooth slides.
5. Set **Pool** so the drips gather into a low drone under the part instead of falling away. Raise **Smoke** for
   thin, rising wisps above it.
6. On drums, switch Wick to **Freeze** with **Hits** on: every hit leaves a frozen chord of itself that melts down
   into the next one. Raise **Catch** to freeze a longer moment, so a layer holds a phrase's colour instead of a
   click's.
7. For chords that change on the beat, turn **Burn** to its top (**Clock**) in Freeze and set the **Clock** to a
   bar: each hit (or a press on **Trig**) freezes a moment that holds to the next bar line and lets go over the bar,
   and **Heat** at 0 holds it in place. For a longer drone, a long Burn below the top, or **Soak** with no light.
8. For a tape stop, switch Wick to **Stop** with **Mix** whole (the dry crossfaded out, so the whole sound stops)
   and route a pattern or a press into **Trig**: while it is held the part runs down and stays stopped, and on
   release it spins back up over **Restart**. Set how long the run-down takes with **Stop Time**. For a clean stop
   keep **Drip** and **Halo** at 0; raise **Drip** so the highs and lows stop at different rates.
9. For the dubplate sound, raise **Noise** on **Record** and turn its value up to age the plate, raise **Cut** and add
   a little **Wow** and **Wear**, and some **Flicker** so the crackle breathes. In Stop, turn on **Back** for a
   backspin on release.
10. On a drum bus, raise **HP Wet** to keep the drips out of the kick, and turn on **Sub Thru**.

## Design notes (engine)
- **The wax is a grid, not tracked partials.** The engine runs an STFT (pffft, Hann at a hop of N/4) and keeps the
  wax as magnitudes in log-frequency cells, finer than the ear needs at every height, so noisy sounds melt as well
  as tonal ones and nothing has to be picked out as a partial.
- **The wax comes in layers**, each with its own age, because a drip's speed depends on how long it has been
  running. In Freeze a layer is one light. In Melt a new layer starts every few tens of milliseconds and gathers the
  input until the next starts. There are a fixed number of layers, allocated at activate; when they are all in use
  the faintest one is folded into its nearest neighbour in age, so nothing is cut off.
- **A drip's fall is closed form**: after age t it has fallen (Heat x speed) x t^2 / 2 octaves, so it hangs, then
  runs. A cell's speed is Drip's seeded factor for that height, smooth along the candle, so neighbouring heights run
  together. Each layer's cells are moved down by that much every hop, splatting their energy between the two cells
  they land between, so the energy is kept. Burn sets each layer's decay. Smoke sends a share of each layer up by the
  same law, at half the decay.
- **A blob is a layer of its own.** When one breaks off (a seeded draw each hop, its chance Blobs x how thick the
  wax is there; or in Melt at a light, at the thickest wax, whatever Blobs is), the cells within Blob Size of its height move out of their layer into a free one with no cling: it
  falls at the full law from the start, many times faster, as one piece. It lands at Pool's height, or at the
  candle's base with no pool, and there Splat turns it into droplets: its energy dealt to a seeded number of short
  layers at seeded heights around the landing (the spread grows with Splat), each decaying in tens of
  milliseconds, with a brief noise burst at the landing for the impact. Each droplet takes its own place around the
  head, at Halo's width or wider. In Stop, a blob is a band that drops out of the run-down early and splats.
- **The pool** stops a drip at Pool's height: its cell stops moving and only fades.
- **Resynthesis** sums the layers into one magnitude per bin and gives each bin a phase advancing at the frequency
  its wax now has, and Smear randomizes that phase by up to a full turn, so the wax blurs into noise as Smear rises.
- **Halo is applied in the spectrum, per cell.** A head's delay to the far ear is a phase turn of 2 pi f tau at each
  bin, and its shadow a gain falling with frequency, so placing every drip costs a multiply per bin, not a delay line
  per drip. The left and right spectra are summed separately and run through an inverse transform each.
- **Stop is a varispeed read, not the STFT.** The input is written into a buffer sized at activate for the longest
  stop, and read back at a speed that falls by the same hang-then-run law to zero over Heat's time; pitch and time
  fall together as tape does, read through a 4-point interpolator. With Drip raised the input is split into bands by
  an LR4 crossover (the bands sum flat), each read at its own speed from its own buffer, its stop time scaled by
  Drip's seeded factor for that band. Restart reads the speed back up by the law reversed and then crossfades the
  read, which has fallen behind, onto the live input. Halo places each band as it places a drip.
- **The record's noise is modelled, not white.** Crackle is a stream of clicks whose times are a Poisson process
  (its rate rising with the record's age and the flicker, and bunching where the dust clusters), whose sizes follow a
  heavy-tailed law (most are tiny ticks, a few are loud pops), and each of which is a short ring of its own: a tick a
  fraction of a millisecond long at a seeded pitch high up, a pop a longer, duller thump; each click lands at a
  seeded place across the stereo field. A worn record adds scratches, each a click that comes back every turn of the
  record (33 1/3 rpm, 1.8 s), a little changed each time. Hiss is noise shaped like a groove's (pink, lifted in the
  upper mids, dark or bright by its value), its two sides only partly alike, its level breathing with the turn.
  Rumble is noise far down (under 40 Hz) with the platter's turn in it and, by its value, a low motor hum. Sputter is
  bursts of bright, crisp spits whose bursts follow the flicker. Every source is seeded, so a patch crackles the
  same way each time it plays.
- **Flicker** is a sum of slow seeded random wobbles (each a smoothed random walk, at a few hertz) with now and then a
  gust; it scales Heat's acceleration (up to half again), the wax's level (a gentle tremolo) and the noise's density.
- **Cut** is a band on the wax and its noise: a highpass rising to 150 Hz and a lowpass falling to 4 kHz, both
  gentle, and a soft compressor before them, its squeeze rising with Cut; at 0 none of it is computed. **Wear** is a
  per-bin fade added to the wax's own: a layer's bins above 500 Hz lose level faster, the faster the higher, by
  Wear; at 0 there is none. **Wow** turns each bin's phase advance by a seeded drift in cents (the record's turn and a
  slower warp, and with more Wow a flutter of several hertz), so the pitch moves without the wax moving; on a
  stopping tape it is a drift in the tape's speed. **Back** reads the tape backwards from the stop, at a speed falling
  from three times the tape's to nothing over Restart's time (at most a second), then cuts back to the input.
- **Tails reach exact zero**: when every layer is spent and the output is under the snap, it is 0. Nothing
  allocates after activate.
- **Every addition is inert at 0**: Drip, Smear, Smoke, Halo, Flicker, Noise, Cut, Wear and Wow at 0 compute nothing
  of their own.
