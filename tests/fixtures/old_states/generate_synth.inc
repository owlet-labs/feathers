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

// THE OLD-STATE FIXTURE GENERATOR, SYNTH HALF (included by test_clap_render.cpp only when built with FEATHERS_OLD_STATE_GEN; run on the OLD code).
//
// It builds each scenario through the product's own API, saves it through the plugin's own CLAP state extension, and writes beside the blob a text
// manifest of the facts the OLD binary itself reports (macro values, names, types, polarity, every route's target, depth and curve) and the first 64
// samples of a fixed render. The new world's cases (macros-old-state-cases-m) load the blobs and assert every line by value.
//
// Writes only under the directory in the environment variable FEATHERS_OLD_STATE_DIR (given on the command line); the case is skipped without it.

#include "fixtures/old_states/common.inc"

namespace {

namespace oldstate {

/// THE FIRST 64 SAMPLES OF THE LEFT CHANNEL after eight blocks of a held note, with the signal the old binary makes.
void renderInto(Manifest& m, HostedPlugin& host) {
	constexpr uint32_t kFrames = 256;
	EventList events;
	events.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
	const auto first64 = [&] {
		std::string samples;
		for (size_t i = 0; i < 64; ++i) {
			samples += f6(host.left()[i]) + (i + 1 < 64 ? " " : "");
		}
		return samples;
	};
	for (int b = 0; b < 8; ++b) {
		host.run(kFrames, events);
		events.clear();
	}
	m.line("render " + first64());
	// THE SAME NOTE, STILL HELD, 200 BLOCKS LATER: the steady state, free of whatever a load's first blocks carry.
	for (int b = 0; b < 200; ++b) {
		host.run(kFrames, events);
	}
	m.line("renderlate " + first64());
}

void macroValues(Manifest& m, const std::string& where, HostedPlugin& host, uint32_t slot, const char* const* names, size_t count) {
	const auto* chain = testChainOf(host.plugin());
	for (size_t n = 0; n < count; ++n) {
		double v = -1.0;
		REQUIRE(chain->knob_value(host.plugin(), slot, names[n], &v));
		m.line("value " + where + " " + std::to_string(n + 1) + " " + f6(v));
	}
}

/// SAVED THROUGH THE PLUGIN'S OWN state.save, then THE RENDER IS TAKEN FROM THE BLOB ITSELF: a fresh plugin loads it, takes one settle (what a host's load is
/// followed by) and renders eight blocks of a held middle C. A render of the instance that was built by hand would carry the build's own history (the blocks it
/// ran while it was edited), which a case that loads a blob cannot reproduce.
void saveScenario(const std::string& name, HostedPlugin& host, Manifest& m) {
	StateBytes saved;
	REQUIRE(saveState(host.plugin(), &saved));
	writeFile(name + ".state", saved.bytes.data(), saved.bytes.size());
	HostedPlugin again;
	const auto* state = static_cast<const clap_plugin_state*>(again.plugin()->get_extension(again.plugin(), CLAP_EXT_STATE));
	REQUIRE(state != nullptr);
	StateBytes in;
	in.bytes = saved.bytes;
	clap_istream stream = in.in();
	REQUIRE(state->load(again.plugin(), &stream));
	settle(again);
	renderInto(m, again);
	const std::string text = m.text.str();
	writeFile(name + ".manifest", text.data(), text.size());
}

/// A CONTAINER'S BODY BUILT THROUGH ITS OWN OPS, then written into the slot the way a window leaves it.
struct BodyBuilder {
	const feathers::device::Descriptor& desc;
	void* mem = nullptr;
	explicit BodyBuilder(const feathers::device::Descriptor& d) : desc(d) {
		mem = ::operator new(desc.audio->stateBytes, std::align_val_t { desc.audio->stateAlign });
		desc.audio->construct(mem);
		desc.container->adopt(mem, feathers::hostCatalogue());
		desc.audio->prepare(mem, 48000.0, 4096);
	}
	~BodyBuilder() {
		desc.audio->destruct(mem);
		::operator delete(mem, std::align_val_t { desc.audio->stateAlign });
	}
	std::vector<uint8_t> save() {
		std::vector<uint8_t> body;
		const feathers::device::ByteSink sink { &body, [](void* ctx, const uint8_t* data, size_t bytes) {
			                                       auto* out = static_cast<std::vector<uint8_t>*>(ctx);
			                                       out->insert(out->end(), data, data + bytes);
		                                       } };
		REQUIRE(desc.container->saveState(mem, sink));
		return body;
	}
};

size_t filterControl(const char* key) {
	for (size_t i = 0; i < flt::kDescriptor.params.size(); ++i) {
		if (std::string(flt::kDescriptor.params[i].key) == key) {
			return i;
		}
	}
	FAIL("filter control not found");
	return 0;
}

const char* const kMacroNames[] = { "Macro 1", "Macro 2", "Macro 3", "Macro 4", "Macro 5", "Macro 6", "Macro 7", "Macro 8" };

} // namespace oldstate

} // namespace

