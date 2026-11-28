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

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "backplane/block_context.h"
#include "fx/delay/delay_lanes.h"
#include "fx/delay/delay_types.h"
#include "plugin/device_preset.h"
#include "plugin/device_registry.h"
#include "rack/inner_chain.h"
#include "rack/rack_axes.h"
#include "rack/rack_bridge.h"
#include "rack/rack_engine.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <string_view>
#include <vector>

// THE DELAY'S PRESETS, over its FEEDBACK FX lane. Each recipe is built in a live Delay and captured through the device
// preset road; loaded into a FRESH Delay, the lane holds exactly the recipe's devices (by tag, in order) and both hold
// the recipe's values (by name). And Init is the declared defaults over an empty lane.

namespace dl = feathers::fx::delay;
using namespace feathers;

namespace {

constexpr double kRate = 48000.0;

/// One control, by its descriptor NAME: a number, or a Choice by its LABEL.
struct Set {
	const char* name;
	double value = 0.0;
	const char* label = nullptr;
};

struct LaneDevice {
	const char* tag;
	std::vector<Set> sets;
};

struct Recipe {
	const char* name;
	std::vector<Set> delay;
	std::vector<LaneDevice> lane;
};

/// WHAT THE ROUND TRIP IS DRIVEN WITH: numbers and Choices on the Delay and inside its lane, one device and two.
const std::vector<Recipe>& recipes() {
	static const std::vector<Recipe> set {
		{ "one device in the lane",
		  { { "Delay Sync", 0.0, "1/4" }, { "Delay Feedback", 0.55 }, { "Delay Mix", 0.3 }, { "Delay Tone", 0.15 } },
		  { { "PITCH", { { "Pitch Shift", 12.0 } } } } },
		{ "two devices in the lane",
		  { { "Delay Sync", 0.0, "1/8." }, { "Delay Feedback", 0.6 }, { "Delay Mix", 0.35 }, { "Delay Dub", 0.0, "On" },
		    { "Delay Ping-Pong", 0.0, "Stereo" } },
		  { { "PHFL", { { "Phaser Mode", 0.0, "Flanger" } } }, { "flt1", { { "Filter Cutoff", 0.55 } } } } },
	};
	return set;
}

size_t controlNamed(const device::Descriptor& desc, std::string_view name) {
	for (size_t i = 0; i < desc.params.size(); ++i) {
		if (name == desc.params[i].name) {
			return i;
		}
	}
	FAIL("no control " << name << " on " << desc.traits.name);
	return 0;
}

/// A SET'S FIELD VALUE: a number as given, a label as its index in the control's names.
float valueOf(const device::Descriptor& desc, const Set& s) {
	const device::ParamDesc& p = desc.params[controlNamed(desc, s.name)];
	if (s.label == nullptr) {
		return static_cast<float>(s.value);
	}
	for (size_t i = 0; i < p.names.size(); ++i) {
		if (std::string_view(p.names[i]) == s.label) {
			return static_cast<float>(i);
		}
	}
	FAIL("no choice " << s.label << " on " << s.name);
	return 0.0f;
}

/// A DELAY IN A RACK.
struct Rig {
	rack::RackEngine engine { rack::kRackAxes, hostCatalogue() };
	rack::RackBridge bridge { engine };
	DeviceInstanceId id = kNoInstance;
	Rig() {
		engine.prepare(kRate, 4096);
		bridge.prepare(kRate, 4096);
		id = bridge.addDevice(dl::kTraits.tag);
		REQUIRE(id != kNoInstance);
		bridge.drain();
		bridge.publish(engine);
	}
	rack::InnerChain* lane() const { return dl::feedbackLaneOf(bridge.containerSurfaceOf(id)); }
	/// A block of silence through the engine, so edits drain and publish.
	void block() {
		std::vector<float> l(256, 0.0f), r(256, 0.0f);
		bridge.drain();
		engine.processStereo(l.data(), r.data(), 256, backplane::unknownBlock());
		bridge.publish(engine);
	}
};

/// THE RECIPE BUILT IN A LIVE DELAY, captured as preset bytes.
std::vector<uint8_t> capture(const Recipe& r) {
	Rig rig;
	for (const Set& s : r.delay) {
		rig.bridge.setField(rig.id, controlNamed(dl::kDescriptor, s.name), valueOf(dl::kDescriptor, s));
	}
	rack::InnerChain* lane = dl::ensureFeedbackLane(rig.bridge.containerSurfaceOf(rig.id));
	REQUIRE(lane != nullptr);
	for (const LaneDevice& d : r.lane) {
		const device::Descriptor* desc = deviceForTag(d.tag);
		REQUIRE(desc != nullptr);
		const DeviceInstanceId inner = lane->bridge()->addDevice(d.tag);
		REQUIRE(inner != kNoInstance);
		for (const Set& s : d.sets) {
			lane->bridge()->setField(inner, controlNamed(*desc, s.name), valueOf(*desc, s));
		}
	}
	std::vector<uint8_t> bytes;
	REQUIRE(captureDevicePreset(rig.bridge, dl::kDescriptor, rig.id, &bytes));
	return bytes;
}

} // namespace

