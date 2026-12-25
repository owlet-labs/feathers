/*
 * Copyright © 2026 Owlet Records
 *
 * This file is part of Feathers.
 *
 * Feathers is free software: you can redistribute it and/or modify it under the
 * terms of the GNU General Public License as published by the Free Software Foundation,
 * either version 3 of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 * without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with this program.
 * If not, see <https://www.gnu.org/licenses/>.
 *
 * --- Additional terms under GNU GPL version 3 section 7 ---
 * This file requires preservation of the above copyright notice and author attribution
 * in all copies or substantial portions of this file.
 */


#pragma once

#include "device/registry.h"
#include "fx/fx_tenant.h"
#include "fx/wet_highpass.h"
#include "mod/trig.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

//--------------------------------------------------------------------------------------------------//
// CANDLE — the sound's spectrum is the wax of a candle, and it melts.                               //
//--------------------------------------------------------------------------------------------------//
//
// WHAT IT IS: the input's spectrum, caught (Freeze, on a light) or taken as it comes (Melt), is held as LAYERS of wax,
// each a magnitude and a frequency per bin and an age. A layer's wax runs down in pitch by the drip law below, clinging
// and then running; it fades by Wax; at Pool's height it stops and rings; Smoke sends a share of it up instead. Blobs
// break off whole, fall without clinging and splatter where they land. Every layer is summed into one spectrum per ear
// (Halo places each bin's wax around a head) and resynthesised with a phase that advances at the frequency its wax now
// has. Stop is the tape-stop wick: a varispeed read of the input that brakes to a halt and spins back up.
// `CONCEPT.md` has the concept.
//
// THE NUMBERS THAT DECIDE THE SOUND ARE PURE FUNCTIONS HERE, so a test restates them without the render, and the card
// draws the candle the engine runs.

