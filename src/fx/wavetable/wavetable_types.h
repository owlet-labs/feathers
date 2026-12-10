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
 */

#pragma once

#include "dsp/wavetable_builtin.h"
#include "fx/fmsource/fm_source_types.h"
#include "fx/fmsource/fm_warp.h"

#include "device/device.h"
#include "device/registry.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

// WAVETABLE: one FM slot's sound-maker that reads one of sixteen built-in wavetables, the Oscillator's sibling. Its pitch boxes and its two warp slots are the Oscillator's (the same meanings, the
// types and sources of `fmsource`), and where the Oscillator has four shape knobs it has a TABLE (which of the sixteen) and a POSITION (0..1 along the table's 64 frames). Playing, it is a lane's
// native oscillator exactly as the Oscillator is: the FM Rack's holder renders it (`fmx::Kind::Table`), it can send and receive PM, AM and RM, and it is heard per voice.

namespace feathers::fx::wavetable {

enum class Param : int {
	Enabled,
	/// HOW LOUD the slot is in what it adds (linear gain).
	Level,
	/// THE PITCH against the note: whole octaves, whole semitones, then Coarse (semitones as a real number) and Fine (cents); they add.
	PitchOct,
	PitchSemi,
	Coarse,
	Fine,
	/// WHICH TABLE, stored by label; and WHERE ALONG ITS FRAMES.
	Table,
	Position,
	/// THE ARCHITECTURE SWITCH: one per voice, or one on the bus (`Traits::perVoiceControl`).
	Poly,
	/// THE TWO WARP SLOTS (as the Oscillator's): type, amount, input, variation.
	Warp1Type,
	Warp1Amount,
	Warp1In,
	Warp1Var,
	Warp2Type,
	Warp2Amount,
	Warp2In,
	Warp2Var,
	/// TAKES THE FIRST HARMONIC OUT of what the table plays, at every Position, under warps and FM.
	RemoveFund,
	/// LEVELS THE FRAMES: each frame's loudness brought to the table's typical one (within the peak ceiling), crossfaded with Position. On by default.
	FrameNorm,
	/// THE HARMONIC RATIO (as the Oscillator's): the frequency times RatioNum / RatioDen, on top of Octave, Semitones, Coarse and Fine.
	RatioNum,
	RatioDen,
	/// THE STACK (as the Oscillator's): parts per note (taken at the note's start), the fan's width in cents, and the stereo spread.
	StackCount,
	StackDetune,
	StackSpread,
	kCount,
};

inline constexpr const char* kOffOnNames[] = { "Off", "On" };
/// THE TABLE CHOICE: the sixteen built-ins, then the table the user imported (stored by label, so the built-ins keep their places and a patch names its table).
inline constexpr int kImportedTable = ::feathers::wavetable::kBuiltinCount;
inline constexpr const char* kTableNames[kImportedTable + 1] = {
	"Shapes", "Harmonic Build-up", "Spectral Tilt", "Odd-Even", "Pulse Width", "Sync Sweep", "FM Index", "FM Ratio",
	"Formant Sweep", "Vowels", "Comb", "Fold", "Clip", "Partial Pairs", "Random Spectra", "Sub to Air", "Imported",
};
inline constexpr double kCoarseMaxSemitones = 48.0;
inline constexpr double kFineMaxCents = 100.0;
inline constexpr double kPitchOctMax = 4.0;
inline constexpr double kPitchSemiMax = 12.0;

struct Settings {
	bool enabled = true;
	float level = 1.0f;
	int pitchOct = 0;
	int pitchSemi = 0;
	float coarse = 0.0f;
	float fine = 0.0f;
	int table = 0;
	float position = 0.0f;
	bool poly = true;
	bool removeFund = false;
	bool frameNorm = true;
	std::array<fmsource::Warp, fmsource::kWarpSlots> warp {};
	int ratioNum = 1;
	int ratioDen = 1;
	int stackCount = 1;
	float stackDetune = 10.0f;
	float stackSpread = 0.0f;

