# Feathers

[![Linux x86-64](https://img.shields.io/badge/Linux-x86--64-FCC624?logo=linux&logoColor=black)](#install)
[![macOS universal](https://img.shields.io/badge/macOS-universal%20(arm64%20%2B%20x86--64)-000000?logo=apple&logoColor=white)](#install)
[![Windows x86-64](https://img.shields.io/badge/Windows-x86--64%20(new)-0078D6?logo=windows&logoColor=white)](#installing-on-windows)
[![CLAP](https://img.shields.io/badge/plugin-CLAP-5a3e85)](#trying-it)
[![VST3](https://img.shields.io/badge/plugin-VST3-5a3e85)](#trying-it)
[![Licence: GPL-3.0-or-later](https://img.shields.io/badge/licence-GPL--3.0--or--later-blue)](#licence)

![Collage: modulation lane and routes, Explore terrain, Twin Field, Pattern](docs/readme/collage-modulation.png)

Feathers is a polyphonic synthesizer and effects rack, built as a CLAP plugin (VST3 and a standalone come from the same code). Its oscillators read their character from a **terrain**, a field you move through instead of a list of waveforms. Around that engine sit a **modulation system** where modulators are devices like any other, and an **effects lane** of devices that can hold lanes, chains and racks of their own.

**Linux is a first-class platform.** Feathers is developed and played on Linux every day (in Bitwig), and every
pre-release build ships for Linux x86-64 alongside the universal macOS build and Windows x86-64. The Windows
editor is new: it is tested on CI's Windows desktop but nobody on the team has played it on a Windows machine yet.

## Install

Paste one line. It downloads the latest release, checks it, and installs the synth and the Chain (CLAP and VST3) into your own plugin folders: no clone, no GitHub account, no administrator password, and on macOS nothing to unquarantine.

**macOS and Linux** (Terminal):

```sh
curl -fsSL https://raw.githubusercontent.com/owlet-labs/feathers/main/scripts/install.sh | bash
```

**Windows** (PowerShell):

```powershell
irm https://raw.githubusercontent.com/owlet-labs/feathers/main/scripts/install.ps1 | iex
```

Then restart your DAW or rescan its plugins. Options, the manual download and per-platform notes are under [Trying it](#trying-it). Pre-release: patches may not load the same way in later builds before 1.0.

![The full editor with a patch loaded](docs/readme/01-hero-full-editor.png)
*The full editor with a patch loaded. From left to right: the Engine rail (voice, pitch and stack, with the route list for the focused source at the bottom), the modulator lane (DAHDSR, two LFOs), the sounds and their blend geometry, and the post-fx lane (Eroder, Resonate, Delay). The route list shows four routes from one modulator into two devices, each with its amount and transfer curve. The preset name box reads "Init" because the capture host loads the patch state directly, not through the preset browser.*

## Sound engines

Each sound is a position on a terrain. The Explore surface shows the terrain under the puck, and lets you mutate it, like a result, and undo or redo. Engines include Forge, Additive, Pluck, Resonate, Basic Shapes, Morph and Stair.

| |
|---|
| ![Explore terrain](docs/readme/05-explore-terrain.png) |
| *Explore: the terrain under sound A, with Rotate, Theta and Radius on its rim, Mutate / Undo / Redo and the like heart. A macro route into Radius is drawn along the knob's face.* |

![The Explore terrain turning under Rotate](docs/readme/explore-rotate.gif)
*The terrain turning under Rotate (Additive engine): every point of the field is a waveform, and Rotate turns the whole field under the sound.*

## Modulation as a first-class system

Modulators live in a lane of their own and are added, reordered and removed like effects. The ones shown here: DAHDSR, LFO, MSEG, Math, Twin Field and Pattern. Others include Step Seq, Sample & Hold, Random Trigger, Follower, Macros and Note Expressions. Every output is a source you can route to any modulatable parameter, whether on the engine or on a device.

- **Routes have transfer curves.** Each route carries its own curve (linear, exponential, logarithmic, φ, and rectifiers for bipolar sources), drawn as a glyph in the route list.
- **Live readouts.** A modulated control shows its ring and its as-modulated value. When a source is armed, every destination it can reach glows.
- **Determinism and persistence.** Values that can be derived (from the seed and the song position) are derived, so a reload reproduces them. Values that cannot be derived (held samples, frozen buffers, random draws, mutate results) are saved with the patch.

| | |
|---|---|
| ![Modulation lane and routes](docs/readme/02-modulation-lane-and-routes.png) | ![Twin Field](docs/readme/03-twin-field-modulator.png) |
| *A macro ("Motion") armed and routed into three engine parameters through three curves (φ, exponential, linear). The route list shows each curve's glyph, and the destination knobs glow. MSEG and Math sit in the modulator lane.* | *Twin Field: two terrains read at eight points around an orbit, giving a 2×4 block of live outputs, each routable.* |

![Pattern window](docs/readme/04-pattern-window.png)
*Pattern: a generative sequencer that reads its melody from a terrain. It has four tabs with fill/edit/solo, a step lane, scale and degree, humanize, and routable outputs (step, pitch, velocity, accent, chord degree, per-tab gates).*

## Effects depth

![Collage: Phaser/Flanger, Compressor, Resonate, SKLITTER](docs/readme/collage-effects.png)

Effects are devices in a lane. Each has a compact card and a larger window that offers every control on the card and usually more. Several devices hold lanes of their own: the Delay's feedback path, the Compressor's lane between its two halves, Resonate's drone and wet lanes, SKLITTER's grain and post lanes. **Chain** and **Rack** devices nest whole chains, in series or in parallel.

A Rack's **mode** decides what each of its chains hears and how they come back together:

- **Parallel**: every chain hears the input, and their outputs sum.
- **Select** and **Blend**: a Position control picks one chain, or crossfades between neighbours. Modulate it and the rack becomes a morphing switcher.
- **Mid/Side**: the first chain processes the mid signal and the second the side, so you can widen, saturate or delay only the sides.
- **Left/Right**: the same, per channel.
- **Bands**: a multiband splitter into 2, 3 or 5 bands, with adjustable crossovers and slope (Linkwitz-Riley), one chain per band. Where the band filtering sits is a choice:
  - **Before**: each chain is handed only its band, the classic multiband.
  - **After**: every chain hears the full signal and its output is band-limited afterwards, so the harmonics a chain creates stay inside its band.
  - **Both**: filtered on the way in and on the way out.

  With **Key Track**, the played note places the crossovers.

Racks nest inside racks and chains to any depth.

| | |
|---|---|
| ![Phaser/Flanger](docs/readme/07-phaser-flanger.png) | ![Compressor](docs/readme/09-compressor-excomper.png) |
| *Phaser/Flanger: the live response curve, and an explore field whose brightness shows how far a setting is from the textbook sound.* | *Compressor in Compander mode with the Excomper topology: the transfer curve, an IN/OUT/GR meter, and a lane for devices between the two halves.* |
| ![Delay](docs/readme/08-delay-multitap.png) | ![Rack](docs/readme/12-rack-parallel-chains.png) |
| *Delay: seven modes (Clean, Granular, Xfade, Tape, Multi-Tap, Reverse, Buckets). This is Multi-Tap, with pattern and level shapes as zone controls, and the feedback-fx lane where every repeat passes through again.* | *Rack: parallel chains, each with a level, mute and solo and its own devices, plus a column of eight macros.* |

![Resonate with its fx lanes](docs/readme/11-resonate-with-fx-lanes.png)
*Resonate: a string and body resonator with separate Notes and Drone voices. Its drone lane (here holding Featherverb) and its wet lane (here a Delay) are open beside it.*

![SKLITTER](docs/readme/10-sklitter.png)
*SKLITTER: a performance slicer and granulator. The perform circle blends four stored zone settings, and the grain-fx and post-fx lanes hold Pitch and Delay.*

![Chain window](docs/readme/13-chain-window.png)
*A Chain device holding a Filter, a Delay and a Resonate in series, with its own macro column and route list.*

### Every device window

![Every device's expanded window, labelled](docs/readme/collage-all-windows.png)
*The expanded window of every device that has one (20 of the 40 devices; the rest are card-only). Each window is also in [`docs/readme/windows/`](docs/readme/windows/).*

### Every device card

![Every device's card, labelled and grouped by category](docs/readme/collage-all-cards.png)
*The card of all 40 devices, the compact face each one shows in a lane, grouped by category; each card is also in [`docs/readme/cards/`](docs/readme/cards/).*

<details>
<summary><b>All 40 devices and 8 engines, by category</b></summary>

<!-- device-list: generated by `scripts/readme-device-list.sh build` (a build with -DFEATHERS_BUILD_TOOLS=ON) from the
     device registry, with descriptions from docs/readme/device-descriptions.tsv. Regenerate it; don't edit by hand. -->

#### Engines

- **Morph**: The original PhiMorph oscillator.
- **Stair**: The original PhiStair oscillator.
- **Forge**: The default engine.
- **Resonate**: A resonator engine: a string, bar, tube or membrane model.
- **Basic Shapes**: Classic oscillator shapes.
- **Additive**: Additive synthesis, with a spectrum panel of partial operators and a vocoder.
- **Pluck**: Plucked-string engine.
- **FM**: Frequency-modulation engine: two oscillators (each a mix of sine, triangle, saw and square), noise and a sub sine, with FM, AM and ring modulation between them, on a stage of four panels instead of a terrain.

#### Filter & EQ

- **Drawn** (window): A filter whose response is drawn: four frames blended on an XY pad.
- **EQ** (window): Parametric EQ for surgical and mastering work, with an analyser.
- **Filter**: Multimode filter: lowpass, bandpass, highpass and more, with drive, spread and morph.
- **Resonate** (window): Scanned-string resonator: bowed and plucked notes plus a drone, with effects lanes for each.
- **Spectral** (window): Spectral effect: the Additive engine's partial operators applied to any audio.
- **Waypoint** (window): Four filter states on a plane, and one Morph that walks between them.

#### Dynamics

- **Compressor** (window): Compressor, limiter and compander, with a lane between the compander's halves.
- **OWLTT** (window): Three-band upward and downward compressor, with Character and Vibe zones.

#### Drive & Colour

- **Clipper**: Clipper with five characters and 4x oversampling.
- **Eroder**: A very short comb whose delay is shaken by filtered noise, then soft-clipped and folded.
- **Shaper** (window): Table waveshaper whose curve is a place in a φ-field rather than a preset.
- **Smooth Shaper** (window): Eight waveshapers behind one knob, and a Twist that sweeps four modifiers at once.

#### Time & Space

- **Delay** (window): Delay with Clean, Granular, Xfade, Tape, Multi-Tap, Reverse and Buckets modes, and an effects lane in its feedback loop.
- **Featherverb** (window): An algorithmic reverb, extended with a convolution section.

#### Pitch

- **Pitch**: Pitch shifter, with an option to lock to a scale.

#### Rhythm & Glitch

- **SKLITTER** (window): Stutterer: eight slicing modes over one ring buffer, a perform circle, grain and post lanes.

#### Modulation FX

- **Automod** (window): The Automodulator: an auto-wah whose filter, comb and envelope response are read from one position in the φ-field.
- **Owlpass** (window): A dispersion (allpass group-delay) effect.
- **Phaser/Flanger** (window): Phaser and flanger, with a response view and an explore field.

#### Utility

- **Bus Utility**: Gain, pan, dual pan, width and polarity.
- **Harm** (window): Strips the fundamental with a note-tracking notch and puts a clean sine sub-harmonic back.
- **Noise**: Adds noise or pseudorandom impulses to whatever passes, through its own filter.
- **Sidechain Inject**: Brings the plugin's sidechain input into the chain at this point.
- **Stereo Balance** (work in progress): Splits the signal into comb bands and corrects each band's left/right balance, with Widen, Pan and a goniometer.

#### Modulators

- **DAHDSR**: Delay, attack, hold, decay, sustain, release envelope.
- **Follower**: Envelope follower, and a threshold that turns any signal into trigger pulses.
- **LFO**: Low-frequency oscillator with shapes, sync, phase and its own preview.
- **Macro 1**: One macro knob as a modulator device.
- **Macros**: Four macro knobs as a modulator device.
- **Macros 8**: Eight macro knobs as a modulator device.
- **Math**: Combines two modulation inputs into one output, through a transfer curve.
- **MSEG**: Multi-segment envelope: a shape made of segments you draw.
- **Note Expressions**: Seven per-note controllers (volume, pan, tune, vibrato, expression, brightness and more) as routable outputs.
- **Random Trigger**: Pseudorandom events as modulation.
- **Sample & Hold**: Sample & Hold, with a built-in noise source and a trigger threshold.
- **Step Seq**: Step sequencer: up to 32 steps of value, gate, probability, ratchet and slew, with randomisation.
- **Stereo Tool**: Left/right modulation sources (split, width) for stereo routes.
- **Tracker**: Pitch tracker: the held note's pitch as a modulation source, with a rule for which note of a chord it follows.
- **Twin Field**: Eight modulation outputs read off the φ terrain in two crossfaded layers.

#### Note FX

- **Arp** (window): Classic arpeggiator: makes notes from the held chord.
- **Pattern** (window): A terrain arpeggiator with four patterns, fills and routable outputs.

#### Containers

- **Chain** (window): Devices in series inside one slot, with its own macros and routes.
- **Rack** (window): Chains side by side, combined by mode (Parallel, Select/Blend, Mid/Side, Left/Right, Bands), each with level, mute and solo, plus eight macros.

<!-- /device-list -->

</details>

## An open standard for devices and modulation

The cards, dockable devices and unified modulation in these screenshots are meant to become an **open standard**. The test we hold it to: a device written by someone who has never read our code should drop into a chain or rack and look and behave native.

The standard has four parts, all in the tree today:

1. **A host-neutral device vocabulary** (`src/device/device.h`, `src/device/registry.h`). A device declares its controls, outputs and traits: names, ranges, units and choices, with nothing naming CLAP or Feathers. It then supplies static ops tables for what it does (audio, modulation, notes). A missing table means a missing capability.
2. **One modulation interface** (`src/device/modulatable.h`). Any widget that implements it becomes a modulation destination, with arming, glow, amount dragging and routing that behave exactly like the stock knob. It is an interface, not a widget library.
3. **The routing model** (`src/backplane/`). Routes, sources, and the small set of operations a card needs from whatever hosts its device.
4. **The card floor.** Stock cards, knobs and theme roles, which a device can use or ignore.

Only the first tier is compulsory. A device owns its UI: it can draw a bespoke card and expanded window, or fall back to the generic card, which it gets for free. Stock widgets and theme conformity are opt-in. Every device here, from the Delay to SKLITTER and the Pattern sequencer, is built on this contract, and two hosts already run it: Feathers itself and the separate Feathers Chain plugin.

What is still open, and where we want help: extracting the contract into its own package, the licence that package ships under, and proving the "drop in and look native" test at link time with devices written outside this repo. Plugin and tool authors who would build on it are the people best placed to shape it.

## Hosting: what is built, and what is planned

**Built today: exposing Feathers to the DAW ("host slots").** Every Feathers parameter can reach your DAW, at any depth of chains and racks. The synth's own parameters are host parameters, and device controls share a pool of 256 pre-declared host parameters ("slots"), in both CLAP and VST3: touch any control and it is automatically given a slot, so the DAW can record and automate it. When all 256 are in use, the least recently used slot is recycled; right-click a control and choose "Expose to host" to pin it so it is never recycled. Turning a knob records automation, DAW automation and modulation move the knob, and slots are saved with the project.

**Built, experimental and off by default: hosting third-party CLAP and VST3 plugins inside Feathers' chains and racks.** Switch "Host third-party plugins" on in the settings, and a generic wrapper lifts a plugin in as a device:

- an effect or an instrument with a stereo or mono main bus is listed after a scan, and its audio, parameters and saved state come with it; its parameters are read from the plugin and become device controls (the automatable, visible, writable ones, at most 240 bound at once), each of which takes modulation routes;
- notes reach an instrument, with their per-note expressions;
- the plugin's own editor opens in its own window (verified on Linux; the Windows and macOS builds exist but have not been tried against real plugins);
- modulation reaches a CLAP plugin as its native parameter-modulation events, which use the same base-plus-offset model as ours, so the plugin never needs to know a modulator exists; VST3 has no modulation events, so a VST3 plugin receives the modulated value as ordinary parameter changes;
- glow, arming and route editing come from our side, and the plugin runs in-process.

Not supported yet: sidechain inputs, presets and programs, MIDI controllers and pitch bend, plugins with several outputs, note effects, running the plugin out of process, and a scan that survives a plugin that crashes. Treat it as a way to try plugins in a chain, not a promise that every plugin works, and expect a plugin to take the host down with it if it misbehaves. The deeper levels of the modulation opt-in (arming and glow on the plugin's own controls) are CLAP only, and the VST3 side of the first level is a draft.

**Planned: native devices from third parties, open or closed.** Beyond wrapping any CLAP or VST3 plugin, the goal is for other people's devices to be first-class: their own cards and windows, docking, and the full modulation system (arming, glow, routes, transfer curves), exactly like the devices in these screenshots. To make that possible, the device vocabulary and modulation interface are to be published as a separate **device SDK under a permissive licence**. A device built on the SDK can be **open source or closed source**; Feathers itself stays GPL-3.0-or-later. So the roadmap for hosting is two roads:

1. **Any CLAP or VST3 plugin**, open or closed, through the generic wrapper above.
2. **Devices built on the Feathers device SDK**, open or closed, hosted natively with Feathers' cards and modulation.

If you build plugins and would like your devices to run natively inside Feathers, we would like to hear from you: the SDK's shape is still open.

## What we're looking for

The core of Feathers is, and will remain, open source under the GNU General Public License, version 3 or later (see [`LICENSE`](LICENSE) and the notices in [`THIRD-PARTY-NOTICES.md`](THIRD-PARTY-NOTICES.md)). The open device standard means anyone, us included, can build devices on top of that core. Feathers is in active development, and we would like to hear from:

- **Collaborators**: DSP, UI or platform people who want to work on a deep, test-heavy C++ codebase (CLAP, visage).
- **Design partners**: sound designers, producers and performers willing to use pre-release builds, give us patches and feedback, and help decide what the instrument should become.

## Trying it

The one-line installers are at the [top of this page](#install); they are the recommended way in. The options they take, and the manual route, follow.

On Windows the one-liner installs into `%LOCALAPPDATA%\Programs\Common\CLAP` and `…\VST3`; if your DAW doesn't scan those, add them to its plugin paths, or run PowerShell as administrator after setting `$env:FEATHERS_SYSTEM = '1'` to install into `C:\Program Files\Common Files\`. To install a particular release: `curl … | bash -s -- --version v0.1.0`, or set `$env:FEATHERS_VERSION = 'v0.1.0'` before the PowerShell line. The scripts are short and readable: [`install.sh`](scripts/install.sh), [`install.ps1`](scripts/install.ps1).

### Downloading by hand

Download the latest build from the [**Releases** page](https://github.com/owlet-labs/feathers/releases): open the newest release and take the zip for your platform from its **Assets**. No GitHub account is needed, and `SHA256SUMS.txt` beside them lets you check a download.

| Platform | Release asset | Contains |
|---|---|---|
| macOS (Apple silicon and Intel) | `feathers-<version>-macos-universal2.zip` | the synth and the Chain, as CLAP and VST3, plus `install.command` |
| Linux x86-64 | `feathers-<version>-linux-x86_64.zip` | the synth and the Chain, as CLAP and VST3, plus the synth's standalone |
| Windows x86-64 | `feathers-<version>-windows-x86_64.zip` | the synth and the Chain, as CLAP and VST3, plus the synth's standalone `.exe`; the editor is new on Windows |

For something newer than the latest release, every [`build` workflow](https://github.com/owlet-labs/feathers/actions/workflows/build.yml) run also keeps its builds as artifacts (bottom of the run's page) for 7 days; downloading those needs a signed-in GitHub account, and GitHub wraps each one in an extra zip. These are pre-release builds: expect rough edges, and please [report what you find](https://github.com/owlet-labs/feathers/issues).

**Patches and presets are not stable before 1.0.** Devices and engines are still changing, and a later build may load a saved patch, preset or DAW project differently, or not restore parts of it. Until the 1.0 release, don't rely on Feathers for projects you need to reopen exactly as they were, and keep a bounce of anything that matters.

#### Installing on macOS

Unzip the download. (A workflow artifact has one more layer: unzip it, then the `Feathers-macos-universal2-….zip` inside.)

The builds are signed ad hoc, **not notarised**, so macOS quarantines them when they are downloaded, and a DAW will refuse to load a quarantined plugin. The included installer clears the quarantine and copies the plugins into place:

1. In the unzipped folder, **right-click `install.command` and choose Open**, then click Open again. (A plain double-click is blocked the first time, because the script is downloaded and unsigned; right-click > Open is macOS's one-time exception.)
2. It copies the CLAP plugins into `~/Library/Audio/Plug-Ins/CLAP/` and the VST3 plugins into `~/Library/Audio/Plug-Ins/VST3/`, clears the quarantine on each, and prints what it installed.
3. Restart your DAW, or have it rescan its plugins.

To do it by hand instead, copy the bundles into those folders and clear the quarantine yourself:

```sh
xattr -dr com.apple.quarantine ~/Library/Audio/Plug-Ins/CLAP/feathers*.clap ~/Library/Audio/Plug-Ins/VST3/feathers*.vst3
```

If Terminal says "permission denied" for `install.command`, the executable bit was lost in transit: run `chmod +x install.command` and try again.

#### Installing on Linux

Unzip the download and copy the plugins into your user plugin folders, then rescan in your DAW:

```sh
mkdir -p ~/.clap ~/.vst3
cp -r feathers.clap feathers-chain.clap ~/.clap/
cp -r feathers.vst3 feathers-chain.vst3 ~/.vst3/
```

Feathers is built and played daily in Bitwig on Linux. If your DAW runs as a Flatpak and does not see the plugin, give it access to those folders (for example `flatpak override --user --filesystem=~/.clap --filesystem=~/.vst3 <app id>`).

#### Installing on Windows

**The Windows editor is new.** It opens inside the host's window and passes CI's tests on a real Windows desktop (it opens, sizes, follows a host resize, draws, and survives repeated open and close), but nobody on the team has a Windows machine, so it has not been played by a person yet. Please [report](https://github.com/owlet-labs/feathers/issues) anything odd. Everything else is the same build as Linux and macOS, and passes the same test suite.

Unzip the download. Inside are:

| Path | What it is |
|---|---|
| `CLAP\feathers.clap`, `CLAP\feathers-chain.clap` | the synth and the Chain, as CLAP plugins (one file each) |
| `VST3\feathers.vst3`, `VST3\feathers-chain.vst3` | the same two as VST3 plugins (one file each) |
| `Standalone-feathers_standalone\feathers-standalone.exe` | the synth as a standalone app, for MIDI and audio without a DAW (no window yet, as above) |
| `THIRD-PARTY-NOTICES.md` | the licences of what the plugins contain; keep it with them |

Copy the two `.clap` files into `C:\Program Files\Common Files\CLAP\` and the two `.vst3` files into `C:\Program Files\Common Files\VST3\` (both need administrator rights), then rescan in your DAW. **No Visual C++ runtime is needed**: the C++ runtime is linked into the plugins, which import only DLLs that ship with Windows 10 and 11.

The builds are not code-signed, so Windows marks downloaded files as coming from the internet. If your DAW will not load the plugin, unblock it: right-click the file, choose **Properties**, tick **Unblock** and click OK, or in PowerShell:

```powershell
Get-ChildItem "C:\Program Files\Common Files\CLAP\feathers*.clap", "C:\Program Files\Common Files\VST3\feathers*.vst3" | Unblock-File
```

SmartScreen may also warn about the zip or the standalone `.exe`: choose **More info**, then **Run anyway** or **Keep**.

## Getting in touch

[Open an issue](https://github.com/owlet-labs/feathers/issues) on owlet-labs/feathers and tell us what you would like to work on, build or try.

---

## Getting the source

```
git clone <this repo>
cd feathers
git submodule update --init --recursive
```

Every submodule under `libs/` is public and fetches anonymously.

## Building

Requires CMake ≥ 3.24, Ninja, and a C++20 compiler (GCC 13 or later, or Clang).

```
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

The first configure of a fresh build directory **needs network**: clap-wrapper fetches the VST3 SDK
(~47 MB) for the VST3 target and RtAudio/RtMidi for the standalone, into `build/cpm/`, and visage
fetches FreeType (and, on Linux, the Vulkan headers if none are installed) plus the glslang and
SPIRV-Cross libraries its shader compiler uses, into `build/_deps/`. Later configures reuse what is
already there. The CLAP SDK is a submodule and is not downloaded.

On Linux the editor needs fontconfig and X11/XCB headers. `.github/workflows/build.yml` lists the
packages CI installs on Ubuntu (`libfontconfig-dev`, `libx11-dev`, `libxrandr-dev`,
`libxcb-present-dev` and others). The standalone also needs ALSA headers (`libasound2-dev`). Install
`libjack-jackd2-dev` and/or `libpulse-dev` **before** the first configure if you want RtAudio to
offer those backends — its API detection is cached, so adding them later means a fresh build
directory.

`scripts/env.sh` points at one development machine's local toolchain and is for that machine only;
CI uses each platform's own toolchain and never sources it.

## Testing

```
ctest --test-dir build --output-on-failure
```

Two suites, `vox-voice` and `flagship`, carry the ctest label `platform-pinned`: they assert bake
identity to the bit, and arm64 produces different bits for the same bake. Suites that need a display
carry `headless-incompatible`. Off Linux x86-64, or without a display, run:

```
ctest --test-dir build --output-on-failure --label-exclude "platform-pinned|headless-incompatible"
```

## What the build produces

In `build/`:

| | |
|---|---|
| `feathers.clap` | the plugin; native format |
| `feathers-chain.clap` | Feathers Chain: a chain of Feathers devices, with a modulation backplane, as its own plugin |
| `feathers.vst3` | same plugin through clap-wrapper |
| `feathers-standalone` | self-hosting executable, for auditioning without a DAW |

To install the CLAP for a host to find, copy it where the host looks — `~/.clap` on Linux,
`~/Library/Audio/Plug-Ins/CLAP` on macOS — or point `CLAP_PATH` at `build/`. The VST3 goes in
`~/.vst3` or `~/Library/Audio/Plug-Ins/VST3` the same way.

The standalone takes no arguments. It opens the default audio device, binds every MIDI input port
that exists **when it starts** (so start your controller or virtual keyboard first), and runs until
interrupted.

CI builds Linux x86-64, Windows x86-64 and macOS universal2 (arm64 + x86_64) on request, and a `v*` tag
publishes them as a release. The macOS
bundles are **ad-hoc signed, not notarised** — the installer zip's `install.command` clears the
quarantine flag, or do it by hand (`xattr -dr com.apple.quarantine <path>`) until there is a
Developer ID to sign with.

## Licence

Feathers is licensed under the GNU General Public License, version 3 or later
(SPDX: `GPL-3.0-or-later`). See [`LICENSE`](LICENSE) for the full text.
Plugins loaded through CLAP or the opt-in headers: see [`LICENSE-EXCEPTION.md`](LICENSE-EXCEPTION.md).

Everything under `src/`, `tests/` and `tools/` is © Owlet Records, GPL-3.0-or-later, with one
exception: `src/fx/filter/cytomic_svf.h` is MIT by its author's carve-out (see `THIRD-PARTY-NOTICES.md`).

No GPL third-party library is linked.

The vendored dependencies keep their own licences: the CLAP SDK, clap-helpers, clap-wrapper,
sst-voicemanager, sst-cpputils, simde, visage, dr_libs and doctest are MIT, MIT-like or public
domain, and pffft is BSD-style. The VST3 SDK (MIT), RtAudio and RtMidi (MIT-style) and FreeType
(used under the FreeType License) are fetched at configure time rather than vendored.
`THIRD-PARTY-NOTICES.md` lists everything that ships, with the licence texts.

To contribute, see [`CONTRIBUTING.md`](CONTRIBUTING.md).
