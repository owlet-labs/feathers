/*
 * Copyright © 2026 Owlet Records
 *
 * This file is part of Feathers.
 *
 * Feathers is free software: you can redistribute it and/or modify it under the terms of the GNU
 * General Public License as published by the Free Software Foundation,
 * either version 3 of the License, or (at your option) any later version.
 *
 * Feathers is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 * without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with Feathers. If not, see
 * <https://www.gnu.org/licenses/>.
 */

// A RACK'S MODULATOR LANE (backlog: container modulators). Slice 1: the engine and the state. Every case asserts a VALUE — a control as the
// engine resolved it for the block just run — and restates the expected number from the control's own declared span, never from the engine.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "backplane/axes.h"
#include "plugin/device_registry.h"
#include "mod/samplehold/samplehold_types.h"
#include "rack/parallel_rack.h"
#include "rack/rack_axes.h"
#include "rack/rack_bridge.h"
#include "rack/rack_engine.h"
#include "rack/rack_state.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

using namespace feathers;
namespace pr = feathers::rack::parallel;

namespace {

constexpr double kRate = 48000.0;
constexpr int kBlock = 256;

//------------------------------------------------------------------------------------------------//
// PROBES                                                                                           //
//------------------------------------------------------------------------------------------------//

/// x · gain — control 0 is the gain, 0..8, MODULATABLE: a route into it moves the sound by a number known in advance.
struct Gain {
	float gain = 1.0f;
};
constexpr std::array<device::ParamDesc, 1> kGainParams { {
	{ "gain", "Gain", 0.0, 8.0, 1.0, false, device::Unit::Number, {}, true },
} };
constexpr device::AudioOps kGainOps {
	.stateBytes = sizeof(Gain),
	.stateAlign = alignof(Gain),
	.construct = [](void* s) { new (s) Gain {}; },
	.destruct = [](void* s) { static_cast<Gain*>(s)->~Gain(); },
	.prepare = [](void*, double, int) {},
	.reset = [](void*) {},
	.setSlot = nullptr,
	.setFields = [](void* s, const float* f, size_t n) { static_cast<Gain*>(s)->gain = n > 0 ? f[0] : 1.0f; },
	.processStereo =
	    [](void* s, float* l, float* r, int frames) {
		    const float g = static_cast<Gain*>(s)->gain;
		    for (int i = 0; i < frames; ++i) {
			    l[i] *= g;
			    r[i] *= g;
		    }
	    },
};
const device::Descriptor kGain {
	.traits = { .tag = "lnG", .name = "Lane Gain", .hasCard = false, .hasExpanded = false, .perVoiceControl = -1 },
	.params = kGainParams,
	.outputs = {},
	.audio = &kGainOps,
};

/// A MODULATOR THAT PUTS OUT ITS OWN CONTROL — a held value standing in for an LFO. Its control is modulatable, so one lane device can move
/// another's.
struct Held {
	float value = 0.0f;
};
constexpr device::ModOps kHeldOps {
	.stateBytes = sizeof(Held),
	.stateAlign = alignof(Held),
	.construct = [](void* s) { new (s) Held {}; },
	.destruct = [](void* s) { static_cast<Held*>(s)->~Held(); },
	.prepare = [](void*, double) {},
	.reset = [](void*) {},
	.setFields = [](void* s, const float* f, size_t n) { static_cast<Held*>(s)->value = n > 0 ? f[0] : 0.0f; },
	.blockSamples = 64,
	.tick = [](void*, const device::ModTickContext&) {},
	.outputAt = [](const void* s, size_t) { return static_cast<const Held*>(s)->value; },
	.playhead = nullptr,
};
constexpr std::array<device::ParamDesc, 1> kHeldParams { {
	{ "value", "Value", -1.0, 1.0, 0.0, false, device::Unit::Number, {}, true },
} };
constexpr std::array<device::SourceDesc, 1> kHeldOutputs { { { "out", "Out" } } };
const device::Descriptor kHeld {
	.traits = { .tag = "lnH", .name = "Lane Held", .hasCard = false, .hasExpanded = false, .perVoiceControl = -1 },
	.params = kHeldParams,
	.outputs = kHeldOutputs,
	.mod = &kHeldOps,
};

const device::Descriptor* findProbe(void*, const char* tag) {
	for (const device::Descriptor* d : { &kGain, &kHeld }) {
		if (device::sameTag(tag, d->traits.tag)) {
			return d;
		}
	}
	return deviceForTag(tag);
}
const device::Catalogue kProbes { nullptr, &findProbe };

//------------------------------------------------------------------------------------------------//
// A RACK STANDING ALONE, AND A HOST OUTSIDE IT                                                     //
//------------------------------------------------------------------------------------------------//

/// A HOST'S SOURCES, as the outer reader the Rack is handed: four cells, all upstream.
struct FakeHost {
	std::array<float, 4> cell { 0.0f, 0.0f, 0.0f, 0.0f };
};
const float* fakeCell(const void* host, backplane::Source s) {
	auto* h = static_cast<const FakeHost*>(host);
	return s.device == kNoInstance && s.index < h->cell.size() ? &h->cell[s.index] : nullptr;
}
bool fakeUpstream(const void*, DeviceInstanceId, backplane::Source) { return true; }

struct Rig {
	void* mem = nullptr;
	std::array<float, static_cast<size_t>(pr::Param::kCount)> fields {};
	FakeHost host;

