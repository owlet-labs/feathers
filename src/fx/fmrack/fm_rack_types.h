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
// THE AUDIO ROUTES BETWEEN LANES (FM, AM, ring from a later lane into an earlier one) are the next step and live inside this holder; this step has none, so the lanes simply sum.

namespace feathers::fx::fmrack {

enum class Param : int {
	Enabled,
	/// THE OUTPUT LEVEL over the four lanes' sum (linear gain).
	Master,
	kCount,
};

inline constexpr size_t kLaneCount = 4;
inline constexpr const char* kOffOnNames[] = { "Off", "On" };

struct Settings {
	bool enabled = true;
	float master = 1.0f;

	friend bool operator==(const Settings&, const Settings&) = default;
};

using Row = std::array<float, static_cast<size_t>(Param::kCount)>;

Settings stateOf(const Row& row, size_t fieldsPresent);
Row rowOf(const Settings& settings);

inline constexpr const char* kTags[] = { "generator", "fm", "container" };

inline constexpr device::Traits kTraits {
	.tag = "fmrack",
	.name = "FM Rack",
	.hasCard = false,
	.hasExpanded = false,
	// NOT POLY ITSELF: the lanes' devices are, each for itself.
	.perVoiceControl = -1,
	.enableControl = static_cast<int>(Param::Enabled),
	.tags = kTags,
	// ITS OWN CHAINS ARE ITS LANES: no pre or post chain, no furniture.
	.siteLanes = device::Traits::SiteLanes::None,
};

inline constexpr device::ParamDesc kParamDescs[] = {
    {.key = "fmrack_enabled", .name = "FM Rack Enabled", .min = 0.0, .max = 1.0, .def = 1.0, .stepped = true,
     .unit = device::Unit::Choice, .names = kOffOnNames, .modulatable = true, .tooltip = "Whether the four slots sound"},
    {.key = "fmrack_master", .name = "FM Rack Master", .min = 0.0, .max = 1.0, .def = 1.0, .stepped = false,
     .unit = device::Unit::Percent, .names = {}, .modulatable = true,
     .tooltip = "The output level over the four slots' sum (linear gain)."},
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

} // namespace feathers::fx::fmrack
