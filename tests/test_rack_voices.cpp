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
#include "test_heap.h"
#include "doctest.h"
#include "portable_aligned_alloc.h"

#include "backplane/axes.h"
#include "backplane/block_context.h"
#include "rack/rack_axes.h"
#include "rack/rack_engine.h"
#include "rack_endpoints.h"

#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <new>
#include <vector>

// THE RACK ENGINE RUNS FEATHERS' PER-VOICE ARRANGEMENT ITSELF — step 1 of moving the fx lane onto it.
//
// Feathers renders a device whose Poly switch is on INSIDE EACH VOICE before the sum, and every other
// device once on the summed bus. That lived on a second runner (`FxRunner`'s per-voice instance), which
// is one of the reasons the lane and the rack were two chains. These cases pin the engine's own version:
// an instance per voice beside the bus instance, living and dying on the same road as the bus one, run in
// chain order, flipped without rebuilding.
//
// EVERY ASSERTION READS A VALUE — which instance ran, what note it was told, what number came out — never
// "the output differs", which a partial fault survives.

using namespace feathers;
using rack::RackEngine;

//------------------------------------------------------------------------------------------------//
// THE ALLOCATION PROBE — counting only when armed, frees as well as allocations, because the drain  //
// may do neither.                                                                                    //
//------------------------------------------------------------------------------------------------//

namespace {

struct Allocs {
	bool armed = false;
	size_t allocations = 0;
	size_t frees = 0;
};
Allocs allocs;

void* countedAlloc(size_t bytes, size_t align) {
	if (allocs.armed) {
		++allocs.allocations;
	}
	// An aligned request may ask for less than a pointer: see portable_aligned_alloc.h.
	void* p = feathers::test::portableAlignedAlloc(bytes, align);
	if (p == nullptr) {
		throw std::bad_alloc {};
	}
	return p;
}

void countedFree(void* p) noexcept {
	if (p != nullptr && allocs.armed) {
		++allocs.frees;
	}
	feathers::test::heapFree(p);
}

} // namespace

void* operator new(size_t bytes) { return countedAlloc(bytes, alignof(std::max_align_t)); }
void* operator new[](size_t bytes) { return countedAlloc(bytes, alignof(std::max_align_t)); }
void* operator new(size_t bytes, std::align_val_t align) {
	return countedAlloc(bytes, static_cast<size_t>(align));
}
void* operator new[](size_t bytes, std::align_val_t align) {
	return countedAlloc(bytes, static_cast<size_t>(align));
}
void operator delete(void* p) noexcept { countedFree(p); }
void operator delete[](void* p) noexcept { countedFree(p); }
void operator delete(void* p, size_t) noexcept { countedFree(p); }
void operator delete[](void* p, size_t) noexcept { countedFree(p); }
void operator delete(void* p, std::align_val_t) noexcept { countedFree(p); }
void operator delete[](void* p, std::align_val_t) noexcept { countedFree(p); }
void operator delete(void* p, size_t, std::align_val_t) noexcept { countedFree(p); }
void operator delete[](void* p, size_t, std::align_val_t) noexcept { countedFree(p); }
#include "nothrow_new_forwarding.h"

namespace {

//------------------------------------------------------------------------------------------------//
// THE PROBE — a device whose every effect is a number a case can read.                              //
//------------------------------------------------------------------------------------------------//

int gConstructed = 0;
int gDestructed = 0;

/// y = x * gain + offset, and it remembers what it was told. `tail` stands in for a delay line: it is
/// what a reset clears and what a flip must not replay.
struct Probe {
	float poly = 0.0f;
	float gain = 1.0f;
	float offset = 0.0f;
	float pitch = -1.0f;
	bool gate = false;
	double rate = 0.0;
	int processed = 0;
	int resets = 0;
	float tail = 0.0f;
	/// A HAND'S BLOCK (`device::HandBlock`), pulled by the engine into every instance, bus and voices alike.
	device::HandBlock<2> hand;
	device::HandBlockCopy<2> handCopy;
	std::array<float, 2> handScratch {};
};

Probe& probeAt(void* storage) { return *static_cast<Probe*>(storage); }

void run(Probe& p, float* x, int frames) {
	for (int i = 0; i < frames; ++i) {
		x[i] = x[i] * p.gain + p.offset;
		p.tail = x[i];
	}
}

constexpr device::AudioOps kProbeOps {
	.stateBytes = sizeof(Probe),
	.stateAlign = alignof(Probe),
	.construct = [](void* s) {
		new (s) Probe {};
		++gConstructed;
	},
	.destruct = [](void* s) {
		static_cast<Probe*>(s)->~Probe();
		++gDestructed;
	},
	.prepare = [](void* s, double rate, int) { probeAt(s).rate = rate; },
	.reset = [](void* s) {
		probeAt(s).tail = 0.0f;
		++probeAt(s).resets;
	},
	.setSlot = nullptr,
	.setFields = [](void* s, const float* f, size_t n) {
		Probe& p = probeAt(s);
		p.poly = n > 0 ? f[0] : 0.0f;
		p.gain = n > 1 ? f[1] : 1.0f;
		p.offset = n > 2 ? f[2] : 0.0f;
	},
	.setNoteContext = [](void* s, const device::NoteContext& note) {
		probeAt(s).pitch = note.pitchSemitones;
		probeAt(s).gate = note.gate;
	},
	.processStereo = [](void* s, float* l, float* r, int frames) {
		Probe& p = probeAt(s);
		run(p, l, frames);
		run(p, r, frames);
		++p.processed;
	},
	.processMono = [](void* s, float* mono, int frames) {
		Probe& p = probeAt(s);
		run(p, mono, frames);
		++p.processed;
	},
	.pullHandBlocks = [](void* s, const void* source) {
		(void)probeAt(s).handCopy.pull(static_cast<const Probe*>(source)->hand, probeAt(s).handScratch);
	},
};

constexpr std::array<device::ParamDesc, 3> kProbeParams { {
	{ "poly", "Poly", 0.0, 1.0, 0.0, true, device::Unit::Number, {}, /*modulatable=*/true },
	{ "gain", "Gain", 0.0, 8.0, 1.0, false, device::Unit::Number, {} },
	{ "offset", "Offset", -100.0, 100.0, 0.0, false, device::Unit::Number, {} },
} };

/// A DEVICE WITH A PER-VOICE ROAD: its control 0 is the Poly switch.
const device::Descriptor kPoly {
	.traits = { .tag = "prbV", .name = "Probe V", .hasCard = false, .hasExpanded = false,
	            .perVoiceControl = 0 },
	.params = kProbeParams,
	.outputs = {},
	.audio = &kProbeOps,
};

/// THE SAME DEVICE WITH NO PER-VOICE ROAD — its control 0 is a setting and nothing more.
const device::Descriptor kBus {
	.traits = { .tag = "prbB", .name = "Probe B", .hasCard = false, .hasExpanded = false,
	            .perVoiceControl = -1 },
	.params = kProbeParams,
	.outputs = {},
	.audio = &kProbeOps,
};

bool applyProbeHand(void* s, size_t index, const float* in, size_t n) {
	if (index != 0 || n != 2) {
		return false;
	}
	probeAt(s).hand.write(in, n);
	return true;
}
constexpr device::StateBlockDesc kHandBlocks[] = { { .key = "hand", .floats = 2, .handEdited = true } };
constexpr device::StateOps kHandState { .blocks = kHandBlocks, .apply = &applyProbeHand };
/// THE PER-VOICE DEVICE WITH A HAND'S BLOCK.
const device::Descriptor kPolyHand {
	.traits = { .tag = "prbH", .name = "Probe H", .hasCard = false, .hasExpanded = false, .perVoiceControl = 0 },
	.params = kProbeParams,
	.outputs = {},
	.audio = &kProbeOps,
	.state = &kHandState,
};

//------------------------------------------------------------------------------------------------//
// A TEST-ONLY SOURCE DEVICE — a fixed sine at the note's pitch, no input.                          //
//------------------------------------------------------------------------------------------------//

struct Sine {
	double phase = 0.0;
	double rate = 48000.0;
	float pitch = -1.0f;
	bool gate = false;
	int processed = 0;
	int resets = 0;
};

Sine& sineAt(void* s) { return *static_cast<Sine*>(s); }

constexpr device::AudioOps kSineOps {
	.stateBytes = sizeof(Sine),
	.stateAlign = alignof(Sine),
	.construct = [](void* s) { new (s) Sine {}; },
	.destruct = [](void* s) { static_cast<Sine*>(s)->~Sine(); },
	.prepare = [](void* s, double rate, int) { sineAt(s).rate = rate; },
	.reset = [](void* s) {
		sineAt(s).phase = 0.0;
		++sineAt(s).resets;
	},
	.setSlot = nullptr,
	.setFields = [](void*, const float*, size_t) {},
	.setNoteContext = [](void* s, const device::NoteContext& note) {
		sineAt(s).pitch = note.pitchSemitones;
		sineAt(s).gate = note.gate;
	},
	.processStereo = [](void* s, float* l, float* r, int frames) {
		// THE INPUT IS OVERWRITTEN: a source has none.
		Sine& v = sineAt(s);
		const double hz = 440.0 * std::exp2((static_cast<double>(v.pitch) - 69.0) / 12.0);
		for (int i = 0; i < frames; ++i) {
			const auto x = static_cast<float>(std::sin(v.phase));
			l[i] = x;
			r[i] = x;
			v.phase += 2.0 * 3.14159265358979323846 * hz / v.rate;
		}
		++v.processed;
	},
	.processMono = [](void* s, float* mono, int frames) {
		Sine& v = sineAt(s);
		const double hz = 440.0 * std::exp2((static_cast<double>(v.pitch) - 69.0) / 12.0);
		for (int i = 0; i < frames; ++i) {
			mono[i] = static_cast<float>(std::sin(v.phase));
			v.phase += 2.0 * 3.14159265358979323846 * hz / v.rate;
		}
		++v.processed;
	},
};

/// A SOURCE: no Poly switch, one instance per voice whenever the host has voices.
const device::Descriptor kSine {
	.traits = { .tag = "tsin", .name = "Test sine", .hasCard = false, .hasExpanded = false, .source = true },
	.params = {},
	.outputs = {},
	.audio = &kSineOps,
};

/// A GENERATOR WITH A PER-VOICE ROAD: the Probe's arithmetic (y = x * gain + offset: gain 1 adds its offset to what it is handed, gain 0 makes the offset out of nothing), declared `generator`.
const device::Descriptor kGenerator {
	.traits = { .tag = "prbG", .name = "Probe G", .hasCard = false, .hasExpanded = false,
	            .perVoiceControl = 0, .generator = true },
	.params = kProbeParams,
	.outputs = {},
	.audio = &kProbeOps,
};

const device::Descriptor* findProbe(void*, const char* tag) {
	if (device::sameTag(tag, kGenerator.traits.tag)) {
		return &kGenerator;
	}
	if (device::sameTag(tag, kSine.traits.tag)) {
		return &kSine;
	}
	if (device::sameTag(tag, kPoly.traits.tag)) {
		return &kPoly;
	}
	if (device::sameTag(tag, kPolyHand.traits.tag)) {
		return &kPolyHand;
	}
	if (device::sameTag(tag, kBus.traits.tag)) {
		return &kBus;
	}
	return nullptr;
}

const device::Catalogue kProbes { nullptr, &findProbe };

Probe& busOf(const RackEngine& e, size_t lane) {
	return probeAt(e.slotAtLane(lane).storage.get());
}

Probe& voiceOf(const RackEngine& e, size_t lane, size_t voice) {
	return probeAt(e.slotAtLane(lane).voices.at(voice).get());
}

device::NoteContext noteAt(float pitch) {
	device::NoteContext n;
	n.pitchSemitones = pitch;
	n.gate = true;
	return n;
}

constexpr int kFrames = 8;
const backplane::BlockContext kBlock = backplane::unknownBlock();

} // namespace

