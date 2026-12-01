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
#include "fx/filter/filter_types.h"
#include "mod/arp/arp_types.h"
#include "mod/dahdsr/dahdsr_types.h"
#include "mod/arp/pattern_types.h"
#include "mod/lfo/lfo_types.h"
#include "mod/macros8/macros8_types.h"
#include "mod/samplehold/samplehold_types.h"
#include "plugin/editor_lanes.h"
#include "plugin/gui_bridge.h"
#include "plugin/synth.h"
#include "mod/macros8/macros8_types.h"
#include "rack/chain_record.h"
#include "rack/parallel_rack.h"
#include "rack/fragment.h"
#include "rack/rack_device.h"
#include "composite/composite_types.h"
#include "rack/rack_axes.h"
#include "rack/rack_bridge.h"
#include "rack/rack_engine.h"
#include "rack/rack_state.h"

#include <array>
#include <cmath>
#include <cstring>
#include <cstdint>
#include <algorithm>
#include <string>
#include <tuple>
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


//------------------------------------------------------------------------------------------------//
// NOTE PROBES                                                                                      //
//------------------------------------------------------------------------------------------------//

/// EVERYTHING A CHAIN DEVICE WAS HANDED, in order — a test-only ledger (one thread; cleared per case).
std::vector<device::NoteEvent> g_heard;

/// A LISTENER: copies its input to its output and writes down what it was handed. Seated in a chain, it is what "the chain receives" means.
constexpr device::NoteOps kListenOps {
	.stateBytes = 1,
	.stateAlign = 1,
	.construct = [](void*) {},
	.destruct = [](void*) {},
	.prepare = [](void*, double) {},
	.setFields = [](void*, const float*, size_t) {},
	.processNotes =
	    [](void*, const device::NoteEvent* in, size_t n, device::NoteEvent* out, size_t cap, size_t* made) {
		    const size_t k = std::min(n, cap);
		    for (size_t i = 0; i < k; ++i) {
			    out[i] = in[i];
			    g_heard.push_back(in[i]);
		    }
		    *made = k;
	    },
};
const device::Descriptor kListener {
	.traits = { .tag = "lnL", .name = "Lane Listener", .hasCard = false, .hasExpanded = false, .perVoiceControl = -1 },
	.params = {},
	.outputs = {},
	.notes = &kListenOps,
};

/// A DOUBLER: every on and off also leaves an octave above (key + 12), at the same offset. A note the player never played.
constexpr device::NoteOps kDoubleOps {
	.stateBytes = 1,
	.stateAlign = 1,
	.construct = [](void*) {},
	.destruct = [](void*) {},
	.prepare = [](void*, double) {},
	.setFields = [](void*, const float*, size_t) {},
	.processNotes =
	    [](void*, const device::NoteEvent* in, size_t n, device::NoteEvent* out, size_t cap, size_t* made) {
		    size_t k = 0;
		    for (size_t i = 0; i < n && k + 2 <= cap; ++i) {
			    out[k++] = in[i];
			    if (in[i].kind == device::NoteEvent::Kind::On || in[i].kind == device::NoteEvent::Kind::Off) {
				    device::NoteEvent up = in[i];
				    up.key = static_cast<int16_t>(in[i].key + 12);
				    out[k++] = up;
			    }
		    }
		    *made = k;
	    },
};
const device::Descriptor kDoubler {
	.traits = { .tag = "lnD", .name = "Lane Doubler", .hasCard = false, .hasExpanded = false, .perVoiceControl = -1 },
	.params = {},
	.outputs = {},
	.notes = &kDoubleOps,
};

/// A PULSE: on its own clock (no note arrives), an on of key 80 at offset 5 on one call and its off at offset 5 on the next — a self-clocked
/// device whose note is sounding half the time.
struct Pulse {
	bool sounding = false;
};
constexpr device::NoteOps kPulseOps {
	.stateBytes = sizeof(Pulse),
	.stateAlign = alignof(Pulse),
	.construct = [](void* s) { new (s) Pulse {}; },
	.destruct = [](void* s) { static_cast<Pulse*>(s)->~Pulse(); },
	.prepare = [](void*, double) {},
	.setFields = [](void*, const float*, size_t) {},
	.processNotes =
	    [](void*, const device::NoteEvent* in, size_t n, device::NoteEvent* out, size_t cap, size_t* made) {
		    const size_t k = std::min(n, cap);
		    for (size_t i = 0; i < k; ++i) {
			    out[i] = in[i];
		    }
		    *made = k;
	    },
	.emitNotes =
	    [](void* s, const device::TransportClock&, uint64_t, device::NoteEvent* out, size_t cap, uint32_t* next) -> size_t {
		    Pulse& p = *static_cast<Pulse*>(s);
		    *next = 64;
		    if (cap == 0) {
			    return 0;
		    }
		    device::NoteEvent e {};
		    e.kind = p.sounding ? device::NoteEvent::Kind::Off : device::NoteEvent::Kind::On;
		    e.timeSamples = 5;
		    e.key = 80;
		    e.noteId = 4242;
		    e.velocity = p.sounding ? 0.0 : 1.0;
		    p.sounding = !p.sounding;
		    out[0] = e;
		    return 1;
	    },
};
const device::Descriptor kPulse {
	.traits = { .tag = "lnP", .name = "Lane Pulse", .hasCard = false, .hasExpanded = false, .perVoiceControl = -1 },
	.params = {},
	.outputs = {},
	.notes = &kPulseOps,
};

/// A POLY DEVICE WITH A MODULATABLE GAIN — control 0 is its Poly switch (modulatable, so its per-voice instances stand at once), control 1 the gain.
/// It makes no sound; what a case reads is the gain each voice RESOLVED.
constexpr std::array<device::ParamDesc, 2> kPolyGainParams { {
	{ "poly", "Poly", 0.0, 1.0, 1.0, true, device::Unit::Number, {}, true },
	{ "gain", "Gain", 0.0, 8.0, 1.0, false, device::Unit::Number, {}, true },
} };
constexpr device::AudioOps kPolyGainOps {
	.stateBytes = sizeof(Gain),
	.stateAlign = alignof(Gain),
	.construct = [](void* s) { new (s) Gain {}; },
	.destruct = [](void* s) { static_cast<Gain*>(s)->~Gain(); },
	.prepare = [](void*, double, int) {},
	.reset = [](void*) {},
	.setSlot = nullptr,
	.setFields = [](void* s, const float* f, size_t n) { static_cast<Gain*>(s)->gain = n > 1 ? f[1] : 1.0f; },
	.processStereo = [](void*, float*, float*, int) {},
};
const device::Descriptor kPolyGain {
	.traits = { .tag = "lnPG", .name = "Lane Poly Gain", .hasCard = false, .hasExpanded = false, .perVoiceControl = 0 },
	.params = kPolyGainParams,
	.outputs = {},
	.audio = &kPolyGainOps,
};

