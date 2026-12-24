# Featherverb

## Control concept
The player controls one reverberant space. **Engine** says which space (Mouse to Trees are rooms from small to
cathedral; Feather, Sky, Aurora, Vast and Owl are each a different reverb). **Size**, **Room**, **Predelay**,
**Matrix** and **Character** shape that space; **Decay** and **Damping** shape its tone. The **convolution** adds a
second space, a recorded or generated impulse, beside, after or inside the reverb. **High pass** (into the reverb),
**Low pass** (out of it) and **HP Wet** (on the whole wet) keep the tail out of the way. **Mix** sets how much is heard.

## Main usage story
Pick an engine, set its length, darken or brighten it, set Mix.

## The window
The **wet cloud** is the hero: what comes back, placed left to right by its balance and width, low to high by
frequency, brighter when louder. Its brightness follows the sound quickly and its place slowly, so a dense tail does
not jump from side to side. While nothing plays it shows what one click would give at these settings. High pass
and Low pass are lines on it.

**Balance** keeps the reverb centred over time without narrowing it: what has leaned to one side is paid back on the
other, over about the time set. It acts on the reverb's own output only, never on the convolution, so an impulse is
heard as recorded. At the bottom it is off.

In **Aurora**, Character lets the frequency shift wander: a smooth, repeatable walk about what Matrix sets, pulled
back slowly (a tail sounds just up, or just down) or quickly (it turns round within the tail). Matrix sets how far.
At Character 0 the shift holds still.

**Dub** turns Mix into the send: the dry passes whole, and pulling Mix down lets the tail wash out.