TEST_CASE("a rack with voices builds an instance per voice for a device with a per-voice road, and "
          "none for one without") {
	RackEngine e { rack::kRackAxes, kProbes };
	e.setVoices(4);
	e.prepare(48000.0, 4096);
	const size_t poly = e.addDevice("prbV");
	const size_t bus = e.addDevice("prbB");
	REQUIRE(poly != RackEngine::kNoSlot);
	REQUIRE(bus != RackEngine::kNoSlot);
	CHECK(e.slotAtLane(poly).voices.size() == 4);
	CHECK(e.slotAtLane(bus).voices.empty());
	// AND EVERY ONE OF THEM PREPARED AT THE RATE THE BUS ONE WAS — a voice instance built without a
	// step the bus one had would run at a rate of zero.
	for (size_t v = 0; v < 4; ++v) {
		CHECK(voiceOf(e, poly, v).rate == 48000.0);
	}
	e.prepare(96000.0, 4096);
	CHECK(busOf(e, poly).rate == 96000.0);
	for (size_t v = 0; v < 4; ++v) {
		CHECK(voiceOf(e, poly, v).rate == 96000.0);
	}
}

TEST_CASE("a rack with no voices runs a Poly device on the bus") {
	// THE STANDALONE RACK: no voices, so the switch is a setting and the device runs once on the sum.
	RackEngine e { rack::kRackAxes, kProbes };
	e.prepare(48000.0, 4096);
	const size_t lane = e.addDevice("prbV");
	REQUIRE(lane != RackEngine::kNoSlot);
	e.setField(lane, 0, 1.0f); // Poly on
	e.setField(lane, 1, 3.0f);
	CHECK(e.slotAtLane(lane).voices.empty());

	std::array<float, kFrames> l {};
	std::array<float, kFrames> r {};
	l.fill(0.5f);
	r.fill(0.25f);
	e.processStereo(l.data(), r.data(), kFrames, kBlock);
	CHECK_FALSE(e.polyForTest(lane));
	CHECK(busOf(e, lane).processed == 1);
	CHECK(l[kFrames - 1] == doctest::Approx(1.5f));
	CHECK(r[kFrames - 1] == doctest::Approx(0.75f));
}

TEST_CASE("Poly on: each voice runs its own instance with its own note, and the bus instance does "
          "not run") {
	RackEngine e { rack::kRackAxes, kProbes };
	e.setVoices(3);
	e.prepare(48000.0, 4096);
	const size_t lane = e.addDevice("prbV");
	REQUIRE(lane != RackEngine::kNoSlot);
	e.setField(lane, 0, 1.0f);
	e.setField(lane, 1, 2.0f);

	std::array<float, kFrames> voice0 {};
	std::array<float, kFrames> voice2 {};
	std::array<float, kFrames> busL {};
	std::array<float, kFrames> busR {};
	voice0.fill(1.0f);
	voice2.fill(0.25f);
	busL.fill(0.5f);
	busR.fill(0.5f);

	e.beginBlock(kFrames, kBlock);
	e.processVoice(0, voice0.data(), nullptr, kFrames, noteAt(60.0f));
	e.processVoice(2, voice2.data(), nullptr, kFrames, noteAt(72.0f));
	e.processBus(busL.data(), busR.data(), kFrames);
	e.endBlock();

	CHECK(e.polyForTest(lane));
	CHECK(e.anyPerVoice());
	// WHICH INSTANCE RAN, AND WHAT IT WAS TOLD.
	CHECK(voiceOf(e, lane, 0).processed == 1);
	CHECK(voiceOf(e, lane, 0).pitch == 60.0f);
	CHECK(voiceOf(e, lane, 2).processed == 1);
	CHECK(voiceOf(e, lane, 2).pitch == 72.0f);
	CHECK(voiceOf(e, lane, 1).processed == 0);
	CHECK(busOf(e, lane).processed == 0);
	// AND THE SETTINGS REACHED EVERY VOICE, including the one that did not sound.
	CHECK(voiceOf(e, lane, 1).gain == 2.0f);
	// WHAT CAME OUT — the mono road, since the voice handed no right channel.
	CHECK(voice0[kFrames - 1] == doctest::Approx(2.0f));
	CHECK(voice2[kFrames - 1] == doctest::Approx(0.5f));
	// THE BUS WAS NOT TOUCHED BY A DEVICE THAT RAN INSIDE THE VOICES.
	CHECK(busL[kFrames - 1] == 0.5f);
	CHECK(busR[kFrames - 1] == 0.5f);
}

TEST_CASE("Poly off: the bus instance runs and the voices do not") {
	RackEngine e { rack::kRackAxes, kProbes };
	e.setVoices(2);
	e.prepare(48000.0, 4096);
	const size_t lane = e.addDevice("prbV");
	REQUIRE(lane != RackEngine::kNoSlot);
	e.setField(lane, 1, 4.0f);

	std::array<float, kFrames> voice {};
	std::array<float, kFrames> busL {};
	std::array<float, kFrames> busR {};
	voice.fill(1.0f);
	busL.fill(0.5f);
	busR.fill(0.25f);

	e.beginBlock(kFrames, kBlock);
	e.processVoice(0, voice.data(), nullptr, kFrames, noteAt(60.0f));
	e.processBus(busL.data(), busR.data(), kFrames);
	e.endBlock();

	CHECK_FALSE(e.polyForTest(lane));
	CHECK_FALSE(e.anyPerVoice());
	CHECK(voiceOf(e, lane, 0).processed == 0);
	CHECK(busOf(e, lane).processed == 1);
	CHECK(voice[kFrames - 1] == 1.0f);
	CHECK(busL[kFrames - 1] == doctest::Approx(2.0f));
	CHECK(busR[kFrames - 1] == doctest::Approx(1.0f));
}

