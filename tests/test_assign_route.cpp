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

#include "backplane/assign_board.h"
#include "backplane/block_context.h"
#include "clap_probe/probe_ext.h"
#include "fx/comp/comp_types.h"
#include "fx/filter/filter_types.h"
#include "fx/plugin/plugin_types.h"
#include "hosting/clap_guest.h"
#include "hosting/hosting_prefs.h"
#include "mod/lfo/lfo_types.h"
#include "plugin/device_registry.h"
#include "plugin/editor_lanes.h"
#include "plugin/gui_bridge.h"
#include "plugin/params.h"
#include "plugin/synth.h"
#include "plugin/ui/alt_pause.h"
#include "plugin/ui/arm_relay.h"
#include "plugin/ui/assign_report.h"
#include "plugin/ui/escape_stack.h"
#include "rack/engine_lane.h"
#include "rack/inner_chain.h"
#include "rack/parallel_rack.h"
#include "rack/rack_axes.h"
#include "rack/rack_device.h"
#include "rack/site_chains.h"
#include "rack/rack_bridge.h"
#include "rack/rack_engine.h"

#include <array>
#include <cmath>
#include <cstdlib>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <vector>
#include <limits>
#include <optional>

// THE HOST HALF OF WIGGLE-TO-ASSIGN: `LeafServices::assignState` and `assignRoute`, through the gate each host hands a leaf, on BOTH hosts
// (Feathers' bridge and the rack's). A device that wants a route from the armed source to a control it watched move asks the host to make it,
// as its own undo step, on the beat after assigning ended; these cases hold the host's side of that: the stored amount by value, the history
// by its length and by walking it, the refusals by what they leave behind, and the state a device reads by the editor's own arm and Escape.

using namespace feathers;

namespace {

constexpr float kRange = 0.001f;

/// ONE HOST UNDER TEST: an LFO and, after it, a device with a modulatable control, a mod state and history standing as an editor's do, and the
/// leaf gate the host hands the target. Each host fills in what it spells differently.
template <typename Bridge>
struct Rig {
	DeviceInstanceId lfo = kNoInstance;
	DeviceInstanceId target = kNoInstance;
	size_t control = 0;
	ui::ModState mod;
	ui::EditHistory history;
	ui::AssignReport<Bridge> report;

	[[nodiscard]] backplane::Source source() const { return backplane::Source::output(lfo, 0); }
	[[nodiscard]] backplane::Destination destination() const { return backplane::Destination::control(target, control); }
	[[nodiscard]] uint64_t token() const { return backplane::assignToken(source()); }
	virtual ~Rig() = default;
	virtual Bridge& host() = 0;
	virtual device::OuterGate gate() = 0;