	explicit Rig(bool withHost = false) {
		mem = ::operator new(pr::kAudioOps.stateBytes, std::align_val_t { pr::kAudioOps.stateAlign });
		pr::kAudioOps.construct(mem);
		pr::kContainerOps.adopt(mem, kProbes);
		pr::kAudioOps.prepare(mem, kRate, 4096);
		for (size_t i = 0; i < fields.size(); ++i) {
			fields[i] = static_cast<float>(pr::kParamDescs[i].def);
		}
		if (withHost) {
			device::OuterGate gate;
			gate.host = &host;
			gate.self = 7;
			gate.upstream = &fakeUpstream;
			rack().setOuterGate(gate);
			device::OuterSources outer;
			outer.host = &host;
			outer.self = 7;
			outer.cell = &fakeCell;
			outer.upstream = &fakeUpstream;
			rack().setOuterSources(outer);
		}
	}
	~Rig() {
		pr::kAudioOps.destruct(mem);
		::operator delete(mem, std::align_val_t { pr::kAudioOps.stateAlign });
	}
	Rig(const Rig&) = delete;
	Rig& operator=(const Rig&) = delete;

	pr::Rack& rack() { return *pr::rackOf(mem); }
	void set(pr::Param p, float v) { fields[static_cast<size_t>(p)] = v; }
	rack::RackBridge& chain(size_t i = 0) { return *rack().chainAt(i)->bridge(); }
	rack::RackBridge& lane() { return *rack().ensureLane()->bridge(); }

	/// ONE BLOCK, the host's way. Returns the left channel; `in` feeds both.
	std::vector<float> run(const std::vector<float>& in) {
		std::vector<float> l = in;
		std::vector<float> r = in;
		pr::kAudioOps.setFields(mem, fields.data(), fields.size());
		pr::kAudioOps.processStereo(mem, l.data(), r.data(), static_cast<int>(l.size()));
		return l;
	}
	std::vector<float> runConstant(float v) { return run(std::vector<float>(kBlock, v)); }
	void settle(int blocks = 6) {
		for (int b = 0; b < blocks; ++b) {
			(void)runConstant(0.0f);
		}
	}

	DeviceInstanceId seatChain(const device::Descriptor& d, float field0, size_t chain = 0) {
		const DeviceInstanceId id = this->chain(chain).addDevice(d.traits.tag);
		REQUIRE(id != kNoInstance);
		this->chain(chain).setField(id, 0, field0);
		return id;
	}
	DeviceInstanceId seatLane(const device::Descriptor& d, float field0) {
		const DeviceInstanceId id = lane().addDevice(d.traits.tag);
		REQUIRE(id != kNoInstance);
		lane().setField(id, 0, field0);
		return id;
	}
	/// A CONTROL AS THE ENGINE RESOLVED IT FOR THE BLOCK JUST RUN — the value, not a render.
	static float resolved(const rack::RackEngine& e, DeviceInstanceId id, size_t control) {
		const size_t slot = e.slotOf(id);
		REQUIRE(slot != rack::RackEngine::kNoSlot);
		return e.resolvedFieldForTest(slot, control);
	}
	float chainValue(DeviceInstanceId id, size_t control = 0, size_t chain = 0) { return resolved(rack().chainAt(chain)->engine(), id, control); }
	float laneValue(DeviceInstanceId id, size_t control = 0) { return resolved(rack().lane()->engine(), id, control); }