TEST_CASE("the voice pass runs the per-voice devices in chain order, and the bus pass the rest") {
	// A → B → C, where A and C run per voice and B has no per-voice road. y = x·gain + offset does not
	// commute, so the ORDER is in the number: A then C gives (x·2)+10; C then A would give (x+10)·2.
	RackEngine e { rack::kRackAxes, kProbes };
	e.setVoices(1);
	e.prepare(48000.0, 4096);
	const size_t a = e.addDevice("prbV");
	const size_t b = e.addDevice("prbB");
	const size_t c = e.addDevice("prbV");
	REQUIRE(c != RackEngine::kNoSlot);
	e.setField(a, 0, 1.0f);
	e.setField(a, 1, 2.0f);
	e.setField(b, 2, 1.0f); // B adds one, on the bus
	e.setField(c, 0, 1.0f);
	e.setField(c, 2, 10.0f);

	std::array<float, kFrames> voice {};
	std::array<float, kFrames> busL {};
	std::array<float, kFrames> busR {};
	voice.fill(3.0f);
	e.beginBlock(kFrames, kBlock);
	e.processVoice(0, voice.data(), nullptr, kFrames, noteAt(60.0f));
	// THE HOST SUMS THE VOICES INTO THE BUS — one voice, so the sum is the voice.
	busL = voice;
	busR = voice;
	e.processBus(busL.data(), busR.data(), kFrames);
	e.endBlock();

	CHECK(voice[kFrames - 1] == doctest::Approx(16.0f)); // (3·2)+10
	CHECK(busL[kFrames - 1] == doctest::Approx(17.0f));  // + 1 from B, after the sum
	CHECK(busOf(e, b).processed == 1);
	CHECK(voiceOf(e, a, 0).processed == 1);
	CHECK(voiceOf(e, c, 0).processed == 1);

	// AND A REORDER IS A DIFFERENT NUMBER — C before A: (3+10)·2.
	REQUIRE(e.moveDevice(e.positionOfLane(c), 0).has_value());
	voice.fill(3.0f);
	e.beginBlock(kFrames, kBlock);
	e.processVoice(0, voice.data(), nullptr, kFrames, noteAt(60.0f));
	e.processBus(busL.data(), busR.data(), kFrames);
	e.endBlock();
	CHECK(voice[kFrames - 1] == doctest::Approx(26.0f));
}

TEST_CASE("flipping Poly resets the instances that stop being responsible, and only those") {
	RackEngine e { rack::kRackAxes, kProbes };
	e.setVoices(2);
	e.prepare(48000.0, 4096);
	const size_t lane = e.addDevice("prbV");
	REQUIRE(lane != RackEngine::kNoSlot);

	std::array<float, kFrames> voice {};
	std::array<float, kFrames> busL {};
	std::array<float, kFrames> busR {};
	const auto block = [&](bool poly) {
		e.setField(lane, 0, poly ? 1.0f : 0.0f);
		voice.fill(1.0f);
		busL.fill(1.0f);
		busR.fill(1.0f);
		e.beginBlock(kFrames, kBlock);
		e.processVoice(0, voice.data(), nullptr, kFrames, noteAt(60.0f));
		e.processVoice(1, voice.data(), nullptr, kFrames, noteAt(64.0f));
		e.processBus(busL.data(), busR.data(), kFrames);
		e.endBlock();
	};

	block(false);
	CHECK(busOf(e, lane).resets == 0);
	CHECK(busOf(e, lane).tail == 1.0f);

	// ON: the bus instance stops being responsible — its tail goes.
	block(true);
	CHECK(busOf(e, lane).resets == 1);
	CHECK(busOf(e, lane).tail == 0.0f);
	CHECK(voiceOf(e, lane, 0).resets == 0);
	CHECK(voiceOf(e, lane, 1).tail == 1.0f);

	// STILL ON: no flip, no reset — a reset every block would be a device that never rings.
	block(true);
	CHECK(busOf(e, lane).resets == 1);
	CHECK(voiceOf(e, lane, 0).resets == 0);

	// OFF: the voices stop being responsible — both of them, the tail each held goes.
	block(false);
	CHECK(voiceOf(e, lane, 0).resets == 1);
	CHECK(voiceOf(e, lane, 1).resets == 1);
	CHECK(voiceOf(e, lane, 1).tail == 0.0f);
	CHECK(busOf(e, lane).resets == 1);
}

TEST_CASE("a new note resets that voice's instances and no other voice's") {
	RackEngine e { rack::kRackAxes, kProbes };
	e.setVoices(3);
	e.prepare(48000.0, 4096);
	const size_t a = e.addDevice("prbV");
	const size_t b = e.addDevice("prbV");
	REQUIRE(b != RackEngine::kNoSlot);
	e.resetVoice(1);
	CHECK(voiceOf(e, a, 1).resets == 1);
	CHECK(voiceOf(e, b, 1).resets == 1);
	CHECK(voiceOf(e, a, 0).resets == 0);
	CHECK(voiceOf(e, b, 2).resets == 0);
	CHECK(busOf(e, a).resets == 0);
}

TEST_CASE("a removed Poly device's voice instances go the bus instance's road: parked by the drain, "
          "destructed by the reaper, never inside a block") {
	RackEngine e { rack::kRackAxes, kProbes };
	e.setVoices(4);
	e.prepare(48000.0, 4096);
	gConstructed = 0;
	gDestructed = 0;
	const size_t lane = e.addDevice("prbV");
	REQUIRE(lane != RackEngine::kNoSlot);
	CHECK(gConstructed == 5);

	// A BLOCK IN FLIGHT: begun, not ended.
	e.beginBlock(kFrames, kBlock);
	allocs = { .armed = true };
	REQUIRE(e.removeDeviceAtLane(lane));
	allocs.armed = false;
	// THE DRAIN NEITHER ALLOCATES NOR FREES — the voices were swapped into the parking, not assigned.
	CHECK(allocs.allocations == 0);
	CHECK(allocs.frees == 0);
	CHECK(e.slotAtLane(lane).voices.empty());

	// THE BLOCK MAY BE INSIDE ANY OF THEM, so the reaper must wait.
	e.reapRetired();
	CHECK(gDestructed == 0);

	std::array<float, kFrames> busL {};
	std::array<float, kFrames> busR {};
	e.processBus(busL.data(), busR.data(), kFrames);
	e.endBlock();
	e.reapRetired();
	CHECK(gDestructed == 5);
}

TEST_CASE("the drain's add and remove of a Poly device neither allocate nor free, on parking that has "
          "been used before") {
	// **A FRESH PARKING ENTRY CANNOT CATCH AN ASSIGNMENT WHERE A SWAP BELONGS** — an empty vector with no
	// buffer frees nothing when assigned over. So the ring goes round twice first: after that the entry
	// the removal parks into holds a buffer the reaper emptied, and the slot the add adopts into holds
	// one the last removal handed back. An assignment over either frees it, on the drain.
	RackEngine e { rack::kRackAxes, kProbes };
	e.setVoices(4);
	e.prepare(48000.0, 4096);
	for (size_t lap = 0; lap < 2 * e.retiredCapacityForTest(); ++lap) {
		const size_t lane = e.addDevice("prbV");
		REQUIRE(lane != RackEngine::kNoSlot);
		REQUIRE(e.removeDeviceAtLane(lane));
		e.reapRetired();
	}
	// PROVISIONED WHERE ALLOCATION IS ALLOWED...
	RackEngine::Provision p = e.provision("prbV");
	REQUIRE(p.voices.size() == 4);
	CHECK(e.slotAtLane(0).voices.capacity() > 0); // the case is not vacuous: there is a buffer to free
	// ...ADOPTED AND REMOVED ON THE DRAIN.
	allocs = { .armed = true };
	const size_t lane = e.adoptDevice(0, std::move(p));
	const bool removed = lane != RackEngine::kNoSlot && e.removeDeviceAtLane(lane);
	allocs.armed = false;
	REQUIRE(lane == 0);
	REQUIRE(removed);
	CHECK(allocs.allocations == 0);
	CHECK(allocs.frees == 0);
}

