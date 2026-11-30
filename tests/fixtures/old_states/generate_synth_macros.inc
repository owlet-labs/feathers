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

// THE SYNTH'S-OWN-MACROS FIXTURE GENERATOR (included by test_clap_render.cpp only under FEATHERS_OLD_STATE_GEN, on the code the fixtures are to describe).
//
// Each scenario is built through the plugin's own roads: devices added through the test extension, a stream spliced from the plugin's own save with the chains
// block and the macros block replaced by the product's own writers, loaded through `state.load`, the host's parameter values written as host events, and the
// blob taken from the plugin's own `state.save`. The manifest is then READ FROM A FRESH PLUGIN that loaded that blob (`sm::describe`), with a stored render of
// the first blocks after the load and of the steady state. Writes only under FEATHERS_OLD_STATE_DIR; skipped without it.

#include "fixtures/old_states/synth_macros_facts.inc"

namespace {

namespace smgen {

namespace rk = feathers::rack;
using sm::Probe;

std::string outDir() {
	const char* dir = std::getenv("FEATHERS_OLD_STATE_DIR");
	return dir != nullptr ? std::string(dir) : std::string();
}

void writeFile(const std::string& name, const void* data, size_t size) {
	std::ofstream out(outDir() + "/" + name, std::ios::binary);
	out.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
	REQUIRE(out.good());
}

struct Route {
	rk::PatchCoord source;
	rk::PatchCoord destination;
	float amount = 0.0f;
	feathers::device::Transfer transfer = feathers::device::Transfer::Lin;
};

rk::PatchCoord macro(size_t n) { return { static_cast<uint32_t>(rk::SourceKind::Macro), static_cast<uint32_t>(n), 0, {} }; }
rk::PatchCoord weight(size_t n) { return { static_cast<uint32_t>(rk::SourceKind::Weight), static_cast<uint32_t>(n), 0, {} }; }
rk::PatchCoord stack(size_t n) { return { static_cast<uint32_t>(rk::SourceKind::Stack), static_cast<uint32_t>(n), 0, {} }; }
rk::PatchCoord param(feathers::ParamId id) { return { static_cast<uint32_t>(rk::DestKind::Param), static_cast<uint32_t>(id), 0, {} }; }
rk::PatchCoord control(uint32_t instance, const char* key) { return { static_cast<uint32_t>(rk::DestKind::Device), instance, 0, key }; }

const char* keyOf(const feathers::device::Descriptor& d, const char* name) {
	for (const auto& p : d.params) {
		if (std::string(p.name) == name) {
			return p.key;
		}
	}
	FAIL("no control named " << name);
	return "";
}

/// THE n-th DEVICE OF `tag` in the plugin's own save (chain 0 the strip, 1 the fx lane), by its instance id.
uint32_t instanceOf(const rk::RackPatch& patch, const char* tag, uint32_t chain, size_t nth = 0) {
	for (const auto& d : patch.device) {
		if (d.chain == chain && std::string(d.tag.data()) == tag && nth-- == 0) {
			return d.instanceId;
		}
	}
	FAIL("no device " << tag);
	return 0;
}

struct Scenario {
	std::string name;
	std::function<void(HostedPlugin&)> addDevices; ///< through the test extension, before the stream is spliced
	std::function<void(const rk::RackPatch&, std::vector<Route>&, std::vector<Probe>&)> routes; ///< what the patch routes, and what the engine is probed for
	feathers::MacroModes modes;
	std::array<double, feathers::kMacroCount> values {}; ///< written as host events; negative: left alone
	std::function<void(HostedPlugin&)> afterLoad;       ///< bases etc. set through the test extension once the routes stand
};

void generate(const Scenario& s) {
	HostedPlugin builder;
	const clap_plugin* p = builder.plugin();
	if (s.addDevices) {
		s.addDevices(builder);
		settle(builder);
	}
	// THE PLUGIN'S OWN SAVE, then the chains and macros blocks replaced by the product's own writers.
	const std::vector<uint8_t> base = sm::saveBytes(p);
	rk::RackPatch chains;
	{
		StateBytes slice = from(base, "FSC1");
		clap_istream in = slice.in();
		bool present = false;
		REQUIRE(feathers::loadChainsBlock(&in, &chains, &present));
		REQUIRE(present);
	}
	std::vector<Route> routes;
	std::vector<Probe> probes;
	const size_t before = chains.route.size();
	if (s.routes) {
		s.routes(chains, routes, probes);
	}
	for (const Route& r : routes) {
		chains.route.push_back({ r.source, r.destination, r.amount, r.transfer });
	}
	StateBytes spliced;
	const size_t head = blockAt(base, "FSC1");
	REQUIRE(head < base.size());
	spliced.bytes.assign(base.begin(), base.begin() + static_cast<std::ptrdiff_t>(head));
	clap_ostream out = spliced.out();
	REQUIRE(feathers::saveChainsBlock(&out, chains));
	REQUIRE(feathers::saveMacroModes(&out, s.modes));
	finishFrom(spliced, base, "FSSD");
	REQUIRE(sm::loadBytes(p, spliced.bytes));
	settle(builder);
	if (s.afterLoad) {
		s.afterLoad(builder);
		settle(builder);
	}
	// THE HOST'S WRITES, as host events through the process call, not through any UI.
	EventList events;
	for (size_t n = 0; n < feathers::kMacroCount; ++n) {
		if (s.values[n] >= 0.0) {
			events.pushParam(0, sm::macroParamId(n), s.values[n]);
		}
	}
	builder.run(256, events);
	settle(builder);
	// THE BLOB: the plugin's own save. Every route the scenario meant must have survived the load (a dropped one would be a fixture that covers less).
	const std::vector<uint8_t> blob = sm::saveBytes(p);
	{
		StateBytes slice = from(blob, "FSC1");
		clap_istream in = slice.in();
		rk::RackPatch kept;
		bool present = false;
		REQUIRE(feathers::loadChainsBlock(&in, &kept, &present));
		CHECK_MESSAGE(kept.route.size() == before + routes.size(), s.name << ": a route did not survive the load");
	}
	writeFile(s.name + ".state", blob.data(), blob.size());

	// THE MANIFEST, READ FROM A FRESH PLUGIN THAT LOADED THE BLOB.
	HostedPlugin again;
	REQUIRE(sm::loadBytes(again.plugin(), blob));
	settle(again);
	std::ostringstream manifest;
	manifest << "scenario " << s.name << "\n";
	for (const Probe& probe : probes) {
		manifest << "probe " << probe.position << " " << probe.control << "\n";
	}
	for (const std::string& line : sm::describe(again, probes)) {
		manifest << line << "\n";
	}
	const sm::Renders renders = sm::render(again);
	manifest << "render " << sm::samples(renders.first) << "\n";
	manifest << "renderlate " << sm::samples(renders.late) << "\n";
	const std::string text = manifest.str();
	writeFile(s.name + ".manifest", text.data(), text.size());
}

feathers::MacroModes modes(std::array<feathers::device::MacroType, 4> types, std::array<uint8_t, 4> bipolar, std::array<std::string, 4> names) {
	feathers::MacroModes m;
	m.type = types;
	m.bipolar = bipolar;
	m.name = std::move(names);
	return m;
}

} // namespace smgen

} // namespace