	std::vector<uint8_t> save() const {
		std::vector<uint8_t> body;
		const device::ByteSink sink { &body, [](void* ctx, const uint8_t* data, size_t bytes) {
			                             auto* out = static_cast<std::vector<uint8_t>*>(ctx);
			                             out->insert(out->end(), data, data + bytes);
		                             } };
		REQUIRE(pr::kContainerOps.saveState(mem, sink));
		return body;
	}
	bool load(const std::vector<uint8_t>& body) { return pr::kContainerOps.loadState(mem, body.data(), body.size()); }
};

/// WHAT A DEVICE'S SPAN IS, restated from its declaration: a route adds `amount · source · (max − min)` to the base.
float spanOf(const device::Descriptor& d, size_t control) {
	return static_cast<float>(d.params[control].max - d.params[control].min);
}

} // namespace

//------------------------------------------------------------------------------------------------//
// THE SOURCE'S SCOPE BITS                                                                          //
//------------------------------------------------------------------------------------------------//

TEST_CASE("lane: a lane source's spelling is its own bit, disjoint from every other scope bit, and the hop arithmetic leaves it alone") {
	using S = backplane::Source;
	const S lane = S::laneOutput(5, 2);
	CHECK(lane.isLane());
	CHECK(lane.isOuter());          // spelled for a chain: one hop out
	CHECK(lane.outerHops() == 1u);
	CHECK(lane.laneOutputIndex() == 2u);
	CHECK(lane.device == 5u);
	CHECK_FALSE(lane.isExport());
	// THE ONE HOP THAT BROUGHT IT TO THE RACK, taken off, is still a lane source, no longer outer: the reader that holds the lane answers it.
	const S atRack = lane.inner();
	CHECK(atRack.isLane());
	CHECK_FALSE(atRack.isOuter());
	CHECK(atRack.laneOutputIndex() == 2u);
	// A DEVICE OUTPUT, A CORE SOURCE AND THE OTHER SCOPES ARE NOT A LANE'S.
	CHECK_FALSE(S::output(5, 2).isLane());
	CHECK_FALSE(S::core(2).isLane());
	CHECK_FALSE(S::outerOutput(5, 2).isLane());
	CHECK_FALSE(S::exported(5, 2).isLane());
	CHECK_FALSE(S::containerExported(5, 2).isLane());
	CHECK_FALSE(S::nobody().isLane());
	// TWO HOPS OUT keeps the lane bit and counts the hop: the lane of the host two out, not this rack's.
	CHECK(lane.asOuter().outerHops() == 2u);
	CHECK(lane.asOuter().isLane());
	CHECK(lane.asOuter().inner() == lane);
	// THE LAYOUT, pinned by value beside the static_asserts: bits 23-31 are the scope field and nothing else.
	CHECK(S::kLaneBit == 0x80000000u);
	CHECK((S::kLaneBit | S::kOuterBit | S::kExportBit | S::kContainerExportBit | S::kOuterDepthMask) == 0xFF800000u);
}

//------------------------------------------------------------------------------------------------//
// THE ENGINE: ORDER, DIRECTION, IDENTITY                                                           //
//------------------------------------------------------------------------------------------------//

TEST_CASE("lane: a lane modulator moves a chain device's control, by value, and ticks BEFORE the chains in the same block") {
	Rig rig;
	const DeviceInstanceId gain = rig.seatChain(kGain, 2.0f);
	const DeviceInstanceId held = rig.seatLane(kHeld, 0.5f);
	const backplane::Source out = backplane::Source::laneOutput(held, 0);
	REQUIRE(rig.chain().mayRoute(out, backplane::Destination::control(gain, 0)));
	rig.chain().setRouteAmount(out, backplane::Destination::control(gain, 0), 0.25f);
	CHECK(rig.chain().routeAmount(out, backplane::Destination::control(gain, 0)) == 0.25f);
	rig.settle();
	(void)rig.runConstant(1.0f);
	// gain 2 + 0.25 · 0.5 · span(8) = 3, restated from the declaration.
	const float expected = 2.0f + 0.25f * 0.5f * spanOf(kGain, 0);
	CHECK(rig.chainValue(gain) == doctest::Approx(expected).epsilon(1e-6));
	CHECK(expected == doctest::Approx(3.0f));
	// AND THE SOUND AGREES (the second assertion, so the first is not about a value nothing reads).
	const std::vector<float> out2 = rig.runConstant(1.0f);
	CHECK(out2.back() == doctest::Approx(expected).epsilon(1e-5));
	// THE LANE'S VALUE MOVES AND THE VERY NEXT BLOCK SHOWS IT, in the chain, with no block's delay: −0.5 gives 2 − 1.
	rig.lane().setField(held, 0, -0.5f);
	(void)rig.runConstant(1.0f);
	CHECK(rig.chainValue(gain) == doctest::Approx(2.0f + 0.25f * -0.5f * spanOf(kGain, 0)).epsilon(1e-6));
	CHECK(rig.chainValue(gain) == doctest::Approx(1.0f).epsilon(1e-6));
}