TEST_CASE("a route onto the Poly switch moves the device between the bus and the voices") {
	// THE RESOLVED ROW DECIDES, as `FxRunner` synced the modulated one — so the switch is a destination
	// like any other, and the base stays where the hand put it.
	RackEngine e { rack::kRackAxes, kProbes };
	e.setVoices(1);
	e.prepare(48000.0, 4096);
	const size_t lane = e.addDevice("prbV");
	REQUIRE(lane != RackEngine::kNoSlot);
	const backplane::Destination dest = test::ordinalOf(e, lane, kPoly.nthModulatableOfControl(0));
	e.setRouteAmount(test::macro(0), dest, 1.0f);

	std::array<float, kFrames> busL {};
	std::array<float, kFrames> busR {};
	e.processStereo(busL.data(), busR.data(), kFrames, kBlock);
	CHECK_FALSE(e.polyForTest(lane));

	e.setMacro(0, 1.0f);
	e.processStereo(busL.data(), busR.data(), kFrames, kBlock);
	CHECK(e.polyForTest(lane));
	CHECK(e.fieldAt(lane, 0) == 0.0f);
}

TEST_CASE("a route onto a stepped control lands it on a step — the landing rule Feathers has always used") {
	// `device::withRouteOffset`: the rack did not round a stepped control, so a switch at 0.3 of a step
	// was handed to the device as 0.3 — a value the control cannot take. The switch here is the probe's
	// Poly, stepped and modulatable.
	RackEngine e { rack::kRackAxes, kProbes };
	e.prepare(48000.0, 4096);
	const size_t lane = e.addDevice("prbV");
	REQUIRE(lane != RackEngine::kNoSlot);
	REQUIRE(kPoly.params[0].stepped);
	const backplane::Destination dest = test::ordinalOf(e, lane, kPoly.nthModulatableOfControl(0));
	std::array<float, kFrames> l {};
	std::array<float, kFrames> r {};
	e.setMacro(0, 1.0f);
	e.setRouteAmount(test::macro(0), dest, 0.3f);
	e.processStereo(l.data(), r.data(), kFrames, kBlock);
	CHECK(e.resolvedFieldForTest(lane, 0) == 0.0f);
	e.setRouteAmount(test::macro(0), dest, 0.6f);
	e.processStereo(l.data(), r.data(), kFrames, kBlock);
	CHECK(e.resolvedFieldForTest(lane, 0) == 1.0f);
	CHECK(busOf(e, lane).poly == 1.0f); // and that is what the device was handed
}

TEST_CASE("an engine destroyed with Poly devices in it destructs every voice instance, live or parked") {
	gConstructed = 0;
	gDestructed = 0;
	{
		RackEngine e { rack::kRackAxes, kProbes };
		e.setVoices(3);
		e.prepare(48000.0, 4096);
		REQUIRE(e.addDevice("prbV") != RackEngine::kNoSlot);
		const size_t parked = e.addDevice("prbV");
		REQUIRE(parked != RackEngine::kNoSlot);
		// PARKED AND NEVER REAPED — the destructor empties the parking whatever the epoch says.
		e.beginBlock(kFrames, kBlock);
		REQUIRE(e.removeDeviceAtLane(parked));
		CHECK(gConstructed == 8);
		CHECK(gDestructed == 0);
	}
	CHECK(gDestructed == 8);
}

TEST_CASE("a provision that dies unadopted destructs every device it built, bus and voices") {
	// A BYTE ARRAY'S DELETER RUNS NO DESTRUCTOR. Before this a refused add freed its device's bytes and
	// leaked whatever the device owned — and a rack in a slot owns a whole engine.
	RackEngine e { rack::kRackAxes, kProbes };
	e.setVoices(2);
	e.prepare(48000.0, 4096);
	gConstructed = 0;
	gDestructed = 0;
	{
		RackEngine::Provision p = e.provision("prbV");
		REQUIRE(p.live());
		CHECK(gConstructed == 3);
		// MOVE-ASSIGNED OVER, the old contents go first — the lane road's displaced provision.
		p = e.provision("prbB");
		CHECK(gConstructed == 4);
		CHECK(gDestructed == 3);
	}
	CHECK(gDestructed == 4);
	// AND AN ADOPTED ONE LEAVES A HUSK THAT DESTRUCTS NOTHING — the device is the slot's now.
	gConstructed = 0;
	gDestructed = 0;
	{
		RackEngine::Provision p = e.provision("prbV");
		REQUIRE(e.adoptDevice(0, std::move(p)) == 0);
	}
	CHECK(gConstructed == 3);
	CHECK(gDestructed == 0);
	CHECK(e.slotAtLane(0).voices.size() == 2);
}

TEST_CASE("endBlock ends the block even when no bus pass ran, so a removal is not parked forever") {
	RackEngine e { rack::kRackAxes, kProbes };
	e.setVoices(2);
	e.prepare(48000.0, 4096);
	gConstructed = 0;
	gDestructed = 0;
	const size_t lane = e.addDevice("prbV");
	REQUIRE(lane != RackEngine::kNoSlot);
	e.beginBlock(kFrames, kBlock);
	REQUIRE(e.removeDeviceAtLane(lane));
	e.processBus(nullptr, nullptr, 0);
	e.endBlock();
	e.reapRetired();
	CHECK(gDestructed == 3);
}

TEST_CASE("a lane reused after a Poly device left takes the new device's voices, not the old one's") {
	RackEngine e { rack::kRackAxes, kProbes };
	e.setVoices(2);
	e.prepare(48000.0, 4096);
	const size_t first = e.addDevice("prbV");
	REQUIRE(first != RackEngine::kNoSlot);
	REQUIRE(e.removeDeviceAtLane(first));
	e.reapRetired();
	// A DEVICE WITH NO PER-VOICE ROAD ON THE SAME LANE HAS NO VOICES — nothing of the last one's.
	const size_t second = e.addDevice("prbB");
	REQUIRE(second == first);
	CHECK(e.slotAtLane(second).voices.empty());
	REQUIRE(e.removeDeviceAtLane(second));
	e.reapRetired();
	// AND A POLY ONE GETS ITS OWN, freshly built and prepared.
	gConstructed = 0;
	const size_t third = e.addDevice("prbV");
	REQUIRE(third == first);
	CHECK(gConstructed == 3);
	CHECK(e.slotAtLane(third).voices.size() == 2);
	CHECK(voiceOf(e, third, 1).processed == 0);
	CHECK(voiceOf(e, third, 1).rate == 48000.0);
}

TEST_CASE("the held-note stack never allocates on the audio thread, however many notes are held") {
	// FOUND BY A LYING NOTE DEVICE IN FEATHERS' STRIP: the engine kept its held keys in a vector it
	// pushed onto from the block's note pass, so the first time more notes were held than ever before,
	// the audio thread allocated — and a stream of note-ons with no offs grew it without bound. Bounded
	// now: reserved at construction, and a full stack drops its OLDEST key to make room.
	RackEngine e { rack::kRackAxes, kProbes };
	e.prepare(48000.0, 4096);
	std::array<device::NoteEvent, RackEngine::kMaxNotes> ons {};
	for (size_t i = 0; i < ons.size(); ++i) {
		ons[i] = { device::NoteEvent::Kind::On, 0, static_cast<int32_t>(i), 0, 0,
			       static_cast<int16_t>(i % 128), 1.0 };
	}
	std::array<float, kFrames> l {};
	std::array<float, kFrames> r {};
	allocs = { .armed = true };
	for (int block = 0; block < 4; ++block) { // 4 x 256 note-ons, never released
		e.setBlockNotes(ons.data(), ons.size());
		e.processStereo(l.data(), r.data(), kFrames, kBlock);
	}
	allocs.armed = false;
	CHECK(allocs.allocations == 0);
	CHECK(allocs.frees == 0);
}

TEST_CASE("the voice pass allocates nothing") {
	RackEngine e { rack::kRackAxes, kProbes };
	e.setVoices(2);
	e.prepare(48000.0, 4096);
	const size_t lane = e.addDevice("prbV");
	REQUIRE(lane != RackEngine::kNoSlot);
	e.setField(lane, 0, 1.0f);
	std::array<float, kFrames> voice {};
	std::array<float, kFrames> busL {};
	std::array<float, kFrames> busR {};
	allocs = { .armed = true };
	for (int i = 0; i < 4; ++i) {
		e.setField(lane, 0, (i & 1) != 0 ? 1.0f : 0.0f); // and flipping, which resets
		e.beginBlock(kFrames, kBlock);
		e.processVoice(0, voice.data(), nullptr, kFrames, noteAt(60.0f));
		e.processVoice(1, voice.data(), nullptr, kFrames, noteAt(62.0f));
		e.resetVoice(0);
		e.processBus(busL.data(), busR.data(), kFrames);
		e.endBlock();
	}
	allocs.armed = false;
	CHECK(allocs.allocations == 0);
	CHECK(allocs.frees == 0);
}

