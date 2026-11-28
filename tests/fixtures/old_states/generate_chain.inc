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

// THE OLD-STATE FIXTURE GENERATOR, STANDALONE CHAIN AND NOTE RACK (included by test_rack_clap.cpp only under FEATHERS_OLD_STATE_GEN, on the OLD code).
// See generate_synth.inc and common.inc. Writes only under FEATHERS_OLD_STATE_DIR.

#include "fixtures/old_states/common.inc"

namespace {

namespace oldstate {

size_t controlIndexOf(const feathers::device::Descriptor& d, const char* key) {
	for (size_t i = 0; i < d.params.size(); ++i) {
		if (std::string(d.params[i].key) == key) {
			return i;
		}
	}
	FAIL("no such control");
	return 0;
}

/// THE nTH CONTINUOUS CONTROL A MACRO MAY BE ROUTED AT (the note devices are not looked up by key: the first two continuous modulatable ones are the target).
size_t nthModulatable(const feathers::device::Descriptor& d, size_t n) {
	for (size_t i = 0; i < d.params.size(); ++i) {
		if (d.params[i].modulatable && !d.params[i].stepped && n-- == 0) {
			return i;
		}
	}
	FAIL("no modulatable control");
	return 0;
}

/// HOST IDS 0-7, WRITTEN as the host does (param value events) and READ BACK through `params`, by number, with the name the plugin gives each.
void hostValues(Manifest& m, Venue& v, bool write) {
	if (write) {
		SlotEvents ev;
		for (clap_id n = 0; n < 8; ++n) {
			ev.pushParam(n, 0.1 * static_cast<double>(n + 1));
		}
		v.run(ev.input());
		v.settle();
	}
	const clap_plugin_params* params = slotParamsOf(v.plugin);
	for (clap_id n = 0; n < 8; ++n) {
		double value = -1.0;
		REQUIRE(params->get_value(v.plugin, n, &value));
		clap_param_info info {};
		bool named = false;
		for (uint32_t i = 0; i < params->count(v.plugin) && !named; ++i) {
			if (params->get_info(v.plugin, i, &info) && info.id == n) {
				named = true;
			}
		}
		REQUIRE(named);
		m.line("host " + std::to_string(n) + " value " + f6(value) + " name \"" + info.name + "\"");
	}
}

/// SAVED THROUGH THE PLUGIN'S OWN state.save; THE RENDER IS TAKEN FROM THE BLOB ITSELF (a fresh plugin loads it, takes one settle, renders eight blocks of the
/// same tone), because the instance built by hand carries the history of its own edits, which a case that loads a blob cannot reproduce.
void save(const std::string& name, Venue& v, Manifest& m, bool renders) {
	const std::vector<char> bytes = saveState(v.plugin);
	writeFile(name + ".state", bytes.data(), bytes.size());
	if (renders) {
		Venue again;
		REQUIRE(loadRackState(again.plugin, bytes));
		again.settle();
		again.tone();
		const auto first64 = [&] {
			std::string samples;
			for (size_t i = 0; i < 64; ++i) {
				samples += f6(again.l[i]) + (i + 1 < 64 ? " " : "");
			}
			return samples;
		};
		for (int b = 0; b < 8; ++b) {
			again.run();
		}
		m.line("render " + first64());
		for (int b = 0; b < 200; ++b) {
			again.run();
		}
		m.line("renderlate " + first64());
	}
	const std::string text = manifestText(m);
	writeFile(name + ".manifest", text.data(), text.size());
}

} // namespace oldstate

} // namespace

TEST_CASE("OLD STATE FIXTURES (generator, env-guarded): the standalone Chain plugin, macros named, typed, bipolar and routed, host ids 0-7 written" * doctest::skip(std::getenv("FEATHERS_OLD_STATE_DIR") == nullptr)) {
	using namespace oldstate;
	Venue v;
	feathers::rack::RackBridge& bridge = bridgeOf(v);
	const size_t cutoff = controlIndexOf(feathers::fx::filter::kDescriptor, "filter_cutoff_wide");
	const size_t res = controlIndexOf(feathers::fx::filter::kDescriptor, "filter_res");
	const feathers::DeviceInstanceId f1 = bridge.addDevice(feathers::fx::filter::kTraits.tag);
	const feathers::DeviceInstanceId f2 = bridge.addDevice(feathers::fx::filter::kTraits.tag);
	REQUIRE(f1 != feathers::kNoInstance);
	REQUIRE(f2 != feathers::kNoInstance);
	v.settle();
	bridge.setMacroName(0, "Brightness");
	bridge.setMacroBipolar(1, true);
	bridge.setMacroType(2, feathers::device::MacroType::Momentary);
	bridge.setRouteAmount(feathers::backplane::Source::core(0), feathers::backplane::Destination::control(f1, cutoff), 0.5f);
	bridge.setRouteAmount(feathers::backplane::Source::core(1), feathers::backplane::Destination::control(f2, res), -0.3f);
	REQUIRE(bridge.setRouteTransfer(feathers::backplane::Source::core(1), feathers::backplane::Destination::control(f2, res), feathers::device::Transfer::Exp));
	v.settle();
	Manifest m;
	m.line("scenario d: standalone Chain plugin");
	hostValues(m, v, true);
	describeChain(m, "chain", bridge);
	save("d_chain_plugin", v, m, true);
}

TEST_CASE("OLD STATE FIXTURES (generator, env-guarded): the standalone Note Rack plugin, macros routed inside, host ids 0-7 written" * doctest::skip(std::getenv("FEATHERS_OLD_STATE_DIR") == nullptr)) {
	using namespace oldstate;
	namespace arp = feathers::mod::arp;
	Venue v(makeHost(), 512, true);
	feathers::rack::RackBridge& bridge = bridgeOf(v);
	const feathers::DeviceInstanceId a1 = bridge.addDevice(arp::kTraits.tag);
	const feathers::DeviceInstanceId a2 = bridge.addDevice(arp::kTraits.tag);
	REQUIRE(a1 != feathers::kNoInstance);
	REQUIRE(a2 != feathers::kNoInstance);
	v.settle();
	const size_t t1 = nthModulatable(arp::kDescriptor, 0);
	const size_t t2 = nthModulatable(arp::kDescriptor, 1);
	bridge.setMacroName(0, "Brightness");
	bridge.setMacroBipolar(1, true);
	bridge.setMacroType(2, feathers::device::MacroType::Momentary);
	bridge.setRouteAmount(feathers::backplane::Source::core(0), feathers::backplane::Destination::control(a1, t1), 0.5f);
	bridge.setRouteAmount(feathers::backplane::Source::core(1), feathers::backplane::Destination::control(a2, t2), -0.3f);
	REQUIRE(bridge.setRouteTransfer(feathers::backplane::Source::core(1), feathers::backplane::Destination::control(a2, t2), feathers::device::Transfer::Exp));
	v.settle();
	Manifest m;
	m.line("scenario f: standalone Note Rack plugin");
	hostValues(m, v, true);
	describeChain(m, "chain", bridge);
	m.line("render none (a note-only plugin has no audio)");
	save("f_note_rack_plugin", v, m, false);
}
