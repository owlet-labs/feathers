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
#include "fx/comp/comp_types.h"
#include "mod/lfo/lfo_types.h"
#include "plugin/device_registry.h"
#include "plugin/gui_bridge.h"
#include "plugin/params.h"
#include "plugin/synth.h"
#include "plugin/ui/assign_report.h"
#include "plugin/ui/escape_stack.h"
#include "rack/rack_axes.h"
#include "rack/rack_bridge.h"
#include "rack/rack_engine.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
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
	~FeathersRig() override { report.detach(); }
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

TEST_CASE("a chain inside a host offers no assign services: its leaves are told false") {
	RackRig rig;
	rack::RackEngine innerEngine { rack::kRackAxes, hostCatalogue() };
	rack::RackBridge inner { innerEngine };
	device::OuterGate outer = rig.bridge.outerGateFor(rig.target);
	inner.setOuterGate(outer);
	REQUIRE(inner.hasOuterGate());
	const device::OuterGate g = inner.outerGateFor(1);
	CHECK(g.assignState == nullptr);
	CHECK(g.assignRoute == nullptr);
	// and the top-level host does offer them
	CHECK(rig.gate().assignState != nullptr);
	CHECK(rig.gate().assignRoute != nullptr);
}