TEST_CASE("SYNTH MACRO FIXTURES (generator, env-guarded): all four macros routed, renamed, typed and bipolar, values written as host events" * doctest::skip(std::getenv("FEATHERS_OLD_STATE_DIR") == nullptr)) {
	using namespace smgen;
	using feathers::device::MacroType;
	namespace flt = feathers::fx::filter;
	Scenario s;
	s.name = "synth_macros_all_four";
	s.addDevices = [](HostedPlugin& h) { REQUIRE(testChainOf(h.plugin())->add_device(h.plugin(), flt::kTraits.tag) != UINT32_MAX); };
	s.modes = modes({ MacroType::Knob, MacroType::Knob, MacroType::Latch, MacroType::Momentary }, { 0, 1, 0, 0 }, { "Bright", "Depth", "Hold", "Kick" });
	s.values = { 0.7, 0.25, 1.0, 0.0 };
	s.routes = [](const rk::RackPatch& chains, std::vector<Route>& routes, std::vector<Probe>& probes) {
		const uint32_t filter = instanceOf(chains, flt::kTraits.tag, 1);
		routes.push_back({ macro(0), control(filter, keyOf(flt::kDescriptor, "Filter Cutoff")), 0.5f });
		routes.push_back({ macro(1), param(feathers::destinationParamId(1)), -0.3f, feathers::device::Transfer::Exp });
		routes.push_back({ macro(2), control(filter, keyOf(flt::kDescriptor, "Filter Res")), 0.4f });
		routes.push_back({ macro(3), param(feathers::destinationParamId(2)), 0.2f, feathers::device::Transfer::Log });
		probes.push_back({ 0, "Filter Cutoff" });
		probes.push_back({ 0, "Filter Res" });
	};
	generate(s);
}

TEST_CASE("SYNTH MACRO FIXTURES (generator, env-guarded): a Relative macro routed into a sound's identity and into a control at a non-zero base" * doctest::skip(std::getenv("FEATHERS_OLD_STATE_DIR") == nullptr)) {
	using namespace smgen;
	using feathers::device::MacroType;
	namespace flt = feathers::fx::filter;
	Scenario s;
	s.name = "synth_macro_relative";
	s.addDevices = [](HostedPlugin& h) { REQUIRE(testChainOf(h.plugin())->add_device(h.plugin(), flt::kTraits.tag) != UINT32_MAX); };
	s.modes = modes({ MacroType::Relative, MacroType::Knob, MacroType::Knob, MacroType::Knob }, { 0, 0, 0, 0 }, { "Walk", "", "", "" });
	s.values = { 0.6, -1.0, -1.0, -1.0 };
	s.routes = [](const rk::RackPatch& chains, std::vector<Route>& routes, std::vector<Probe>& probes) {
		const uint32_t filter = instanceOf(chains, flt::kTraits.tag, 1);
		routes.push_back({ macro(0), param(feathers::soundParam(0, feathers::SoundField::Zone)), 0.5f });
		routes.push_back({ macro(0), control(filter, keyOf(flt::kDescriptor, "Filter Cutoff")), 0.3f });
		probes.push_back({ 0, "Filter Cutoff" });
	};
	s.afterLoad = [](HostedPlugin& h) {
		const auto* chain = testChainOf(h.plugin());
		double base = 0.0;
		double resolved = 0.0;
		REQUIRE(chain->engine_control(h.plugin(), 0, "Filter Cutoff", &base, &resolved));
		// A BASE OFF ITS DEFAULT: a third of the way from where it rests, in the control's own units.
		REQUIRE(chain->set_control(h.plugin(), 0, "Filter Cutoff", base * 0.5));
	};
	generate(s);
}

