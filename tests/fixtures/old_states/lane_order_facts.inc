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

// THE FX LANE'S ORDER, AS A FIXTURE FACT (included by test_clap_render.cpp, and by the generator): one line per lane device, read from a plugin that loaded
// the blob through the test extension — whether it is enabled, whether it is Poly, and its cutoff. The generator wrote these from the OLD build's own getters
// at the old order; a build that moves devices on load is read against the order it should have moved them to.

#include "fixtures/old_states/synth_macros_facts.inc"

namespace {

namespace lo {

struct LaneDevice {
	char kind = 'F'; ///< F a filter, S a shaper
	int enabled = 0;
	int poly = 0;
	double value = 0.0; ///< a filter's cutoff, a shaper's drive
};

/// Every lane device of the loaded plugin, in order: filters and shapers, told apart by the control names each answers to.
std::vector<LaneDevice> readLane(const clap_plugin* p) {
	const auto* chain = testChainOf(p);
	std::vector<LaneDevice> lane;
	const uint32_t count = chain->device_count(p);
	for (uint32_t at = 0; at < count; ++at) {
		double base = 0.0;
		double resolved = 0.0;
		LaneDevice d;
		d.kind = chain->engine_control(p, at, "Filter Enabled", &base, &resolved) ? 'F' : 'S';
		const char* enabled = d.kind == 'F' ? "Filter Enabled" : "Enabled";
		const char* poly = d.kind == 'F' ? "Filter Poly" : "Shaper Poly";
		const char* value = d.kind == 'F' ? "Filter Cutoff" : "Shaper Drive";
		REQUIRE(chain->engine_control(p, at, enabled, &base, &resolved));
		d.enabled = base >= 0.5 ? 1 : 0;
		REQUIRE(chain->engine_control(p, at, poly, &base, &resolved));
		d.poly = base >= 0.5 ? 1 : 0;
		REQUIRE(chain->engine_control(p, at, value, &base, &resolved));
		d.value = base;
		lane.push_back(d);
	}
	return lane;
}

[[maybe_unused]] std::string line(size_t at, const LaneDevice& d) {
	return "lane " + std::to_string(at) + " kind " + std::string(1, d.kind) + " enabled " + std::to_string(d.enabled) + " poly " + std::to_string(d.poly)
	       + " value " + sm::num(d.value);
}

} // namespace lo

} // namespace