const device::Descriptor* findProbe(void*, const char* tag) {
	for (const device::Descriptor* d : { &kGain, &kHeld, &kListener, &kDoubler, &kPulse, &kPolyGain }) {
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
	bool holdersOn = true; ///< what the host says when its holders are asked whether they are switched on
};
bool fakeHoldersEnabled(const void* host, DeviceInstanceId) { return static_cast<const FakeHost*>(host)->holdersOn; }
const float* fakeCell(const void* host, backplane::Source s) {
	auto* h = static_cast<const FakeHost*>(host);
	return s.device == kNoInstance && s.index < h->cell.size() ? &h->cell[s.index] : nullptr;
}
bool fakeUpstream(const void*, DeviceInstanceId, backplane::Source) { return true; }

struct Rig {
	void* mem = nullptr;
	std::array<float, static_cast<size_t>(pr::Param::kCount)> fields {};
	FakeHost host;

	/// `keepPreload`: leave the bound Macros 8 a fresh rack's lane starts with. Every case but the ones about it wants the lane EMPTY, as before the macros moved in.
	explicit Rig(bool withHost = false, bool keepPreload = false) {
		mem = ::operator new(pr::kAudioOps.stateBytes, std::align_val_t { pr::kAudioOps.stateAlign });
		pr::kAudioOps.construct(mem);
		pr::kContainerOps.adopt(mem, kProbes);
		pr::kAudioOps.prepare(mem, kRate, 4096);
		for (size_t i = 0; i < fields.size(); ++i) {
			fields[i] = static_cast<float>(pr::kParamDescs[i].def);
		}
		if (!keepPreload && rack().lane() != nullptr) {
			REQUIRE(rack().lane()->applyState(nullptr, 0));
			rack().lane()->bridge()->drain();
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

TEST_CASE("lane: a lane device removed with nothing added in its place leaves the chain reading the base, not the dead device's last value, and a device added later is routable") {
	Rig rig;
	const DeviceInstanceId gain = rig.seatChain(kGain, 2.0f);
	const DeviceInstanceId first = rig.seatLane(kHeld, 0.5f);
	const DeviceInstanceId keep = rig.seatLane(kHeld, 0.25f); // a second device stays, so the lane's engine is not emptied
	rig.chain().setRouteAmount(backplane::Source::laneOutput(first, 0), backplane::Destination::control(gain, 0), 0.25f);
	rig.settle();
	(void)rig.runConstant(1.0f);
	REQUIRE(rig.chainValue(gain) == doctest::Approx(3.0f).epsilon(1e-6));
	// THE DEVICE GOES AND NOTHING ELSE CHANGES IN THE CHAIN: the route it fed still stands in the chain's table, and must read nothing now.
	const uint64_t before = rig.rack().chainAt(0)->engine().inputRebuildsForTest();
	rig.lane().removeDevice(first);
	rig.settle();
	(void)rig.runConstant(1.0f);
	CHECK(rig.chainValue(gain) == doctest::Approx(2.0f).epsilon(1e-6));
	// AND THE CHAIN RE-RESOLVED WHAT IT READS: the cell pointer it held into the lane died with the device, so its plan was rebuilt (this is what the
	// readers' re-hand on a structure change buys, and nothing else in this chain moved).
	CHECK(rig.rack().chainAt(0)->engine().inputRebuildsForTest() > before);
	// A SECOND DEVICE ADDED AFTER THE CHAIN RESOLVED is routable, and the first one's route is still nothing.
	const DeviceInstanceId third = rig.seatLane(kHeld, 1.0f);
	rig.chain().setRouteAmount(backplane::Source::laneOutput(third, 0), backplane::Destination::control(gain, 0), 0.125f);
	rig.settle();
	(void)rig.runConstant(1.0f);
	CHECK(rig.chainValue(gain) == doctest::Approx(2.0f + 0.125f * 1.0f * spanOf(kGain, 0)).epsilon(1e-6));
	(void)keep;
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

namespace {
/// THE LANE'S BYTE LENGTH in a version-5 body: the u32 after magic (4), version (2) and chain count (4).
uint32_t laneBytesOf(const std::vector<uint8_t>& body) {
	uint32_t n = 0;
	std::memcpy(&n, body.data() + 10, sizeof(n));
	return n;
}
} // namespace

TEST_CASE("lane: a rack saves version 5 with a lane document of length 0 while its lane is empty, and the document's bytes once it holds a device") {
	Rig plain;
	(void)plain.seatChain(kGain, 2.0f);
	const std::vector<uint8_t> bytes = plain.save();
	REQUIRE(bytes.size() > 14);
	CHECK(bytes[4] == static_cast<uint8_t>(pr::kBodyVersionMacros)); // the u16 version after the magic
	CHECK(bytes[5] == 0);
	CHECK(laneBytesOf(bytes) == 0);
	// A BUILT BUT EMPTY LANE WRITES NOTHING EITHER.
	(void)plain.lane();
	CHECK(plain.save() == bytes);
	Rig held;
	(void)held.seatChain(kGain, 2.0f);
	(void)held.seatLane(kHeld, 0.5f);
	const std::vector<uint8_t> withLane = held.save();
	CHECK(withLane[4] == static_cast<uint8_t>(pr::kBodyVersionMacros));
	CHECK(laneBytesOf(withLane) > 0);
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
	REQUIRE(saved[4] == static_cast<uint8_t>(pr::kBodyVersionMacros));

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

TEST_CASE("lane: a version-3 body (no lane, built-in macros) loads into a rack holding a lane device, replacing it with the one bound Macros 8; its chains load unchanged") {
	Rig old;
	const DeviceInstanceId gain = old.seatChain(kGain, 2.0f);
	std::vector<uint8_t> v3 = old.save(); // today's bytes, rewritten as the format before the lane: version 3, no lane document
	v3[4] = static_cast<uint8_t>(pr::kBodyVersion);
	v3.erase(v3.begin() + 10, v3.begin() + 14);
	Rig b;
	(void)b.seatLane(kHeld, 0.5f); // b has a lane device
	REQUIRE(b.rack().laneHoldsDevices());
	REQUIRE(b.load(v3));
	REQUIRE(b.rack().laneHoldsDevices());
	CHECK(b.lane().chainLength() == 1);             // the lane's own device went; the migrated Macros 8 is all it holds
	CHECK(device::sameTag(b.lane().descriptorOf(b.lane().deviceAtPosition(0))->traits.tag, mod::macros8::kTraits.tag));
	CHECK(b.chain().descriptorOf(gain) != nullptr); // and its chain came as it was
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

TEST_CASE("lane: a fresh rack's lane holds exactly one Macros 8, bound, and the rack sounds as it did without it") {
	Rig rig(false, true);
	(void)rig.seatChain(kGain, 3.0f);
	rig.settle();
	REQUIRE(rig.rack().lane() != nullptr);
	REQUIRE(rig.lane().chainLength() == 1);
	const DeviceInstanceId macros = rig.lane().deviceAtPosition(0);
	CHECK(device::sameTag(rig.lane().descriptorOf(macros)->traits.tag, mod::macros8::kTraits.tag));
	CHECK(rig.lane().fieldAt(macros, mod::macros8::kBoundField) == 1.0f);
	const std::vector<float> out = rig.runConstant(1.0f);
	CHECK(out.back() == doctest::Approx(3.0f).epsilon(1e-6));
}

//------------------------------------------------------------------------------------------------//
// THE LANE'S NOTES                                                                                 //
//------------------------------------------------------------------------------------------------//

namespace {

device::NoteEvent noteOn(int key, uint32_t at, int32_t id = 1) {
	device::NoteEvent e {};
	e.kind = device::NoteEvent::Kind::On;
	e.key = static_cast<int16_t>(key);
	e.timeSamples = at;
	e.noteId = id;
	e.velocity = 0.8;
	return e;
}
device::NoteEvent noteOff(int key, uint32_t at, int32_t id = 1) {
	device::NoteEvent e = noteOn(key, at, id);
	e.kind = device::NoteEvent::Kind::Off;
	e.velocity = 0.0;
	return e;
}

/// THE RACK'S NOTE ROAD, as its host calls it: notes in, the rack's output notes back.
std::vector<device::NoteEvent> notesThrough(Rig& rig, const std::vector<device::NoteEvent>& in) {
	std::vector<device::NoteEvent> out(256);
	const size_t n = rig.rack().processNotes(in.data(), in.size(), out.data(), out.size());
	out.resize(n);
	return out;
}
/// THE SAME FOR THE BLOCK'S OWN EMISSIONS (self-clocked devices), as the host asks them at a chunk's start.
std::vector<device::NoteEvent> emitted(Rig& rig, uint64_t sampleNow) {
	std::vector<device::NoteEvent> out(256);
	uint32_t until = 0;
	const size_t n = rig.rack().emitNotes(device::TransportClock {}, sampleNow, out.data(), out.size(), &until);
	out.resize(n);
	return out;
}
size_t countOf(const std::vector<device::NoteEvent>& v, device::NoteEvent::Kind kind, int key) {
	size_t n = 0;
	for (const device::NoteEvent& e : v) {
		n += e.kind == kind && e.key == key ? 1 : 0;
	}
	return n;
}
bool sameEvent(const device::NoteEvent& a, const device::NoteEvent& b) {
	return a.kind == b.kind && a.timeSamples == b.timeSamples && a.noteId == b.noteId && a.key == b.key && a.velocity == b.velocity
	       && a.port == b.port && a.channel == b.channel;
}

/// A KEYED RACK: one chain holding a listener, answering `key`; Keyed routing, mix fully wet (so only what a chain makes leaves).
void keyedRack(Rig& rig, int key) {
	rig.set(pr::Param::Mode, static_cast<float>(pr::Mode::Keyed));
	rig.set(pr::Param::Mix, 1.0f);
	(void)rig.seatChain(kListener, 0.0f);
	rig.rack().setChainKey(0, key);
	rig.settle();
}

} // namespace

TEST_CASE("lane notes: a lane note device transforms the notes BEFORE the key routing — a chain keyed to a note the player never played hears it, at the played note's sample") {
	g_heard.clear();
	Rig rig;
	keyedRack(rig, 72);
	(void)rig.seatLane(kDoubler, 0.0f);
	rig.settle();
	REQUIRE(rig.rack().laneHoldsDevices());
	g_heard.clear();
	(void)notesThrough(rig, { noteOn(60, 37) });
	// THE CHAIN KEYED TO 72 WAS HANDED THE LANE'S 72 (the doubler's octave) AT OFFSET 37, and nothing else: 60 is not its key.
	REQUIRE(g_heard.size() == 1);
	CHECK(g_heard[0].kind == device::NoteEvent::Kind::On);
	CHECK(g_heard[0].key == 72);
	CHECK(g_heard[0].timeSamples == 37u);
	CHECK(g_heard[0].velocity == 0.8);
	// THE OFF FOLLOWS THE SAME ROAD: the chain held 72, so the lane's off of 72 reaches it.
	g_heard.clear();
	(void)notesThrough(rig, { noteOff(60, 100) });
	REQUIRE(g_heard.size() == 1);
	CHECK(g_heard[0].kind == device::NoteEvent::Kind::Off);
	CHECK(g_heard[0].key == 72);
	CHECK(g_heard[0].timeSamples == 100u);
}

TEST_CASE("lane notes: an empty lane is the identity — a built-but-empty lane, and no lane at all, hand the same notes to the bit") {
	std::vector<std::vector<device::NoteEvent>> runs;
	std::vector<std::vector<device::NoteEvent>> heard;
	for (const bool builtEmpty : { false, true }) {
		g_heard.clear();
		Rig rig;
		keyedRack(rig, 60);
		if (builtEmpty) {
			(void)rig.lane(); // built, holding nothing
		}
		rig.settle();
		g_heard.clear();
		const std::vector<device::NoteEvent> in { noteOn(60, 3, 7), noteOn(64, 9, 8), noteOff(60, 200, 7), noteOff(64, 201, 8) };
		runs.push_back(notesThrough(rig, in));
		heard.push_back(g_heard);
	}
	REQUIRE(runs[0].size() == runs[1].size());
	for (size_t i = 0; i < runs[0].size(); ++i) {
		CHECK(sameEvent(runs[0][i], runs[1][i]));
	}
	REQUIRE(heard[0].size() == heard[1].size());
	CHECK(heard[0].size() >= 2); // not vacuous: the chain heard its key
	for (size_t i = 0; i < heard[0].size(); ++i) {
		CHECK(sameEvent(heard[0][i], heard[1][i]));
	}
}

TEST_CASE("lane notes: a lane's self-clocked device's notes enter the key routing too, at their own sample, and a chain keyed to them hears them") {
	g_heard.clear();
	Rig rig;
	keyedRack(rig, 80);
	(void)rig.seatLane(kPulse, 0.0f);
	rig.settle();
	g_heard.clear();
	// THE FIRST EMIT: an on of key 80 at offset 5 (no note arrived); the chain keyed to 80 is handed it.
	const std::vector<device::NoteEvent> first = emitted(rig, 0);
	CHECK(countOf(first, device::NoteEvent::Kind::On, 80) >= 1);
	bool at5 = false;
	for (const device::NoteEvent& e : first) {
		at5 = at5 || (e.kind == device::NoteEvent::Kind::On && e.key == 80 && e.timeSamples == 5u);
	}
	CHECK(at5);
	REQUIRE(g_heard.size() >= 1);
	CHECK(g_heard[0].key == 80);
	CHECK(g_heard[0].timeSamples == 5u);
}

TEST_CASE("lane notes: nothing hangs — removing the lane's note device ends the notes it started, on and off for every on") {
	g_heard.clear();
	Rig rig;
	keyedRack(rig, 60);
	const DeviceInstanceId doubler = rig.seatLane(kDoubler, 0.0f);
	rig.settle();
	std::vector<device::NoteEvent> all = notesThrough(rig, { noteOn(60, 0) });
	// WHAT LEFT THE RACK IS BALANCED AGAINST WHAT ENTERED: the doubler made two (60 and 72); one off for each is owed.
	const size_t onsBefore = countOf(all, device::NoteEvent::Kind::On, 60) + countOf(all, device::NoteEvent::Kind::On, 72);
	CHECK(onsBefore >= 1);
	// THE DEVICE GOES; the drain adopts the removal at the next block; the next note call ends what it started.
	rig.lane().removeDevice(doubler);
	rig.settle();
	const std::vector<device::NoteEvent> after = notesThrough(rig, {});
	all.insert(all.end(), after.begin(), after.end());
	for (const int key : { 60, 72 }) {
		CAPTURE(key);
		CHECK(countOf(all, device::NoteEvent::Kind::On, key) == countOf(all, device::NoteEvent::Kind::Off, key)); // every on has its off
	}
}

TEST_CASE("lane notes: a bypassed rack and a reset (the transport stopping) end the lane's notes, and a bypassed rack passes the notes untouched") {
	for (const bool bypass : { true, false }) {
		CAPTURE(bypass);
		g_heard.clear();
		Rig rig;
		keyedRack(rig, 60);
		(void)rig.seatLane(kDoubler, 0.0f);
		rig.settle();
		std::vector<device::NoteEvent> all = notesThrough(rig, { noteOn(60, 0) });
		REQUIRE(countOf(all, device::NoteEvent::Kind::On, 72) + countOf(all, device::NoteEvent::Kind::On, 60) >= 1);
		if (bypass) {
			rig.set(pr::Param::Enabled, 0.0f);
			rig.settle();
		}
		else {
			rig.rack().reset();
		}
		const std::vector<device::NoteEvent> after = notesThrough(rig, {});
		all.insert(all.end(), after.begin(), after.end());
		for (const int key : { 60, 72 }) {
			CAPTURE(key);
			CHECK(countOf(all, device::NoteEvent::Kind::On, key) == countOf(all, device::NoteEvent::Kind::Off, key));
		}
		if (bypass) {
			// BYPASSED, THE LANE IS NOT CONSULTED: a new note comes out as it went in (no octave).
			const std::vector<device::NoteEvent> raw = notesThrough(rig, { noteOn(64, 11, 3) });
			CHECK(countOf(raw, device::NoteEvent::Kind::On, 76) == 0);
			CHECK(countOf(raw, device::NoteEvent::Kind::On, 64) >= 1);
		}
	}
}

//------------------------------------------------------------------------------------------------//
// THE CHAIN'S LANE                                                                                 //
//------------------------------------------------------------------------------------------------//

namespace {

/// A CHAIN DEVICE STANDING ALONE, as a host builds one: constructed, adopted, prepared, run through its audio ops.
struct ChainRig {
	void* mem = nullptr;
	std::array<float, static_cast<size_t>(composite::Param::kCount)> fields {};

	ChainRig() {
		const device::AudioOps& ops = rack::kDeviceAudioOps;
		mem = ::operator new(ops.stateBytes, std::align_val_t { ops.stateAlign });
		ops.construct(mem);
		rack::kDeviceContainerOps.adopt(mem, kProbes);
		ops.prepare(mem, kRate, 4096);
		for (size_t i = 0; i < fields.size(); ++i) {
			fields[i] = static_cast<float>(composite::kParamDescs[i].def);
		}
		if (rack::InnerChain* preloaded = rack::chainLaneOf(mem); preloaded != nullptr) { // the bound Macros 8 a fresh Chain starts with: these cases want the lane empty
			REQUIRE(preloaded->applyState(nullptr, 0));
			preloaded->bridge()->drain();
		}
	}
	~ChainRig() {
		rack::kDeviceAudioOps.destruct(mem);
		::operator delete(mem, std::align_val_t { rack::kDeviceAudioOps.stateAlign });
	}
	ChainRig(const ChainRig&) = delete;
	ChainRig& operator=(const ChainRig&) = delete;

	rack::RackBridge& chain() { return *rack::bridgeOf(mem); }
	rack::RackBridge& lane() { return *rack::ensureChainLane(mem)->bridge(); }
	std::vector<float> runConstant(float v) {
		std::vector<float> l(kBlock, v);
		std::vector<float> r(kBlock, v);
		rack::kDeviceAudioOps.setFields(mem, fields.data(), fields.size());
		rack::kDeviceAudioOps.processStereo(mem, l.data(), r.data(), kBlock);
		return l;
	}
	void settle(int blocks = 8) {
		for (int b = 0; b < blocks; ++b) {
			(void)runConstant(0.0f);
		}
	}
	std::vector<uint8_t> save() const {
		std::vector<uint8_t> body;
		const device::ByteSink sink { &body, [](void* ctx, const uint8_t* data, size_t bytes) {
			                             auto* out = static_cast<std::vector<uint8_t>*>(ctx);
			                             out->insert(out->end(), data, data + bytes);
		                             } };
		REQUIRE(rack::kDeviceContainerOps.saveState(mem, sink));
		return body;
	}
	bool load(const std::vector<uint8_t>& body) { return rack::kDeviceContainerOps.loadState(mem, body.data(), body.size()); }
};

bool hasText(const std::vector<uint8_t>& bytes, const char* needle) {
	return std::string(bytes.begin(), bytes.end()).find(needle) != std::string::npos;
}

} // namespace

TEST_CASE("chain lane: a lane modulator moves a device's control inside the chain, by value in the sound, and a chain with none is untouched") {
	ChainRig rig;
	const DeviceInstanceId gain = rig.chain().addDevice(kGain.traits.tag);
	REQUIRE(gain != kNoInstance);
	rig.chain().setField(gain, 0, 2.0f);
	rig.settle();
	// AN EMPTY LANE: the chain is its device (gain 2).
	CHECK(rig.runConstant(1.0f).back() == doctest::Approx(2.0f).epsilon(1e-6));
	CHECK(rack::chainLaneOf(rig.mem)->bridge()->chainLength() == 0);
	// THE LANE: a held 0.5 into the gain at amount 0.25 — 2 + 0.25 · 0.5 · span(8) = 3, restated from the declaration.
	const DeviceInstanceId held = rig.lane().addDevice(kHeld.traits.tag);
	REQUIRE(held != kNoInstance);
	rig.lane().setField(held, 0, 0.5f);
	const backplane::Source out = backplane::Source::laneOutput(held, 0);
	REQUIRE(rig.chain().mayRoute(out, backplane::Destination::control(gain, 0)));
	rig.chain().setRouteAmount(out, backplane::Destination::control(gain, 0), 0.25f);
	rig.settle();
	CHECK(rig.runConstant(1.0f).back() == doctest::Approx(2.0f + 0.25f * 0.5f * spanOf(kGain, 0)).epsilon(1e-5));
	// THE LANE'S VALUE MOVES AND THE SOUND FOLLOWS: −0.5 gives 2 − 1.
	rig.lane().setField(held, 0, -0.5f);
	rig.settle();
	CHECK(rig.runConstant(1.0f).back() == doctest::Approx(1.0f).epsilon(1e-5));
	// A CHAIN'S DEVICE CANNOT MODULATE THE LANE (the lane's table does not know it).
	CHECK_FALSE(rig.lane().mayRoute(backplane::Source::output(gain, 0), backplane::Destination::control(held, 0)));
}

TEST_CASE("chain lane: the lane rides the chain's document only while it holds a device, round-trips with its routes, and an older document empties it") {
	ChainRig a;
	const DeviceInstanceId gain = a.chain().addDevice(kGain.traits.tag);
	a.chain().setField(gain, 0, 2.0f);
	const std::vector<uint8_t> plain = a.save();
	CHECK_FALSE(hasText(plain, "\"lane\""));        // a chain with none writes the document it always did
	(void)a.lane();
	CHECK(a.save() == plain);                       // built but empty: the same
	const DeviceInstanceId held = a.lane().addDevice(kHeld.traits.tag);
	a.lane().setField(held, 0, 0.5f);
	a.chain().setRouteAmount(backplane::Source::laneOutput(held, 0), backplane::Destination::control(gain, 0), 0.25f);
	const std::vector<uint8_t> saved = a.save();
	CHECK(hasText(saved, "\"lane\""));
	CHECK(saved.size() > plain.size());

	ChainRig b;
	REQUIRE(b.load(saved));
	REQUIRE(rack::chainLaneOf(b.mem) != nullptr);
	CHECK(b.lane().fieldAt(held, 0) == 0.5f);
	CHECK(b.chain().routeAmount(backplane::Source::laneOutput(held, 0), backplane::Destination::control(gain, 0)) == 0.25f);
	CHECK(b.save() == saved);
	b.settle();
	CHECK(b.runConstant(1.0f).back() == doctest::Approx(3.0f).epsilon(1e-5));

	// AN OLDER DOCUMENT (no lane member) loaded into a chain holding a lane device empties the lane, and its device is as the document said.
	ChainRig c;
	(void)c.lane().addDevice(kHeld.traits.tag);
	REQUIRE(c.lane().chainLength() == 1);
	REQUIRE(c.load(plain));
	CHECK(c.lane().chainLength() == 0);
	CHECK(c.chain().descriptorOf(gain) != nullptr);
}

//------------------------------------------------------------------------------------------------//
// WHAT A DEVICE HEARS: THE LANE'S STAIR AGAINST THE CHAIN'S OWN                                     //
//------------------------------------------------------------------------------------------------//

namespace {

/// THE RUNS OF EQUAL SAMPLES in a stretch of output: the lengths of the plateaus a stair leaves, and the largest jump between two of them.
struct Stair {
	std::vector<size_t> plateaus;
	float biggestJump = 0.0f;
};
Stair stairOf(const std::vector<float>& x, size_t from) {
	Stair out;
	size_t run = 1;
	for (size_t i = from + 1; i < x.size(); ++i) {
		if (x[i] == x[i - 1]) {
			++run;
		}
		else {
			out.plateaus.push_back(run);
			run = 1;
			out.biggestJump = std::max(out.biggestJump, std::fabs(x[i] - x[i - 1]));
		}
	}
	return out;
}
size_t medianOf(std::vector<size_t> v) {
	if (v.empty()) {
		return 0;
	}
	std::sort(v.begin(), v.end());
	return v[v.size() / 2];
}

/// THE LFO RUNNING WITHOUT A KEY, FAST ENOUGH TO SHOW A STAIR: Free mode, 8 Hz.
template <class Chain>
void freeRun(Chain& c, DeviceInstanceId lfo) {
	c.setField(lfo, static_cast<size_t>(mod::lfo::Param::Mode), 3.0f);
	c.setField(lfo, static_cast<size_t>(mod::lfo::Param::TimeScale), 3.0f);
}

/// A CONSTANT INPUT THROUGH A GAIN WHOSE CONTROL AN LFO MOVES, rendered in blocks of `block` frames: the output IS the control, sample by sample.
/// `inLane`: the LFO stands in the rack's lane; else it stands first in the chain beside the gain.
std::vector<float> renderLfoOnGain(size_t block, bool inLane, int blocks) {
	Rig rig;
	const DeviceInstanceId gain = rig.seatChain(kGain, 1.0f);
	if (inLane) {
		const DeviceInstanceId lfo = rig.lane().addDevice(mod::lfo::kTraits.tag);
		freeRun(rig.lane(), lfo);
		rig.chain().setRouteAmount(backplane::Source::laneOutput(lfo, 0), backplane::Destination::control(gain, 0), 0.1f);
		rig.lane().drain(); // seated now, as the chain's own device is at its first block: both LFOs start together
	}
	else {
		const DeviceInstanceId lfo = rig.chain().addDeviceBefore(gain, mod::lfo::kTraits.tag);
		freeRun(rig.chain(), lfo);
		rig.chain().setRouteAmount(backplane::Source::output(lfo, 0), backplane::Destination::control(gain, 0), 0.1f);
	}
	rig.settle();
	std::vector<float> all;
	for (int b = 0; b < blocks; ++b) {
		const std::vector<float> out = rig.run(std::vector<float>(block, 1.0f));
		all.insert(all.end(), out.begin(), out.end());
	}
	return all;
}

} // namespace

TEST_CASE("lane tick: a chain device moved by a lane LFO is moved EXACTLY as by the same LFO inside the chain, sample for sample, at 256 and 1024 frames — in a Rack and in a Chain") {
	for (const size_t block : { size_t { 256 }, size_t { 1024 } }) {
		CAPTURE(block);
		// THE RACK.
		const std::vector<float> inLane = renderLfoOnGain(block, true, 40);
		const std::vector<float> inChain = renderLfoOnGain(block, false, 40);
		REQUIRE(inLane.size() == inChain.size());
		const Stair st = stairOf(inChain, 4 * block);
		REQUIRE(st.plateaus.size() > 8);
		CHECK(medianOf(st.plateaus) <= 64); // the in-chain LFO moves every control tick, and so now does the lane's
		float worst = 0.0f;
		for (size_t i = 0; i < inLane.size(); ++i) {
			worst = std::max(worst, std::fabs(inLane[i] - inChain[i]));
		}
		CHECK(worst < 1e-6f);
		// THE CHAIN DEVICE.
		const auto chainRender = [&](bool inLaneNow) {
			ChainRig rig;
			const DeviceInstanceId gain = rig.chain().addDevice(kGain.traits.tag);
			rig.chain().setField(gain, 0, 1.0f);
			if (inLaneNow) {
				const DeviceInstanceId lfo = rig.lane().addDevice(mod::lfo::kTraits.tag);
				freeRun(rig.lane(), lfo);
				rig.chain().setRouteAmount(backplane::Source::laneOutput(lfo, 0), backplane::Destination::control(gain, 0), 0.1f);
				rig.lane().drain();
			}
			else {
				const DeviceInstanceId lfo = rig.chain().addDeviceBefore(gain, mod::lfo::kTraits.tag);
				freeRun(rig.chain(), lfo);
				rig.chain().setRouteAmount(backplane::Source::output(lfo, 0), backplane::Destination::control(gain, 0), 0.1f);
			}
			rig.settle();
			std::vector<float> all;
			for (int b = 0; b < 40; ++b) {
				std::vector<float> l(block, 1.0f), r(block, 1.0f);
				rack::kDeviceAudioOps.setFields(rig.mem, rig.fields.data(), rig.fields.size());
				rack::kDeviceAudioOps.processStereo(rig.mem, l.data(), r.data(), static_cast<int>(block));
				all.insert(all.end(), l.begin(), l.end());
			}
			return all;
		};
		const std::vector<float> cLane = chainRender(true);
		const std::vector<float> cIn = chainRender(false);
		REQUIRE(cLane.size() == cIn.size());
		float cWorst = 0.0f;
		for (size_t i = 0; i < cLane.size(); ++i) {
			cWorst = std::max(cWorst, std::fabs(cLane[i] - cIn[i]));
		}
		CHECK(cWorst < 1e-6f);
		CHECK(medianOf(stairOf(cLane, 4 * block).plateaus) <= 64);
		MESSAGE("block " << block << ": rack worst difference " << worst << ", chain " << cWorst);
	}
}

//------------------------------------------------------------------------------------------------//
// A CHAIN IN THE SYNTH'S FX LANE: THE VOICES PASS THROUGH, THE LANE STAYS MONO                      //
//------------------------------------------------------------------------------------------------//

TEST_CASE("chain lane: a Poly device inside a chain reads the lane's ONE collapsed value on every voice, by value against a twin set to the resolved number") {
	const device::AudioOps& ops = rack::kDeviceAudioOps;
	const device::Descriptor* filt = deviceForTag(fx::filter::kTraits.tag);
	REQUIRE(filt != nullptr);
	REQUIRE(filt->traits.perVoiceControl >= 0);
	size_t cutoff = filt->params.size();
	for (size_t i = 0; i < filt->params.size(); ++i) {
		if (std::string_view(filt->params[i].name) == "Filter Cutoff") {
			cutoff = i;
		}
	}
	REQUIRE(cutoff < filt->params.size());
	const device::ParamDesc& cp = filt->params[cutoff];
	const float base = static_cast<float>(cp.min);
	const float held = 1.0f;
	const float amount = 0.9f;
	const float resolved = base + amount * held * static_cast<float>(device::routeSpanOf(cp));

	DeviceInstanceId filterId = kNoInstance;
	const auto build = [&](std::vector<unsigned char>& raw, bool withLane, float baseValue) {
		void* mem = raw.data();
		ops.construct(mem);
		ops.prepare(mem, kRate, 4096);
		rack::kDeviceContainerOps.adopt(mem, kProbes);
		rack::kDeviceContainerOps.setVoices(mem, 2);
		rack::RackBridge& chain = *rack::bridgeOf(mem);
		const DeviceInstanceId f = chain.addDevice(fx::filter::kTraits.tag);
		REQUIRE(f != kNoInstance);
		filterId = f;
		chain.setField(f, static_cast<size_t>(filt->traits.perVoiceControl), 1.0f); // Poly
		chain.setField(f, cutoff, baseValue);
		if (withLane) {
			rack::RackBridge& lane = *rack::ensureChainLane(mem)->bridge();
			const DeviceInstanceId h = lane.addDevice(kHeld.traits.tag);
			REQUIRE(h != kNoInstance);
			lane.setField(h, 0, held);
			chain.setRouteAmount(backplane::Source::laneOutput(h, 0), backplane::Destination::control(f, cutoff), amount);
		}
		chain.drain();
		return mem;
	};
	std::vector<unsigned char> rawLane(ops.stateBytes + ops.stateAlign), rawTwin(ops.stateBytes + ops.stateAlign), rawBare(ops.stateBytes + ops.stateAlign);
	void* withLane = build(rawLane, true, base);
	void* twin = build(rawTwin, false, resolved); // no lane: the resolved number set directly
	void* bare = build(rawBare, false, base);      // no lane, the unmoved base: the lane must have changed something
	std::vector<float> row;
	for (const device::ParamDesc& p : composite::kParamDescs) {
		row.push_back(static_cast<float>(p.def));
	}
	for (void* m : { withLane, twin, bare }) {
		ops.setFields(m, row.data(), row.size());
	}

	// SEVERAL BLOCKS so the lane's tick has run and the filter's own smoothing has settled; both voices carry the same tone.
	std::array<std::vector<float>, 3> v0, v1;
	const std::array<void*, 3> mems { withLane, twin, bare };
	for (int b = 0; b < 200; ++b) {
		for (size_t k = 0; k < mems.size(); ++k) {
			std::vector<float> a(256), c(256), l(256, 0.0f), r(256, 0.0f);
			for (size_t i = 0; i < a.size(); ++i) {
				a[i] = c[i] = 0.5f * std::sin(0.31f * static_cast<float>(i + 256 * static_cast<size_t>(b)));
			}
			REQUIRE(ops.beginPerVoiceBlock(mems[k]));
			ops.processVoice(mems[k], 0, a.data(), nullptr, 256, device::NoteContext {});
			ops.processVoice(mems[k], 1, c.data(), nullptr, 256, device::NoteContext {});
			ops.processStereo(mems[k], l.data(), r.data(), 256);
			v0[k] = a;
			v1[k] = c;
		}
	}
	{
		// THE RESOLVED NUMBER ITSELF, as the engine holds it for the chain's filter: base + amount · held · the route span, restated from the declaration.
		rack::RackEngine& e = rack::engineForTest(withLane);
		CHECK(e.resolvedFieldForTest(e.slotOf(filterId), cutoff) == doctest::Approx(resolved).epsilon(1e-5));
	}
	// BOTH VOICES READ THE SAME NUMBER, and it is the resolved one: the lane run equals the twin that was simply set to it.
	CHECK(v0[0] == v1[0]);
	double dTwin = 0.0, dBare = 0.0;
	for (size_t i = 0; i < 256; ++i) {
		dTwin = std::max(dTwin, static_cast<double>(std::fabs(v0[0][i] - v0[1][i])));
		dBare = std::max(dBare, static_cast<double>(std::fabs(v0[0][i] - v0[2][i])));
	}
	CHECK(dTwin < 1e-4);
	// AND IT IS NOT VACUOUS: the unmoved base sounds different.
	CHECK(dBare > 1e-3);
	for (void* m : mems) {
		ops.destruct(m);
	}
}

//------------------------------------------------------------------------------------------------//
// NESTING: EACH LANE REACHES ONLY ITS OWN CONTAINER'S CHAINS                                        //
//------------------------------------------------------------------------------------------------//

TEST_CASE("nesting: a Chain with a lane inside a Rack with a lane — each lane's sources move only its own container's devices, and neither reads the other's") {
	Rig rig;
	const DeviceInstanceId outerGain = rig.seatChain(kGain, 2.0f);           // beside the Chain, in the Rack's chain
	const DeviceInstanceId chainDev = rig.chain().addDevice(composite::kTraits.tag);
	REQUIRE(chainDev != kNoInstance);
	rig.settle();
	rack::RackEngine& re = rig.rack().chainAt(0)->engine();
	void* cStorage = re.slotAtLane(re.slotOf(chainDev)).storage.get();
	REQUIRE(cStorage != nullptr);
	rack::RackBridge& inner = *rack::bridgeOf(cStorage);
	const DeviceInstanceId innerGain = inner.addDevice(kGain.traits.tag);
	REQUIRE(innerGain != kNoInstance);
	inner.setField(innerGain, 0, 2.0f);
	rack::RackBridge& innerLane = *rack::ensureChainLane(cStorage)->bridge();
	const DeviceInstanceId innerHeld = innerLane.addDevice(kHeld.traits.tag);
	innerLane.setField(innerHeld, 0, 0.5f);
	const DeviceInstanceId outerHeld = rig.seatLane(kHeld, 1.0f);

	const backplane::Source fromOuter = backplane::Source::laneOutput(outerHeld, 0);
	const backplane::Source fromInner = backplane::Source::laneOutput(innerHeld, 0);
	// EACH LANE'S OWN ROAD IS OPEN ...
	REQUIRE(rig.chain().mayRoute(fromOuter, backplane::Destination::control(outerGain, 0)));
	REQUIRE(inner.mayRoute(fromInner, backplane::Destination::control(innerGain, 0)));
	// ... AND THE OTHER'S IS NOT: the Rack's lane does not reach into the Chain, and the Chain's lane does not reach out of it.
	CHECK_FALSE(inner.mayRoute(fromOuter, backplane::Destination::control(innerGain, 0)));
	CHECK_FALSE(rig.chain().mayRoute(fromInner, backplane::Destination::control(outerGain, 0)));

	rig.chain().setRouteAmount(fromOuter, backplane::Destination::control(outerGain, 0), 0.25f);
	inner.setRouteAmount(fromInner, backplane::Destination::control(innerGain, 0), 0.125f);
	// A ROUTE PLANTED PAST THE GATE (a hand-edited or moved document) IS INERT: the chain's reader answers lane sources from its own lane only,
	// so the Rack's source id means nothing there.
	rig.settle(12);
	(void)rig.runConstant(1.0f);
	CHECK(rig.chainValue(outerGain) == doctest::Approx(2.0f + 0.25f * 1.0f * spanOf(kGain, 0)).epsilon(1e-5));
	CHECK(Rig::resolved(inner.engineForTest(), innerGain, 0) == doctest::Approx(2.0f + 0.125f * 0.5f * spanOf(kGain, 0)).epsilon(1e-5));
}

TEST_CASE("chain lane: copy and paste of a Chain device carries its lane, and the pasted copy's own lane moves its own devices") {
	Rig rig;
	const DeviceInstanceId chainDev = rig.chain().addDevice(composite::kTraits.tag);
	REQUIRE(chainDev != kNoInstance);
	rig.settle();
	rack::RackEngine& re = rig.rack().chainAt(0)->engine();
	void* src = re.slotAtLane(re.slotOf(chainDev)).storage.get();
	REQUIRE(src != nullptr);
	rack::RackBridge& inner = *rack::bridgeOf(src);
	const DeviceInstanceId g = inner.addDevice(kGain.traits.tag);
	inner.setField(g, 0, 2.0f);
	const DeviceInstanceId h = rack::ensureChainLane(src)->bridge()->addDevice(kHeld.traits.tag);
	rack::ensureChainLane(src)->bridge()->setField(h, 0, 0.5f);
	inner.setRouteAmount(backplane::Source::laneOutput(h, 0), backplane::Destination::control(g, 0), 0.25f);
	rig.settle();

	const DeviceInstanceId ids[] = { chainDev };
	const rack::Fragment f = rack::liftFragment(rig.chain(), ids);
	const rack::PlaceResult placed = rack::placeFragment(rig.chain(), f, 1, rack::PlaceIds::Fresh, false);
	REQUIRE(placed.placed.size() == 1);
	REQUIRE(placed.devicesRefused == 0);
	rig.settle(12);
	const DeviceInstanceId copy = placed.placed[0];
	REQUIRE(copy != chainDev);
	void* dst = re.slotAtLane(re.slotOf(copy)).storage.get();
	REQUIRE(dst != nullptr);
	REQUIRE(dst != src);
	// THE COPY HAS A LANE, WITH THE DEVICE AND ITS HELD VALUE, AND ITS INNER GAIN IS MOVED BY IT: 2 + 0.25 · 0.5 · 8.
	REQUIRE(rack::chainLaneOf(dst) != nullptr);
	rack::RackBridge& copyInner = *rack::bridgeOf(dst);
	const DeviceInstanceId copyGain = copyInner.deviceAtPosition(0); // the chain's only device
	REQUIRE(copyGain != kNoInstance);
	CHECK(Rig::resolved(copyInner.engineForTest(), copyGain, 0) == doctest::Approx(2.0f + 0.25f * 0.5f * spanOf(kGain, 0)).epsilon(1e-5));
	// AND THE TWO LANES ARE TWO: the source's Held moves only the source's gain.
	rack::ensureChainLane(src)->bridge()->setField(h, 0, 1.0f);
	rig.settle(12);
	CHECK(Rig::resolved(inner.engineForTest(), g, 0) == doctest::Approx(2.0f + 0.25f * 1.0f * spanOf(kGain, 0)).epsilon(1e-5));
	CHECK(Rig::resolved(copyInner.engineForTest(), copyGain, 0) == doctest::Approx(2.0f + 0.25f * 0.5f * spanOf(kGain, 0)).epsilon(1e-5));
}

//------------------------------------------------------------------------------------------------//
// THE REAL ARP AND PATTERN IN A RACK'S LANE                                                         //
//------------------------------------------------------------------------------------------------//

namespace {

struct Seen {
	device::NoteEvent::Kind kind;
	int key;
	double velocity;
	int64_t sample;
	bool operator==(const Seen&) const = default;
	bool operator<(const Seen& o) const {
		return std::tie(sample, kind, key, velocity) < std::tie(o.sample, o.kind, o.key, o.velocity);
	}
};

device::TransportClock songClock(int64_t sample, double bpm) {
	const double spb = 60.0 / bpm;
	device::TransportClock c = device::TransportClock::fromSecondsPerBeat(spb);
	const double beats = static_cast<double>(sample) / kRate / spb;
	c.songPositionBeats = beats;
	c.songPositionSeconds = beats * spb;
	c.playing = true;
	return c;
}

/// THE DEVICE ALONE, as the synth drives a lane device: the chord through `processNotes` at sample 0, then the clock call at every sample it asks for
/// (at most a 32-sample chunk apart), on the song at 120 bpm from beat 0.
std::vector<Seen> deviceAlone(const device::Descriptor& d, const std::vector<int>& chord, int64_t until) {
	REQUIRE(d.notes != nullptr);
	const device::NoteOps& ops = *d.notes;
	std::vector<unsigned char> raw(ops.stateBytes + ops.stateAlign);
	void* mem = raw.data();
	ops.construct(mem);
	ops.prepare(mem, kRate);
	std::vector<float> row;
	for (const device::ParamDesc& p : d.params) {
		row.push_back(static_cast<float>(p.def));
	}
	ops.setFields(mem, row.data(), row.size());
	std::vector<Seen> seen;
	int32_t id = 1;
	for (const int key : chord) {
		const device::NoteEvent on = noteOn(key, 0, id++);
		std::array<device::NoteEvent, 8> out {};
		size_t n = 0;
		ops.processNotes(mem, &on, 1, out.data(), out.size(), &n);
		for (size_t i = 0; i < n; ++i) {
			seen.push_back({ out[i].kind, out[i].key, out[i].velocity, 0 + out[i].timeSamples });
		}
	}
	std::vector<device::NoteEvent> out(256);
	for (int64_t now = 0; now < until;) {
		uint32_t next = 0;
		const size_t n = ops.emitNotes(mem, songClock(now, 120.0), static_cast<uint64_t>(now), out.data(), out.size(), &next);
		for (size_t i = 0; i < n; ++i) {
			seen.push_back({ out[i].kind, out[i].key, out[i].velocity, now + static_cast<int64_t>(out[i].timeSamples) });
		}
		now += std::min<int64_t>({ std::max<int64_t>(next, 1), 32, until - now });
	}
	ops.destruct(mem);
	std::sort(seen.begin(), seen.end());
	return seen;
}

/// THE SAME DEVICE IN A RACK'S LANE, its notes heard by a chain that answers every key (a listener, mix fully wet): what leaves the rack.
std::vector<Seen> deviceInLane(const device::Descriptor& d, const std::vector<int>& chord, int64_t until, size_t* heard) {
	Rig rig;
	rig.set(pr::Param::Mix, 1.0f);
	(void)rig.seatChain(kListener, 0.0f);
	const DeviceInstanceId dev = rig.lane().addDevice(d.traits.tag);
	REQUIRE(dev != kNoInstance);
	for (size_t i = 0; i < d.params.size(); ++i) {
		rig.lane().setField(dev, i, static_cast<float>(d.params[i].def));
	}
	rig.settle();
	g_heard.clear();
	std::vector<Seen> seen;
	int32_t id = 1;
	std::vector<device::NoteEvent> in;
	for (const int key : chord) {
		in.push_back(noteOn(key, 0, id++));
	}
	for (const device::NoteEvent& e : notesThrough(rig, in)) {
		seen.push_back({ e.kind, e.key, e.velocity, static_cast<int64_t>(e.timeSamples) });
	}
	std::vector<device::NoteEvent> out(256);
	for (int64_t now = 0; now < until;) {
		uint32_t next = 0;
		const size_t n = rig.rack().emitNotes(songClock(now, 120.0), static_cast<uint64_t>(now), out.data(), out.size(), &next);
		for (size_t i = 0; i < n; ++i) {
			seen.push_back({ out[i].kind, out[i].key, out[i].velocity, now + static_cast<int64_t>(out[i].timeSamples) });
		}
		now += std::min<int64_t>({ std::max<int64_t>(next, 1), 32, until - now });
	}
	*heard = g_heard.size();
	std::sort(seen.begin(), seen.end());
	return seen;
}

void laneDeviceMakesTheDevicesNotes(const device::Descriptor& d) {
	const std::vector<int> chord { 60, 64, 67 };
	constexpr int64_t kUntil = 4 * 96000; // four bars at 120 bpm
	const std::vector<Seen> alone = deviceAlone(d, chord, kUntil);
	size_t heard = 0;
	const std::vector<Seen> lane = deviceInLane(d, chord, kUntil, &heard);
	size_t ons = 0;
	for (const Seen& s : alone) {
		ons += s.kind == device::NoteEvent::Kind::On ? 1u : 0u;
	}
	// THE DEVICE PLAYS A GOOD MANY NOTES over the four bars, so the comparison is not of two empty lists ...
	REQUIRE(ons >= 16);
	// ... AND THE CHAIN IN THE RACK HEARD EXACTLY WHAT THE DEVICE ALONE MAKES, note for note and sample for sample.
	REQUIRE(lane.size() == alone.size());
	for (size_t i = 0; i < alone.size(); ++i) {
		INFO("event " << i);
		CHECK(lane[i] == alone[i]);
	}
	CHECK(heard >= alone.size());
}

} // namespace

TEST_CASE("lane notes, the real Arp: in a Rack's lane over four bars at 120 bpm it makes the notes it makes alone, and the chain behind it hears every one at its sample") {
	laneDeviceMakesTheDevicesNotes(*deviceForTag(mod::arp::kTraits.tag));
}

TEST_CASE("lane notes, the real Pattern: in a Rack's lane over four bars at 120 bpm it makes the notes it makes alone, and the chain behind it hears every one at its sample") {
	laneDeviceMakesTheDevicesNotes(*deviceForTag(mod::arp::pat::kTraits.tag));
}

//------------------------------------------------------------------------------------------------//
// THE CHAIN'S NOTE ROAD: notes reach the devices inside a Chain, and the Chain's own lane           //
//------------------------------------------------------------------------------------------------//

namespace {

/// THE CHAIN'S NOTE OPS, through its descriptor (a descriptor without them is a red here, not a link error).
const device::NoteOps& chainNoteOps() {
	REQUIRE(rack::kDeviceDescriptor.notes != nullptr);
	return *rack::kDeviceDescriptor.notes;
}

/// WHAT A HOST DOES FOR A NOTE DEVICE, restated: it asks `active` and passes a device that says no over untouched; otherwise it hands the
/// settings row and the notes.
std::vector<device::NoteEvent> chainHostNotes(ChainRig& rig, const std::vector<device::NoteEvent>& in) {
	const device::NoteOps& ops = chainNoteOps();
	if (ops.active != nullptr && !ops.active(rig.mem)) {
		return in;
	}
	ops.setFields(rig.mem, rig.fields.data(), rig.fields.size());
	std::vector<device::NoteEvent> out(256);
	size_t n = 0;
	ops.processNotes(rig.mem, in.data(), in.size(), out.data(), out.size(), &n);
	out.resize(n);
	return out;
}

std::vector<device::NoteEvent> chainHostEmit(ChainRig& rig, const device::TransportClock& clock, uint64_t sampleNow, uint32_t* until = nullptr) {
	const device::NoteOps& ops = chainNoteOps();
	uint32_t next = UINT32_MAX;
	std::vector<device::NoteEvent> out(256);
	size_t n = 0;
	if (ops.active == nullptr || ops.active(rig.mem)) {
		ops.setFields(rig.mem, rig.fields.data(), rig.fields.size());
		n = ops.emitNotes(rig.mem, clock, sampleNow, out.data(), out.size(), &next);
	}
	out.resize(n);
	if (until != nullptr) {
		*until = next;
	}
	return out;
}

} // namespace

TEST_CASE("chain notes: a Chain is a note device only while something in it is — passed over empty, active holding one, passed over again once it is gone") {
	ChainRig rig;
	const device::NoteOps& ops = chainNoteOps();
	REQUIRE(ops.active != nullptr);
	CHECK_FALSE(ops.active(rig.mem));
	// A CHAIN HOLDING ONLY AN AUDIO DEVICE IS NOT ONE EITHER: the notes go by, as they did before it had NoteOps.
	(void)rig.chain().addDevice(kGain.traits.tag);
	rig.settle();
	CHECK_FALSE(ops.active(rig.mem));
	const std::vector<device::NoteEvent> in { noteOn(60, 3, 1), noteOn(64, 9, 2) };
	const std::vector<device::NoteEvent> same = chainHostNotes(rig, in);
	REQUIRE(same.size() == in.size());
	for (size_t i = 0; i < in.size(); ++i) {
		CHECK(sameEvent(same[i], in[i]));
	}
	const DeviceInstanceId doubler = rig.chain().addDevice(kDoubler.traits.tag);
	REQUIRE(doubler != kNoInstance);
	rig.settle();
	CHECK(ops.active(rig.mem));
	rig.chain().removeDevice(doubler);
	rig.settle();
	CHECK_FALSE(ops.active(rig.mem));
}

TEST_CASE("chain notes: a note device inside a Chain transforms the notes at their own offsets, a Chain's lane note device transforms them BEFORE the chain's own, and a Chain holding none hands them on") {
	g_heard.clear();
	ChainRig rig;
	(void)rig.chain().addDevice(kListener.traits.tag);
	rig.settle();
	// A LISTENER ALONE IS A NOTE DEVICE THAT CHANGES NOTHING: what leaves is what entered.
	const std::vector<device::NoteEvent> out0 = chainHostNotes(rig, { noteOn(60, 37, 1) });
	REQUIRE(out0.size() == 1);
	CHECK(sameEvent(out0[0], noteOn(60, 37, 1)));
	REQUIRE(g_heard.size() == 1);
	// THE DOUBLER IN THE CHAIN'S OWN LANE comes first, so the chain's listener hears the octave too, at the same offset.
	g_heard.clear();
	(void)rig.lane().addDevice(kDoubler.traits.tag);
	rig.settle();
	const std::vector<device::NoteEvent> out1 = chainHostNotes(rig, { noteOn(60, 37, 1) });
	REQUIRE(g_heard.size() == 2);
	CHECK(countOf(g_heard, device::NoteEvent::Kind::On, 60) == 1);
	CHECK(countOf(g_heard, device::NoteEvent::Kind::On, 72) == 1);
	for (const device::NoteEvent& e : g_heard) {
		CHECK(e.timeSamples == 37);
	}
	CHECK(out1.size() == 2);
	CHECK(countOf(out1, device::NoteEvent::Kind::On, 72) == 1);
}

TEST_CASE("chain notes: bypass, a reset and the removal of the last note device each end every note the chain let out — on and off for every on, by count") {
	for (const int how : { 0, 1, 2 }) { // 0 bypass, 1 reset, 2 the doubler removed
		CAPTURE(how);
		g_heard.clear();
		ChainRig rig;
		const DeviceInstanceId doubler = rig.chain().addDevice(kDoubler.traits.tag);
		REQUIRE(doubler != kNoInstance);
		rig.settle();
		std::vector<device::NoteEvent> all = chainHostNotes(rig, { noteOn(60, 0, 1) });
		REQUIRE(countOf(all, device::NoteEvent::Kind::On, 60) == 1);
		REQUIRE(countOf(all, device::NoteEvent::Kind::On, 72) == 1);
		if (how == 0) {
			rig.fields[static_cast<size_t>(composite::Param::Enabled)] = 0.0f;
			rig.settle();
		}
		else if (how == 1) {
			rack::kDeviceAudioOps.reset(rig.mem);
		}
		else {
			rig.chain().removeDevice(doubler);
			rig.settle();
		}
		const std::vector<device::NoteEvent> after = chainHostNotes(rig, {});
		all.insert(all.end(), after.begin(), after.end());
		for (const int key : { 60, 72 }) {
			CAPTURE(key);
			CHECK(countOf(all, device::NoteEvent::Kind::On, key) == 1);
			CHECK(countOf(all, device::NoteEvent::Kind::Off, key) == 1);
		}
		// AND NOTHING IS OWED TWICE: the next call hands back nothing.
		CHECK(chainHostNotes(rig, {}).empty());
		if (how == 0) {
			// BYPASSED, THE DEVICES INSIDE ARE NOT CONSULTED: a new note comes out as it went in (no octave).
			const std::vector<device::NoteEvent> raw = chainHostNotes(rig, { noteOn(64, 11, 3) });
			CHECK(countOf(raw, device::NoteEvent::Kind::On, 76) == 0);
			CHECK(countOf(raw, device::NoteEvent::Kind::On, 64) == 1);
		}
	}
}

TEST_CASE("chain notes: a self-clocked device inside a Chain makes its notes on the host's clock at their own sample, and its notes end when it is removed") {
	g_heard.clear();
	ChainRig rig;
	const DeviceInstanceId pulse = rig.chain().addDevice(kPulse.traits.tag);
	REQUIRE(pulse != kNoInstance);
	rig.settle();
	uint32_t until = 0;
	const std::vector<device::NoteEvent> on = chainHostEmit(rig, device::TransportClock {}, 0, &until);
	REQUIRE(on.size() == 1);
	CHECK(on[0].kind == device::NoteEvent::Kind::On);
	CHECK(on[0].key == 80);
	CHECK(on[0].timeSamples == 5);
	CHECK(until == 64); // the host cuts its chunk where the device next has something to say
	// THE PULSE LEAVES WITH ITS NOTE SOUNDING: the end goes out at the next call, once.
	rig.chain().removeDevice(pulse);
	rig.settle();
	const std::vector<device::NoteEvent> end = chainHostEmit(rig, device::TransportClock {}, 64);
	CHECK(countOf(end, device::NoteEvent::Kind::Off, 80) == 1);
	CHECK(chainHostEmit(rig, device::TransportClock {}, 128).empty());
}

namespace {

/// THE DEVICE INSIDE A CHAIN THAT SITS IN A RACK'S CHAIN, after the key routing, with a listener after the Chain: what the rack hands out.
std::vector<Seen> deviceInChainInRackChain(const device::Descriptor& d, const std::vector<int>& chord, int64_t until, size_t* heard) {
	Rig rig;
	rig.set(pr::Param::Mix, 1.0f);
	const DeviceInstanceId holder = rig.seatChain(rack::kDeviceDescriptor, 1.0f);
	(void)rig.seatChain(kListener, 0.0f);
	rack::RackBridge* inner = rack::bridgeOf(rig.chain(0).containerSurfaceOf(holder));
	REQUIRE(inner != nullptr);
	const DeviceInstanceId dev = inner->addDevice(d.traits.tag);
	REQUIRE(dev != kNoInstance);
	for (size_t i = 0; i < d.params.size(); ++i) {
		inner->setField(dev, i, static_cast<float>(d.params[i].def));
	}
	rig.settle();
	g_heard.clear();
	std::vector<Seen> seen;
	int32_t id = 1;
	std::vector<device::NoteEvent> in;
	for (const int key : chord) {
		in.push_back(noteOn(key, 0, id++));
	}
	for (const device::NoteEvent& e : notesThrough(rig, in)) {
		seen.push_back({ e.kind, e.key, e.velocity, static_cast<int64_t>(e.timeSamples) });
	}
	std::vector<device::NoteEvent> out(256);
	for (int64_t now = 0; now < until;) {
		uint32_t next = 0;
		const size_t n = rig.rack().emitNotes(songClock(now, 120.0), static_cast<uint64_t>(now), out.data(), out.size(), &next);
		for (size_t i = 0; i < n; ++i) {
			seen.push_back({ out[i].kind, out[i].key, out[i].velocity, now + static_cast<int64_t>(out[i].timeSamples) });
		}
		now += std::min<int64_t>({ std::max<int64_t>(next, 1), 32, until - now });
	}
	*heard = g_heard.size();
	std::sort(seen.begin(), seen.end());
	return seen;
}

void chainInRackMakesTheDevicesNotes(const device::Descriptor& d) {
	const std::vector<int> chord { 60, 64, 67 };
	constexpr int64_t kUntil = 4 * 96000; // four bars at 120 bpm
	const std::vector<Seen> alone = deviceAlone(d, chord, kUntil);
	size_t heard = 0;
	const std::vector<Seen> nested = deviceInChainInRackChain(d, chord, kUntil, &heard);
	size_t ons = 0;
	for (const Seen& s : alone) {
		ons += s.kind == device::NoteEvent::Kind::On ? 1u : 0u;
	}
	REQUIRE(ons >= 16);
	// THE DEVICE IN A CHAIN IN A RACK'S CHAIN MAKES EXACTLY WHAT IT MAKES ALONE, note for note and sample for sample, and the device after the Chain hears every one.
	REQUIRE(nested.size() == alone.size());
	for (size_t i = 0; i < alone.size(); ++i) {
		INFO("event " << i);
		CHECK(nested[i] == alone[i]);
	}
	CHECK(heard >= alone.size());
}

} // namespace

TEST_CASE("chain notes, the real Arp: in a Chain inside a Rack chain over four bars at 120 bpm it makes the notes it makes alone, and the device after it hears every one at its sample") {
	chainInRackMakesTheDevicesNotes(*deviceForTag(mod::arp::kTraits.tag));
}

TEST_CASE("chain notes, the real Pattern: in a Chain inside a Rack chain over four bars at 120 bpm it makes the notes it makes alone") {
	chainInRackMakesTheDevicesNotes(*deviceForTag(mod::arp::pat::kTraits.tag));
}

TEST_CASE("chain notes: a Rack whose chain holds a Chain with no note device hands the notes on exactly as a rack with no Chain does") {
	g_heard.clear();
	const std::vector<device::NoteEvent> in { noteOn(60, 4, 1), noteOn(67, 20, 2), noteOff(60, 40, 1) };
	std::vector<device::NoteEvent> plain;
	{
		Rig rig;
		rig.set(pr::Param::Mix, 1.0f);
		(void)rig.seatChain(kListener, 0.0f);
		rig.settle();
		plain = notesThrough(rig, in);
	}
	std::vector<device::NoteEvent> withChain;
	{
		Rig rig;
		rig.set(pr::Param::Mix, 1.0f);
		const DeviceInstanceId holder = rig.seatChain(rack::kDeviceDescriptor, 1.0f);
		(void)rack::bridgeOf(rig.chain(0).containerSurfaceOf(holder))->addDevice(kGain.traits.tag);
		(void)rig.seatChain(kListener, 0.0f);
		rig.settle();
		withChain = notesThrough(rig, in);
	}
	REQUIRE(withChain.size() == plain.size());
	for (size_t i = 0; i < plain.size(); ++i) {
		CHECK(sameEvent(withChain[i], plain[i]));
	}
}

TEST_CASE("chain notes: a Chain holding a Pattern saves, loads into a fresh Chain and makes the same notes — seed and humanize included") {
	const device::Descriptor& pat = *deviceForTag(mod::arp::pat::kTraits.tag);
	const auto indexOf = [&](const char* key) {
		for (size_t i = 0; i < pat.params.size(); ++i) {
			if (std::string(pat.params[i].key) == key) {
				return i;
			}
		}
		FAIL("no such control");
		return size_t { 0 };
	};
	const auto notesOf = [&](ChainRig& rig) {
		std::vector<Seen> seen;
		int32_t id = 1;
		for (const int key : { 60, 64, 67 }) {
			for (const device::NoteEvent& e : chainHostNotes(rig, { noteOn(key, 0, id++) })) {
				seen.push_back({ e.kind, e.key, e.velocity, static_cast<int64_t>(e.timeSamples) });
			}
		}
		constexpr int64_t kUntil = 2 * 96000;
		for (int64_t now = 0; now < kUntil;) {
			uint32_t next = 0;
			for (const device::NoteEvent& e : chainHostEmit(rig, songClock(now, 120.0), static_cast<uint64_t>(now), &next)) {
				seen.push_back({ e.kind, e.key, e.velocity, now + static_cast<int64_t>(e.timeSamples) });
			}
			now += std::min<int64_t>({ std::max<int64_t>(next, 1), 32, kUntil - now });
		}
		return seen;
	};
	std::vector<uint8_t> body;
	std::vector<Seen> original;
	{
		ChainRig rig;
		const DeviceInstanceId p = rig.chain().addDevice(pat.traits.tag);
		REQUIRE(p != kNoInstance);
		rig.chain().setField(p, indexOf("humanize"), 12.0f);
		rig.chain().setField(p, indexOf("humanize_amount"), 0.8f);
		rig.chain().setField(p, indexOf("seed"), 7.0f);
		rig.settle();
		body = rig.save();
		original = notesOf(rig);
	}
	std::vector<Seen> restored;
	{
		ChainRig rig;
		REQUIRE(rig.load(body));
		rig.settle();
		restored = notesOf(rig);
	}
	REQUIRE(original.size() >= 16);
	REQUIRE(restored.size() == original.size());
	for (size_t i = 0; i < original.size(); ++i) {
		INFO("event " << i);
		CHECK(restored[i] == original[i]);
	}
	// NON-VACUITY: another seed makes other notes (or other times), so the comparison above saw the seed.
	std::vector<Seen> other;
	{
		ChainRig rig;
		const DeviceInstanceId p = rig.chain().addDevice(pat.traits.tag);
		rig.chain().setField(p, indexOf("humanize"), 12.0f);
		rig.chain().setField(p, indexOf("humanize_amount"), 0.8f);
		rig.chain().setField(p, indexOf("seed"), 8.0f);
		rig.settle();
		other = notesOf(rig);
	}
	CHECK(other != original);
}

//------------------------------------------------------------------------------------------------//
// THE CHAIN'S LANE, PER VOICE: a Poly modulator in the lane answers for the note each voice holds   //
//------------------------------------------------------------------------------------------------//

namespace {

constexpr float kRouteAmount = 0.5f;

/// A CHAIN HOLDING A POLY GAIN (its gain moved by the lane's envelope at 0.5) and a plain Gain (moved the same), the lane holding one DAHDSR with a
/// one-second attack, so a note struck earlier stands higher on its ramp. Built for `voices` voices (0: where the Chain gets none).
struct PolyLane {
	ChainRig rig;
	DeviceInstanceId poly = kNoInstance;
	DeviceInstanceId mono = kNoInstance;
	DeviceInstanceId env = kNoInstance;

	explicit PolyLane(size_t voices, bool envPoly = true) {
		const device::ContainerOps& ops = rack::kDeviceContainerOps;
		ops.setVoices(rig.mem, voices);
		poly = rig.chain().addDevice(kPolyGain.traits.tag);
		mono = rig.chain().addDevice(kGain.traits.tag);
		env = rig.lane().addDevice(mod::dahdsr::kTraits.tag);
		REQUIRE(poly != kNoInstance);
		REQUIRE(mono != kNoInstance);
		REQUIRE(env != kNoInstance);
		rig.lane().setField(env, static_cast<size_t>(mod::dahdsr::Param::Attack), 0.0f); // log2 seconds: one second
		rig.lane().setField(env, static_cast<size_t>(mod::dahdsr::Param::Poly), envPoly ? 1.0f : 0.0f);
		const backplane::Source out = backplane::Source::laneOutput(env, 0);
		REQUIRE(rig.chain().mayRoute(out, backplane::Destination::control(poly, 1)));
		rig.chain().setRouteAmount(out, backplane::Destination::control(poly, 1), kRouteAmount);
		rig.chain().setRouteAmount(out, backplane::Destination::control(mono, 0), kRouteAmount);
		rig.settle();
	}
	rack::RackEngine& inner() { return rack::engineForTest(rig.mem); }
	rack::RackEngine& lane() { return rack::chainLaneOf(rig.mem)->engine(); }
	/// ONE CONTROL TICK, the host's way: 64 frames.
	void tick() {
		std::vector<float> l(64, 0.0f);
		std::vector<float> r(64, 0.0f);
		rack::kDeviceAudioOps.setFields(rig.mem, rig.fields.data(), rig.fields.size());
		rack::kDeviceAudioOps.processStereo(rig.mem, l.data(), r.data(), 64);
	}
	void ticks(int n) {
		for (int i = 0; i < n; ++i) {
			tick();
		}
	}
	/// A NOTE STRUCK ON VOICE `voice`: through the Chain's note road, then the voice's note told as the host tells it.
	void strike(size_t voice, int key, int32_t id) {
		(void)chainHostNotes(rig, { noteOn(key, 0, id) });
		device::NoteContext note; // the gate a mono envelope follows: the host's note, held
		note.gate = true;
		note.pitchSemitones = static_cast<float>(key);
		rack::kDeviceAudioOps.setNoteContext(rig.mem, note);
		rack::kDeviceContainerOps.voiceNote(rig.mem, voice, id, 0, static_cast<int16_t>(key), 1);
	}
	/// WHAT THE LANE'S ENVELOPE PUBLISHES FOR A NOTE, from the device itself — the per-voice cell's source of truth.
	float envelopeOf(int32_t id, int key) {
		return lane().outputForNoteAt(lane().slotOf(env), 0, id, 0, static_cast<int16_t>(key));
	}
	float resolvedGain(size_t voice) { return inner().resolvedFieldForVoiceForTest(inner().slotOf(poly), 1, voice); }
	float resolvedMono() { return Rig::resolved(inner(), mono, 0); }
};

} // namespace

TEST_CASE("chain lane voices: a Poly envelope in the lane hands each voice the value of the note it holds — two notes struck at different times, two values, by value") {
	PolyLane lane(2);
	lane.strike(0, 60, 1);
	lane.ticks(40);
	lane.strike(1, 64, 2);
	lane.ticks(40);
	// THE TWO NOTES ARE ON DIFFERENT PARTS OF THE ATTACK RAMP, so the lane's envelope holds two values, restated from the device: 40 ticks (53 ms)
	// apart on a one-second ramp.
	const float v0 = lane.envelopeOf(1, 60);
	const float v1 = lane.envelopeOf(2, 64);
	REQUIRE(v0 > v1 + 0.02f);
	REQUIRE(v1 > 0.0f);
	// THE PER-VOICE CELLS the lane's engine wrote for its own voices are the device's per-note values.
	const float* cells = lane.lane().outputCellForVoiceOf(lane.env, 0);
	REQUIRE(cells != nullptr);
	CHECK(cells[0] == doctest::Approx(v0).epsilon(1e-6));
	CHECK(cells[1] == doctest::Approx(v1).epsilon(1e-6));
	// AND THE POLY DEVICE INSIDE THE CHAIN RESOLVED EACH VOICE'S GAIN FROM ITS OWN: base 1 + 0.5 x envelope x span 8, from the value the lane published at the tick that closed the block.
	lane.tick();
	const float before0 = lane.envelopeOf(1, 60);
	const float before1 = lane.envelopeOf(2, 64);
	CHECK(lane.resolvedGain(0) == doctest::Approx(1.0f + kRouteAmount * before0 * spanOf(kPolyGain, 1)).epsilon(1e-5));
	CHECK(lane.resolvedGain(1) == doctest::Approx(1.0f + kRouteAmount * before1 * spanOf(kPolyGain, 1)).epsilon(1e-5));
	CHECK(lane.resolvedGain(0) > lane.resolvedGain(1));
}

TEST_CASE("chain lane voices: a voice whose note ends or whose voice is stolen stops being rewritten, and a mono device reads one collapsed value") {
	PolyLane lane(2);
	lane.strike(0, 60, 1);
	lane.strike(1, 64, 2);
	lane.ticks(20);
	// A STOLEN VOICE (state 2) KEEPS THE VALUE IT HAD: its cell is not rewritten while the other voice's moves.
	rack::kDeviceContainerOps.voiceNote(lane.rig.mem, 0, 1, 0, 60, 2);
	lane.ticks(1);
	const float* cells = lane.lane().outputCellForVoiceOf(lane.env, 0);
	REQUIRE(cells != nullptr);
	const float frozen = cells[0];
	lane.ticks(20);
	CHECK(cells[0] == frozen);
	CHECK(cells[1] > frozen); // the other voice's note kept rising (it was struck at the same time, so it is level with the frozen one at the freeze)
	// A MONO DEVICE reads the collapsed cell: it is the same number whichever voice answers (the lane's own published output).
	CHECK(lane.resolvedMono() == doctest::Approx(1.0f + kRouteAmount * lane.lane().publishedOutputAt(lane.lane().slotOf(lane.env), 0) * spanOf(kGain, 0)).epsilon(0.02));
}

TEST_CASE("chain lane voices: with Poly off the lane's value is the one a Chain with no voices reads, to the bit, for the Poly device and the plain one alike") {
	PolyLane per(2, false);
	PolyLane none(0, false);
	per.strike(0, 60, 1);
	per.strike(1, 64, 2);
	none.strike(0, 60, 1);
	none.strike(1, 64, 2);
	for (int i = 0; i < 60; ++i) {
		per.tick();
		none.tick();
		const float mono = none.resolvedMono();
		CHECK(per.resolvedMono() == mono);
		// THE POLY DEVICE'S TWO VOICES read that same collapsed value (`resolvedGain` re-resolves at the call, so the value is the one the tick
		// that closed the block published, which the no-voices lane's own output restates).
		const float collapsed = 1.0f + kRouteAmount * none.lane().publishedOutputAt(none.lane().slotOf(none.env), 0) * spanOf(kPolyGain, 1);
		CHECK(per.resolvedGain(0) == doctest::Approx(collapsed).epsilon(1e-6));
		CHECK(per.resolvedGain(1) == per.resolvedGain(0));
	}
	// NON-VACUITY: the envelope moved over those ticks.
	CHECK(none.resolvedMono() > 1.0f);
}

TEST_CASE("chain lane voices: the Poly switch is offered on a Chain's lane modulators exactly when the Chain gets voices, and hidden where it gets none") {
	{
		PolyLane withVoices(2);
		CHECK(withVoices.rig.lane().hostsVoices());
		CHECK_FALSE(withVoices.rig.lane().perVoiceHidden());
	}
	{
		PolyLane noVoices(0);
		CHECK_FALSE(noVoices.rig.lane().hostsVoices());
		CHECK(noVoices.rig.lane().perVoiceHidden());
	}
	{
		// A CHAIN INSIDE A RACK CHAIN: the Rack's gate says Poly is unavailable there, and the lane inherits it.
		ChainRig rig;
		device::OuterGate gate;
		gate.perVoiceUnavailable = "no voice reaches a Rack's chains";
		rack::kDeviceContainerOps.setOuterGate(rig.mem, gate);
		rack::kDeviceContainerOps.setVoices(rig.mem, 2);
		(void)rig.lane().addDevice(mod::dahdsr::kTraits.tag);
		CHECK(rig.lane().perVoiceHidden());
	}
	{
		// A RACK'S OWN LANE has no voices: hidden, as it was.
		Rig rig;
		CHECK(rig.lane().perVoiceHidden());
	}
}

TEST_CASE("chain lane voices: a Chain holding a Poly lane envelope saves and loads into a fresh Chain that answers per voice the same") {
	std::vector<uint8_t> body;
	{
		PolyLane a(2);
		body = a.rig.save();
	}
	PolyLane b(2);
	// A FRESH CHAIN with its own lane envelope: loading the saved body replaces it, and the Poly switch and attack come back.
	REQUIRE(b.rig.load(body));
	b.rig.settle();
	const DeviceInstanceId env = [&] {
		for (DeviceInstanceId id = 1; id < 64; ++id) {
			const device::Descriptor* d = rack::chainLaneOf(b.rig.mem)->bridge()->descriptorOf(id);
			if (d != nullptr && device::sameTag(d->traits.tag, mod::dahdsr::kTraits.tag)) {
				return id;
			}
		}
		return kNoInstance;
	}();
	REQUIRE(env != kNoInstance);
	CHECK(rack::chainLaneOf(b.rig.mem)->bridge()->fieldAt(env, static_cast<size_t>(mod::dahdsr::Param::Poly)) == 1.0f);
	CHECK(rack::chainLaneOf(b.rig.mem)->bridge()->fieldAt(env, static_cast<size_t>(mod::dahdsr::Param::Attack)) == 0.0f);
}

TEST_CASE("chain lane voices: a host engine's voice notes reach the Chain's lane — the voice holding a note publishes it, a voice with none publishes nothing, and a stolen voice stops being rewritten") {
	rack::RackEngine host { rack::kRackAxes, kProbes };
	host.setVoices(2);
	host.prepare(kRate, 4096);
	rack::RackBridge bridge { host };
	bridge.prepare(kRate, 4096);
	const DeviceInstanceId chain = bridge.addDevice(composite::kTraits.tag);
	REQUIRE(chain != kNoInstance);
	const auto beat = [&](int blocks) {
		for (int i = 0; i < blocks; ++i) {
			bridge.drain();
			std::vector<float> l(64, 0.0f);
			std::vector<float> r(64, 0.0f);
			host.processStereo(l.data(), r.data(), 64, backplane::unknownBlock());
			bridge.publish(host);
		}
	};
	beat(6);
	void* surface = bridge.containerSurfaceOf(chain);
	REQUIRE(surface != nullptr);
	rack::InnerChain* lane = rack::ensureChainLane(surface);
	REQUIRE(lane != nullptr);
	const DeviceInstanceId env = lane->bridge()->addDevice(mod::dahdsr::kTraits.tag);
	REQUIRE(env != kNoInstance);
	lane->bridge()->setField(env, static_cast<size_t>(mod::dahdsr::Param::Attack), 0.0f);
	beat(10);
	REQUIRE(lane->engine().voiceCount() == 2);
	// TWO NOTES, ONE STRUCK TWENTY TICKS BEFORE THE OTHER; the host tells which voice holds which, as the Synth does each tick.
	std::vector<device::NoteEvent> heard(64);
	const device::NoteEvent first = noteOn(60, 0, 1);
	(void)host.processNotesNow(&first, 1, heard.data(), heard.size());
	host.setVoiceNote(0, 1, 0, 60);
	beat(20);
	const device::NoteEvent second = noteOn(64, 0, 2);
	(void)host.processNotesNow(&second, 1, heard.data(), heard.size());
	host.setVoiceNote(1, 2, 0, 64);
	beat(20);
	const float* cells = lane->engine().outputCellForVoiceOf(env, 0);
	REQUIRE(cells != nullptr);
	CHECK(cells[0] > cells[1] + 0.01f);
	CHECK(cells[1] > 0.0f);
	// A VOICE WITH NO NOTE PUBLISHES NOTHING: told it holds none, its cell stays where it was written.
	host.clearVoiceNote(1);
	const float kept = cells[1];
	beat(10);
	CHECK(cells[1] == kept);
	CHECK(cells[0] > kept);
	// A STOLEN VOICE KEEPS THE VALUE IT HAD while the other voice's moves.
	host.setVoiceNote(1, 2, 0, 64);
	host.freezeVoice(0);
	const float stolen = cells[0];
	beat(10);
	CHECK(cells[0] == stolen);
	CHECK(cells[1] > kept);
}

//------------------------------------------------------------------------------------------------//
// STAGE B: THE MACROS ARE A MACROS 8 IN THE LANE                                                    //
//------------------------------------------------------------------------------------------------//

namespace {

/// A RACK BODY AS IT WAS BEFORE THE LANE EXISTED (version 3: no lane document), made from today's bytes by taking the version and the document out.
std::vector<uint8_t> asVersion3(std::vector<uint8_t> body) {
	body[4] = static_cast<uint8_t>(pr::kBodyVersion);
	body.erase(body.begin() + 10, body.begin() + 14);
	return body;
}

DeviceInstanceId firstLaneDevice(rack::RackBridge& lane) { return lane.deviceAtPosition(0); }

bool isBoundMacros8(rack::RackBridge& lane, DeviceInstanceId id) {
	const device::Descriptor* d = lane.descriptorOf(id);
	return d != nullptr && device::sameTag(d->traits.tag, mod::macros8::kTraits.tag) && lane.fieldAt(id, mod::macros8::kBoundField) >= 0.5f;
}

} // namespace

TEST_CASE("macros in the lane, Rack: an old body's macro value, polarity and one route's depth land on the bound Macros 8 and the rack renders what it rendered") {
	// THE OLD SHAPE, built the way the old build wrote it: macro 1 held at 0.6, bipolar, one route from it into a gain at depth 0.25.
	Rig old;
	const DeviceInstanceId gain = old.seatChain(kGain, 2.0f);
	old.chain().setMacroBipolar(0, true);
	old.chain().setRouteAmount(backplane::Source::core(0), backplane::Destination::control(gain, 0), 0.25f);
	const std::vector<uint8_t> v3 = asVersion3(old.save());
	// WHAT THE OLD BUILD RENDERED, restated from the rule (resolved = base + depth · source · span; a bipolar macro's source is 2v − 1): 2 + 0.25 · 0.2 · 8.
	const float expected = 2.0f + 0.25f * (2.0f * 0.6f - 1.0f) * spanOf(kGain, 0);

	Rig now;
	REQUIRE(now.load(v3));
	REQUIRE(now.lane().chainLength() == 1);
	const DeviceInstanceId macros = firstLaneDevice(now.lane());
	REQUIRE(isBoundMacros8(now.lane(), macros));
	// THE POLARITY CAME OVER, and the old route is gone and the same route stands from M1 — depth by value.
	CHECK(now.lane().fieldAt(macros, mod::macros::bipolarField(mod::macros8::kMacroCount, 0)) == 1.0f);
	CHECK(now.chain().routeAmount(backplane::Source::core(0), backplane::Destination::control(gain, 0)) == 0.0f);
	CHECK(now.chain().routeAmount(backplane::Source::laneOutput(macros, 0), backplane::Destination::control(gain, 0)) == doctest::Approx(0.25f));
	// THE MACRO'S VALUE IS THE HOST'S PARAMETER (ids 0..7), so the rack is told it as the host tells it: 0.6.
	now.set(pr::Param::Macro1, 0.6f);
	now.settle(12);
	(void)now.runConstant(1.0f);
	CHECK(now.chainValue(gain) == doctest::Approx(expected).epsilon(1e-5)); // within 1e-5 of what the old build rendered
	CHECK(now.runConstant(1.0f).back() == doctest::Approx(expected).epsilon(1e-5));
}

TEST_CASE("macros in the lane, Rack: ids 0-7 drive the bound Macros 8's outputs, one store; a second Macros 8 a hand adds is an ordinary device") {
	Rig rig(false, true);
	const DeviceInstanceId gain = rig.seatChain(kGain, 1.0f);
	REQUIRE(rig.lane().chainLength() == 1);
	const DeviceInstanceId macros = firstLaneDevice(rig.lane());
	REQUIRE(isBoundMacros8(rig.lane(), macros));
	rig.chain().setRouteAmount(backplane::Source::laneOutput(macros, 2), backplane::Destination::control(gain, 0), 0.5f);
	for (size_t n = 0; n < mod::macros8::kMacroCount; ++n) {
		rig.set(static_cast<pr::Param>(static_cast<size_t>(pr::Param::Macro1) + n), 0.1f * static_cast<float>(n + 1));
	}
	rig.settle(12);
	(void)rig.runConstant(1.0f);
	// EVERY OUTPUT IS ITS PARAMETER'S VALUE (ids 0..7), by value — the knobs are the parameters.
	for (size_t n = 0; n < mod::macros8::kMacroCount; ++n) {
		const float* cell = rig.rack().lane()->engine().sourceCell(backplane::Source::output(macros, n));
		REQUIRE(cell != nullptr);
		CHECK(*cell == doctest::Approx(0.1f * static_cast<float>(n + 1)).epsilon(1e-6));
	}
	// AND A ROUTE FROM M3 MOVES A CHAIN CONTROL WITH IT: 1 + 0.5 · 0.3 · 8.
	CHECK(rig.chainValue(gain) == doctest::Approx(1.0f + 0.5f * 0.3f * spanOf(kGain, 0)).epsilon(1e-5));
	// A SECOND MACROS 8, added by hand, is bound to nothing: it keeps its own row whatever the parameters say.
	const DeviceInstanceId second = rig.lane().addDevice(mod::macros8::kTraits.tag);
	REQUIRE(second != kNoInstance);
	rig.lane().setField(second, 0, 0.25f);
	rig.settle(12);
	CHECK(rig.lane().fieldAt(second, mod::macros8::kBoundField) == 0.0f);
	const float* own = rig.rack().lane()->engine().sourceCell(backplane::Source::output(second, 0));
	REQUIRE(own != nullptr);
	CHECK(*own == doctest::Approx(0.25f).epsilon(1e-6));
}

TEST_CASE("lane prime: a fresh hosted rack's FIRST block already reads the lane's value on a chain control — the row resolved at the host's begin includes base + depth x value") {
	Rig rig(false, true);
	const DeviceInstanceId gain = rig.seatChain(kGain, 1.0f);
	const DeviceInstanceId macros = firstLaneDevice(rig.lane());
	REQUIRE(isBoundMacros8(rig.lane(), macros));
	rig.chain().setRouteAmount(backplane::Source::laneOutput(macros, 2), backplane::Destination::control(gain, 0), 0.5f);
	rig.set(static_cast<pr::Param>(static_cast<size_t>(pr::Param::Macro1) + 2), 0.3f);
	// NO SETTLE: the very first block, as a host's begin (`beginPerVoiceBlock`) and then the bus stage run it. The chain resolves its first piece at the begin.
	pr::kAudioOps.setFields(rig.mem, rig.fields.data(), rig.fields.size());
	REQUIRE(pr::kAudioOps.beginPerVoiceBlock != nullptr);
	(void)pr::kAudioOps.beginPerVoiceBlock(rig.mem);
	std::vector<float> l(kBlock, 1.0f);
	std::vector<float> r(kBlock, 1.0f);
	pr::kAudioOps.processStereo(rig.mem, l.data(), r.data(), static_cast<int>(l.size()));
	// THE RESOLVED ROW OF THAT FIRST PIECE, restated: 1 + 0.5 x 0.3 x the control's span (not the base 1, which a late hand-over leaves for a piece).
	const float want = 1.0f + 0.5f * 0.3f * spanOf(kGain, 0);
	CHECK(rig.chainValue(gain) == doctest::Approx(want).epsilon(1e-5));
	CHECK(l[0] == doctest::Approx(want).epsilon(1e-3)); // and the first sample is the modulated gain, not the base 1
}

TEST_CASE("macros in the lane: the bound flag rides the ROW road too — a lifted copy of the bound Macros 8 (copy, paste, duplicate, group) and its clip text read back bound, and the saved row keeps host id n driving knob n") {
	Rig rig(false, true);
	const DeviceInstanceId macros = firstLaneDevice(rig.lane());
	REQUIRE(isBoundMacros8(rig.lane(), macros));
	const std::array<DeviceInstanceId, 1> ids { macros };
	rack::Fragment lifted = rack::liftFragment(rig.lane(), ids);
	REQUIRE(lifted.size() == 1);
	const auto boundOf = [](const rack::Fragment& f) {
		for (const rack::RackPatch::Value& v : f.patch.device[0].values) {
			if (v.key == "bound") {
				return v.kind == rack::RackPatch::Value::Kind::Number ? v.number : (v.text == "On" ? 1.0f : 0.0f);
			}
		}
		return -1.0f;
	};
	CHECK(boundOf(lifted) == 1.0f);
	// THE CLIP TEXT (what Ctrl+C puts on the clipboard) reads back as the same row, bound still on.
	const std::optional<rack::Fragment> back = rack::fragmentOfClipText(rack::clipText(lifted));
	REQUIRE(back.has_value());
	REQUIRE(back->size() == 1);
	CHECK(boundOf(*back) == 1.0f);
	// AND THE HOST'S ID n STILL DRIVES KNOB n AFTER A SAVE AND A LOAD INTO A FRESH RACK (the body road, restated here beside the row road).
	rig.set(static_cast<pr::Param>(static_cast<size_t>(pr::Param::Macro1) + 4), 0.6f);
	rig.settle(8);
	const std::vector<uint8_t> saved = rig.save();
	REQUIRE_FALSE(saved.empty());
	Rig fresh(false, true);
	REQUIRE(fresh.load(saved));
	const DeviceInstanceId again = firstLaneDevice(fresh.lane());
	CHECK(isBoundMacros8(fresh.lane(), again));
	fresh.set(static_cast<pr::Param>(static_cast<size_t>(pr::Param::Macro1) + 4), 0.9f);
	fresh.settle(8);
	const float* cell = fresh.rack().lane()->engine().sourceCell(backplane::Source::output(again, 4));
	REQUIRE(cell != nullptr);
	CHECK(*cell == doctest::Approx(0.9f).epsilon(1e-6));
}

TEST_CASE("macros in the lane: a duplicate or a paste of the bound Macros 8 is an ordinary one — in the same lane, in another container's lane, in a chain — while an undo's put-back keeps the flag") {
	const auto lift = [](Rig& rig) {
		const DeviceInstanceId macros = firstLaneDevice(rig.lane());
		REQUIRE(isBoundMacros8(rig.lane(), macros));
		const std::array<DeviceInstanceId, 1> ids { macros };
		return rack::liftFragment(rig.lane(), ids);
	};
	const auto boundField = [](rack::RackBridge& bridge, DeviceInstanceId id) { return bridge.fieldAt(id, mod::macros8::kBoundField); };
	Rig a(false, true);
	Rig b(false, true);
	const DeviceInstanceId original = firstLaneDevice(a.lane());
	const rack::Fragment clip = lift(a);

	// (a) A DUPLICATE IN THE SAME LANE: the copy is ordinary, the original still binds, and the parameter drives the original's knob only.
	const rack::PlaceResult dup = rack::placeFragment(a.lane(), clip, 1, rack::PlaceIds::Fresh, false);
	REQUIRE(dup.placed.size() == 1);
	CHECK(boundField(a.lane(), dup.placed[0]) == 0.0f);
	CHECK(boundField(a.lane(), original) == 1.0f);
	a.set(static_cast<pr::Param>(static_cast<size_t>(pr::Param::Macro1) + 2), 0.7f);
	a.settle(8);
	const float* own = a.rack().lane()->engine().sourceCell(backplane::Source::output(original, 2));
	const float* copy = a.rack().lane()->engine().sourceCell(backplane::Source::output(dup.placed[0], 2));
	REQUIRE(own != nullptr);
	REQUIRE(copy != nullptr);
	CHECK(*own == doctest::Approx(0.7f).epsilon(1e-6));
	CHECK(*copy != doctest::Approx(0.7f)); // it keeps its own row, not the container's parameter

	// (b) A PASTE INTO ANOTHER CONTAINER'S LANE, which has its own bound one: the paste is ordinary there too.
	const DeviceInstanceId theirs = firstLaneDevice(b.lane());
	const rack::PlaceResult pasted = rack::placeFragment(b.lane(), clip, 1, rack::PlaceIds::Fresh, false);
	REQUIRE(pasted.placed.size() == 1);
	CHECK(boundField(b.lane(), pasted.placed[0]) == 0.0f);
	CHECK(boundField(b.lane(), theirs) == 1.0f);

	// (c) A PASTE INTO A CHAIN (no container's parameters behind it): ordinary, so its knobs and its output agree.
	b.seatChain(kGain, 1.0f);
	const rack::PlaceResult inChain = rack::placeFragment(b.chain(), clip, 1, rack::PlaceIds::Fresh, false);
	REQUIRE(inChain.placed.size() == 1);
	CHECK(boundField(b.chain(), inChain.placed[0]) == 0.0f);

	// AN UNDO'S PUT-BACK (a delete undone, `Keep` ids) is the same device again: bound.
	const std::array<DeviceInstanceId, 1> ids { original };
	REQUIRE(rack::removeFragmentDevices(a.lane(), ids) == 1);
	a.lane().drain();
	const rack::PlaceResult back = rack::placeFragment(a.lane(), clip, rack::kOriginalPositions, rack::PlaceIds::Keep, true);
	REQUIRE(back.placed.size() == 1);
	CHECK(boundField(a.lane(), back.placed[0]) == 1.0f);
}

TEST_CASE("macros in the lane, Rack: a deleted Macros 8 stays deleted through save and load, the parameters keep their values and move nothing, and a re-added one is not bound") {
	Rig rig(false, true);
	const DeviceInstanceId gain = rig.seatChain(kGain, 1.0f);
	const DeviceInstanceId macros = firstLaneDevice(rig.lane());
	rig.chain().setRouteAmount(backplane::Source::laneOutput(macros, 0), backplane::Destination::control(gain, 0), 0.5f);
	rig.lane().removeDevice(macros);
	rig.set(pr::Param::Macro1, 0.9f);
	rig.settle(12);
	(void)rig.runConstant(1.0f);
	// THE PARAMETER KEEPS ITS VALUE (it is the host's, in the fields) AND NOTHING AUDIBLE MOVES: the route from the deleted device is gone with it.
	CHECK(rig.fields[static_cast<size_t>(pr::Param::Macro1)] == 0.9f);
	CHECK(rig.lane().chainLength() == 0);
	CHECK(rig.chainValue(gain) == doctest::Approx(1.0f).epsilon(1e-6));
	// SAVED AND LOADED, THE LANE STAYS EMPTY: a version-5 body with no lane document is a deleted Macros 8, not an old rack.
	const std::vector<uint8_t> saved = rig.save();
	CHECK(laneBytesOf(saved) == 0);
	Rig back(false, true);
	REQUIRE(back.load(saved));
	CHECK(back.lane().chainLength() == 0);
	// A MACROS 8 PUT BACK FROM THE MENU is an ordinary one (bound off): it does not take the parameters up again. Decision: no rebinding.
	const DeviceInstanceId again = back.lane().addDevice(mod::macros8::kTraits.tag);
	REQUIRE(again != kNoInstance);
	CHECK(back.lane().fieldAt(again, mod::macros8::kBoundField) == 0.0f);
}

TEST_CASE("macros in the lane, Rack: the bound Macros 8 saves and loads with its flag, and a body round-trips equal") {
	Rig a(false, true);
	(void)a.seatChain(kGain, 2.0f);
	const DeviceInstanceId macros = firstLaneDevice(a.lane());
	a.lane().setField(macros, mod::macros::bipolarField(mod::macros8::kMacroCount, 3), 1.0f);
	const std::vector<uint8_t> saved = a.save();
	CHECK(laneBytesOf(saved) > 0);
	Rig b;
	REQUIRE(b.load(saved));
	REQUIRE(b.lane().chainLength() == 1);
	const DeviceInstanceId loaded = firstLaneDevice(b.lane());
	CHECK(loaded == macros);
	CHECK(isBoundMacros8(b.lane(), loaded));
	CHECK(b.lane().fieldAt(loaded, mod::macros::bipolarField(mod::macros8::kMacroCount, 3)) == 1.0f);
	CHECK(b.save() == saved);
}

TEST_CASE("macros in the lane, Chain: a fresh Chain holds exactly one bound Macros 8; an old document's polarity and route are migrated, and ids 0-7 drive its outputs") {
	// A FRESH CHAIN, preload kept: the ChainRig above empties the lane, so this builds the device itself.
	const device::AudioOps& ops = rack::kDeviceAudioOps;
	void* mem = ::operator new(ops.stateBytes, std::align_val_t { ops.stateAlign });
	ops.construct(mem);
	rack::kDeviceContainerOps.adopt(mem, kProbes);
	ops.prepare(mem, kRate, 4096);
	rack::InnerChain* lane = rack::chainLaneOf(mem);
	REQUIRE(lane != nullptr);
	REQUIRE(lane->bridge()->chainLength() == 1);
	CHECK(isBoundMacros8(*lane->bridge(), firstLaneDevice(*lane->bridge())));
	ops.destruct(mem);
	::operator delete(mem, std::align_val_t { ops.stateAlign });

	// AN OLD DOCUMENT: macro 1 bipolar and a route from it, no `macrosInLane` member.
	ChainRig old;
	const DeviceInstanceId gain = old.chain().addDevice(kGain.traits.tag);
	old.chain().setField(gain, 0, 2.0f);
	old.chain().setMacroBipolar(0, true);
	old.chain().setRouteAmount(backplane::Source::core(0), backplane::Destination::control(gain, 0), 0.25f);
	std::vector<uint8_t> doc = old.save();
	std::string text(doc.begin(), doc.end());
	const size_t at = text.find("\"macrosInLane\"");
	REQUIRE(at != std::string::npos);
	text.erase(text.rfind(',', at), text.find("true", at) + 4 - text.rfind(',', at)); // the member out: the document as the old build wrote it
	doc.assign(text.begin(), text.end());

	ChainRig now;
	REQUIRE(now.load(doc));
	REQUIRE(now.lane().chainLength() == 1);
	const DeviceInstanceId macros = firstLaneDevice(now.lane());
	REQUIRE(isBoundMacros8(now.lane(), macros));
	CHECK(now.lane().fieldAt(macros, mod::macros::bipolarField(mod::macros8::kMacroCount, 0)) == 1.0f);
	CHECK(now.chain().routeAmount(backplane::Source::core(0), backplane::Destination::control(gain, 0)) == 0.0f);
	CHECK(now.chain().routeAmount(backplane::Source::laneOutput(macros, 0), backplane::Destination::control(gain, 0)) == doctest::Approx(0.25f));
	now.fields[static_cast<size_t>(composite::Param::Macro1)] = 0.6f;
	now.settle(12);
	(void)now.runConstant(1.0f);
	CHECK(now.runConstant(1.0f).back() == doctest::Approx(2.0f + 0.25f * (2.0f * 0.6f - 1.0f) * spanOf(kGain, 0)).epsilon(1e-5));
	// SAVED AGAIN, IT CARRIES THE MEMBER, so it is not migrated twice.
	CHECK(hasText(now.save(), "macrosInLane"));
}

//------------------------------------------------------------------------------------------------//
// A LANE MUST NOT TURN THE HOST'S "ARE MY HOLDERS ON" QUESTION INTO A CRASH                         //
//------------------------------------------------------------------------------------------------//

TEST_CASE("lane gate: once a Rack has a lane device, a chain's `containersEnabled` still asks the host it was made for (a card's dimming asks it every tick)") {
	Rig rig(true);
	FakeHost& host = rig.host;
	device::OuterGate gate;
	gate.host = &host;
	gate.self = 7;
	gate.upstream = &fakeUpstream;
	gate.holdersEnabled = &fakeHoldersEnabled;
	rig.rack().setOuterGate(gate);
	(void)rig.seatChain(kGain, 1.0f);
	(void)rig.seatLane(kHeld, 0.5f); // the lane exists: the chain's gate now stands between the chain and its host
	host.holdersOn = true;
	CHECK(rig.chain().containersEnabled());
	host.holdersOn = false;
	CHECK_FALSE(rig.chain().containersEnabled()); // the host's answer, not a pointer read as the wrong thing
}

TEST_CASE("lane gate: the same for a Chain device") {
	ChainRig rig;
	FakeHost host;
	device::OuterGate gate;
	gate.host = &host;
	gate.self = 7;
	gate.upstream = &fakeUpstream;
	gate.holdersEnabled = &fakeHoldersEnabled;
	rack::kDeviceContainerOps.setOuterGate(rig.mem, gate);
	(void)rig.chain().addDevice(kGain.traits.tag);
	(void)rig.lane().addDevice(kHeld.traits.tag);
	host.holdersOn = true;
	CHECK(rig.chain().containersEnabled());
	host.holdersOn = false;
	CHECK_FALSE(rig.chain().containersEnabled());
}

TEST_CASE("bound Macros 8 in the synth's strip: the strip engine reads the macro host parameters — every knob's published output is its parameter's value, an unbound one is not") {
	namespace m8 = mod::macros8;
	ParamSet params;
	Synth synth { params };
	ParamBridge bridge;
	synth.activate(kRate, 4096);
	synth.setCatalogue(hostCatalogue());
	synth.setOuterGateMaker(&rack::ChainRecord::gateOver, &bridge.chainRecord());
	const size_t boundSlot = bridge.addRackDevice(m8::kTraits.tag);
	const size_t plainSlot = bridge.addRackDevice(m8::kTraits.tag);
	REQUIRE(boundSlot < kMaxRackSlots);
	REQUIRE(plainSlot < kMaxRackSlots);
	const DeviceInstanceId bound = bridge.rackDeviceAt(boundSlot);
	const DeviceInstanceId plain = bridge.rackDeviceAt(plainSlot);
	bridge.setDeviceControl(bound, m8::kBoundField, 1.0f);
	bridge.setDeviceControl(plain, 4, 0.5f); // the unbound one's own knob 5
	const auto provision = [&] {
		publishEditorLanes(bridge, params, synth);
		(void)synth.provisionDevices(bridge.chainState(), bridge.publishedChains().sequence(), &bridge.fxBodies());
	};
	std::vector<float> l(64, 0.0f);
	std::vector<float> r(64, 0.0f);
	provision();
	for (int i = 0; i < 4; ++i) {
		synth.render(l.data(), r.data(), 64);
	}
	// THE HOST'S PARAMETERS, as a host writes them (ids pinned by number); eight values of the test's own.
	const double hosted[8] = { 0.9, 0.7, 0.55, 0.4, 0.31, 0.2, 0.13, 0.05 };
	for (size_t n = 0; n < 8; ++n) {
		params.setBase(static_cast<clap_id>(hostMacroParam(n)), hosted[n]);
	}
	provision();
	for (int i = 0; i < 6; ++i) {
		synth.render(l.data(), r.data(), 64);
	}
	for (size_t n = 0; n < 8; ++n) {
		CAPTURE(n);
		CHECK(synth.laneForTest().publishedOutputOf(bound, n) == doctest::Approx(static_cast<float>(hosted[n])).epsilon(1e-6));
	}
	// THE UNBOUND MACROS 8 KEEPS ITS OWN ROW: knob 5 is 0.5, not the parameter's 0.31; and the rest are its defaults (0).
	CHECK(synth.laneForTest().publishedOutputOf(plain, 4) == doctest::Approx(0.5f).epsilon(1e-6));
	CHECK(synth.laneForTest().publishedOutputOf(plain, 0) == 0.0f);
}

namespace {

/// A HELD NOTE THROUGH A FILTER IN THE FX LANE whose Cutoff a macro moves, the macro's HOST PARAMETER automated in a ramp that steps every 16 samples (the
/// way a host's events slice a block). `bound`: the macro is a hand-placed bound Macros 8's knob 1 (S1's road); else it is the built-in header macro 1. Left channel.
std::vector<float> macroRampIntoCutoff(bool bound) {
	namespace m8 = mod::macros8;
	ParamSet params;
	Synth synth { params };
	ParamBridge bridge;
	bridge.setBuiltInMacroRoutesAllowed(true); // the unbound arm is the built-in header macro 1, the placeholder a bridge not adopted still offers
	synth.activate(kRate, 4096);
	params.setBase(static_cast<clap_id>(ParamId::VoiceLevel), 1.0);
	synth.setCatalogue(hostCatalogue());
	synth.setOuterGateMaker(&rack::ChainRecord::gateOver, &bridge.chainRecord());
	const size_t filterSlot = bridge.addFxDevice(fx::filter::kTraits.tag);
	REQUIRE(filterSlot < kMaxFxSlots);
	bridge.refresh();
	const DeviceInstanceId filter = bridge.fxDeviceAt(filterSlot);
	bridge.setDeviceControl(filter, static_cast<size_t>(fx::filter::kDescriptor.traits.perVoiceControl), 0.0f);
	bridge.setDeviceControl(filter, static_cast<size_t>(fx::filter::Param::Cutoff), 8.0f);
	backplane::Source source = backplane::Source::core(0);
	if (bound) {
		const size_t slot = bridge.addRackDevice(m8::kTraits.tag);
		REQUIRE(slot < kMaxRackSlots);
		const DeviceInstanceId macros = bridge.rackDeviceAt(slot);
		bridge.setDeviceControl(macros, m8::kBoundField, 1.0f);
		source = backplane::Source::output(macros, 0);
	}
	const backplane::Destination cutoff = backplane::Destination::control(filter, static_cast<size_t>(fx::filter::Param::Cutoff));
	bridge.setRouteAmount(source, cutoff, 0.6f);
	REQUIRE(bridge.routeAmount(source, cutoff) == 0.6f);
	const auto provision = [&] {
		publishEditorLanes(bridge, params, synth);
		(void)synth.provisionDevices(bridge.chainState(), bridge.publishedChains().sequence(), &bridge.fxBodies());
	};
	std::vector<float> l(16, 0.0f);
	std::vector<float> r(16, 0.0f);
	provision();
	for (int i = 0; i < 16; ++i) {
		synth.render(l.data(), r.data(), 16);
	}
	synth.noteOn(0, 48, 1, 0.8);
	for (int i = 0; i < 64; ++i) {
		synth.render(l.data(), r.data(), 16); // the attack and the first ticks, macro at rest
	}
	std::vector<float> out;
	constexpr int kChunks = 600; // 9600 samples: the ramp is 0 -> 1 over the first 500 chunks
	for (int k = 0; k < kChunks; ++k) {
		params.setBase(static_cast<clap_id>(ParamId::Macro1), std::min(1.0, static_cast<double>(k) / 500.0));
		synth.render(l.data(), r.data(), 16);
		out.insert(out.end(), l.begin(), l.end());
	}
	return out;
}

} // namespace

TEST_CASE("MEASURE: a host-automated macro ramp into a filter's cutoff — the bound Macros 8's output against the built-in macro: samples of arrival and the worst per-sample difference") {
	const std::vector<float> builtIn = macroRampIntoCutoff(false);
	const std::vector<float> bound = macroRampIntoCutoff(true);
	REQUIRE(builtIn.size() == bound.size());
	double peak = 0.0;
	double worst = 0.0;
	for (size_t i = 0; i < builtIn.size(); ++i) {
		peak = std::max(peak, static_cast<double>(std::fabs(builtIn[i])));
		worst = std::max(worst, static_cast<double>(std::fabs(builtIn[i] - bound[i])));
	}
	REQUIRE(peak > 0.02);
	// THE ARRIVAL: the integer lag (the bound road's output delayed by `lag` samples) that makes the two most alike, over the whole ramp.
	int bestLag = 0;
	double bestError = 1.0e30;
	double worstAtBest = 0.0;
	for (int lag = -160; lag <= 160; ++lag) {
		double error = 0.0;
		double w = 0.0;
		for (size_t i = 200; i + 200 < builtIn.size(); ++i) {
			const double d = std::fabs(static_cast<double>(builtIn[i]) - static_cast<double>(bound[static_cast<size_t>(static_cast<int64_t>(i) + lag)]));
			error += d;
			w = std::max(w, d);
		}
		if (error < bestError) {
			bestError = error;
			bestLag = lag;
			worstAtBest = w;
		}
	}
	MESSAGE("MEASURE macro ramp into cutoff, 16-sample steps: peak " << peak << ", worst per-sample difference at lag 0 " << worst << " (" << 100.0 * worst / peak
	        << "% of peak); best lag " << bestLag << " samples (bound output read at i + lag matches built-in at i), worst difference at that lag " << worstAtBest
	        << " (" << 100.0 * worstAtBest / peak << "% of peak)");
	// THE CLAIM THE PLAN MADE (decision (b)): the bound road may be up to ONE control tick late, never more, and never early.
	CHECK(bestLag >= 0);
	CHECK(bestLag <= 64);
}