TEST_CASE("a hand's block applied to the bus instance reaches EVERY voice instance by the engine's pull, value by value") {
	RackEngine e { rack::kRackAxes, kProbes };
	e.setVoices(3);
	e.prepare(48000.0, 4096);
	const size_t lane = e.addDevice("prbH");
	REQUIRE(lane != RackEngine::kNoSlot);
	e.setField(lane, 0, 1.0f); // Poly on: the voices run it, the bus instance does not
	std::array<float, kFrames> v {};
	std::array<float, kFrames> busL {}, busR {};
	const auto block = [&] {
		v.fill(1.0f);
		e.beginBlock(kFrames, kBlock);
		e.processVoice(0, v.data(), nullptr, kFrames, noteAt(60.0f));
		e.processBus(busL.data(), busR.data(), kFrames);
		e.endBlock();
	};
	block();
	for (size_t i = 0; i < 3; ++i) {
		CHECK(voiceOf(e, lane, i).handCopy.serial == 0); // nothing written: nothing taken
	}
	const std::array<float, 2> drawn { 3.25f, -7.5f };
	REQUIRE(kHandState.apply(e.slotAtLane(lane).storage.get(), 0, drawn.data(), drawn.size()));
	// A WRITE IS NOT HEARD UNTIL THE AUDIO THREAD'S NEXT BLOCK:
	CHECK(voiceOf(e, lane, 1).handCopy.values[0] == 0.0f);
	block();
	for (size_t i = 0; i < 3; ++i) {
		CAPTURE(i);
		CHECK(voiceOf(e, lane, i).handCopy.values == drawn); // every voice, the silent ones too
	}
	// AN UNCHANGED BLOCK TAKES NOTHING AGAIN (the serial is the identity, not the address).
	const uint64_t serial = voiceOf(e, lane, 0).handCopy.serial;
	block();
	CHECK(voiceOf(e, lane, 0).handCopy.serial == serial);
}

//------------------------------------------------------------------------------------------------//
// THE LANE AS SEGMENTS — `segment_plan.h`. It names where each device stands; it changes nothing that runs. //
//------------------------------------------------------------------------------------------------//

namespace {

using rack::Item;
using rack::Role;
using rack::SegmentClassifier;

/// One block of one voice through the engine, the host's way: the voice pass, the sum, the bus pass.
float runOneVoice(RackEngine& e, float in, float& busOut) {
	std::array<float, kFrames> voice {};
	std::array<float, kFrames> busL {};
	std::array<float, kFrames> busR {};
	voice.fill(in);
	e.beginBlock(kFrames, kBlock);
	e.processVoice(0, voice.data(), nullptr, kFrames, noteAt(60.0f));
	busL = voice;
	busR = voice;
	e.processBus(busL.data(), busR.data(), kFrames);
	e.endBlock();
	busOut = busL[kFrames - 1];
	return voice[kFrames - 1];
}

} // namespace

TEST_CASE("the classifier names each device's place: per voice before the first bus device, fan-out after it") {
	SegmentClassifier c;
	CHECK(c.summary() == rack::PlanSummary {});
	const std::array<Item, 7> in { Item::Poly, Item::Poly, Item::Bus, Item::Poly, Item::Poly, Item::Bus, Item::Poly };
	const std::array<Role, 7> want { Role::PerVoice, Role::PerVoice, Role::Shared, Role::FanOut,
	                                 Role::FanOut,   Role::Shared,   Role::FanOut };
	for (size_t i = 0; i < in.size(); ++i) {
		CHECK(c.next(in[i]) == want[i]);
	}
	CHECK(c.summary().perVoice == 2);
	CHECK(c.summary().fanOut == 3);
	CHECK(c.summary().shared == 2);
	CHECK(c.summary().segments == 5); // PV, Sh, FO FO, Sh, FO
	CHECK(c.summary().misordered());

	SegmentClassifier allBus;
	for (int i = 0; i < 4; ++i) {
		CHECK(allBus.next(Item::Bus) == Role::Shared);
	}
	CHECK(allBus.summary().segments == 1);
	CHECK_FALSE(allBus.summary().anyPoly());

	SegmentClassifier polyFirst; // every Poly device ahead of every bus device is today's order exactly: nothing out of time order
	polyFirst.next(Item::Poly);
	polyFirst.next(Item::Poly);
	polyFirst.next(Item::Bus);
	CHECK_FALSE(polyFirst.summary().misordered());
	CHECK(polyFirst.summary().segments == 2);
}

TEST_CASE("the engine's plan marks a Poly device after a bus device, and the audio is still today's: Poly first") {
	// B → P. y = x·gain + offset does not commute. Today P runs inside the voice and B on the bus: (3·2) + 1 = 7.
	// Chain order read as time would give (3 + 1)·2 = 8. THE PLAN SAYS FAN-OUT, AND THE SOUND IS STILL 7.
	RackEngine e { rack::kRackAxes, kProbes };
	e.setVoices(1);
	e.prepare(48000.0, 4096);
	const size_t b = e.addDevice("prbB");
	const size_t p = e.addDevice("prbV");
	REQUIRE(p != RackEngine::kNoSlot);
	e.setField(b, 2, 1.0f);
	e.setField(p, 0, 1.0f);
	e.setField(p, 1, 2.0f);
	float bus = 0.0f;
	const float voice = runOneVoice(e, 3.0f, bus);
	CHECK(voice == doctest::Approx(6.0f));
	CHECK(bus == doctest::Approx(7.0f));
	CHECK(e.roleOfLane(b) == Role::Shared);
	CHECK(e.roleOfLane(p) == Role::FanOut);
	CHECK(e.planSummary().fanOut == 1);
	CHECK(e.planSummary().shared == 1);
	CHECK(e.planSummary().segments == 2);
	CHECK(e.planSummary().misordered());
}

TEST_CASE("the engine's plan over P, B, P, P: per voice, shared, then one fan-out run of two") {
	RackEngine e { rack::kRackAxes, kProbes };
	e.setVoices(1);
	e.prepare(48000.0, 4096);
	const size_t a = e.addDevice("prbV");
	const size_t b = e.addDevice("prbB");
	const size_t c = e.addDevice("prbV");
	const size_t d = e.addDevice("prbV");
	REQUIRE(d != RackEngine::kNoSlot);
	for (const size_t lane : { a, c, d }) {
		e.setField(lane, 0, 1.0f);
	}
	float bus = 0.0f;
	runOneVoice(e, 1.0f, bus);
	CHECK(e.roleOfLane(a) == Role::PerVoice);
	CHECK(e.roleOfLane(b) == Role::Shared);
	CHECK(e.roleOfLane(c) == Role::FanOut);
	CHECK(e.roleOfLane(d) == Role::FanOut);
	CHECK(e.planSummary() == rack::PlanSummary { .perVoice = 1, .fanOut = 2, .shared = 1, .segments = 3 });
}

TEST_CASE("a plan follows the chain: moving the Poly device ahead of the bus device clears the fan-out, and Poly off clears it all") {
	RackEngine e { rack::kRackAxes, kProbes };
	e.setVoices(1);
	e.prepare(48000.0, 4096);
	const size_t b = e.addDevice("prbB");
	const size_t p = e.addDevice("prbV");
	REQUIRE(p != RackEngine::kNoSlot);
	e.setField(p, 0, 1.0f);
	float bus = 0.0f;
	runOneVoice(e, 1.0f, bus);
	REQUIRE(e.planSummary().fanOut == 1);

	REQUIRE(e.moveDevice(e.positionOfLane(p), 0).has_value());
	runOneVoice(e, 1.0f, bus);
	CHECK(e.roleOfLane(p) == Role::PerVoice);
	CHECK(e.roleOfLane(b) == Role::Shared);
	CHECK_FALSE(e.planSummary().misordered());
	CHECK(e.planSummary().perVoice == 1);

	e.setField(p, 0, 0.0f); // nothing is Poly: the plan is empty, and the device reads as bus
	runOneVoice(e, 1.0f, bus);
	CHECK(e.planSummary() == rack::PlanSummary {});
	CHECK(e.roleOfLane(p) == Role::Shared);
}

TEST_CASE("a rack with no voices has no plan, whatever the Poly switch says") {
	RackEngine e { rack::kRackAxes, kProbes };
	e.prepare(48000.0, 4096);
	const size_t b = e.addDevice("prbB");
	const size_t p = e.addDevice("prbV");
	REQUIRE(p != RackEngine::kNoSlot);
	e.setField(p, 0, 1.0f);
	std::array<float, kFrames> l {};
	std::array<float, kFrames> r {};
	e.beginBlock(kFrames, kBlock);
	e.processBus(l.data(), r.data(), kFrames);
	e.endBlock();
	CHECK(e.planSummary() == rack::PlanSummary {});
	CHECK(e.roleOfLane(b) == Role::Shared);
	CHECK(e.roleOfLane(p) == Role::Shared);
}

