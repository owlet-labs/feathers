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
#include <vector>

namespace feathers::fmx {
enum class Probe : uint8_t;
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
// **THE AUDIO ROUTES BETWEEN LANES** (FM, AM, ring from a later lane into an earlier one) live inside this holder: the eighteen amounts are the holder's own keyed controls (`fmrack_route_<to><from>_<fm|am|ring>`), and the four slots are rendered as ONE
// voice per outer voice (`fmx::Voice`), so a slot's modulator is a tap on a later slot at the voice's oversampled rate, reaching the receiving slot's phase, amplitude or product. A lane's FM Source device is its slot's row (the
// holder reads it, per voice, as the engine last resolved it) and adds nothing of its own; devices after it in the lane still run, on what the lane holds (nothing yet: the per-slot outputs are the next step).
//
// WHAT HOISTING THIS INTO A GENERAL AUDIO-ROUTE LAYER WOULD MOVE: the route record (a keyed source tap, a keyed receiver port with a mode, keyed amounts) out of this device's controls into the rack's routing table; the tap buffers
// and per-tap rate and metadata (peak frequency, per-ear) out of the voice into the engine; the receiver-side processing (the 70 kHz cap, the mip) stays in the receiving device. Names here are by lane and by kind of route, not by FM.

namespace feathers::fx::fmrack {

inline constexpr size_t kLaneCount = 4;
/// THE ROUTES: a lane takes from any LATER one (A from B, C, D; B from C, D; C from D), each as FM, AM and ring — eighteen amounts, in the order of the pairs below.
inline constexpr size_t kPairCount = 6;
inline constexpr size_t kKindsOfRoute = 3;

enum class Param : int {
	Enabled,
	/// THE OUTPUT LEVEL over the four lanes' sum (linear gain).
	Master,
	/// THE EARS: at 0 both ears hear the same; up, the right ear's modulation is turned over (stereo from the modulators' polarity).
	Width,
	/// ROUND EVERY BASIC SHAPES LANE'S PITCH TO THE NEAREST WHOLE HARMONIC RATIO, after the lane's own pitch controls.
	Snap,
	/// THE EIGHTEEN ROUTE AMOUNTS: pair 0 = A takes from B, 1 = A from C, 2 = A from D, 3 = B from C, 4 = B from D, 5 = C from D; each FM, AM, ring.
	RoutesFirst,
	kCount = RoutesFirst + kPairCount * kKindsOfRoute,
};

/// WHICH LANES A PAIR NAMES: the receiver and the later lane it takes from.
struct Pair {
	size_t to;
	size_t from;
};
inline constexpr std::array<Pair, kPairCount> kPairs { { { 0, 1 }, { 0, 2 }, { 0, 3 }, { 1, 2 }, { 1, 3 }, { 2, 3 } } };
[[nodiscard]] constexpr Param routeParam(size_t pair, size_t kind) { return static_cast<Param>(static_cast<size_t>(Param::RoutesFirst) + pair * kKindsOfRoute + kind); }
inline constexpr const char* kOffOnNames[] = { "Off", "On" };
/// THE FM INDEX'S TOP, in cycles of phase at full level (the voice scales it down where the receiving slot would be driven past 70 kHz).
inline constexpr double kFmIndexMax = 4.0;

struct Settings {
	bool enabled = true;
	float master = 1.0f;
	float width = 0.0f;
	bool snap = false;
	/// [pair][0 FM, 1 AM, 2 ring]
	std::array<std::array<float, kKindsOfRoute>, kPairCount> route {};