TEST_CASE("OLD STATE FIXTURES (generator, env-guarded): a Rack in the synth's fx lane, 2 chains with a filter each, macros named, typed, bipolar and routed" * doctest::skip(std::getenv("FEATHERS_OLD_STATE_DIR") == nullptr)) {
	using namespace oldstate;
	const size_t cutoff = filterControl("filter_cutoff_wide");
	const size_t res = filterControl("filter_res");
	BodyBuilder b(pr::kDescriptor);
	pr::Rack& rack = *pr::rackOf(b.mem);
	REQUIRE(rack.addChain() == 1);
	feathers::rack::RackBridge& chainA = *rack.chainAt(0)->bridge();
	feathers::rack::RackBridge& chainB = *rack.chainAt(1)->bridge();
	const feathers::DeviceInstanceId filterA = chainA.addDevice(flt::kTraits.tag);
	const feathers::DeviceInstanceId filterB = chainB.addDevice(flt::kTraits.tag);
	REQUIRE(filterA != feathers::kNoInstance);
	REQUIRE(filterB != feathers::kNoInstance);
	rack.setMacroName(0, "Brightness");
	rack.setMacroBipolar(1, true);
	rack.setMacroType(2, feathers::device::MacroType::Momentary);
	chainA.setRouteAmount(feathers::backplane::Source::core(0), feathers::backplane::Destination::control(filterA, cutoff), 0.5f);
	chainB.setRouteAmount(feathers::backplane::Source::core(1), feathers::backplane::Destination::control(filterB, res), -0.3f);
	REQUIRE(chainB.setRouteTransfer(feathers::backplane::Source::core(1), feathers::backplane::Destination::control(filterB, res), feathers::backplane::Transfer::Exp));
	const std::vector<uint8_t> body = b.save();

	HostedPlugin host;
	const clap_plugin* p = host.plugin();
	const auto* chain = testChainOf(p);
	const uint32_t slot = chain->add_device(p, pr::kTraits.tag);
	REQUIRE(slot != UINT32_MAX);
	settle(host);
	REQUIRE(chain->edit_device_body(p, slot, body.data(), body.size()));
	settle(host);
	REQUIRE(chain->set_control(p, slot, "Macro 1", 0.7));
	REQUIRE(chain->set_control(p, slot, "Macro 2", 0.25));
	REQUIRE(chain->set_control(p, slot, "Macro 3", 0.0));
	settle(host);
	Manifest m;
	m.line("scenario a: Rack in the fx lane");
	pr::Rack* live = pr::rackOf(const_cast<void*>(chain->device_storage(p, slot)));
	REQUIRE(live != nullptr);
	macroValues(m, "rack", host, slot, kMacroNames, 3);
	describeRack(m, "rack", *live);
	saveScenario("a_rack_in_fx_lane", host, m);
}

