/*
 * Copyright © 2026 Owlet Records
 *
 * This file is part of Feathers.
 *
 * Feathers is free software: you can redistribute it and/or modify it under the terms of the GNU
 * General Public License as published by the Free Software Foundation,
 * either version 3 of the License, or (at your option) any later version.
 *
 * Feathers is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 * without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with Feathers. If not, see
 * <https://www.gnu.org/licenses/>.
 */

#pragma once

#include "device/device.h"
#include "device/registry.h"
#include "device/tick_window.h"
#include "fx/chorus/chorus_math.h"
#include "fx/fx_tenant.h"
#include "fx/wet_highpass.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

//--------------------------------------------------------------------------------------------------//
// THE CHORUS.                                                                                        //
//--------------------------------------------------------------------------------------------------//
//
// ONE DEVICE, THREE MODES. Chorus is two swept taps per ear, Ensemble is three to six taps per ear spaced a golden-ratio cycle apart, and Wide is
// a small, slow, opposite-polarity wet that widens the image without a swirl. Each ear has its own line and LFO; Offset puts the ears' LFOs apart.
//
//     in L,R --+--------------------------------------------------------> dry ------------------+
//              +--> [line L, line R] --> N taps per ear (delay = Delay * (1 + 0.5 Depth lfo))     |
//                       taps lean across the ears by Width --> [HP, LP] --> Mono safe --> Mix ----+--> out
//                  ^                                           |
//                  +----------------- Feedback ----------------+
//
// **THE DELAY SWEEPS BY HALF OF DEPTH EACH WAY**: delay = Delay x (1 + Depth/2 x lfo), so at full Depth the line runs from half to one and a half
// times Delay and never reaches zero.
//
// **WIDE IS ONE WET SIGNAL**, made from the input's mid, added to the left ear and subtracted from the right: the wet's mono sum is exactly zero, so
// folding to mono returns the dry whatever Mix is. Width, Offset and Mono safe have nothing to do there and are gated off.
//
// **MONO SAFE TRADES THE WET'S MID FOR THE DRY'S** (`monoSafeWet`): the stereo side of the wet is kept, and the mono fold carries `(1 - a)` of the wet
// and `a` of the dry. At 0 (or off) the stage is not run.
//
// **THE PHASE IS DERIVED, NEVER STORED.** On a playing transport the LFO phase is the song position's (a tempo division, or seconds at the Rate) held by
// `device::TransportLock`, so a seek reproduces it; otherwise it runs from a phase the Seed names. Drift is a hash of (seed, cycle), so it too is the same
// on every load. Nothing here is saved but the controls, and the Seed is one of them.
//
// **THE TAIL**: the lines are cleared once everything written to them has been below `kSilenceFloor` for a whole line, so the output reaches exact zero
// and the host may sleep. Latency 0: the dry is never delayed.

