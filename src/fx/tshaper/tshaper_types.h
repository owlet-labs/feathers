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
// (Kilohearts' Transient Shaper is the reference for the control SET: Attack, Pump, Sustain, Clip).
//
// **EACH PHASE IS DRIVEN BY A RATIO BETWEEN TWO FOLLOWERS, NEVER BY AN ABSOLUTE LEVEL.** Four followers run on
// every sample, all on the rectified input:
//
//     held   instant rise, held for kHoldSeconds, then a short release — the signal's own peak level
//     onset  rises toward `held` over the Attack Time, falls with it instantly
//     pump   instant rise to `held`, releases over the Pump Time
//     body   instant rise to `held`, releases over the Sustain Time
//
//     attackRatio  = held / onset   > 1 only while a hit is RISING (onset lags it)
//     pumpRatio    = pump / held    > 1 only once the signal falls faster than the pump releases: the early tail
//     sustainRatio = body / pump    > 1 only once the pump has released further than the body: the late tail
//     phaseGain    = clamp(ratio, 1, kMaxRatio) ^ exponent,  exponent = master · (2·amount - 1)  (-1..+1)
//     out = x · (1 - mix + mix · attackGain · pumpGain · sustainGain), optionally soft-clipped to ±1
//
// WHY RATIOS: the earlier law raised each follower's ABSOLUTE level to a power, and all three followers are
// non-zero through the whole of a hit — so Sustain bent the attack, Attack bent the tail, and the result depended
// on how loud the input was. A ratio is exactly 1 on any steady signal (the hold keeps `held`, `pump` and `body`
// at the same peak through a waveform's cycles) and is the same at every input level, so a knob acts ONLY in its
// own phase and a steady tone passes at unity whatever the knobs say. Pump and Sustain PARTITION the tail:
// pumpRatio · sustainRatio = body / held, so with Pump and Sustain set alike the device is one tail shaper, and
// turning one up never double-counts the other's share. (A Pump Time longer than the Sustain Time leaves the
// sustain ratio at 1: the pump then owns the whole tail. That is the knobs' own statement, not a fault.)
//
// THE AMOUNTS ARE BIPOLAR AROUND UNITY: at centre each exponent is exactly 0 and its gain exactly 1, so THE
// NEUTRAL PATCH IS EXACTLY DRY at any Mix. Up boosts its phase, down cuts it, by up to kMaxRatio (±12 dB) each.
// The master Amount scales all three exponents: 0 is exactly dry.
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

/// THE MOST A PHASE'S RATIO COUNTS FOR: a ratio is clamped to 1..kMaxRatio before its exponent is taken, so each
/// phase moves the gain by at most ±12 dB (4 = +12.04 dB) at a full knob. The clamp is also what keeps the first
/// sample of a hit out of silence finite: `onset` starts at zero there, and the unclamped ratio would be infinite.
inline constexpr float kMaxRatio = 4.0f;

/// THE FOLLOWERS' FLOOR: under it an envelope is exactly 0, so silence ends in exact zero and never parks in
/// the denormals (`dsp::compander`'s discipline, -100 dBFS). A ratio whose numerator is under it is exactly 1.
inline constexpr float kEnvelopeFloor = 1.0e-5f;

/// THE PEAK DETECTOR'S HOLD: after any new peak, `held` stays put this long before it releases. It must outlast
/// half a period of the lowest tone the device should treat as steady (rectified, a 42 Hz sine peaks every 12 ms),
/// or `held` droops between a bass note's peaks and the pump and sustain ratios rise on a note that is not decaying.
inline constexpr double kHoldSeconds = 0.012;

/// THE PEAK DETECTOR'S RE-ARM: a peak within this fraction of `held` (-0.45 dB) restarts the hold without moving
/// `held`. A sampled tone's peaks fall short of its true peak by a varying amount — up to 17% at 9 kHz, 48 kHz —
/// and a hold re-armed only by a peak AT OR ABOVE `held` runs out between them: measured on a model of this
/// detector, +2.2 dB of pump-and-sustain gain on a steady 61.7 Hz sine at 0.99, none at 0.95 from 41 Hz to 9 kHz.
inline constexpr float kRearmFraction = 0.95f;

