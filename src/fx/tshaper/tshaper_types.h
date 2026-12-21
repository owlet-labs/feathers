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

#include <array>
#include <cmath>
#include <cstddef>

//--------------------------------------------------------------------------------------------------//
// THE TRANSIENT SHAPER — attack, pump and sustain shaped by envelope followers, one set per channel.  //
//--------------------------------------------------------------------------------------------------//
//
// WHAT IT IS: a transient shaper in the Dynamics category, in the family of the classic two-knob tools
// (Kilohearts' Transient Shaper is the reference for the control SET: Attack, Pump, Sustain, Clip). Three
// one-pole followers run on every sample and each shapes the passing signal with its own gain law around
// unity:
//
//     attackGain  = fast^a     a from the Attack amount   (-2..+2 octaves of gain travel)
//     pumpGain    = pumpEnv^p  p from the Pump amount     (0..-2: it only ever takes gain away)
//     sustainGain = slow^s     s from the Sustain amount  (-2..+2 octaves)
//     out = x · (1 - mix + mix · attackGain · pumpGain · sustainGain), optionally soft-clipped to ±1
//
// THE AMOUNTS ARE BIPOLAR AROUND UNITY, which is the shape a hand expects from these controls: at centre
// each exponent is exactly 0, its gain is exactly 1 for every envelope value, and THE NEUTRAL PATCH IS EXACTLY
// DRY at any Mix — a claim the tests check against an independent restatement, not against itself. Attack up
// lifts onsets, down presses them; Sustain likewise for the body; Pump is one-ended by nature (it attenuates
// what follows a transient to make the transient stand out WITHOUT raising the peak), so its centre is no
// pump at all and its travel runs one way only.
//
// THE FOLLOWERS' TIME CONSTANTS ARE FIXED, not knobs: a fast detector (~3 ms) for onsets, a slow one (~150 ms)
// for the body, and a pump detector that snaps open on a hit and droops closed over ~80 ms. What Kilohearts
// sells as "Speed" is here the house answer to the same problem — a control whose meaning changes with the
// source stays out of the declaration until something measures what a hand actually wants (the honesty rule's
// own lesson: an evocative name for an unmeasured region is a promise the sound may not keep).
//
// THE DETECTORS ARE PER CHANNEL (Comp's L/R detector road): a transient panned left shapes the left alone.
// The followers' state is NOT part of the saved patch: audio buffers are not persisted, and where a follower
// stands is not audible in a restored patch.
//
// NO TAIL, NO LATENCY: every state is a one-pole with a floor — anything under kEnvelopeFloor (-100 dBFS) is
// flushed to exactly 0, the `dsp::compander` discipline — so after a burst the output reaches exact silence and
// the device may sleep. The gain laws are pure functions of the envelope; there is nothing else to decay.
//
// NOT HERE, BY DECISION: sidechain detection (Feathers has Sidechain Inject and Follower as devices of their
// own, and a transient shaper that reads the plugin's sidechain would be a second place for that idea to live);
// per-voice operation (device.h's rule: a device that has not implemented a per-voice road must not claim one —
// it sits on the summed bus like Inject).