TEST_CASE("lane: a chain's device cannot modulate a lane device, and a lane device may modulate another lane device, and not back (the cycle rule every chain has)") {
	Rig rig;
	const DeviceInstanceId gain = rig.seatChain(kGain, 1.0f);
	const DeviceInstanceId first = rig.seatLane(kHeld, 0.5f);
	const DeviceInstanceId second = rig.seatLane(kHeld, 0.0f);
	// CHAIN -> LANE: the lane's table does not know a chain's device, so no route from one is admitted (and a chain device has no output anyway).
	CHECK_FALSE(rig.lane().mayRoute(backplane::Source::output(gain, 0), backplane::Destination::control(first, 0)));
	// LANE -> LANE: the first into the second is a route like any chain's; once it stands, the second into the first would close a cycle and is refused.
	CHECK(rig.lane().mayRoute(backplane::Source::output(first, 0), backplane::Destination::control(second, 0)));
	// A LANE SOURCE IS NOT A SOURCE OF THE LANE'S OWN TABLE (it is the chains' spelling).
	CHECK_FALSE(rig.lane().mayRoute(backplane::Source::laneOutput(first, 0), backplane::Destination::control(second, 0)));
	// AND THE ADMITTED ROUTE MOVES THE VALUE: second = 0 + 0.5 · 0.5 · span(2) = 0.5.
	rig.lane().setRouteAmount(backplane::Source::output(first, 0), backplane::Destination::control(second, 0), 0.5f);
	CHECK_FALSE(rig.lane().mayRoute(backplane::Source::output(second, 0), backplane::Destination::control(first, 0)));
	rig.settle();
	(void)rig.runConstant(0.0f);
	CHECK(rig.laneValue(second) == doctest::Approx(0.0f + 0.5f * 0.5f * spanOf(kHeld, 0)).epsilon(1e-6));
}

TEST_CASE("lane: the rack's built-in macros move a lane device's control, as they move a chain's") {
	Rig rig;
	const DeviceInstanceId held = rig.seatLane(kHeld, 0.0f);
	rig.set(pr::Param::Macro1, 0.5f);
	REQUIRE(rig.lane().mayRoute(backplane::Source::core(0), backplane::Destination::control(held, 0)));
	rig.lane().setRouteAmount(backplane::Source::core(0), backplane::Destination::control(held, 0), 0.5f);
	rig.settle();
	(void)rig.runConstant(0.0f);
	CHECK(rig.laneValue(held) == doctest::Approx(0.0f + 0.5f * 0.5f * spanOf(kHeld, 0)).epsilon(1e-6));
	rig.set(pr::Param::Macro1, 1.0f);
	(void)rig.runConstant(0.0f);
	CHECK(rig.laneValue(held) == doctest::Approx(0.0f + 0.5f * 1.0f * spanOf(kHeld, 0)).epsilon(1e-6));
}

TEST_CASE("lane: a source of the host OUTSIDE the rack moves a lane device's control, as it moves a chain device's") {
	Rig rig(true);
	rig.host.cell[0] = 0.5f;
	const DeviceInstanceId held = rig.seatLane(kHeld, 0.0f);
	const DeviceInstanceId gain = rig.seatChain(kGain, 1.0f);
	const backplane::Source outer = backplane::Source::outerCore(0);
	REQUIRE(rig.lane().mayRoute(outer, backplane::Destination::control(held, 0)));
	rig.lane().setRouteAmount(outer, backplane::Destination::control(held, 0), 0.5f);
	// THE SAME OUTER SOURCE INTO A CHAIN DEVICE, which must still work with a lane standing between the chain and its host.
	REQUIRE(rig.chain().mayRoute(outer, backplane::Destination::control(gain, 0)));
	rig.chain().setRouteAmount(outer, backplane::Destination::control(gain, 0), 0.25f);
	rig.settle();
	(void)rig.runConstant(1.0f);
	CHECK(rig.laneValue(held) == doctest::Approx(0.0f + 0.5f * 0.5f * spanOf(kHeld, 0)).epsilon(1e-6));
	CHECK(rig.chainValue(gain) == doctest::Approx(1.0f + 0.25f * 0.5f * spanOf(kGain, 0)).epsilon(1e-6));
}