	bool assign(uint64_t source, size_t atControl, float depth) {
		const device::OuterGate g = gate();
		return g.assignRoute != nullptr && g.assignRoute(g.assignHost, target, source, atControl, depth);
	}
	bool assign(float depth) { return assign(token(), control, depth); }
	[[nodiscard]] float amount() { return host().routeAmount(source(), destination()); }
	[[nodiscard]] size_t routes() {
		size_t n = 0;
		host().forEachRoute([&](const backplane::Route& r) { n += (r.amount != 0.0f && r.source == source()) ? 1u : 0u; }); // the LFO's own (the lane holds others)
		return n;
	}
	bool state(device::AssignState* out) {
		const device::OuterGate g = gate();
		return g.assignState != nullptr && g.assignState(g.assignHost, target, out);
	}
	device::AssignState read() {
		device::AssignState s;
		REQUIRE(state(&s));
		return s;
	}
	void attach() { report.attach(host(), mod, history); }
};

size_t firstModulatable(const device::Descriptor* d) {
	REQUIRE(d != nullptr);
	for (size_t i = 0; i < d->params.size(); ++i) {
		if (d->params[i].modulatable) {
			return i;
		}
	}
	FAIL("no modulatable control");
	return 0;
}

struct FeathersRig final : Rig<ParamBridge> {
	ParamSet params;
	Synth synth { params };
	ParamBridge bridge;
	FeathersRig() {
		synth.activate(48000.0, 4096);
		const size_t a = bridge.addFxDevice(mod::lfo::kTraits.tag);
		REQUIRE(a != kNoPosition);
		lfo = bridge.fxDeviceAt(a);
		const size_t b = bridge.addFxDevice(fx::comp::kTraits.tag);
		REQUIRE(b != kNoPosition);
		target = bridge.fxDeviceAt(b);
		control = firstModulatable(bridge.descriptorOf(target));
		attach();
	}
	~FeathersRig() override {
		report.detach();
		synth.unhookHostLinks(); // the lane lets go of the bridge before it goes
	}
	/// THE LANE'S OWN CONVERGER BUILDS WHAT THE RECORD HOLDS, as the plugin entry wires it: the gate maker over this bridge, then provision and publish.
	void provision() {
		synth.setOuterGateMaker(&ParamBridge::outerGateOver, &bridge);
		(void)synth.provisionDevices(bridge.chainState(), bridge.publishedChains().sequence(), &bridge.fxBodies());
		(void)publishEditorLanes(bridge, params, synth);
		(void)synth.provisionDevices(bridge.chainState(), bridge.publishedChains().sequence(), &bridge.fxBodies());
	}
	ParamBridge& host() override { return bridge; }
	device::OuterGate gate() override { return ParamBridge::outerGateOver(&bridge, target); }
};

struct RackRig final : Rig<rack::RackBridge> {
	rack::RackEngine engine { rack::kRackAxes, hostCatalogue() };
	rack::RackBridge bridge { engine };
	RackRig() {
		engine.prepare(48000.0, 4096);
		bridge.prepare(48000.0, 4096);
		lfo = bridge.addDevice(mod::lfo::kTraits.tag);
		target = bridge.addDevice(fx::comp::kTraits.tag);
		REQUIRE(lfo != kNoInstance);
		REQUIRE(target != kNoInstance);
		control = firstModulatable(bridge.descriptorOf(target));
		attach();
	}
	~RackRig() override { report.detach(); }
	rack::RackBridge& host() override { return bridge; }
	device::OuterGate gate() override { return bridge.outerGateFor(target); }
};

template <typename R>
void newRouteScenario() {
	R rig;
	REQUIRE(rig.routes() == 0);
	REQUIRE(rig.assign(-0.375f));
	CHECK(rig.amount() == doctest::Approx(-0.375f).epsilon(kRange)); // the stored amount, negative
	CHECK(rig.routes() == 1);
	CHECK(rig.history.length() == 1);
	rig.history.undo();
	CHECK(rig.amount() == 0.0f); // one undo removes it
	CHECK(rig.routes() == 0);
	rig.history.redo();
	CHECK(rig.amount() == doctest::Approx(-0.375f).epsilon(kRange)); // redo restores it
	CHECK(rig.routes() == 1);
	// A POSITIVE DEPTH TOO, on a fresh pair: the sign is the device's, not the host's.
	rig.history.undo();
	REQUIRE(rig.assign(0.625f));
	CHECK(rig.amount() == doctest::Approx(0.625f).epsilon(kRange));
}

template <typename R>
void replaceScenario() {
	R rig;
	REQUIRE(rig.assign(0.25f));
	REQUIRE(rig.history.length() == 1);
	REQUIRE(rig.assign(-0.75f));
	CHECK(rig.amount() == doctest::Approx(-0.75f).epsilon(kRange));
	CHECK(rig.routes() == 1); // still one route
	CHECK(rig.history.length() == 2);
	rig.history.undo();
	CHECK(rig.amount() == doctest::Approx(0.25f).epsilon(kRange)); // the previous amount, and the route is still there
	CHECK(rig.routes() == 1);
	rig.history.redo();
	CHECK(rig.amount() == doctest::Approx(-0.75f).epsilon(kRange));
	CHECK(rig.routes() == 1);
	// THE AMOUNT ALREADY HELD IS NO EDIT.
	const size_t steps = rig.history.length();
	CHECK(rig.assign(-0.75f));
	CHECK(rig.history.length() == steps);
}

template <typename R>
void refusalScenario() {
	R rig;
	REQUIRE(rig.assign(0.5f)); // a route that stands, so "unchanged" is something
	const size_t steps = rig.history.length();
	const float held = rig.amount();
	const auto unchanged = [&] {
		CHECK(rig.routes() == 1);
		CHECK(rig.amount() == held);
		CHECK(rig.history.length() == steps);
	};
	SUBCASE("no source") {
		CHECK_FALSE(rig.assign(0, rig.control, 0.3f));
		unchanged();
	}
	SUBCASE("a source the host does not hold") {
		CHECK_FALSE(rig.assign(backplane::assignToken(backplane::Source::output(rig.lfo + 100, 0)), rig.control, 0.3f));
		unchanged();
	}
	SUBCASE("a control that is not the device's") {
		CHECK_FALSE(rig.assign(rig.token(), 100000, 0.3f));
		unchanged();
	}
	SUBCASE("a route that is not allowed: the target's own output cannot be read upstream of it") {
		// the comp reads nothing it makes: a source from a device DOWNSTREAM of the destination is refused by the rule
		CHECK_FALSE(rig.assign(backplane::assignToken(backplane::Source::output(rig.target, 0)), rig.control, 0.3f));
		unchanged();
	}
	SUBCASE("a depth that is not finite") {
		CHECK_FALSE(rig.assign(std::numeric_limits<float>::quiet_NaN()));
		CHECK_FALSE(rig.assign(std::numeric_limits<float>::infinity()));
		unchanged();
	}
	SUBCASE("a depth of zero makes no route") {
		CHECK_FALSE(rig.assign(0.0f));
		unchanged();
	}
}

template <typename R>
void afterAssignScenario() {
	R rig;
	rig.mod.focus(rig.source());
	(void)rig.mod.arm(true);
	REQUIRE(rig.report.sync());
	REQUIRE(rig.read().source == rig.token());
	// ASSIGNING ENDS (the hand disarms), and the device's request comes on the next beat.
	(void)rig.mod.arm(false);
	REQUIRE(rig.report.sync());
	CHECK(rig.read().source == 0);
	CHECK(rig.assign(0.4f));
	CHECK(rig.amount() == doctest::Approx(0.4f).epsilon(kRange));
	CHECK(rig.history.length() == 1);
}

template <typename R>
void stateScenario() {
	R rig;
	device::AssignState s = rig.read();
	CHECK(s.source == 0);
	CHECK(s.cancels == 0);
	CHECK(s.paused == 0);

	rig.mod.focus(rig.source());
	(void)rig.mod.arm(true);
	(void)rig.report.sync();
	s = rig.read();
	CHECK(s.source == backplane::assignToken(rig.source())); // the packed token of the armed source
	CHECK(s.source != 0);
	CHECK(s.cancels == 0);

	// SWITCHING THE ARMED SOURCE CHANGES THE TOKEN AND MOVES NO CANCEL.
	const backplane::Source other = backplane::Source::output(rig.target, 0);
	rig.mod.focus(other);
	(void)rig.report.sync();
	const device::AssignState moved = rig.read();
	CHECK(moved.source == backplane::assignToken(other));
	CHECK(moved.source != s.source);
	CHECK(moved.cancels == 0);
	rig.mod.focus(rig.source());
	(void)rig.report.sync();

	// A HELD ALT PAUSES: paused reads 1 only while it is held, and the source stays.
	(void)rig.mod.setBypass(true);
	(void)rig.report.sync();
	s = rig.read();
	CHECK(s.paused == 1);
	CHECK(s.source == rig.token());
	(void)rig.mod.setBypass(false);
	(void)rig.report.sync();
	CHECK(rig.read().paused == 0);

	// ESCAPE, THROUGH THE EDITOR'S OWN ESC STACK: the cancels count moves by one and the source goes.
	ui::EscapeStack stack;
	ui::ArmEscape armEscape;
	armEscape.attach(rig.mod, stack);
	armEscape.setOnEscape([&] { rig.report.cancelled(); });
	(void)rig.mod.arm(true); // re-arm so the entry is on the stack
	(void)rig.report.sync();
	REQUIRE(rig.read().source == rig.token());
	const uint32_t before = rig.read().cancels;
	REQUIRE(stack.closeTop());
	s = rig.read();
	CHECK(s.cancels == before + 1);
	CHECK(s.source == 0);
	// A DISARM BY ANY OTHER ROAD IS NOT A CANCEL.
	(void)rig.mod.arm(true);
	(void)rig.report.sync();
	(void)rig.mod.arm(false);
	(void)rig.report.sync();
	CHECK(rig.read().cancels == before + 1);
	armEscape.detach();

	// THE CALLER'S SIZE IS HONOURED: a table built before `paused` existed is not written past.
	device::AssignState big;
	big.size = static_cast<uint32_t>(offsetof(device::AssignState, paused));
	big.paused = 77;
	REQUIRE(rig.state(&big));
	CHECK(big.paused == 77);
	CHECK(big.size == static_cast<uint32_t>(offsetof(device::AssignState, paused)));
}

//------------------------------------------------------------------------------------------------//
// A LEAF THAT KEEPS THE TABLE IT WAS HANDED — the services a device really reads, as the converger made them.   //
//------------------------------------------------------------------------------------------------//

struct Leaf {
	int unused = 0;
};
device::LeafServices gHanded {}; // the last non-empty table a probe was handed

constexpr device::AudioOps kLeafOps {
	.stateBytes = sizeof(Leaf),
	.stateAlign = alignof(Leaf),
	.construct = [](void* s) { new (s) Leaf {}; },
	.destruct = [](void* s) { static_cast<Leaf*>(s)->~Leaf(); },
	.prepare = [](void*, double, int) {},
	.reset = [](void*) {},
	.setSlot = nullptr,
	.setFields = [](void*, const float*, size_t) {},
	.processStereo = [](void*, float*, float*, int) {},
	.setHost = [](void*, const device::LeafServices& services) {
		if (services.host != nullptr) {
			gHanded = device::LeafServices::taken(services);
		}
	},
};
constexpr std::array<device::ParamDesc, 1> kLeafParams { {
	{ "amt", "Amount", 0.0, 1.0, 0.5, false, device::Unit::Number, {}, /*modulatable=*/true },
} };
const device::Descriptor kLeafDesc {
	.traits = { .tag = "asgL", .name = "Assign Leaf", .hasCard = false, .hasExpanded = false, .perVoiceControl = -1 },
	.params = kLeafParams,
	.outputs = {},
	.audio = &kLeafOps,
};

/// THE LEAF SEATED IN THE CATALOGUE FOR ONE CASE.
struct SeatedLeaf {
	SeatedLeaf() {
		gHanded = {};
		seatedDeviceForTest() = &kLeafDesc;
	}
	~SeatedLeaf() { seatedDeviceForTest() = nullptr; }
};

/// A LEAF `depth` CHAINS DOWN FROM `rig`'S HOST, handed its services by the converger of the chain it stands in, and the chains between: each holds a device (the "container" the next
/// one's gate is made for) and is given the gate its host makes for it.
template <typename R>
struct Nest {
	R rig;
	SeatedLeaf seated;
	std::vector<std::unique_ptr<rack::InnerChain>> chains;
	rack::RackBridge* inner = nullptr;
	DeviceInstanceId leaf = kNoInstance;
	device::LeafServices table {};