	friend bool operator==(const Settings&, const Settings&) = default;
};

using Row = std::array<float, static_cast<size_t>(Param::kCount)>;

Settings stateOf(const Row& row, size_t fieldsPresent);
Row rowOf(const Settings& settings);

inline constexpr const char* kTags[] = { "generator", "fm", "oscillator", "fm_native" };

inline constexpr device::Traits kTraits {
	.tag = "wavetable",
	.name = "Wavetable",
	.hasCard = true,
	.hasExpanded = false,
	.perVoiceControl = static_cast<int>(Param::Poly),
	.enableControl = static_cast<int>(Param::Enabled),
	.tags = kTags,
	// A GENERATOR OFFERS A POST CHAIN AND NO FURNITURE: what it adds can be processed, not mixed.
	.siteLanes = device::Traits::SiteLanes::PostOnly,
};

inline constexpr device::ParamDesc kParamDescs[] = {
    {.key = "wt_enabled", .name = "Wavetable Enabled", .min = 0.0, .max = 1.0, .def = 1.0, .stepped = true,
     .unit = device::Unit::Choice, .names = kOffOnNames, .modulatable = true, .tooltip = "Whether the wavetable sounds"},
    {.key = "wt_level", .name = "Wavetable Level", .min = 0.0, .max = 1.0, .def = 1.0, .stepped = false,
     .unit = device::Unit::Percent, .names = {}, .modulatable = true,
     .tooltip = "How loud the wavetable is in what it adds (linear gain). At 0 nothing is added.", .stereo = true},
    {.key = "wt_pitch_oct", .name = "Wavetable Octave Shift", .min = -kPitchOctMax, .max = kPitchOctMax, .def = 0.0, .stepped = true,
     .unit = device::Unit::Number, .names = {}, .modulatable = true,
     .tooltip = "The wavetable's pitch against the note in whole octaves. It adds to the semitones, Coarse and Fine: 12 semitones per octave.",
     .centred = true},
    {.key = "wt_pitch_semi", .name = "Wavetable Semitones", .min = -kPitchSemiMax, .max = kPitchSemiMax, .def = 0.0, .stepped = true,
     .unit = device::Unit::Number, .names = {}, .modulatable = true,
     .tooltip = "The wavetable's pitch against the note in whole semitones. It adds to the octaves, Coarse and Fine; whole ratios (12, 19 or 24 semitones are 2:1, 3:1 and 4:1) keep FM harmonic.",
     .centred = true},
    {.key = "wt_coarse", .name = "Wavetable Coarse", .min = -kCoarseMaxSemitones, .max = kCoarseMaxSemitones, .def = 0.0, .stepped = false,
     .unit = device::Unit::Number, .names = {}, .modulatable = true,
     .tooltip = "The wavetable's pitch against the note, in semitones. Whole ratios (12, 19 or 24 semitones are 2:1, 3:1 and 4:1) keep FM harmonic.",
     .centred = true},
    {.key = "wt_fine", .name = "Wavetable Fine", .min = -kFineMaxCents, .max = kFineMaxCents, .def = 0.0, .stepped = false,
     .unit = device::Unit::Number, .names = {}, .modulatable = true,
     .tooltip = "A fine offset of the wavetable's pitch in cents, for detune and slow beating.", .centred = true},
    {.key = "wt_table", .name = "Wavetable Table", .min = 0.0, .max = kImportedTable, .def = 0.0, .stepped = true,
     .unit = device::Unit::Choice, .names = kTableNames,
     .tooltip = "Which table the wavetable reads: sixteen built in, each of 64 frames, or the table imported from a WAV file (silent until one is imported). Changing it under a held note jumps to the new table."},
    {.key = "wt_position", .name = "Wavetable Position", .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false,
     .unit = device::Unit::Percent, .names = {}, .modulatable = true,
     .tooltip = "Where along the table's frames the wavetable reads: 0 is the first frame, 1 the last, and between them two neighbouring frames are crossfaded. Heard per voice. A stereo source gives each ear its own position; in a lane played per note the oscillator then counts as two in the note limit.", .stereo = true},
    {.key = "wt_poly", .name = "Wavetable Poly", .min = 0.0, .max = 1.0, .def = 1.0, .stepped = true,
     .unit = device::Unit::Choice, .names = kOffOnNames,
     .tooltip = "On: one per voice, following each note's pitch and starting with it. Off: one on the mix, at the held note's pitch"},
    {.key = "wt_warp1_type", .name = "Wavetable Warp 1 Type", .min = 0.0, .max = fmsource::kWarpTypeCount - 1, .def = 0.0, .stepped = true,
     .unit = device::Unit::Choice, .names = fmsource::kWarpTypeNames,
     .tooltip = "What warp 1 does to this wavetable: Off, PM (the heard lane moves its phase), AM or RM (the heard lane scales or multiplies it)."},
    {.key = "wt_warp1_amount", .name = "Wavetable Warp 1 Amount", .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false,
     .unit = device::Unit::Percent, .names = {}, .modulatable = true,
     .tooltip = "How much warp 1 applies; full is the type's top (PM: four cycles of phase at the modulator's full level). In an FM lane that plays per note, a stereo modulation gives each ear its own amount for the shaping warps (PM, AM and RM take one depth for both ears), and the oscillator then counts as two in the note limit; a lane that is not per note reads the left one.", .stereo = true},
    {.key = "wt_warp1_in", .name = "Wavetable Warp 1 Input", .min = 0.0, .max = fmsource::kWarpSourceCount - 1, .def = 0.0, .stepped = true,
     .unit = device::Unit::Choice, .names = fmsource::kWarpSourceNames,
     .tooltip = "Which lane warp 1 listens to. Normal is the next lane; a wavetable hears only a later one (A hears B, C, D; B hears C, D; C hears D)."},
    {.key = "wt_warp1_var", .name = "Wavetable Warp 1 Variation", .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false,
     .unit = device::Unit::Percent, .names = {},
     .tooltip = "A second shape for warp types that have one."},
    {.key = "wt_warp2_type", .name = "Wavetable Warp 2 Type", .min = 0.0, .max = fmsource::kWarpTypeCount - 1, .def = 0.0, .stepped = true,
     .unit = device::Unit::Choice, .names = fmsource::kWarpTypeNames,
     .tooltip = "What warp 2 does to this wavetable: Off, PM (the heard lane moves its phase), AM or RM (the heard lane scales or multiplies it)."},
    {.key = "wt_warp2_amount", .name = "Wavetable Warp 2 Amount", .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false,
     .unit = device::Unit::Percent, .names = {}, .modulatable = true,
     .tooltip = "How much warp 2 applies; full is the type's top (PM: four cycles of phase at the modulator's full level). In an FM lane that plays per note, a stereo modulation gives each ear its own amount for the shaping warps (PM, AM and RM take one depth for both ears), and the oscillator then counts as two in the note limit; a lane that is not per note reads the left one.", .stereo = true},
    {.key = "wt_warp2_in", .name = "Wavetable Warp 2 Input", .min = 0.0, .max = fmsource::kWarpSourceCount - 1, .def = 0.0, .stepped = true,
     .unit = device::Unit::Choice, .names = fmsource::kWarpSourceNames,
     .tooltip = "Which lane warp 2 listens to. Normal is the next lane; a wavetable hears only a later one (A hears B, C, D; B hears C, D; C hears D)."},
    {.key = "wt_warp2_var", .name = "Wavetable Warp 2 Variation", .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false,
     .unit = device::Unit::Percent, .names = {},
     .tooltip = "A second shape for warp types that have one."},
    {.key = "wt_remove_fund", .name = "Wavetable Remove Fundamental", .min = 0.0, .max = 1.0, .def = 0.0, .stepped = true,
     .unit = device::Unit::Choice, .names = kOffOnNames, .modulatable = true,
     .tooltip = "Takes the note's fundamental out of what is played, at every position, so only the overtones are left; with a warp it is the warped sound's fundamental that goes. A frame that holds only that harmonic (a sine) becomes silent. While a warp's Amount is moving it follows about a cycle late."},
    {.key = "wt_frame_norm", .name = "Wavetable Frame Normalize", .min = 0.0, .max = 1.0, .def = 1.0, .stepped = true,
     .unit = device::Unit::Choice, .names = kOffOnNames, .modulatable = true,
     .tooltip = "Brings each frame of the table to the table's typical loudness, so sweeping Position does not swing the level (a frame is never boosted past full scale, and a nearly silent frame stays quiet). Off plays the table as it was made."},
    {.key = "wt_ratio_num", .name = "Wavetable Ratio Numerator", .min = 1.0, .max = fmsource::kRatioMax, .def = 1.0, .stepped = true,
     .unit = device::Unit::Number, .names = {}, .modulatable = false,
     .tooltip = "The wavetable's frequency is multiplied by this over the denominator (3 over 2 is a fifth above). It adds to the octaves, semitones, Coarse and Fine."},
    {.key = "wt_ratio_den", .name = "Wavetable Ratio Denominator", .min = 1.0, .max = fmsource::kRatioMax, .def = 1.0, .stepped = true,
     .unit = device::Unit::Number, .names = {}, .modulatable = false,
     .tooltip = "The wavetable's frequency is divided by this, after the numerator multiplies it: 1 over 2 is an octave below, 2 over 3 a fifth below."},
    {.key = "wt_stack_count", .name = "Wavetable Stack", .min = 1.0, .max = static_cast<double>(fmsource::kStackMax), .def = 1.0, .stepped = true,
     .unit = device::Unit::Number, .names = {}, .modulatable = false,
     .tooltip = "How many detuned copies of the wavetable each note plays. The note limit follows the parts a note plays across all the lanes: 96 divided by their total (four lanes of one part allow 24 notes), so more parts, fewer notes. The Voice Count on the Engine rail shows the ceiling."},
    {.key = "wt_stack_detune", .name = "Wavetable Stack Detune", .min = 0.0, .max = fmsource::kStackDetuneMaxCents, .def = 10.0, .stepped = false,
     .unit = device::Unit::Number, .names = {}, .modulatable = true,
     .tooltip = "How far apart in pitch the stacked copies are, from the lowest to the highest, in cents."},
    {.key = "wt_stack_spread", .name = "Wavetable Stack Spread", .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false,
     .unit = device::Unit::Percent, .names = {}, .modulatable = true,
     .tooltip = "How wide the stacked copies are spread across the stereo field."},
};
static_assert(std::size(kParamDescs) == static_cast<size_t>(Param::kCount));

extern const device::AudioOps kAudioOps;
/// THE IMPORTED TABLE'S BODY (see wavetable_user.h): nothing when there is none.
extern const device::BodyOps kBodyOps;

/// A DEVICE INSTANCE'S STATE, for a holder that renders the slot itself; and the switch that tells the instance the holder does (it then adds nothing).
[[nodiscard]] const Settings& settingsOf(const void* storage) noexcept;
void setSlaved(void* storage, bool slaved) noexcept;

inline constexpr device::Descriptor kDescriptor {
	.traits = kTraits,
	.params = kParamDescs,
	.outputs = {},
	.audio = &kAudioOps,
	.body = &kBodyOps,
	.category = device::Category::Oscillators,
};

} // namespace feathers::fx::wavetable