//------------------------------------------------------------------------------------------------//
// FAN-OUT — a Poly device after a bus device runs at its place, over the one shared signal.          //
//------------------------------------------------------------------------------------------------//

namespace {

/// One chunk the synth's way: every sounding voice's pass, the voices' sum (a constant per voice here), the voices' gains,
/// then the bus pass. `sum` is what the bus starts as.
struct FanChunk {
	std::array<float, kFrames> l {};
	std::array<float, kFrames> r {};
};

FanChunk runFan(RackEngine& e, float sum, std::initializer_list<std::pair<size_t, float>> sounding, const float* window = nullptr) {
	FanChunk c;
	c.l.fill(sum);
	c.r.fill(sum);
	e.beginBlock(kFrames, kBlock);
	for (const auto& [voice, gain] : sounding) {
		std::array<float, kFrames> v {};
		v.fill(1.0f);
		e.processVoice(voice, v.data(), nullptr, kFrames, noteAt(60.0f + static_cast<float>(voice)));
		e.setVoiceShare(voice, gain);
		if (window != nullptr) {
			e.setVoiceShareWindow(voice, window, kFrames); // the gain it was heard at, per sample
		}
	}
	e.processBus(c.l.data(), c.r.data(), kFrames);
	e.endBlock();
	return c;
}

} // namespace

TEST_CASE("fan-out: one note through B then P is the chain as written: (3 + 1) * 2, on that note's own instance") {
	RackEngine e { rack::kRackAxes, kProbes };
	e.enableFanOut(true);
	e.setVoices(2);
	e.prepare(48000.0, 4096);
	const size_t b = e.addDevice("prbB");
	const size_t p = e.addDevice("prbV");
	REQUIRE(p != RackEngine::kNoSlot);
	e.setField(b, 2, 1.0f); // B adds one
	e.setField(p, 0, 1.0f);
	e.setField(p, 1, 2.0f); // P doubles
	FanChunk c = runFan(e, 3.0f, { { 0, 0.7f } });
	c = runFan(e, 3.0f, { { 0, 0.7f } }); // the weights have settled: the note holds the whole signal
	CHECK(e.roleOfLane(p) == Role::FanOut);
	for (int k = 0; k < kFrames; ++k) {
		CHECK(c.l[static_cast<size_t>(k)] == 8.0f); // exactly: weight 1.0 times the instance's output
		CHECK(c.r[static_cast<size_t>(k)] == 8.0f);
	}
	CHECK(voiceOf(e, p, 0).pitch == 60.0f); // the note this voice's pass was handed
	CHECK(voiceOf(e, p, 0).processed == 2);
	CHECK(voiceOf(e, p, 1).processed == 0); // a voice that never sounded ran nothing
}

TEST_CASE("fan-out: no note sounding runs the device's own instance on the shared signal, so an upstream tail is heard through it") {
	RackEngine e { rack::kRackAxes, kProbes };
	e.enableFanOut(true);
	e.setVoices(2);
	e.prepare(48000.0, 4096);
	const size_t b = e.addDevice("prbB");
	const size_t p = e.addDevice("prbV");
	e.setField(b, 2, 1.0f);
	e.setField(p, 0, 1.0f);
	e.setField(p, 1, 2.0f);
	const FanChunk c = runFan(e, 3.0f, {});
	for (int k = 0; k < kFrames; ++k) {
		CHECK(c.l[static_cast<size_t>(k)] == 8.0f);
	}
	CHECK(busOf(e, p).processed == 1);
	CHECK(voiceOf(e, p, 0).processed == 0);
}

TEST_CASE("fan-out: two notes are weighted by their share of the gain, and the weights sum to 1") {
	RackEngine e { rack::kRackAxes, kProbes };
	e.enableFanOut(true);
	e.setVoices(2);
	e.prepare(48000.0, 4096);
	const size_t b = e.addDevice("prbB");
	const size_t p = e.addDevice("prbV");
	e.setField(b, 2, 1.0f);
	e.setField(p, 0, 1.0f);
	e.setField(p, 1, 2.0f);
	// Two instances that DIFFER per note: voice 0 doubles, voice 1 sextuples. After B the signal is 3 + 1 = 4, so the
	// instances give 8 and 24; with gains 1 and 3 the shares are 1/4 and 3/4: 8/4 + 24*3/4 = 20.
	runFan(e, 3.0f, { { 0, 1.0f }, { 1, 3.0f } }); // the first chunk crosses over from the rest instance
	e.beginBlock(kFrames, kBlock);
	voiceOf(e, p, 0).gain = 2.0f; // beginBlock handed both the device's row; the instances are told apart after it
	voiceOf(e, p, 1).gain = 6.0f;
	std::array<float, kFrames> l {};
	std::array<float, kFrames> r {};
	l.fill(3.0f);
	r.fill(3.0f);
	for (const size_t voice : { size_t { 0 }, size_t { 1 } }) {
		std::array<float, kFrames> v {};
		v.fill(1.0f);
		e.processVoice(voice, v.data(), nullptr, kFrames, noteAt(60.0f));
		e.setVoiceShare(voice, voice == 0 ? 1.0f : 3.0f);
	}
	e.processBus(l.data(), r.data(), kFrames);
	e.endBlock();
	for (int k = 0; k < kFrames; ++k) {
		CHECK(l[static_cast<size_t>(k)] == doctest::Approx(20.0f));
	}
}

TEST_CASE("fan-out: a note starting or ending is a crossfade whose weights sum to 1, sample by sample") {
	// All instances are the same device with the same setting, so every instance gives the same number for the same input, and
	// ANY weights that sum to 1 give that number: a sample off it is a weight that did not.
	RackEngine e { rack::kRackAxes, kProbes };
	e.enableFanOut(true);
	e.setVoices(3);
	e.prepare(48000.0, 4096);
	const size_t b = e.addDevice("prbB");
	const size_t p = e.addDevice("prbV");
	e.setField(b, 2, 1.0f);
	e.setField(p, 0, 1.0f);
	e.setField(p, 1, 2.0f);
	const std::array<std::initializer_list<std::pair<size_t, float>>, 5> chunks { {
		{},                          // rest
		{ { 0, 0.5f } },             // a note starts: rest out, note in
		{ { 0, 0.5f }, { 2, 0.25f } }, // a second note
		{ { 2, 0.25f } },            // the first ends
		{},                          // the last ends: back to rest
	} };
	for (const auto& sounding : chunks) {
		const FanChunk c = runFan(e, 3.0f, sounding);
		for (int k = 0; k < kFrames; ++k) {
			CHECK(c.l[static_cast<size_t>(k)] == doctest::Approx(8.0f).epsilon(1e-6));
			CHECK(c.r[static_cast<size_t>(k)] == doctest::Approx(8.0f).epsilon(1e-6));
		}
	}
}

TEST_CASE("fan-out: a run of two fan-out devices keeps each note's own signal through both, collapsing once at its end") {
	// B P Q B2: the notes go through P and then Q as their own signals; the collapse is once, before B2.
	RackEngine e { rack::kRackAxes, kProbes };
	e.enableFanOut(true);
	e.setVoices(2);
	e.prepare(48000.0, 4096);
	const size_t b = e.addDevice("prbB");
	const size_t p = e.addDevice("prbV");
	const size_t q = e.addDevice("prbV");
	const size_t b2 = e.addDevice("prbB");
	e.setField(b, 2, 1.0f);   // + 1
	e.setField(p, 0, 1.0f);
	e.setField(p, 1, 2.0f);   // * 2
	e.setField(q, 0, 1.0f);
	e.setField(q, 2, 10.0f);  // + 10
	e.setField(b2, 1, 3.0f);  // * 3
	runFan(e, 3.0f, { { 0, 1.0f } });
	const FanChunk c = runFan(e, 3.0f, { { 0, 1.0f } });
	CHECK(e.roleOfLane(q) == Role::FanOut);
	CHECK(e.roleOfLane(b2) == Role::Shared);
	CHECK(c.l[kFrames - 1] == ((3.0f + 1.0f) * 2.0f + 10.0f) * 3.0f); // 54, in chain order
	CHECK(voiceOf(e, q, 0).processed == 2);
}

TEST_CASE("fan-out is off where the host did not enable it: the Poly device still runs in the voice, first") {
	RackEngine e { rack::kRackAxes, kProbes };
	e.setVoices(1);
	e.prepare(48000.0, 4096);
	const size_t b = e.addDevice("prbB");
	const size_t p = e.addDevice("prbV");
	e.setField(b, 2, 1.0f);
	e.setField(p, 0, 1.0f);
	e.setField(p, 1, 2.0f);
	float bus = 0.0f;
	runOneVoice(e, 3.0f, bus);
	CHECK(bus == doctest::Approx(7.0f)); // (3 * 2) + 1, as before
	CHECK_FALSE(e.anyFanOut());
}