/// THE PEAK DETECTOR'S RELEASE once the hold has run out: short, so `held` follows a decaying hit closely and the
/// tail ratios measure how far the slower followers trail it. It decays FROM ITS OWN VALUE, never toward the
/// instantaneous |x|: released toward |x| it dived into every trough of the waveform and snapped back at the next
/// peak, which wobbled the tail ratios at the waveform's own rate (measured on a model: 0.28 dB per sample on a
/// decaying chord under full Pump; 0.03 dB decaying from itself, with the tail smoothing below).
inline constexpr double kPeakReleaseSeconds = 0.005;

/// THE TAIL PHASES' GAIN SMOOTHING: Pump's and Sustain's gains each pass a one-pole of this time before they reach
/// the audio. A tail is tens of milliseconds long at the least, so 3 ms costs it nothing, and it irons out what is
/// left of the detector's cycle-to-cycle stepping. Attack is NOT smoothed: its whole phase is a few milliseconds.
/// A gain of exactly 1 smooths to exactly 1, so the neutral patch and a steady tone are untouched by it.
inline constexpr double kTailSmoothSeconds = 0.003;

/// THE FOLLOWERS' TIME CONSTANTS, in seconds — the DEFAULTS of the three timing knobs below: how long `onset` takes
/// to catch a rising hit (the length of the attack phase), and how fast `pump` and `body` release after one.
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

/// THE GAIN EXPONENT A BIPOLAR AMOUNT MEANS: -1 at the bottom, +1 at the top, exactly 0 at centre — linear in the
/// control's own units. Every ratio is >= 1, so a positive exponent BOOSTS its phase and a negative one cuts it:
/// up is louder, the direction a hand expects.
[[nodiscard]] constexpr double bipolarExponent(double amount) noexcept {
	return 2.0 * std::clamp(amount, 0.0, 1.0) - 1.0;
}

/// THE RATIO A PHASE READS: numerator over denominator, exactly 1 when the numerator is under the floor (silence
/// has no phase), the denominator floored so a hit out of silence is finite. Clamping to 1..kMaxRatio is
/// `gainOf`'s, not this function's, so a test can see the raw ratio.
[[nodiscard]] float ratioOf(float numerator, float denominator) noexcept;

/// THE GAIN A PHASE'S RATIO EARNS: clamp(ratio, 1, kMaxRatio)^exponent. Exponent 0 gives exactly 1 for every
/// ratio — the neutral patch's claim — and so does a ratio of 1 for every exponent: a steady signal is untouched.
[[nodiscard]] float gainOf(float ratio, double exponent) noexcept;

inline constexpr const char* kTags[] = { "dynamics", "transient", "fx" };

inline constexpr device::Traits kTraits {
	.tag = "tshp",
	.name = "Transient Shaper",
	.hasCard = true,
	// The card is hand-written (`tshaper_card.h`): the gain over a reference hit as a graph above the knobs. Every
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
	 .tooltip = "Scales all three shaping amounts: at 0 the shaper is exactly dry, at 1 each phase travels its full ±12 dB"},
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
	 .tooltip = "The onset of each hit: up boosts it, down softens it, centre does nothing"},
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
	 .tooltip = "The early tail just after each hit: up lifts it, down ducks it for a pumping feel, centre does nothing"},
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
	 .tooltip = "The late tail: up lifts the ring-out, down tightens it, centre does nothing"},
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
	 .tooltip = "How long the onset phase lasts after each hit begins — off at the bottom leaves Attack nothing to shape"},
	{.key = "tshp_pump_time", .name = "Transient Shaper Pump Time",
	 .min = kPumpLog2Min,
	 .max = kPumpLog2Max,
	 .def = -3.643856189774725, // log2(0.08): the centre of its own travel
	 .stepped = false,
	 .unit = fx::ParamUnit::LogSeconds,
	 .names = {},
	 .modulatable = true,
	 .offsetsMayLeaveRange = false,
	 .tooltip = "How fast the early tail hands over to the late tail — shorter moves the pump phase closer to the hit"},
	{.key = "tshp_sustain_time", .name = "Transient Shaper Sustain Time",
	 .min = kSustainLog2Min,
	 .max = kSustainLog2Max,
	 .def = -2.736965594166206, // log2(0.15): the centre of its own travel
	 .stepped = false,
	 .unit = fx::ParamUnit::LogSeconds,
	 .names = {},
	 .modulatable = true,
	 .offsetsMayLeaveRange = false,
	 .tooltip = "How long the late tail is measured over — longer reaches further into the ring-out"},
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
/// test can restate it independently of the render. The master AMOUNT scales all three: at 0 every exponent is
/// exactly 0 (dry), at 1 they are their knobs' full -1..+1.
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