TEST_CASE("DELAY presets: one captured with devices in the lane loads into a FRESH Delay with its lane's devices and values, by value") {
	for (const Recipe& r : recipes()) {
		const std::string name = r.name;
		CAPTURE(name);
		const std::vector<uint8_t> payload = capture(r);
		Rig rig;
		REQUIRE(applyDevicePreset(rig.bridge, dl::kDescriptor, rig.id, payload, {}) == DevicePresetLoad::Loaded);
		rig.block(); // so the lane's edits drain
		for (const Set& s : r.delay) {
			CAPTURE(s.name);
			CHECK(rig.bridge.fieldAt(rig.id, controlNamed(dl::kDescriptor, s.name)) == valueOf(dl::kDescriptor, s));
		}
		rack::InnerChain* lane = rig.lane();
		REQUIRE(lane != nullptr);
		rack::RackBridge& b = *lane->bridge();
		REQUIRE(b.chainLength() == r.lane.size());
		for (size_t k = 0; k < r.lane.size(); ++k) {
			const DeviceInstanceId inner = b.deviceAtPosition(k);
			const device::Descriptor* desc = b.descriptorOf(inner);
			REQUIRE(desc != nullptr);
			CHECK(device::sameTag(desc->traits.tag, r.lane[k].tag));
			for (const Set& s : r.lane[k].sets) {
				CAPTURE(s.name);
				CHECK(b.fieldAt(inner, controlNamed(*desc, s.name)) == valueOf(*desc, s));
			}
		}
	}
}

TEST_CASE("DELAY presets: Init is the declared defaults and an EMPTY lane — a lane that held devices is emptied") {
	Rig rig;
	rack::InnerChain* lane = dl::ensureFeedbackLane(rig.bridge.containerSurfaceOf(rig.id));
	REQUIRE(lane != nullptr);
	REQUIRE(lane->bridge()->addDevice("flt1") != kNoInstance);
	rig.bridge.setField(rig.id, controlNamed(dl::kDescriptor, "Delay Feedback"), 0.9f);
	REQUIRE(applyDevicePreset(rig.bridge, dl::kDescriptor, rig.id, initDevicePreset(dl::kDescriptor), {})
	        == DevicePresetLoad::Loaded);
	rig.block();
	CHECK(rig.bridge.fieldAt(rig.id, controlNamed(dl::kDescriptor, "Delay Feedback"))
	      == static_cast<float>(dl::kParamDescs[static_cast<size_t>(dl::Param::Feedback)].def));
	REQUIRE(rig.lane() != nullptr);
	CHECK(rig.lane()->bridge()->chainLength() == 0);
}