	explicit Nest(int depth) {
		device::OuterGate gate = rig.gate();
		for (int d = 0; d < depth; ++d) {
			auto chain = std::make_unique<rack::InnerChain>(rack::kRackAxes);
			chain->setOuterGate(gate);
			chain->prepare(48000.0, 4096);
			chain->adopt(hostCatalogue());
			REQUIRE(chain->bridge() != nullptr);
			const DeviceInstanceId anchor = chain->bridge()->addDevice(fx::comp::kTraits.tag);
			REQUIRE(anchor != kNoInstance);
			gate = chain->bridge()->outerGateFor(anchor);
			chains.push_back(std::move(chain));
		}
		if (depth > 0) {
			inner = chains.back()->bridge();
			leaf = inner->addDevice(kLeafDesc.traits.tag);
			REQUIRE(leaf != kNoInstance);
			inner->drain();
			inner->drain();
		}
		table = gHanded;
	}
	~Nest() {
		chains.clear();
		rig.report.detach();
	}
	/// THE ARMED SOURCE AS A LEAF `depth` CHAINS IN SPELLS IT.
	[[nodiscard]] backplane::Source spelled(int depth) const {
		backplane::Source s = rig.source();
		for (int d = 0; d < depth; ++d) {
			s = s.asOuter();
		}
		return s;
	}
};

template <typename R>
void nestedScenario(int depth) {
	Nest<R> nest(depth);
	R& rig = nest.rig;
	REQUIRE(nest.table.host != nullptr); // the converger handed the leaf its table
	const device::LeafServices& t = nest.table;
	REQUIRE(t.offers(&device::LeafServices::assignState));
	REQUIRE(t.offers(&device::LeafServices::assignRoute));
	const DeviceInstanceId leaf = nest.leaf;
	const backplane::Source key = nest.spelled(depth);
	const backplane::Destination dst = backplane::Destination::control(leaf, 0);

	// NOTHING ARMED: the leaf is told so, truthfully.
	device::AssignState st;
	REQUIRE(t.assignState(t.host, t.self, &st));
	CHECK(st.source == 0);

	rig.mod.focus(rig.source());
	(void)rig.mod.arm(true);
	REQUIRE(rig.report.sync());
	st = device::AssignState {};
	REQUIRE(t.assignState(t.host, t.self, &st));
	CHECK(st.source == backplane::assignToken(key)); // the outermost arm, spelled as this level spells an outer source
	CHECK(st.source != 0);

	// ASSIGN ENDS; THE ROUTE COMES ON THE NEXT BEAT, into the leaf's own host, where every route from an outer source lives.
	(void)rig.mod.arm(false);
	(void)rig.report.sync();
	REQUIRE(t.assignRoute(t.host, t.self, backplane::assignToken(key), 0, -0.5f));
	rack::RackBridge& host = *nest.inner;
	CHECK(host.routeAmount(key, dst) == doctest::Approx(-0.5f).epsilon(kRange));
	CHECK(rig.history.length() == 1); // in the OUTERMOST editor's one history
	rig.history.undo();
	CHECK(host.routeAmount(key, dst) == 0.0f);
	rig.history.redo();
	CHECK(host.routeAmount(key, dst) == doctest::Approx(-0.5f).epsilon(kRange));
	// REPLACE: undo puts the amount back, not nothing.
	REQUIRE(t.assignRoute(t.host, t.self, backplane::assignToken(key), 0, 0.75f));
	CHECK(host.routeAmount(key, dst) == doctest::Approx(0.75f).epsilon(kRange));
	rig.history.undo();
	CHECK(host.routeAmount(key, dst) == doctest::Approx(-0.5f).epsilon(kRange));
	// A REFUSAL AT DEPTH: a control the leaf does not have.
	const size_t steps = rig.history.length();
	CHECK_FALSE(t.assignRoute(t.host, t.self, backplane::assignToken(key), 77, 0.3f));
	CHECK(rig.history.length() == steps);
	// AN ESCAPE AT THE OUTERMOST EDITOR REACHES THE LEAF.
	rig.report.cancelled();
	REQUIRE(t.assignState(t.host, t.self, &st));
	CHECK(st.cancels == 1);
	// THE STEP DOES NOT OUTLIVE ITS HOST: an undo after the chain is gone does nothing and does not crash.
	nest.chains.clear();
	rig.history.undo();
	rig.history.redo();
}

int gAltHeld = 0;
int altProbe() { return gAltHeld; }

/// THE CHECKS A LEAF'S OWN TABLE MUST PASS, whatever stands between it and the outermost host: the armed source read, the route made into `host` (the leaf's own),
/// one step in the editor's history and its undo and redo, and the pause read as the editor's own Alt poll sets and clears it.
template <typename R, typename Host>
void realTableChecks(R& rig, const device::LeafServices& t, Host& host, backplane::Source key, DeviceInstanceId leaf) {
	REQUIRE(t.host != nullptr);
	REQUIRE(t.offers(&device::LeafServices::assignState));
	REQUIRE(t.offers(&device::LeafServices::assignRoute));
	const backplane::Destination dst = backplane::Destination::control(leaf, 0);
	device::AssignState st;
	REQUIRE(t.assignState(t.host, t.self, &st));
	CHECK(st.source == 0);
	rig.mod.focus(rig.source());
	(void)rig.mod.arm(true);
	REQUIRE(rig.report.sync());
	st = device::AssignState {};
	REQUIRE(t.assignState(t.host, t.self, &st));
	CHECK(st.source == backplane::assignToken(key));
	CHECK(st.paused == 0);
	// THE ALT PAUSE, through the call the editor's tick makes.
	gAltHeld = visage::kModifierAlt;
	(void)ui::pollAltPause(rig.mod, nullptr, &altProbe);
	REQUIRE(rig.report.sync());
	REQUIRE(t.assignState(t.host, t.self, &st));
	CHECK(st.paused == 1);
	CHECK(st.source == backplane::assignToken(key));
	gAltHeld = 0;
	(void)ui::pollAltPause(rig.mod, nullptr, &altProbe);
	REQUIRE(rig.report.sync());
	REQUIRE(t.assignState(t.host, t.self, &st));
	CHECK(st.paused == 0);
	// ASSIGNING ENDS, and the route comes on the next beat.
	(void)rig.mod.arm(false);
	(void)rig.report.sync();
	REQUIRE(t.assignState(t.host, t.self, &st));
	CHECK(st.source == 0);
	REQUIRE(t.assignRoute(t.host, t.self, backplane::assignToken(key), 0, -0.5f));
	CHECK(host.routeAmount(key, dst) == doctest::Approx(-0.5f).epsilon(kRange));
	CHECK(rig.history.length() == 1);
	rig.history.undo();
	CHECK(host.routeAmount(key, dst) == 0.0f);
	rig.history.redo();
	CHECK(host.routeAmount(key, dst) == doctest::Approx(-0.5f).epsilon(kRange));
}

} // namespace

TEST_CASE("assignRoute makes a route at the signed depth; one undo removes it and redo restores it (Feathers bridge)") { newRouteScenario<FeathersRig>(); }
TEST_CASE("assignRoute makes a route at the signed depth; one undo removes it and redo restores it (rack bridge)") { newRouteScenario<RackRig>(); }

TEST_CASE("assignRoute on an existing route replaces its amount; undo restores the previous amount, redo the new one (Feathers bridge)") { replaceScenario<FeathersRig>(); }
TEST_CASE("assignRoute on an existing route replaces its amount; undo restores the previous amount, redo the new one (rack bridge)") { replaceScenario<RackRig>(); }

TEST_CASE("every assignRoute refusal returns false and changes no route and no undo step (Feathers bridge)") { refusalScenario<FeathersRig>(); }
TEST_CASE("every assignRoute refusal returns false and changes no route and no undo step (rack bridge)") { refusalScenario<RackRig>(); }

TEST_CASE("assignRoute still works on the beat after assigning ended (Feathers bridge)") { afterAssignScenario<FeathersRig>(); }
TEST_CASE("assignRoute still works on the beat after assigning ended (rack bridge)") { afterAssignScenario<RackRig>(); }

TEST_CASE("assignState reads the armed source's token, counts Escape cancels, and shows Alt's pause only while held (Feathers bridge)") { stateScenario<FeathersRig>(); }
TEST_CASE("assignState reads the armed source's token, counts Escape cancels, and shows Alt's pause only while held (rack bridge)") { stateScenario<RackRig>(); }

TEST_CASE("a leaf at depth 0 reads and assigns through the services table the converger handed it (rack bridge)") {
	SeatedLeaf seated;
	RackRig rig;
	const DeviceInstanceId leaf = rig.bridge.addDevice(kLeafDesc.traits.tag);
	REQUIRE(leaf != kNoInstance);
	rig.bridge.drain();
	rig.bridge.drain();
	const device::LeafServices t = gHanded;
	REQUIRE(t.host != nullptr);
	rig.mod.focus(rig.source());
	(void)rig.mod.arm(true);
	REQUIRE(rig.report.sync());
	device::AssignState st;
	REQUIRE(t.offers(&device::LeafServices::assignState));
	REQUIRE(t.assignState(t.host, t.self, &st));
	CHECK(st.source == rig.token());
	REQUIRE(t.assignRoute(t.host, t.self, st.source, 0, 0.25f));
	CHECK(rig.amount() == 0.0f); // (the comp's control; the route is onto the leaf)
	CHECK(rig.bridge.routeAmount(rig.source(), backplane::Destination::control(leaf, 0)) == doctest::Approx(0.25f).epsilon(kRange));
	CHECK(rig.history.length() == 1);
	rig.history.undo();
	CHECK(rig.bridge.routeAmount(rig.source(), backplane::Destination::control(leaf, 0)) == 0.0f);
}

TEST_CASE("a leaf one chain down reads the outermost arm and its route lives in its own host, one undo step in the editor's history (rack bridge host)") { nestedScenario<RackRig>(1); }
TEST_CASE("a leaf two chains down reads the outermost arm and its route lives in its own host, one undo step in the editor's history (rack bridge host)") { nestedScenario<RackRig>(2); }
TEST_CASE("a leaf one chain down reads the outermost arm and its route lives in its own host, one undo step in the editor's history (Feathers bridge host)") { nestedScenario<FeathersRig>(1); }
TEST_CASE("a leaf two chains down reads the outermost arm and its route lives in its own host, one undo step in the editor's history (Feathers bridge host)") { nestedScenario<FeathersRig>(2); }