namespace feathers::fx::tshaper {

//--------------------------------------------------------------------------------------------------//
// THE CONTROLS.                                                                                   //
//--------------------------------------------------------------------------------------------------//

enum class Param : int {
	Enabled,
	Amount,  ///< master scale on ALL three exponents: 0 = exactly dry at any Mix, 1 = full travel
	Attack,  ///< bipolar amount around unity: the fast follower's gain exponent
	Pump,    ///< bipolar amount around unity: the pump follower's gain exponent
	Sustain, ///< bipolar amount around unity: the slow follower's gain exponent
	Clip,    ///< soft-clip the output to ±1 (Off/On)
	Mix,     ///< dry to shaped, 0..1
	AttackTime,  ///< log2(seconds): the fast follower's time constant
	PumpTime,    ///< log2(seconds): the pump follower's release
	SustainTime, ///< log2(seconds): the slow follower's time constant
	kCount,
};

inline constexpr const char* kOffOnNames[] = { "Off", "On" };

/// THE GAIN TRAVEL EACH BIPOLAR AMOUNT REACHES AT ITS EXTREMES, as a power of two: ±2 octaves is ±12 dB. At
/// centre the exponent is exactly 0 and the gain exactly 1; at an end the envelope's level is raised or pressed
/// by that much. Pump runs one way only — 0 at its bottom (no pump), -kShapingOctaves at its top.
inline constexpr double kShapingOctaves = 2.0;

/// THE FOLLOWERS' FLOOR: under it the envelope is exactly 0, so silence ends in exact zero and never parks in
/// the denormals (`dsp::compander`'s discipline, -100 dBFS).
inline constexpr float kEnvelopeFloor = 1.0e-5f;

/// THE PER-LAW GAIN CEILING: a NEGATIVE exponent on the floor amplifies without bound — (1e-5)^-2 is 1e10 per law,
/// and three laws multiply past any sane output. The house contract (test_fx_devices.cpp's extreme-settings sweep)
/// requires |out| < 1e6 with an input peaking at 4.0: C³ · 4 < 1e6 needs C ≤ 62, so the ceiling is 32 (+30 dB per
/// law, product ≤ 3.3e4, output ≤ 1.3e5 — seven-fold headroom under the bound). It bites ONLY in the divergent
/// regime (an envelope far below unity under a negative exponent); at and above unity the laws are untouched, so
/// the musical claim — ±kShapingOctaves of travel around the knobs' centres — is unchanged. The clamp is on the
/// UPPER end only: an attenuating law (a positive exponent pressing a sub-unity envelope) stays exactly as written.
inline constexpr float kGainCeiling = 32.0f;

/// THE FOLLOWERS' TIME CONSTANTS, in seconds — the DEFAULTS of the three timing knobs below. The fast one tracks
/// an onset's shape; the slow one rides the body; the pump one snaps open on a hit and droops closed between hits.
inline constexpr double kFastSeconds = 0.003;
inline constexpr double kSlowSeconds = 0.150;
inline constexpr double kPumpReleaseSeconds = 0.080;

/// THE TIMING KNOBS' TRAVEL, in log2(seconds) — Comp's convention (`comp_types.h`): the control's value IS
/// log2 of the time, and **THE BOTTOM OF THE RANGE MEANS NO TIME AT ALL** (device.h's LogSeconds rule: the card
/// prints "off" there and the DSP must be instant there too). Each follower's travel is one decade below and one
/// above its default, so the default sits at the centre of the knob: Attack 0.3 ms..30 ms (default 3 ms), Pump
/// 8 ms..800 ms (default 80 ms), Sustain 15 ms..1.5 s (default 150 ms).
inline constexpr double kFastLog2Min = -11.702749878828293; // log2(0.0003)
inline constexpr double kFastLog2Max = -5.058893689053568;  // log2(0.03)
inline constexpr double kPumpLog2Min = -6.965784284662087;  // log2(0.008)
inline constexpr double kPumpLog2Max = -0.3219280948873623; // log2(0.8)
inline constexpr double kSustainLog2Min = -6.058893689053568; // log2(0.015)
inline constexpr double kSustainLog2Max = 0.5849625007211562; // log2(1.5)

/// A LOG2-SECONDS CONTROL'S VALUE AS A TIME, WITH ITS MINIMUM MEANING NONE — `comp_types.h`'s `timeSeconds`,
/// the same rule: at or under the minimum the follower is instant (its step is 1, it rides the level exactly).
[[nodiscard]] inline double timeSeconds(float log2Seconds, double minSeconds) noexcept {
	const double s = std::exp2(static_cast<double>(log2Seconds));
	return s <= minSeconds * (1.0 + 1e-6) ? 0.0 : s;
}

/// THE THREE FOLLOWER TIMES A SETTINGS TRIPLE MEANS, in seconds — the pure claim about what the timing knobs
/// do, out here where a test can restate it. 0 means instant.
struct Times {
	double fast = kFastSeconds;
	double pumpRelease = kPumpReleaseSeconds;
	double slow = kSlowSeconds;
};
[[nodiscard]] inline Times timesOf(float attackTime, float pumpTime, float sustainTime) noexcept {
	return { timeSeconds(attackTime, std::exp2(kFastLog2Min)), timeSeconds(pumpTime, std::exp2(kPumpLog2Min)),
	         timeSeconds(sustainTime, std::exp2(kSustainLog2Min)) };
}

/// THE CLIP STAGE'S KNEE: the house soft-clip curve's (`fx/dyn/clip_curve.h`) — identity below 1-knee, a tanh
/// shoulder to ±1 above it. A knee of a quarter keeps a bus carrying this stage honest until it nears the ceiling.
inline constexpr float kClipKnee = 0.25f;

/// THE GAIN EXPONENT A BIPOLAR AMOUNT MEANS: +kShapingOctaves at the bottom, -kShapingOctaves at the top,
/// exactly 0 at centre — linear in the control's own units. ALL THREE amounts read this way now (Pump included):
/// up boosts its phase, down presses it, centre does nothing. The sign is NEGATED on purpose: the gain law is
/// env^exponent and a real signal's envelope sits BELOW unity, where a positive exponent ATTENUATES (0.5² = 0.25) —
/// so "up boosts" for an audible signal means up drives the exponent toward MINUS kShapingOctaves. The MASTER
/// amount scales every exponent toward unity: at 0 all exponents are exactly 0 (the patch is dry), at 1 they travel
/// the full ±kShapingOctaves.
[[nodiscard]] constexpr double bipolarExponent(double amount) noexcept {
	return -kShapingOctaves * (2.0 * std::clamp(amount, 0.0, 1.0) - 1.0);
}

/// THE GAIN A FOLLOWER'S ENVELOPE EARNS: env^exponent, with the envelope floored so silence is exactly silent
/// and the power never sees a zero. Exponent 0 gives exactly 1 for every envelope — the neutral patch's claim.
[[nodiscard]] float gainOf(float envelope, double exponent) noexcept;

inline constexpr const char* kTags[] = { "dynamics", "transient", "fx" };

inline constexpr device::Traits kTraits {
	.tag = "tshp",
	.name = "Transient Shaper",
	.hasCard = true,
	// The card is hand-written (`tshaper_card.h`): the three amounts as a graph beside their knobs. Every
	// control is on it, so an expanded view would be its complement and therefore empty.
	.hasExpanded = false,
	.perVoiceControl = -1, // no per-voice road is implemented, so none is claimed (device.h's rule)
	.enableControl = static_cast<int>(Param::Enabled),
	.amountControl = -1,
	.faceControls = 0, // all of them
	.tags = kTags,
	.retiredKeys = {},
};

/// EVERY ROW BY FIELD NAME. The keys are new with the device; a key is never reused.
inline constexpr fx::ParamDesc kParamDescs[] = {
	{.key = "tshp_enabled", .name = "Transient Shaper Enabled",
	 .min = 0.0,
	 .max = 1.0,
	 .def = 1.0,
	 .stepped = true,
	 .unit = fx::ParamUnit::Choice,
	 .names = kOffOnNames,
	 .modulatable = true,
	 .offsetsMayLeaveRange = false,
	 .tooltip = "Bypass — off removes the transient shaper from the chain"},
	{.key = "tshp_amount", .name = "Transient Shaper Amount",
	 .min = 0.0,
	 .max = 1.0,
	 .def = 1.0, // full travel: the master does not hold anything back by default
	 .stepped = false,
	 .unit = fx::ParamUnit::Percent,
	 .names = {},
	 .modulatable = true,
	 .offsetsMayLeaveRange = false,
	 .tooltip = "Scales all three shaping amounts: at 0 every exponent is unity (exactly dry), at 1 they travel the full range"},
	{.key = "tshp_attack", .name = "Transient Shaper Attack",
	 .min = 0.0,
	 .max = 1.0,
	 .def = 0.5, // centre of travel: exactly unity
	 .stepped = false,
	 .unit = fx::ParamUnit::Percent,
	 .names = {},
	 .modulatable = true,
	 .offsetsMayLeaveRange = false,
	 .centred = true,
	 .tooltip = "The transient: up lifts onsets above unity, down presses them, centre does nothing"},
	{.key = "tshp_pump", .name = "Transient Shaper Pump",
	 .min = 0.0,
	 .max = 1.0,
	 .def = 0.5, // centre of travel: exactly unity — pump is bipolar like its siblings now
	 .stepped = false,
	 .unit = fx::ParamUnit::Percent,
	 .names = {},
	 .modulatable = true,
	 .offsetsMayLeaveRange = false,
	 .centred = true,
	 .tooltip = "The dip right after each transient: up lifts what follows a hit, down presses it, centre does nothing"},
	{.key = "tshp_sustain", .name = "Transient Shaper Sustain",
	 .min = 0.0,
	 .max = 1.0,
	 .def = 0.5, // centre of travel: exactly unity
	 .stepped = false,
	 .unit = fx::ParamUnit::Percent,
	 .names = {},
	 .modulatable = true,
	 .offsetsMayLeaveRange = false,
	 .centred = true,
	 .tooltip = "The body: up lifts the sustained sound, down presses it, centre does nothing"},
	{.key = "tshp_clip", .name = "Transient Shaper Clip",
	 .min = 0.0,
	 .max = 1.0,
	 .def = 0.0,
	 .stepped = true,
	 .unit = fx::ParamUnit::Choice,
	 .names = kOffOnNames,
	 .modulatable = false,
	 .offsetsMayLeaveRange = false,
	 .tooltip = "Soft-clip the output to ±1 — a ceiling after a big Attack lift, not a loudness tool"},
	{.key = "tshp_mix", .name = "Transient Shaper Mix",
	 .min = 0.0,
	 .max = 1.0,
	 .def = 1.0,
	 .stepped = false,
	 .unit = fx::ParamUnit::Percent,
	 .names = {},
	 .modulatable = true,
	 .offsetsMayLeaveRange = false,
	 .tooltip = "Dry to shaped. At the neutral patch every Mix is exactly the dry signal"},
	{.key = "tshp_attack_time", .name = "Transient Shaper Attack Time",
	 .min = kFastLog2Min,
	 .max = kFastLog2Max,
	 .def = -8.380821783940931, // log2(0.003): the centre of its own travel
	 .stepped = false,
	 .unit = fx::ParamUnit::LogSeconds,
	 .names = {},
	 .modulatable = true,
	 .offsetsMayLeaveRange = false,
	 .tooltip = "How fast the transient detector rides the input — off at the bottom is instant"},
	{.key = "tshp_pump_time", .name = "Transient Shaper Pump Time",
	 .min = kPumpLog2Min,
	 .max = kPumpLog2Max,
	 .def = -3.643856189774725, // log2(0.08): the centre of its own travel
	 .stepped = false,
	 .unit = fx::ParamUnit::LogSeconds,
	 .names = {},
	 .modulatable = true,
	 .offsetsMayLeaveRange = false,
	 .tooltip = "How long the pump's dip lasts after each transient — off at the bottom is instant"},
	{.key = "tshp_sustain_time", .name = "Transient Shaper Sustain Time",
	 .min = kSustainLog2Min,
	 .max = kSustainLog2Max,
	 .def = -2.736965594166206, // log2(0.15): the centre of its own travel
	 .stepped = false,
	 .unit = fx::ParamUnit::LogSeconds,
	 .names = {},
	 .modulatable = true,
	 .offsetsMayLeaveRange = false,
	 .tooltip = "How fast the body detector rides the sustained level — off at the bottom is instant"},
};

static_assert(std::size(kParamDescs) == static_cast<size_t>(Param::kCount));

//--------------------------------------------------------------------------------------------------//
// WHAT A PATCH STORES — the settings only; a follower's state is not audio that persists.              //
//--------------------------------------------------------------------------------------------------//

struct Settings {
	bool enabled = true;
	float amount = 1.0f; ///< master scale on all exponents: 0 = dry, 1 = full travel
	float attack = 0.5f; ///< bipolar amount, centre of travel: unity
	float pump = 0.5f;   ///< bipolar amount, centre of travel: unity (was one-ended; the key is unchanged)
	float sustain = 0.5f; ///< bipolar amount, centre of travel: unity
	bool clip = false;
	float mix = 1.0f;
	/// log2(seconds), as the control stores it — `timeSeconds` turns each into a time; the bottom of each
	/// range is instant (device.h's LogSeconds rule). The defaults are the constants above.
	float attackTime = static_cast<float>(std::log2(static_cast<double>(kFastSeconds)));
	float pumpTime = static_cast<float>(std::log2(static_cast<double>(kPumpReleaseSeconds)));
	float sustainTime = static_cast<float>(std::log2(static_cast<double>(kSlowSeconds)));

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

/// THE SETTINGS' THREE TIMES AS SECONDS — `timesOf` over the stored log2 values. The engine reads this; a test
/// restates it from the knob positions without going through the render.
[[nodiscard]] inline Times timesOf(const Settings& s) noexcept {
	return timesOf(s.attackTime, s.pumpTime, s.sustainTime);
}

/// THE THREE EXPONENTS A SETTINGS TRIPLE MEANS — the pure claim about what the numbers do, out here where a
/// test can restate it independently of the render. The master AMOUNT scales all three exponents toward unity:
/// at 0 every exponent is exactly 0 (dry), at 1 they are the full ±kShapingOctaves from their own knobs.
struct Shaping {
	double attackExponent = 0.0;
	double pumpExponent = 0.0;
	double sustainExponent = 0.0;
};
[[nodiscard]] constexpr Shaping shapingOf(float amount, float attack, float pump, float sustain) noexcept {
	const double master = std::clamp(static_cast<double>(amount), 0.0, 1.0);
	return { master * bipolarExponent(attack), master * bipolarExponent(pump), master * bipolarExponent(sustain) };
}

extern const device::AudioOps kAudioOps;

inline constexpr device::Descriptor kDescriptor {
	.traits = kTraits,
	.params = kParamDescs,
	.outputs = {},
	.audio = &kAudioOps,
	.category = device::Category::Dynamics,
};

} // namespace feathers::fx::tshaper