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
#include <span>

//--------------------------------------------------------------------------------------------------//
// MARBLE RUN — every hit drops a marble made of itself down a zigzag of ramps.                        //
//--------------------------------------------------------------------------------------------------//
//
// WHAT IT IS: a bouncing-ball stutter with a track. A hit (or a clock step) drops a MARBLE: a slice of the input,
// copied from the moment it drops. The marble falls for Height, lands, and every landing replays the slice from its
// start; the bounces between landings shrink by the restitution e (Bounce) each time, and so does the landing's gain.
// When the train is spent the marble rolls along its ramp (panned where it is), falls off the end onto the ramp below,
// which runs the other way, and lands again. After the last ramp it settles in the cup. `CONCEPT.md` has the concept.
//
// THE PHYSICS IS CLOSED FORM: falling for a time tf onto the ramp, a ball of restitution e rebounds for 2 tf e, then
// 2 tf e^2, ... — landing k (k = 0 the first) comes `landingTime(k)` after the drop's landing begins, with gain e^k.
// The train ends when the next bounce would be shorter than kMinBounceSeconds or quieter than kTrainFloor. Every event
// is counted in samples, so a train is as tight at a block of 1 as of 4096.
//
// THE NUMBERS THAT DECIDE THE SOUND ARE PURE FUNCTIONS HERE, so a test restates them without the render, and the card
// draws the track the engine runs.