TEST_CASE("a chain whose host's gate offers no assign services answers from its own board: nothing armed, and it does not ask") {
	rack::RackEngine engine { rack::kRackAxes, hostCatalogue() };
	rack::RackBridge top { engine };
	device::OuterGate gate = top.outerGateFor(top.addDevice(fx::comp::kTraits.tag));
	gate.assignState = nullptr; // a host with no word on it
	rack::InnerChain chain { rack::kRackAxes };
	chain.setOuterGate(gate);
	chain.prepare(48000.0, 4096);
	chain.adopt(hostCatalogue());
	device::AssignState st;
	REQUIRE(chain.bridge()->assignState(kNoInstance, &st));
	CHECK(st.source == 0);
}

TEST_CASE("a chain's assign services follow the gate that carries them, in either order with a bare gate, and an empty gate lets go") {
	RackRig rig;
	rig.mod.focus(rig.source());
	(void)rig.mod.arm(true);
	REQUIRE(rig.report.sync());
	const device::OuterGate capable = rig.gate();
	device::OuterGate bare; // what the chain plugin's own lane hands its chain: an upstream test and nothing else
	bare.upstream = [](const void*, DeviceInstanceId, backplane::Source) { return false; };
	rack::InnerChain chain { rack::kRackAxes };
	chain.prepare(48000.0, 4096);
	chain.adopt(hostCatalogue());
	rack::RackBridge& b = *chain.bridge();
	const uint64_t want = backplane::assignToken(rig.source().asOuter());
	device::AssignState st;
	// A CAPABLE GATE, THEN A BARE ONE: the services stay.
	b.setOuterGate(capable);
	b.setOuterGate(bare);
	REQUIRE(b.assignState(kNoInstance, &st));
	CHECK(st.source == want);
	// A BARE ONE, THEN A CAPABLE: the services arrive.
	b.setOuterGate(device::OuterGate {});
	b.setOuterGate(bare);
	st = device::AssignState {};
	REQUIRE(b.assignState(kNoInstance, &st));
	CHECK(st.source == 0); // its own board, where nothing is armed
	b.setOuterGate(capable);
	REQUIRE(b.assignState(kNoInstance, &st));
	CHECK(st.source == want);
	// AN EMPTY GATE (the chain let go of its host) CLEARS THEM.
	b.setOuterGate(device::OuterGate {});
	st = device::AssignState {};
	REQUIRE(b.assignState(kNoInstance, &st));
	CHECK(st.source == 0);
	rig.report.detach();
}

// THE DEVICE ON A REAL BRIDGE (not the stub host), one chain down, with the editor's own history: a hand moves the hosted plugin's knob while a source is armed, assigning ends, the route stands
// in the leaf's own host as ONE undo step, the knob goes back without a step of its own, and one undo takes the route away (the knob where it began) and redo brings it back.
TEST_CASE("the Plugin device on a real bridge one chain down: a wiggle makes one route and one undo step, the put-back adds none, undo and redo move only the route") {
	hosting::setHostingEnabled(true); // the plugin is opened only where hosting is on
	fx::plugin::setEnvOverrideAllowed(true); // and the probe is named by the environment
#if defined(_WIN32)
	_putenv_s(fx::plugin::kPathVariable, FEATHERS_CLAP_PROBE_PATH);
#else
	setenv(fx::plugin::kPathVariable, FEATHERS_CLAP_PROBE_PATH, 1);
#endif
	RackRig rig;
	rack::InnerChain chain { rack::kRackAxes };
	chain.setOuterGate(rig.gate());
	chain.prepare(48000.0, 4096);
	chain.adopt(hostCatalogue());
	rack::RackBridge* inner = chain.bridge();
	REQUIRE(inner != nullptr);
	const DeviceInstanceId id = inner->addDevice(fx::plugin::kDescriptor.traits.tag);
	REQUIRE(id != kNoInstance);
	inner->drain();
	chain.prepare(48000.0, 4096); // the plugin is opened when the device is prepared with the chain
	const size_t lane = chain.engine().slotOf(id);
	REQUIRE(lane != rack::RackEngine::kNoSlot);
	void* storage = chain.engine().slotAtLane(lane).storage.get();
	const auto beat = [&] {
		std::array<float, 64> l {};
		std::array<float, 64> r {};
		chain.engine().processStereo(l.data(), r.data(), 64, backplane::unknownBlock());
		inner->drain();
		fx::plugin::kAudioOps.service(storage);
	};
	beat();
	const auto* guest = dynamic_cast<const hosting::ClapGuest*>(fx::plugin::hostedForTest(storage));
	REQUIRE(guest != nullptr);
	const clap_plugin* plugin = guest->raw();
	const auto* ext = static_cast<const test::probe::Extension*>(plugin->get_extension(plugin, test::probe::kExtensionId));
	REQUIRE(ext != nullptr);
	REQUIRE(fx::plugin::paramValueOf(storage, test::probe::kGainParamId) == doctest::Approx(test::probe::kGainDefault));

	// THE OUTERMOST EDITOR ARMS A SOURCE; the device reads it through the converger's table
	rig.mod.focus(rig.source());
	(void)rig.mod.arm(true);
	REQUIRE(rig.report.sync());
	beat();
	// THE HAND, IN THE PLUGIN'S OWN WINDOW: the gain from 0.5 to 1.5
	ext->emitGesture(plugin, test::probe::kGainParamId, true);
	ext->emitValue(plugin, test::probe::kGainParamId, 1.5);
	beat();
	ext->emitGesture(plugin, test::probe::kGainParamId, false);
	beat();
	CHECK(rig.history.length() == 0); // the hand's own moves are no step of the editor's history
	// ASSIGNING ENDS: the route comes on the next beat
	(void)rig.mod.arm(false);
	(void)rig.report.sync();
	beat();
	const int k = fx::plugin::controlOf(storage, test::probe::kGainParamId);
	REQUIRE(k >= 0);
	const backplane::Source key = rig.source().asOuter();
	const backplane::Destination dst = backplane::Destination::control(id, fx::plugin::kFirstBank + static_cast<size_t>(k));
	CHECK(inner->routeAmount(key, dst) == doctest::Approx(0.5f).epsilon(kRange)); // (1.5 - 0.5) of a range of 2
	REQUIRE(rig.history.length() == 1);
	// THE KNOB GOES BACK, and that is no step
	beat();
	beat();
	CHECK(fx::plugin::paramValueOf(storage, test::probe::kGainParamId) == doctest::Approx(test::probe::kGainDefault).epsilon(1e-6));
	CHECK(rig.history.length() == 1);
	// ONE UNDO: the route goes, the knob stays where it began
	rig.history.undo();
	beat();
	CHECK(inner->routeAmount(key, dst) == 0.0f);
	CHECK(fx::plugin::paramValueOf(storage, test::probe::kGainParamId) == doctest::Approx(test::probe::kGainDefault).epsilon(1e-6));
	rig.history.redo();
	beat();
	CHECK(inner->routeAmount(key, dst) == doctest::Approx(0.5f).epsilon(kRange));
	CHECK(fx::plugin::paramValueOf(storage, test::probe::kGainParamId) == doctest::Approx(test::probe::kGainDefault).epsilon(1e-6));
	rig.report.detach();
}

TEST_CASE("a leaf inside the registered Rack, built by the chain plugin's own bridge, reads the armed source and assigns through the table it was handed") {
	SeatedLeaf seated;
	RackRig rig;
	const DeviceInstanceId rackId = rig.bridge.addDevice(rack::parallel::kDescriptor.traits.tag);
	REQUIRE(rackId != kNoInstance);
	rig.bridge.drain();
	rig.bridge.drain();
	rack::parallel::Rack* rack = rack::parallel::rackOf(rig.bridge.containerSurfaceOf(rackId));
	REQUIRE(rack != nullptr);
	rack::InnerChain* chain = rack->chainAt(0);
	REQUIRE(chain != nullptr);
	rack::RackBridge* inner = chain->bridge();
	REQUIRE(inner != nullptr);
	const DeviceInstanceId leaf = inner->addDevice(kLeafDesc.traits.tag);
	REQUIRE(leaf != kNoInstance);
	inner->drain();
	inner->drain();
	const device::LeafServices table = gHanded;
	realTableChecks(rig, table, *inner, rig.source().asOuter(), leaf);
	rig.report.detach();
}

