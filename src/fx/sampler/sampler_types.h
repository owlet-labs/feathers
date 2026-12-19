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

#include "device/device.h"
#include "device/registry.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

// SAMPLER — one audio file, played per voice at the note's pitch, added to what passes.
//
// **THE SAMPLE LIVES ONCE, ON THE BUS INSTANCE; A VOICE HOLDS ONLY WHERE IT IS.** The file is loaded on the message thread
// into a `SampleData` (sample_data.h) the bus instance's `SampleSlot` publishes. At the host's drain the bus instance
// adopts it (`AudioOps::beginSharedBlock`) and each voice instance copies the pointer and its serial
// (`AudioOps::pullHandBlocks`, the bus instance as `source`); a voice whose serial changed under it stops.
//
// **THE PATCH STORES A POINTER, NOT AUDIO** (sample_file.h): the path (relative to the sample folder when it is under
// it), the byte size and an FNV-1a 64 hash. A file that is missing or is not the same file leaves the device silent,
// its pointer kept as it was, and a reason for the card.
//
// **ONE-SHOT OUTLIVES THE KEY** through `AudioOps::voicePlaying`: a voice instance whose head is still playing a
// one-shot holds its voice in the host past the note's release. It does not bypass the host's amplitude: in the
// Feathers synth the envelope on Voice Level still shapes it.

