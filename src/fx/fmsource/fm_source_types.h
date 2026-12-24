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

#include "dsp/wavetable_builtin.h"
#include "fx/fmsource/fm_warp.h"

#include "device/device.h"
#include "device/registry.h"
#include "dsp/fm_sample_view.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// FM SOURCE — one slot's oscillator as a rack device: a Basic Shapes oscillator, a Noise or a Sub sine (the three kinds of an FM slot), added to what passes.
//
// **THE FM ENGINE AS A RACK, FIRST STEP.** An FM slot is a chain; the first device in it makes the sound, and this is that device. It plays through the same voice kernels the FM
// engine does (`fmx::Voice`, one slot of it), so a lone Basic, Noise or Sub here is the engine's slot to the bit. Nothing here modulates yet: the audio routes between slots
// (FM, AM and ring into a slot from a later one) come with the holder of the four chains. A slot with no source device is Off, and costs nothing.
//
// **ONE DEVICE WITH A KIND SWITCH, NOT THREE** (the noise device's precedent): each kind's own controls are gated on Kind, so a card hides what the other kinds would read.
// Level reads in every kind. Poly on (the default) runs one per voice, so the oscillator follows the note's pitch and starts with it.

namespace feathers::fx::wavetable {
/// THE IMPORTED TABLE'S BODY (fx/wavetable/wavetable_user.cpp): nothing when there is none. The Oscillator carries it whatever its kind (a table is user data).
extern const device::BodyOps kBodyOps;
} // namespace feathers::fx::wavetable

