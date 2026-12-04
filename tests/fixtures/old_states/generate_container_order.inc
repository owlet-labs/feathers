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

// THE CONTAINER-ORDER FIXTURE GENERATOR (included by test_clap_render.cpp only under FEATHERS_OLD_STATE_GEN, on the code the fixtures are to describe: the build
// before a Poly device inside a Chain or a Rack in the lane ran at its place). Each scenario is a lane built through the test extension, its containers' bodies
// built through their own ops and written into the slot as a window leaves them, and saved by the plugin's own state.save; the manifest holds the lane as that
// build reads it back, and its renders (eight blocks, and 200 later, of a held C4). Writes only under FEATHERS_OLD_STATE_DIR; skipped without it.

#include "fixtures/old_states/container_order_facts.inc"

namespace {

namespace cogen {

struct Body {
	const feathers::device::Descriptor& desc;
	void* mem = nullptr;
	explicit Body(const feathers::device::Descriptor& d) : desc(d) {
		mem = ::operator new(desc.audio->stateBytes, std::align_val_t { desc.audio->stateAlign });
		desc.audio->construct(mem);
		desc.container->adopt(mem, feathers::hostCatalogue());
		desc.audio->prepare(mem, 48000.0, 4096);
	}
	~Body() {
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

void fill(feathers::rack::RackBridge& bridge, const std::vector<co::Node>& kids) {
	for (const co::Node& k : kids) {
		if (k.kind == 'F') {
			const feathers::DeviceInstanceId id = bridge.addDevice(co::flt::kTraits.tag);
			REQUIRE(id != feathers::kNoInstance);
			bridge.setField(id, static_cast<size_t>(co::flt::Param::Enabled), k.on ? 1.0f : 0.0f);
			bridge.setField(id, static_cast<size_t>(co::flt::Param::Poly), k.poly ? 1.0f : 0.0f);
			bridge.setField(id, static_cast<size_t>(co::flt::Param::Cutoff), static_cast<float>(std::log2(k.value)));
		}
		else {
			const feathers::DeviceInstanceId id = bridge.addDevice(co::shp::kTraits.tag);
			REQUIRE(id != feathers::kNoInstance);
			bridge.setField(id, static_cast<size_t>(co::shp::Param::Poly), k.poly ? 1.0f : 0.0f);
			bridge.setField(id, static_cast<size_t>(co::shp::Param::Drive), static_cast<float>(k.value));
		}
	}
}

/// `lane`: the nodes after the synth's own default filter, which stays at position 0 and is switched off.
void generate(const char* name, const std::vector<co::Node>& lane) {
	if (std::getenv("FEATHERS_OLD_STATE_DIR") == nullptr) {
		return;
	}
	HostedPlugin builder;
	const clap_plugin* p = builder.plugin();
	const auto* chain = testChainOf(p);
	std::string kinds = "F";
	REQUIRE(chain->set_control(p, 0, "Filter Enabled", 0.0));
	for (const co::Node& n : lane) {
		kinds += n.kind;
		const char* tag = n.kind == 'F' ? co::flt::kTraits.tag : n.kind == 'S' ? co::shp::kTraits.tag
		                  : n.kind == 'C' ? feathers::rack::kDeviceDescriptor.traits.tag : feathers::rack::parallel::kTraits.tag;
		const uint32_t slot = chain->add_device(p, tag);
		REQUIRE(slot != UINT32_MAX);
		settle(builder);
		if (n.kind == 'F') {
			REQUIRE(chain->set_control(p, slot, "Filter Enabled", n.on ? 1.0 : 0.0));
			REQUIRE(chain->set_control(p, slot, "Filter Poly", n.poly ? 1.0 : 0.0));
			REQUIRE(chain->set_control(p, slot, "Filter Cutoff", std::log2(n.value)));
		}
		else if (n.kind == 'S') {
			REQUIRE(chain->set_control(p, slot, "Shaper Poly", n.poly ? 1.0 : 0.0));
			REQUIRE(chain->set_control(p, slot, "Shaper Drive", n.value));
		}
		else if (n.kind == 'C') {
			Body b(feathers::rack::kDeviceDescriptor);
			fill(*feathers::rack::bridgeOf(b.mem), n.kids);
			const std::vector<uint8_t> body = b.save();
			REQUIRE(chain->edit_device_body(p, slot, body.data(), body.size()));
		}
		else {
			Body b(feathers::rack::parallel::kDescriptor);
			fill(*feathers::rack::parallel::rackOf(b.mem)->chainAt(0)->bridge(), n.kids);
			const std::vector<uint8_t> body = b.save();
			REQUIRE(chain->edit_device_body(p, slot, body.data(), body.size()));
		}
		settle(builder);
	}
	const std::vector<uint8_t> blob = sm::saveBytes(p);
	smgen::writeFile(std::string(name) + ".state", blob.data(), blob.size());
	HostedPlugin again;
	REQUIRE(sm::loadBytes(again.plugin(), blob));
	settle(again);
	std::ostringstream manifest;
	manifest << "scenario " << name << "\n";
	manifest << "kinds " << kinds << "\n";
	manifest << co::text(co::readLane(again.plugin(), kinds));
	const sm::Renders renders = sm::render(again);
	manifest << "render " << sm::samples(renders.first) << "\n";
	manifest << "renderlate " << sm::samples(renders.late) << "\n";
	const std::string out = manifest.str();
	smgen::writeFile(std::string(name) + ".manifest", out.data(), out.size());
}

} // namespace cogen

} // namespace

TEST_CASE("CONTAINER ORDER FIXTURES: generate (old code only; skipped without FEATHERS_OLD_STATE_DIR)") {
	using namespace co;
	cogen::generate("container_chain_inner_bus_then_poly", { C({ F(true, false, 900.0), S(true, 0.8) }) });
	cogen::generate("container_pure_poly_chain_after_bus", { F(true, false, 900.0), C({ S(true, 0.8) }) });
	cogen::generate("container_bus_chain_before_poly", { C({ F(true, false, 900.0) }), S(true, 0.8) });
	cogen::generate("container_rack_poly_on", { F(true, false, 900.0), R({ S(true, 0.8) }) });
	cogen::generate("container_mixed_chain_after_bus", { F(true, false, 900.0), C({ F(true, false, 1500.0), S(true, 0.8) }) });
	cogen::generate("container_chain_poly_first", { C({ S(true, 0.8), F(true, false, 900.0) }) });
}