namespace feathers::fx::sampler {

enum class Param : int {
	Enabled,
	Root,
	Coarse,
	Fine,
	Start,
	End,
	Loop,
	LoopStart,
	LoopEnd,
	Mode,
	Speed,
	KeyFollow,
	Level,
	/// THE ARCHITECTURE SWITCH, LAST: the engine's Sampler (`kEngineDescriptor`) declares every control but this one, since a source is
	/// per voice whatever a switch says. A key names a control, so its place in this list is not stored.
	Poly,
	kCount,
};

enum class Mode : int { Gated, OneShot, kCount };
inline constexpr const char* kModeNames[] = { "Gated", "One-shot" };
inline constexpr const char* kOffOnNames[] = { "Off", "On" };

inline constexpr double kCoarseMax = 48.0;
inline constexpr double kFineMax = 100.0;
inline constexpr double kSpeedMax = 4.0;

struct Settings {
	bool enabled = true;
	bool poly = true;
	int root = 60;
	float coarse = 0.0f;
	float fine = 0.0f;
	float start = 0.0f;
	float end = 1.0f;
	bool loop = false;
	float loopStart = 0.0f;
	float loopEnd = 1.0f;
	int mode = static_cast<int>(Mode::Gated);
	float speed = 1.0f;
	bool keyFollow = true;
	float level = 1.0f;
	friend bool operator==(const Settings&, const Settings&) = default;
};

using Row = std::array<float, static_cast<size_t>(Param::kCount)>;
Settings stateOf(const Row& row, size_t fieldsPresent);
Row rowOf(const Settings& settings);

/// THE READ STEP, in file frames per output sample: speed x 2^(semitones / 12) x file rate / host rate, where the
/// semitones are (note - root when Key Follow is on) + Coarse + Fine / 100. Signed: negative plays in reverse.
[[nodiscard]] double stepFor(const Settings& s, float notePitch, double fileRate, double hostRate) noexcept;

inline constexpr const char* kTags[] = { "generator", "sampler", "sample" };

inline constexpr int16_t kLoopControl = static_cast<int16_t>(Param::Loop);
inline constexpr uint32_t kOnOnly = 1u << 1u;

inline constexpr device::Traits kTraits {
	.tag = "sampler",
	.name = "Sampler",
	.hasCard = true,
	.hasExpanded = true,
	.perVoiceControl = static_cast<int>(Param::Poly),
	.enableControl = static_cast<int>(Param::Enabled),
	.tags = kTags,
	// A GENERATOR OFFERS A POST CHAIN AND NO FURNITURE: what it adds can be processed, not mixed.
	.siteLanes = device::Traits::SiteLanes::PostOnly,
	// A STEREO FILE KEEPS ITS TWO EARS IN A VOICE: the host renders this device's voices in stereo while it is Poly.
	.perVoiceStereoOut = true,
	.generator = true,
};

inline constexpr device::ParamDesc kParamDescs[] = {
    {.key = "smp_enabled", .name = "Sampler Enabled", .min = 0.0, .max = 1.0, .def = 1.0, .stepped = true,
     .unit = device::Unit::Choice, .names = kOffOnNames, .modulatable = true, .tooltip = "Whether the sampler sounds"},
    {.key = "smp_root", .name = "Sampler Root Key", .min = 0.0, .max = 127.0, .def = 60.0, .stepped = true,
     .unit = device::Unit::Number, .names = {},
     .tooltip = "The key at which the sample plays at its recorded pitch (60 is middle C). Other keys play it higher or lower by the distance from here.", .shortName = "Root"},
    {.key = "smp_coarse", .name = "Sampler Coarse", .min = -kCoarseMax, .max = kCoarseMax, .def = 0.0, .stepped = false,
     .unit = device::Unit::Number, .names = {}, .modulatable = true,
     .tooltip = "Transposes the sample in semitones.", .centred = true, .shortName = "Coarse"},
    {.key = "smp_fine", .name = "Sampler Fine", .min = -kFineMax, .max = kFineMax, .def = 0.0, .stepped = false,
     .unit = device::Unit::Number, .names = {}, .modulatable = true,
     .tooltip = "A fine transposition in cents.", .centred = true, .shortName = "Fine"},
    {.key = "smp_start", .name = "Sampler Start", .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false,
     .unit = device::Unit::Percent, .names = {}, .modulatable = true,
     .tooltip = "Where in the file a note starts playing, as a share of its length. Read when a note begins.", .shortName = "Start"},
    {.key = "smp_end", .name = "Sampler End", .min = 0.0, .max = 1.0, .def = 1.0, .stepped = false,
     .unit = device::Unit::Percent, .names = {}, .modulatable = true,
     .tooltip = "Where in the file playing stops, as a share of its length. Played in reverse, a note starts here and plays back to Start.", .shortName = "End"},
    {.key = "smp_loop", .name = "Sampler Loop", .min = 0.0, .max = 1.0, .def = 0.0, .stepped = true,
     .unit = device::Unit::Choice, .names = kOffOnNames,
     .tooltip = "Playing repeats between Loop Start and Loop End instead of running on to End. Gated: it loops for as long as the note sounds. One-shot: it loops while the key is held, and once the key is let go it plays on from the loop to End.", .shortName = "Loop"},
    {.key = "smp_loop_start", .name = "Sampler Loop Start", .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false,
     .unit = device::Unit::Percent, .names = {}, .modulatable = true,
     .tooltip = "Where the loop begins, as a share of the file's length; held inside Start and End.",
     .gateControl = kLoopControl, .gateMask = kOnOnly, .shortName = "Loop Start"},
    {.key = "smp_loop_end", .name = "Sampler Loop End", .min = 0.0, .max = 1.0, .def = 1.0, .stepped = false,
     .unit = device::Unit::Percent, .names = {}, .modulatable = true,
     .tooltip = "Where the loop ends and playing jumps back to Loop Start, as a share of the file's length; held inside Start and End.",
     .gateControl = kLoopControl, .gateMask = kOnOnly, .shortName = "Loop End"},
    {.key = "smp_mode", .name = "Sampler Mode", .min = 0.0, .max = 1.0, .def = 0.0, .stepped = true,
     .unit = device::Unit::Choice, .names = kModeNames,
     .tooltip = "Gated: the sample plays while the key is held (looping if Loop is on) and stops with it. One-shot: the sample plays on to End when the key is let go, and keeps its voice until it gets there. The voice's own amplitude still applies: in the synth, the envelope on Voice Level shapes a one-shot too, so a short release fades it.", .shortName = "Mode"},
    {.key = "smp_speed", .name = "Sampler Speed", .min = -kSpeedMax, .max = kSpeedMax, .def = 1.0, .stepped = false,
     .unit = device::Unit::Number, .names = {}, .modulatable = true,
     .tooltip = "How fast the sample plays, times its pitch: 1 as recorded, 2 twice as fast and an octave up, negative in reverse. At 0 the sample stops and is silent.",
     .centred = true, .shortName = "Speed"},
    {.key = "smp_keyfollow", .name = "Sampler Key Follow", .min = 0.0, .max = 1.0, .def = 1.0, .stepped = true,
     .unit = device::Unit::Choice, .names = kOffOnNames,
     .tooltip = "On: each key plays the sample at its own pitch. Off: every key plays it at the root's pitch, for drum hits and loops.", .shortName = "Key Follow"},
    {.key = "smp_level", .name = "Sampler Level", .min = 0.0, .max = 1.0, .def = 1.0, .stepped = false,
     .unit = device::Unit::Percent, .names = {}, .modulatable = true,
     .tooltip = "How loud the sample is in what it adds (linear gain). At 0 nothing is added.", .shortName = "Level"},
    {.key = "smp_poly", .name = "Sampler Poly", .min = 0.0, .max = 1.0, .def = 1.0, .stepped = true,
     .unit = device::Unit::Choice, .names = kOffOnNames,
     .tooltip = "On: one player per voice, each note playing the sample at its own pitch. Off: one player on the mix, restarted by each new note at its pitch.", .shortName = "Poly"},
};
static_assert(std::size(kParamDescs) == static_cast<size_t>(Param::kCount));

extern const device::AudioOps kAudioOps;
extern const device::BodyOps kBodyOps;

inline constexpr device::Descriptor kDescriptor {
	.traits = kTraits,
	.params = kParamDescs,
	.outputs = {},
	.audio = &kAudioOps,
	.body = &kBodyOps,
	.category = device::Category::Oscillators,
};

/// **THE SYNTH'S SAMPLER ENGINE** — the same device as an oscillator-type SOURCE in the root chain, where the Engine menu's "Sampler"
/// seats it (`ParamBridge::provisionRoot`). The same code, body and keys; every control but Poly (a source is per voice whatever a switch
/// says, so a Poly switch there would change nothing). Never offered to the lane: a source sits in the root and nowhere else.
inline constexpr size_t kEngineParamCount = static_cast<size_t>(Param::Poly);
inline constexpr const char* kEngineTags[] = { "generator", "sampler", "sample", "engine" };
inline constexpr device::Traits kEngineTraits {
	.tag = "smpeng",
	// ITS OWN NAME, NOT THE LANE DEVICE'S: a name is what every sweep and the browser's taxonomy tell devices apart by.
	.name = "Sampler Engine",
	// NO CARD AND NO WINDOW OF ITS OWN: it sits in no lane; the engine's stage shows it (`SamplerStage`), as FM's shows the FM Rack.
	.hasCard = false,
	.hasExpanded = false,
	.perVoiceControl = -1,
	.enableControl = static_cast<int>(Param::Enabled),
	.tags = kEngineTags,
	// AN OSCILLATOR-TYPE SOURCE: it sits in the root chain and nowhere else, and runs first, per voice.
	.source = true,
	.siteLanes = device::Traits::SiteLanes::None,
	.perVoiceStereoOut = true,
};
inline constexpr device::Descriptor kEngineDescriptor {
	.traits = kEngineTraits,
	.params = std::span<const device::ParamDesc>(kParamDescs, kEngineParamCount),
	.outputs = {},
	.audio = &kAudioOps,
	.body = &kBodyOps,
	.category = device::Category::Oscillators,
};

// THE EDITOR'S API, MESSAGE THREAD, on the device's BUS instance storage (a lane device's `Slot::storage`).

/// What a load did, for the card to say.
struct LoadResult {
	bool ok = false;
	/// A plain phrase (sample_file.h's `reasonText`), never a path; empty when nothing needs saying.
	std::string reason;
};
/// Load the file at `path` (refused by the rules in sample_file.h; a refusal leaves the current sample as it was).
LoadResult loadFile(void* storage, const std::string& path);
/// Remove the sample: silent, no pointer.
void clearSample(void* storage);
/// **THE LAST HAND LOAD'S FAILURE** ("Not loaded: <reason> (<path>)"), "" after a good one or a clear; and the editor's road to set it for a failure
/// before the file was reached (the file dialog's). MESSAGE THREAD.
[[nodiscard]] std::string loadFailure(const void* storage);
void noteLoadFailure(void* storage, const std::string& line);
/// The loaded file's name ("" when none), whether a pointer is held, and whether a sample is there to play.
[[nodiscard]] std::string sampleName(const void* storage);
[[nodiscard]] bool hasPointer(const void* storage);
[[nodiscard]] bool hasSample(const void* storage);
/// WHY THE DEVICE IS SILENT ("" when a sample is there or none was asked for): "missing", "different file", ...
[[nodiscard]] std::string unavailableReason(const void* storage);
/// A NOTE, NOT AN ERROR: "outside the sample folder" when the file lies elsewhere, "" otherwise.
[[nodiscard]] std::string locationNote(const void* storage);
/// THE CARD'S PICTURE: `kPeakBuckets` peaks (sample_data.h), empty when there is none. A copy.
[[nodiscard]] std::vector<float> samplePeaks(const void* storage);
/// The loaded sample's length in frames and its rate (0 when none).
[[nodiscard]] size_t sampleFrames(const void* storage);
[[nodiscard]] double sampleRate(const void* storage);
/// WHICH SAMPLE THE DEVICE HOLDS NOW, as a serial an editor compares (0 none): a new load is a new serial, never a reused one.
[[nodiscard]] uint64_t sampleSerial(const void* storage);
/// Frees what the audio thread has retired (also done by the device's `service`).
void collect(void* storage) noexcept;

// TEST SEAMS (any instance: a voice's or the bus's).

struct HeadReading {
	bool playing = false;
	bool running = false;
	double position = 0.0;
	int level = 0;
	int band = 0;
	uint64_t wraps = 0;
	uint64_t serial = 0;
	double step = 0.0;
};
[[nodiscard]] HeadReading headForTest(const void* storage) noexcept;
/// The serial of the sample the instance plays (0 none).
[[nodiscard]] uint64_t adoptedSerialForTest(const void* storage) noexcept;

} // namespace feathers::fx::sampler