namespace feathers::fx::fmsource {

enum class Param : int {
	Enabled,
	Kind,
	/// BASIC SHAPES ONLY: the four shape proportions, the pitch against the note (semitones and cents) and where the cycle starts at each note.
	Sine,
	Triangle,
	Saw,
	Square,
	Coarse,
	Fine,
	/// EVERY KIND: how loud the slot is in what it adds (linear gain).
	Level,
	Phase,
	/// NOISE ONLY: low is dark rumble, high is bright hiss.
	Color,
	/// SUB ONLY: at the note, an octave below, or two below.
	Octave,
	/// THE ARCHITECTURE SWITCH: one per voice, or one on the bus (`Traits::perVoiceControl`).
	Poly,
	/// BASIC SHAPES ONLY: WHOLE OCTAVES AND WHOLE SEMITONES against the note, beside Coarse and Fine (appended: a key names a control, its place in this list is not stored). The oscillator's pitch is 12 * octaves + semitones + Coarse + Fine / 100 semitones, once, in the one voice kernel.
	PitchOct,
	PitchSemi,
	/// THE TWO WARP SLOTS (see fm_warp.h): type, amount, input, variation each. Appended; the type and input are stepped and not modulatable (they are structure), the amount is. No type reads the variation yet.
	Warp1Type,
	Warp1Amount,
	Warp1In,
	Warp1Var,
	Warp2Type,
	Warp2Amount,
	Warp2In,
	Warp2Var,
	/// THE HARMONIC RATIO: the oscillator's frequency times RatioNum / RatioDen, on top of Octave, Semitones, Coarse and Fine (appended). Whole numbers, so 3/2 is a fifth that stays harmonic with the note.
	RatioNum,
	RatioDen,
	/// THE OSCILLATOR'S OWN STACK (appended): how many detuned copies it plays, how wide their fan is, how far apart they sit in the stereo field. The same units and law as the synth-wide stack.
	StackCount,
	StackDetune,
	StackSpread,
	/// WAVETABLE ONLY (appended): which table (stored by label; the last is the one imported from a WAV file), where along its frames, and the two switches (Remove Fundamental, Frame Normalize).
	Table,
	Position,
	RemoveFund,
	FrameNorm,
	/// SAMPLE ONLY (appended): the key the file plays at its own speed on, the part of it that plays (0..1 of the file) and whether it loops over that part. The file itself is the device's body (a pointer).
	SampleRoot,
	SampleStart,
	SampleEnd,
	SampleLoop,
	/// SAMPLE PLAYBACK (appended; step (iii)): Gated or One-shot; the loop's two points as shares of the region (Start..End); the seam crossfade as a share of the loop; the fades in and out;
	/// the speed (signed: below 0 reads backwards) and Reverse (turns the direction round); how far the pitch follows the key.
	SamplePlay,
	SampleLoopStart,
	SampleLoopEnd,
	SampleCrossfade,
	SampleFadeIn,
	SampleFadeOut,
	SampleSpeed,
	SampleReverse,
	SampleKeyFollow,
	/// PLAY STYLE (appended): Keyed (the note sets the pitch, Key Follow the amount), Fixed (the note is ignored; Ratio, Coarse, Fine, Octave and Semitones still apply), Raw (no pitch at all).
	SamplePlayStyle,
	/// OFFSET (appended): slides Start, End and the loop's points together by a share of the file (see `sampleOffsetShift`).
	SampleOffset,
	kCount,
};

enum class Kind : int { Basic, Noise, Sub, Wavetable, Sample, kCount };
inline constexpr const char* kKindNames[] = { "Basic Shapes", "Noise", "Sub", "Wavetable", "Sample" };
static_assert(std::size(kKindNames) == static_cast<size_t>(Kind::kCount));
/// THE TABLE CHOICE: the sixteen built-ins, then the table the user imported (stored by label, so the built-ins keep their places and a patch names its table).
inline constexpr int kImportedTable = ::feathers::wavetable::kBuiltinCount;
inline constexpr const char* kTableNames[kImportedTable + 1] = {
	"Shapes", "Harmonic Build-up", "Spectral Tilt", "Odd-Even", "Pulse Width", "Sync Sweep", "FM Index", "FM Ratio",
	"Formant Sweep", "Vowels", "Comb", "Fold", "Clip", "Partial Pairs", "Random Spectra", "Sub to Air", "Imported",
};
inline constexpr const char* kOctaveNames[] = { "Unison", "-1 oct", "-2 oct" };
inline constexpr const char* kOffOnNames[] = { "Off", "On" };
/// THE SAMPLE'S LOOP, stored by label: "On" (the switch it grew from) is Forward, so every patch saved with Loop on loops as it did.
inline constexpr const char* kSampleLoopNames[] = { "Off", "Forward", "Ping-pong" };
inline constexpr device::ChoiceAlias kSampleLoopAliases[] = { { "On", "Forward" } };
inline constexpr const char* kSamplePlayNames[] = { "Gated", "One-shot" };
/// THE SAMPLE'S PLAY STYLE, stored by label: Keyed is how the sample has always played (the note's pitch, scaled by Key Follow), Fixed ignores the note and keeps the pitch cells, Raw plays the file as it is.
inline constexpr const char* kSamplePlayStyleNames[] = { "Keyed", "Fixed", "Raw" };

/// THE RANGES, NAMED ONCE (the same numbers as the FM engine's slot controls).
inline constexpr double kCoarseMaxSemitones = 48.0;
inline constexpr double kFineMaxCents = 100.0;
inline constexpr double kPitchOctMax = 4.0;
inline constexpr double kPitchSemiMax = 12.0;
inline constexpr double kRatioMax = 32.0;
inline constexpr int kStackMax = 8;                   ///< the most parts an oscillator plays (the kernel's `fmx::kMaxParts`)
inline constexpr double kStackDetuneMaxCents = 50.0;  ///< the synth-wide Stack Detune's range, so an ear transfers

inline constexpr uint32_t kBit(int v) {
	return 1u << static_cast<uint32_t>(v);
}
inline constexpr int16_t kKindControl = static_cast<int16_t>(Param::Kind);
inline constexpr uint32_t kBasicOnly = kBit(static_cast<int>(Kind::Basic));
inline constexpr uint32_t kNoiseOnly = kBit(static_cast<int>(Kind::Noise));
inline constexpr uint32_t kSubOnly = kBit(static_cast<int>(Kind::Sub));
inline constexpr uint32_t kWavetableOnly = kBit(static_cast<int>(Kind::Wavetable));
inline constexpr uint32_t kSampleOnly = kBit(static_cast<int>(Kind::Sample));
/// The pitch boxes read in the two kinds that have a pitch of their own.
/// The warp types that read the Variation, as the gate mask of its choice (`kVariationTypes`).
inline constexpr uint32_t kWarpVariationTypes = kVariationTypes;
inline constexpr uint32_t kBasicOrWavetable = kBasicOnly | kWavetableOnly;
/// THE KINDS WITH A PITCH OF THEIR OWN (octaves, semitones, Coarse, Fine): a Sample's pitch is a Basic slot's, moved the same way.
inline constexpr uint32_t kPitchKinds = kBasicOrWavetable | kSampleOnly;

struct Settings {
	bool enabled = true;
	int kind = static_cast<int>(Kind::Basic);
	float sine = 1.0f;
	float triangle = 0.0f;
	float saw = 0.0f;
	float square = 0.0f;
	float coarse = 0.0f;
	float fine = 0.0f;
	float level = 1.0f;
	float phase = 0.0f;
	float color = 0.9f;
	/// An index into `kOctaveNames`: 0 unison, 1 an octave below.
	int octave = 1;
	bool poly = true;
	/// WHOLE OCTAVES AND SEMITONES (Basic Shapes), added to Coarse and Fine in the voice.
	int pitchOct = 0;
	int pitchSemi = 0;
	/// THE HARMONIC RATIO, num / den (each 1 to `kRatioMax`): the frequency is multiplied by it.
	int ratioNum = 1;
	int ratioDen = 1;
	/// THE STACK: parts (1 to `kStackMax`; taken at the note's start), the whole fan's width in cents, and the stereo spread 0..1.
	int stackCount = 1;
	float stackDetune = 10.0f;
	float stackSpread = 0.0f;
	/// THE WAVETABLE KIND: an index into `kTableNames`, the position along the table's frames (0..1), Remove Fundamental and Frame Normalize.
	int table = 0;
	float position = 0.0f;
	bool removeFund = false;
	bool frameNorm = true;
	/// THE SAMPLE KIND: the root key (MIDI note), the part that plays (0..1 of the file, an end at or before the start is the file's end) and Loop.
	int sampleRoot = 60;
	float sampleStart = 0.0f;
	float sampleEnd = 1.0f;
	/// THE PLAY AND THE LOOP: 0 Gated, 1 One-shot; the loop 0 Off, 1 Forward, 2 Ping-pong (its key the switch's, "On" read as Forward); the loop's points as shares of the note's latched Start .. End (0 and 1: the whole region, as Loop on plays today); the crossfade as a share of
	/// the loop (0..0.5); the fades as log2 seconds (the range's bottom is none; Fade Out's default is 2 ms, today's end fade); the speed (x, signed); Reverse; Key Follow 0..1 (1: today's).
	int samplePlay = 0;
	int sampleLoopMode = 0;
	float sampleLoopStart = 0.0f;
	float sampleLoopEnd = 1.0f;
	float sampleCrossfade = 0.0f;
	float sampleFadeIn = -11.0f;
	float sampleFadeOut = -8.965784284662087f;
	float sampleSpeed = 1.0f;
	bool sampleReverse = false;
	float sampleKeyFollow = 1.0f;
	int samplePlayStyle = 0; ///< 0 Keyed, 1 Fixed, 2 Raw
	float sampleOffset = 0.0f; ///< -1 .. 1, a share of the file the region slides by
	std::array<Warp, kWarpSlots> warp {};

