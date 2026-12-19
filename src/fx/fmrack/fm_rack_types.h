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
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace feathers::fmx {
enum class Probe : uint8_t;
class Voice;
}

namespace feathers::rack {
class InnerChain;
}

// FM RACK — the holder of an FM engine's four slot chains, as a device.
//
// **AN FM SLOT IS A CHAIN** (an `FM Source` first, whatever processes it after), and this device holds the four, A to D, as inner chains on one instance counter, so a device id names one device
// across the four. It runs the host's voices through them on its ONE instance (the pass-through model, as a Chain does): each lane's per-voice devices run once per outer voice, in the voice's
// own stage, and the lanes' sums are added to the voice. Its own controls are an enable and a master level over the four. A lane with no device is a slot that is Off and costs nothing.
//
// **NOT A RACK** (`rack::parallel`), which runs once on the bus and so cannot hold an oscillator per voice. The four lanes are saved in one body under stable lane ids (`rack::writeChainBundle`).
//
// **THE AUDIO ROUTES BETWEEN LANES** (FM, AM, ring from a later lane into an earlier one) live inside this holder: each oscillator's warp slots (`fmsrc_warp*`: PM, AM, RM from a later oscillator) make the routes, and the four slots are rendered as ONE
// voice per outer voice (`fmx::Voice`), so a slot's modulator is a tap on a later slot at the voice's oversampled rate, reaching the receiving slot's phase, amplitude or product. A lane's FM Source device is its slot's row (the
// holder reads it, per voice, as the engine last resolved it) and adds nothing of its own; devices after it in the lane still run, on what the lane holds (nothing yet: the per-slot outputs are the next step).
//
// WHAT HOISTING THIS INTO A GENERAL AUDIO-ROUTE LAYER WOULD MOVE: the route record (a keyed source tap, a keyed receiver port with a mode, keyed amounts) out of this device's controls into the rack's routing table; the tap buffers
// and per-tap rate and metadata (peak frequency, per-ear) out of the voice into the engine; the receiver-side processing (the 70 kHz cap, the mip) stays in the receiving device. Names here are by lane and by kind of route, not by FM.

namespace feathers::fx::fmrack {

inline constexpr size_t kLaneCount = 4;
enum class Param : int {
	Enabled,
	/// THE OUTPUT LEVEL over the four lanes' sum (linear gain).
	Master,
	/// THE EARS: at 0 both ears hear the same; up, the right ear's modulation is turned over (stereo from the modulators' polarity).
	Width,
	/// ROUND EVERY BASIC SHAPES LANE'S PITCH TO THE NEAREST WHOLE HARMONIC RATIO, after the lane's own pitch controls.
	Snap,
	kCount,
};

inline constexpr const char* kOffOnNames[] = { "Off", "On" };
/// THE FM INDEX'S TOP, in cycles of phase at full level (the voice scales it down where the receiving slot would be driven past 70 kHz).
inline constexpr double kFmIndexMax = 4.0;

struct Settings {
	bool enabled = true;
	float master = 1.0f;
	float width = 0.0f;
	bool snap = false;