TEST_CASE("SYNTH MACRO FIXTURES (generator, env-guarded): macros into a strip LFO's rate, an fx-lane filter and a Rack's control, with weights and the stack index also routed" * doctest::skip(std::getenv("FEATHERS_OLD_STATE_DIR") == nullptr)) {
	using namespace smgen;
	using feathers::device::MacroType;
	namespace flt = feathers::fx::filter;
	namespace lfo = feathers::mod::lfo;
	namespace pr = feathers::rack::parallel;
	Scenario s;
	s.name = "synth_macro_lanes";
	s.addDevices = [](HostedPlugin& h) {
		const auto* chain = testChainOf(h.plugin());
		REQUIRE(chain->add_mod_device(h.plugin(), lfo::kTraits.tag) != UINT32_MAX);
		REQUIRE(chain->add_device(h.plugin(), flt::kTraits.tag) != UINT32_MAX);
		REQUIRE(chain->add_device(h.plugin(), pr::kTraits.tag) != UINT32_MAX);
	};
	s.modes = modes({ MacroType::Knob, MacroType::Knob, MacroType::Knob, MacroType::Knob }, { 0, 1, 0, 0 }, { "", "Sweep", "", "" });
	s.values = { 0.4, 0.8, 0.1, 0.9 };
	s.routes = [](const rk::RackPatch& chains, std::vector<Route>& routes, std::vector<Probe>& probes) {
		const uint32_t lfoId = instanceOf(chains, lfo::kTraits.tag, 0);
		const uint32_t filter = instanceOf(chains, flt::kTraits.tag, 1);
		const uint32_t rack = instanceOf(chains, pr::kTraits.tag, 1);
		routes.push_back({ macro(0), control(lfoId, keyOf(lfo::kDescriptor, "Rate")), 0.4f });
		routes.push_back({ macro(1), control(filter, keyOf(flt::kDescriptor, "Filter Cutoff")), -0.5f, feathers::device::Transfer::Pos });
		routes.push_back({ macro(2), control(rack, "rack_mix"), 0.3f });
		routes.push_back({ macro(3), control(filter, keyOf(flt::kDescriptor, "Filter Res")), 0.2f });
		routes.push_back({ weight(0), control(filter, keyOf(flt::kDescriptor, "Filter Cutoff")), 0.2f });
		routes.push_back({ weight(1), control(rack, "rack_gain"), 0.25f });
		routes.push_back({ stack(0), param(feathers::destinationParamId(3)), -0.1f });
		probes.push_back({ 0, "Filter Cutoff" });
		probes.push_back({ 0, "Filter Res" });
	};
	generate(s);
}

TEST_CASE("SYNTH MACRO FIXTURES (generator, env-guarded): the four host parameters written as host events, a route from each" * doctest::skip(std::getenv("FEATHERS_OLD_STATE_DIR") == nullptr)) {
	using namespace smgen;
	namespace flt = feathers::fx::filter;
	Scenario s;
	s.name = "synth_macro_host_values";
	s.addDevices = [](HostedPlugin& h) { REQUIRE(testChainOf(h.plugin())->add_device(h.plugin(), flt::kTraits.tag) != UINT32_MAX); };
	s.values = { 0.15, 0.35, 0.55, 0.85 };
	s.routes = [](const rk::RackPatch& chains, std::vector<Route>& routes, std::vector<Probe>& probes) {
		const uint32_t filter = instanceOf(chains, flt::kTraits.tag, 1);
		routes.push_back({ macro(0), control(filter, keyOf(flt::kDescriptor, "Filter Cutoff")), 0.6f });
		routes.push_back({ macro(1), control(filter, keyOf(flt::kDescriptor, "Filter Res")), 0.3f });
		routes.push_back({ macro(2), param(feathers::destinationParamId(1)), 0.4f });
		routes.push_back({ macro(3), param(feathers::destinationParamId(2)), -0.2f });
		probes.push_back({ 0, "Filter Cutoff" });
		probes.push_back({ 0, "Filter Res" });
	};
	generate(s);
}

TEST_CASE("SYNTH MACRO FIXTURES (generator, env-guarded): a default patch with untouched macros" * doctest::skip(std::getenv("FEATHERS_OLD_STATE_DIR") == nullptr)) {
	using namespace smgen;
	Scenario s;
	s.name = "synth_macro_default";
	s.values = { -1.0, -1.0, -1.0, -1.0 };
	generate(s);
}