	friend bool operator==(const Settings&, const Settings&) = default;
};

/// THE ROW: the serialized form of Settings, index-aligned with `Param`.
using Row = std::array<float, static_cast<size_t>(Param::kCount)>;

Settings stateOf(const Row& row, size_t fieldsPresent);
Row rowOf(const Settings& settings);

/// THE SEED OF A NOTE'S NOISE STREAM: the voice and the note's pitch name it (never anything incidental), so a note plays the same noise on every pass.
[[nodiscard]] uint32_t noiseSeedFor(size_t voice, float pitchSemitones);

inline constexpr const char* kTags[] = { "generator", "fm", "oscillator", "fm_native" };

inline constexpr device::Traits kTraits {
	.tag = "fmsrc",
	.name = "Oscillator",
	.hasCard = true,
	.hasExpanded = false,
	.perVoiceControl = static_cast<int>(Param::Poly),
	.enableControl = static_cast<int>(Param::Enabled),
	.tags = kTags,
	// A GENERATOR OFFERS A POST CHAIN AND NO FURNITURE: what it adds can be processed, not mixed.
	.siteLanes = device::Traits::SiteLanes::PostOnly,
	// IT MAKES A VOICE'S SOUND: a chain that owns its voices begins its voice stage here (`RackEngine::enableChainVoices`).
	.generator = true,
};

inline constexpr device::ParamDesc kParamDescs[] = {
    {.key = "fmsrc_enabled", .name = "Oscillator Enabled", .min = 0.0, .max = 1.0, .def = 1.0, .stepped = true,
     .unit = device::Unit::Choice, .names = kOffOnNames, .modulatable = true, .tooltip = "Whether the oscillator sounds"},
    {.key = "fmsrc_kind", .name = "Oscillator Kind", .min = 0.0, .max = static_cast<double>(Kind::kCount) - 1.0, .def = 0.0, .stepped = true,
     .unit = device::Unit::Choice, .names = kKindNames,
     .tooltip = "What this slot is: a Basic Shapes oscillator, Noise, a Sub sine, a Wavetable or a Sample. The controls that do not belong to the kind are hidden; their values are kept."},
    {.key = "fmsrc_sine", .name = "Oscillator Sine", .min = 0.0, .max = 1.0, .def = 1.0, .stepped = false,
     .unit = device::Unit::Percent, .names = {}, .modulatable = true,
     .tooltip = "How much sine is in the mix. The four shape knobs are proportions: each is its share of their total. In an FM lane with Poly on, a stereo modulation gives each ear its own mix, and the oscillator then counts as two in the note limit (the Stack box sets how many notes fit); a lane that is not per note reads the left one.",
     .gateControl = kKindControl, .gateMask = kBasicOnly,
     .stereo = true},
    {.key = "fmsrc_triangle", .name = "Oscillator Triangle", .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false,
     .unit = device::Unit::Percent, .names = {}, .modulatable = true,
     .tooltip = "How much triangle is in the mix: odd harmonics falling off steeply, soft and hollow. In an FM lane with Poly on, a stereo modulation gives each ear its own mix, and the oscillator then counts as two in the note limit (the Stack box sets how many notes fit); a lane that is not per note reads the left one.",
     .gateControl = kKindControl, .gateMask = kBasicOnly,
     .stereo = true},
    {.key = "fmsrc_saw", .name = "Oscillator Saw", .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false,
     .unit = device::Unit::Percent, .names = {}, .modulatable = true,
     .tooltip = "How much saw is in the mix: every harmonic, bright and buzzy. In an FM lane with Poly on, a stereo modulation gives each ear its own mix, and the oscillator then counts as two in the note limit (the Stack box sets how many notes fit); a lane that is not per note reads the left one.",
     .gateControl = kKindControl, .gateMask = kBasicOnly,
     .stereo = true},
    {.key = "fmsrc_square", .name = "Oscillator Square", .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false,
     .unit = device::Unit::Percent, .names = {}, .modulatable = true,
     .tooltip = "How much square is in the mix: odd harmonics only, hollow and reedy. In an FM lane with Poly on, a stereo modulation gives each ear its own mix, and the oscillator then counts as two in the note limit (the Stack box sets how many notes fit); a lane that is not per note reads the left one.",
     .gateControl = kKindControl, .gateMask = kBasicOnly,
     .stereo = true},
    {.key = "fmsrc_coarse", .name = "Oscillator Coarse", .min = -kCoarseMaxSemitones, .max = kCoarseMaxSemitones, .def = 0.0, .stepped = false,
     .unit = device::Unit::Number, .names = {}, .modulatable = true,
     .tooltip = "The oscillator's pitch against the note, in semitones. Whole ratios (12, 19 or 24 semitones are 2:1, 3:1 and 4:1) keep FM harmonic.",
     .gateControl = kKindControl, .gateMask = kPitchKinds, .centred = true},
    {.key = "fmsrc_fine", .name = "Oscillator Fine", .min = -kFineMaxCents, .max = kFineMaxCents, .def = 0.0, .stepped = false,
     .unit = device::Unit::Number, .names = {}, .modulatable = true,
     .tooltip = "A fine offset of the oscillator's pitch in cents, for detune and slow beating.",
     .gateControl = kKindControl, .gateMask = kPitchKinds, .centred = true},
    {.key = "fmsrc_level", .name = "Oscillator Level", .min = 0.0, .max = 1.0, .def = 1.0, .stepped = false,
     .unit = device::Unit::Percent, .names = {}, .modulatable = true,
     .tooltip = "How loud the oscillator is in what it adds (linear gain). At 0 nothing is added. In an FM lane with Poly on, a stereo modulation gives each ear its own level; a lane that is not per note reads the left one.",
     .stereo = true},
    {.key = "fmsrc_phase", .name = "Oscillator Start Phase", .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false,
     .unit = device::Unit::Percent, .names = {}, .modulatable = true,
     .tooltip = "Where in its cycle the oscillator starts at each note. Read when a note begins.",
     .gateControl = kKindControl, .gateMask = kBasicOnly},
    {.key = "fmsrc_color", .name = "Oscillator Color", .min = 0.0, .max = 1.0, .def = 0.9, .stepped = false,
     .unit = device::Unit::Percent, .names = {}, .modulatable = true,
     .tooltip = "The colour of the noise: low is dark rumble, high is bright hiss (white noise through a one-pole low-pass whose corner runs from 100 Hz to 20 kHz).",
     .gateControl = kKindControl, .gateMask = kNoiseOnly},
    {.key = "fmsrc_octave", .name = "Oscillator Octave", .min = 0.0, .max = 2.0, .def = 1.0, .stepped = true,
     .unit = device::Unit::Choice, .names = kOctaveNames,
     .tooltip = "Where the sub sits against the note: at it, an octave below, or two below.",
     .gateControl = kKindControl, .gateMask = kSubOnly},
    {.key = "fmsrc_poly", .name = "Oscillator Poly", .min = 0.0, .max = 1.0, .def = 1.0, .stepped = true,
     .unit = device::Unit::Choice, .names = kOffOnNames,
     .tooltip = "On: one per voice, following each note's pitch and starting with it. Off: one on the mix, at the held note's pitch"},
    {.key = "fmsrc_pitch_oct", .name = "Oscillator Octave Shift", .min = -kPitchOctMax, .max = kPitchOctMax, .def = 0.0, .stepped = true,
     .unit = device::Unit::Number, .names = {}, .modulatable = true,
     .tooltip = "The oscillator's pitch against the note in whole octaves. It adds to the semitones, Coarse and Fine: 12 semitones per octave.",
     .gateControl = kKindControl, .gateMask = kPitchKinds, .centred = true},
    {.key = "fmsrc_pitch_semi", .name = "Oscillator Semitones", .min = -kPitchSemiMax, .max = kPitchSemiMax, .def = 0.0, .stepped = true,
     .unit = device::Unit::Number, .names = {}, .modulatable = true,
     .tooltip = "The oscillator's pitch against the note in whole semitones. It adds to the octaves, Coarse and Fine; whole ratios (12, 19 or 24 semitones are 2:1, 3:1 and 4:1) keep FM harmonic.",
     .gateControl = kKindControl, .gateMask = kPitchKinds, .centred = true},
    {.key = "fmsrc_warp1_type", .name = "Oscillator Warp 1 Type", .min = 0.0, .max = kWarpTypeCount - 1, .def = 0.0, .stepped = true,
     .unit = device::Unit::Choice, .names = kWarpTypeNames,
     .tooltip = "What warp 1 does to this oscillator: Off, PM (the heard lane moves its phase), AM or RM (the heard lane scales or multiplies it)."},
    {.key = "fmsrc_warp1_amount", .name = "Oscillator Warp 1 Amount", .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false,
     .unit = device::Unit::Percent, .names = {}, .modulatable = true,
     .tooltip = "How much warp 1 applies; full is the type's top (PM: four cycles of phase at the modulator's full level). In an FM lane that plays per note, a stereo modulation gives each ear its own amount for the shaping warps (PM, AM and RM take one depth for both ears), and the oscillator then counts as two in the note limit (the Stack box sets how many notes fit); a lane that is not per note reads the left one.",
     .stereo = true},
    {.key = "fmsrc_warp1_in", .name = "Oscillator Warp 1 Input", .min = 0.0, .max = kWarpSourceCount - 1, .def = 0.0, .stepped = true,
     .unit = device::Unit::Choice, .names = kWarpSourceNames,
     .tooltip = "Which lane warp 1 listens to. Normal is the next lane; an oscillator hears only a later one (A hears B, C, D; B hears C, D; C hears D)."},
    {.key = "fmsrc_warp1_var", .name = "Oscillator Warp 1 Variation", .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false,
     .unit = device::Unit::Percent, .names = {}, .modulatable = true,
     .tooltip = "A second shape for the chosen warp, shown only where the warp has one. Fold: a bias that makes the fold lopsided. Clip: the softness of the knee. Hard sync: where the restarted read begins. Sync window: how long the fade before the restart is. At 0 every warp is its plain self.",
     .gateControl = static_cast<int16_t>(Param::Warp1Type), .gateMask = kWarpVariationTypes},
    {.key = "fmsrc_warp2_type", .name = "Oscillator Warp 2 Type", .min = 0.0, .max = kWarpTypeCount - 1, .def = 0.0, .stepped = true,
     .unit = device::Unit::Choice, .names = kWarpTypeNames,
     .tooltip = "What warp 2 does to this oscillator: Off, PM (the heard lane moves its phase), AM or RM (the heard lane scales or multiplies it)."},
    {.key = "fmsrc_warp2_amount", .name = "Oscillator Warp 2 Amount", .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false,
     .unit = device::Unit::Percent, .names = {}, .modulatable = true,
     .tooltip = "How much warp 2 applies; full is the type's top (PM: four cycles of phase at the modulator's full level). In an FM lane that plays per note, a stereo modulation gives each ear its own amount for the shaping warps (PM, AM and RM take one depth for both ears), and the oscillator then counts as two in the note limit (the Stack box sets how many notes fit); a lane that is not per note reads the left one.",
     .stereo = true},
    {.key = "fmsrc_warp2_in", .name = "Oscillator Warp 2 Input", .min = 0.0, .max = kWarpSourceCount - 1, .def = 0.0, .stepped = true,
     .unit = device::Unit::Choice, .names = kWarpSourceNames,
     .tooltip = "Which lane warp 2 listens to. Normal is the next lane; an oscillator hears only a later one (A hears B, C, D; B hears C, D; C hears D)."},
    {.key = "fmsrc_warp2_var", .name = "Oscillator Warp 2 Variation", .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false,
     .unit = device::Unit::Percent, .names = {}, .modulatable = true,
     .tooltip = "A second shape for the chosen warp, shown only where the warp has one. Fold: a bias that makes the fold lopsided. Clip: the softness of the knee. Hard sync: where the restarted read begins. Sync window: how long the fade before the restart is. At 0 every warp is its plain self.",
     .gateControl = static_cast<int16_t>(Param::Warp2Type), .gateMask = kWarpVariationTypes},
    {.key = "fmsrc_ratio_num", .name = "Oscillator Ratio Numerator", .min = 1.0, .max = kRatioMax, .def = 1.0, .stepped = true,
     .unit = device::Unit::Number, .names = {}, .modulatable = false,
     .tooltip = "The oscillator's frequency is multiplied by this over the denominator (3 over 2 is a fifth above). It adds to the octaves, semitones, Coarse and Fine."},
    {.key = "fmsrc_ratio_den", .name = "Oscillator Ratio Denominator", .min = 1.0, .max = kRatioMax, .def = 1.0, .stepped = true,
     .unit = device::Unit::Number, .names = {}, .modulatable = false,
     .tooltip = "The oscillator's frequency is divided by this, after the numerator multiplies it: 1 over 2 is an octave below, 2 over 3 a fifth below."},
    {.key = "fmsrc_stack_count", .name = "Oscillator Stack", .min = 1.0, .max = static_cast<double>(kStackMax), .def = 1.0, .stepped = true,
     .unit = device::Unit::Number, .names = {}, .modulatable = false,
     .tooltip = "How many detuned copies of the oscillator each note plays. The note limit follows the parts a note plays across all the lanes: 96 divided by their total (four lanes of one part allow 24 notes), so more parts, fewer notes. The Voice Count on the Engine rail shows the ceiling."},
    {.key = "fmsrc_stack_detune", .name = "Oscillator Stack Detune", .min = 0.0, .max = kStackDetuneMaxCents, .def = 10.0, .stepped = false,
     .unit = device::Unit::Number, .names = {}, .modulatable = true,
     .tooltip = "How far apart in pitch the stacked copies are, from the lowest to the highest, in cents. On a Sample the copies read the file at those pitches, in Keyed and Fixed; Raw plays no pitch, so it has no detune."},
    {.key = "fmsrc_stack_spread", .name = "Oscillator Stack Spread", .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false,
     .unit = device::Unit::Percent, .names = {}, .modulatable = true,
     .tooltip = "How wide the stacked copies are spread across the stereo field."},
    {.key = "fmsrc_table", .name = "Oscillator Table", .min = 0.0, .max = kImportedTable, .def = 0.0, .stepped = true,
     .unit = device::Unit::Choice, .names = kTableNames,
     .tooltip = "Which table the wavetable reads: sixteen built in, each of 64 frames, or the table imported from a WAV file (silent until one is imported). Changing it under a held note jumps to the new table.",
     .gateControl = kKindControl, .gateMask = kWavetableOnly},
    {.key = "fmsrc_position", .name = "Oscillator Position", .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false,
     .unit = device::Unit::Percent, .names = {}, .modulatable = true,
     .tooltip = "Where along the table's frames the wavetable reads: 0 is the first frame, 1 the last, and between them two neighbouring frames are crossfaded. Heard per voice. A stereo source gives each ear its own position; in a lane played per note the oscillator then counts as two in the note limit.",
     .gateControl = kKindControl, .gateMask = kWavetableOnly, .stereo = true},
    {.key = "fmsrc_remove_fund", .name = "Oscillator Remove Fundamental", .min = 0.0, .max = 1.0, .def = 0.0, .stepped = true,
     .unit = device::Unit::Choice, .names = kOffOnNames, .modulatable = true,
     .tooltip = "Takes the note's fundamental out of what is played, at every position, so only the overtones are left; with a warp it is the warped sound's fundamental that goes. A frame that holds only that harmonic (a sine) becomes silent. While a warp's Amount is moving it follows about a cycle late.",
     .gateControl = kKindControl, .gateMask = kWavetableOnly},
    {.key = "fmsrc_frame_norm", .name = "Oscillator Frame Normalize", .min = 0.0, .max = 1.0, .def = 1.0, .stepped = true,
     .unit = device::Unit::Choice, .names = kOffOnNames, .modulatable = true,
     .tooltip = "Brings each frame of the table to the table's typical loudness, so sweeping Position does not swing the level (a frame is never boosted past full scale, and a nearly silent frame stays quiet). Off plays the table as it was made.",
     .gateControl = kKindControl, .gateMask = kWavetableOnly},
    {.key = "fmsrc_smp_root", .name = "Oscillator Sample Root", .min = 0.0, .max = 127.0, .def = 60.0, .stepped = true,
     .unit = device::Unit::Number, .names = {}, .modulatable = false,
     .tooltip = "The key the sample plays at its own speed: one cycle of the oscillator is one period at this key's pitch, so a note an octave up plays it twice as fast, and a phase modulation of one cycle moves the read by one period.",
     .gateControl = kKindControl, .gateMask = kSampleOnly},
    {.key = "fmsrc_smp_start", .name = "Oscillator Sample Start", .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false,
     .unit = device::Unit::Percent, .names = {}, .modulatable = true,
     .tooltip = "Where in the file each note starts, as a share of its length.",
     .gateControl = kKindControl, .gateMask = kSampleOnly},
    {.key = "fmsrc_smp_end", .name = "Oscillator Sample End", .min = 0.0, .max = 1.0, .def = 1.0, .stepped = false,
     .unit = device::Unit::Percent, .names = {}, .modulatable = true,
     .tooltip = "Where in the file the sample stops, or turns back to the start when Loop is on. An end at or before the start plays to the end of the file.",
     .gateControl = kKindControl, .gateMask = kSampleOnly},
    {.key = "fmsrc_smp_loop", .name = "Oscillator Sample Loop", .min = 0.0, .max = 2.0, .def = 0.0, .stepped = true,
     .unit = device::Unit::Choice, .names = kSampleLoopNames, .modulatable = false,
     .tooltip = "Off: the part between Start and End plays once and is then silent, its phase going on, so as a modulator it stays in step. Forward: the loop between Loop Start and Loop End plays over and over. Ping-pong: it plays there and back.",
     .gateControl = kKindControl, .gateMask = kSampleOnly, .choiceAliases = kSampleLoopAliases},
    {.key = "fmsrc_smp_play", .name = "Oscillator Sample Play", .min = 0.0, .max = 1.0, .def = 0.0, .stepped = true,
     .unit = device::Unit::Choice, .names = kSamplePlayNames, .modulatable = false,
     .tooltip = "Gated: the sample plays while the note is held, and the note's envelope ends it. One-shot: it plays to its end whatever the key does; a loop in it then holds only while the key is down.",
     .gateControl = kKindControl, .gateMask = kSampleOnly},
    {.key = "fmsrc_smp_loop_start", .name = "Oscillator Sample Loop Start", .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false,
     .unit = device::Unit::Percent, .names = {}, .modulatable = true,
     .tooltip = "Where the loop begins, as a share of the part between the note's Start (as it was when the note began) and End. Moving it, or End, under a held note does not move what is playing.",
     .gateControl = kKindControl, .gateMask = kSampleOnly},
    {.key = "fmsrc_smp_loop_end", .name = "Oscillator Sample Loop End", .min = 0.0, .max = 1.0, .def = 1.0, .stepped = false,
     .unit = device::Unit::Percent, .names = {}, .modulatable = true,
     .tooltip = "Where the loop turns back, as a share of the part between the note's Start (as it was when the note began) and End. Moving it, or End, under a held note does not move what is playing.",
     .gateControl = kKindControl, .gateMask = kSampleOnly},
    {.key = "fmsrc_smp_xfade", .name = "Oscillator Sample Loop Crossfade", .min = 0.0, .max = 0.5, .def = 0.0, .stepped = false,
     .unit = device::Unit::Percent, .names = {}, .modulatable = true,
     .tooltip = "A Forward loop's seam: the end of the loop fades into its start over up to this share of the loop, at equal power, so the wrap has no click. It is a most: never more than half the loop, and only as much as the file has before the loop to fade from.",
     .gateControl = kKindControl, .gateMask = kSampleOnly},
    {.key = "fmsrc_smp_fade_in", .name = "Oscillator Sample Fade In", .min = -11.0, .max = 1.0, .def = -11.0, .stepped = false,
     .unit = device::Unit::LogSeconds, .names = {}, .modulatable = false,
     .tooltip = "A fade over the first moments each note plays. At its lowest there is none.",
     .gateControl = kKindControl, .gateMask = kSampleOnly},
    {.key = "fmsrc_smp_fade_out", .name = "Oscillator Sample Fade Out", .min = -11.0, .max = 1.0, .def = -8.965784284662087, .stepped = false,
     .unit = device::Unit::LogSeconds, .names = {}, .modulatable = false,
     .tooltip = "A fade over the last moments before the sample stops (2 ms unless set). At its lowest there is none.",
     .gateControl = kKindControl, .gateMask = kSampleOnly},
    {.key = "fmsrc_smp_speed", .name = "Oscillator Sample Speed", .min = -4.0, .max = 4.0, .def = 1.0, .stepped = false,
     .unit = device::Unit::Number, .names = {}, .modulatable = true,
     .tooltip = "How fast the sample is read against its pitch: 1 is the note's speed, 2 twice as fast, 0 holds still, and below 0 it reads backwards (Reverse turns that round again). Crossing 0 under a held note turns the read round where it is. A read moving under 1/256 frame a sample when the key is released does not hold past the key: it fades out (a One-shot too).",
     .gateControl = kKindControl, .gateMask = kSampleOnly},
    {.key = "fmsrc_smp_reverse", .name = "Oscillator Sample Reverse", .min = 0.0, .max = 1.0, .def = 0.0, .stepped = true,
     .unit = device::Unit::Choice, .names = kOffOnNames, .modulatable = false,
     .tooltip = "Turns the read's direction round: forward reads from End back to Start (the loop and the fades mirrored), and with a speed below 0 it reads forward again. Turning it under a held note turns the read round where it is.",
     .gateControl = kKindControl, .gateMask = kSampleOnly},
    {.key = "fmsrc_smp_key_follow", .name = "Oscillator Sample Key Follow", .min = 0.0, .max = 1.0, .def = 1.0, .stepped = false,
     .unit = device::Unit::Percent, .names = {}, .modulatable = false,
     .tooltip = "How far the sample's pitch follows the key: all the way, so an octave up plays it twice as fast, or less, down to none, where every key plays it at the root's speed.",
     .gateControl = kKindControl, .gateMask = kSampleOnly},
    {.key = "fmsrc_smp_style", .name = "Oscillator Sample Play Style", .min = 0.0, .max = 2.0, .def = 0.0, .stepped = true,
     .unit = device::Unit::Choice, .names = kSamplePlayStyleNames, .modulatable = false,
     .tooltip = "Keyed: the key sets the pitch, by as much as Key Follow says. Fixed: every key plays the sample at the same pitch (the root's), and Ratio, Octave, Semitones, Coarse and Fine still move it. Raw: the file plays as it is, with no pitch at all.",
     .gateControl = kKindControl, .gateMask = kSampleOnly},
    {.key = "fmsrc_smp_offset", .name = "Oscillator Sample Offset", .min = -1.0, .max = 1.0, .def = 0.0, .stepped = false,
     .unit = device::Unit::Percent, .names = {}, .modulatable = true,
     .tooltip = "Slides the whole region, Start, End and the loop's points together, by a share of the file. It stops where the region meets either end of the file: the region keeps its length.",
     .gateControl = kKindControl, .gateMask = kSampleOnly, .centred = true},
};
static_assert(std::size(kParamDescs) == static_cast<size_t>(Param::kCount));

/// **THE SHIFT AN OFFSET MAKES** to Start and End (fractions of the file): the Offset, kept where the region still lies inside the file, so it slides and never shortens. `end` at or before `start` is the
/// file's end (the region's own law). The same function the voice's controls and the plot's handles ask, so what is drawn is what plays.
[[nodiscard]] inline double sampleOffsetShift(double start, double end, double offset) noexcept {
	const double s = std::clamp(start, 0.0, 1.0);
	const double e = end > s ? std::min(end, 1.0) : 1.0;
	return std::clamp(offset, -s, std::max(1.0 - e, 0.0));
}

extern const device::AudioOps kAudioOps;

/// A DEVICE INSTANCE'S ROW AS IT STANDS (the values it was last handed), for a holder that renders the slot itself; and the switch that tells the instance the holder does (it then adds nothing).
[[nodiscard]] const Settings& settingsOf(const void* storage) noexcept;
void setSlaved(void* storage, bool slaved) noexcept;

/// **THE SAMPLE KIND'S FILE** (MESSAGE THREAD, on the device's own storage): load one (a refusal leaves what was there, and says why in plain words), clear it, its name, whether it plays, and why it is
/// silent ("" when it plays). The patch stores a pointer to the file (the Sampler's format), never its audio. An Oscillator carries it whatever its kind, as it carries an imported table.
struct SampleLoad {
	bool ok = false;
	std::string reason;
};
SampleLoad loadSample(void* storage, const std::string& path);
void clearSample(void* storage);
[[nodiscard]] std::string sampleName(const void* storage);
[[nodiscard]] bool hasSample(const void* storage);
[[nodiscard]] std::string sampleUnavailableReason(const void* storage);
/// THE LAST HAND LOAD'S FAILURE ("Not loaded: <reason> (<path>)"), "" after a good one; the road to set it for a failure before the file was reached
/// (the file dialog's); and the note a pointer good for this session only carries ("" otherwise). MESSAGE THREAD.
[[nodiscard]] std::string sampleLoadFailure(const void* storage);
void noteSampleLoadFailure(void* storage, const std::string& line);
[[nodiscard]] std::string sampleSessionNote(const void* storage);
/// THE SAMPLE'S PICTURE: its peaks (the Sampler's buckets), empty with none. MESSAGE THREAD, a copy.
[[nodiscard]] std::vector<float> samplePeaks(const void* storage);
/// THE SAMPLE'S LENGTH IN SECONDS (0 with none), its serial (0 with none), and the peaks of the span `lo` .. `hi` (fractions of the file) in `columns` buckets, read from the file's own frames:
/// what the plot draws when it is zoomed past the whole-file buckets. MESSAGE THREAD (the buffers are immutable once published).
[[nodiscard]] double sampleSeconds(const void* storage);
[[nodiscard]] uint64_t sampleSerial(const void* storage);
[[nodiscard]] std::vector<float> samplePeaksSpan(const void* storage, double lo, double hi, int columns);
/// THE AUDIO THREAD'S: take a posted sample into use (at the drain, before any voice renders: the FM Rack's holder calls it beside the table's), and the sample in use as the voice reads it, with its build
/// serial (0 with none). Outside an FM lane a sample is silent, as an imported table is.
void adoptSample(void* storage) noexcept;
[[nodiscard]] fmx::SampleView adoptedSample(const void* storage, uint64_t* serial) noexcept;

/// THE OSCILLATOR'S BODY: the imported table's bytes exactly as before when it holds no sample (so a patch without one is unchanged), and with a sample both, behind a small header:
/// a 4-byte magic, then each half led by its u32 length.
inline constexpr size_t kSampleBodyHeaderBytes = 4 + 4 + 4;
extern const device::BodyOps kBodyOps;

inline constexpr device::Descriptor kDescriptor {
	.traits = kTraits,
	.params = kParamDescs,
	.outputs = {},
	.audio = &kAudioOps,
	.body = &kBodyOps,
	.category = device::Category::Oscillators,
};

} // namespace feathers::fx::fmsource