	friend bool operator==(const Settings&, const Settings&) = default;
};

using Row = std::array<float, static_cast<size_t>(Param::kCount)>;

Settings stateOf(const Row& row, size_t fieldsPresent);
Row rowOf(const Settings& settings);

inline constexpr const char* kTags[] = { "generator", "fm", "container" };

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
    {.key = "fmrack_route_ab_fm", .name = "FM B to A FM", .min = 0.0, .max = kFmIndexMax, .def = 0.0, .stepped = false,
     .unit = device::Unit::Number, .names = {}, .modulatable = true,
     .tooltip = "Frequency modulation of slot A by slot B, as a phase offset in cycles at full level. Not available where slot A is Noise (it has no phase). The index is scaled down where A would be driven past 70 kHz."},
    {.key = "fmrack_route_ab_am", .name = "FM B to A AM", .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false,
     .unit = device::Unit::Percent, .names = {}, .modulatable = true,
     .tooltip = "Amplitude modulation of slot A by slot B: at 1, A is scaled by one plus B."},
    {.key = "fmrack_route_ab_ring", .name = "FM B to A Ring", .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false,
     .unit = device::Unit::Percent, .names = {}, .modulatable = true,
     .tooltip = "Ring modulation of slot A by slot B: at 1, A is multiplied by B."},
    {.key = "fmrack_route_ac_fm", .name = "FM C to A FM", .min = 0.0, .max = kFmIndexMax, .def = 0.0, .stepped = false,
     .unit = device::Unit::Number, .names = {}, .modulatable = true,
     .tooltip = "Frequency modulation of slot A by slot C, as a phase offset in cycles at full level. Not available where slot A is Noise (it has no phase). The index is scaled down where A would be driven past 70 kHz."},
    {.key = "fmrack_route_ac_am", .name = "FM C to A AM", .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false,
     .unit = device::Unit::Percent, .names = {}, .modulatable = true,
     .tooltip = "Amplitude modulation of slot A by slot C: at 1, A is scaled by one plus C."},
    {.key = "fmrack_route_ac_ring", .name = "FM C to A Ring", .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false,
     .unit = device::Unit::Percent, .names = {}, .modulatable = true,
     .tooltip = "Ring modulation of slot A by slot C: at 1, A is multiplied by C."},
    {.key = "fmrack_route_ad_fm", .name = "FM D to A FM", .min = 0.0, .max = kFmIndexMax, .def = 0.0, .stepped = false,
     .unit = device::Unit::Number, .names = {}, .modulatable = true,
     .tooltip = "Frequency modulation of slot A by slot D, as a phase offset in cycles at full level. Not available where slot A is Noise (it has no phase). The index is scaled down where A would be driven past 70 kHz."},
    {.key = "fmrack_route_ad_am", .name = "FM D to A AM", .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false,
     .unit = device::Unit::Percent, .names = {}, .modulatable = true,
     .tooltip = "Amplitude modulation of slot A by slot D: at 1, A is scaled by one plus D."},
    {.key = "fmrack_route_ad_ring", .name = "FM D to A Ring", .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false,
     .unit = device::Unit::Percent, .names = {}, .modulatable = true,
     .tooltip = "Ring modulation of slot A by slot D: at 1, A is multiplied by D."},
    {.key = "fmrack_route_bc_fm", .name = "FM C to B FM", .min = 0.0, .max = kFmIndexMax, .def = 0.0, .stepped = false,
     .unit = device::Unit::Number, .names = {}, .modulatable = true,
     .tooltip = "Frequency modulation of slot B by slot C, as a phase offset in cycles at full level. Not available where slot B is Noise (it has no phase). The index is scaled down where B would be driven past 70 kHz."},
    {.key = "fmrack_route_bc_am", .name = "FM C to B AM", .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false,
     .unit = device::Unit::Percent, .names = {}, .modulatable = true,
     .tooltip = "Amplitude modulation of slot B by slot C: at 1, B is scaled by one plus C."},
    {.key = "fmrack_route_bc_ring", .name = "FM C to B Ring", .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false,
     .unit = device::Unit::Percent, .names = {}, .modulatable = true,
     .tooltip = "Ring modulation of slot B by slot C: at 1, B is multiplied by C."},
    {.key = "fmrack_route_bd_fm", .name = "FM D to B FM", .min = 0.0, .max = kFmIndexMax, .def = 0.0, .stepped = false,
     .unit = device::Unit::Number, .names = {}, .modulatable = true,
     .tooltip = "Frequency modulation of slot B by slot D, as a phase offset in cycles at full level. Not available where slot B is Noise (it has no phase). The index is scaled down where B would be driven past 70 kHz."},
    {.key = "fmrack_route_bd_am", .name = "FM D to B AM", .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false,
     .unit = device::Unit::Percent, .names = {}, .modulatable = true,
     .tooltip = "Amplitude modulation of slot B by slot D: at 1, B is scaled by one plus D."},
    {.key = "fmrack_route_bd_ring", .name = "FM D to B Ring", .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false,
     .unit = device::Unit::Percent, .names = {}, .modulatable = true,
     .tooltip = "Ring modulation of slot B by slot D: at 1, B is multiplied by D."},
    {.key = "fmrack_route_cd_fm", .name = "FM D to C FM", .min = 0.0, .max = kFmIndexMax, .def = 0.0, .stepped = false,
     .unit = device::Unit::Number, .names = {}, .modulatable = true,
     .tooltip = "Frequency modulation of slot C by slot D, as a phase offset in cycles at full level. Not available where slot C is Noise (it has no phase). The index is scaled down where C would be driven past 70 kHz."},
    {.key = "fmrack_route_cd_am", .name = "FM D to C AM", .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false,
     .unit = device::Unit::Percent, .names = {}, .modulatable = true,
     .tooltip = "Amplitude modulation of slot C by slot D: at 1, C is scaled by one plus D."},
    {.key = "fmrack_route_cd_ring", .name = "FM D to C Ring", .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false,
     .unit = device::Unit::Percent, .names = {}, .modulatable = true,
     .tooltip = "Ring modulation of slot C by slot D: at 1, C is multiplied by D."},
};
static_assert(std::size(kParamDescs) == static_cast<size_t>(Param::kCount));

extern const device::AudioOps kAudioOps;
extern const device::ContainerOps kContainerOps;

inline constexpr device::Descriptor kDescriptor {
	.traits = kTraits,
	.params = kParamDescs,
	.outputs = {},
	.audio = &kAudioOps,
	.container = &kContainerOps,
	.category = device::Category::Oscillators,
};

/// THE CHAIN OF LANE `lane` (0 = A .. 3 = D) in an instance's storage, for the editor and the tests; null for a lane that does not exist.
[[nodiscard]] rack::InnerChain* laneOf(void* storage, size_t lane) noexcept;

/// **THE BODY OF A NEW FM RACK: FOUR LANES, EACH HOLDING ONE FM SOURCE** — what the old FM engine's defaults sounded as: lane A a sine at full level, B a basic source and C noise and D a sub oscillator, each at
/// level zero. Built through the holder's own ops against `catalogue` (which must know FM Source), so it is a body the holder loads like any saved one. MESSAGE THREAD (it allocates); empty if the catalogue
/// cannot build a source.
[[nodiscard]] std::vector<uint8_t> defaultBody(const device::Catalogue& catalogue);

/// TEST ONLY: record outer voice `voice`'s joint render's applied value of `what` at every host sample into `out` (null stops). See `fmx::Voice::traceForTest`.
void traceForTest(void* storage, size_t voice, fmx::Probe what, int index, std::vector<float>* out);

} // namespace feathers::fx::fmrack