TEST_CASE("a leaf inside the registered Rack in the Feathers lane, built by the synth's own converger, reads the armed source and assigns through the table it was handed") {
	SeatedLeaf seated;
	FeathersRig rig;
	const size_t at = rig.bridge.addFxDevice(rack::parallel::kDescriptor.traits.tag);
	REQUIRE(at != kNoPosition);
	const DeviceInstanceId rackId = rig.bridge.fxDeviceAt(at);
	rig.provision();
	rack::parallel::Rack* rack = rack::parallel::rackOf(rig.bridge.fxBodies().surfaceOf(rackId));
	REQUIRE(rack != nullptr);
	rack::InnerChain* chain = rack->chainAt(0);
	REQUIRE(chain != nullptr);
	rack::RackBridge* inner = chain->bridge();
	REQUIRE(inner != nullptr);
	const DeviceInstanceId leaf = inner->addDevice(kLeafDesc.traits.tag);
	REQUIRE(leaf != kNoInstance);
	inner->drain();
	inner->drain();
	const device::LeafServices table = gHanded;
	realTableChecks(rig, table, *inner, rig.source().asOuter(), leaf);
}

//------------------------------------------------------------------------------------------------//
// ONE ARM ACROSS THE EDITOR TREE — the exact calls an inner panel makes (`ChainExpanded::modulationBound`,   //
// `BorrowedArmRelay::relay`), over the states a panel has.                                                   //
//------------------------------------------------------------------------------------------------//

TEST_CASE("one arm: a hand arm in the host, then a hand arm in an inner panel's own state, leaves the host's hand arm off") {
	ui::ModState host;
	ui::ModState inner;
	inner.setParent(&host); // as a panel's `modulationBound` does
	ui::BorrowedArmRelay relay;
	relay.setTarget(&host);
	const backplane::Source s1 = backplane::Source::output(5, 0);
	const backplane::Source s2 = backplane::Source::output(7, 0);
	const backplane::Source exported = backplane::Source::containerExported(9, 0);
	host.focus(s1);
	(void)host.arm(true);
	REQUIRE(host.armedLocally());
	inner.focus(s2);
	(void)inner.arm(true);
	CHECK_FALSE(host.armedLocally()); // before the panel's tick relays
	CHECK(inner.armedLocally());
	// THE PANEL'S TICK: the inner arm is lent to the host, spelled as the container's export.
	(void)relay.relay(exported);
	CHECK(inner.armedLocally());
	CHECK(host.armedLocally());
	CHECK(host.source() == exported); // the host holds the borrowed spelling, not its own hand's source
	CHECK(host.source() != s1);
}

TEST_CASE("one arm: a hand arm in an inner panel's own state, then a hand arm in the host, leaves the inner arm off") {
	ui::ModState host;
	ui::ModState inner;
	inner.setParent(&host);
	ui::BorrowedArmRelay relay;
	relay.setTarget(&host);
	const backplane::Source s1 = backplane::Source::output(5, 0);
	const backplane::Source s2 = backplane::Source::output(7, 0);
	const backplane::Source exported = backplane::Source::containerExported(9, 0);
	inner.focus(s2);
	(void)inner.arm(true);
	(void)relay.relay(exported); // the panel's tick has lent it
	REQUIRE(host.armedLocally());
	// THE HAND ARMS A SOURCE IN THE HOST
	host.focus(s1);
	(void)host.arm(true);
	CHECK(host.source() == s1);
	CHECK_FALSE(inner.armedLocally()); // one hand, one arm
}

/// A REAL RACK IN THE CHAIN PLUGIN'S BRIDGE WITH ONE OF ITS OWN MODULATORS AND A LEAF BESIDE IT, and the inner panel's own state armed on the modulator and lent to the host as the
/// panel's tick lends it (`BorrowedArmRelay`), with the editor's report told.
struct RackWithInnerArm {
	SeatedLeaf seated;
	RackRig rig;
	DeviceInstanceId rackId = kNoInstance;
	rack::RackBridge* inner = nullptr;
	DeviceInstanceId lfo = kNoInstance;
	DeviceInstanceId leaf = kNoInstance;
	device::LeafServices table {};
	ui::ModState panel;
	ui::BorrowedArmRelay relay;

	RackWithInnerArm() {
		rackId = rig.bridge.addDevice(rack::parallel::kDescriptor.traits.tag);
		REQUIRE(rackId != kNoInstance);
		rig.bridge.drain();
		rig.bridge.drain();
		rack::parallel::Rack* rack = rack::parallel::rackOf(rig.bridge.containerSurfaceOf(rackId));
		REQUIRE(rack != nullptr);
		REQUIRE(rack->chainAt(0) != nullptr);
		inner = rack->chainAt(0)->bridge();
		REQUIRE(inner != nullptr);
		lfo = inner->addDevice(mod::lfo::kTraits.tag); // the Rack's own modulator
		REQUIRE(lfo != kNoInstance);
		panel.setParent(&rig.mod);
		relay.setTarget(&rig.mod);
	}
	~RackWithInnerArm() { rig.report.detach(); }
	void addLeaf() {
		leaf = inner->addDevice(kLeafDesc.traits.tag);
		REQUIRE(leaf != kNoInstance);
		inner->drain();
		inner->drain();
		table = gHanded;
		REQUIRE(table.host != nullptr);
	}
	/// THE HAND ARMS `source` IN THE INNER PANEL, and the panel's tick lends it to the host.
	void armInner(backplane::Source source) {
		panel.focus(source);
		(void)panel.arm(true);
		const backplane::Source exported = rig.bridge.containerExport(rackId, source);
		REQUIRE(exported != backplane::Source::nobody());
		(void)relay.relay(exported);
		(void)rig.report.sync();
	}
	device::AssignState read(const device::LeafServices& t) {
		device::AssignState st;
		REQUIRE(t.assignState(t.host, t.self, &st));
		return st;
	}
};

TEST_CASE("one arm: with only an inner panel's source armed, a leaf in the Rack reads that source's token, and its route comes from that source, one undo step") {
	RackWithInnerArm w;
	w.addLeaf();
	const backplane::Source own = backplane::Source::output(w.lfo, 0);
	const backplane::Destination dst = backplane::Destination::control(w.leaf, 0);
	w.armInner(own);
	const device::AssignState st = w.read(w.table);
	CHECK(st.source == backplane::assignToken(own)); // the inner source itself, the inverse of the export
	REQUIRE(w.table.assignRoute(w.table.host, w.table.self, st.source, 0, -0.25f));
	CHECK(w.inner->routeAmount(own, dst) == doctest::Approx(-0.25f).epsilon(kRange));
	CHECK(w.rig.history.length() == 1);
	w.rig.history.undo();
	CHECK(w.inner->routeAmount(own, dst) == 0.0f);
	w.rig.history.redo();
	CHECK(w.inner->routeAmount(own, dst) == doctest::Approx(-0.25f).epsilon(kRange));
}

TEST_CASE("one arm: arming a different inner source is a source switch for the leaf, the token changes and the cancels do not") {
	RackWithInnerArm w;
	const DeviceInstanceId second = w.inner->addDevice(mod::lfo::kTraits.tag);
	REQUIRE(second != kNoInstance);
	w.addLeaf();
	const backplane::Source one = backplane::Source::output(w.lfo, 0);
	const backplane::Source two = backplane::Source::output(second, 0);
	w.armInner(one);
	const device::AssignState a = w.read(w.table);
	REQUIRE(a.source == backplane::assignToken(one));
	// THE HAND ARMS THE OTHER ONE: the panel's state moves, and its tick lends the new export.
	w.panel.focus(two);
	(void)w.relay.relay(w.rig.bridge.containerExport(w.rackId, two));
	(void)w.rig.report.sync();
	const device::AssignState b = w.read(w.table);
	CHECK(b.source == backplane::assignToken(two));
	CHECK(b.source != a.source);
	CHECK(b.cancels == a.cancels);
}

TEST_CASE("one arm: a leaf OUTSIDE the Rack, while an inner source is armed, reads the Rack's export and its route comes from the export") {
	RackWithInnerArm w;
	const DeviceInstanceId outside = w.rig.bridge.addDevice(kLeafDesc.traits.tag); // after the Rack, in the host
	REQUIRE(outside != kNoInstance);
	w.rig.bridge.drain();
	w.rig.bridge.drain();
	const device::LeafServices t = gHanded;
	REQUIRE(t.host != nullptr);
	const backplane::Source own = backplane::Source::output(w.lfo, 0);
	w.armInner(own);
	const backplane::Source exported = w.rig.bridge.containerExport(w.rackId, own);
	const device::AssignState st = w.read(t);
	CHECK(st.source == backplane::assignToken(exported));
	REQUIRE(t.assignRoute(t.host, t.self, st.source, 0, 0.5f));
	CHECK(w.rig.bridge.routeAmount(exported, backplane::Destination::control(outside, 0)) == doctest::Approx(0.5f).epsilon(kRange));
	CHECK(w.rig.history.length() == 1);
}