//------------------------------------------------------------------------------------------------//
// A SOURCE DEVICE — the root of a voice: first, per voice, with the note, never a bus device.        //
//------------------------------------------------------------------------------------------------//

TEST_CASE("a source device runs first in every voice with that voice's note, and the devices after it hear its output by value") {
	// The sine restated here: sample i of a note at pitch 60 is sin(2 pi f i / rate), f = 440 * 2^((60 - 69) / 12). The probe after it is y = 2x + 1 on the bus.
	RackEngine e { rack::kRackAxes, kProbes };
	e.setVoices(2);
	e.prepare(48000.0, 4096);
	const size_t src = e.addDevice("tsin");
	const size_t b = e.addDevice("prbB");
	REQUIRE(b != RackEngine::kNoSlot);
	e.setField(b, 1, 2.0f);
	e.setField(b, 2, 1.0f);
	std::array<float, kFrames> v0 {};
	std::array<float, kFrames> v1 {};
	v0.fill(5.0f); // what a voice arrives with: a source throws it away
	v1.fill(5.0f);
	std::array<float, kFrames> l {};
	std::array<float, kFrames> r {};
	e.beginBlock(kFrames, kBlock);
	e.processVoice(0, v0.data(), nullptr, kFrames, noteAt(60.0f));
	e.processVoice(1, v1.data(), nullptr, kFrames, noteAt(67.0f));
	for (int k = 0; k < kFrames; ++k) {
		l[static_cast<size_t>(k)] = v0[static_cast<size_t>(k)] + v1[static_cast<size_t>(k)]; // the host's sum of its voices
		r[static_cast<size_t>(k)] = l[static_cast<size_t>(k)];
	}
	e.processBus(l.data(), r.data(), kFrames);
	e.endBlock();
	const double hz60 = 440.0 * std::exp2((60.0 - 69.0) / 12.0);
	const double hz67 = 440.0 * std::exp2((67.0 - 69.0) / 12.0);
	for (int k = 0; k < kFrames; ++k) {
		const double want0 = std::sin(2.0 * 3.14159265358979323846 * hz60 * k / 48000.0);
		const double want1 = std::sin(2.0 * 3.14159265358979323846 * hz67 * k / 48000.0);
		CHECK(v0[static_cast<size_t>(k)] == doctest::Approx(want0).epsilon(1e-5).scale(1.0));
		CHECK(v1[static_cast<size_t>(k)] == doctest::Approx(want1).epsilon(1e-5).scale(1.0));
		CHECK(l[static_cast<size_t>(k)] == doctest::Approx(2.0 * (want0 + want1) + 1.0).epsilon(1e-4).scale(1.0));
	}
	const auto sineOf = [&](size_t voice) -> Sine& { return sineAt(e.slotAtLane(src).voices.at(voice).get()); };
	CHECK(sineOf(0).pitch == 60.0f);
	CHECK(sineOf(1).pitch == 67.0f);
	CHECK(sineOf(0).processed == 1);
	CHECK(sineOf(1).processed == 1);
	CHECK(sineAt(e.slotAtLane(src).storage.get()).processed == 0); // the bus instance never runs: it has no input to give it
}

TEST_CASE("a source device is never a bus device and never a fan-out, and what follows it is not 'after a bus device'") {
	SegmentClassifier c;
	CHECK(c.next(Item::Source) == Role::PerVoice);
	CHECK(c.next(Item::Poly) == Role::PerVoice); // a Poly device after a source is still in the voice
	CHECK(c.next(Item::Bus) == Role::Shared);
	CHECK(c.next(Item::Poly) == Role::FanOut);
	CHECK(c.summary().source == 1);
	CHECK(c.summary().perVoice == 1);
	CHECK(c.summary().fanOut == 1);
	// EVEN WITH A BUS DEVICE AHEAD OF IT IN THE ORDER IT IS GIVEN (the record's order), a source is per voice and the Poly after it is a fan-out
	SegmentClassifier d;
	CHECK(d.next(Item::Bus) == Role::Shared);
	CHECK(d.next(Item::Source) == Role::PerVoice);
	CHECK(d.next(Item::Poly) == Role::FanOut);
}

TEST_CASE("a source device in the engine's plan is per voice beside a bus device, and with no source the engine renders exactly what it did") {
	// THE ENGINE'S ROLE FOR EACH: the source per voice, the bus device shared.
	RackEngine e { rack::kRackAxes, kProbes };
	e.setVoices(1);
	e.prepare(48000.0, 4096);
	const size_t src = e.addDevice("tsin");
	const size_t b = e.addDevice("prbB");
	e.setField(b, 2, 1.0f);
	std::array<float, kFrames> v {};
	std::array<float, kFrames> l {};
	std::array<float, kFrames> r {};
	e.beginBlock(kFrames, kBlock);
	e.processVoice(0, v.data(), nullptr, kFrames, noteAt(60.0f));
	l = v;
	r = v;
	e.processBus(l.data(), r.data(), kFrames);
	e.endBlock();
	CHECK(e.roleOfLane(src) == Role::PerVoice);
	CHECK(e.roleOfLane(b) == Role::Shared);
	CHECK(e.planSummary().source == 1);

	// WITH NO SOURCE: the same two probes with the source added and removed again render the bits of a rack that never had one.
	const auto render = [&](bool hadSource) {
		RackEngine r2 { rack::kRackAxes, kProbes };
		r2.setVoices(1);
		r2.prepare(48000.0, 4096);
		size_t s = RackEngine::kNoSlot;
		if (hadSource) {
			s = r2.addDevice("tsin");
		}
		const size_t p = r2.addDevice("prbV");
		const size_t q = r2.addDevice("prbB");
		r2.setField(p, 0, 1.0f);
		r2.setField(p, 1, 2.0f);
		r2.setField(q, 2, 3.0f);
		if (hadSource) {
			REQUIRE(r2.removeDeviceAtLane(s));
		}
		std::array<float, kFrames> vv {};
		std::array<float, kFrames> ll {};
		std::array<float, kFrames> rr {};
		vv.fill(0.5f);
		r2.beginBlock(kFrames, kBlock);
		r2.processVoice(0, vv.data(), nullptr, kFrames, noteAt(60.0f));
		ll = vv;
		rr = vv;
		r2.processBus(ll.data(), rr.data(), kFrames);
		r2.endBlock();
		return ll;
	};
	const auto plain = render(false);
	const auto again = render(true);
	CHECK(std::memcmp(plain.data(), again.data(), sizeof(float) * kFrames) == 0);
	CHECK(plain[0] == doctest::Approx(0.5f * 2.0f + 3.0f));
}

TEST_CASE("a second source device is refused with its reason, and a source device behind an audio device, and an audio device before the source") {
	RackEngine e { rack::kRackAxes, kProbes };
	e.setVoices(1);
	e.prepare(48000.0, 4096);
	const size_t src = e.addDevice("tsin");
	REQUIRE(src != RackEngine::kNoSlot);
	// A SECOND SOURCE
	CHECK(e.addDevice("tsin") == RackEngine::kNoSlot);
	CHECK(std::string(e.refusalReason()) == "a graph holds at most one source device");
	// AN AUDIO DEVICE BEFORE THE SOURCE
	CHECK(e.addDeviceAt(0, "prbB") == RackEngine::kNoSlot);
	CHECK(std::string(e.refusalReason()) == "an audio device cannot stand before the source device in its chain");
	// AFTER IT IS FINE
	const size_t b = e.addDevice("prbB");
	REQUIRE(b != RackEngine::kNoSlot);
	// AND A REORDER THAT PUTS THE AUDIO DEVICE AHEAD OF THE SOURCE IS REFUSED
	CHECK_FALSE(e.moveDevice(e.positionOfLane(b), 0).has_value());
	CHECK(std::string(e.refusalReason()) == "an audio device cannot stand before the source device in its chain");
	// A SOURCE BEHIND AN AUDIO DEVICE (a rack that has none yet, then an audio device, then the source)
	RackEngine f { rack::kRackAxes, kProbes };
	f.setVoices(1);
	f.prepare(48000.0, 4096);
	REQUIRE(f.addDevice("prbB") != RackEngine::kNoSlot);
	CHECK(f.addDevice("tsin") == RackEngine::kNoSlot);
	CHECK(std::string(f.refusalReason()) == "a source device stands ahead of every audio device in its chain");
	// AND AT THE HEAD IT IS ACCEPTED
	CHECK(f.addDeviceAt(0, "tsin") != RackEngine::kNoSlot);
}

