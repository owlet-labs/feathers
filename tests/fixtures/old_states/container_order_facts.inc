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

// CONTAINERS IN THE FX LANE, AS A FIXTURE FACT (included by test_clap_render.cpp, and by the generator): a lane of filters (F), shapers (S), Chains (C) and
// Racks (R, one chain) read back from a plugin that loaded a blob, as a tree of nodes — each its kind, whether it is on, whether it is Poly, and its cutoff or
// drive. The generator wrote the blobs on the build that ran a Poly device ahead of every bus device whatever the order said; a build that moves devices on
// load is read against the tree it should have left.

#include "fixtures/old_states/synth_macros_facts.inc"
#include "fx/shaper/shaper_types.h"
#include "rack/rack_device.h"

namespace {

namespace co {

struct Node {
	char kind = 'F';
	bool on = true;
	bool poly = false;
	double value = 0.0; ///< a filter's cutoff in Hz, a shaper's drive
	std::vector<Node> kids;
};

inline Node F(bool on, bool poly, double hz) { return { 'F', on, poly, hz, {} }; }
inline Node S(bool poly, double drive) { return { 'S', true, poly, drive, {} }; }
inline Node C(std::vector<Node> kids) { return { 'C', true, false, 0.0, std::move(kids) }; }
inline Node R(std::vector<Node> kids) { return { 'R', true, false, 0.0, std::move(kids) }; }

namespace flt = feathers::fx::filter;
namespace shp = feathers::fx::shaper;

/// ONE DEVICE OF A CONTAINER'S BRIDGE, read.
Node readInner(feathers::rack::RackBridge& bridge, size_t at) {
	const feathers::DeviceInstanceId id = bridge.deviceAtPosition(at);
	const feathers::device::Descriptor* d = bridge.descriptorOf(id);
	REQUIRE(d != nullptr);
	Node n;
	if (feathers::device::sameTag(d->traits.tag, flt::kTraits.tag)) {
		n.kind = 'F';
		n.on = bridge.fieldAt(id, static_cast<size_t>(flt::Param::Enabled)) >= 0.5f;
		n.poly = bridge.fieldAt(id, static_cast<size_t>(flt::Param::Poly)) >= 0.5f;
		n.value = std::exp2(static_cast<double>(bridge.fieldAt(id, static_cast<size_t>(flt::Param::Cutoff))));
	}
	else {
		REQUIRE(feathers::device::sameTag(d->traits.tag, shp::kTraits.tag));
		n.kind = 'S';
		n.on = bridge.fieldAt(id, static_cast<size_t>(shp::Param::Enabled)) >= 0.5f;
		n.poly = bridge.fieldAt(id, static_cast<size_t>(shp::Param::Poly)) >= 0.5f;
		n.value = bridge.fieldAt(id, static_cast<size_t>(shp::Param::Drive));
	}
	return n;
}

std::vector<Node> readBridge(feathers::rack::RackBridge& bridge) {
	std::vector<Node> out;
	for (size_t i = 0; i < bridge.chainLength(); ++i) {
		out.push_back(readInner(bridge, i));
	}
	return out;
}

/// THE LANE, read according to `kinds` (what stands at each position: F S C R) — the kinds are the caller's, since the lane's own devices carry no kind a getter names.
std::vector<Node> readLane(const clap_plugin* p, const std::string& kinds) {
	const auto* chain = testChainOf(p);
	REQUIRE(chain->device_count(p) == kinds.size());
	std::vector<Node> lane;
	for (uint32_t at = 0; at < kinds.size(); ++at) {
		Node n;
		n.kind = kinds[at];
		double base = 0.0;
		double resolved = 0.0;
		if (n.kind == 'F') {
			REQUIRE(chain->engine_control(p, at, "Filter Enabled", &base, &resolved));
			n.on = base >= 0.5;
			REQUIRE(chain->engine_control(p, at, "Filter Poly", &base, &resolved));
			n.poly = base >= 0.5;
			REQUIRE(chain->engine_control(p, at, "Filter Cutoff", &base, &resolved));
			n.value = std::exp2(base);
		}
		else if (n.kind == 'S') {
			REQUIRE(chain->engine_control(p, at, "Enabled", &base, &resolved));
			n.on = base >= 0.5;
			REQUIRE(chain->engine_control(p, at, "Shaper Poly", &base, &resolved));
			n.poly = base >= 0.5;
			REQUIRE(chain->engine_control(p, at, "Shaper Drive", &base, &resolved));
			n.value = base;
		}
		else if (n.kind == 'C') {
			void* storage = const_cast<void*>(chain->device_storage(p, at));
			feathers::rack::RackBridge* bridge = feathers::rack::bridgeOf(storage);
			REQUIRE(bridge != nullptr);
			n.kids = readBridge(*bridge);
		}
		else {
			void* storage = const_cast<void*>(chain->device_storage(p, at));
			feathers::rack::parallel::Rack* rack = feathers::rack::parallel::rackOf(storage);
			REQUIRE(rack != nullptr);
			REQUIRE(rack->chainCount() >= 1);
			REQUIRE(rack->chainAt(0)->bridge() != nullptr);
			n.kids = readBridge(*rack->chainAt(0)->bridge());
		}
		lane.push_back(std::move(n));
	}
	return lane;
}

std::string text(const std::vector<Node>& nodes, int depth = 0) {
	std::string out;
	for (const Node& n : nodes) {
		char buffer[160];
		std::snprintf(buffer, sizeof(buffer), "%*s%c on %d poly %d value %.1f\n", depth * 2, "", n.kind, n.on ? 1 : 0, n.poly ? 1 : 0, n.value);
		out += buffer;
		out += text(n.kids, depth + 1);
	}
	return out;
}

} // namespace co

} // namespace