namespace feathers::fx::marble {

//--------------------------------------------------------------------------------------------------//
// THE CONTROLS.                                                                                   //
//--------------------------------------------------------------------------------------------------//

enum class Param : int {
	Enabled,
	FeedHits,    ///< Off/On: a hit in the input drops a marble (the onset detector)
	FeedClock,   ///< Off/On: the clock drops one every Rate, while the input sounds
	FeedNotes,   ///< Off/On: a played note drops one, on its own sample (`fx/note_onsets.h`)
	Trig,        ///< the house Trig (`mod/trig.h`): a rise drops a marble, whatever the feeds are
	Rate,        ///< the clock's step, a musical division (Clock and Both only)
	Poisson,     ///< Off/On: the clock's drops fall at random, Rate's step their average gap (Clock and Both only)
	Size,        ///< log2(seconds): how long a slice each marble carries
	Sync,        ///< Off/On: Height is a musical division instead of a time
	Height,      ///< log2(seconds): the fall onto each ramp, drop to first landing (Sync off)
	HeightBeats, ///< the fall as a musical division (Sync on)
	Bounce,      ///< 0..1: the restitution, kMinRestitution .. kMaxRestitution
	BounceVar,   ///< 0..1: how far each marble's own springiness strays from Bounce, fixed at its drop
	Spin,        ///< cents per landing, -kMaxSpinCents .. kMaxSpinCents
	Wobble,      ///< 0..1: how unevenly the marbles bounce and roll
	Levels,      ///< 1..kMaxLevels ramps
	Slope,       ///< 0..1: how steep the ramps are — the roll's speed
	Rumble,      ///< 0..1: how loud a rolling marble chatters
	Width,       ///< 0..1: how far the ramps reach across the stereo field
	Clack,       ///< 0..1: how loud marbles that meet are; at 0 they pass through each other
	ClackMaterial, ///< the tick's material (`ClackKind`), a mode cell: each material keeps its own value below
	ClackGlass,  ///< each material's own value, unbounded: its parameter, its colour and its ramp tick (`clackColour`)
	ClackSteel,
	ClackWood,
	ClackBell,
	ClackClick,
	ClackChime,
	ClackStone,
	ClackTin,
	ClackTwist,  ///< Twist's own value: which materials the marbles are dealt, and how many of each (`twistWeightOf`)
	ClackVar,    ///< 0..1: how far each marble's own tick strays in pitch and ring, fixed at its drop
	ObstacleKind,    ///< what is on the track (`ObstacleKind`), a mode cell: each kind keeps its own value below
	ObstacleGaps,    ///< each kind's own value, unbounded: the phi triangles behind it place and shape that obstacle
	ObstacleBumpers,
	ObstacleRampVar,
	ObstacleGravity,
	ObstacleTwist,   ///< Twist's own value: how much of each obstacle there is in the mix (`twistWeightOf`)
	ObstacleAmount,  ///< 0..1: how much of the obstacle there is; 0 none
	SpaceKind,       ///< where the run is (`SpaceKind`), a mode cell: each kind keeps its own value below
	SpaceDepth,      ///< each kind's own value, unbounded
	SpaceSpread,
	SpaceBinaural,
	SpaceEcho,
	SpaceTwist,      ///< Twist's own value: how much of each space there is in the mix
	SpaceAmount,     ///< 0..1: how much of it; 0 none
	HpWet,       ///< log2(Hz): the marbles' highpass, after them and inside the mix (`fx/wet_highpass.h`); bottom off
	SubThru,     ///< Off/On: give back from the dry what HP Wet took
	Mix,         ///< dry to marbles, 0..1
	Seed,        ///< the wobble's random stream
	kCount,
};

inline constexpr const char* kOffOnNames[] = { "Off", "On" };
/// EIGHT CLACK MATERIALS AND TWIST (`ClackKind`), each with its own value control from Param::ClackGlass on.
inline constexpr size_t kClackKindCount = 9;

/// WHAT DROPS A MARBLE: three feeds, each its own toggle, so any of them can run together — and the Trig, always (Sample &
/// Hold's rule for its clock), so with every feed off it is the Trig's drops alone: a sequencer's or a modulator's.
inline constexpr int16_t kFeedClockControl = static_cast<int16_t>(Param::FeedClock);
inline constexpr uint32_t kFeedOn = 1u << 1;
inline constexpr int16_t kSyncControl = static_cast<int16_t>(Param::Sync);
inline constexpr uint32_t kSyncOff = 1u << 0;
inline constexpr uint32_t kSyncOn = 1u << 1;

/// THE FALL'S DIVISIONS: the house's list up to 1/2T — a fall of a bar is a second of silence before the first landing
/// at any tempo a hand plays at, and kMaxHeightSeconds holds it anyway.
inline constexpr size_t kHeightDivisionCount = 18;
static_assert(kHeightDivisionCount <= device::kDivisionCount);
inline constexpr std::span<const char* const> kHeightDivisionNames { device::kDivisionNames, kHeightDivisionCount };
inline constexpr int16_t kClackMaterialControl = static_cast<int16_t>(Param::ClackMaterial);
inline constexpr int16_t kObstacleKindControl = static_cast<int16_t>(Param::ObstacleKind);
inline constexpr int16_t kSpaceKindControl = static_cast<int16_t>(Param::SpaceKind);

//--------------------------------------------------------------------------------------------------//
// THE NUMBERS.                                                                                    //
//--------------------------------------------------------------------------------------------------//

inline constexpr double kPi = 3.141592653589793;
inline constexpr double kTwoPi = 6.283185307179586;

/// HOW MANY MARBLES ARE ON THE TRACK AT ONCE; a drop with the track full takes the oldest's place. The slots are more
/// than the marbles so a marble taken over can fade out on its own slice while the new one fills another.
inline constexpr int kMarbles = 16;
inline constexpr int kSlots = 20;

inline constexpr double kSizeLog2Min = -6.643856189774724;   // log2(0.010)
inline constexpr double kSizeLog2Max = -1.3219280948873622;  // log2(0.400)
inline constexpr double kSizeLog2Default = -3.643856189774724; // log2(0.080)
/// THE LONGEST SLICE, which every slot's buffer is sized for at activate.
inline constexpr double kMaxSizeSeconds = 0.400;

inline constexpr double kHeightLog2Min = -5.058893689053568;  // log2(0.030)
inline constexpr double kHeightLog2Max = 0.0;                 // log2(1.0)
inline constexpr double kHeightLog2Default = -2.473931188332412; // log2(0.180)
inline constexpr double kMinHeightSeconds = 0.030;
inline constexpr double kMaxHeightSeconds = 2.0;
inline constexpr size_t kDefaultHeightDivision = 9; // 1/8
inline constexpr size_t kDefaultRate = 9;           // 1/8
/// THE TEMPO A SYNCED CONTROL ASSUMES while the host has not said one.
inline constexpr double kFallbackSecondsPerBeat = 0.5;

inline constexpr double kMinRestitution = 0.30;
inline constexpr double kMaxRestitution = 0.85;
/// A TRAIN ENDS when its next bounce would be shorter than this (a buzz, not a bounce) …
inline constexpr double kMinBounceSeconds = 0.015;
/// … or its next landing quieter than this (-60 dB).
inline constexpr double kTrainFloor = 1.0e-3;

inline constexpr double kMaxSpinCents = 100.0;
/// SPIN'S REACH: a train's accumulated shift is held within two octaves.
inline constexpr double kMaxSpinTotalCents = 2400.0;

inline constexpr int kMaxLevels = 6;
/// EACH RAMP DOWN IS QUIETER by this, so a run fades as it descends.
inline constexpr double kLevelGain = 0.6;
/// A RAMP TAKES this long to roll at Slope 0 .. 1, geometric between: eight seconds at the shallowest, a slow
/// procession, to a fifth of one at the steepest.
inline constexpr double kRollSlowSeconds = 8.0;
inline constexpr double kRollFastSeconds = 0.2;
/// SLOPE's DEFAULT: a ramp of about 0.63 s, the run's first default kept when the shallow end was slowed to 8 s.
inline constexpr float kSlopeDefault = 0.69f;
/// WHERE ON ITS RAMP A MARBLE LANDS, from the ramp's start.
inline constexpr double kLandAt = 0.06;
/// A MARBLE ACCELERATES DOWN ITS RAMP: from its first landing it moves at kStartShare of the ramp's mean speed, gaining
/// speed evenly so it crosses (1 - kLandAt) of the ramp in exactly that share of the roll time — Slope keeps its meaning,
/// and reaches the ramp's end at 2 - kStartShare of the mean.
inline constexpr double kStartShare = 0.25;
/// A MARBLE'S SPEED, ramp per sample, `t` samples after its first landing on a ramp whose whole roll is `rollSamples`, at
/// a speed scale of `share`: share x (v0 + a t), v0 = kStartShare / rollSamples, a = 2 (1 - kLandAt)(1 - kStartShare) /
/// ((1 - kLandAt) rollSamples)^2 — the even acceleration that crosses the ramp at (1 - kLandAt) rollSamples.
[[nodiscard]] inline double speedOf(double share, double t, double rollSamples) noexcept {
	const double roll = std::max(1.0, rollSamples);
	const double cross = (1.0 - kLandAt) * roll;
	const double v0 = kStartShare / roll;
	const double a = 2.0 * (1.0 - kLandAt) * (1.0 - kStartShare) / (cross * cross);
	return share * (v0 + a * t);
}
/// A ROLLING MARBLE IS NEVER SLOWER than this share of its ramp's speed, so every run ends.
inline constexpr double kMinRollShare = 0.3;

/// WOBBLE: at full Wobble each bounce is up to kWobbleTime longer or shorter, each landing up to kWobbleGain louder or
/// quieter, and each marble rolls up to kWobbleRoll faster or slower.
inline constexpr double kWobbleTime = 0.35;
inline constexpr double kWobbleGain = 0.30;
inline constexpr double kWobbleRoll = 0.40;

/// RUMBLE: a rolling marble restarts its slice kRumblePerRamp times a ramp, its period held within
/// [kMinRumbleSeconds, kMaxRumbleSeconds], at Rumble x kRumbleGain x the ramp's gain.
inline constexpr double kRumblePerRamp = 16.0;
inline constexpr double kMinRumbleSeconds = 0.015;
inline constexpr double kMaxRumbleSeconds = 0.150;
inline constexpr double kRumbleGain = 0.5;

/// A LANDING'S ATTACK and the fade a replay leaves behind it, so a fast train is a stutter and never clicks.
inline constexpr double kAttackSeconds = 0.0015;
inline constexpr double kReleaseSeconds = 0.004;

/// CLACK: two marbles on one ramp nearer than kMarbleWidth (of the ramp) and closing meet. Each rings a tick of up to
/// kClackPartials decaying partials — the material Clack Zone names (`clackRecipe`) — over a base pitch of
/// kClackHz x (kSizeReference / Size)^kClackSizeExponent, at Clack x kClackGain x the ramp's gain. Glass at the centre of
/// its zone is the first tick this device had: kClackRatio and a T60 of kClackT60.
inline constexpr double kMarbleWidth = 0.04;
inline constexpr double kClackHz = 2600.0;
inline constexpr double kSizeReference = 0.080;
inline constexpr double kClackSizeExponent = 0.25;
inline constexpr double kClackRatio = 2.756;
inline constexpr double kClackT60 = 0.045;
inline constexpr double kClackGain = 1.0;
inline constexpr int kClackPartials = 3;
/// A LANDING TICKS AGAINST ITS RAMP: at Clack x kRampClackGain x the landing's gain x the value's ramp share, the ramp
/// being the bigger, lower thing — the material kRampClackOctaves down.
inline constexpr double kRampClackGain = 0.7;
inline constexpr double kRampClackOctaves = -0.5;
/// CLACK VAR: at full Var each marble's tick is up to kClackVarOctaves higher or lower, and rings up to
/// kClackVarRing (in octaves of its T60) longer or shorter.
inline constexpr double kClackVarOctaves = 1.0;
inline constexpr double kClackVarRing = 0.7;
/// BOUNCE VAR: at full Var each marble's Bounce is up to kBounceVarReach (of Bounce's span) above or below the knob's.
inline constexpr double kBounceVarReach = 0.5;
/// A PAIR THAT HAS MET is not counted again for this long.
inline constexpr double kClackCooldownSeconds = 0.060;
/// A KNOCKED MARBLE rolls off at this share of its ramp's speed.
inline constexpr double kKnockShare = 1.5;

/// THE LEVEL'S NORMALISATION: the output held to one marble's power, the average of the marbles sounding — whether
/// their replays add up out of phase (hits, each its own slice: 1/sqrt(n)) or in phase (a clocked run over a held
/// sound, every replay reading the input at one delay: 1/n). Measured, not assumed: the power of the marbles' sum and the
/// sum of their own powers, each followed over kNormSeconds, and the gain gliding over kNormGlideSeconds. Never above 1,
/// so marbles that cancel are not made up for, and a lone marble is at its own level exactly.
inline constexpr double kNormSeconds = 0.030;
inline constexpr double kNormGlideSeconds = 0.005;

/// THE CONTROL GRID: pans, collisions and the clock's latch move every kTickSamples.
inline constexpr int kTickSamples = 32;

/// A CLACK THIS SMALL IS SET TO ZERO, so a tail ends exactly.
inline constexpr float kSnap = 1.0e-9f;

/// THE PREDATOR (Murmuration's onset detector, its own copy): fast against slow on max(|L|, |R|) above 30 Hz.
inline constexpr double kOnsetHighPassHz = 30.0;
inline constexpr double kOnsetFastSeconds = 0.001;
inline constexpr double kOnsetFastFallSeconds = 0.020;
inline constexpr double kOnsetSlowSeconds = 0.100;
inline constexpr double kOnsetSlowFallSeconds = 0.025;
inline constexpr float kOnsetRatio = 2.0f;
inline constexpr float kRearmRatio = 1.25f;
inline constexpr float kOnsetFloor = 3.16e-3f;
inline constexpr double kMinHitSeconds = 0.030;

inline constexpr double kHpNyquistFraction = 0.45;

//--------------------------------------------------------------------------------------------------//
// THE LAWS — pure functions, shared by the engine, the card and the tests.                         //
//--------------------------------------------------------------------------------------------------//

/// BOUNCE TO RESTITUTION: linear over [kMinRestitution, kMaxRestitution].
[[nodiscard]] inline double restitutionOf(float bounce) noexcept {
	return kMinRestitution + (kMaxRestitution - kMinRestitution) * static_cast<double>(std::clamp(bounce, 0.0f, 1.0f));
}

/// THE FLIGHT BEFORE LANDING k + 1, for a fall of `fall` seconds: 2 fall e^(k+1). Landing 0 is the fall's end.
[[nodiscard]] inline double bounceSeconds(double fall, double e, int k) noexcept {
	return 2.0 * fall * std::pow(e, k + 1);
}

/// LANDING k's GAIN in its train: e^k.
[[nodiscard]] inline double landingGain(double e, int k) noexcept {
	return std::pow(e, k);
}

/// HOW MANY LANDINGS A TRAIN HAS at ramp gain `rampGain`: landing k is played while its gain e^k rampGain is at least
/// kTrainFloor and, for k >= 1, the flight before it was at least kMinBounceSeconds.
[[nodiscard]] inline int landingsOf(double fall, double e, double rampGain) noexcept {
	int k = 1;
	while (k < 256 && bounceSeconds(fall, e, k - 1) >= kMinBounceSeconds && landingGain(e, k) * rampGain >= kTrainFloor) {
		++k;
	}
	return k;
}

/// RAMP L's GAIN, 0 the top: kLevelGain^L.
[[nodiscard]] inline double rampGain(int level) noexcept {
	return std::pow(kLevelGain, level);
}

/// SLOPE TO A RAMP's ROLL TIME, seconds.
[[nodiscard]] inline double rollSecondsOf(float slope) noexcept {
	const double s = static_cast<double>(std::clamp(slope, 0.0f, 1.0f));
	return kRollSlowSeconds * std::pow(kRollFastSeconds / kRollSlowSeconds, s);
}

/// WHERE ACROSS THE PICTURE (0 left .. 1 right) A MARBLE AT `x` ALONG RAMP `level` IS: even ramps run left to right,
/// odd ones back, so a marble falling off one ramp's end lands at the start of the next, on the same side.
[[nodiscard]] inline double acrossOf(int level, double x) noexcept {
	return (level % 2 == 0) ? x : 1.0 - x;
}

/// ITS PAN, -1..1, scaled by Width.
[[nodiscard]] inline double panOf(int level, double x, float width) noexcept {
	return (2.0 * acrossOf(level, x) - 1.0) * static_cast<double>(std::clamp(width, 0.0f, 1.0f));
}

/// AN EQUAL-POWER PAIR for a pan in -1..1.
struct PanGains {
	double left = 0.0;
	double right = 0.0;
};
[[nodiscard]] inline PanGains panGains(double pan) noexcept {
	const double a = 0.25 * kPi * (std::clamp(pan, -1.0, 1.0) + 1.0);
	return { std::cos(a), std::sin(a) };
}

/// A LANDING's PLAYBACK RATE after `landings` landings since the drop: Spin cents each, held within kMaxSpinTotalCents.
[[nodiscard]] inline double spinRate(float spinCents, int landings) noexcept {
	const double c = std::clamp(static_cast<double>(spinCents) * landings, -kMaxSpinTotalCents, kMaxSpinTotalCents);
	return std::exp2(c / 1200.0);
}

/// HOW LONG A REPLAY PLAYS, in output samples, for a slice of `slice` samples of which `filled` are copied so far, at
/// `rate`: the whole slice at rate, cut short while faster than 1 so the read never passes the copy (it gains on it
/// by rate - 1 a sample).
[[nodiscard]] inline double playableSamples(double slice, double filled, double rate) noexcept {
	const double whole = slice / rate;
	if (rate <= 1.0 || filled >= slice) {
		return whole;
	}
	return std::min(whole, filled / (rate - 1.0));
}

/// A CLACK's BASE PITCH for a slice of `sizeSeconds`.
[[nodiscard]] inline double clackHzOf(double sizeSeconds) noexcept {
	return kClackHz * std::pow(kSizeReference / std::max(0.001, sizeSeconds), kClackSizeExponent);
}

//--------------------------------------------------------------------------------------------------//
// THE CLACK'S MATERIALS — a kind, and each kind its own value (Murmuration's Motion: a mode cell).    //
//--------------------------------------------------------------------------------------------------//

/// CLACK MATERIAL IS A KIND, AND EACH MATERIAL KEEPS ITS OWN UNBOUNDED VALUE: the dropdown picks the material, and turning
/// that material's value walks its own parameter and its colour (`clackColour`) — never into the next material, which a
/// zoned coordinate did. 0 is each one's centre, uncoloured: Glass at 0 is the first tick this device had.
///
/// TWIST, THE LAST CHOICE, IS NO MATERIAL: under it each marble is dealt one of the eight (`twistMaterialOf`) and rings that
/// one at that one's own value, so a pile-up is glass on stone on tin. Twist's own value says which are dealt, and how often.
enum class ClackKind : int { Glass, Steel, Wood, Bell, Click, Chime, Stone, Tin, Twist, kCount };
inline constexpr uint32_t kClackKinds = static_cast<uint32_t>(ClackKind::kCount);
/// THE MATERIALS PROPER, Twist not among them.
inline constexpr size_t kClackMaterials = static_cast<size_t>(ClackKind::Twist);
inline constexpr const char* kClackKindNames[] = { "Glass", "Steel", "Wood", "Bell", "Click", "Chime", "Stone", "Tin",
	                                                "Twist" };
static_assert(std::size(kClackKindNames) == kClackKinds);
static_assert(kClackKindCount == kClackKinds);
inline constexpr double kClackCoordMax = 8388608.0;

/// A MATERIAL AND ITS PARAMETER, 0..1.
struct ClackPlace {
	ClackKind kind = ClackKind::Glass;
	double position = 0.5;
};

/// ONE TICK'S RECIPE: up to kClackPartials partials, each its pitch, amplitude and T60. Unused partials have amp 0.
struct ClackPartial {
	double hz = 0.0;
	double amp = 0.0;
	double t60 = kClackT60;
};
using ClackRecipe = std::array<ClackPartial, kClackPartials>;

/// THE MATERIAL's PARTIALS over `baseHz`, before the level's normalisation.
[[nodiscard]] inline ClackRecipe clackPartials(ClackPlace z, double baseHz) noexcept {
	const double p = std::clamp(z.position, 0.0, 1.0);
	const double octave = std::exp2(2.0 * (p - 0.5)); // one octave down to one up across the zone
	ClackRecipe r {};
	const auto set = [&](size_t i, double ratio, double amp, double t60) { r[i] = { baseHz * ratio, amp, t60 }; };
	switch (z.kind) {
	case ClackKind::Glass:
		set(0, octave, 1.0, kClackT60);
		set(1, octave * kClackRatio, 0.5, kClackT60);
		break;
	case ClackKind::Steel: {
		const double ring = 0.040 * std::exp2(3.0 * p); // 40 .. 320 ms
		set(0, 1.0, 1.0, ring);
		set(1, 2.76, 0.6, 0.8 * ring);
		set(2, 5.40, 0.35, 0.6 * ring);
		break;
	}
	case ClackKind::Wood:
		set(0, 0.35, 1.0, 0.008 + 0.022 * p);
		set(1, 0.35 * 2.4, 0.1 + 0.5 * p, 0.006 + 0.012 * p);
		break;
	case ClackKind::Bell:
		set(0, 0.6, 1.0, 0.25);
		set(1, 0.6 * (2.0 + 0.4 * p), 0.5, 0.2);
		set(2, 0.6 * (3.0 + 1.2 * p), 0.3, 0.15);
		break;
	case ClackKind::Click:
		set(0, 2.2 * octave, 1.0, 0.003);
		break;
	case ClackKind::Chime: {
		const double beat = 0.003 + 0.05 * p; // the second partial's mistuning, as a ratio over 1
		set(0, 0.8, 1.0, 0.18);
		set(1, 0.8 * (1.0 + beat), 1.0, 0.18);
		break;
	}
	case ClackKind::Stone:
		set(0, 0.18, 1.0, 0.015 + 0.045 * p);
		set(1, 0.18 * 1.6, 0.4, 0.010 + 0.030 * p);
		break;
	case ClackKind::Tin:
		set(0, octave, 1.0, 0.025);
		set(1, octave * 1.59, 0.7, 0.025);
		set(2, octave * 2.14, 0.5, 0.025);
		break;
	case ClackKind::Twist: // never rung as itself: resolved to the marble's own material first (`materialOf`)
	case ClackKind::kCount:
		break;
	}
	return r;
}

/// **THE VALUE — A BANK OF PHI TRIANGLES BEHIND THE ONE NUMBER** (the house's idiom: Featherverb's Character,
/// Murmuration's motion). A material's value is unbounded and 0 is its centre. One triangle (rate ½) sweeps the
/// material's own parameter across it and back; four more at φ^-½, φ^½, φ and φ^1.5, rates whose peaks never line up,
/// bend it — its upper partials brighter or darker, stretched or squeezed, its ring longer or shorter, its pitch a little
/// up or down — and a fifth at φ^-1 sets how hard a landing ticks against the ramp. So turning the value walks through
/// ticks of that material and never comes back to one. Every triangle sits at its middle at 0, so each material's 0 is
/// its centre, uncoloured, and Glass's is the first tick this device had.
inline constexpr std::array<double, 4> kClackColourRates { 0.7861513777574233, 1.272019649514069, 1.618033988749895,
	                                                        2.058171027271492 };
inline constexpr double kClackPlaceRate = 0.5;
inline constexpr double kClackRampRate = 0.6180339887498949; // φ^-1
/// HOW FAR EACH BENDS at its triangle's peak or trough.
inline constexpr double kClackBrightOctaves = 1.2;   ///< the upper partials' level, in octaves of amplitude
inline constexpr double kClackStretch = 0.12;        ///< the upper partials' ratios raised to 1 +- this
inline constexpr double kClackRingOctaves = 0.8;     ///< every partial's T60
inline constexpr double kClackTuneOctaves = 0.25;    ///< the whole tick's pitch (three semitones)

/// A TRIANGLE, 0..1..0 over one unit — the phi bank's wave, restated in double as Murmuration's `unitTriangle` is, so an
/// unbounded coordinate keeps its fraction out to 2^23.
[[nodiscard]] inline double clackTriangle(double x) noexcept {
	const double f = x - std::floor(x);
	return 1.0 - std::fabs(2.0 * f - 1.0);
}

/// A MATERIAL'S PARAMETER AT A VALUE: the place triangle, 0.5 at 0, the whole span over ±½ and back.
[[nodiscard]] inline ClackPlace placeOf(ClackKind kind, float value) noexcept {
	const double c = std::isfinite(value) ? static_cast<double>(value) : 0.0;
	return { kind, clackTriangle(c * kClackPlaceRate + 0.25) };
}

/// THE BANK AT A VALUE, each bend -1..1 (0 at 0, where every triangle reads its middle), and the ramp tick's share 0..1
/// (½ at 0).
struct ClackColour {
	double bright = 0.0;
	double stretch = 0.0;
	double ring = 0.0;
	double tune = 0.0;
	double ramp = 0.5;
};
[[nodiscard]] inline ClackColour clackColour(float value) noexcept {
	if (!std::isfinite(value)) {
		return {};
	}
	const double c = static_cast<double>(value);
	std::array<double, 4> bend {};
	for (size_t i = 0; i < bend.size(); ++i) {
		// A QUARTER CYCLE IN AT 0, where the triangle is at its middle and rising.
		bend[i] = 2.0 * clackTriangle(c * kClackColourRates[i] + 0.25) - 1.0;
	}
	return { bend[0], bend[1], bend[2], bend[3], clackTriangle(c * kClackRampRate + 0.25) };
}

/// THE COLOUR ON A RECIPE: partials past the first brightened and stretched, every one's ring and the pitch bent.
[[nodiscard]] inline ClackRecipe coloured(ClackRecipe r, const ClackColour& k) noexcept {
	if (r[0].hz <= 0.0) {
		return r;
	}
	const double base = r[0].hz;
	const double tune = std::exp2(kClackTuneOctaves * k.tune);
	const double ring = std::exp2(kClackRingOctaves * k.ring);
	const double bright = std::exp2(kClackBrightOctaves * k.bright);
	const double stretch = 1.0 + kClackStretch * k.stretch;
	for (size_t i = 0; i < r.size(); ++i) {
		ClackPartial& q = r[i];
		if (q.amp <= 0.0) {
			continue;
		}
		if (i > 0) {
			q.hz = base * std::pow(q.hz / base, stretch);
			q.amp *= bright;
		}
		q.hz *= tune;
		q.t60 *= ring;
	}
	return r;
}

/// A TICK'S ENERGY, the sum of a^2 T60 over its partials (a decaying partial's energy goes as its amplitude squared and
/// its decay time) — what the level's normalisation divides by.
[[nodiscard]] inline double clackEnergy(const ClackRecipe& r) noexcept {
	double e = 0.0;
	for (const ClackPartial& q : r) {
		e += q.amp * q.amp * q.t60;
	}
	return e;
}

/// **THE TICK, AS RUNG**: the material's partials at its value's place over `baseHz`, coloured by the value's bank
/// (`clackColour`), each marble's own Var applied (`pitchOctaves` up or down, `ringOctaves` longer or shorter), then scaled
/// so every material, place and colour gives Glass's centre's energy — Clack sets the loudness, the material and its
/// value only the colour. Partials above kClackCeiling x the sample rate are dropped.
inline constexpr double kClackCeiling = 0.45;
[[nodiscard]] inline ClackRecipe clackRecipe(ClackKind kind, float value, double baseHz, double pitchOctaves,
                                             double ringOctaves, double sampleRate) noexcept {
	ClackRecipe r = coloured(clackPartials(placeOf(kind, value), baseHz * std::exp2(pitchOctaves)), clackColour(value));
	const double reference = clackEnergy(clackPartials({ ClackKind::Glass, 0.5 }, 1.0));
	for (ClackPartial& q : r) {
		q.t60 *= std::exp2(ringOctaves);
	}
	const double e = clackEnergy(r);
	const double scale = e > 0.0 ? std::sqrt(reference / e) : 0.0;
	for (ClackPartial& q : r) {
		q.amp *= scale;
		if (q.hz >= kClackCeiling * sampleRate) {
			q.amp = 0.0;
		}
	}
	return r;
}

/// A MARBLE's OWN BOUNCE under Bounce Var: the knob's, moved by `u` (-1..1, drawn at its drop) x Var x kBounceVarReach.
[[nodiscard]] inline float bounceOf(float bounce, float var, double u) noexcept {
	const double b = static_cast<double>(bounce) + static_cast<double>(std::clamp(var, 0.0f, 1.0f)) * kBounceVarReach * u;
	return static_cast<float>(std::clamp(b, 0.0, 1.0));
}

/// THE FALL IN SECONDS: Height's time, or with Sync on its division at the tempo; within [kMinHeightSeconds,
/// kMaxHeightSeconds].
[[nodiscard]] inline double fallSecondsOf(bool sync, float heightLog2, int division, double secondsPerBeat) noexcept {
	double s = std::exp2(static_cast<double>(heightLog2));
	if (sync) {
		const size_t d = static_cast<size_t>(std::clamp(division, 0, static_cast<int>(kHeightDivisionCount) - 1));
		s = device::kDivisionBeats[d] * (secondsPerBeat > 0.0 ? secondsPerBeat : kFallbackSecondsPerBeat);
	}
	return std::clamp(s, kMinHeightSeconds, kMaxHeightSeconds);
}

//--------------------------------------------------------------------------------------------------//
// OBSTACLES AND SPACE — a kind each, each kind its own value, and an Amount (0 is none).              //
//--------------------------------------------------------------------------------------------------//
//
// The kinds are Murmuration's Motion shape again (a mode cell): the dropdown picks what is on the track, or where the
// run is, and each kind keeps its own unbounded value, whose phi triangles place and shape it. Amount is how much; at 0
// nothing of either is computed into the render.

// TWIST, EACH ONE'S LAST CHOICE, IS EVERY OTHER KIND AT ONCE, each at Amount x its weight (`kindAmountsOf`).
enum class ObstacleKind : int { Gaps, Bumpers, RampVar, Gravity, Twist, kCount };
inline constexpr uint32_t kObstacleKinds = static_cast<uint32_t>(ObstacleKind::kCount);
inline constexpr size_t kObstacles = static_cast<size_t>(ObstacleKind::Twist); ///< the kinds proper, Twist not among them
inline constexpr const char* kObstacleKindNames[] = { "Gaps", "Bumpers", "Ramp Var", "Gravity", "Twist" };
inline constexpr const char* kObstacleKindFaceNames[] = { "Gaps", "Bump", "RampV", "Grav", "Twist" };
static_assert(std::size(kObstacleKindNames) == kObstacleKinds);
enum class SpaceKind : int { Depth, Spread, Binaural, Echo, Twist, kCount };
inline constexpr uint32_t kSpaceKinds = static_cast<uint32_t>(SpaceKind::kCount);
inline constexpr size_t kSpaces = static_cast<size_t>(SpaceKind::Twist);
inline constexpr const char* kSpaceKindNames[] = { "Depth", "Spread", "Binaural", "Echo", "Twist" };
inline constexpr const char* kSpaceKindFaceNames[] = { "Depth", "Sprd", "Binau", "Echo", "Twist" };
static_assert(std::size(kSpaceKindNames) == kSpaceKinds);
inline constexpr double kKindCoordMax = 8388608.0;

inline constexpr double kPhiInv = 0.6180339887498949;      // φ^-1
inline constexpr double kPhiInvSq = 0.3819660112501051;    // φ^-2
inline constexpr double kPhiHalfDown = 0.7861513777574233; // φ^-½
inline constexpr double kPhiHalfUp = 1.272019649514069;    // φ^½
inline constexpr double kPhiOne = 1.618033988749895;       // φ

/// A BIPOLAR TRIANGLE, -1..1: 0 at 0 and rising — the value banks' middle-at-0 reading.
[[nodiscard]] inline double bipolarAt(double x) noexcept {
	return 2.0 * clackTriangle(x + 0.25) - 1.0;
}

//-- TWIST ------------------------------------------------------------------------------------------//

/// **TWIST: EVERY KIND AT ONCE, EACH BY ITS WEIGHT.** Kind k's weight is a phi triangle of Twist's own value at rate
/// ½ φ^(k/2 - 1): 1 at 0, where every kind is in, fully, and each fading out and back at its own rate, rates whose troughs
/// never line up. So turning Twist walks through combinations — two of them, three, one alone — never the same twice.
[[nodiscard]] inline double twistWeightOf(size_t k, float value) noexcept {
	const double c = std::isfinite(value) ? static_cast<double>(value) : 0.0;
	const double rate = 0.5 * std::pow(kPhiOne, 0.5 * static_cast<double>(k) - 1.0);
	return clackTriangle(c * rate + 0.5);
}

/// HOW MUCH OF EACH OF `N` KINDS: the chosen one at Amount and the others none — or, `kind` N being Twist, every one at
/// Amount x its weight at `twistValue`. Amount 0 is none of any.
template <size_t N>
[[nodiscard]] inline std::array<float, N> kindAmountsOf(int kind, float amount, float twistValue) noexcept {
	std::array<float, N> out {};
	const float a = std::clamp(std::isfinite(amount) ? amount : 0.0f, 0.0f, 1.0f);
	if (!(a > 0.0f)) {
		return out;
	}
	if (kind >= 0 && static_cast<size_t>(kind) < N) {
		out[static_cast<size_t>(kind)] = a;
	}
	else if (static_cast<size_t>(kind) == N) {
		for (size_t k = 0; k < N; ++k) {
			out[k] = static_cast<float>(static_cast<double>(a) * twistWeightOf(k, twistValue));
		}
	}
	return out;
}
[[nodiscard]] inline std::array<float, kObstacles> obstacleAmountsOf(int kind, float amount, float twistValue) noexcept {
	return kindAmountsOf<kObstacles>(kind, amount, twistValue);
}
[[nodiscard]] inline std::array<float, kSpaces> spaceAmountsOf(int kind, float amount, float twistValue) noexcept {
	return kindAmountsOf<kSpaces>(kind, amount, twistValue);
}

/// **UNDER CLACK TWIST, EACH MARBLE ITS OWN MATERIAL**: its drop's golden place (its serial x φ^-1, the sequence Spread
/// deals its lines from) against the eight materials' weights laid end to end — so at Twist 0 the eight come round
/// evenly, and turning it deals more of some and none of others. Glass if every weight is 0.
[[nodiscard]] inline ClackKind twistMaterialOf(uint64_t serial, float twistValue) noexcept {
	std::array<double, kClackMaterials> w {};
	double total = 0.0;
	for (size_t k = 0; k < kClackMaterials; ++k) {
		w[k] = twistWeightOf(k, twistValue);
		total += w[k];
	}
	if (!(total > 0.0)) {
		return ClackKind::Glass;
	}
	const double place = static_cast<double>(serial % 100000u) * kPhiInv;
	double u = (place - std::floor(place)) * total;
	for (size_t k = 0; k < kClackMaterials; ++k) {
		if (u < w[k]) {
			return static_cast<ClackKind>(k);
		}
		u -= w[k];
	}
	return static_cast<ClackKind>(kClackMaterials - 1);
}
/// THE MATERIAL A MARBLE RINGS: the chosen one, or under Twist its own.
[[nodiscard]] inline ClackKind materialOf(int chosen, uint64_t serial, float twistValue) noexcept {
	const int c = std::clamp(chosen, 0, static_cast<int>(kClackKinds) - 1);
	return c == static_cast<int>(ClackKind::Twist) ? twistMaterialOf(serial, twistValue) : static_cast<ClackKind>(c);
}

//-- GAPS -------------------------------------------------------------------------------------------//

/// UP TO kMaxGaps HOLES A RAMP, each up to kMaxGapWidth of it wide at full Amount, kept off the ramp's ends.
inline constexpr int kMaxGaps = 3;
inline constexpr double kMaxGapWidth = 0.12;
inline constexpr double kGapFrom = 0.18;
inline constexpr double kGapTo = 0.92;
struct Gap {
	double from = 0.0; ///< along the ramp, 0..1
	double to = 0.0;
};
struct Gaps {
	int count = 0;
	std::array<Gap, kMaxGaps> gap {};
};
/// RAMP `level`'s HOLES at a value and Amount: how many (1..3, two at 0) from the value's first triangle, each placed by
/// the golden sequence of its ramp and its index and turned by the value, as wide as Amount says. None at Amount 0.
[[nodiscard]] inline Gaps gapsOf(int level, float value, float amount) noexcept {
	Gaps g {};
	const double a = static_cast<double>(std::clamp(amount, 0.0f, 1.0f));
	if (a <= 0.0) {
		return g;
	}
	const double c = std::isfinite(value) ? static_cast<double>(value) : 0.0;
	g.count = std::clamp(1 + static_cast<int>(2.999 * clackTriangle(c * 0.5 + 0.25)), 1, kMaxGaps);
	const double width = a * kMaxGapWidth;
	for (int j = 0; j < g.count; ++j) {
		const double u = clackTriangle((level + 1) * kPhiInv + (j + 1) * kPhiInvSq + c * kPhiHalfDown);
		const double centre = kGapFrom + 0.5 * width + u * (kGapTo - kGapFrom - width);
		g.gap[static_cast<size_t>(j)] = { centre - 0.5 * width, centre + 0.5 * width };
	}
	return g;
}
[[nodiscard]] inline bool inGap(const Gaps& g, double x) noexcept {
	for (int j = 0; j < g.count; ++j) {
		if (x >= g.gap[static_cast<size_t>(j)].from && x < g.gap[static_cast<size_t>(j)].to) {
			return true;
		}
	}
	return false;
}

//-- BUMPERS ----------------------------------------------------------------------------------------//

/// A BUMPER AT A RAMP'S END throws the marble back up it: the first throw Amount x its reach (0.15 .. 0.5 of the ramp,
/// from the value), each next one `decay` (0.4 .. 0.8) of the last. IT SETTLES AS A COIN DOES ON A TABLE: a small throw
/// rolls back at about the ramp's starting speed, so each knock comes `decay` sooner than the last and `decay` quieter,
/// a rattle quickening into a buzz — and the train ends when the roll back would be under kMinBumpSeconds, the buzz's
/// own grain, and the marble falls off the end. Never more than kMaxBumps (a ramp's roll far longer than a song's
/// patience still ends).
inline constexpr double kMinBumpSeconds = 0.012;
inline constexpr int kMaxBumps = 48;
struct Bumper {
	double reach = 0.0;
	double decay = 0.0;
};
[[nodiscard]] inline Bumper bumperOf(float value, float amount) noexcept {
	const double c = std::isfinite(value) ? static_cast<double>(value) : 0.0;
	const double a = static_cast<double>(std::clamp(amount, 0.0f, 1.0f));
	return { a * (0.15 + 0.35 * clackTriangle(c * 0.5 + 0.25)), 0.4 + 0.4 * clackTriangle(c * kPhiHalfDown + 0.25) };
}
/// THE THROW AFTER `bumps` THROWS ALREADY, along the ramp — whether it is thrown is `bumpThrows`.
[[nodiscard]] inline double bumpReach(const Bumper& b, int bumps) noexcept {
	return b.reach * std::pow(b.decay, bumps);
}
/// HOW LONG A THROW OF `reach` TAKES TO ROLL BACK TO THE BUMPER, in samples: from the ramp's starting speed, gaining
/// speed as every roll does (`speedOf`), at `share` of the ramp's speed over a roll of `rollSamples`.
[[nodiscard]] inline double bumpSamplesOf(double reach, double share, double rollSamples) noexcept {
	const double v0 = speedOf(share, 0.0, rollSamples);
	const double a = speedOf(share, 1.0, rollSamples) - v0;
	if (!(reach > 0.0) || !(v0 > 0.0)) {
		return 0.0;
	}
	return a > 0.0 ? (std::sqrt(v0 * v0 + 2.0 * a * reach) - v0) / a : reach / v0;
}
/// WHETHER THE BUMPER THROWS AGAIN after `bumps` throws: the roll back is still a knock of its own, not the buzz.
[[nodiscard]] inline bool bumpThrows(const Bumper& b, int bumps, double share, double rollSamples,
                                     double sampleRate) noexcept {
	return b.reach > 0.0 && bumps < kMaxBumps
	       && bumpSamplesOf(bumpReach(b, bumps), share, rollSamples) >= kMinBumpSeconds * sampleRate;
}

//-- RAMP VAR ---------------------------------------------------------------------------------------//

/// EACH RAMP ITS OWN SLOPE: the knob's, moved by up to Amount x kRampVarReach (of Slope's span) by a triangle of its own
/// ramp's golden place and the value.
inline constexpr double kRampVarReach = 0.5;
[[nodiscard]] inline float rampSlopeOf(int level, float slope, float value, float amount) noexcept {
	const double c = std::isfinite(value) ? static_cast<double>(value) : 0.0;
	const double a = static_cast<double>(std::clamp(amount, 0.0f, 1.0f));
	const double s = static_cast<double>(slope) + a * kRampVarReach * bipolarAt((level + 1) * kPhiOne + c * kPhiHalfUp);
	return static_cast<float>(std::clamp(s, 0.0, 1.0));
}

//-- GRAVITY ----------------------------------------------------------------------------------------//

/// EVERY FALL, BOUNCE AND ROLL x this: up to kGravityOctaves longer (floaty) or shorter (heavy) at full Amount, the value
/// walking from floaty at 0 to heavy and back.
inline constexpr double kGravityOctaves = 1.0;
[[nodiscard]] inline double gravityTimeOf(float value, float amount) noexcept {
	const double c = std::isfinite(value) ? static_cast<double>(value) : 0.0;
	const double a = static_cast<double>(std::clamp(amount, 0.0f, 1.0f));
	return std::exp2(-a * kGravityOctaves * (2.0 * clackTriangle(c * 0.5) - 1.0));
}

//-- DEPTH ------------------------------------------------------------------------------------------//

/// LOWER RAMPS FURTHER AWAY: ramp L's sound x `gain` and through a lowpass at `hz`, both falling with L x Amount; the
/// value's triangle shares the distance between quieter and darker.
inline constexpr double kDepthTopHz = 18000.0;
inline constexpr double kDepthOctavesPerRamp = 1.5;
inline constexpr double kDepthHalvingsPerRamp = 0.5;
struct Depth {
	double gain = 1.0;
	double hz = kDepthTopHz;
};
[[nodiscard]] inline Depth depthOf(int level, float value, float amount) noexcept {
	const double c = std::isfinite(value) ? static_cast<double>(value) : 0.0;
	const double a = static_cast<double>(std::clamp(amount, 0.0f, 1.0f));
	const double dark = clackTriangle(c * 0.5 + 0.25); // 0.5 at 0
	const double far = a * static_cast<double>(level);
	return { std::exp2(-far * kDepthHalvingsPerRamp * (1.5 - dark)), kDepthTopHz * std::exp2(-far * kDepthOctavesPerRamp * (0.5 + dark)) };
}

//-- SPREAD -----------------------------------------------------------------------------------------//

/// EACH MARBLE ITS OWN LINE ACROSS THE FIELD: its pan moved by Amount x a triangle of its drop's golden place and the value.
[[nodiscard]] inline double spreadOf(uint64_t serial, float value, float amount) noexcept {
	const double c = std::isfinite(value) ? static_cast<double>(value) : 0.0;
	const double a = static_cast<double>(std::clamp(amount, 0.0f, 1.0f));
	return a * bipolarAt(static_cast<double>(serial % 100000u) * kPhiInv + c * kPhiHalfUp);
}

//-- BINAURAL -------------------------------------------------------------------------------------//

/// **A HEAD BETWEEN THE SPEAKERS**: a marble off to one side reaches the far ear later and duller, as a sound does a
/// listener — late by up to kBinauralMaxSeconds (the interaural time of a wide head) and through a lowpass, the head's
/// shadow, closing from kShadowTopHz by up to its octaves, both with how far to the side it is (|pan|) x Amount. The
/// value's triangles set the head's width (½ .. 1 of the widest, ¾ at 0) and how dark its shadow (2 .. 4 octaves, 3 at
/// 0). Its pan is the near ear's level as before, so this adds the time and the shadow to the level.
inline constexpr double kBinauralMaxSeconds = 0.0007;
inline constexpr double kShadowTopHz = 20000.0;
struct Binaural {
	double delaySeconds = 0.0; ///< the far ear's lag
	double shadowHz = kShadowTopHz; ///< the far ear's lowpass
};
[[nodiscard]] inline Binaural binauralOf(double pan, float value, float amount) noexcept {
	const double c = std::isfinite(value) ? static_cast<double>(value) : 0.0;
	const double a = static_cast<double>(std::clamp(amount, 0.0f, 1.0f));
	const double side = a * std::min(1.0, std::fabs(pan));
	const double width = 0.5 + 0.5 * clackTriangle(c * 0.5 + 0.25);
	const double dark = 2.0 + 2.0 * clackTriangle(c * kPhiHalfDown + 0.25);
	return { side * width * kBinauralMaxSeconds, kShadowTopHz * std::exp2(-side * dark) };
}

/// **AND THE BALL BOUNCES A BIT SIDEWAYS ABOUT THE HEAD**: at each landing a golden gate (landing n's place, n x φ^-1, and its
/// drop's, serial x φ^-2) sends it away on kBinauralHopDuty of them and leaves it home on the rest; away, it is moved
/// across the field (gliding there over the landing's decay, `binauralGlideOf`) by Amount x kBinauralHopReach x a bipolar phi triangle of its drop, its landing and the value — so
/// each marble's train hops its own way, never the same twice, and is home half the time.
inline constexpr double kBinauralHopDuty = 0.5;
inline constexpr double kBinauralHopReach = 0.6;
[[nodiscard]] inline double binauralHopOf(uint64_t serial, int landing, float value, float amount) noexcept {
	const double a = static_cast<double>(std::clamp(amount, 0.0f, 1.0f));
	if (!(a > 0.0)) {
		return 0.0;
	}
	const double c = std::isfinite(value) ? static_cast<double>(value) : 0.0;
	const double n = static_cast<double>(landing);
	const double m = static_cast<double>(serial % 100000u);
	const double gate = n * kPhiInv + m * kPhiInvSq;
	if (gate - std::floor(gate) >= kBinauralHopDuty) {
		return 0.0;
	}
	return a * kBinauralHopReach * bipolarAt(m * kPhiHalfUp + n * kPhiOne + c * kPhiInv);
}
/// THE GLIDE THERE: from `from` to `to` over the landing's replay, `t` 0..1 of it, easing out (1 - (1 - t)^2) — quick off
/// the ramp, settling as the sound decays — and held at `to` after.
[[nodiscard]] inline double binauralGlideOf(double from, double to, double t) noexcept {
	const double u = 1.0 - std::clamp(t, 0.0, 1.0);
	return from + (to - from) * (1.0 - u * u);
}

//-- ECHO -------------------------------------------------------------------------------------------//

/// A SHORT ROOM: kEchoCombs feedback combs a side, each its own length (kEchoMinSeconds .. kEchoMaxSeconds) from the
/// golden sequence and the value, the feedback (kEchoMinFeedback .. kEchoMaxFeedback) from the value's ring triangle; the
/// marbles fed in at Amount and the room's sum added to them.
inline constexpr int kEchoCombs = 4;
inline constexpr double kEchoMinSeconds = 0.019;
inline constexpr double kEchoMaxSeconds = 0.071;
inline constexpr double kEchoMinFeedback = 0.45;
inline constexpr double kEchoMaxFeedback = 0.82;
inline constexpr double kEchoMaxComb = kEchoMaxSeconds;
struct Echo {
	std::array<double, 2 * kEchoCombs> seconds {}; ///< left's combs, then right's
	double feedback = kEchoMinFeedback;
};
[[nodiscard]] inline Echo echoOf(float value) noexcept {
	const double c = std::isfinite(value) ? static_cast<double>(value) : 0.0;
	Echo e {};
	for (size_t i = 0; i < e.seconds.size(); ++i) {
		const double u = clackTriangle(static_cast<double>(i + 1) * kPhiInv + c * kPhiHalfDown);
		e.seconds[i] = kEchoMinSeconds + u * (kEchoMaxSeconds - kEchoMinSeconds);
	}
	e.feedback = kEchoMinFeedback + (kEchoMaxFeedback - kEchoMinFeedback) * clackTriangle(c * 0.5 + 0.25);
	return e;
}

//--------------------------------------------------------------------------------------------------//
// THE DESCRIPTOR.                                                                                  //
//--------------------------------------------------------------------------------------------------//

/// EVERY KIND'S OWN VALUE IS HEARD UNDER TWIST TOO, which mixes them all.
inline constexpr uint32_t kClackTwistBit = 1u << static_cast<unsigned>(ClackKind::Twist);
inline constexpr uint32_t kObstacleTwistBit = 1u << static_cast<unsigned>(ObstacleKind::Twist);
inline constexpr uint32_t kSpaceTwistBit = 1u << static_cast<unsigned>(SpaceKind::Twist);

inline constexpr const char* kTags[] = { "delay", "stutter", "stereo", "fx" };

/// KEYS THAT NO LONGER NAME A CONTROL, never to be reused.
inline constexpr device::RetiredKey kRetiredKeys[] = {
	{ "marble_clack_zone", "2026-12-23",
	  "a zoned coordinate whose value rolled into the next material; became Clack Material and a value per material" },
	{ "marble_feed", "2026-12-23", "one Choice of Hits, Clock, Both or Trig; became three toggles, Hits, Clock and Notes" },
	{ "marble_space_doppler", "2026-12-23", "Doppler's value, the listening point; the space became Binaural, a head's width and shadow" },
	{ "marble_space_kind", "2026-12-23", "the space's choice when one was Doppler; Doppler became Binaural, so the choice took a new key" },
};

inline constexpr device::Traits kTraits {
	.tag = "marble",
	.name = "Marble Run",
	.hasCard = true,
	// The card is what the main usage story reaches for; the window (`marble_expanded.h`) offers every control.
	.hasExpanded = true,
	.perVoiceControl = -1,
	.enableControl = static_cast<int>(Param::Enabled),
	.amountControl = -1,
	.faceControls = 0,
	.tags = kTags,
	.retiredKeys = kRetiredKeys,
};

/// EVERY ROW BY FIELD NAME. The keys are new with the device; a key is never reused.
inline constexpr fx::ParamDesc kParamDescs[] = {
	{.key = "marble_enabled", .name = "Marble Run Enabled",
	 .min = 0.0, .max = 1.0, .def = 1.0, .stepped = true, .unit = fx::ParamUnit::Choice, .names = kOffOnNames,
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Bypass — off removes Marble Run from the chain"},
	{.key = "marble_feed_hits", .name = "Marble Run Hits",
	 .min = 0.0, .max = 1.0, .def = 1.0, .stepped = true, .unit = fx::ParamUnit::Choice, .names = kOffOnNames,
	 .modulatable = false, .offsetsMayLeaveRange = false,
	 .tooltip = "Drop a marble on every hit in the sound coming in. With every feed off, only the Trig drops them",
	 .shortName = "Hits"},
	{.key = "marble_feed_clock", .name = "Marble Run Clock",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = true, .unit = fx::ParamUnit::Choice, .names = kOffOnNames,
	 .modulatable = false, .offsetsMayLeaveRange = false,
	 .tooltip = "Drop a marble every Rate, on the song's grid, while sound is coming in. With every feed off, only the Trig "
	            "drops them", .shortName = "Clock"},
	{.key = "marble_feed_notes", .name = "Marble Run Notes",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = true, .unit = fx::ParamUnit::Choice, .names = kOffOnNames,
	 .modulatable = false, .offsetsMayLeaveRange = false,
	 .tooltip = "Drop a marble on every note played into this lane, on the note's own sample — a pattern's steps drop them. "
	            "With every feed off, only the Trig drops them", .shortName = "Notes"},
	mod::trigParamDesc("marble_trig", "Marble Run Trig",
	                   mod::trigTooltip<"Drops a marble when it rises — from a route, or a press on the pad — whatever the feeds are.">()),
	{.key = "marble_rate", .name = "Marble Run Rate",
	 .min = 0.0, .max = static_cast<double>(device::kDivisionCount) - 1.0, .def = static_cast<double>(kDefaultRate),
	 .stepped = true, .unit = fx::ParamUnit::Choice, .names = device::kDivisionNames,
	 .modulatable = false, .offsetsMayLeaveRange = false,
	 .tooltip = "How often the clock drops a marble, on the song's grid",
	 .gateControl = kFeedClockControl, .gateMask = kFeedOn, .shortName = "Rate"},
	{.key = "marble_poisson", .name = "Marble Run Poisson",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = true, .unit = fx::ParamUnit::Choice, .names = kOffOnNames,
	 .modulatable = false, .offsetsMayLeaveRange = false,
	 .tooltip = "Drop the clock's marbles at random rather than on the grid, Rate apart on average — a scattered rain of "
	            "them", .gateControl = kFeedClockControl, .gateMask = kFeedOn, .shortName = "Poisson"},
	{.key = "marble_size", .name = "Marble Run Size",
	 .min = kSizeLog2Min, .max = kSizeLog2Max, .def = kSizeLog2Default, .stepped = false,
	 .unit = fx::ParamUnit::LogSeconds, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How long a slice of the sound each marble carries — a click at the bottom, a phrase fragment at the top",
	 .shortName = "Size"},
	{.key = "marble_sync", .name = "Marble Run Sync",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = true, .unit = fx::ParamUnit::Choice, .names = kOffOnNames,
	 .modulatable = false, .offsetsMayLeaveRange = false,
	 .tooltip = "Measure the fall in beats, so every marble's first landing is on the grid", .shortName = "Sync"},
	{.key = "marble_height", .name = "Marble Run Height",
	 .min = kHeightLog2Min, .max = kHeightLog2Max, .def = kHeightLog2Default, .stepped = false,
	 .unit = fx::ParamUnit::LogSeconds, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How far a marble falls onto each ramp — the wait before it first lands, and so how long its bounces are",
	 .gateControl = kSyncControl, .gateMask = kSyncOff, .shortName = "Height"},
	{.key = "marble_height_beats", .name = "Marble Run Height Beats",
	 .min = 0.0, .max = static_cast<double>(kHeightDivisionCount) - 1.0, .def = static_cast<double>(kDefaultHeightDivision),
	 .stepped = true, .unit = fx::ParamUnit::Choice, .names = kHeightDivisionNames,
	 .modulatable = false, .offsetsMayLeaveRange = false,
	 .tooltip = "How far a marble falls onto each ramp, in beats — the wait before it first lands",
	 .gateControl = kSyncControl, .gateMask = kSyncOn, .shortName = "Height"},
	{.key = "marble_bounce", .name = "Marble Run Bounce",
	 .min = 0.0, .max = 1.0, .def = 0.5, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How springy the marbles are — low thuds twice and stops, high chatters down a long quickening train"},
	{.key = "marble_bounce_var", .name = "Marble Run Bounce Var",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How different each marble's springiness is: every marble gets its own Bounce, some springier and some "
	            "deader, fixed when it drops. 0: every marble alike", .shortName = "B. Var"},
	{.key = "marble_spin", .name = "Marble Run Spin",
	 .min = -kMaxSpinCents, .max = kMaxSpinCents, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Number,
	 .names = {}, .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How far each landing shifts the marble's pitch, up or down, so a train rises or falls as it settles",
	 .centred = true, .suffix = "ct"},
	{.key = "marble_wobble", .name = "Marble Run Wobble",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How unevenly the marbles bounce and roll, so a train sounds tossed rather than clockwork. 0 is exact"},
	{.key = "marble_levels", .name = "Marble Run Levels",
	 .min = 1.0, .max = static_cast<double>(kMaxLevels), .def = 3.0, .stepped = true, .unit = fx::ParamUnit::Number,
	 .names = {}, .modulatable = false, .offsetsMayLeaveRange = false,
	 .tooltip = "How many ramps the run has — each one more drop and bounce train, the other way across", .shortName = "Levels"},
	{.key = "marble_slope", .name = "Marble Run Slope",
	 .min = 0.0, .max = 1.0, .def = static_cast<double>(kSlopeDefault), .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How steep the ramps are — how fast a marble rolls from one drop to the next"},
	{.key = "marble_rumble", .name = "Marble Run Rumble",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How loud a marble is while it rolls — it chatters along the ramp, faster the steeper. 0: only the bounces "
	            "sound"},
	{.key = "marble_width", .name = "Marble Run Width",
	 .min = 0.0, .max = 1.0, .def = 0.7, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How far the ramps reach across the stereo field — 0 rolls every marble down the middle"},
	{.key = "marble_clack", .name = "Marble Run Clack",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How loud marbles are when they meet — a tick in Clack Material's material, and each knocks the other on. 0: "
	            "they pass through each other"},
	{.key = "marble_clack_material", .name = "Marble Run Clack Material",
	 .min = 0.0, .max = static_cast<double>(kClackKinds - 1), .def = 0.0, .stepped = true, .unit = fx::ParamUnit::Choice,
	 .names = kClackKindNames, .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "What the marbles are made of when they meet: Glass, Steel, Wood, Bell, Click, Chime, Stone or Tin — or "
	            "Twist, every marble its own. Each keeps its own value", .shortName = "Material", .modeCell = true},
	// EACH KIND'S VALUE IS A CELL OF ITS OWN (`ownCell`), HERE AND FOR THE OBSTACLES AND SPACES BELOW. A mode cell shows one
	// value, the one that is live; under Twist every kind's value is live at once (each kind runs, shaped by its own
	// stored value), so they cannot all be that one value. Twist's own value stays the cell's: it is live under Twist
	// alone. The card and the window seat them by hand (`marbleKindCell`); this is what a derived panel goes by.
	{.key = "marble_clack_glass", .name = "Marble Run Clack Glass",
	 .min = -kClackCoordMax, .max = kClackCoordMax, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Number,
	 .names = {}, .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Glass: a glassy tick, two partials; its value moves it lower or higher. Turning it on walks through glass ticks coloured differently — brighter, stretched, "
	            "ringing longer, a little higher — and how hard each landing ticks on the ramp. 0 is its centre",
	 // A ROUTE'S SPAN IS ONE UNIT, as Murmuration's Motion values' (the range is a drag window, not a domain).
	 .zones = 0, .modSpan = 1.0, .gateControl = kClackMaterialControl,
	 .gateMask = (1u << static_cast<unsigned>(ClackKind::Glass)) | kClackTwistBit, .shortName = "Glass", .ownCell = true},
	{.key = "marble_clack_steel", .name = "Marble Run Clack Steel",
	 .min = -kClackCoordMax, .max = kClackCoordMax, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Number,
	 .names = {}, .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Steel: ball bearings, three bright inharmonic partials; its value rings them short or long. Turning it on walks through steel ticks coloured differently — brighter, stretched, "
	            "ringing longer, a little higher — and how hard each landing ticks on the ramp. 0 is its centre",
	 // A ROUTE'S SPAN IS ONE UNIT, as Murmuration's Motion values' (the range is a drag window, not a domain).
	 .zones = 0, .modSpan = 1.0, .gateControl = kClackMaterialControl,
	 .gateMask = (1u << static_cast<unsigned>(ClackKind::Steel)) | kClackTwistBit, .shortName = "Steel", .ownCell = true},
	{.key = "marble_clack_wood", .name = "Marble Run Clack Wood",
	 .min = -kClackCoordMax, .max = kClackCoordMax, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Number,
	 .names = {}, .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Wood: a dull knock, low and quickly damped; its value makes it softer or harder. Turning it on walks through wood ticks coloured differently — brighter, stretched, "
	            "ringing longer, a little higher — and how hard each landing ticks on the ramp. 0 is its centre",
	 // A ROUTE'S SPAN IS ONE UNIT, as Murmuration's Motion values' (the range is a drag window, not a domain).
	 .zones = 0, .modSpan = 1.0, .gateControl = kClackMaterialControl,
	 .gateMask = (1u << static_cast<unsigned>(ClackKind::Wood)) | kClackTwistBit, .shortName = "Wood", .ownCell = true},
	{.key = "marble_clack_bell", .name = "Marble Run Clack Bell",
	 .min = -kClackCoordMax, .max = kClackCoordMax, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Number,
	 .names = {}, .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Bell: a small bell, low and long; its value stretches its overtones from harmonic to clangorous. Turning it on walks through bell ticks coloured differently — brighter, stretched, "
	            "ringing longer, a little higher — and how hard each landing ticks on the ramp. 0 is its centre",
	 // A ROUTE'S SPAN IS ONE UNIT, as Murmuration's Motion values' (the range is a drag window, not a domain).
	 .zones = 0, .modSpan = 1.0, .gateControl = kClackMaterialControl,
	 .gateMask = (1u << static_cast<unsigned>(ClackKind::Bell)) | kClackTwistBit, .shortName = "Bell", .ownCell = true},
	{.key = "marble_clack_click", .name = "Marble Run Clack Click",
	 .min = -kClackCoordMax, .max = kClackCoordMax, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Number,
	 .names = {}, .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Click: one high, very short partial; its value moves it lower or higher. Turning it on walks through click ticks coloured differently — brighter, stretched, "
	            "ringing longer, a little higher — and how hard each landing ticks on the ramp. 0 is its centre",
	 // A ROUTE'S SPAN IS ONE UNIT, as Murmuration's Motion values' (the range is a drag window, not a domain).
	 .zones = 0, .modSpan = 1.0, .gateControl = kClackMaterialControl,
	 .gateMask = (1u << static_cast<unsigned>(ClackKind::Click)) | kClackTwistBit, .shortName = "Click", .ownCell = true},
	{.key = "marble_clack_chime", .name = "Marble Run Clack Chime",
	 .min = -kClackCoordMax, .max = kClackCoordMax, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Number,
	 .names = {}, .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Chime: two partials almost in tune; its value beats them slow or fast. Turning it on walks through chime ticks coloured differently — brighter, stretched, "
	            "ringing longer, a little higher — and how hard each landing ticks on the ramp. 0 is its centre",
	 // A ROUTE'S SPAN IS ONE UNIT, as Murmuration's Motion values' (the range is a drag window, not a domain).
	 .zones = 0, .modSpan = 1.0, .gateControl = kClackMaterialControl,
	 .gateMask = (1u << static_cast<unsigned>(ClackKind::Chime)) | kClackTwistBit, .shortName = "Chime", .ownCell = true},
	{.key = "marble_clack_stone", .name = "Marble Run Clack Stone",
	 .min = -kClackCoordMax, .max = kClackCoordMax, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Number,
	 .names = {}, .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Stone: a low thump, pebbles knocking; its value rings it short or long. Turning it on walks through stone ticks coloured differently — brighter, stretched, "
	            "ringing longer, a little higher — and how hard each landing ticks on the ramp. 0 is its centre",
	 // A ROUTE'S SPAN IS ONE UNIT, as Murmuration's Motion values' (the range is a drag window, not a domain).
	 .zones = 0, .modSpan = 1.0, .gateControl = kClackMaterialControl,
	 .gateMask = (1u << static_cast<unsigned>(ClackKind::Stone)) | kClackTwistBit, .shortName = "Stone", .ownCell = true},
	{.key = "marble_clack_tin", .name = "Marble Run Clack Tin",
	 .min = -kClackCoordMax, .max = kClackCoordMax, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Number,
	 .names = {}, .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Tin: a tinny rattle, three crowded partials; its value moves it lower or higher. Turning it on walks through tin ticks coloured differently — brighter, stretched, "
	            "ringing longer, a little higher — and how hard each landing ticks on the ramp. 0 is its centre",
	 // A ROUTE'S SPAN IS ONE UNIT, as Murmuration's Motion values' (the range is a drag window, not a domain).
	 .zones = 0, .modSpan = 1.0, .gateControl = kClackMaterialControl,
	 .gateMask = (1u << static_cast<unsigned>(ClackKind::Tin)) | kClackTwistBit, .shortName = "Tin", .ownCell = true},
	{.key = "marble_clack_twist", .name = "Marble Run Clack Twist",
	 .min = -kClackCoordMax, .max = kClackCoordMax, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Number,
	 .names = {}, .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Twist: every marble its own material, each ringing at that material's own value. At 0 all eight come round "
	            "evenly; turning it deals more of some and none of others. It keeps turning, never the same twice",
	 .zones = 0, .modSpan = 1.0, .gateControl = kClackMaterialControl, .gateMask = kClackTwistBit, .shortName = "Twist"},
	{.key = "marble_clack_var", .name = "Marble Run Clack Var",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How different each marble's tick is: higher or lower and ringing longer or shorter, fixed when it drops, "
	            "so a pile-up is a scatter of tones. 0: every marble alike", .shortName = "C. Var"},
	{.key = "marble_obstacle_kind", .name = "Marble Run Obstacle",
	 .min = 0.0, .max = static_cast<double>(kObstacleKinds - 1), .def = 0.0, .stepped = true, .unit = fx::ParamUnit::Choice,
	 .names = kObstacleKindNames, .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "What is on the track: Gaps the marbles drop through, Bumpers that throw them back, Ramp Var — each ramp its "
	            "own slope — Gravity, or Twist, a mix of them all. Each keeps its own value; Amount is how much", .shortName = "Obstacle", .modeCell = true},
	{.key = "marble_obstacle_gaps", .name = "Marble Run Gaps",
	 .min = -kKindCoordMax, .max = kKindCoordMax, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Number,
	 .names = {}, .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Gaps: holes in the ramps that a marble drops straight through to the ramp below; its value sets how many and where. It keeps turning, never the same twice",
	 .zones = 0, .modSpan = 1.0, .gateControl = kObstacleKindControl,
	 .gateMask = (1u << static_cast<unsigned>(ObstacleKind::Gaps)) | kObstacleTwistBit, .shortName = "Gaps", .ownCell = true},
	{.key = "marble_obstacle_bumpers", .name = "Marble Run Bumpers",
	 .min = -kKindCoordMax, .max = kKindCoordMax, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Number,
	 .names = {}, .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Bumpers: posts at the ramps' ends that throw a marble back up for another pass, each throw shorter, so it rattles quicker and quieter into a buzz like a coin settling, then falls off; its value sets how far and how fast they fade. It keeps turning, never the same twice",
	 .zones = 0, .modSpan = 1.0, .gateControl = kObstacleKindControl,
	 .gateMask = (1u << static_cast<unsigned>(ObstacleKind::Bumpers)) | kObstacleTwistBit, .shortName = "Bumpers", .ownCell = true},
	{.key = "marble_obstacle_ramp_var", .name = "Marble Run Ramp Var",
	 .min = -kKindCoordMax, .max = kKindCoordMax, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Number,
	 .names = {}, .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Ramp Var: each ramp its own slope; its value picks which are steeper. It keeps turning, never the same twice",
	 .zones = 0, .modSpan = 1.0, .gateControl = kObstacleKindControl,
	 .gateMask = (1u << static_cast<unsigned>(ObstacleKind::RampVar)) | kObstacleTwistBit, .shortName = "Ramp Var", .ownCell = true},
	{.key = "marble_obstacle_gravity", .name = "Marble Run Gravity",
	 .min = -kKindCoordMax, .max = kKindCoordMax, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Number,
	 .names = {}, .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Gravity: every fall, bounce and roll stretched or squeezed; its value walks from floaty at 0 to heavy. It keeps turning, never the same twice",
	 .zones = 0, .modSpan = 1.0, .gateControl = kObstacleKindControl,
	 .gateMask = (1u << static_cast<unsigned>(ObstacleKind::Gravity)) | kObstacleTwistBit, .shortName = "Gravity", .ownCell = true},
	{.key = "marble_obstacle_twist", .name = "Marble Run Obstacle Twist",
	 .min = -kKindCoordMax, .max = kKindCoordMax, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Number,
	 .names = {}, .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Twist: every obstacle at once, each shaped by its own value. At 0 all four are in; turning it walks "
	            "through combinations of them. It keeps turning, never the same twice",
	 .zones = 0, .modSpan = 1.0, .gateControl = kObstacleKindControl, .gateMask = kObstacleTwistBit, .shortName = "Twist"},
	{.key = "marble_obstacle_amount", .name = "Marble Run Obstacle Amount",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How much of the obstacle: wider gaps, harder bumpers, more different ramps, stronger gravity. 0: none",
	 .shortName = "Amount"},
	{.key = "marble_space", .name = "Marble Run Space",
	 .min = 0.0, .max = static_cast<double>(kSpaceKinds - 1), .def = 0.0, .stepped = true, .unit = fx::ParamUnit::Choice,
	 .names = kSpaceKindNames, .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Where the run is: Depth — lower ramps further away — Spread, Binaural, Echo, or Twist, a mix of them all. "
	            "Each keeps its own value; Amount is how much", .shortName = "Space", .modeCell = true},
	{.key = "marble_space_depth", .name = "Marble Run Depth",
	 .min = -kKindCoordMax, .max = kKindCoordMax, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Number,
	 .names = {}, .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Depth: lower ramps further away, quieter and darker; its value shares the distance between the two. It keeps turning, never the same twice",
	 .zones = 0, .modSpan = 1.0, .gateControl = kSpaceKindControl,
	 .gateMask = (1u << static_cast<unsigned>(SpaceKind::Depth)) | kSpaceTwistBit, .shortName = "Depth", .ownCell = true},
	{.key = "marble_space_spread", .name = "Marble Run Spread",
	 .min = -kKindCoordMax, .max = kKindCoordMax, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Number,
	 .names = {}, .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Spread: each marble rolls its own line across the field; its value deals the lines. It keeps turning, never the same twice",
	 .zones = 0, .modSpan = 1.0, .gateControl = kSpaceKindControl,
	 .gateMask = (1u << static_cast<unsigned>(SpaceKind::Spread)) | kSpaceTwistBit, .shortName = "Spread", .ownCell = true},
	{.key = "marble_space_binaural", .name = "Marble Run Binaural",
	 .min = -kKindCoordMax, .max = kKindCoordMax, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Number,
	 .names = {}, .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Binaural: a head between the speakers — a marble off to one side reaches the far ear a little later and duller, as on headphones — and on half its bounces is knocked a bit sideways, its sound gliding about the head as it decays; its value sets the head's width, how dark its shadow and where it bounces. It keeps turning, never the same twice",
	 .zones = 0, .modSpan = 1.0, .gateControl = kSpaceKindControl,
	 .gateMask = (1u << static_cast<unsigned>(SpaceKind::Binaural)) | kSpaceTwistBit, .shortName = "Binaural", .ownCell = true},
	{.key = "marble_space_echo", .name = "Marble Run Echo",
	 .min = -kKindCoordMax, .max = kKindCoordMax, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Number,
	 .names = {}, .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Echo: a short room the marbles ring in; its value sizes the room and how long it rings. It keeps turning, never the same twice",
	 .zones = 0, .modSpan = 1.0, .gateControl = kSpaceKindControl,
	 .gateMask = (1u << static_cast<unsigned>(SpaceKind::Echo)) | kSpaceTwistBit, .shortName = "Echo", .ownCell = true},
	{.key = "marble_space_twist", .name = "Marble Run Space Twist",
	 .min = -kKindCoordMax, .max = kKindCoordMax, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Number,
	 .names = {}, .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Twist: every space at once, each shaped by its own value. At 0 all four are in; turning it walks through "
	            "combinations of them. It keeps turning, never the same twice",
	 .zones = 0, .modSpan = 1.0, .gateControl = kSpaceKindControl, .gateMask = kSpaceTwistBit, .shortName = "Twist"},
	{.key = "marble_space_amount", .name = "Marble Run Space Amount",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How much of the space: further, wider, more bend, more room. 0: none", .shortName = "Amount"},
	{.key = "marble_hp_wet", .name = "Marble Run HP Wet",
	 .min = fx::kWetHighpassLog2Min, .max = fx::kWetHighpassLog2Max, .def = fx::kWetHighpassLog2Min, .stepped = false,
	 .unit = fx::ParamUnit::LogHertz, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Highpass the marbles, after them and inside the mix — keeps the bouncing out of the low end. At the "
	            "bottom, off", .shortName = "HP Wet"},
	{.key = "marble_sub_thru", .name = "Marble Run Sub Thru",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = true, .unit = fx::ParamUnit::Choice, .names = kOffOnNames,
	 .modulatable = false, .offsetsMayLeaveRange = false,
	 .tooltip = "Gives back from the dry signal what HP Wet took away, so the low end stays whole at any Mix; inactive while HP "
	            "Wet is at its bottom, where there is no filter, and at Mix 0", .shortName = "Sub Thru"},
	{.key = "marble_mix", .name = "Marble Run Mix",
	 .min = 0.0, .max = 1.0, .def = 0.35, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Dry to marbles"},
	{.key = "marble_seed", .name = "Marble Run Seed",
	 .min = 0.0, .max = 9999.0, .def = 1.0, .stepped = true, .unit = fx::ParamUnit::Number, .names = {},
	 .modulatable = false, .offsetsMayLeaveRange = false,
	 .tooltip = "Which wobble — the same seed bounces the same way every time the patch plays"},
};

static_assert(std::size(kParamDescs) == static_cast<size_t>(Param::kCount));

//--------------------------------------------------------------------------------------------------//
// WHAT A PATCH STORES — the settings only.                                                            //
//--------------------------------------------------------------------------------------------------//

struct Settings {
	bool enabled = true;
	bool feedHits = true;
	bool feedClock = false;
	bool feedNotes = false;
	float trig = 0.0f;
	int rate = static_cast<int>(kDefaultRate);
	bool poisson = false;
	float size = static_cast<float>(kSizeLog2Default);
	bool sync = false;
	float height = static_cast<float>(kHeightLog2Default);
	int heightBeats = static_cast<int>(kDefaultHeightDivision);
	float bounce = 0.5f;
	float bounceVar = 0.0f;
	float spin = 0.0f;
	float wobble = 0.0f;
	int levels = 3;
	float slope = kSlopeDefault;
	float rumble = 0.0f;
	float width = 0.7f;
	float clack = 0.0f;
	int clackMaterial = 0;
	std::array<float, kClackKindCount> clackValues {}; ///< each material's own value, by `ClackKind`, Twist's last
	float clackVar = 0.0f;
	int obstacleKind = 0;
	std::array<float, kObstacleKinds> obstacleValues {}; ///< by `ObstacleKind`, Twist's last
	float obstacleAmount = 0.0f;
	int spaceKind = 0;
	std::array<float, kSpaceKinds> spaceValues {}; ///< by `SpaceKind`, Twist's last
	float spaceAmount = 0.0f;
	float hpWet = static_cast<float>(fx::kWetHighpassLog2Min);
	bool subThru = false;
	float mix = 0.35f;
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

//--------------------------------------------------------------------------------------------------//
// WHAT THE ENGINE PUBLISHES — the track, for the card's picture.                                     //
//--------------------------------------------------------------------------------------------------//

/// THE READINGS, published once a block: the drops so far, the clacks so far and the Trig's fires so far (each mod
/// 65536), then for every slot its ramp (-1: empty, kMaxLevels: in the cup), how far along it the marble is (0..1), and
/// how high above it (0 on the ramp .. 1 the fall's top).
enum class Reading : size_t { DropSeq, ClackSeq, TrigSeq, Slots, kCount = Slots + 3 * kSlots };
inline constexpr size_t kSlotLevel = 0;
inline constexpr size_t kSlotAlong = 1;
inline constexpr size_t kSlotHeight = 2;
static_assert(static_cast<size_t>(Reading::kCount) <= 224, "the readings store holds 224 values per device");

extern const device::AudioOps kAudioOps;
extern const device::TextOps kTextOps;
extern const device::NoteOps kNoteOps;

inline constexpr device::Descriptor kDescriptor {
	.traits = kTraits,
	.params = kParamDescs,
	.outputs = {},
	.audio = &kAudioOps,
	// A LISTENER ON THE NOTE ROAD, for Notes: a played note drops a marble (`fx/note_onsets.h`).
	.notes = &kNoteOps,
	.text = &kTextOps,
	.category = device::Category::TimeSpace,
};

} // namespace feathers::fx::marble
