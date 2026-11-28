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

// THE OLD-STATE FIXTURE GENERATOR, STANDALONE RACK (included by test_rack_plugin.cpp only under FEATHERS_OLD_STATE_GEN, on the OLD code).
// See generate_synth.inc and common.inc. Writes only under FEATHERS_OLD_STATE_DIR.

#include "fixtures/old_states/common.inc"

TEST_CASE("OLD STATE FIXTURES (generator, env-guarded): the standalone Rack plugin, two chains with a filter each, macros named, typed, bipolar and routed" * doctest::skip(std::getenv("FEATHERS_OLD_STATE_DIR") == nullptr)) {
	using namespace oldstate;
	Venue v;
	pr::Rack& theRack = rackOf(v);
	if (theRack.chainCount() < 2) {
		REQUIRE(theRack.addChain() != SIZE_MAX);
	}
	const device::Descriptor& fd = fx::filter::kDescriptor;
	size_t cutoff = fd.params.size();
	size_t res = fd.params.size();
	for (size_t i = 0; i < fd.params.size(); ++i) {
		cutoff = std::strcmp(fd.params[i].key, "filter_cutoff_wide") == 0 ? i : cutoff;
		res = std::strcmp(fd.params[i].key, "filter_res") == 0 ? i : res;
	}
	REQUIRE(cutoff < fd.params.size());
	REQUIRE(res < fd.params.size());
	rack::RackBridge& chainA = *theRack.chainAt(0)->bridge();
	rack::RackBridge& chainB = *theRack.chainAt(1)->bridge();
	const DeviceInstanceId fa = chainA.addDevice(fx::filter::kTraits.tag);
	const DeviceInstanceId fb = chainB.addDevice(fx::filter::kTraits.tag);
	REQUIRE(fa != kNoInstance);
	REQUIRE(fb != kNoInstance);
	theRack.setMacroName(0, "Brightness");
	theRack.setMacroBipolar(1, true);
	theRack.setMacroType(2, device::MacroType::Momentary);
	chainA.setRouteAmount(backplane::Source::core(0), backplane::Destination::control(fa, cutoff), 0.5f);
	chainB.setRouteAmount(backplane::Source::core(1), backplane::Destination::control(fb, res), -0.3f);
	REQUIRE(chainB.setRouteTransfer(backplane::Source::core(1), backplane::Destination::control(fb, res), device::Transfer::Exp));
	// THE RACK'S MACROS ARE ITS OWN HOST PARAMETERS, ids 0x1000 + 3 + n (rack_plugin.h kHostKeys): written 0.7 / 0.25 / 0 as the host does.
	Events ev;
	ev.param(0x1000 + 3, 0.7);
	ev.param(0x1000 + 4, 0.25);
	ev.param(0x1000 + 5, 0.0);
	v.run(512, &ev);
	v.mainThread();
	v.run(512);
	v.mainThread();
	Manifest m;
	m.line("scenario e: standalone Rack plugin");
	for (clap_id id : { clap_id(0x1000 + 3), clap_id(0x1000 + 4), clap_id(0x1000 + 5) }) {
		double value = -1.0;
		REQUIRE(v.params()->get_value(v.plugin, id, &value));
		m.line("host " + std::to_string(id) + " value " + f6(value));
	}
	describeRack(m, "rack", theRack);
	// SAVED THROUGH THE PLUGIN'S OWN state.save; THE RENDER IS TAKEN FROM THE BLOB ITSELF (a fresh plugin loads it, one block and a main-thread visit, then eight
	// blocks of a constant 0.5 input), because the instance built by hand carries the history of its own edits.
	const std::vector<unsigned char> bytes = save(v.plugin);
	Venue again;
	REQUIRE(load(again.plugin, bytes));
	again.run(512);
	again.mainThread();
	std::fill(again.inL.begin(), again.inL.end(), 0.5f);
	std::fill(again.inR.begin(), again.inR.end(), 0.5f);
	std::vector<float> kept;
	for (int b = 0; b < 8; ++b) {
		again.run(256, nullptr, &kept);
	}
	std::string samples;
	for (size_t i = 0; i < 64; ++i) {
		samples += f6(kept[i]) + (i + 1 < 64 ? " " : "");
	}
	m.line("render " + samples);
	for (int b = 0; b < 200; ++b) {
		again.run(256);
	}
	std::vector<float> late;
	again.run(256, nullptr, &late);
	samples.clear();
	for (size_t i = 0; i < 64; ++i) {
		samples += f6(late[i]) + (i + 1 < 64 ? " " : "");
	}
	m.line("renderlate " + samples);
	writeFile("e_rack_plugin.state", bytes.data(), bytes.size());
	const std::string text = manifestText(m);
	writeFile("e_rack_plugin.manifest", text.data(), text.size());
}