namespace feathers::fx::candle {

//--------------------------------------------------------------------------------------------------//
// THE CONTROLS.                                                                                   //
//--------------------------------------------------------------------------------------------------//

enum class Param : int {
	Enabled,
	Wick,     ///< Freeze, Melt or Stop (`Wick`)
	FeedHits, ///< Off/On: a hit in the input is a light (Freeze: catch; Melt: a blob; Stop: brake)
	FeedClock, ///< Off/On: the clock lights it every Rate, while the input sounds (Marble Run's feed)
	FeedNotes, ///< Off/On: a played note lights it, on its own sample (`fx/note_onsets.h`)
	Rate,      ///< the clock's step, a musical division (Clock only)
	Poisson,   ///< Off/On: the clock's lights fall at random, Rate's step their average gap (Clock only)
	Trig,     ///< the house Trig (`mod/trig.h`): a rise is a light; in Stop, held, it holds the tape stopped
	Catch,    ///< log2(seconds): how much of the moment a Freeze light takes (Freeze only)
	Soak,     ///< 0..1: how fast the frozen wax drinks in the sound still coming in, the louder the faster (Freeze only)
	Restart,  ///< log2(seconds): the spin back up after a Stop; at the bottom, a cut (Stop only)
	Heat,     ///< 0..1: how fast drips run (Freeze, Melt); in Stop the stop's curve (`stopCurveOf`)
	StopTime, ///< log2(seconds): how long the tape takes to run down to a halt (Stop only)
	Wax,      ///< log2(seconds): how long the wax lasts; at the top, Clock: one Rate step (`waxClocked`)
	Drip,     ///< 0..1: how differently each height runs (Freeze, Melt); each band's own stop (Stop)
	Smear,    ///< 0..1: each drip's phase blurred, glassy to breathy (Freeze, Melt)
	Blobs,    ///< 0..1: how often a clump breaks off
	BlobSize, ///< 0..1: how wide a clump is, kMinBlobOctaves .. kMaxBlobOctaves
	Splat,    ///< 0..1: how hard a blob splatters where it lands
	Pool,     ///< log2(Hz): where drips gather and ring; at the bottom, no pool (Freeze, Melt); with Track, transposed by the note
	PoolTrack, ///< Off/On: the pool follows the played note, Pool's distance from kPoolTrackRefHz its transposition
	Smoke,    ///< 0..1: the share of the wax that rises instead (Freeze, Melt)
	Halo,     ///< 0..1: how far around the head the drips (or the bands) scatter
	Flicker,  ///< 0..1: how much the flame flickers — the wax's speed and level, and the noise's density, follow it
	DryLevel,   ///< 0..1: the mixer's dry — the sound coming in sent into the wet, through the tone, the cut and the wow, and heard by the noise
	WaxLevel,   ///< 0..1: the mixer's wax — the melt itself (Freeze, Melt), the tape (Stop); its level a fader's square
	BlobLevel,  ///< 0..1: the mixer's blobs — their fall
	SplatLevel, ///< 0..kSplatLevelMax: the mixer's splats — the droplets and the burst where a blob lands, up to +12 dB
	SmokeLevel, ///< 0..1: the mixer's smoke (Freeze, Melt)
	Noise,    ///< 0..1: the mixer's noise: how loud the record's noise is; 0 none
	DryOn,    ///< Off/On: each mixer channel's switch (its knob's name chip); off, its work is skipped
	WaxOn,
	BlobsOn,
	SplatOn,
	SmokeOn,
	NoiseOn,
	Play,     ///< Off/On: the record plays all the time, whatever comes in
	NoiseAttack, ///< log2(seconds): how fast the noise rises to the sound it follows
	NoiseDecay,  ///< log2(seconds): how slowly it falls after it (a time constant)
	NoiseKind,    ///< what the noise is (`NoiseKind`), a mode cell: each kind keeps its own value below
	NoiseCrackle, ///< each kind's own value, 0..1: Crackle and Digicrack the record's age, Hiss its tone, Rumble its
	NoiseDigicrack, ///< hum, Sputter the wick's wetness, Record the record's age
	NoiseHiss,
	NoiseRumble,
	NoiseSputter,
	NoiseRecord,
	NoiseFilterKind,  ///< the noise's filter (`NoiseFilterZone`), a mode cell: each kind keeps its own value below
	NoiseFilterLow,   ///< each filter kind's own value (Open has none: it is no filter), unbounded: it sweeps that kind's
	                  ///< corner and back (`sweepOf`)
	NoiseFilterBand,
	NoiseFilterHigh,
	NoiseFilterPhone,
	GritKind,         ///< the noise's dirt (`GritZone`), a mode cell: each kind keeps its own value below
	GritWarm,         ///< each grit kind's own value, unbounded: how much of it, and back (`sweepOf`)
	GritFuzz,
	GritCrush,
	GritDecimate,
	ToneOn,           ///< what the noise's tone (Filter and Grit) shapes: the noise alone, or all the wet, noise and all
	NoiseDensity, ///< 0..1: how often the record crackles and spits, a quarter as often to four times; a half is as made
	NoiseSize,    ///< 0..1: how big its clicks, pops and spits are, a third as big to three times; a half is as made
	NoiseAmbient, ///< 0..1: how loud the record's steady bed (its hiss and rumble) is against its crackle; a half is as made
	Cut,      ///< 0..1: the lacquer cut — the wet's band narrowed and its level pressed together; 0 none
	Wear,     ///< 0..1: each layer's highs fade faster than its lows (Freeze, Melt); 0 none
	Wow,      ///< 0..1: the pitch drifting, a warped plate's wow and, higher, flutter; 0 none
	Back,     ///< Off/On: a Stop's release is a backspin, not a spin-up (Stop only)
	HpWet,    ///< log2(Hz): the wax's highpass, after it and inside the mix (`fx/wet_highpass.h`); bottom off
	SubThru,  ///< Off/On: give back from the dry what HP Wet took
	Mix,      ///< dry to wax, 0..1; under Dub, how much wax beside a whole dry
	Dub,      ///< Mix or Dub (the Mix knob's name chip): the dry stops being a crossfade and is whole beside the wax
	Seed,     ///< which drips run fast, where around the head each falls, which blobs break
	kCount,
};

enum class Wick : int { Freeze, Melt, Stop, kCount };
inline constexpr uint32_t kWicks = static_cast<uint32_t>(Wick::kCount);
inline constexpr const char* kWickNames[] = { "Freeze", "Melt", "Stop" };
inline constexpr const char* kOffOnNames[] = { "Off", "On" };
inline constexpr const char* kMixDubNames[] = { "Mix", "Dub" };
inline constexpr int16_t kWickControl = static_cast<int16_t>(Param::Wick);
inline constexpr uint32_t kFreezeBit = 1u << static_cast<unsigned>(Wick::Freeze);
inline constexpr uint32_t kMeltBit = 1u << static_cast<unsigned>(Wick::Melt);
inline constexpr uint32_t kStopBit = 1u << static_cast<unsigned>(Wick::Stop);
/// WHAT LIGHTS IT: Marble Run's three feeds, each its own toggle, and the Trig always. The clock's Rate and Poisson are
/// gated on Clock.
inline constexpr int16_t kFeedClockControl = static_cast<int16_t>(Param::FeedClock);
inline constexpr uint32_t kFeedOn = 1u << 1;
inline constexpr size_t kDefaultRate = 9; // 1/8
inline constexpr double kFallbackSecondsPerBeat = 0.5;
/// THE CLOCK LIGHTS ONLY WHILE THE INPUT SOUNDS: its onset follower or its sample above this.
inline constexpr float kClockFloor = 1.0e-3f;

/// THE RECORD's NOISE: four kinds and Record, all four together.
enum class NoiseKind : int { Crackle, Digicrack, Hiss, Rumble, Sputter, Record, kCount };
inline constexpr uint32_t kNoiseKinds = static_cast<uint32_t>(NoiseKind::kCount);
inline constexpr const char* kNoiseKindNames[] = { "Crackle", "Digicrack", "Hiss", "Rumble", "Sputter", "Record" };

/// THE NOISE's LEVEL AT NOISE 1, over the layers' own (`kDustLevel`, `kHissLevel`, ...): about +18 dB.
inline constexpr double kNoiseGain = 8.0;
/// THE DRY SEND's WOW: the send read from a line whose delay moves as the platter's speed does (its rate 1 - the wow's
/// ratio a sample), held about a centre of kDryWowDelaySeconds while Wow is up (none at Wow 0: the input itself, to
/// the bit), the centre eased over kDryWowEaseSeconds.
inline constexpr double kDryWowDelaySeconds = 0.008;
inline constexpr double kDryWowEaseSeconds = 0.5;
inline constexpr int kDryLineSamples = 4096;
/// THE MIXER's LAW: a fader's level is its square, so 1 is unity and the bottom none. Splat's goes on to
/// kSplatLevelMax, four times as loud (+12 dB): a splat is a short thing, and wants the room.
inline constexpr double kSplatLevelMax = 2.0;
[[nodiscard]] inline double levelOf(float fader, double top = 1.0) noexcept {
	const double v = std::clamp(static_cast<double>(fader), 0.0, top);
	return v * v;
}
/// THE NOISE FOLLOWS THE WET: its level is the wax's (as it would be with every fader up; in Stop, the sound going onto
/// the tape), a follower that rises by Attack and falls by Decay (time constants), as a share of the wet's own recent
/// peak — a reference that jumps to every new peak and falls by kNoiseRefSeconds, never below kNoiseFollowFloor. So a
/// quiet wet excites the noise as fully as a loud one, the noise is whole while the wet is at its height and follows it
/// down from there; Play holds it whole. It hears the dry the mixer sends too; with every candle fader down and no dry
/// sent, there is nothing to follow.
inline constexpr double kNoiseRefSeconds = 8.0;
inline constexpr double kNoiseFollowFloor = 0.03; // -30 dBFS
inline constexpr double kNoiseAttackLog2Min = -9.965784284662087; // log2(0.001)
inline constexpr double kNoiseAttackLog2Max = 0.0;                // 1 s
inline constexpr double kNoiseAttackLog2Default = kNoiseAttackLog2Min;
inline constexpr double kNoiseDecayLog2Min = -5.643856189774724;  // log2(0.02)
inline constexpr double kNoiseDecayLog2Max = 3.0;                 // 8 s
inline constexpr double kNoiseDecayLog2Default = -3.058893689053568; // log2(0.12)
/// THE DEFAULT DECAY, seconds.
inline constexpr double kNoiseRelease = 0.12;
[[nodiscard]] inline double noiseEnvSecondsOf(float log2Seconds, double lo, double hi) noexcept {
	return std::exp2(std::clamp(static_cast<double>(log2Seconds), lo, hi));
}
/// THE FOLLOWER's SMOOTHING, a time constant in seconds, both ways: a bass's ripple off the peaks.
inline constexpr double kNoiseFollowSmooth = 0.005;
/// THE NOISE's OFF: the follower below this share of full, the record has stopped (-60 dB of it), exactly.
inline constexpr double kNoiseOff = 1.0e-3;

/// THE NOISE's FILTER: a kind with its own value per kind (Marble Run's Clack Material, a mode cell), so turning a
/// value never rolls into the next kind. Open (no filter, and no value), Low (a lowpass coming down),
/// Band (a bandpass going up), High (a highpass going up), Phone (a telephone's band, narrowing and driven).
enum class NoiseFilterZone : int { Open, Low, Band, High, Phone, kCount };
inline constexpr uint32_t kNoiseFilterZones = static_cast<uint32_t>(NoiseFilterZone::kCount);
inline constexpr const char* kNoiseFilterNames[] = { "Open", "Low", "Band", "High", "Phone" };
/// THE NOISE's GRIT, the same way: Warm (soft saturation), Fuzz (a hard clip), Crush (fewer bits), Decimate (a lower
/// rate). Every kind's value 0 is none of it.
enum class GritZone : int { Warm, Fuzz, Crush, Decimate, kCount };
inline constexpr uint32_t kGritZones = static_cast<uint32_t>(GritZone::kCount);
inline constexpr const char* kGritNames[] = { "Warm", "Fuzz", "Crush", "Decimate" };
/// WHAT THE TONE SHAPES: the noise alone, or all of the wet — the wax (in Stop, the tape) and the noise with it — through
/// the same Filter and Grit, at the noise's scale (the wet over kNoiseGain in, and back).
enum class ToneOn : int { Noise, All, kCount };
inline constexpr const char* kToneOnNames[] = { "Noise", "All" };
inline constexpr int16_t kNoiseFilterControl = static_cast<int16_t>(Param::NoiseFilterKind);
inline constexpr int16_t kGritControl = static_cast<int16_t>(Param::GritKind);
/// A KIND's VALUE IS UNBOUNDED, a drag window as Marble Run's are; it is heard as a sweep that goes there and back:
/// 0 at 0, 1 at 1, 0 again at 2, and so on, so turning it never runs off an end.
inline constexpr double kKindCoordMax = 8388608.0;
[[nodiscard]] inline double sweepOf(float value) noexcept {
	const double f = static_cast<double>(value) * 0.5 - std::floor(static_cast<double>(value) * 0.5);
	return 1.0 - std::fabs(2.0 * f - 1.0);
}
/// THE FILTER's CORNERS for a kind and a sweep: lowpass, highpass, band (each 0: none), and the Phone's drive.
struct NoiseFilter {
	double lowpass = 0.0;  ///< Hz; 0 none
	double highpass = 0.0; ///< Hz; 0 none
	double bandHz = 0.0;   ///< Hz; 0 none
	double drive = 1.0;
};
[[nodiscard]] inline NoiseFilter noiseFilterOf(NoiseFilterZone kind, double at) noexcept {
	const auto sweep = [&](double a, double b) { return a * std::pow(b / a, at); };
	NoiseFilter f;
	switch (kind) {
	case NoiseFilterZone::Open: break; // no filter
	case NoiseFilterZone::Low: f.lowpass = at > 0.0 ? sweep(20000.0, 600.0) : 0.0; break;
	case NoiseFilterZone::Band: f.bandHz = sweep(200.0, 6000.0); break;
	case NoiseFilterZone::High: f.highpass = at > 0.0 ? sweep(20.0, 4000.0) : 0.0; break;
	default:
		f.highpass = sweep(300.0, 800.0);
		f.lowpass = sweep(3400.0, 1800.0);
		f.drive = 1.0 + 6.0 * at;
		break;
	}
	return f;
}
/// GRIT: Warm's drive, Fuzz's ceiling, Crush's bits, Decimate's hold, from the zone and its place.
[[nodiscard]] inline double warmDriveOf(double at) noexcept { return 20.0 * at; }
[[nodiscard]] inline double fuzzCeilingOf(double at) noexcept { return 0.3 * (1.0 - 0.9 * at); }
/// FUZZ's CURVE: c x sign(x) x (|x| / c)^(1 - kFuzzBend x at), clipped at the ceiling c — quiet parts lifted toward it,
/// so it bends the wave at any level, not only past the ceiling.
inline constexpr double kFuzzBend = 0.85;
[[nodiscard]] inline double fuzzOf(double x, double at, double ceiling) noexcept {
	const double a = std::fabs(x);
	if (a >= ceiling) {
		return x < 0.0 ? -ceiling : ceiling;
	}
	const double y = ceiling * std::pow(a / ceiling, 1.0 - kFuzzBend * std::clamp(at, 0.0, 1.0));
	return x < 0.0 ? -y : y;
}
[[nodiscard]] inline double crushBitsOf(double at) noexcept { return 16.0 - 13.0 * at; }
[[nodiscard]] inline int decimateHoldOf(double at) noexcept { return std::max(1, static_cast<int>(std::lround(std::exp2(4.5 * at)))); }
[[nodiscard]] inline double densityOf(float density) noexcept {
	return std::exp2(4.0 * (std::clamp(static_cast<double>(density), 0.0, 1.0) - 0.5));
}
/// THE NOISE's SHAPE is three controls in one cell (a `PillStack`, Spectral's three-slider cell): Density, Size, Ambient.
/// SIZE: every click's, pop's and spit's size x 3^(2 (Size - 1/2)), a third to three times.
[[nodiscard]] inline double sizeOf(float size) noexcept {
	return std::pow(3.0, 2.0 * (std::clamp(static_cast<double>(size), 0.0, 1.0) - 0.5));
}
/// AMBIENT: the steady bed's level (the hiss and the rumble, the record turning with nothing on it), (2 x Ambient)^2 —
/// none at 0, as made at a half, four times at 1 — so the crackle can stand alone or sit in a room of surface noise.
[[nodiscard]] inline double ambientOf(float ambient) noexcept {
	const double a = 2.0 * std::clamp(static_cast<double>(ambient), 0.0, 1.0);
	return a * a;
}
inline constexpr int16_t kNoiseKindControl = static_cast<int16_t>(Param::NoiseKind);
[[nodiscard]] constexpr uint32_t noiseBit(NoiseKind k) noexcept {
	return 1u << static_cast<unsigned>(k);
}

//--------------------------------------------------------------------------------------------------//
// THE NUMBERS.                                                                                    //
//--------------------------------------------------------------------------------------------------//

inline constexpr double kPi = 3.141592653589793;
inline constexpr double kTwoPi = 6.283185307179586;

/// THE TRANSFORM: kFftAt48k at 48 kHz, the nearest power of two to the same length in time at any other rate, a hop of
/// a quarter. Hann on both sides: the squared window overlap-adds to 1.5.
inline constexpr int kFftAt48k = 2048;
inline constexpr int kOverlap = 4;
inline constexpr double kOlaGain = 1.5;
[[nodiscard]] inline int fftSizeFor(double sampleRate) noexcept {
	const double ideal = kFftAt48k * sampleRate / 48000.0;
	const int e = static_cast<int>(std::lround(std::log2(std::max(256.0, ideal))));
	return 1 << std::clamp(e, 10, 14);
}

/// LAYERS OF WAX the candle holds at once (Freeze lights, Melt's slices, blobs, droplets, impacts).
inline constexpr int kLayers = 48;
/// MELT SLICES THE INPUT INTO LAYERS this long at the least, longer for long Wax so a tail fits in the layers.
inline constexpr double kMeltLayerSeconds = 0.05;
inline constexpr double kMeltLayersPerWax = 24.0;

inline constexpr double kCatchLog2Min = -6.643856189774724;   // log2(0.010)
inline constexpr double kCatchLog2Max = 0.0;                  // log2(1.0)
inline constexpr double kCatchLog2Default = -4.643856189774724; // log2(0.040)
inline constexpr double kRestartLog2Min = -5.643856189774724;  // log2(0.020): a cut
inline constexpr double kRestartLog2Max = 2.0;                 // log2(4.0)
inline constexpr double kRestartLog2Default = -1.3219280948873622; // log2(0.400)
inline constexpr double kWaxLog2Min = -3.321928094887362;      // log2(0.1)
inline constexpr double kWaxLog2Max = 4.906890595608519;       // log2(30): the top is a hold
inline constexpr double kWaxLog2Default = 2.0;                 // log2(4)
inline constexpr double kPoolLog2Min = 4.321928094887362;      // log2(20): no pool
inline constexpr double kPoolLog2Max = 10.965784284662087;     // log2(2000)
/// MELT'S WAX AT THE TOP: Melt keeps taking the input in, so a hold would pile up without end; the top is this long.
inline constexpr float kHeatDefault = 0.35f;

/// THE DRIP LAW: after age t a drip has fallen accel x speed x t^2 / 2 octaves — it clings, then runs. Heat sets the
/// acceleration, heat^2 of kMaxAccel octaves a second a second; at 0 the wax stays where it is.
inline constexpr double kMaxAccel = 24.0;
[[nodiscard]] inline double accelOf(float heat) noexcept {
	const double h = std::clamp(static_cast<double>(heat), 0.0, 1.0);
	return kMaxAccel * h * h;
}
[[nodiscard]] inline double fallOctaves(double accel, double speed, double age) noexcept {
	return 0.5 * accel * speed * age * age;
}

/// DRIP: each height's speed, 2^(Drip x kDripOctaves x field) — the field a sum of three seeded sines along the candle
/// in octaves, smooth, so neighbouring heights run together; at Drip 0 every height runs at 1.
inline constexpr double kDripOctaves = 1.5;
inline constexpr std::array<double, 3> kDripWaveOctaves { 2.3, 1.1, 0.53 };
inline constexpr std::array<double, 3> kDripWaveWeights { 0.5, 0.3, 0.2 };
struct DripField {
	std::array<double, 3> phase {};
};
[[nodiscard]] inline double dripFieldAt(const DripField& f, double octaves) noexcept {
	double v = 0.0;
	for (size_t i = 0; i < 3; ++i) {
		v += kDripWaveWeights[i] * std::sin(kTwoPi * octaves / kDripWaveOctaves[i] + f.phase[i]);
	}
	return v;
}
[[nodiscard]] inline double dripSpeedOf(float drip, double field) noexcept {
	return std::exp2(std::clamp(static_cast<double>(drip), 0.0, 1.0) * kDripOctaves * field);
}

/// WAX: a layer's amplitude falls 60 dB over Burn. AT THE TOP, CLOCK: Burn is the clock's Rate step (the song's grid,
/// the master strip's Clock): in Freeze a moment is held until the next grid line at least half a step after it was
/// caught (or the next light), then let go over a step (-60 dB); in Melt a slice lasts a step; in Stop a hit holds the
/// tape stopped until the next line.
[[nodiscard]] inline bool waxClocked(float waxLog2) noexcept {
	return static_cast<double>(waxLog2) >= kWaxLog2Max - 1.0e-6;
}
[[nodiscard]] inline double waxSecondsOf(Wick wick, float waxLog2, double stepSeconds) noexcept {
	if (waxClocked(waxLog2) && wick == Wick::Melt) {
		return stepSeconds;
	}
	return std::exp2(std::clamp(static_cast<double>(waxLog2), kWaxLog2Min, kWaxLog2Max));
}
/// THE CLOCK's STEP, seconds: Rate's division at the song's tempo (kFallbackSecondsPerBeat without one).
[[nodiscard]] inline double clockStepSecondsOf(int rate, double secondsPerBeat) noexcept {
	const int r = std::clamp(rate, 0, static_cast<int>(device::kDivisionCount) - 1);
	return device::kDivisionBeats[static_cast<size_t>(r)] * (secondsPerBeat > 0.0 ? secondsPerBeat : kFallbackSecondsPerBeat);
}
/// SOAK: each hop the newest frozen layer takes a share a of the input's spectrum, its power (1 - a) P + a |X|^2, a =
/// 1 - exp(-dt / soakSecondsOf(soak, loud)), `loud` the input's slow level over kSoakFull (held at 1); silent, none.
/// At full Soak and a loud input the time constant is kSoakFastestSeconds, an eighth of the way down, eight times it.
inline constexpr double kSoakFastestSeconds = 1.0;
inline constexpr double kSoakFull = 0.25; // -12 dBFS
[[nodiscard]] inline double soakShareOf(float soak, double loud, double dt) noexcept {
	const double s = std::clamp(static_cast<double>(soak), 0.0, 1.0);
	const double l = std::clamp(loud / kSoakFull, 0.0, 1.0);
	if (s <= 0.0 || l <= 0.0) {
		return 0.0;
	}
	const double tau = kSoakFastestSeconds * std::exp2(3.0 * (1.0 - s)) / l;
	return 1.0 - std::exp(-dt / tau);
}
/// THE AMPLITUDE A LAYER KEEPS over `dt` seconds of a `seconds`-long decay (-60 dB); 1 for a hold (seconds <= 0).
[[nodiscard]] inline double decayOver(double dt, double seconds) noexcept {
	return seconds > 0.0 ? std::pow(10.0, -3.0 * dt / seconds) : 1.0;
}
/// MELT's SLICE LENGTH and its LEVEL: each slice's mean power, scaled so the sum of every slice still fading is, on
/// average over a slice, the input's power. The slices add as powers: at a share x of the way through a slice the sum
/// is norm^2 g^(2x) / (1 - g^2), g the amplitude a slice keeps over one; its mean over x is norm^2 / (-2 ln g), so
/// norm = sqrt(-2 ln g). (The newest slice is still being gathered, so the sum is never the sum from k = 0.)
[[nodiscard]] inline double meltSliceSeconds(double waxSeconds) noexcept {
	return std::max(kMeltLayerSeconds, waxSeconds / kMeltLayersPerWax);
}
[[nodiscard]] inline double meltNormOf(double sliceSeconds, double waxSeconds) noexcept {
	const double g = decayOver(sliceSeconds, waxSeconds);
	return std::sqrt(std::max(0.0, -2.0 * std::log(g)));
}

/// SMOKE: up to this share of each layer's power rises instead, by the same law, fading twice as fast.
inline constexpr double kMaxSmokeShare = 0.5;
inline constexpr double kSmokeDecayShare = 0.5;

/// BLOBS: up to kMaxBlobsPerSecond break off; each falls kBlobBoost x faster from kBlobHeadSeconds into its fall, at no
/// less than kBlobMinAccel even at Heat 0; it is Blob Size wide around the thickest wax.
inline constexpr double kMaxBlobsPerSecond = 3.0;
/// THE BLOBS FOLLOW THE SOUND COMING IN: Blobs x kMaxBlobsPerSecond is their rate at a steady level of kBlobFull and up;
/// quieter, fewer (silent, none); and as the level rises, more — its rise a second, over kBlobFull, times
/// kBlobRiseSeconds, added — so an onset shakes clumps loose. Held to kBlobShareMax times the steady rate.
inline constexpr double kBlobFull = 0.25; // -12 dBFS
inline constexpr double kBlobRiseSeconds = 0.1;
inline constexpr double kBlobShareMax = 4.0;
[[nodiscard]] inline double blobShareOf(double level, double risePerSecond) noexcept {
	const double steady = std::clamp(level / kBlobFull, 0.0, 1.0);
	const double rise = std::max(0.0, risePerSecond) * kBlobRiseSeconds / kBlobFull;
	return std::min(kBlobShareMax, steady + rise);
}
inline constexpr double kBlobBoost = 3.0;
inline constexpr double kBlobHeadSeconds = 0.3;
inline constexpr double kBlobMinAccel = 6.0;
inline constexpr double kMinBlobOctaves = 1.0 / 12.0;
inline constexpr double kMaxBlobOctaves = 1.0;
[[nodiscard]] inline double blobOctavesOf(float size) noexcept {
	return kMinBlobOctaves + std::clamp(static_cast<double>(size), 0.0, 1.0) * (kMaxBlobOctaves - kMinBlobOctaves);
}
[[nodiscard]] inline double blobAccelOf(double accel) noexcept {
	return kBlobBoost * std::max(accel, kBlobMinAccel);
}
/// WHERE A BLOB LANDS without a pool: here, the candle's base.
inline constexpr double kBaseHz = 30.0;
/// SPLAT: a landed blob's energy, at kSplatBoost, (a blob keeps its level as it falls: it is a clump, not a film) dealt to 1 + Splat x
/// (kMaxDroplets - 1) droplets, each bounced back up a seeded kReboundMin..1 of kRebound x the octaves the blob fell and
/// on by a seeded share of Splat x kSplatOctaves, fading in kDropletSeconds, and an impact of noise at Splat x
/// kImpactGain of its level fading in kImpactSeconds. At Splat 0 a blob lands softly: it joins the pool, or falls out
/// of hearing.
inline constexpr int kMaxDroplets = 7;
inline constexpr double kSplatOctaves = 2.5;
inline constexpr double kRebound = 0.8;
inline constexpr double kReboundMin = 0.6;
inline constexpr double kDropletSeconds = 0.3;
inline constexpr double kImpactSeconds = 0.05;
inline constexpr double kImpactGain = 1.0;
/// A SPLAT IS AN EVENT, LOUDER THAN THE CLUMP IT WAS: its droplets and its impact at kSplatBoost (+8 dB) of the blob's
/// level, so at Splat's fader's unity it lands about as loud as the blob fell.
inline constexpr double kSplatBoost = 2.5;
[[nodiscard]] inline int dropletsOf(float splat) noexcept {
	return 1 + static_cast<int>(std::lround(std::clamp(static_cast<double>(splat), 0.0, 1.0) * (kMaxDroplets - 1)));
}

/// HALO: a drip at side s (-1 left .. 1 right, Halo x its own place) reaches the far ear kMaxItdSeconds x |s| late and
/// through the head's shadow, a lowpass closing from kShadowTopHz by kShadowOctaves x |s|. A drip swings
/// kSwingPerOctave of the way round for every octave it falls.
inline constexpr double kMaxItdSeconds = 0.00066;
/// A STOPPING BAND's HALO EASES IN over this from the stop's start, its far ear's delay and shadow growing from none,
/// so the brake's first moment does not jump that ear.
inline constexpr double kHaloInSeconds = 0.05;
inline constexpr double kShadowTopHz = 18000.0;
inline constexpr double kShadowOctaves = 3.0;
inline constexpr double kSwingPerOctave = 0.15;
/// A PLACE IS SMOOTH ALONG THE CANDLE: one seeded value every kSideOctaves, eased between.
inline constexpr double kSideOctaves = 0.5;
[[nodiscard]] inline double shadowHzOf(double side) noexcept {
	return kShadowTopHz * std::exp2(-kShadowOctaves * std::min(1.0, std::fabs(side)));
}
[[nodiscard]] inline double shadowGainOf(double hz, double cornerHz) noexcept {
	const double r = hz / std::max(1.0, cornerHz);
	return 1.0 / std::sqrt(1.0 + r * r);
}
inline constexpr int kShadowSteps = 32;

/// STOP: the tape brakes from speed 1 to 0 over T, speed 1 - (t / T)^2 — it hangs, then plunges — so it falls
/// t^3 / (3 T^2) behind the input; Stop Time is T, kStopShortestSeconds to kStopLongestSeconds, even in octaves. Its level follows its speed, as a tape head's does. It spins back up over R by the law reversed, speed
/// 1 - (1 - t / R)^2, then crossfades onto the input over kRestartFadeSeconds — at equal power, tape by cos and input by
/// sin of a quarter turn, since the tape is that far behind and the two are different moments of the sound. With Drip up
/// the stopping tape is the bands' sum (an allpass of the input): the tape blends to it over kBandBlendSeconds as a
/// stop starts and back to the input itself once every band is live, so neither end jumps the waveform.
inline constexpr double kStopLongestSeconds = 4.0;
inline constexpr double kStopShortestSeconds = 0.08;
inline constexpr double kRestartFadeSeconds = 0.15;
inline constexpr double kBandBlendSeconds = 0.03;
[[nodiscard]] inline double fadeTapeOf(double fade) noexcept { return std::cos(1.5707963267948966 * std::clamp(fade, 0.0, 1.0)); }
[[nodiscard]] inline double fadeInputOf(double fade) noexcept { return std::sin(1.5707963267948966 * std::clamp(fade, 0.0, 1.0)); }
inline constexpr double kCutFadeSeconds = 0.005;
inline constexpr double kStopTimeLog2Min = -3.643856189774724; // log2(0.08)
inline constexpr double kStopTimeLog2Max = 2.0;                 // log2(4)
inline constexpr double kStopTimeLog2Default = 0.0;             // 1 s
[[nodiscard]] inline double stopSecondsOf(float stopTimeLog2) noexcept {
	return std::exp2(std::clamp(static_cast<double>(stopTimeLog2), kStopTimeLog2Min, kStopTimeLog2Max));
}
/// HEAT IN STOP IS THE STOP's CURVE: the brake's speed 1 - (t / T)^p and the spin's 1 - (1 - t / R)^p, p from Heat —
/// 1 at Heat 0 (an even run-down, a turntable losing its power), 2 at kHeatDefault (it hangs, then plunges), 4 at the
/// top (it hangs longer and drops at the last).
/// KEYTRACK: with Track on the pool sits at the played note's pitch, moved by Pool's distance from kPoolTrackRefHz
/// (middle C), held in Pool's range; Pool's bottom is still no pool.
inline constexpr double kPoolTrackRefHz = 261.6255653005986;
[[nodiscard]] inline double noteHzOf(int key) noexcept { return 440.0 * std::exp2((static_cast<double>(key) - 69.0) / 12.0); }
[[nodiscard]] inline double trackedPoolLog2(float poolLog2, int key) noexcept {
	const double moved = std::log2(noteHzOf(key)) + static_cast<double>(poolLog2) - std::log2(kPoolTrackRefHz);
	return std::clamp(moved, kPoolLog2Min + 1.0e-3, kPoolLog2Max);
}
[[nodiscard]] inline double stopCurveOf(float heat) noexcept {
	const double h = std::clamp(static_cast<double>(heat), 0.0, 1.0);
	const double d = static_cast<double>(kHeatDefault);
	return h <= d ? 1.0 + h / d : 2.0 + 2.0 * (h - d) / (1.0 - d);
}
[[nodiscard]] inline double brakeSpeed(double t, double stopSeconds, double curve = 2.0) noexcept {
	const double u = std::clamp(t / std::max(1.0e-9, stopSeconds), 0.0, 1.0);
	return 1.0 - std::pow(u, curve);
}
[[nodiscard]] inline double brakeLag(double t, double stopSeconds, double curve = 2.0) noexcept {
	const double tt = std::clamp(t, 0.0, stopSeconds);
	return tt * std::pow(tt / std::max(1.0e-9, stopSeconds), curve) / (curve + 1.0);
}
[[nodiscard]] inline double spinSpeed(double t, double restartSeconds, double curve = 2.0) noexcept {
	const double u = 1.0 - std::clamp(t / std::max(1.0e-9, restartSeconds), 0.0, 1.0);
	return 1.0 - std::pow(u, curve);
}
[[nodiscard]] inline bool restartCuts(float restartLog2) noexcept {
	return static_cast<double>(restartLog2) <= kRestartLog2Min + 1.0e-6;
}
/// STOP's BANDS when Drip is up: split at these, each band its own stop time, T x 2^(Drip x kStopDripOctaves x u) with
/// u a seeded -1..1 for the band; a blob band stops at kBlobStopShare of its time and splats.
inline constexpr int kStopBands = 5;
inline constexpr std::array<double, kStopBands - 1> kStopSplitHz { 200.0, 600.0, 2000.0, 6000.0 };
inline constexpr double kStopDripOctaves = 1.5;
inline constexpr double kBlobStopShare = 0.3;

/// THE RECORD: 33 1/3 rpm, a turn every 1.8 s.
inline constexpr double kTurnSeconds = 1.8;
/// CRACKLE IS TWO LAYERS AND A PLAYBACK CHAIN, as a record is heard:
///   THE DUST BED — a dense frying of tiny ticks, kDustRateMin to kDustRateMax a second by the record's age, each a
///   single near-impulse of about kDustLevel through a band around kDustBandHz, so they blur into a texture rather than
///   being heard one by one;
///   THE POPS — sparse, kCrackleRateMin to kCrackleRateMax a second, each a Pareto size of index kCrackleShapeFresh to
///   kCrackleShapeWorn (lower: more big ones) over kCrackleFloor: a burst of noise a fraction of a millisecond to a
///   couple long, fading, through a lowpass at kPopHz, so it thumps rather than ticks;
///   THE PLAYBACK — both through a highpass at kPlaybackLowHz and a lowpass from kPlaybackFreshHz (a fresh record) to
///   kPlaybackWornHz (a worn one): the cartridge and the preamp, dull and warm.
/// A worn record (age past half) adds up to kMaxScratches scratches, each a pop every turn.
inline constexpr double kDustRateMin = 300.0;
inline constexpr double kDustRateMax = 2500.0;
inline constexpr double kDustLevel = 0.03;
inline constexpr double kDustBandHz = 3000.0;
inline constexpr double kCrackleRateMin = 0.4;
inline constexpr double kCrackleRateMax = 9.0;
inline constexpr double kCrackleShapeFresh = 2.4;
inline constexpr double kCrackleShapeWorn = 1.5;
inline constexpr double kCrackleFloor = 0.03;
inline constexpr double kCrackleCap = 0.6;
inline constexpr double kPopHz = 2500.0;
inline constexpr double kPopMinSeconds = 0.0004;
inline constexpr double kPopMaxSeconds = 0.0025;
inline constexpr double kPlaybackLowHz = 40.0;
inline constexpr double kPlaybackFreshHz = 9000.0;
inline constexpr double kPlaybackWornHz = 5000.0;
[[nodiscard]] inline double dustRateOf(double age) noexcept {
	return kDustRateMin * std::pow(kDustRateMax / kDustRateMin, std::clamp(age, 0.0, 1.0));
}
[[nodiscard]] inline double playbackHzOf(double age) noexcept {
	return kPlaybackFreshHz * std::pow(kPlaybackWornHz / kPlaybackFreshHz, std::clamp(age, 0.0, 1.0));
}
inline constexpr int kMaxScratches = 4;
inline constexpr int kClickVoices = 12;
[[nodiscard]] inline double crackleRateOf(double age) noexcept {
	return kCrackleRateMin * std::pow(kCrackleRateMax / kCrackleRateMin, std::clamp(age, 0.0, 1.0));
}
[[nodiscard]] inline double crackleShapeOf(double age) noexcept {
	return kCrackleShapeFresh + (kCrackleShapeWorn - kCrackleShapeFresh) * std::clamp(age, 0.0, 1.0);
}
/// A CLICK's SIZE from a uniform draw u in (0, 1]: the floor x u^(-1 / shape), held under the cap.
[[nodiscard]] inline double clickSizeOf(double u, double shape) noexcept {
	return std::min(kCrackleCap, kCrackleFloor * std::pow(std::max(u, 1.0e-12), -1.0 / shape));
}
[[nodiscard]] inline int scratchesOf(double age) noexcept {
	return std::clamp(static_cast<int>(std::floor((std::clamp(age, 0.0, 1.0) - 0.5) * 2.0 * kMaxScratches + 0.5)), 0, kMaxScratches);
}
/// HISS, its level at Noise 1 (rms), its top's corner from dark to bright; RUMBLE's level and its hum's.
inline constexpr double kHissLevel = 0.012;
inline constexpr double kHissDarkHz = 5000.0;
inline constexpr double kHissBrightHz = 16000.0;
inline constexpr double kRumbleLevel = 0.03;
inline constexpr double kRumbleHz = 28.0;
inline constexpr double kHumHz = 50.0;
inline constexpr double kHumLevel = 0.01;
/// EVERY KIND HEARS THE SHAPE'S THREE (Density, Size, Ambient), each in its own way:
///   Crackle and Digicrack — how often, how big, and a bed under them: a soft surface (pink through the dust's band) for
///   Crackle, a bright digital floor (white, its lows cut) for Digicrack;
///   Hiss — Density how grainy (past a half, a sizzle of grains up to kHissGrainsMax a second; below, the breathing
///   stilled), Size how full (its top closing, darker and broader), Ambient its level;
///   Rumble — Density how often the platter thumps (kThumpsPerSecond at a half, by densityOf), Size how deep (its
///   corner and its thumps' pitch down, the thumps bigger), Ambient the steady rumble's level;
///   Sputter — how often, how big, and the flame's soft roar under them, breathing with the flicker.
inline constexpr double kCrackleBedLevel = 0.004;
inline constexpr double kDigiFloorLevel = 0.003;
inline constexpr double kRoarLevel = 0.006;
inline constexpr double kRoarHz = 400.0;
inline constexpr double kHissGrainsMax = 600.0;
inline constexpr double kHissGrainSeconds = 0.004;
inline constexpr double kThumpsPerSecond = 1.2;
inline constexpr double kThumpSeconds = 0.12;
inline constexpr double kThumpHz = 55.0;
inline constexpr double kThumpLevel = 0.05;
/// HISS's FULLNESS: its top's corner x 2^(-2 (Size - 1/2)); RUMBLE's DEPTH: its corner and thumps x 2^(-1.5 (Size - 1/2)).
[[nodiscard]] inline double hissSizeOf(float size) noexcept {
	return std::exp2(-2.0 * (std::clamp(static_cast<double>(size), 0.0, 1.0) - 0.5));
}
[[nodiscard]] inline double rumbleDepthOf(float size) noexcept {
	return std::exp2(-1.5 * (std::clamp(static_cast<double>(size), 0.0, 1.0) - 0.5));
}
/// HISS's GRAIN: past a half, how much of it is grains, 0..1; below, how much of the turn's breathing is left, 1..0.
[[nodiscard]] inline double hissGrainOf(float density) noexcept {
	return std::max(0.0, 2.0 * (std::clamp(static_cast<double>(density), 0.0, 1.0) - 0.5));
}
[[nodiscard]] inline double hissBreathOf(float density) noexcept {
	return std::min(1.0, 2.0 * std::clamp(static_cast<double>(density), 0.0, 1.0));
}

/// SPUTTER: bursts a second at rest for a dry wick, (1 + wet) times that for a wet one and up to three times more
/// with the flicker; a burst's length and its spits a second.
inline constexpr double kSputterBursts = 2.0;
inline constexpr double kSputterBurstSeconds = 0.08;
inline constexpr double kSputterSpits = 260.0;

/// FLICKER: three smoothed random walks at these rates, and gusts.
inline constexpr std::array<double, 3> kFlickerHz { 1.3, 3.7, 7.9 };
inline constexpr double kGustsPerSecond = 0.25;
inline constexpr double kGustSeconds = 0.35;
inline constexpr double kFlickerHeat = 0.5;   ///< Heat's acceleration up to half again
inline constexpr double kFlickerLevel = 0.25; ///< the wax's level +- a quarter
inline constexpr double kFlickerDensity = 1.5; ///< the noise's density up to 2.5 times

/// CUT: the band's corners, from nothing at 0 to kCutHighpassHz and kCutLowpassHz at 1, even in octaves; the
/// compressor's threshold and ratio.
inline constexpr double kCutHighpassHz = 150.0;
inline constexpr double kCutLowpassHz = 4000.0;
inline constexpr double kCutOpenLowHz = 20.0;
inline constexpr double kCutOpenHighHz = 18000.0;
[[nodiscard]] inline double cutHighpassOf(float cut) noexcept {
	return kCutOpenLowHz * std::pow(kCutHighpassHz / kCutOpenLowHz, std::clamp(static_cast<double>(cut), 0.0, 1.0));
}
[[nodiscard]] inline double cutLowpassOf(float cut) noexcept {
	return kCutOpenHighHz * std::pow(kCutLowpassHz / kCutOpenHighHz, std::clamp(static_cast<double>(cut), 0.0, 1.0));
}
[[nodiscard]] inline double cutThresholdOf(float cut) noexcept {
	return std::pow(10.0, -(6.0 + 18.0 * std::clamp(static_cast<double>(cut), 0.0, 1.0)) / 20.0);
}
[[nodiscard]] inline double cutRatioOf(float cut) noexcept {
	return 1.0 + 3.0 * std::clamp(static_cast<double>(cut), 0.0, 1.0);
}

/// WEAR: a bin at f above kWearFromHz fades with a time of kWearSeconds / (Wear x log2(f / kWearFromHz)).
inline constexpr double kWearFromHz = 500.0;
inline constexpr double kWearSeconds = 2.0;
[[nodiscard]] inline double wearSecondsOf(float wear, double hz) noexcept {
	const double w = std::clamp(static_cast<double>(wear), 0.0, 1.0);
	if (w <= 0.0 || hz <= kWearFromHz) {
		return 0.0; // no fade
	}
	return kWearSeconds / (w * std::log2(hz / kWearFromHz));
}

/// WOW: up to kWowCents of drift (the turn's sine and a slower warp), and Wow^2 x kFlutterCents of flutter.
inline constexpr double kWowCents = 25.0;
inline constexpr double kWarpHz = 0.13;
inline constexpr double kFlutterCents = 8.0;
inline constexpr double kFlutterHz = 6.5;

/// BACK: the backspin. The hand pulls the platter back from the speed it had (`from`, 0 when stopped), reaching
/// kBackSpeed backwards along a smoothstep over kBackAttackSeconds, while the whip itself, kBackSpeed x (1 - t/R)^2,
/// slows to nothing over Restart's time held to kBackMin..kBackMax s. Its level follows its speed (eased over
/// kBackLevelSeconds), a lowpass follows the read's rate while it is past the tape's own (so a fast read does not
/// alias). Spent, the tape spins forward back up over Restart as a restart does and blends into the input (at
/// Restart's bottom, a kBackDropSeconds crossfade straight in).
inline constexpr double kBackSpeed = 3.0;
inline constexpr double kBackMinSeconds = 0.1;
inline constexpr double kBackMaxSeconds = 1.0;
inline constexpr double kBackAttackSeconds = 0.06;
inline constexpr double kBackLevelSeconds = 0.003;
inline constexpr double kBackDropSeconds = 0.015;
[[nodiscard]] inline double backSpeed(double t, double seconds, double from) noexcept {
	const double u = 1.0 - std::clamp(t / std::max(1.0e-9, seconds), 0.0, 1.0);
	const double a = std::clamp(t / kBackAttackSeconds, 0.0, 1.0);
	const double hand = a * a * (3.0 - 2.0 * a);
	return from * (1.0 - hand) - kBackSpeed * u * u * hand;
}

/// THE PREDATOR (Marble Run's): max(|L|, |R|) above 30 Hz, a fast follower against a slow one.
inline constexpr double kOnsetHighPassHz = 30.0;
inline constexpr double kOnsetFastSeconds = 0.001;
inline constexpr double kOnsetFastFallSeconds = 0.020;
inline constexpr double kOnsetSlowSeconds = 0.100;
inline constexpr double kOnsetSlowFallSeconds = 0.025;
inline constexpr float kOnsetRatio = 2.0f;
inline constexpr float kRearmRatio = 1.25f;
inline constexpr float kOnsetFloor = 3.16e-3f;
inline constexpr double kMinHitSeconds = 0.030;

/// A LAYER IS SPENT when its loudest bin is under this, in input amplitude (a full-scale sine reads 1).
inline constexpr double kLayerFloor = 1.0e-5;
/// AND A LAYER OF WAX IS SPENT, as Burn says, once its loudest bin is this far under its loudest when released (-60 dB):
/// it drops out between frames, the windows' overlap its fade, rather than ringing on unheard to the floor.
inline constexpr double kSpentShare = 1.0e-3;
inline constexpr float kSnap = 1.0e-9f;
inline constexpr int kTickSamples = 32;
inline constexpr double kHpNyquistFraction = 0.45;

//--------------------------------------------------------------------------------------------------//
// THE DESCRIPTOR.                                                                                  //
//--------------------------------------------------------------------------------------------------//

inline constexpr const char* kTags[] = { "spectral", "freeze", "pitch", "fx" };

/// KEYS THAT NO LONGER NAME A CONTROL, never to be reused.
inline constexpr device::RetiredKey kRetiredKeys[] = {
	{ "candle_noise_width", "2026-12-24", "the noise's width, in the Shape cell; its place there went to Ambient, the bed's level" },
	{ "candle_noise_filter_open", "2026-12-24", "Open's own value, a gentle top; Open is now no filter, and has no value" },
	{ "candle_noise_shape", "2026-12-24", "which of Density, Size and Width the Shape cell edited; the three are one stack of pills now, each always shown" },
};

inline constexpr device::Traits kTraits {
	.tag = "candle",
	.name = "Wax",
	.hasCard = true,     // the hand-written card (`plugin/ui/candle_card.h`): the candle as the hero, Heat and Pool its handles
	.hasExpanded = true, // the window (`plugin/ui/candle_expanded.h`, registered in `expanded_views.cpp`) offers every control
	.perVoiceControl = -1,
	.enableControl = static_cast<int>(Param::Enabled),
	.amountControl = -1,
	.faceControls = 0,
	.tags = kTags,
	.retiredKeys = kRetiredKeys,
};

/// EVERY ROW BY FIELD NAME. The keys are new with the device; a key is never reused.
inline constexpr fx::ParamDesc kParamDescs[] = {
	{.key = "candle_enabled", .name = "Wax Enabled",
	 .min = 0.0, .max = 1.0, .def = 1.0, .stepped = true, .unit = fx::ParamUnit::Choice, .names = kOffOnNames,
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Bypass — off removes Wax from the chain"},
	{.key = "candle_wick", .name = "Wax Wick",
	 .min = 0.0, .max = static_cast<double>(kWicks - 1), .def = 1.0, .stepped = true, .unit = fx::ParamUnit::Choice,
	 .names = kWickNames, .modulatable = false, .offsetsMayLeaveRange = false,
	 .tooltip = "What becomes wax. Freeze: a light catches the moment, and it melts away. Melt: the sound melts as it "
	            "comes, a tail that sags in pitch. Stop: a light brakes the sound itself, like a tape machine switched off",
	 .shortName = "Wick"},
	{.key = "candle_hits", .name = "Wax Hits",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = true, .unit = fx::ParamUnit::Choice, .names = kOffOnNames,
	 .modulatable = false, .offsetsMayLeaveRange = false,
	 .tooltip = "Every hit in the sound coming in is a light: it freezes a moment (Freeze), knocks a blob off (Melt) or "
	            "stops the tape (Stop)", .shortName = "Hits"},
	{.key = "candle_clock", .name = "Wax Clock",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = true, .unit = fx::ParamUnit::Choice, .names = kOffOnNames,
	 .modulatable = false, .offsetsMayLeaveRange = false,
	 .tooltip = "A light every Rate, on the song's grid, while sound is coming in: it freezes, knocks a blob off or stops "
	            "the tape", .shortName = "Clock"},
	{.key = "candle_notes", .name = "Wax Notes",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = true, .unit = fx::ParamUnit::Choice, .names = kOffOnNames,
	 .modulatable = false, .offsetsMayLeaveRange = false,
	 .tooltip = "A light on every note played into this lane, on the note's own sample — a pattern's steps light it",
	 .shortName = "Notes"},
	{.key = "candle_rate", .name = "Wax Rate",
	 .min = 0.0, .max = static_cast<double>(device::kDivisionCount) - 1.0, .def = static_cast<double>(kDefaultRate),
	 .stepped = true, .unit = fx::ParamUnit::Choice, .names = device::kDivisionNames,
	 .modulatable = false, .offsetsMayLeaveRange = false,
	 .tooltip = "The Clock: a step of the song's grid — how often the Clock lights the candle, and at Burn's top how long "
	            "the wax lasts", .shortName = "Clock"},
	{.key = "candle_poisson", .name = "Wax Poisson",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = true, .unit = fx::ParamUnit::Choice, .names = kOffOnNames,
	 .modulatable = false, .offsetsMayLeaveRange = false,
	 .tooltip = "The clock's lights at random rather than on the grid, Rate apart on average",
	 .gateControl = kFeedClockControl, .gateMask = kFeedOn, .shortName = "Poisson"},
	mod::trigParamDesc("candle_trig", "Wax Trig",
	                   mod::trigTooltip<"A light when it rises — from a route, or a press on the pad. In Stop, the tape stays stopped while it is held.">()),
	{.key = "candle_catch", .name = "Wax Catch",
	 .min = kCatchLog2Min, .max = kCatchLog2Max, .def = kCatchLog2Default, .stepped = false,
	 .unit = fx::ParamUnit::LogSeconds, .names = {}, .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How much of the moment a light freezes — an instant at the bottom, a short phrase averaged at the top",
	 .gateControl = kWickControl, .gateMask = kFreezeBit, .shortName = "Catch"},
	{.key = "candle_soak", .name = "Wax Soak",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How fast the frozen wax drinks in the sound still coming in — the louder it is, the faster — so a held "
	            "moment slowly becomes the passage around it, and keeps it when the sound stops. 0: only what a light "
	            "caught", .gateControl = kWickControl, .gateMask = kFreezeBit, .shortName = "Soak"},
	{.key = "candle_restart", .name = "Wax Restart",
	 .min = kRestartLog2Min, .max = kRestartLog2Max, .def = kRestartLog2Default, .stepped = false,
	 .unit = fx::ParamUnit::LogSeconds, .names = {}, .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How the tape comes back after a stop: it spins up over this long. At the bottom, a cut straight back",
	 .gateControl = kWickControl, .gateMask = kStopBit, .shortName = "Restart"},
	{.key = "candle_heat", .name = "Wax Heat",
	 .min = 0.0, .max = 1.0, .def = kHeatDefault, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How fast the wax runs down in pitch — at 0 it stays where it is. In Stop, the stop's curve: cold an even "
	            "run-down, a turntable losing its power; hot it hangs on, then drops at the last — and the spin back up "
	            "the same way round", .shortName = "Heat"},
	{.key = "candle_stop_time", .name = "Wax Stop Time",
	 .min = kStopTimeLog2Min, .max = kStopTimeLog2Max, .def = kStopTimeLog2Default, .stepped = false,
	 .unit = fx::ParamUnit::LogSeconds, .names = {}, .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How long the tape takes to run down to a halt, hanging at first and then plunging",
	 .gateControl = kWickControl, .gateMask = kStopBit, .shortName = "Stop"},
	{.key = "candle_wax", .name = "Wax Burn",
	 .min = kWaxLog2Min, .max = kWaxLog2Max, .def = kWaxLog2Default, .stepped = false,
	 .unit = fx::ParamUnit::LogSeconds, .names = {}, .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How long the wax lasts before it is spent. At the top, Clock: one step of the Clock (the song's grid) — a "
	            "frozen moment held to the next line and let go over a step, a melt a step long, a stop held to the next "
	            "line. In Stop, the Hold: how long a hit, a note or the Clock keeps the tape stopped (a held Trig, as long as "
	            "it is held)", .shortName = "Burn"},
	{.key = "candle_drip", .name = "Wax Drip",
	 .min = 0.0, .max = 1.0, .def = 0.3, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How differently each height of the candle runs: at 0 the whole sound falls as one, like a slowing tape; "
	            "raised, the slides cross. In Stop, the highs and lows stop at different rates", .shortName = "Drip"},
	{.key = "candle_smear", .name = "Wax Smear",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How much each drip blurs as it falls, from glassy to breathy",
	 .gateControl = kWickControl, .gateMask = kFreezeBit | kMeltBit, .shortName = "Smear"},
	{.key = "candle_blobs", .name = "Wax Blobs",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How often a clump of wax breaks off and drops — at 0 never. It follows the sound coming in: quieter, "
	            "fewer, and an onset shakes more loose. In Stop, the chance a band drops out of the run-down early and "
	            "splats", .shortName = "Blobs"},
	{.key = "candle_blob_size", .name = "Wax Blob Size",
	 .min = 0.0, .max = 1.0, .def = 0.3, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How wide a clump is, from a single pitch to an octave of the sound",
	 .gateControl = kWickControl, .gateMask = kFreezeBit | kMeltBit, .shortName = "Blob Size"},
	{.key = "candle_splat", .name = "Wax Splat",
	 .min = 0.0, .max = 1.0, .def = 0.5, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How hard a blob splatters where it lands: low a soft plop, high a spray of bright flecks of its own sound",
	 .shortName = "Splat"},
	{.key = "candle_pool", .name = "Wax Pool",
	 .min = kPoolLog2Min, .max = kPoolLog2Max, .def = kPoolLog2Min, .stepped = false,
	 .unit = fx::ParamUnit::LogHertz, .names = {}, .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Where the drips gather and ring until they fade. At the bottom there is no pool, and drips fall out of "
	            "hearing", .gateControl = kWickControl, .gateMask = kFreezeBit | kMeltBit, .shortName = "Pool"},
	{.key = "candle_pool_track", .name = "Wax Pool Track",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = true, .unit = fx::ParamUnit::Choice, .names = kOffOnNames,
	 .modulatable = false, .offsetsMayLeaveRange = false,
	 .tooltip = "The pool follows the note you play: the drips gather at its pitch. Pool then transposes it — at middle "
	            "C the pool is the note itself, an octave up an octave above it", .gateControl = kWickControl,
	 .gateMask = kFreezeBit | kMeltBit, .shortName = "Track"},
	{.key = "candle_smoke", .name = "Wax Smoke",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How much of the wax rises instead of falling, thin wisps that fade sooner",
	 .gateControl = kWickControl, .gateMask = kFreezeBit | kMeltBit, .shortName = "Smoke"},
	{.key = "candle_halo", .name = "Wax Halo",
	 .min = 0.0, .max = 1.0, .def = 0.4, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How far around your head the drips scatter: each falls at its own place, the far ear hearing it a little "
	            "later and duller, as on headphones. At 0 they all fall in the middle", .shortName = "Halo"},
	{.key = "candle_flicker", .name = "Wax Flicker",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How much the flame flickers: the wax runs and swells unevenly, and the record's noise breathes with it",
	 .shortName = "Flicker"},
	{.key = "candle_level_dry", .name = "Wax Dry Level",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "The mixer: the sound coming in, sent into the wet — through the Tone (On All), the Cut and the Wow — and "
	            "heard by the noise, which follows it. Up, with the candle's faders down, Wax is a record: your sound "
	            "pressed, worn and crackling", .shortName = "Dry"},
	{.key = "candle_level_wax", .name = "Wax Wax Level",
	 .min = 0.0, .max = 1.0, .def = 1.0, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "The mixer: how loud the wax itself is — the melt in Freeze and Melt, the tape in Stop. Down, and only "
	            "the blobs, the smoke and the noise are left", .shortName = "Wax"},
	{.key = "candle_level_blobs", .name = "Wax Blob Level",
	 .min = 0.0, .max = 1.0, .def = 1.0, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "The mixer: how loud the blobs are as they fall (their splats are Splat's)", .shortName = "Blobs"},
	{.key = "candle_level_splat", .name = "Wax Splat Level",
	 .min = 0.0, .max = kSplatLevelMax, .def = 1.0, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "The mixer: how loud the splats are — the droplets and the burst where a blob lands — up to four times "
	            "as loud as made", .shortName = "Splat"},
	{.key = "candle_level_smoke", .name = "Wax Smoke Level",
	 .min = 0.0, .max = 1.0, .def = 1.0, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "The mixer: how loud the smoke rising off the wax is", .gateControl = kWickControl,
	 .gateMask = kFreezeBit | kMeltBit, .shortName = "Smoke"},
	{.key = "candle_noise", .name = "Wax Noise",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "The mixer: how loud the record's noise is. It follows the wet — whole at the wet's height, however quiet, "
	            "whatever its fader — and fades with it",
	 .shortName = "Noise"},
	{.key = "candle_dry_on", .name = "Wax Dry On",
	 .min = 0.0, .max = 1.0, .def = 1.0, .stepped = true, .unit = fx::ParamUnit::Choice, .names = kOffOnNames,
	 .modulatable = false, .offsetsMayLeaveRange = false,
	 .tooltip = "The mixer's Dry channel on or off: off, the dry send is not made at all — no sound and no work",
	 .shortName = "Dry"},
	{.key = "candle_wax_on", .name = "Wax Wax On",
	 .min = 0.0, .max = 1.0, .def = 1.0, .stepped = true, .unit = fx::ParamUnit::Choice, .names = kOffOnNames,
	 .modulatable = false, .offsetsMayLeaveRange = false,
	 .tooltip = "The mixer's Wax channel on or off: off, the wax itself — the melt, or in Stop the tape is not made at all — no sound and no work",
	 .shortName = "Wax"},
	{.key = "candle_blobs_on", .name = "Wax Blobs On",
	 .min = 0.0, .max = 1.0, .def = 1.0, .stepped = true, .unit = fx::ParamUnit::Choice, .names = kOffOnNames,
	 .modulatable = false, .offsetsMayLeaveRange = false,
	 .tooltip = "The mixer's Blobs channel on or off: off, the blobs' fall is not made at all — no sound and no work",
	 .shortName = "Blobs"},
	{.key = "candle_splat_on", .name = "Wax Splat On",
	 .min = 0.0, .max = 1.0, .def = 1.0, .stepped = true, .unit = fx::ParamUnit::Choice, .names = kOffOnNames,
	 .modulatable = false, .offsetsMayLeaveRange = false,
	 .tooltip = "The mixer's Splat channel on or off: off, the splats — their droplets and bursts is not made at all — no sound and no work",
	 .shortName = "Splat"},
	{.key = "candle_smoke_on", .name = "Wax Smoke On",
	 .min = 0.0, .max = 1.0, .def = 1.0, .stepped = true, .unit = fx::ParamUnit::Choice, .names = kOffOnNames,
	 .modulatable = false, .offsetsMayLeaveRange = false,
	 .tooltip = "The mixer's Smoke channel on or off: off, the smoke is not made at all — no sound and no work", .gateControl = kWickControl, .gateMask = kFreezeBit | kMeltBit,
	 .shortName = "Smoke"},
	{.key = "candle_noise_on", .name = "Wax Noise On",
	 .min = 0.0, .max = 1.0, .def = 1.0, .stepped = true, .unit = fx::ParamUnit::Choice, .names = kOffOnNames,
	 .modulatable = false, .offsetsMayLeaveRange = false,
	 .tooltip = "The mixer's Noise channel on or off: off, the record's noise is not made at all — no sound and no work",
	 .shortName = "Noise"},
	{.key = "candle_play", .name = "Wax Play",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = true, .unit = fx::ParamUnit::Choice, .names = kOffOnNames,
	 .modulatable = false, .offsetsMayLeaveRange = false,
	 .tooltip = "The record plays all the time, whatever comes in. Off, it plays while the candle burns — while sound "
	            "comes in or wax is still out — and stops when they do", .shortName = "Play"},
	{.key = "candle_noise_attack", .name = "Wax Noise Attack",
	 .min = kNoiseAttackLog2Min, .max = kNoiseAttackLog2Max, .def = kNoiseAttackLog2Default, .stepped = false,
	 .unit = fx::ParamUnit::LogSeconds, .names = {}, .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How fast the noise rises with the wet it follows. At the bottom at once", .shortName = "Attack"},
	{.key = "candle_noise_decay", .name = "Wax Noise Decay",
	 .min = kNoiseDecayLog2Min, .max = kNoiseDecayLog2Max, .def = kNoiseDecayLog2Default, .stepped = false,
	 .unit = fx::ParamUnit::LogSeconds, .names = {}, .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How slowly the noise falls away after the sound it follows: short, it ducks with every gap; long, the "
	            "record keeps hissing on after the sound has gone", .shortName = "Decay"},
	{.key = "candle_noise_kind", .name = "Wax Noise Kind",
	 .min = 0.0, .max = static_cast<double>(kNoiseKinds - 1), .def = 0.0, .stepped = true, .unit = fx::ParamUnit::Choice,
	 .names = kNoiseKindNames, .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "What the noise is: Crackle (dust and scratches), Hiss (the groove's surface), Rumble (the motor and the "
	            "platter), Sputter (the wick spitting), or Record, all four. Each keeps its own value",
	 .shortName = "Kind", .modeCell = true},
	{.key = "candle_noise_crackle", .name = "Wax Crackle",
	 .min = 0.0, .max = 1.0, .def = 0.3, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Crackle: the record's age — a little dust at the bottom, a worn plate of pops and scratches that come "
	            "round every turn at the top", .gateControl = kNoiseKindControl, .gateMask = noiseBit(NoiseKind::Crackle),
	 .shortName = "Crackle"},
	{.key = "candle_noise_digicrack", .name = "Wax Digicrack",
	 .min = 0.0, .max = 1.0, .def = 0.3, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Digicrack: a digital crackle of crisp synthetic ticks and ringing pops, the record's age",
	 .gateControl = kNoiseKindControl, .gateMask = noiseBit(NoiseKind::Digicrack), .shortName = "Digicrack"},
	{.key = "candle_noise_hiss", .name = "Wax Hiss",
	 .min = 0.0, .max = 1.0, .def = 0.5, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Hiss: the groove's surface noise; its tone, dark to bright", .gateControl = kNoiseKindControl,
	 .gateMask = noiseBit(NoiseKind::Hiss), .shortName = "Hiss"},
	{.key = "candle_noise_rumble", .name = "Wax Rumble",
	 .min = 0.0, .max = 1.0, .def = 0.3, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Rumble: the motor and the platter, low and breathing with the turn; how much hum",
	 .gateControl = kNoiseKindControl, .gateMask = noiseBit(NoiseKind::Rumble), .shortName = "Rumble"},
	{.key = "candle_noise_sputter", .name = "Wax Sputter",
	 .min = 0.0, .max = 1.0, .def = 0.4, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Sputter: the wick spitting, in bursts with the flicker; how wet the wick is",
	 .gateControl = kNoiseKindControl, .gateMask = noiseBit(NoiseKind::Sputter), .shortName = "Sputter"},
	{.key = "candle_noise_record", .name = "Wax Record",
	 .min = 0.0, .max = 1.0, .def = 0.4, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Record: crackle, hiss, rumble and sputter together; the record's age",
	 .gateControl = kNoiseKindControl, .gateMask = noiseBit(NoiseKind::Record), .shortName = "Record"},
	{.key = "candle_noise_filter", .name = "Wax Noise Filter",
	 .min = 0.0, .max = static_cast<double>(kNoiseFilterZones - 1), .def = 0.0, .stepped = true,
	 .unit = fx::ParamUnit::Choice, .names = kNoiseFilterNames, .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "The noise's filter: Open (none), Low, Band, High or Phone, each but Open keeping its own value",
	 .shortName = "Filter", .modeCell = true},
	{.key = "candle_noise_filter_low", .name = "Wax Filter Low",
	 .min = -kKindCoordMax, .max = kKindCoordMax, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Number,
	 .names = {}, .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Low: a lowpass, from none at 0 down to 600 Hz. It keeps turning, there and back",
	 .zones = 0, .modSpan = 1.0, .gateControl = kNoiseFilterControl, .gateMask = (1u << static_cast<unsigned>(NoiseFilterZone::Low)), .shortName = "Low"},
	{.key = "candle_noise_filter_band", .name = "Wax Filter Band",
	 .min = -kKindCoordMax, .max = kKindCoordMax, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Number,
	 .names = {}, .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Band: a bandpass, from 200 Hz up to 6 kHz. It keeps turning, there and back",
	 .zones = 0, .modSpan = 1.0, .gateControl = kNoiseFilterControl, .gateMask = (1u << static_cast<unsigned>(NoiseFilterZone::Band)), .shortName = "Band"},
	{.key = "candle_noise_filter_high", .name = "Wax Filter High",
	 .min = -kKindCoordMax, .max = kKindCoordMax, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Number,
	 .names = {}, .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "High: a highpass, from none at 0 up to 4 kHz. It keeps turning, there and back",
	 .zones = 0, .modSpan = 1.0, .gateControl = kNoiseFilterControl, .gateMask = (1u << static_cast<unsigned>(NoiseFilterZone::High)), .shortName = "High"},
	{.key = "candle_noise_filter_phone", .name = "Wax Filter Phone",
	 .min = -kKindCoordMax, .max = kKindCoordMax, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Number,
	 .names = {}, .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Phone: a telephone's band, narrowing and driven harder. It keeps turning, there and back",
	 .zones = 0, .modSpan = 1.0, .gateControl = kNoiseFilterControl, .gateMask = (1u << static_cast<unsigned>(NoiseFilterZone::Phone)), .shortName = "Phone"},
	{.key = "candle_noise_grit", .name = "Wax Grit",
	 .min = 0.0, .max = static_cast<double>(kGritZones - 1), .def = 0.0, .stepped = true,
	 .unit = fx::ParamUnit::Choice, .names = kGritNames, .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "The noise's dirt: Warm, Fuzz, Crush or Decimate, each keeping its own value; every value's 0 is none",
	 .shortName = "Grit", .modeCell = true},
	{.key = "candle_grit_warm", .name = "Wax Grit Warm",
	 .min = -kKindCoordMax, .max = kKindCoordMax, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Number,
	 .names = {}, .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Warm: soft saturation, the peaks rounded off; none at 0. It keeps turning, there and back",
	 .zones = 0, .modSpan = 1.0, .gateControl = kGritControl, .gateMask = (1u << static_cast<unsigned>(GritZone::Warm)), .shortName = "Warm"},
	{.key = "candle_grit_fuzz", .name = "Wax Grit Fuzz",
	 .min = -kKindCoordMax, .max = kKindCoordMax, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Number,
	 .names = {}, .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Fuzz: a hard clip, its ceiling coming down; none at 0. It keeps turning, there and back",
	 .zones = 0, .modSpan = 1.0, .gateControl = kGritControl, .gateMask = (1u << static_cast<unsigned>(GritZone::Fuzz)), .shortName = "Fuzz"},
	{.key = "candle_grit_crush", .name = "Wax Grit Crush",
	 .min = -kKindCoordMax, .max = kKindCoordMax, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Number,
	 .names = {}, .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Crush: fewer bits, from 16 down to 3; none at 0. It keeps turning, there and back",
	 .zones = 0, .modSpan = 1.0, .gateControl = kGritControl, .gateMask = (1u << static_cast<unsigned>(GritZone::Crush)), .shortName = "Crush"},
	{.key = "candle_grit_decimate", .name = "Wax Grit Decimate",
	 .min = -kKindCoordMax, .max = kKindCoordMax, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Number,
	 .names = {}, .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Decimate: a lower rate, from the full rate down to about 2 kHz; none at 0. It keeps turning, there and back",
	 .zones = 0, .modSpan = 1.0, .gateControl = kGritControl, .gateMask = (1u << static_cast<unsigned>(GritZone::Decimate)), .shortName = "Decimate"},
	{.key = "candle_tone_on", .name = "Wax Tone On",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = true, .unit = fx::ParamUnit::Choice, .names = kToneOnNames,
	 .modulatable = false, .offsetsMayLeaveRange = false,
	 .tooltip = "What the Filter and the Grit shape: the record's noise alone, or All — the whole wet, the wax and the "
	            "noise with it, so the candle itself goes down the phone line or through the fuzz", .shortName = "On"},
	{.key = "candle_noise_density", .name = "Wax Noise Density",
	 .min = 0.0, .max = 1.0, .def = 0.5, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How often the record crackles, pops and spits: a quarter as often at the bottom, four times at the top",
	 .shortName = "Density"},
	{.key = "candle_noise_size", .name = "Wax Noise Size",
	 .min = 0.0, .max = 1.0, .def = 0.5, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How big the record's clicks, pops and spits are: a third as big at the bottom, three times at the top",
	 .shortName = "Size"},
	{.key = "candle_noise_ambient", .name = "Wax Noise Ambient",
	 .min = 0.0, .max = 1.0, .def = 0.5, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How loud the record's steady bed is — its hiss and rumble, the record turning with nothing on it — "
	            "against its crackle: none at the bottom, four times at the top",
	 .shortName = "Ambient"},
	{.key = "candle_cut", .name = "Wax Cut",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How the wax was cut to the plate: the lows thinned and the highs rolled off into a warmer band, the "
	            "level pressed together, as a lacquer cut squeezes a mix. 0: none", .shortName = "Cut"},
	{.key = "candle_wear", .name = "Wax Wear",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "A dubplate dulls every time it is played: each layer of wax loses its highs faster than its lows, so a "
	            "tail darkens as it fades", .gateControl = kWickControl, .gateMask = kFreezeBit | kMeltBit,
	 .shortName = "Wear"},
	{.key = "candle_wow", .name = "Wax Wow",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "The pitch drifting like a warped plate — a slow wow, and as it rises a faster flutter", .shortName = "Wow"},
	{.key = "candle_back", .name = "Wax Back",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = true, .unit = fx::ParamUnit::Choice, .names = kOffOnNames,
	 .modulatable = false, .offsetsMayLeaveRange = false,
	 .tooltip = "The release is a backspin: the tape whips backwards, slowing over Restart (a second at most), then "
	            "spins forward back up and blends into the sound", .gateControl = kWickControl, .gateMask = kStopBit, .shortName = "Back"},
	{.key = "candle_hp_wet", .name = "Wax HP Wet",
	 .min = fx::kWetHighpassLog2Min, .max = fx::kWetHighpassLog2Max, .def = fx::kWetHighpassLog2Min, .stepped = false,
	 .unit = fx::ParamUnit::LogHertz, .names = {}, .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "HP Wet: a highpass on the wet only — the wax, after it and inside the mix, the dry untouched — keeps the "
	            "drips out of the low end. At the bottom, off",
	 .shortName = "HP Wet"},
	{.key = "candle_sub_thru", .name = "Wax Sub Thru",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = true, .unit = fx::ParamUnit::Choice, .names = kOffOnNames,
	 .modulatable = false, .offsetsMayLeaveRange = false,
	 .tooltip = "Gives back from the dry signal what HP Wet took away, so the low end stays whole at any Mix; inactive while HP "
	            "Wet is at its bottom, where there is no filter, and at Mix 0", .shortName = "Sub Thru"},
	{.key = "candle_mix", .name = "Wax Mix",
	 .min = 0.0, .max = 1.0, .def = 0.35, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Dry to wax. Under Dub, how much wax goes in beside a whole dry"},
	{.key = "candle_dub", .name = "Wax Dub",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = true, .unit = fx::ParamUnit::Choice, .names = kMixDubNames,
	 .modulatable = false, .offsetsMayLeaveRange = false,
	 .tooltip = "Mix or Dub: Mix crossfades the dry and the wax; Dub keeps the dry whole and adds the wax beside it, as a "
	            "send — the Mix knob is then how much wax", .shortName = "Dub"},
	{.key = "candle_seed", .name = "Wax Seed",
	 .min = 0.0, .max = 9999.0, .def = 1.0, .stepped = true, .unit = fx::ParamUnit::Number, .names = {},
	 .modulatable = false, .offsetsMayLeaveRange = false,
	 .tooltip = "Which drips run fast, where around the head each one falls, which blobs break — the same seed melts the "
	            "same way every time the patch plays"},
};

static_assert(std::size(kParamDescs) == static_cast<size_t>(Param::kCount));

//--------------------------------------------------------------------------------------------------//
// WHAT A PATCH STORES — the settings only.                                                            //
//--------------------------------------------------------------------------------------------------//

struct Settings {
	bool enabled = true;
	int wick = static_cast<int>(Wick::Melt);
	bool feedHits = false;
	bool feedClock = false;
	bool feedNotes = false;
	int rate = static_cast<int>(kDefaultRate);
	bool poisson = false;
	float trig = 0.0f;
	float catchLog2 = static_cast<float>(kCatchLog2Default);
	float soak = 0.0f;
	float restart = static_cast<float>(kRestartLog2Default);
	float heat = kHeatDefault;
	float stopTime = static_cast<float>(kStopTimeLog2Default);
	float wax = static_cast<float>(kWaxLog2Default);
	float drip = 0.3f;
	float smear = 0.0f;
	float blobs = 0.0f;
	float blobSize = 0.3f;
	float splat = 0.5f;
	float pool = static_cast<float>(kPoolLog2Min);
	bool poolTrack = false;
	float smoke = 0.0f;
	float halo = 0.4f;
	float flicker = 0.0f;
	float dryLevel = 0.0f;
	float waxLevel = 1.0f;
	float blobLevel = 1.0f;
	float splatLevel = 1.0f;
	float smokeLevel = 1.0f;
	float noise = 0.0f;
	bool play = false;
	float noiseAttack = static_cast<float>(kNoiseAttackLog2Default);
	float noiseDecay = static_cast<float>(kNoiseDecayLog2Default);
	int noiseKind = 0;
	std::array<float, kNoiseKinds> noiseValues { 0.3f, 0.3f, 0.5f, 0.3f, 0.4f, 0.4f }; ///< by `NoiseKind`
	int noiseFilterKind = 0;
	std::array<float, kNoiseFilterZones> noiseFilterValues {}; ///< by `NoiseFilterZone`
	int gritKind = 0;
	int toneOn = 0; ///< `ToneOn`
	std::array<float, kGritZones> gritValues {}; ///< by `GritZone`
	float noiseDensity = 0.5f;
	float noiseSize = 0.5f;
	float noiseAmbient = 0.5f;
	float cut = 0.0f;
	float wear = 0.0f;
	float wow = 0.0f;
	bool back = false;
	float hpWet = static_cast<float>(fx::kWetHighpassLog2Min);
	bool subThru = false;
	float mix = 0.35f;
	bool dub = false;
	bool dryOn = true;
	bool waxOn = true;
	bool blobsOn = true;
	bool splatOn = true;
	bool smokeOn = true;
	bool noiseOn = true;
	int seed = 1;

	friend bool operator==(const Settings&, const Settings&) = default;
};

struct State {
	Settings settings {};

	friend bool operator==(const State&, const State&) = default;
};

using Row = std::array<float, static_cast<size_t>(Param::kCount)>;

Row rowOf(const State& state);
State stateOf(const Row& row, size_t fieldsPresent);
float valueOf(const State& state, Param param);
void setValueOf(State* state, Param param, float value);

[[nodiscard]] inline bool poolOn(float poolLog2) noexcept {
	return static_cast<double>(poolLog2) > kPoolLog2Min + 1.0e-6;
}

//--------------------------------------------------------------------------------------------------//
// WHAT THE ENGINE PUBLISHES — the candle, for the card's picture.                                    //
//--------------------------------------------------------------------------------------------------//

/// THE CANDLE's RINGS: kRings bands, even in log frequency from kRingLowHz to kRingHighHz.
inline constexpr int kRings = 16;
inline constexpr double kRingLowHz = 20.0;
inline constexpr double kRingHighHz = 20000.0;
inline constexpr int kShownBlobs = 4;
inline constexpr int kShownDrops = 8;
/// THE READINGS, published once a block: the lights, splats and blobs so far (each mod 65536); the flame's flicker
/// (-1..1); the record's turn (0..1); the smoke's share; each ring's level (0 at -96 dBFS .. 1 at 0), the share of it
/// running (not pooled, not still) and how fast that falls (octaves a second); each blob in flight's height (its place on the rings' scale, 0..1; -1 none) and side; each
/// droplet on the pool, its place on the turning pool (0..1 of a turn, so it is drawn at place + turn) and its level
/// (0..1; -1 none); each Stop band's speed (0..1).
enum class Reading : size_t {
	LightSeq,
	SplatSeq,
	BlobSeq,
	Flame,    ///< the flicker now, -1..1 (0 at Flicker 0)
	Turn,     ///< the record's turn, 0..1
	Smoke,    ///< the smoke's share of the wax's power, 0..1
	Rings,
	Running = Rings + kRings,
	Fall = Running + kRings, ///< per ring, the octaves a second its running wax falls
	Blobs = Fall + kRings,
	Drops = Blobs + 2 * kShownBlobs,
	StopSpeeds = Drops + 2 * kShownDrops,
	PoolShift = StopSpeeds + kStopBands, ///< octaves the pool sits from Pool's own place (Track and a note), else 0
	kCount,
};
static_assert(static_cast<size_t>(Reading::kCount) <= 224, "the readings store holds 224 values per device");

extern const device::AudioOps kAudioOps;
extern const device::TextOps kTextOps;
extern const device::NoteOps kNoteOps;

inline constexpr device::Descriptor kDescriptor {
	.traits = kTraits,
	.params = kParamDescs,
	.outputs = {},
	.audio = &kAudioOps,
	.text = &kTextOps,
	.notes = &kNoteOps,
	.category = device::Category::Pitch,
};

} // namespace feathers::fx::candle