TEST_CASE("one arm: an inner source one Rack down, with the leaf two down inside a further Rack, reads that source spelled one host out") {
	RackWithInnerArm w;
	// a further Rack inside the first chain, after the modulator, and a leaf in ITS first chain
	const DeviceInstanceId innerRack = w.inner->addDevice(rack::parallel::kDescriptor.traits.tag);
	REQUIRE(innerRack != kNoInstance);
	w.inner->drain();
	w.inner->drain();
	rack::parallel::Rack* deeper = rack::parallel::rackOf(w.inner->containerSurfaceOf(innerRack));
	REQUIRE(deeper != nullptr);
	REQUIRE(deeper->chainAt(0) != nullptr);
	rack::RackBridge* deepest = deeper->chainAt(0)->bridge();
	REQUIRE(deepest != nullptr);
	const DeviceInstanceId leaf = deepest->addDevice(kLeafDesc.traits.tag);
	REQUIRE(leaf != kNoInstance);
	deepest->drain();
	deepest->drain();
	const device::LeafServices t = gHanded;
	REQUIRE(t.host != nullptr);
	const backplane::Source own = backplane::Source::output(w.lfo, 0);
	w.armInner(own);
	const device::AssignState st = w.read(t);
	CHECK(st.source == backplane::assignToken(own.asOuter())); // one hop, from the first Rack's level in
	REQUIRE(t.assignRoute(t.host, t.self, st.source, 0, 0.5f));
	CHECK(deepest->routeAmount(own.asOuter(), backplane::Destination::control(leaf, 0)) == doctest::Approx(0.5f).epsilon(kRange));
	CHECK(w.rig.history.length() == 1);
	w.rig.history.undo();
	CHECK(deepest->routeAmount(own.asOuter(), backplane::Destination::control(leaf, 0)) == 0.0f);
}

// THE REAL PLUGIN DEVICE AT THE TOP OF THE FEATHERS LANE, with the probe plugin, through the synth's own converger and the editor's own history: the same wiggle as one chain down.
TEST_CASE("the Plugin device at the top of the Feathers lane: a wiggle makes one route and one undo step, the put-back adds none, undo and redo move only the route") {
	hosting::setHostingEnabled(true);
	fx::plugin::setEnvOverrideAllowed(true);
#if defined(_WIN32)
	_putenv_s(fx::plugin::kPathVariable, FEATHERS_CLAP_PROBE_PATH);
#else
	setenv(fx::plugin::kPathVariable, FEATHERS_CLAP_PROBE_PATH, 1);
#endif
	FeathersRig rig;
	const size_t at = rig.bridge.addFxDevice(fx::plugin::kDescriptor.traits.tag);
	REQUIRE(at != kNoPosition);
	const DeviceInstanceId id = rig.bridge.fxDeviceAt(at);
	rig.provision();
	rig.synth.activate(48000.0, 4096); // the plugin is opened when the device is prepared
	rig.provision();
	std::array<float, 256> l {};
	std::array<float, 256> r {};
	for (int i = 0; i < 4; ++i) { // the bus runs a device only once a block has gone through it
		rig.synth.render(l.data(), r.data(), 64);
		rig.provision();
	}
	void* storage = const_cast<void*>(rig.synth.fxStorageForTagForTest(fx::plugin::kDescriptor.traits.tag));
	REQUIRE(storage != nullptr);
	const auto beat = [&] {
		rig.synth.render(l.data(), r.data(), 64);
		rig.provision();
		fx::plugin::kAudioOps.service(storage);
	};
	beat();
	const auto* guest = dynamic_cast<const hosting::ClapGuest*>(fx::plugin::hostedForTest(storage));
	REQUIRE(guest != nullptr);
	const clap_plugin* plugin = guest->raw();
	const auto* ext = static_cast<const test::probe::Extension*>(plugin->get_extension(plugin, test::probe::kExtensionId));
	REQUIRE(ext != nullptr);
	rig.mod.focus(rig.source());
	(void)rig.mod.arm(true);
	REQUIRE(rig.report.sync());
	beat();
	ext->emitGesture(plugin, test::probe::kGainParamId, true);
	ext->emitValue(plugin, test::probe::kGainParamId, 1.5);
	beat();
	ext->emitGesture(plugin, test::probe::kGainParamId, false);
	beat();
	CHECK(rig.history.length() == 0);
	(void)rig.mod.arm(false);
	(void)rig.report.sync();
	beat();
	const int k = fx::plugin::controlOf(storage, test::probe::kGainParamId);
	REQUIRE(k >= 0);
	const backplane::Destination dst = backplane::Destination::control(id, fx::plugin::kFirstBank + static_cast<size_t>(k));
	CHECK(rig.bridge.routeAmount(rig.source(), dst) == doctest::Approx(0.5f).epsilon(kRange));
	REQUIRE(rig.history.length() == 1);
	beat();
	beat();
	CHECK(fx::plugin::paramValueOf(storage, test::probe::kGainParamId) == doctest::Approx(test::probe::kGainDefault).epsilon(1e-6));
	CHECK(rig.history.length() == 1);
	rig.history.undo();
	beat();
	CHECK(rig.bridge.routeAmount(rig.source(), dst) == 0.0f);
	rig.history.redo();
	beat();
	CHECK(rig.bridge.routeAmount(rig.source(), dst) == doctest::Approx(0.5f).epsilon(kRange));
}

//------------------------------------------------------------------------------------------------//
// THE CHAIN PLUGIN'S OWN MODULATOR LANE (`EngineLane`, built at the plugin's start): the lane sets the chain's bridge an outer gate of its own,                //
// and a lane device armed in the editor is lent to the root state as `Source::laneOutput` (`RackEditor::laneRelay_`).                                        //
//------------------------------------------------------------------------------------------------//

TEST_CASE("the chain plugin with its lane: a leaf at the top of the chain reads assigning, and a lane device armed reads as its laneOutput token and routes") {
	SeatedLeaf seated;
	RackRig rig;
	rack::EngineLane lane { rig.engine, rig.bridge };
	lane.prepare(48000.0, 4096);
	rack::InnerChain* laneChain = lane.ensure();
	REQUIRE(laneChain != nullptr);
	REQUIRE(laneChain->bridge() != nullptr);
	const DeviceInstanceId lfo = laneChain->bridge()->addDevice(mod::lfo::kTraits.tag);
	REQUIRE(lfo != kNoInstance);
	laneChain->bridge()->drain();
	const DeviceInstanceId leaf = rig.bridge.addDevice(kLeafDesc.traits.tag);
	REQUIRE(leaf != kNoInstance);
	rig.bridge.drain();
	rig.bridge.drain();
	const device::LeafServices t = gHanded;
	REQUIRE(t.host != nullptr);
	CHECK(rig.bridge.hasOuterGate()); // the lane gave the chain a gate of its own
	// PLAIN ASSIGNING OF A SOURCE IN THE CHAIN ITSELF
	rig.mod.focus(rig.source());
	(void)rig.mod.arm(true);
	(void)rig.report.sync();
	device::AssignState st;
	const bool says = t.assignState(t.host, t.self, &st);
	CHECK(says); // the chain plugin's leaf must be told what is armed
	CHECK(st.source == rig.token());
	const backplane::Destination own = backplane::Destination::control(leaf, 0);
	REQUIRE(t.assignRoute(t.host, t.self, st.source, 0, -0.25f));
	CHECK(rig.bridge.routeAmount(rig.source(), own) == doctest::Approx(-0.25f).epsilon(kRange));
	CHECK(rig.history.length() == 1);
	rig.history.undo();
	CHECK(rig.bridge.routeAmount(rig.source(), own) == 0.0f);
	rig.history.redo();
	CHECK(rig.bridge.routeAmount(rig.source(), own) == doctest::Approx(-0.25f).epsilon(kRange));
	rig.history.undo();
	(void)rig.mod.arm(false);
	(void)rig.report.sync();
	// A LANE DEVICE ARMED, LENT TO THE ROOT AS THE LANE RELAY DOES
	const backplane::Source laneSource = backplane::Source::laneOutput(lfo, 0);
	const backplane::Destination dst = backplane::Destination::control(leaf, 0);
	ui::BorrowedArmRelay relay;
	relay.setTarget(&rig.mod);
	(void)relay.relay(laneSource);
	(void)rig.report.sync();
	CHECK(rig.bridge.mayRoute(laneSource, dst)); // plain assigning: the knob glows for it
	st = device::AssignState {};
	const bool saysLane = t.assignState(t.host, t.self, &st);
	CHECK(saysLane);
	CHECK(st.source == backplane::assignToken(laneSource));
	const bool made = t.assignRoute(t.host, t.self, backplane::assignToken(laneSource), 0, 0.5f);
	CHECK(made);
	CHECK(rig.bridge.routeAmount(laneSource, dst) == doctest::Approx(0.5f).epsilon(kRange));
	CHECK(rig.history.length() == 1);
	rig.history.undo();
	CHECK(rig.bridge.routeAmount(laneSource, dst) == 0.0f);
	rig.history.redo();
	CHECK(rig.bridge.routeAmount(laneSource, dst) == doctest::Approx(0.5f).epsilon(kRange));
	rig.report.detach();
}