TEST_CASE("lane: a removed lane device's routes die with its id; a device added after it in the same slot inherits nothing") {
	Rig rig;
	const DeviceInstanceId gain = rig.seatChain(kGain, 2.0f);
	const DeviceInstanceId first = rig.seatLane(kHeld, 0.5f);
	rig.chain().setRouteAmount(backplane::Source::laneOutput(first, 0), backplane::Destination::control(gain, 0), 0.25f);
	rig.settle();
	(void)rig.runConstant(1.0f);
	REQUIRE(rig.chainValue(gain) == doctest::Approx(3.0f).epsilon(1e-6));
	// THE DEVICE GOES, ANOTHER COMES (a value that would show an inherited route), and the chain reads NOTHING from it.
	rig.lane().removeDevice(first);
	const DeviceInstanceId second = rig.seatLane(kHeld, 1.0f);
	REQUIRE(second != first);
	// THE SLOT IS REUSED (the engine gives the new device the freed one), which is what makes this a test of identity and not of luck:
	rig.settle();
	CHECK(rig.rack().lane()->engine().slotOf(second) != rack::RackEngine::kNoSlot);
	rig.settle();
	(void)rig.runConstant(1.0f);
	CHECK(rig.chainValue(gain) == doctest::Approx(2.0f).epsilon(1e-6)); // base only: neither the old route nor an inherited one
	// AND THE NEW DEVICE'S OWN ROUTE IS ITS OWN.
	rig.chain().setRouteAmount(backplane::Source::laneOutput(second, 0), backplane::Destination::control(gain, 0), 0.25f);
	(void)rig.runConstant(1.0f);
	CHECK(rig.chainValue(gain) == doctest::Approx(2.0f + 0.25f * 1.0f * spanOf(kGain, 0)).epsilon(1e-6));
}

//------------------------------------------------------------------------------------------------//
// THE STATE                                                                                        //
//------------------------------------------------------------------------------------------------//

TEST_CASE("lane: a rack with no lane saves the bytes it always did (version 3), and one that holds a lane device saves version 4") {
	Rig plain;
	(void)plain.seatChain(kGain, 2.0f);
	const std::vector<uint8_t> bytes = plain.save();
	REQUIRE(bytes.size() > 6);
	CHECK(bytes[4] == static_cast<uint8_t>(pr::kBodyVersion)); // the u16 version after the magic
	CHECK(bytes[5] == 0);
	// A BUILT BUT EMPTY LANE WRITES NOTHING EITHER.
	(void)plain.lane();
	CHECK(plain.save() == bytes);
	Rig held;
	(void)held.seatChain(kGain, 2.0f);
	(void)held.seatLane(kHeld, 0.5f);
	const std::vector<uint8_t> withLane = held.save();
	CHECK(withLane[4] == static_cast<uint8_t>(pr::kBodyVersionLane));
	CHECK(withLane.size() > bytes.size());
}

