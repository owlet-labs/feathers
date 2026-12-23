# Pond — concept

## Control concept
The player is controlling **a pond their sound falls into**. The input is a stone dropped onto a still surface: it
lands at one spot, ripples spread from it, run into the shore, cross and come back. Two floats bob on the water, one
for each ear, and what they ride is what you hear. Where the stone lands and where the floats sit decide which
ripples you hear; what the water is made of decides how a ripple sounds as it travels.

The surface is played as its own modes: every way the pond can slosh is a resonator at its own pitch. The stone
excites each mode by how much that mode moves at the landing spot, and each float hears it by how much it moves
under the float. So the picture is the sound: the ripples drawn on the card are those same modes, summed.

- **The water** (what a ripple sounds like): Size (how big the pond is, which sets its lowest note; with Key on,
  the note you play, Semis from it), Shore (Square or Round) and Length (how far a Square pond stretches, from a
  square into a long canal), Surface (what the ripples
  travel in: Skin is a drum head, where every ripple keeps its speed and a hit rings like a tom; Water is
  dispersive, where small ripples outrun big ones and a hit chirps and bloops; Ice is a stiff plate, bright and
  bell-like, shimmering), Decay (how long the pond rings) and Murk (how much faster the small ripples die than the
  big ones).
- **The stone** (where the sound goes in), a handle on the picture: its landing spot, and Throw (how far each hit
  moves the landing spot, so every hit rings a different set of modes; at 0 every hit lands in the same place).
  Splash (each hit also drops a real stone, a short plop of its own, so the pond answers even soft or
  sustained playing with a ripple on each hit), and Rain (the louder you play, the harder it rains: tiny drops at
  random spots all over the surface, a fizz of ripples that follows the input's level).
- **The floats** (what you hear), two handles on the picture, left and right: where each sits, and Bob (how far the
  floats drift on the waves) and its Rate. A drifting float moves through the ripples' crossing pattern, so the
  sound shimmers and phases as it rides.
- **What only shapes the result**: Still (the pond stops losing energy and holds what it has, a freeze), HP Wet and
  Sub Thru (the house's highpass on the ripples, after them and inside the mix), Mix, Seed (which throws and which
  rain).

The pond itself, drawn live from the engine's modes, is the card's hero, with the stone and the floats as handles
on it.

## Main usage story
1. Put Pond on a drum bus, a percussion loop or a plucked lead, around a third Mix.
2. Play: each hit drops into the pond and blooms into ripples that ring on after it, tuned by **Size**. The
   picture shows the rings spreading from where the stone landed, hitting the shore and crossing.
3. Pick the water with **Surface**: Skin for a tuned drum-head ring under every hit, Water for chirpy, bubbly
   bloops, Ice for a metallic plate shimmer. Set how long it rings with **Decay** and how dark the tail goes with
   **Murk**.
4. Drag the **stone** toward the middle for the deep, round modes and toward a corner for a thin, many-moded
   ring. Raise **Throw** so every hit lands somewhere new and rings differently.
5. Drag the **floats** apart for width. With **Bob** up, they drift and the tail shimmers.
6. For a pond that answers pads and vocals, raise **Rain**: the sound's own loudness rains on the water. For a plop
   on every hit, raise **Splash**.
7. With **Key** on, the pond tunes to the note you play. For a held drone, press **Still**.
8. On a drum bus, raise **HP Wet** to keep the ripples out of the kick, and turn on **Sub Thru**.

## Design notes (engine)
- **Modal, not a mesh.** A finite-difference mesh fine enough to sound good costs thousands of cells a sample.
  The pond's modes are known in closed form instead: a rectangle's mode (m, n) has shape
  sin(m pi x / W) sin(n pi y / H) and wavenumber k = pi sqrt((m/W)^2 + (n/H)^2), and Round uses the disc's Bessel
  modes. The engine runs the lowest modes (on the order of a hundred) as two-pole resonators shared by both
  channels. The stone sets each mode's input weight and each float its output weight. Those weights move only
  when a handle, Throw, Bob or Rain moves them, and they are smoothed.
- **Surface is the dispersion law.** A mode's frequency is f = f0 (k / k0)^p: p = 1 is a membrane (Skin),
  p = 1.5 capillary water, p = 2 a thin plate (Ice), and Surface walks p continuously. Modes above Nyquist (or
  above a ceiling) are gated off.
- **Murk** sets per-mode damping rising with k^2, as viscosity does in real water. Decay sets the lowest mode's
  T60.
- **Loudness is normalised** across Size, Shore, Surface and the handles, so that moving them changes the colour,
  not the level. A test asserts it.
- The predator from Murmuration (its onset detector) drives Throw and Splash. The input's envelope drives Rain.
  Every addition is inert at 0.