// THE REAL PLUGIN DEVICE IN A RACK'S CHAIN, THE SOURCE ARMED IN THE INNER PANEL (not the host's editor): the leaf reads the inner source's own token, a wiggle of the hosted plugin's knob becomes one route from that
// source in the chain's own host, one undo step in the outermost editor's history, the put-back adds none, and undo and redo move only the route.
TEST_CASE("the Plugin device in a Rack's chain, a source armed in the inner panel: a wiggle makes one route from that source and one undo step") {
	hosting::setHostingEnabled(true);
	fx::plugin::setEnvOverrideAllowed(true);
#if defined(_WIN32)
	_putenv_s(fx::plugin::kPathVariable, FEATHERS_CLAP_PROBE_PATH);
#else
	setenv(fx::plugin::kPathVariable, FEATHERS_CLAP_PROBE_PATH, 1);
#endif
	RackWithInnerArm w;
	rack::parallel::Rack* rack = rack::parallel::rackOf(w.rig.bridge.containerSurfaceOf(w.rackId));
	REQUIRE(rack != nullptr);
	rack::InnerChain* chain = rack->chainAt(0);
	REQUIRE(chain != nullptr);
	const DeviceInstanceId id = w.inner->addDevice(fx::plugin::kDescriptor.traits.tag);
	REQUIRE(id != kNoInstance);
	w.inner->drain();
	chain->prepare(48000.0, 4096); // the plugin is opened when the device is prepared with the chain
	const size_t lane = chain->engine().slotOf(id);
	REQUIRE(lane != rack::RackEngine::kNoSlot);
	void* storage = chain->engine().slotAtLane(lane).storage.get();
	const auto* guest = dynamic_cast<const hosting::ClapGuest*>(fx::plugin::hostedForTest(storage));
	REQUIRE(guest != nullptr);
	const clap_plugin* plugin = guest->raw();
	const auto* ext = static_cast<const test::probe::Extension*>(plugin->get_extension(plugin, test::probe::kExtensionId));
	REQUIRE(ext != nullptr);
	const auto beat = [&] {
		std::array<float, 64> l {};
		std::array<float, 64> r {};
		chain->engine().processStereo(l.data(), r.data(), 64, backplane::unknownBlock());
		w.inner->drain();
		fx::plugin::kAudioOps.service(storage);
	};
	beat();
	REQUIRE(fx::plugin::paramValueOf(storage, test::probe::kGainParamId) == doctest::Approx(test::probe::kGainDefault));
	const backplane::Source own = backplane::Source::output(w.lfo, 0);
	w.armInner(own);
	beat();
	ext->emitGesture(plugin, test::probe::kGainParamId, true);
	ext->emitValue(plugin, test::probe::kGainParamId, 1.5);
	beat();
	ext->emitGesture(plugin, test::probe::kGainParamId, false);
	beat();
	CHECK(w.rig.history.length() == 0);
	// THE HAND LEAVES THE INNER ARM: the panel's state goes off and the lending is withdrawn
	(void)w.panel.arm(false);
	(void)w.relay.relay(backplane::Source::nobody());
	(void)w.rig.report.sync();
	beat();
	const int k = fx::plugin::controlOf(storage, test::probe::kGainParamId);
	REQUIRE(k >= 0);
	const backplane::Destination dst = backplane::Destination::control(id, fx::plugin::kFirstBank + static_cast<size_t>(k));
	CHECK(w.inner->routeAmount(own, dst) == doctest::Approx(0.5f).epsilon(kRange));
	REQUIRE(w.rig.history.length() == 1);
	beat();
	beat();
	CHECK(fx::plugin::paramValueOf(storage, test::probe::kGainParamId) == doctest::Approx(test::probe::kGainDefault).epsilon(1e-6));
	CHECK(w.rig.history.length() == 1);
	w.rig.history.undo();
	beat();
	CHECK(w.inner->routeAmount(own, dst) == 0.0f);
	w.rig.history.redo();
	beat();
	CHECK(w.inner->routeAmount(own, dst) == doctest::Approx(0.5f).epsilon(kRange));
}

//------------------------------------------------------------------------------------------------//
// (a) A SOURCE THE LEAF'S OWN CHAIN CANNOT ROUTE FROM IS NONE TO IT.                                  //
//------------------------------------------------------------------------------------------------//

TEST_CASE("one arm: an inner source armed in chain 1 of a Rack is none to a leaf in chain 2, and still the token to a leaf in chain 1") {
	RackWithInnerArm w;
	w.addLeaf(); // in chain 1
	const device::LeafServices one = w.table;
	rack::parallel::Rack* rack = rack::parallel::rackOf(w.rig.bridge.containerSurfaceOf(w.rackId));
	REQUIRE(rack != nullptr);
	const size_t k = rack->addChain();
	REQUIRE(rack->chainAt(k) != nullptr);
	rack::RackBridge* second = rack->chainAt(k)->bridge();
	REQUIRE(second != nullptr);
	const DeviceInstanceId other = second->addDevice(kLeafDesc.traits.tag);
	REQUIRE(other != kNoInstance);
	second->drain();
	second->drain();
	const device::LeafServices two = gHanded;
	REQUIRE(two.host != nullptr);
	REQUIRE(two.host != one.host);
	const backplane::Source own = backplane::Source::output(w.lfo, 0);
	w.armInner(own);
	CHECK(w.read(one).source == backplane::assignToken(own));
	CHECK(w.read(two).source == 0); // plain assigning does not glow those knobs either
	// THE SAME TEST THE ROUTE MAKES: a route from that source onto chain 2's leaf is refused
	CHECK_FALSE(two.assignRoute(two.host, two.self, backplane::assignToken(own), 0, 0.5f));
}

//------------------------------------------------------------------------------------------------//
// (b) THE OTHER PANELS' ARMS: a site's PRE, a Chain device, and the chain plugin's lane device.        //
//------------------------------------------------------------------------------------------------//

namespace {

void settle(RackRig& rig) {
	std::array<float, 64> l {};
	std::array<float, 64> r {};
	rig.engine.processStereo(l.data(), r.data(), 64, backplane::unknownBlock());
	rig.bridge.drain();
	rig.bridge.publish(rig.engine);
}

} // namespace

TEST_CASE("one arm: a site's PRE modulator armed in the site panel — a leaf in PRE reads it and routes from it, a leaf in POST reads the export, and so does a leaf after the holder") {
	SeatedLeaf seated;
	RackRig rig;
	const DeviceInstanceId filter = rig.bridge.addDevice(fx::filter::kTraits.tag);
	REQUIRE(filter != kNoInstance);
	REQUIRE(rig.bridge.openSite(filter));
	settle(rig);
	auto* site = static_cast<rack::SiteChains*>(rig.bridge.containerSurfaceOf(siteKeyOf(filter)));
	REQUIRE(site != nullptr);
	rack::RackBridge* pre = site->pre().bridge();
	rack::RackBridge* post = site->post().bridge();
	REQUIRE(pre != nullptr);
	REQUIRE(post != nullptr);
	const DeviceInstanceId lfo = pre->addDevice(mod::lfo::kTraits.tag);
	const DeviceInstanceId preLeaf = pre->addDevice(kLeafDesc.traits.tag);
	REQUIRE(lfo != kNoInstance);
	REQUIRE(preLeaf != kNoInstance);
	pre->drain();
	pre->drain();
	const device::LeafServices inPre = gHanded;
	const DeviceInstanceId postLeaf = post->addDevice(kLeafDesc.traits.tag);
	REQUIRE(postLeaf != kNoInstance);
	post->drain();
	post->drain();
	const device::LeafServices inPost = gHanded;
	const DeviceInstanceId after = rig.bridge.addDevice(kLeafDesc.traits.tag); // after the holder, in the host
	REQUIRE(after != kNoInstance);
	settle(rig);
	settle(rig);
	const device::LeafServices inHost = gHanded;
	REQUIRE(inPre.host != nullptr);
	REQUIRE(inPost.host != nullptr);
	REQUIRE(inHost.host != nullptr);
	// THE SITE PANEL'S OWN STATE, hand-armed on the PRE modulator and lent as the device's export (`SiteExpanded::relayArm`)
	ui::ModState panel;
	panel.setParent(&rig.mod);
	ui::BorrowedArmRelay relay;
	relay.setTarget(&rig.mod);
	const backplane::Source own = backplane::Source::output(lfo, 0);
	panel.focus(own);
	(void)panel.arm(true);
	const backplane::Source exported = rig.bridge.siteExport(filter, own);
	REQUIRE(exported.isExport());
	(void)relay.relay(exported);
	(void)rig.report.sync();
	device::AssignState st;
	// IN PRE: the source itself, and the route comes from it
	REQUIRE(inPre.assignState(inPre.host, inPre.self, &st));
	CHECK(st.source == backplane::assignToken(own));
	REQUIRE(inPre.assignRoute(inPre.host, inPre.self, st.source, 0, 0.5f));
	CHECK(pre->routeAmount(own, backplane::Destination::control(preLeaf, 0)) == doctest::Approx(0.5f).epsilon(kRange));
	// IN POST: the export, one host out, the road POST reads PRE by
	st = device::AssignState {};
	REQUIRE(inPost.assignState(inPost.host, inPost.self, &st));
	CHECK(st.source == backplane::assignToken(exported.asOuter()));
	const bool madePost = inPost.assignRoute(inPost.host, inPost.self, st.source, 0, 0.25f);
	CHECK(madePost);
	CHECK(post->routeAmount(exported.asOuter(), backplane::Destination::control(postLeaf, 0)) == doctest::Approx(0.25f).epsilon(kRange));
	// AFTER THE HOLDER, IN THE HOST: the export itself
	st = device::AssignState {};
	REQUIRE(inHost.assignState(inHost.host, inHost.self, &st));
	CHECK(st.source == backplane::assignToken(exported));
	REQUIRE(inHost.assignRoute(inHost.host, inHost.self, st.source, 0, 0.75f));
	CHECK(rig.bridge.routeAmount(exported, backplane::Destination::control(after, 0)) == doctest::Approx(0.75f).epsilon(kRange));
	CHECK(rig.history.length() == 3);
	rig.report.detach();
}

