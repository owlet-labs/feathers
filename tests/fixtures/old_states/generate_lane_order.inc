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

// THE LANE-ORDER FIXTURE GENERATOR (included by test_clap_render.cpp only under FEATHERS_OLD_STATE_GEN, on the code the fixtures are to describe: the build
// that runs a Poly device before every bus device whatever the lane's order says). Each scenario is a lane of filters built through the test extension and saved
// by the plugin's own state.save; the manifest lists the lane as that build reads it back, and stores its renders (eight blocks, and 200 later, of a held C4).
// Writes only under FEATHERS_OLD_STATE_DIR; skipped without it.

#include "fixtures/old_states/lane_order_facts.inc"

namespace {

namespace logen {

struct Dev {
	char kind; ///< F a filter (value: cutoff in Hz), S a shaper (value: drive)
	bool enabled;
	bool poly;
	double value;
};

void generate(const char* name, const std::vector<Dev>& lane) {
	const char* dir = std::getenv("FEATHERS_OLD_STATE_DIR");
	if (dir == nullptr) {
		return;
	}
	HostedPlugin builder;
	const clap_plugin* p = builder.plugin();
	const auto* chain = testChainOf(p);
	// THE SYNTH'S OWN DEFAULT FILTER IS POSITION 0 (a lane starts with a filter); the rest are added after it.
	REQUIRE(lane[0].kind == 'F');
	for (size_t at = 1; at < lane.size(); ++at) {
		REQUIRE(chain->add_device(p, lane[at].kind == 'F' ? feathers::fx::filter::kTraits.tag : feathers::fx::shaper::kTraits.tag) != UINT32_MAX);
	}
	settle(builder);
	for (size_t at = 0; at < lane.size(); ++at) {
		const auto pos = static_cast<uint32_t>(at);
		const bool f = lane[at].kind == 'F';
		REQUIRE(chain->set_control(p, pos, f ? "Filter Enabled" : "Enabled", lane[at].enabled ? 1.0 : 0.0));
		REQUIRE(chain->set_control(p, pos, f ? "Filter Poly" : "Shaper Poly", lane[at].poly ? 1.0 : 0.0));
		REQUIRE(chain->set_control(p, pos, f ? "Filter Cutoff" : "Shaper Drive", f ? std::log2(lane[at].value) : lane[at].value));
	}
	settle(builder);
	const std::vector<uint8_t> blob = sm::saveBytes(p);
	smgen::writeFile(std::string(name) + ".state", blob.data(), blob.size());
	HostedPlugin again;
	REQUIRE(sm::loadBytes(again.plugin(), blob));
	settle(again);
	std::ostringstream manifest;
	manifest << "scenario " << name << "\n";
	const std::vector<lo::LaneDevice> read = lo::readLane(again.plugin());
	REQUIRE(read.size() == lane.size());
	for (size_t at = 0; at < read.size(); ++at) {
		manifest << lo::line(at, read[at]) << "\n";
	}
	const sm::Renders renders = sm::render(again);
	manifest << "render " << sm::samples(renders.first) << "\n";
	manifest << "renderlate " << sm::samples(renders.late) << "\n";
	const std::string text = manifest.str();
	smgen::writeFile(std::string(name) + ".manifest", text.data(), text.size());
}

} // namespace logen

} // namespace

TEST_CASE("LANE ORDER FIXTURES: generate (old code only; skipped without FEATHERS_OLD_STATE_DIR)") {
	// A POLY SHAPER AFTER A BUS FILTER: the old build runs the shaper first, in each voice, and the filter after the sum. A shaper does not commute with a
	// filter, so the order is in the sound.
	logen::generate("lane_poly_after_bus", { { 'F', true, false, 900.0 }, { 'S', true, true, 0.8 } });
	// A POLY SHAPER BEFORE A BUS FILTER: nothing for a migration to do.
	logen::generate("lane_poly_before_bus", { { 'F', true, true, 900.0 }, { 'S', true, false, 0.8 } });
	// A POLY SHAPER AFTER A SWITCHED-OFF BUS FILTER: the off one is absent, so nothing moves.
	logen::generate("lane_poly_after_off_bus", { { 'F', false, false, 900.0 }, { 'S', true, true, 0.8 } });
	// TWO POLY DEVICES AFTER ONE BUS FILTER, ONE BUS SHAPER LAST: both Poly ones go ahead of the first bus one, in their order.
	logen::generate("lane_two_poly_after_bus", { { 'F', true, false, 1500.0 }, { 'S', true, true, 0.6 }, { 'F', true, true, 700.0 }, { 'S', true, false, 0.5 } });
}