namespace feathers::fx::chorus {

inline constexpr const char* kDeviceName = "Chorus";

enum class Param : int {
	Enabled,
	Mode,
	/// 2..6 taps per ear (the Ensemble's count); the label is the count.
	Voices,
	Delay,
	Depth,
	Rate,
	Sync,
	Shape,
	Seed,
	Width,
	/// The ears' LFO phases apart, degrees.
	Offset,
	Feedback,
	Hp,
	Lp,
	Mix,
	MonoSafeOn,
	MonoSafe,
	/// ONE INSTANCE PER SOUNDING NOTE, its sweep phase offset by the note's own (architecture, not a setting: not modulatable).
	Poly,
	/// What restarts the sweep: Free, Retrigger, Once, Off (`Retrig`). Appended.
	Retrig,
	kCount,
};
inline constexpr size_t kParamCount = static_cast<size_t>(Param::kCount);

inline constexpr const char* kOffOnNames[] = { "Off", "On" };
inline constexpr const char* kModeNames[] = { "Chorus", "Ensemble", "Wide" };
inline constexpr const char* kShapeNames[] = { "Sine", "Triangle", "Drift" };
inline constexpr const char* kRetrigNames[] = { "Free", "Retrigger", "Once", "Off" };
static_assert(std::size(kRetrigNames) == static_cast<size_t>(Retrig::kCount));
inline constexpr const char* kVoiceNames[] = { "2", "3", "4", "5", "6" };
static_assert(std::size(kVoiceNames) == kMaxTaps - 1);

/// SYNC: "Hz" (the Rate knob), then every tempo division, built from the division table as the Phaser's list is.
inline constexpr size_t kSyncChoiceCount = 1 + device::kDivisionCount;
constexpr std::array<const char*, kSyncChoiceCount> makeSyncNames() {
	std::array<const char*, kSyncChoiceCount> out {};
	out[0] = "Hz";
	for (size_t i = 0; i < device::kDivisionCount; ++i) {
		out[1 + i] = device::kDivisionNames[i];
	}
	return out;
}
inline constexpr auto kSyncNames = makeSyncNames();
static_assert(kSyncChoiceCount <= 32, "a gate mask is 32 bits");
/// A SAVED PATCH SAYS "Free": the first entry was renamed (it reads "Hz" now, since it means use the Rate knob), and a Choice is stored by its label.
inline constexpr device::ChoiceAlias kSyncAliases[] = { { "Free", "Hz" } };
[[nodiscard]] constexpr bool isSynced(uint32_t sync) noexcept {
	return sync != 0 && sync < kSyncChoiceCount;
}
/// The division a synced choice names, in beats; 0 for Hz (the Rate knob).
[[nodiscard]] constexpr double syncDivisionBeats(uint32_t sync) noexcept {
	return isSynced(sync) ? device::kDivisionBeats[sync - 1] : 0.0;
}

// THE RANGES. Hz and seconds are stored as their log2, as every frequency and time here is.
inline constexpr double kDelayLog2Min = -9.380821783940931;   // 1.5 ms
inline constexpr double kDelayLog2Max = -5.058893689053569;   // 30 ms
inline constexpr double kDelayLog2Default = -6.380821783940931; // 12 ms
inline constexpr double kRateLog2Min = -4.321928094887363;     // 0.05 Hz
inline constexpr double kRateLog2Max = 3.0;                    // 8 Hz
inline constexpr double kRateLog2Default = -0.736965594166206; // 0.6 Hz
inline constexpr double kHpLog2Min = fx::kWetHighpassLog2Min;   // 20 Hz: no filter
inline constexpr double kHpLog2Max = 10.965784284662087;       // 2 kHz
inline constexpr double kHpLog2Default = 6.643856189774725;    // 100 Hz
inline constexpr double kLpLog2Min = 9.965784284662087;        // 1 kHz
inline constexpr double kLpLog2Max = 14.287712379549449;       // 20 kHz: no filter
inline constexpr double kSeedMax = 999.0;
/// HOW CLOSE TO AN END A FILTER IS AND STILL OFF (the engine bypasses the stage there, the readout says so).
inline constexpr double kFilterEndSlack = 1.0e-4;
inline constexpr float kFeedbackMax = 0.5f;

struct Settings {
	bool enabled = true;
	Mode mode = Mode::Chorus;
	/// The Voices choice index: 0 is two taps.
	int voices = 2;
	/// log2 seconds.
	float delayLog2 = static_cast<float>(kDelayLog2Default);
	float depth = 0.35f;
	float rateLog2 = static_cast<float>(kRateLog2Default);
	uint32_t sync = 0;
	Shape shape = Shape::Sine;
	uint32_t seed = 1;
	float width = 0.7f;
	float offsetDegrees = 90.0f;
	float feedback = 0.0f;
	float hpLog2 = static_cast<float>(kHpLog2Default);
	float lpLog2 = static_cast<float>(kLpLog2Max);
	float mix = 0.5f;
	bool monoSafeOn = false;
	float monoSafe = 0.5f;
	bool poly = false;
	Retrig retrig = Retrig::Free;