	friend bool operator==(const Settings&, const Settings&) = default;
};

using Row = std::array<float, static_cast<size_t>(Param::kCount)>;

Settings stateOf(const Row& row, size_t fieldsPresent);
Row rowOf(const Settings& settings);

inline constexpr const char* kTags[] = { "generator", "fm", "container" };

/// THE EIGHTEEN ROUTE KNOBS, ABSORBED by the oscillators' warp slots (`fmsrc_warp*`): a route is now a warp (PM, AM or RM from a later oscillator) on the receiving oscillator.
inline constexpr device::RetiredKey kRetiredKeys[] = {
	{ "fmrack_route_ab_fm", "2026-12-08", "absorbed by the oscillators' warp slots (fmsrc_warp1_*, fmsrc_warp2_*)" },
	{ "fmrack_route_ab_am", "2026-12-08", "absorbed by the oscillators' warp slots (fmsrc_warp1_*, fmsrc_warp2_*)" },
	{ "fmrack_route_ab_ring", "2026-12-08", "absorbed by the oscillators' warp slots (fmsrc_warp1_*, fmsrc_warp2_*)" },
	{ "fmrack_route_ac_fm", "2026-12-08", "absorbed by the oscillators' warp slots (fmsrc_warp1_*, fmsrc_warp2_*)" },
	{ "fmrack_route_ac_am", "2026-12-08", "absorbed by the oscillators' warp slots (fmsrc_warp1_*, fmsrc_warp2_*)" },
	{ "fmrack_route_ac_ring", "2026-12-08", "absorbed by the oscillators' warp slots (fmsrc_warp1_*, fmsrc_warp2_*)" },
	{ "fmrack_route_ad_fm", "2026-12-08", "absorbed by the oscillators' warp slots (fmsrc_warp1_*, fmsrc_warp2_*)" },
	{ "fmrack_route_ad_am", "2026-12-08", "absorbed by the oscillators' warp slots (fmsrc_warp1_*, fmsrc_warp2_*)" },
	{ "fmrack_route_ad_ring", "2026-12-08", "absorbed by the oscillators' warp slots (fmsrc_warp1_*, fmsrc_warp2_*)" },
	{ "fmrack_route_bc_fm", "2026-12-08", "absorbed by the oscillators' warp slots (fmsrc_warp1_*, fmsrc_warp2_*)" },
	{ "fmrack_route_bc_am", "2026-12-08", "absorbed by the oscillators' warp slots (fmsrc_warp1_*, fmsrc_warp2_*)" },
	{ "fmrack_route_bc_ring", "2026-12-08", "absorbed by the oscillators' warp slots (fmsrc_warp1_*, fmsrc_warp2_*)" },
	{ "fmrack_route_bd_fm", "2026-12-08", "absorbed by the oscillators' warp slots (fmsrc_warp1_*, fmsrc_warp2_*)" },
	{ "fmrack_route_bd_am", "2026-12-08", "absorbed by the oscillators' warp slots (fmsrc_warp1_*, fmsrc_warp2_*)" },
	{ "fmrack_route_bd_ring", "2026-12-08", "absorbed by the oscillators' warp slots (fmsrc_warp1_*, fmsrc_warp2_*)" },
	{ "fmrack_route_cd_fm", "2026-12-08", "absorbed by the oscillators' warp slots (fmsrc_warp1_*, fmsrc_warp2_*)" },
	{ "fmrack_route_cd_am", "2026-12-08", "absorbed by the oscillators' warp slots (fmsrc_warp1_*, fmsrc_warp2_*)" },
	{ "fmrack_route_cd_ring", "2026-12-08", "absorbed by the oscillators' warp slots (fmsrc_warp1_*, fmsrc_warp2_*)" },
};

inline constexpr device::Traits kTraits {
	.tag = "fmrack",
	.name = "FM",
	.hasCard = false,
	.hasExpanded = false,
	// NOT POLY ITSELF: the lanes' devices are, each for itself.
	.perVoiceControl = -1,
	.enableControl = static_cast<int>(Param::Enabled),
	.tags = kTags,
	// AN OSCILLATOR-TYPE SOURCE: it sits in the root chain and nowhere else, and runs first, per voice.
	.retiredKeys = kRetiredKeys,
	.source = true,
	// ITS OWN CHAINS ARE ITS LANES: no pre or post chain, no furniture.
	.siteLanes = device::Traits::SiteLanes::None,
};

inline constexpr device::ParamDesc kParamDescs[] = {
    {.key = "fmrack_enabled", .name = "FM Enabled", .min = 0.0, .max = 1.0, .def = 1.0, .stepped = true,
     .unit = device::Unit::Choice, .names = kOffOnNames, .modulatable = true, .tooltip = "Whether the four slots sound"},
    {.key = "fmrack_master", .name = "FM Master", .min = 0.0, .max = 1.0, .def = 1.0, .stepped = false,
     .unit = device::Unit::Percent, .names = {}, .modulatable = true,
     .tooltip = "The output level over the four slots' sum (linear gain)."},
    {.key = "fmrack_width", .name = "FM Width", .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false,
     .unit = device::Unit::Percent, .names = {}, .modulatable = true,
     .tooltip = "Stereo from the modulators' polarity: at 0 both ears get the same sound; at 1 the right ear's modulation is turned over, so the two ears sit on opposite sides of the sound."},
    {.key = "fmrack_snap", .name = "FM Snap Ratios", .min = 0.0, .max = 1.0, .def = 0.0, .stepped = true,
     .unit = device::Unit::Choice, .names = kOffOnNames,
     .tooltip = "Rounds the pitch of every Basic Shapes slot to the nearest whole harmonic ratio (octave, twelfth, two octaves, ...) after its own pitch controls, so FM stays harmonic."},
};
static_assert(std::size(kParamDescs) == static_cast<size_t>(Param::kCount));

extern const device::AudioOps kAudioOps;
extern const device::ContainerOps kContainerOps;
extern const device::NoteOps kNoteOps;

inline constexpr device::Descriptor kDescriptor {
	.traits = kTraits,
	.params = kParamDescs,
	.outputs = {},
	.audio = &kAudioOps,
	.notes = &kNoteOps,
	.container = &kContainerOps,
	.category = device::Category::Oscillators,
};

/// THE CHAIN OF LANE `lane` (0 = A .. 3 = D) in an instance's storage, for the editor and the tests; null for a lane that does not exist.
[[nodiscard]] rack::InnerChain* laneOf(void* storage, size_t lane) noexcept;

/// **THE BODY OF A NEW FM RACK: FOUR LANES, EACH HOLDING ONE FM SOURCE** — what the old FM engine's defaults sounded as: lane A a sine at full level, B a basic source and C noise and D a sub oscillator, each at
/// level zero. Built through the holder's own ops against `catalogue` (which must know FM Source), so it is a body the holder loads like any saved one. MESSAGE THREAD (it allocates); empty if the catalogue
/// cannot build a source.
[[nodiscard]] std::vector<uint8_t> defaultBody(const device::Catalogue& catalogue);

/// **CAN A LANE SEND ITS SOUND TO AN EARLIER LANE** (as FM, AM or ring, the routes a Warp slot makes), and by which road. A lane's modulation is its SOUND-MAKER's own output, taken before every effect in the lane;
/// the effects shape only what is heard. The sound-maker is the lane's Oscillator if it has one, else its first device tagged as a generator. NATIVE: the Oscillator's oversampled output, the kernel's own hand-off
/// at four times the rate, whatever follows it. POST: a generator's output at the host rate, taken right after it and before any later device, upsampled by the receiver (a delay of about 25 inner samples);
/// the generator must run per voice. REFUSED: the routes from the lane are inert (the receiver hears no modulation from it), for a `SendRefusal` reason.
enum class SendPath : uint8_t { Native, Post, Refused };
enum class SendRefusal : uint8_t {
	None,
	BusDevice,   ///< the lane's generator does not run per voice: its Poly is off, it has no Poly switch, or it is a container
	Latent,      ///< the lane's generator declares a latency per voice
	NoGenerator, ///< the lane has no Oscillator and no device that makes sound of its own
};
/// What the editor may say beside a verdict that is not a refusal.
enum class SendNote : uint8_t {
	None,
	BeforeDevices, ///< a device follows the sound-maker: the modulation is taken before the lane's devices
};
struct CanSend {
	SendPath path = SendPath::Refused;
	SendRefusal reason = SendRefusal::NoGenerator;
	SendNote note = SendNote::None;
	size_t sender = 0; ///< the lane position (0 = first) of the sound-maker, where there is one; not part of the comparison
	friend bool operator==(const CanSend& a, const CanSend& b) { return a.path == b.path && a.reason == b.reason && a.note == b.note; }
};
/// WHAT LANE `lane` CAN SEND, as the last block's drain found its devices (a lane's Poly switches are read there); a lane that does not exist is Refused for NoGenerator. Safe to call from any thread: it reads a cached word.
[[nodiscard]] CanSend canSend(const void* storage, size_t lane) noexcept;
/// **THE PARTS ONE NOTE COSTS ACROSS THE LANES**: the sum of every rendering lane's Oscillator Count (at least 1), as the last block's drain found it. The synth's note limit divides its budget by it. Safe from any thread (an atomic word).
/// **WHAT ONE LANE'S SLOT COSTS A NOTE, IN PARTS**: its parts, twice where its ears are rendered apart (a stereo route reaches a control that makes it render once for each ear, or it takes by FM, AM or ring from a
/// slot that does). A stereo Level alone is one render at two gains and costs no more. The one place the doubling is written.
[[nodiscard]] constexpr int laneSlotCost(int parts, bool earsApart) noexcept { return parts * (earsApart ? 2 : 1); }

[[nodiscard]] int partsPerNote(const void* storage) noexcept;
/// WHAT VOICE `voice` COSTS: the evaluations its note runs, taken at its start (0 when it is idle or fading out). The sum over the live voices is what the synth keeps within its budget.
[[nodiscard]] int voiceCost(const void* storage, size_t voice) noexcept;
/// **WHAT THE LAST LOAD NOTED IN EACH LANE, TAKEN ONCE**: one line per lane that noted anything, in lane order, as "Lane B: " + the line a top-level load of the same patch would give ("Loaded with changes: 'x' is not a device this
/// build has (kept in its place)"). The second call finds none until another load; a new load replaces a lane's untaken note. MESSAGE THREAD. `storage` is the holder's instance, as the host's body carrier files it
/// (`ContainerBodies::surfaceOf(device)`), the pointer `laneOf` takes. Not persisted: it reports a load.
[[nodiscard]] std::vector<std::string> takeLoadNotes(void* storage);
/// TEST ONLY: how many host samples lane `lane`'s generator tap has delivered since the holder was built (0 for a lane that sends natively or not at all).
[[nodiscard]] long postTapForTest(const void* storage, size_t lane) noexcept;

/// TEST ONLY: record outer voice `voice`'s joint render's applied value of `what` at every host sample into `out` (null stops). See `fmx::Voice::traceForTest`.
void traceForTest(void* storage, size_t voice, fmx::Probe what, int index, std::vector<float>* out);
/// TEST ONLY: outer voice `voice`'s joint FM voice, read (null past the voice count).
[[nodiscard]] const fmx::Voice* jointVoiceForTest(const void* storage, size_t voice) noexcept;

} // namespace feathers::fx::fmrack