// A GENERATOR IN A FAN-OUT ADDS EACH NOTE'S SOUND AT THAT NOTE'S OWN SHARE: the collapse weights the notes' signals by their shares of the sum, which is right for the signal they
// share (the weights sum to one) and would leave each note's own sound at 1/N of what it is at the top of the lane. What the generator makes is carried at the note's own share, ramped
// as the share ramps (so a held note stays where it is while another joins and leaves), and the shared signal keeps the weight it always had.
TEST_CASE("fan-out: a generator after a bus device adds each note's sound at that note's own share, through a note joining and leaving and a lone note's release") {
	for (const float gain : { 1.0f }) { // a generator ADDS what it makes to what it is handed (`Traits::generator`)
		CAPTURE(gain);
		RackEngine e { rack::kRackAxes, kProbes };
		e.enableFanOut(true);
		e.setVoices(3);
		e.prepare(48000.0, 4096);
		const size_t b = e.addDevice("prbB");
		const size_t g = e.addDevice("prbG");
		REQUIRE(g != RackEngine::kNoSlot);
		e.setField(b, 2, 1.0f); // the shared signal is 3 + 1
		e.setField(g, 0, 1.0f); // Poly
		e.setField(g, 1, gain);
		e.setField(g, 2, 1.0f); // what it adds, or makes
		const float shared = gain * 4.0f; // what of the shared signal the generator passes
		const auto expect = [&](const FanChunk& c, auto&& notes) {
			for (int k = 0; k < kFrames; ++k) {
				const float t = static_cast<float>(k + 1) / static_cast<float>(kFrames);
				CHECK(c.l[static_cast<size_t>(k)] == doctest::Approx(shared + notes(t)).epsilon(1e-5));
			}
		};
		(void)runFan(e, 3.0f, { { 0, 1.0f } }); // the rest instance gives way
		expect(runFan(e, 3.0f, { { 0, 1.0f } }), [](float) { return 1.0f; });
		// A SECOND NOTE JOINS: the first stays at its share, the second ramps in.
		expect(runFan(e, 3.0f, { { 0, 1.0f }, { 1, 1.0f } }), [](float t) { return 1.0f + t; });
		expect(runFan(e, 3.0f, { { 0, 1.0f }, { 1, 1.0f } }), [](float) { return 2.0f; });
		// AND LEAVES: the first still where it was, the second ramps out.
		expect(runFan(e, 3.0f, { { 0, 1.0f } }), [](float t) { return 1.0f + (1.0f - t); });
		expect(runFan(e, 3.0f, { { 0, 1.0f } }), [](float) { return 1.0f; });
		// A LONE NOTE AT A GAIN OTHER THAN ONE sounds at it, and two notes at their shares, each as its own (1 and 3).
		(void)runFan(e, 3.0f, { { 0, 0.5f } });
		expect(runFan(e, 3.0f, { { 0, 0.5f } }), [](float) { return 0.5f; });
		(void)runFan(e, 3.0f, { { 0, 1.0f }, { 1, 3.0f } });
		expect(runFan(e, 3.0f, { { 0, 1.0f }, { 1, 3.0f } }), [](float) { return 4.0f; });
		// A LONE NOTE THROUGH ITS RELEASE, its share falling to nothing: the sound falls with it, chunk by chunk, to the last.
		float held = 1.0f;
		(void)runFan(e, 3.0f, { { 0, held } });
		for (const float next : { 0.5f, 0.1f, 0.01f, 1e-5f }) {
			const float from = held;
			expect(runFan(e, 3.0f, { { 0, next } }), [&](float t) { return from + (next - from) * t; });
			held = next;
		}
	}
}

// A GENERATOR IN A FAN-OUT FOLLOWS THE GAIN THE VOICE WAS HEARD AT, PER SAMPLE, WHEN THE HOST GIVES IT: the voice stage scales a voice's sound sample by sample, and a fan that only knew the share at the chunk's end drew a
// straight line from the last chunk's end, which is not where a note's attack or a retriggered voice's new start goes. Given the window, the generator's sound is the window itself; without it, the line, to the bit.
TEST_CASE("fan-out: a generator carries its sound at the gain the voice was heard at per sample when the host gives it, and on the share's straight line when it does not") {
	for (const bool windowed : { false, true }) {
		CAPTURE(windowed);
		RackEngine e { rack::kRackAxes, kProbes };
		e.enableFanOut(true);
		e.setVoices(3);
		e.prepare(48000.0, 4096);
		const size_t b = e.addDevice("prbB");
		const size_t g = e.addDevice("prbG");
		REQUIRE(g != RackEngine::kNoSlot);
		e.setField(b, 2, 1.0f);
		e.setField(g, 0, 1.0f); // Poly
		e.setField(g, 1, 1.0f);
		e.setField(g, 2, 1.0f); // what it makes
		(void)runFan(e, 3.0f, { { 0, 0.5f } });
		(void)runFan(e, 3.0f, { { 0, 0.5f } }); // settled at 0.5
		// THE NEXT CHUNK ENDS AT 1.0, BUT THE VOICE WAS HEARD AT 0.5 FOR THE FIRST HALF AND AT 1.0 AFTER IT: a step, not the line.
		std::array<float, kFrames> window {};
		for (int k = 0; k < kFrames; ++k) {
			window[static_cast<size_t>(k)] = k < kFrames / 2 ? 0.5f : 1.0f;
		}
		const FanChunk c = runFan(e, 3.0f, { { 0, 1.0f } }, windowed ? window.data() : nullptr);
		for (int k = 0; k < kFrames; ++k) {
			const float t = static_cast<float>(k + 1) / static_cast<float>(kFrames);
			const float expected = windowed ? window[static_cast<size_t>(k)] : 0.5f + 0.5f * t;
			CHECK(c.l[static_cast<size_t>(k)] == doctest::Approx(4.0f + expected).epsilon(1e-5)); // the shared signal 4, plus the generator's 1 at the gain
		}
	}
}

// WHAT FOLLOWS THE GENERATOR IN THE SAME RUN HEARS ITS SOUND AT THE LEVEL IT HAS AT THE TOP OF THE LANE: the note's instance is handed the shared signal as the weight would have
// made of it (the weight over the note's own share), so a driven shaper behind the generator is not driven by the number of notes or by the note's gain.
TEST_CASE("fan-out: the device after a generator in the run is handed the shared signal at its weight over the collapse weight and the generator's sound at its share over it, never amplified") {
	for (const float gain : { 1.0f }) {
		CAPTURE(gain);
		RackEngine e { rack::kRackAxes, kProbes };
		e.enableFanOut(true);
		e.setVoices(3);
		e.prepare(48000.0, 4096);
		const size_t b = e.addDevice("prbB");
		const size_t g = e.addDevice("prbG");
		const size_t p = e.addDevice("prbV"); // an identity (gain 1, offset 0): what it was handed is what it remembers
		REQUIRE(p != RackEngine::kNoSlot);
		e.setField(b, 2, 1.0f);
		e.setField(g, 0, 1.0f);
		e.setField(g, 1, gain);
		e.setField(g, 2, 1.0f);
		e.setField(p, 0, 1.0f);
		const struct {
			float first, second;
		} sets[] = { { 1.0f, 0.0f }, { 0.5f, 0.0f }, { 1.0f, 1.0f }, { 1.0f, 3.0f }, { 0.2f, 0.0f }, { 0.01f, 0.0f }, { 1e-5f, 0.0f }, { 0.2f, 0.1f } };
		for (const auto& set : sets) {
			CAPTURE(set.first);
			CAPTURE(set.second);
			const float sum = set.first + set.second;
			const auto notes = [&] {
				return set.second > 0.0f ? runFan(e, 3.0f, { { 0, set.first }, { 1, set.second } }) : runFan(e, 3.0f, { { 0, set.first } });
			};
			(void)notes();
			(void)notes(); // settled
			// THE SIGNAL EACH NOTE WAS HANDED BY THE DEVICE AFTER THE GENERATOR, NEVER LOUDER THAN THE BUS'S OWN: the shared signal the generator passes times (the note's weight over
			// its collapse weight c = the larger of its weight and its share), plus what it makes times (its share over c). Where the shares sum to under one (a note in its release) c is the
			// weight, so nothing is amplified and the generated sound is the note's share of it.
			const auto handed = [&](float share) {
				const float weight = share / sum;
				const float c = std::max(share, weight);
				return gain * 4.0f * (weight / c) + share / c;
			};
			CHECK(voiceOf(e, p, 0).tail == doctest::Approx(handed(set.first)).epsilon(1e-5));
			CHECK(voiceOf(e, p, 0).tail <= gain * 4.0f + 1.0f + 1e-4f);
			if (set.second > 0.0f) {
				CHECK(voiceOf(e, p, 1).tail == doctest::Approx(handed(set.second)).epsilon(1e-5));
				CHECK(voiceOf(e, p, 1).tail <= gain * 4.0f + 1.0f + 1e-4f);
			}
		}
	}
}
