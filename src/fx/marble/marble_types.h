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
	Feed,        ///< what drops a marble: Hits, Clock, Both, or the Trig alone (`Feed`)
	Trig,        ///< the house Trig (`mod/trig.h`): a rise drops a marble, whatever Feed says
	Rate,        ///< the clock's step, a musical division (Clock and Both only)
	Size,        ///< log2(seconds): how long a slice each marble carries
	Sync,        ///< Off/On: Height is a musical division instead of a time
	Height,      ///< log2(seconds): the fall onto each ramp, drop to first landing (Sync off)
	HeightBeats, ///< the fall as a musical division (Sync on)
	Bounce,      ///< 0..1: the restitution, kMinRestitution .. kMaxRestitution
	Spin,        ///< cents per landing, -kMaxSpinCents .. kMaxSpinCents
	Wobble,      ///< 0..1: how unevenly the marbles bounce and roll
	Levels,      ///< 1..kMaxLevels ramps
	Slope,       ///< 0..1: how steep the ramps are — the roll's speed
	Rumble,      ///< 0..1: how loud a rolling marble chatters
	Width,       ///< 0..1: how far the ramps reach across the stereo field
	Clack,       ///< 0..1: how loud marbles that meet are; at 0 they pass through each other
	HpWet,       ///< log2(Hz): the marbles' highpass, after them and inside the mix (`fx/wet_highpass.h`); bottom off
	SubThru,     ///< Off/On: give back from the dry what HP Wet took
	Mix,         ///< dry to marbles, 0..1
	Seed,        ///< the wobble's random stream
	kCount,
};

inline constexpr const char* kOffOnNames[] = { "Off", "On" };

/// THE TRIG DROPS A MARBLE UNDER EVERY FEED (Sample & Hold's rule for its clock), so the pad drops one by hand on any of
/// them; `Trig` as the Feed means the Trig and nothing else — a sequencer's or a modulator's drops alone.
enum class Feed : int { Hits, Clock, Both, Trig, kCount };
inline constexpr const char* kFeedNames[] = { "Hits", "Clock", "Both", "Trig" };
inline constexpr int16_t kFeedControl = static_cast<int16_t>(Param::Feed);
inline constexpr uint32_t kClockFeeds = (1u << static_cast<unsigned>(Feed::Clock)) | (1u << static_cast<unsigned>(Feed::Both));
inline constexpr int16_t kSyncControl = static_cast<int16_t>(Param::Sync);
inline constexpr uint32_t kSyncOff = 1u << 0;
inline constexpr uint32_t kSyncOn = 1u << 1;

/// THE FALL'S DIVISIONS: the house's list up to 1/2T — a fall of a bar is a second of silence before the first landing
/// at any tempo a hand plays at, and kMaxHeightSeconds holds it anyway.
inline constexpr size_t kHeightDivisionCount = 18;
static_assert(kHeightDivisionCount <= device::kDivisionCount);
inline constexpr std::span<const char* const> kHeightDivisionNames { device::kDivisionNames, kHeightDivisionCount };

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
/// A RAMP TAKES this long to roll at Slope 0 .. 1, geometric between.
inline constexpr double kRollSlowSeconds = 2.0;
inline constexpr double kRollFastSeconds = 0.2;
/// WHERE ON ITS RAMP A MARBLE LANDS, from the ramp's start.
inline constexpr double kLandAt = 0.06;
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

/// CLACK: two marbles on one ramp nearer than kMarbleWidth (of the ramp) and closing meet. Each rings a glassy tick: two
/// decaying partials, kClackHz x (kSizeReference / Size)^kClackSizeExponent and kClackRatio above, a T60 of
/// kClackT60, at Clack x kClackGain x the ramp's gain.
inline constexpr double kMarbleWidth = 0.04;
inline constexpr double kClackHz = 2600.0;
inline constexpr double kSizeReference = 0.080;
inline constexpr double kClackSizeExponent = 0.25;
inline constexpr double kClackRatio = 2.756;
inline constexpr double kClackT60 = 0.045;
inline constexpr double kClackGain = 0.35;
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

/// A CLACK's FIRST PARTIAL for a slice of `sizeSeconds`.
[[nodiscard]] inline double clackHzOf(double sizeSeconds) noexcept {
	return kClackHz * std::pow(kSizeReference / std::max(0.001, sizeSeconds), kClackSizeExponent);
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
// THE DESCRIPTOR.                                                                                  //
//--------------------------------------------------------------------------------------------------//

inline constexpr const char* kTags[] = { "delay", "stutter", "stereo", "fx" };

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
	.retiredKeys = {},
};

/// EVERY ROW BY FIELD NAME. The keys are new with the device; a key is never reused.
inline constexpr fx::ParamDesc kParamDescs[] = {
	{.key = "marble_enabled", .name = "Marble Run Enabled",
	 .min = 0.0, .max = 1.0, .def = 1.0, .stepped = true, .unit = fx::ParamUnit::Choice, .names = kOffOnNames,
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Bypass — off removes Marble Run from the chain"},
	{.key = "marble_feed", .name = "Marble Run Feed",
	 .min = 0.0, .max = static_cast<double>(static_cast<int>(Feed::kCount) - 1), .def = 0.0, .stepped = true,
	 .unit = fx::ParamUnit::Choice, .names = kFeedNames,
	 .modulatable = false, .offsetsMayLeaveRange = false,
	 .tooltip = "What drops a marble: Hits drops one on every hit you play, Clock one every Rate, Both does both, Trig only "
	            "the Trig. The Trig drops one under every Feed",
	 .shortName = "Feed"},
	mod::trigParamDesc("marble_trig", "Marble Run Trig",
	                   mod::trigTooltip<"Drops a marble when it rises — from a route, or a press on the pad — whatever Feed says.">()),
	{.key = "marble_rate", .name = "Marble Run Rate",
	 .min = 0.0, .max = static_cast<double>(device::kDivisionCount) - 1.0, .def = static_cast<double>(kDefaultRate),
	 .stepped = true, .unit = fx::ParamUnit::Choice, .names = device::kDivisionNames,
	 .modulatable = false, .offsetsMayLeaveRange = false,
	 .tooltip = "How often the clock drops a marble, on the song's grid",
	 .gateControl = kFeedControl, .gateMask = kClockFeeds, .shortName = "Rate"},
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
	 .min = 0.0, .max = 1.0, .def = 0.5, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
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
	 .tooltip = "How loud marbles are when they meet — a glassy tick, and each knocks the other on. 0: they pass through "
	            "each other"},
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
	int feed = static_cast<int>(Feed::Hits);
	float trig = 0.0f;
	int rate = static_cast<int>(kDefaultRate);
	float size = static_cast<float>(kSizeLog2Default);
	bool sync = false;
	float height = static_cast<float>(kHeightLog2Default);
	int heightBeats = static_cast<int>(kDefaultHeightDivision);
	float bounce = 0.5f;
	float spin = 0.0f;
	float wobble = 0.0f;
	int levels = 3;
	float slope = 0.5f;
	float rumble = 0.0f;
	float width = 0.7f;
	float clack = 0.0f;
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

inline constexpr device::Descriptor kDescriptor {
	.traits = kTraits,
	.params = kParamDescs,
	.outputs = {},
	.audio = &kAudioOps,
	.text = &kTextOps,
	.category = device::Category::TimeSpace,
};

} // namespace feathers::fx::marble