TEST_CASE("lane: a lane's devices, fields, routes into a chain and a captured Sample & Hold value persist: save, load into a fresh rack, compare") {
	Rig a;
	const DeviceInstanceId gain = a.seatChain(kGain, 2.0f);
	const DeviceInstanceId held = a.seatLane(kHeld, 0.5f);
	const DeviceInstanceId snh = a.lane().addDevice(mod::samplehold::kTraits.tag);
	REQUIRE(snh != kNoInstance);
	a.chain().setRouteAmount(backplane::Source::laneOutput(held, 0), backplane::Destination::control(gain, 0), 0.25f);
	for (int b = 0; b < 400; ++b) {
		(void)a.runConstant(1.0f); // the free-running S&H takes samples, so there is a held value to persist
	}
	REQUIRE(a.chainValue(gain) == doctest::Approx(3.0f).epsilon(1e-6));
	const std::vector<uint8_t> saved = a.save();
	REQUIRE(saved[4] == static_cast<uint8_t>(pr::kBodyVersionLane));

	Rig b;
	REQUIRE(b.load(saved));
	REQUIRE(b.rack().lane() != nullptr);
	// THE LANE'S DEVICES BY IDENTITY, with their fields.
	REQUIRE(b.rack().laneHolds(held));
	REQUIRE(b.rack().laneHolds(snh));
	CHECK(b.lane().fieldAt(held, 0) == 0.5f);
	// THE ROUTE INTO THE CHAIN, by the lane device's id.
	CHECK(b.chain().routeAmount(backplane::Source::laneOutput(held, 0), backplane::Destination::control(gain, 0)) == 0.25f);
	// THE SAME BYTES BACK, before anything has run: the captured hold (its own extra-state key) is in them too.
	CHECK(b.save() == saved);
	b.settle();
	(void)b.runConstant(1.0f);
	CHECK(b.chainValue(gain) == doctest::Approx(3.0f).epsilon(1e-6));
	// AND THE CAPTURED VALUE IS REALLY IN WHAT WAS SAVED: the S&H's own extra-state key is on its row in the lane's record (the bytes above carry it),
	// so equal bytes are not two empty holds agreeing.
	const rack::RackPatch lanePatch = a.lane().patch();
	bool found = false;
	for (const rack::RackPatch::Device& d : lanePatch.device) {
		if (d.instanceId == snh) {
			for (const rack::RackPatch::Value& v : d.extra) {
				found = found || v.key == "snh_hold";
			}
		}
	}
	CHECK(found);
}

TEST_CASE("lane: an older body (no lane) loads into a rack holding a lane and leaves it empty; an old rack's chains load unchanged") {
	Rig old;
	const DeviceInstanceId gain = old.seatChain(kGain, 2.0f);
	const std::vector<uint8_t> v3 = old.save();
	REQUIRE(v3[4] == static_cast<uint8_t>(pr::kBodyVersion));
	Rig b;
	(void)b.seatLane(kHeld, 0.5f); // b has a lane device
	REQUIRE(b.rack().laneHoldsDevices());
	REQUIRE(b.load(v3));
	CHECK_FALSE(b.rack().laneHoldsDevices());       // the older body replaced it with nothing
	CHECK(b.chain().descriptorOf(gain) != nullptr); // and its chain came as it was
	CHECK(b.save() == v3);
}

//------------------------------------------------------------------------------------------------//
// DONE IS DECIDED BY THE OUTPUT                                                                    //
//------------------------------------------------------------------------------------------------//

TEST_CASE("lane: a free-running lane modulator never keeps a silent rack awake, and routed into a sounding chain it does not make it sleep") {
	Rig rig;
	const DeviceInstanceId gain = rig.seatChain(kGain, 1.0f);
	const DeviceInstanceId held = rig.seatLane(kHeld, 1.0f);
	rig.chain().setRouteAmount(backplane::Source::laneOutput(held, 0), backplane::Destination::control(gain, 0), 0.25f);
	// SILENT INPUT: the output is exactly zero whatever the lane does, and the rack holds no tail — the output decides.
	for (int b = 0; b < 8; ++b) {
		const std::vector<float> out = rig.runConstant(0.0f);
		for (const float v : out) {
			REQUIRE(v == 0.0f);
		}
	}
	CHECK_FALSE(pr::kAudioOps.holdsTail(rig.mem));
	// A SOUNDING INPUT through the modulated chain sounds (the rack is not asleep to it), by value.
	const std::vector<float> loud = rig.runConstant(1.0f);
	CHECK(loud.back() == doctest::Approx(1.0f + 0.25f * 1.0f * spanOf(kGain, 0)).epsilon(1e-5));
	// A LANE WITH NOTHING ROUTED changes nothing about a silent block either, and holds no tail.
	Rig idle;
	(void)idle.seatChain(kGain, 1.0f);
	(void)idle.seatLane(kHeld, 1.0f);
	for (int b = 0; b < 8; ++b) {
		const std::vector<float> out = idle.runConstant(0.0f);
		for (const float v : out) {
			REQUIRE(v == 0.0f);
		}
	}
	CHECK_FALSE(pr::kAudioOps.holdsTail(idle.mem));
}

TEST_CASE("lane: a rack that never built a lane has none — no engine, no pointer, an unchanged sound") {
	Rig rig;
	(void)rig.seatChain(kGain, 3.0f);
	rig.settle();
	CHECK(rig.rack().lane() == nullptr);
	const std::vector<float> out = rig.runConstant(1.0f);
	CHECK(out.back() == doctest::Approx(3.0f).epsilon(1e-6));
	CHECK(rig.rack().lane() == nullptr); // running it built nothing
}