TEST_CASE("OLD STATE FIXTURES (generator, env-guarded): a Chain in the synth's fx lane, macros routed to two devices" * doctest::skip(std::getenv("FEATHERS_OLD_STATE_DIR") == nullptr)) {
	using namespace oldstate;
	const size_t cutoff = filterControl("filter_cutoff_wide");
	const size_t res = filterControl("filter_res");
	BodyBuilder b(feathers::rack::kDeviceDescriptor);
	feathers::rack::RackBridge& bridge = *feathers::rack::bridgeOf(b.mem);
	const feathers::DeviceInstanceId f1 = bridge.addDevice(flt::kTraits.tag);
	const feathers::DeviceInstanceId f2 = bridge.addDevice(flt::kTraits.tag);
	REQUIRE(f1 != feathers::kNoInstance);
	REQUIRE(f2 != feathers::kNoInstance);
	bridge.setMacroName(0, "Brightness");
	bridge.setMacroBipolar(1, true);
	bridge.setMacroType(2, feathers::device::MacroType::Momentary);
	bridge.setRouteAmount(feathers::backplane::Source::core(0), feathers::backplane::Destination::control(f1, cutoff), 0.5f);
	bridge.setRouteAmount(feathers::backplane::Source::core(1), feathers::backplane::Destination::control(f2, res), -0.3f);
	REQUIRE(bridge.setRouteTransfer(feathers::backplane::Source::core(1), feathers::backplane::Destination::control(f2, res), feathers::backplane::Transfer::Exp));
	const std::vector<uint8_t> body = b.save();

	HostedPlugin host;
	const clap_plugin* p = host.plugin();
	const auto* chain = testChainOf(p);
	const uint32_t slot = chain->add_device(p, feathers::rack::kDeviceDescriptor.traits.tag);
	REQUIRE(slot != UINT32_MAX);
	settle(host);
	REQUIRE(chain->edit_device_body(p, slot, body.data(), body.size()));
	settle(host);
	REQUIRE(chain->set_control(p, slot, "Macro 1", 0.7));
	REQUIRE(chain->set_control(p, slot, "Macro 2", 0.25));
	REQUIRE(chain->set_control(p, slot, "Macro 3", 0.0));
	settle(host);
	Manifest m;
	m.line("scenario b: Chain in the fx lane");
	feathers::rack::RackBridge* live = feathers::rack::bridgeOf(const_cast<void*>(chain->device_storage(p, slot)));
	REQUIRE(live != nullptr);
	macroValues(m, "chain", host, slot, kMacroNames, 3);
	describeChain(m, "chain", *live);
	saveScenario("b_chain_in_fx_lane", host, m);
}

TEST_CASE("OLD STATE FIXTURES (generator, env-guarded): a Rack nested in a Rack chain, the inner macro driven by the outer macro, plus one inner macro route" * doctest::skip(std::getenv("FEATHERS_OLD_STATE_DIR") == nullptr)) {
	using namespace oldstate;
	const size_t cutoff = filterControl("filter_cutoff_wide");
	BodyBuilder b(pr::kDescriptor);
	pr::Rack& outer = *pr::rackOf(b.mem);
	feathers::rack::RackBridge& outerChain = *outer.chainAt(0)->bridge();
	const feathers::DeviceInstanceId innerId = outerChain.addDevice(pr::kTraits.tag);
	REQUIRE(innerId != feathers::kNoInstance);
	pr::Rack& inner = *pr::rackOf(outerChain.containerSurfaceOf(innerId));
	while (inner.chainCount() < 1) {
		REQUIRE(inner.addChain() != SIZE_MAX);
	}
	feathers::rack::RackBridge& innerChain = *inner.chainAt(0)->bridge();
	const feathers::DeviceInstanceId filter = innerChain.addDevice(flt::kTraits.tag);
	REQUIRE(filter != feathers::kNoInstance);
	outer.setMacroName(0, "Outer drive");
	inner.setMacroName(0, "Inner cutoff");
	// THE OUTER MACRO 1 DRIVES THE INNER RACK'S MACRO 1 (the re-export), and the inner macro 1 drives the filter's cutoff in the inner chain.
	outerChain.setRouteAmount(feathers::backplane::Source::core(0), feathers::backplane::Destination::control(innerId, static_cast<size_t>(pr::Param::Macro1)), 0.8f);
	innerChain.setRouteAmount(feathers::backplane::Source::core(0), feathers::backplane::Destination::control(filter, cutoff), 0.5f);
	const std::vector<uint8_t> body = b.save();

	HostedPlugin host;
	const clap_plugin* p = host.plugin();
	const auto* chain = testChainOf(p);
	const uint32_t slot = chain->add_device(p, pr::kTraits.tag);
	REQUIRE(slot != UINT32_MAX);
	settle(host);
	REQUIRE(chain->edit_device_body(p, slot, body.data(), body.size()));
	settle(host);
	REQUIRE(chain->set_control(p, slot, "Macro 1", 0.6));
	settle(host);
	Manifest m;
	m.line("scenario c: Rack nested in a Rack chain");
	pr::Rack* live = pr::rackOf(const_cast<void*>(chain->device_storage(p, slot)));
	REQUIRE(live != nullptr);
	macroValues(m, "outer", host, slot, kMacroNames, 1);
	describeRack(m, "outer", *live);
	saveScenario("c_rack_in_rack_chain", host, m);
}
