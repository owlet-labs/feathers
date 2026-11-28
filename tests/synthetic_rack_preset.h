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

#include "doctest.h"

#include "backplane/block_context.h"
#include "fx/delay/delay_types.h"
#include "fx/filter/filter_types.h"
#include "plugin/chain_preset.h"
#include "plugin/device_registry.h"
#include "plugin/factory_presets.h"
#include "plugin/preset_store.h"
#include "rack/inner_chain.h"
#include "rack/parallel_rack.h"
#include "rack/rack_axes.h"
#include "rack/rack_bridge.h"
#include "rack/rack_engine.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// A RACK PRESET BUILT IN THE TEST, and the set the Rack preset cases run over: this one, then every Rack preset the
// plugin carries. The set is never empty, so a case over it holds something whatever presets/factory holds.

namespace feathers::test {

/// What the synthetic preset holds: Bands mode, this many chains, each a Filter then a Delay, with the Rack's macro 1
/// routed into each chain's Filter at this amount.
inline constexpr size_t kSyntheticRackChains = 3;
inline constexpr float kSyntheticRackRoute = 0.5f;

inline size_t syntheticControl(const device::Descriptor& d, std::string_view key) {
	for (size_t i = 0; i < d.params.size(); ++i) {
		if (d.params[i].key != nullptr && key == d.params[i].key) {
			return i;
		}
	}
	FAIL("no control keyed " << key);
	return 0;
}

/// THE PRESET'S PAYLOAD, built in a live Rack and captured through the browser's own road.
inline std::vector<uint8_t> syntheticRackPreset() {
	rack::RackEngine engine { rack::kRackAxes, hostCatalogue() };
	engine.prepare(48000.0, 4096);
	rack::RackBridge top(engine, nullptr, rack::RackBridge::HostSlots::OwnPool);
	std::vector<float> l(64, 0.0f);
	std::vector<float> r(64, 0.0f);
	const auto settle = [&] {
		for (int b = 0; b < 4; ++b) {
			top.drain();
			engine.processStereo(l.data(), r.data(), 64, backplane::unknownBlock());
			top.publish(engine);
			top.reapRetired();
		}
	};
	const DeviceInstanceId id = top.addDevice(rack::parallel::kTraits.tag);
	REQUIRE(id != kNoInstance);
	settle();
	rack::parallel::Rack* rk = rack::parallel::rackOf(top.containerSurfaceOf(id));
	REQUIRE(rk != nullptr);
	while (rk->chainCount() < kSyntheticRackChains) {
		REQUIRE(rk->addChain() != SIZE_MAX);
	}
	settle();
	const device::Descriptor& desc = rackPresetDescriptor();
	top.setField(id, syntheticControl(desc, "rack_mode"), static_cast<float>(rack::parallel::Mode::Bands));
	top.setField(id, syntheticControl(desc, "rack_bands"), 1.0f); // three bands
	top.setField(id, syntheticControl(desc, "macro_1"), 0.4f);
	const size_t cutoff = syntheticControl(fx::filter::kDescriptor, "filter_cutoff_wide");
	for (size_t c = 0; c < kSyntheticRackChains; ++c) {
		rack::InnerChain* chain = rk->chainAt(c);
		REQUIRE(chain != nullptr);
		REQUIRE(chain->bridge() != nullptr);
		rack::RackBridge& in = *chain->bridge();
		const DeviceInstanceId filter = in.addDevice(fx::filter::kTraits.tag);
		const DeviceInstanceId delay = in.addDevice(fx::delay::kTraits.tag);
		REQUIRE(filter != kNoInstance);
		REQUIRE(delay != kNoInstance);
		in.setRouteAmount(backplane::Source::core(0), backplane::Destination::control(filter, cutoff), kSyntheticRackRoute);
	}
	settle();
	std::vector<uint8_t> bytes;
	REQUIRE(captureContainerPreset(top, desc, id, &bytes));
	return bytes;
}

struct NamedRackPreset {
	std::string name;             ///< the file's stem, as a browser lists it
	std::vector<uint8_t> payload; ///< metadata stripped
};

inline std::vector<NamedRackPreset> rackPresetsUnderTest() {
	std::vector<NamedRackPreset> out { { "Synthetic Bands", syntheticRackPreset() } };
	for (const FactoryPresetFile& f : factoryPresetFiles()) {
		if (!f.path.starts_with("Racks/")) {
			continue;
		}
		const size_t slash = f.path.rfind('/');
		const std::string_view leaf = f.path.substr(slash + 1);
		NamedRackPreset preset { std::string(leaf.substr(0, leaf.rfind('.'))), {} };
		PresetMeta meta;
		REQUIRE(PresetStore::decode(std::vector<uint8_t>(f.bytes.begin(), f.bytes.end()), &meta, &preset.payload));
		out.push_back(std::move(preset));
	}
	return out;
}

} // namespace feathers::test
