# Marble Run — concept

## Control concept
The player is controlling **a marble run their sound rolls down**. Every hit drops a marble onto the top of a
track, and the marble is made of that hit: a short slice of the input, caught the moment the marble falls. It
lands and bounces, and every bounce plays the marble again, each one quicker and quieter than the last, like a
ball settling, and it moves along the ramp as it bounces, as a ball does. Once the bouncing is spent it rolls on to
the end of the ramp; if the ramp runs out first, it bounces off the end mid-train. Either way it falls to the ramp
below, which runs the other way, and bounces again. It rolls across the stereo field as it goes, ramp by ramp, until it settles in the cup at the bottom and
goes quiet. When two marbles meet on a ramp they clack together and knock each other on.

The picture is the run seen from the side: the ramps zigzag down, and the marbles drawn on them are where the
engine has them, so what you see rolling is what you hear.

- **The drop** (how a marble is made and how hard it lands): the feeds, three toggles that run together in any
  mix (Hits, every onset in the input; Clock, one every step of a synced rate, or with Poisson on at random, the
  step their average gap; Notes, every note played into the lane, on its own sample), Trig (the house trigger: a
  rise always drops a marble, whatever the feeds, from a route such as a sequencer's or a press on the pad — so
  with every feed off it is the Trig's drops alone), Size (how long a slice each marble carries, from a
  click to a phrase fragment), and Height (how far the marble falls onto the first ramp, which sets how long its
  first bounce is; with Sync on, in beats). Height is a handle on the picture, the drop point at the top.
- **The bounce** (what each landing sounds like): Bounce (how springy the marbles are: low and a marble thuds
  twice and stops, high and it chatters down a long train of quickening repeats), Spin (how much each bounce
  shifts the marble's pitch, up or down, so a train rises or falls as it settles), and Wobble (how unevenly it
  bounces, so a train sounds tossed rather than clockwork; Seed picks which wobble), and Bounce Var (how different
  each marble's own springiness is, fixed when it drops: some springier, some deader).
- **The track** (where it rolls and for how long): Levels (how many ramps, one to six), Slope (how steep they are,
  so how fast a marble rolls from one drop to the next; a handle on the picture, the ramps' tilt), Rumble (how
  loud a marble is while it rolls: at 0 only the bounces sound, raised it chatters along the ramp as a fast
  stutter whose rate follows its speed), and Width (how far the ramps reach across the stereo field).
- **Clack** (how loud marbles are when they hit each other, a tick of their own; and each pushes the other on).
  At 0 they pass through each other in silence, and every landing ticks against its ramp too. Clack Material (what
  the marbles are made of: Glass, Steel, Wood, Bell, Click, Chime, Stone or Tin, each keeping its own value, which
  walks that material's parameter, its colour and how hard its landings tick on the ramp — or Twist, every marble
  its own material, Twist's value saying which are dealt and how often) and Clack Var (how
  different each marble's tick is, higher or lower and ringing longer or shorter, so a pile-up is a scatter of
  tones).
- **Obstacles** (what is on the track: a kind with its own value, and Amount): Gaps (holes in the
  ramps a marble drops straight through), Bumpers (posts at the ramps' ends that throw a marble back up for another
  pass, each throw shorter: it settles as a coin does on a table, each knock sooner and quieter, rattling into a buzz
  before it falls off the end), Ramp Var (each ramp its own slope), Gravity (every fall, bounce and roll stretched or squeezed), or Twist
  (all four at once, each shaped by its own value, Twist's value walking through combinations of them). The
  picture draws them: the holes as breaks, the bumpers as posts, each ramp at its own tilt.
- **Space** (where the run is: the same shape): Depth (lower ramps further away, quieter and darker), Spread (each
  marble its own line across the field), Binaural (a head between the speakers: a marble off to one side reaches
  the far ear a little later and duller, as on headphones, and on half its bounces knocked a bit sideways,
  its sound gliding about the head over the bounce's decay), Echo (a short room of combs), or Twist (all four at once, as the obstacles' Twist).
- **What only shapes the result**: HP Wet and Sub Thru (the house's highpass on the marbles, after them and inside
  the mix), Mix, Seed.

## Main usage story
1. Put Marble Run on a drum loop, a vocal or a plucked line, around a third Mix.
2. Play: each hit drops a marble that bounces into a quickening stutter of itself, then rolls off and does it
   again on the ramp below, the other side of the stereo field. The picture shows them falling.
3. Set the first bounce with **Height** (turn on Sync for bounce trains that start on the beat) and the train's
   length with **Bounce**. Low Bounce gives a double hit, high Bounce a long rattling roll.
4. Set how long a run lasts with **Levels** and **Slope**. One steep ramp is a single bounce train. Six shallow
   ones is a slow cascade that wanders left, right and left again.
5. Bend the trains with **Spin**: up for a rising ping-pong whoop, down for a falling one. Add **Wobble** so it
   stops sounding mechanical.
6. Raise **Rumble** so marbles rattle along the ramps between drops, and **Clack** so a busy part builds a pile-up
   of ticks. Pick what they are made of with **Clack Material** and turn its value, and raise **Clack Var** and
   **Bounce Var** so no two marbles sound or bounce alike.
7. For pads and drones, turn **Clock** on and **Hits** off, so marbles drop on the grid rather than on hits, and take
   a longer **Size**.
   Turn on **Poisson** for a scattered rain of marbles instead of a grid. Or put a pattern before it in the lane and
   turn on **Notes**, so every step drops a marble on its sample; or route a sequencer or a modulator's trigger into
   **Trig** with every feed off, so marbles drop only where the pattern says.
8. On a drum bus, raise **HP Wet** to keep the bouncing out of the kick, and turn on **Sub Thru**.

## Design notes (engine)
- **Marbles are voices.** Up to 16 marbles are on the track at once; a new drop with the track full takes the
  oldest marble's place (20 slots, so a marble taken over fades out on its own slice while the new one fills
  another). Each slot owns a slice buffer, sized at activate for the longest Size at that sample rate, into which the
  input's mid is copied from the drop on (filled over the following Size of input, so a marble is playable from the
  first sample; the stereo field comes from where the marble is). Nothing allocates after activate.