TEST_CASE("one arm: a Chain device's inner modulator armed in its panel — a leaf beside it reads that source and routes from it") {
	SeatedLeaf seated;
	RackRig rig;
	const DeviceInstanceId chainId = rig.bridge.addDevice(rack::kDeviceDescriptor.traits.tag);
	REQUIRE(chainId != kNoInstance);
	settle(rig);
	settle(rig);
	rack::RackBridge* inner = rack::bridgeOf(rig.bridge.containerSurfaceOf(chainId));
	REQUIRE(inner != nullptr);
	const DeviceInstanceId lfo = inner->addDevice(mod::lfo::kTraits.tag);
	const DeviceInstanceId leaf = inner->addDevice(kLeafDesc.traits.tag);
	REQUIRE(lfo != kNoInstance);
	REQUIRE(leaf != kNoInstance);
	inner->drain();
	inner->drain();
	const device::LeafServices t = gHanded;
	REQUIRE(t.host != nullptr);
	ui::ModState panel;
	panel.setParent(&rig.mod);
	ui::BorrowedArmRelay relay;
	relay.setTarget(&rig.mod);
	const backplane::Source own = backplane::Source::output(lfo, 0);
	panel.focus(own);
	(void)panel.arm(true);
	const backplane::Source exported = rig.bridge.containerExport(chainId, own);
	REQUIRE(exported != backplane::Source::nobody());
	(void)relay.relay(exported);
	(void)rig.report.sync();
	device::AssignState st;
	REQUIRE(t.assignState(t.host, t.self, &st));
	CHECK(st.source == backplane::assignToken(own));
	REQUIRE(t.assignRoute(t.host, t.self, st.source, 0, -0.5f));
	CHECK(inner->routeAmount(own, backplane::Destination::control(leaf, 0)) == doctest::Approx(-0.5f).epsilon(kRange));
	CHECK(rig.history.length() == 1);
	rig.history.undo();
	CHECK(inner->routeAmount(own, backplane::Destination::control(leaf, 0)) == 0.0f);
	rig.report.detach();
}

TEST_CASE("one arm: the chain plugin's lane device armed, with the leaf inside a Rack in the chain — what the leaf reads and whether the route is made") {
	SeatedLeaf seated;
	RackRig rig;
	rack::EngineLane lane { rig.engine, rig.bridge };
	lane.prepare(48000.0, 4096);
	rack::InnerChain* laneChain = lane.ensure();
	REQUIRE(laneChain != nullptr);
	const DeviceInstanceId lfo = laneChain->bridge()->addDevice(mod::lfo::kTraits.tag);
	REQUIRE(lfo != kNoInstance);
	laneChain->bridge()->drain();
	const DeviceInstanceId rackId = rig.bridge.addDevice(rack::parallel::kDescriptor.traits.tag);
	REQUIRE(rackId != kNoInstance);
	rig.bridge.drain();
	rig.bridge.drain();
	rack::parallel::Rack* rack = rack::parallel::rackOf(rig.bridge.containerSurfaceOf(rackId));
	REQUIRE(rack != nullptr);
	REQUIRE(rack->chainAt(0) != nullptr);
	rack::RackBridge* inner = rack->chainAt(0)->bridge();
	REQUIRE(inner != nullptr);
	const DeviceInstanceId leaf = inner->addDevice(kLeafDesc.traits.tag);
	REQUIRE(leaf != kNoInstance);
	inner->drain();
	inner->drain();
	const device::LeafServices t = gHanded;
	REQUIRE(t.host != nullptr);
	const backplane::Source laneSource = backplane::Source::laneOutput(lfo, 0);
	ui::BorrowedArmRelay relay;
	relay.setTarget(&rig.mod);
	(void)relay.relay(laneSource);
	(void)rig.report.sync();
	device::AssignState st;
	REQUIRE(t.assignState(t.host, t.self, &st));
	CAPTURE(st.source);
	CHECK(st.source == backplane::assignToken(laneSource.asOuter()));
	const backplane::Destination dst = backplane::Destination::control(leaf, 0);
	CAPTURE(inner->mayRoute(laneSource.asOuter(), dst));
	const bool made = t.assignRoute(t.host, t.self, st.source, 0, 0.5f);
	CHECK(made);
	CHECK(inner->routeAmount(laneSource.asOuter(), dst) == doctest::Approx(0.5f).epsilon(kRange));
	rig.report.detach();
}

//------------------------------------------------------------------------------------------------//
// (c) A SECOND ARM ELSEWHERE TELLS THE FIRST SOURCE'S STATE'S FRAMES, in each shape the panels' states make.   //
//------------------------------------------------------------------------------------------------//

TEST_CASE("one arm: arming a second source elsewhere puts the first panel state off and tells its frames, for every shape of panel state") {
	struct Shape {
		const char* panel;
		int depth; // how many states between this one and the host's
	};
	// FxLaneRail::mod_, RackFrontColumn::mod_, ChainExpanded::mod_, ParallelRackExpanded::macroMod_, RackEditor::laneMod_ under the editor's state: one under the host.
	// SiteExpanded::mod_ is one under it too; its centreMod_ is two and its postMod_ three. The FM stage lanes are one under, while seated.
	const Shape shapes[] = { { "FxLaneRail / RackFrontColumn / ChainExpanded / ParallelRackExpanded macro / SiteExpanded mod_ / FM lane", 1 },
		                     { "SiteExpanded centreMod_", 2 },
		                     { "SiteExpanded postMod_", 3 } };
	for (const Shape& shape : shapes) {
		CAPTURE(shape.panel);
		for (const bool hostSecond : { true, false }) {
			CAPTURE(hostSecond);
			ui::ModState host;
			std::vector<std::unique_ptr<ui::ModState>> chain;
			ui::ModState* parent = &host;
			for (int d = 0; d < shape.depth; ++d) {
				chain.push_back(std::make_unique<ui::ModState>());
				chain.back()->setParent(parent);
				parent = chain.back().get();
			}
			ui::ModState& panel = *chain.back();
			ui::ModState& elsewhere = hostSecond ? host : *chain.front();
			ui::ModState& first = hostSecond ? panel : host;
			visage::Frame firstFrame;
			const ui::Watch w = first.watch(&firstFrame);
			const backplane::Source s1 = backplane::Source::output(5, 0);
			const backplane::Source s2 = backplane::Source::output(7, 0);
			first.focus(s1);
			(void)first.arm(true);
			REQUIRE(first.armedLocally());
			const size_t before = first.armFramesToldForTest();
			elsewhere.focus(s2);
			(void)elsewhere.arm(true);
			CHECK_FALSE(first.armedLocally()); // reads not armed
			CHECK(first.armFramesToldForTest() > before); // and its frames were told
			CHECK(elsewhere.armedLocally());
		}
	}
}
