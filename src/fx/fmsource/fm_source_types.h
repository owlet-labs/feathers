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

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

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
	kCount,
};

enum class Kind : int { Basic, Noise, Sub, Wavetable, kCount };
inline constexpr const char* kKindNames[] = { "Basic Shapes", "Noise", "Sub", "Wavetable" };
/// THE TABLE CHOICE: the sixteen built-ins, then the table the user imported (stored by label, so the built-ins keep their places and a patch names its table).
inline constexpr int kImportedTable = ::feathers::wavetable::kBuiltinCount;
inline constexpr const char* kTableNames[kImportedTable + 1] = {
	"Shapes", "Harmonic Build-up", "Spectral Tilt", "Odd-Even", "Pulse Width", "Sync Sweep", "FM Index", "FM Ratio",
	"Formant Sweep", "Vowels", "Comb", "Fold", "Clip", "Partial Pairs", "Random Spectra", "Sub to Air", "Imported",
};
inline constexpr const char* kOctaveNames[] = { "Unison", "-1 oct", "-2 oct" };
inline constexpr const char* kOffOnNames[] = { "Off", "On" };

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
/// The pitch boxes read in the two kinds that have a pitch of their own.
/// The warp types that read the Variation, as the gate mask of its choice (`kVariationTypes`).
inline constexpr uint32_t kWarpVariationTypes = kVariationTypes;
inline constexpr uint32_t kBasicOrWavetable = kBasicOnly | kWavetableOnly;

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
    {.key = "fmsrc_kind", .name = "Oscillator Kind", .min = 0.0, .max = 3.0, .def = 0.0, .stepped = true,
     .unit = device::Unit::Choice, .names = kKindNames,
     .tooltip = "What this slot is: a Basic Shapes oscillator, Noise, a Sub sine or a Wavetable. The controls that do not belong to the kind are hidden; their values are kept."},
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
     .gateControl = kKindControl, .gateMask = kBasicOrWavetable, .centred = true},
    {.key = "fmsrc_fine", .name = "Oscillator Fine", .min = -kFineMaxCents, .max = kFineMaxCents, .def = 0.0, .stepped = false,
     .unit = device::Unit::Number, .names = {}, .modulatable = true,
     .tooltip = "A fine offset of the oscillator's pitch in cents, for detune and slow beating.",
     .gateControl = kKindControl, .gateMask = kBasicOrWavetable, .centred = true},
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
     .gateControl = kKindControl, .gateMask = kBasicOrWavetable, .centred = true},
    {.key = "fmsrc_pitch_semi", .name = "Oscillator Semitones", .min = -kPitchSemiMax, .max = kPitchSemiMax, .def = 0.0, .stepped = true,
     .unit = device::Unit::Number, .names = {}, .modulatable = true,
     .tooltip = "The oscillator's pitch against the note in whole semitones. It adds to the octaves, Coarse and Fine; whole ratios (12, 19 or 24 semitones are 2:1, 3:1 and 4:1) keep FM harmonic.",
     .gateControl = kKindControl, .gateMask = kBasicOrWavetable, .centred = true},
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
     .tooltip = "How far apart in pitch the stacked copies are, from the lowest to the highest, in cents."},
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
};
static_assert(std::size(kParamDescs) == static_cast<size_t>(Param::kCount));

extern const device::AudioOps kAudioOps;

/// A DEVICE INSTANCE'S ROW AS IT STANDS (the values it was last handed), for a holder that renders the slot itself; and the switch that tells the instance the holder does (it then adds nothing).
[[nodiscard]] const Settings& settingsOf(const void* storage) noexcept;
void setSlaved(void* storage, bool slaved) noexcept;

inline constexpr device::Descriptor kDescriptor {
	.traits = kTraits,
	.params = kParamDescs,
	.outputs = {},
	.audio = &kAudioOps,
	.body = &::feathers::fx::wavetable::kBodyOps,
	.category = device::Category::Oscillators,
};

} // namespace feathers::fx::fmsource