- **The physics is closed form, the sound sample-accurate.** Height is the fall: the first landing comes that long
  after the drop, and the flight before landing k + 1 is 2 x Height x e^(k + 1), with e the restitution (Bounce,
  0.30 to 0.85) and landing k's gain e^k. The train ends when the next flight would be under 15 ms or the next
  landing under -60 dB. From its first landing the marble moves along the ramp, bouncing or not, and accelerates
  down it: from a quarter of the ramp's mean speed to 1.75 of it, evenly, so it crosses in Slope's time (8 s a
  ramp at the shallowest, a fifth of one at the steepest) and a ramp lasts the same time whatever the train: a train longer than the ramp is cut where
  the marble crosses its end. It falls off onto the ramp below (the same Height again) and starts a new train
  there. Each ramp down is quieter, by 0.6 a ramp. Wobble
  scales each flight, landing gain and marble's speed by a seeded factor. Event times are counted in samples, so
  trains stay tight at any block size.
- **A bounce replays the slice from its start**, crossfading out of the one still sounding over a few
  milliseconds, so a fast train is a stutter and never clicks. Spin moves the playback rate by up to 100 cents per
  landing, counted from the drop and held within two octaves. Rumble replays the slice as a stutter, sixteen
  times a ramp's length at the marble's speed, so it quickens as the marble speeds up.
- **Where a marble is is where it sounds.** Its pan follows its position along the ramp, alternate ramps running
  opposite ways, scaled by Width. Its position is published to the picture.
- **Clack** is a short resonant tick of up to three decaying partials over a base pitch set by the marble's Size,
  as loud as the marble's slice. Clack Material is a kind with a value per kind (Murmuration's Motion, a mode
  cell), so turning a value never rolls into the next material. Behind each value a bank of phi triangles: one
  (rate ½) sweeps the material's own parameter, four (φ^-½, φ^½, φ, φ^1.5) bend its brightness, inharmonic stretch,
  ring and pitch, and a fifth (φ^-1) sets how hard its landings tick, so the value never repeats. Every material,
  place and colour is normalised to the same energy, so Clack sets the loudness and the material only the colour;
  each value's 0 is its centre, uncoloured, and Glass at 0 is the original tick. A landing's ramp tick is the same
  material half an octave down, at the landing's gain.
- **The Vars are each marble's own physics**, drawn from the Seed when it drops (and only while that Var is up, so
  at 0 the Seed changes nothing): Bounce Var moves its Bounce by up to half Bounce's span, Clack Var its tick's
  pitch by up to an octave and its ring by up to 0.7 of one. Wobble, by contrast, varies every bounce.
- **Poisson** draws the clock's drops from the house's random-events core (memoryless: exponential gaps, a Poisson
  count), at Rate's step as the mean gap, on a stream of its own from the Seed. Two marbles closer than a marble's width on the same ramp, closing, exchange speeds; one
  landing on another that is still bouncing knocks it off along the ramp. At 0 there are no collisions at all.
- **Loudness is normalised** to the number of marbles in play, so a busy part doesn't pile up past the input's
  level. It is measured, not assumed: marbles dropped by hits carry different slices and add up out of phase
  (1/sqrt(n)), but a clocked run over a held sound replays the input at one delay from every marble, in phase
  (1/n). The engine follows the power of the marbles' sum and the sum of their own powers, and holds the output to
  the average marble's power, never boosting. A test asserts both cases. Tails reach exact zero: the last marble
  settles in the cup and the output snaps to 0.
- **The clock drops only while the input sounds**, so a Clock run over silence carries no marbles of silence (whose
  clacks would tick on nothing) and the tail still ends.
- **Obstacles and Space are pure laws of their value and Amount** (`gapsOf`, `bumperOf`, `rampSlopeOf`,
  `gravityTimeOf`, `depthOf`, `spreadOf`, `binauralOf`, `echoOf`), each value's phi triangles placing and shaping its
  kind, shared by the engine and the picture. The Echo's combs are sized at activate and snap to exact zero. At
  Amount 0 none of either is computed into the render (a test asserts it to the bit).
- **Twist is every kind at once, each by its weight** (`twistWeightOf`, `kindAmountsOf`): kind k's weight is a phi
  triangle of Twist's own value at rate ½ φ^(k/2 - 1), 1 at 0 (every kind fully in) and each fading out and back at
  its own rate, so turning it walks through combinations. Under Obstacle or Space Twist each kind runs at Amount x
  its weight, shaped by its own stored value; every kind is a stage of its own already, so the cost is the stages
  that are on, nothing more. Under Clack Twist each marble is dealt a material at its drop (`twistMaterialOf`: its
  serial's golden place, n x φ^-1, against the eight weights end to end, so at 0 the eight come round evenly) and
  rings it at that material's own value; a tick is built when it is struck, so a mixed pile-up costs what one
  material's does.
- The onset detector is Murmuration's predator. Every addition (Rumble, Clack, Spin, Wobble, both Vars) is inert at 0.