	friend bool operator==(const Settings&, const Settings&) = default;
};

using Row = std::array<float, kParamCount>;
Settings stateOf(const Row& row, size_t fieldsPresent);
Row rowOf(const Settings& settings);

[[nodiscard]] constexpr bool hpOff(double log2Hz) noexcept {
	return log2Hz <= kHpLog2Min + kFilterEndSlack;
}
[[nodiscard]] constexpr bool lpOpen(double log2Hz) noexcept {
	return log2Hz >= kLpLog2Max - kFilterEndSlack;
}

inline constexpr const char* kTags[] = { "chorus", "ensemble", "modulation", "fx" };

inline constexpr fx::TenantTraits kTraits {
	.tag = "CHOR",
	.name = kDeviceName,
	.hasCard = true,
	.hasExpanded = true,
	.perVoiceControl = static_cast<int>(Param::Poly),
	.enableControl = static_cast<int>(Param::Enabled),
	.tags = kTags,
	// SCHEMA 2: the Seed range narrowed from 65535 to 999 (the range other seeds here use, and one a sweep that walks a stepped control can afford). A stored seed
	// above 999 clamps to it; every seed from 0 to 999 keeps its meaning, so the migration is the identity.
	.schema = 2,
	// ITS OUTPUTS ARE THE AUDIO ROAD'S (the sweep values come from its process calls), so it does not sit in the modulator strip, and under Poly a voice is stereo for it.
	.outputsFromAudio = true,
	.perVoiceStereoOut = true,
};

inline constexpr int16_t kModeControl = static_cast<int16_t>(Param::Mode);
inline constexpr int16_t kSyncControl = static_cast<int16_t>(Param::Sync);
inline constexpr int16_t kShapeControl = static_cast<int16_t>(Param::Shape);
/// WHICH MODES READ A CONTROL, as the gate masks name them (bit i = the Mode choice i).
inline constexpr uint32_t kEnsembleOnly = 0b010u;
inline constexpr uint32_t kNotWide = 0b011u;

inline constexpr device::ParamDesc kParamDescs[] = {
    {.key = "chorus_enabled", .name = "Chorus Enabled", .min = 0.0, .max = 1.0, .def = 1.0, .stepped = true, .unit = device::Unit::Choice,
     .names = kOffOnNames, .modulatable = true, .tooltip = "Whether the chorus is in the chain"},
    {.key = "chorus_mode", .name = "Chorus Mode", .min = 0.0, .max = 2.0, .def = 0.0, .stepped = true, .unit = device::Unit::Choice,
     .names = kModeNames,
     .tooltip = "Chorus: two swept taps per ear. Ensemble: three to six taps per ear, their sweeps a golden-ratio cycle apart, so no two are ever in step. "
                "Wide: a small, slow wet added to one ear and taken from the other, which widens the image and sums to nothing in mono",
     .shortName = "Mode"},
    {.key = "chorus_voices", .name = "Chorus Voices", .min = 0.0, .max = 4.0, .def = 2.0, .stepped = true, .unit = device::Unit::Choice,
     .names = kVoiceNames, .tooltip = "How many taps each ear has in Ensemble mode. The other modes have two",
     .gateControl = kModeControl, .gateMask = kEnsembleOnly, .shortName = "Voices"},
    {.key = "chorus_delay", .name = "Chorus Delay", .min = kDelayLog2Min, .max = kDelayLog2Max, .def = kDelayLog2Default, .stepped = false,
     .unit = device::Unit::LogSeconds, .names = {}, .modulatable = true, .offsetsMayLeaveRange = false,
     .tooltip = "The taps' centre delay, from 1.5 ms to 30 ms. Short is thin and fast, long is a doubling. Each tap sweeps by half of Depth either way around it",
     .shortName = "Delay", .stereo = true},
    {.key = "chorus_depth", .name = "Chorus Depth", .min = 0.0, .max = 1.0, .def = 0.35, .stepped = false, .unit = device::Unit::Percent,
     .names = {}, .modulatable = true, .offsetsMayLeaveRange = false,
     .tooltip = "How far each tap's delay sweeps, as a share of Delay: at 100% it runs from half of Delay to one and a half times it. Wider sweeps bend the pitch more",
     .shortName = "Depth", .stereo = true},
    {.key = "chorus_rate", .name = "Chorus Rate", .min = kRateLog2Min, .max = kRateLog2Max, .def = kRateLog2Default, .stepped = false,
     .unit = device::Unit::LogHertz, .names = {}, .modulatable = true, .offsetsMayLeaveRange = false,
     .tooltip = "How fast the sweep runs. With Sync on a tempo division the division sets the rate instead",
     .gateControl = kSyncControl, .gateMask = 0b1u, .shortName = "Rate"},
    {.key = "chorus_sync", .name = "Chorus Sync", .min = 0.0, .max = static_cast<double>(kSyncChoiceCount - 1), .def = 0.0, .stepped = true,
     .unit = device::Unit::Choice, .names = kSyncNames,
     .tooltip = "Hz runs the sweep at Rate. A tempo division locks one cycle to that many beats of the song, so the sweep is where the song says it is "
                "wherever the playhead is dropped",
     .shortName = "Sync", .choiceAliases = kSyncAliases},
    {.key = "chorus_shape", .name = "Chorus Shape", .min = 0.0, .max = 2.0, .def = 0.0, .stepped = true, .unit = device::Unit::Choice,
     .names = kShapeNames,
     .tooltip = "The sweep's shape. Sine and Triangle are steady. Drift wanders: a new random target every cycle, smoothly joined, "
                "the same wander for the same Seed",
     .shortName = "Shape"},
    {.key = "chorus_seed", .name = "Chorus Seed", .min = 0.0, .max = kSeedMax, .def = 1.0, .stepped = true, .unit = device::Unit::Number,
     .names = {}, .tooltip = "Which wander Drift plays, and where the sweep starts when nothing locks it to the song. The same seed is the same sound on every load",
     .gateControl = kShapeControl, .gateMask = 0b100u, .shortName = "Seed"},
    {.key = "chorus_width", .name = "Chorus Width", .min = 0.0, .max = 1.0, .def = 0.7, .stepped = false, .unit = device::Unit::Percent,
     .names = {}, .modulatable = true, .offsetsMayLeaveRange = false,
     .tooltip = "How far the taps lean across the stereo field: 0 keeps each ear's taps on that ear, 100% sends the last tap all the way to the other",
     .gateControl = kModeControl, .gateMask = kNotWide, .shortName = "Width"},
    {.key = "chorus_offset", .name = "Chorus Offset", .min = -180.0, .max = 180.0, .def = 90.0, .stepped = false, .unit = device::Unit::Number,
     .names = {}, .modulatable = true, .offsetsMayLeaveRange = false,
     .tooltip = "How far the left and right sweeps are apart, in degrees of a cycle: 0 sweeps both ears together, 180 sets them opposite",
     .gateControl = kModeControl, .gateMask = kNotWide, .shortName = "Offset", .stereo = true, .suffix = "deg"},
    {.key = "chorus_feedback", .name = "Chorus Feedback", .min = -static_cast<double>(kFeedbackMax), .max = static_cast<double>(kFeedbackMax), .def = 0.0,
     .stepped = false, .unit = device::Unit::Percent, .names = {}, .modulatable = true, .offsetsMayLeaveRange = false,
     .tooltip = "How much of the wet goes back into the line. Positive rings, negative rings with the polarity turned over; small amounts thicken, large ones comb",
     .centred = true, .shortName = "Feedback"},
    {.key = "chorus_hp", .name = "Chorus HP", .min = kHpLog2Min, .max = kHpLog2Max, .def = kHpLog2Default, .stepped = false,
     .unit = device::Unit::LogHertz, .names = {}, .modulatable = true, .offsetsMayLeaveRange = false,
     .tooltip = "A highpass on the wet, so the low end is not swept. At the bottom there is no filter",
     .shortName = "HP", .offAtEnd = -1},
    {.key = "chorus_lp", .name = "Chorus LP", .min = kLpLog2Min, .max = kLpLog2Max, .def = kLpLog2Max, .stepped = false,
     .unit = device::Unit::LogHertz, .names = {}, .modulatable = true, .offsetsMayLeaveRange = false,
     .tooltip = "A lowpass on the wet, to darken the doubling. At the top there is no filter", .shortName = "LP"},
    {.key = "chorus_mix", .name = "Chorus Mix", .min = 0.0, .max = 1.0, .def = 0.5, .stepped = false, .unit = device::Unit::Percent,
     .names = {}, .modulatable = true, .offsetsMayLeaveRange = false,
     .tooltip = "Dry against wet. In Wide the wet is added to the dry rather than traded for it", .shortName = "Mix"},
    {.key = "chorus_monosafe_on", .name = "Chorus Mono Safe On", .min = 0.0, .max = 1.0, .def = 0.0, .stepped = true, .unit = device::Unit::Choice,
     .names = kOffOnNames, .modulatable = true,
     .tooltip = "Whether Mono safe is in force. Off, the wet is left exactly as it is",
     .gateControl = kModeControl, .gateMask = kNotWide, .shortName = "Mono safe"},
    {.key = "chorus_monosafe", .name = "Chorus Mono Safe", .min = 0.0, .max = 1.0, .def = 0.5, .stepped = false, .unit = device::Unit::Percent,
     .names = {}, .modulatable = true, .offsetsMayLeaveRange = false,
     .tooltip = "Trades the wet's centre for the dry's, so the notches a chorus cuts when the mix is folded to mono fill in: at 100% the mono fold is the dry alone, "
                "and the wet's stereo difference, which is where the width is, is left as it was. Wide already sums to the dry in mono",
     .gateControl = kModeControl, .gateMask = kNotWide, .shortName = "Mono safe"},
    {.key = "chorus_poly", .name = "Chorus Poly", .min = 0.0, .max = 1.0, .def = 0.0, .stepped = true, .unit = device::Unit::Choice, .names = kOffOnNames,
     .tooltip = "Off, one chorus runs on the whole signal. On, every sounding note gets its own, its sweep started a golden-ratio step from the others' by the note, so a chord is a stack of "
                "independently moving voices and not one sweep on the sum. Costs one chorus per note",
     .shortName = "Poly"},
    {.key = "chorus_retrig", .name = "Chorus Retrig", .min = 0.0, .max = 3.0, .def = 0.0, .stepped = true, .unit = device::Unit::Choice, .names = kRetrigNames,
     .tooltip = "What restarts the sweep. Free runs on, locked to the song while it plays. Retrigger restarts it at each note. Once runs one cycle from a note and holds. "
                "Off holds it still, so Delay is the delay and a modulator can move it by hand. Under Poly each note's own chorus restarts at that note",
     .shortName = "Retrig"},
};

static_assert(std::size(kParamDescs) == kParamCount);

/// EVERY DEFAULT PINNED TO THE DESCRIPTOR.
namespace detail {
[[nodiscard]] constexpr float defOf(Param p) {
	return static_cast<float>(kParamDescs[static_cast<size_t>(p)].def);
}
} // namespace detail
static_assert(Settings {}.delayLog2 == detail::defOf(Param::Delay));
static_assert(Settings {}.depth == detail::defOf(Param::Depth));
static_assert(Settings {}.rateLog2 == detail::defOf(Param::Rate));
static_assert(Settings {}.width == detail::defOf(Param::Width));
static_assert(Settings {}.offsetDegrees == detail::defOf(Param::Offset));
static_assert(Settings {}.feedback == detail::defOf(Param::Feedback));
static_assert(Settings {}.hpLog2 == detail::defOf(Param::Hp));
static_assert(Settings {}.lpLog2 == detail::defOf(Param::Lp));
static_assert(Settings {}.mix == detail::defOf(Param::Mix));
static_assert(Settings {}.monoSafe == detail::defOf(Param::MonoSafe));
static_assert(static_cast<float>(Settings {}.seed) == detail::defOf(Param::Seed));

/// WHAT THE DEVICE PUBLISHES, IN THIS ORDER, once per process call: the sweep's base phase (cycles, 0..1, at the last tick's start), the correlation of the
/// two output channels over about 300 ms (-1..1: the mono fold's health, 1 is mono-compatible and 0 and below is a fold that thins out), and whether anything has
/// sounded in that window (0 or 1; a silent correlation is not a reading).
enum class Reading : size_t { BasePhase, Correlation, Heard, kCount };
inline constexpr size_t kReadingCount = static_cast<size_t>(Reading::kCount);

extern const device::AudioOps kAudioOps;
/// Delay prints in milliseconds all the way down, Lp's top as "open", Rate with the decimals a slow sweep needs.
extern const device::TextOps kTextOps;
/// THE SWEEP AS MODULATION: tap 1's bipolar LFO value per ear, by index into `kOutputs`. **PER VOICE** under Poly: each note's instance publishes its own (the note's phase is in it).
enum class Out : size_t { SweepL, SweepR, kCount };
inline constexpr device::SourceDesc kOutputs[] = {
	{ .key = "chorus_sweep_l", .name = "Sweep L", .bipolar = true, .perVoice = true },
	{ .key = "chorus_sweep_r", .name = "Sweep R", .bipolar = true, .perVoice = true },
};
static_assert(std::size(kOutputs) == static_cast<size_t>(Out::kCount));
extern const device::ModOps kModOps;

/// TEST ONLY — what the engine is running, as of the last control tick: the LFO's base phase (cycles, wrapped) at the tick's start, an ear's tap's LFO value
/// and delay in samples at the tick's END (where the delay ramp arrives), how many taps an ear has, the smoothed mono-safe amount, and whether the lines
/// have been cleared for silence.
[[nodiscard]] double basePhaseForTest(const void* storage);
[[nodiscard]] double tapLfoForTest(const void* storage, int ear, int tap);
[[nodiscard]] float tapDelayForTest(const void* storage, int ear, int tap);
[[nodiscard]] int tapCountForTest(const void* storage);
[[nodiscard]] float monoSafeNowForTest(const void* storage);
[[nodiscard]] bool flushedForTest(const void* storage);

inline constexpr device::Descriptor kDescriptor {
	.traits = kTraits,
	.params = kParamDescs,
	.outputs = kOutputs,
	.audio = &kAudioOps,
	.mod = &kModOps,
	.text = &kTextOps,
	.category = device::Category::ModulationFx,
};

} // namespace feathers::fx::chorus
