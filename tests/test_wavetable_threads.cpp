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
 */// THE ROOT CHAIN (chain 2) THROUGH THE RECORD, THE SAVE AND THE CONVERGER: the engine's own chain holds one oscillator-type source and is addressed by nothing a hand uses. Empty, the saved document and the lane
// are what they were without it. Not a DSP test: the engine's run-first order is the engine suite's.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN

// WHICH THREAD BUILDS THE WAVETABLE'S TABLES: the sixteen built-in tables (about 51 MB) are built by `ensureBuiltins`, which a device's `prepare` calls. This binary replaces `operator new` to count what the audio
// road allocates, and watches `ensureBuiltins` itself (`setBuildObserverForTest`), through the real synth, for each way a Wavetable can reach an FM lane. Each case is meant to run in a process of its own
// (`scripts/run-cases.sh --each`): the tables are built once per process, and the case that needs to see the build needs them unbuilt.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "dsp/wavetable_builtin.h"
#include "fx/fmrack/fm_rack_types.h"
#include "fx/fmsource/fm_source_types.h"
#include "fx/wavetable/wavetable_user.h"
#include "plugin/editor_lanes.h"
#include "plugin/gui_bridge.h"
#include "plugin/synth.h"
#include "rack/inner_chain.h"
#include "rack/rack_bridge.h"

#include <atomic>
#if defined(__APPLE__)
#include <malloc/malloc.h>
#else
#include <malloc.h>
#endif
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <new>
#include <vector>

using namespace feathers;

namespace {

/// THE SIZE A `malloc` BLOCK HOLDS, where the C library says it (glibc `malloc_usable_size`, Windows `_msize`, macOS `malloc_size`): the heap figures count usable sizes, so a free subtracts exactly what its allocation added.
std::size_t usableSize(void* p) noexcept {
#if defined(_WIN32)
	return _msize(p);
#elif defined(__APPLE__)
	return malloc_size(p);
#else
	return malloc_usable_size(p);
#endif
}

/// THE AUDIO ROAD: set while the test thread is inside a render call (the test thread is the message thread the rest of the time).
thread_local bool gAudio = false;
std::atomic<long> gAudioAllocs { 0 };
std::atomic<long> gAudioBigAllocs { 0 }; // 1 MB or more
std::atomic<long> gAudioBuilds { 0 };    // ensureBuiltins calls made inside the audio road
std::atomic<long> gMessageBuilds { 0 };  // ... that built the tables, outside it
std::atomic<long> gCalls { 0 };

/// THE HEAP OF ONE MEASURED STRETCH (`gMeasure`): what was asked in all, what is held now, and the most that was held at once (usable sizes, so a free is subtracted exactly as its allocation was added).
std::atomic<bool> gMeasure { false };
std::atomic<long> gAskedTotal { 0 };
std::atomic<long> gHeld { 0 };
std::atomic<long> gHeldPeak { 0 };

void released(void* p) noexcept {
	if (p != nullptr && gMeasure.load(std::memory_order_relaxed)) {
		gHeld.fetch_sub(static_cast<long>(usableSize(p)), std::memory_order_relaxed);
	}
	std::free(p);
}

void* counted(std::size_t n) {
	if (gAudio) {
		gAudioAllocs.fetch_add(1, std::memory_order_relaxed);
		if (n >= (1u << 20)) {
			gAudioBigAllocs.fetch_add(1, std::memory_order_relaxed);
		}
	}
	void* p = std::malloc(n == 0 ? 1 : n);
	if (p == nullptr) {
		throw std::bad_alloc();
	}
	if (gMeasure.load(std::memory_order_relaxed)) {
		const long usable = static_cast<long>(usableSize(p));
		gAskedTotal.fetch_add(usable, std::memory_order_relaxed);
		const long held = gHeld.fetch_add(usable, std::memory_order_relaxed) + usable;
		long peak = gHeldPeak.load(std::memory_order_relaxed);
		while (held > peak && !gHeldPeak.compare_exchange_weak(peak, held, std::memory_order_relaxed)) {
		}
	}
	return p;
}

void observe(bool builtNow) {
	gCalls.fetch_add(1, std::memory_order_relaxed);
	if (gAudio) {
		gAudioBuilds.fetch_add(1, std::memory_order_relaxed);
	}
	else if (builtNow) {
		gMessageBuilds.fetch_add(1, std::memory_order_relaxed);
	}
}

void reset() {
	gAudioAllocs = 0;
	gAudioBigAllocs = 0;
	gAudioBuilds = 0;
	gMessageBuilds = 0;
	gCalls = 0;
}

struct Rig {
	ParamSet params;
	Synth synth { params };
	ParamBridge bridge;
	void* surface = nullptr;
	std::vector<float> l = std::vector<float>(256), r = std::vector<float>(256);

	Rig() {
		synth.activate(48000.0, 4096);
		params.setBase(static_cast<clap_id>(ParamId::OscType), static_cast<double>(OscType::Fm));
		params.setBase(static_cast<clap_id>(ParamId::Level), 1.0);
		params.setBase(static_cast<clap_id>(ParamId::VoiceLevel), 1.0);
		REQUIRE(bridge.provisionRoot(true));
		(void)synth.provisionDevices(bridge.chainState(), bridge.publishedChains().sequence(), &bridge.fxBodies());
		(void)publishEditorLanes(bridge, params, synth);
		surface = bridge.fxBodies().surfaceOf(bridge.rootDevice());
		REQUIRE(surface != nullptr);
	}
	rack::RackBridge* lane(size_t i) { return fx::fmrack::laneOf(surface, i)->bridge(); }
	/// BLOCKS THROUGH THE AUDIO ROAD, counted.
	void render(int blocks) {
		for (int b = 0; b < blocks; ++b) {
			gAudio = true;
			synth.render(l.data(), r.data(), 256);
			gAudio = false;
		}
	}
	/// THE MESSAGE THREAD'S PART of a change: the lane drains, the editor lanes publish.
	void publish() {
		(void)publishEditorLanes(bridge, params, synth);
	}
	DeviceInstanceId addWavetable(size_t laneIndex) {
		rack::RackBridge* b = lane(laneIndex);
		const DeviceInstanceId id = b->addDevice(fx::fmsource::kTraits.tag); // an Oscillator of kind Wavetable
		REQUIRE(id != kNoInstance);
		b->setField(id, 0, 1.0f);
		b->setField(id, static_cast<size_t>(fx::fmsource::Param::Kind), static_cast<float>(fx::fmsource::Kind::Wavetable));
		b->drain();
		publish();
		return id;
	}
};

/// THE CASE'S TERMS: nothing the audio road did was a build, and it allocated no big block.
void expectAudioRoadClean() {
	CHECK(gAudioBuilds.load() == 0);
	CHECK(gAudioBigAllocs.load() == 0);
}

} // namespace

void* operator new(std::size_t n) { return counted(n); }
void* operator new[](std::size_t n) { return counted(n); }
void* operator new(std::size_t n, std::align_val_t) { return counted(n); }
void* operator new[](std::size_t n, std::align_val_t) { return counted(n); }
void operator delete(void* p) noexcept { released(p); }
void operator delete[](void* p) noexcept { released(p); }
void operator delete(void* p, std::size_t) noexcept { released(p); }
void operator delete[](void* p, std::size_t) noexcept { released(p); }
void operator delete(void* p, std::align_val_t) noexcept { released(p); }
void operator delete[](void* p, std::align_val_t) noexcept { released(p); }
void operator delete(void* p, std::size_t, std::align_val_t) noexcept { released(p); }
void operator delete[](void* p, std::size_t, std::align_val_t) noexcept { released(p); }
#include "nothrow_new_forwarding.h"

TEST_CASE("wavetable threads: (1) the sixteen tables are built by the message thread when the lanes' Oscillators are prepared, before any block; a Wavetable added to a lane while blocks run builds nothing, and the audio road builds nothing") {
	const bool fresh = wavetable::builtinSet(0) == nullptr; // the tables are built once per process: the case that sees the build needs them unbuilt
	wavetable::setBuildObserverForTest(&observe);
	reset();
	Rig rig; // the FM rack's lanes hold Oscillators, whose prepare builds the tables (an Oscillator can be a Wavetable)
	CHECK(gMessageBuilds.load() == (fresh ? 1 : 0)); // built here, on this (message) thread, when this is the first
	CHECK(wavetable::builtinSet(0) != nullptr);      // before any block has reached it
	rig.synth.noteOn(0, 57, 57, 1.0);
	rig.render(8); // processing already, no Wavetable yet
	reset();
	rig.addWavetable(1);
	CHECK(gMessageBuilds.load() == 0); // nothing left to build
	rig.render(24);
	expectAudioRoadClean();
	CHECK(gAudioAllocs.load() == 0);
	wavetable::setBuildObserverForTest(nullptr);
}

TEST_CASE("wavetable threads: (3) a Wavetable already in a lane when the first block after activate runs finds the tables built before that block") {
	const bool fresh = wavetable::builtinSet(0) == nullptr;
	wavetable::setBuildObserverForTest(&observe);
	reset();
	Rig rig;
	rig.addWavetable(0);
	CHECK(gMessageBuilds.load() == (fresh ? 1 : 0)); // by the rig's Oscillators or the add, on this thread, once
	CHECK(wavetable::builtinSet(0) != nullptr); // before any block
	rig.synth.noteOn(0, 57, 57, 1.0);
	rig.render(24); // the first blocks
	expectAudioRoadClean();
	CHECK(gAudioAllocs.load() == 0);
	wavetable::setBuildObserverForTest(nullptr);
}

TEST_CASE("wavetable threads: (4) a Poly switch flip that makes the lane's per-voice instances late builds nothing and allocates nothing on the audio road") {
	wavetable::setBuildObserverForTest(&observe);
	Rig rig;
	const DeviceInstanceId id = rig.addWavetable(1);
	rig.synth.noteOn(0, 57, 57, 1.0);
	rig.render(8);
	reset();
	for (int flip = 0; flip < 3; ++flip) {
		rig.lane(1)->setField(id, static_cast<size_t>(fx::fmsource::Param::Poly), flip % 2 == 0 ? 0.0f : 1.0f);
		rig.lane(1)->drain();
		rig.publish();
		rig.render(8);
	}
	rig.synth.noteOn(0, 64, 64, 1.0);
	rig.render(8);
	expectAudioRoadClean();
	CHECK(gAudioAllocs.load() == 0);
	wavetable::setBuildObserverForTest(nullptr);
}

TEST_CASE("wavetable threads: (2) a patch holding a Wavetable loads on the message thread, and the blocks after it build and allocate nothing") {
	wavetable::setBuildObserverForTest(&observe);
	std::vector<uint8_t> body;
	{
		Rig source;
		source.addWavetable(2);
		const device::ContainerOps& ops = fx::fmrack::kContainerOps;
		ops.saveState(source.surface, device::ByteSink { &body, [](void* ctx, const uint8_t* data, size_t bytes) {
			                                                 auto& out = *static_cast<std::vector<uint8_t>*>(ctx);
			                                                 out.insert(out.end(), data, data + bytes);
		                                                 } });
	}
	REQUIRE(!body.empty());
	Rig rig; // a fresh synth: the load is into this one, the tables are already built by the source rig (its add), so the load's prepare finds them
	rig.synth.noteOn(0, 57, 57, 1.0);
	rig.render(8);
	reset();
	REQUIRE(fx::fmrack::kContainerOps.loadState(rig.surface, body.data(), body.size()));
	rig.publish();
	CHECK(gAudioBuilds.load() == 0); // the load is the message thread's
	CHECK(gCalls.load() >= 1);       // and it did prepare the Wavetable (ensureBuiltins was reached)
	rig.render(24);
	expectAudioRoadClean();
	CHECK(gAudioAllocs.load() == 0);
	wavetable::setBuildObserverForTest(nullptr);
}

TEST_CASE("wavetable threads: (5) an imported table posted while blocks run is adopted at the drain, a swap and a clear after it too: no allocation and no build on the audio road") {
	wavetable::setBuildObserverForTest(&observe);
	Rig rig;
	rack::RackBridge* lane = rig.lane(1);
	lane->removeDevice(lane->deviceAtPosition(0)); // the lane's Oscillator: the Wavetable is its sound-maker
	lane->drain();
	const DeviceInstanceId id = rig.addWavetable(1);
	lane->setField(id, static_cast<size_t>(fx::fmsource::Param::Table), static_cast<float>(fx::fmsource::kImportedTable));
	lane->drain();
	rig.publish();
	rig.synth.noteOn(0, 57, 57, 1.0);
	rig.render(8); // sounding already, on "Imported" with nothing imported: silence
	rack::RackEngine& engine = fx::fmrack::laneOf(rig.surface, 1)->engine();
	const size_t at = engine.deviceAtPosition(0);
	REQUIRE(at != rack::RackEngine::kNoSlot);
	void* const dev = engine.slotAtLane(at).storage.get();
	const auto frames = [](float amount) {
		std::vector<float> f(static_cast<size_t>(3) * 2048);
		for (size_t i = 0; i < f.size(); ++i) {
			f[i] = amount * static_cast<float>(std::sin(2.0 * 3.14159265358979323846 * static_cast<double>(i % 2048) / 2048.0 * static_cast<double>(1 + i / 2048)));
		}
		return f;
	};
	reset();
	const std::vector<float> a = frames(0.5f), b = frames(0.3f);
	REQUIRE(fx::wavetable::importFrames(dev, a.data(), 3, "a").ok); // the message thread's
	const TableSet* setA = fx::wavetable::importedSetForTest(dev);
	rig.render(8); // the drain adopts it
	CHECK(fx::wavetable::adoptedTable(dev) == setA);
	REQUIRE(fx::wavetable::importFrames(dev, b.data(), 3, "b").ok); // a swap under held notes
	const TableSet* setB = fx::wavetable::importedSetForTest(dev);
	rig.render(8);
	CHECK(fx::wavetable::adoptedTable(dev) == setB);
	fx::wavetable::clearImported(dev);
	rig.render(8);
	CHECK(fx::wavetable::adoptedTable(dev) == nullptr);
	expectAudioRoadClean();
	CHECK(gAudioAllocs.load() == 0);
	wavetable::setBuildObserverForTest(nullptr);
}

TEST_CASE("wavetable threads: THE INSTRUMENT sees a build on the audio road: calling ensureBuiltins inside it is counted, as 16 tables of about 51 MB") {
	if (wavetable::builtinSet(0) != nullptr) {
		MESSAGE("the tables were built earlier in this process (a whole-binary run): the control needs a process of its own (run-cases.sh --each)");
		return;
	}
	wavetable::setBuildObserverForTest(&observe);
	reset();
	gAudio = true;
	wavetable::ensureBuiltins();
	gAudio = false;
	wavetable::setBuildObserverForTest(nullptr);
	CHECK(gAudioBuilds.load() == 1);
	CHECK(gAudioBigAllocs.load() >= 1);
	CHECK(wavetable::builtinSet(0) != nullptr);
}

TEST_CASE("wavetable threads: THE STANDING COST: the sixteen built-in tables hold the heap their layout says, build once, and the build's own scratch is gone after it") {
	if (wavetable::builtinSet(0) != nullptr) {
		MESSAGE("the tables were built earlier in this process (a whole-binary run): the figure needs a process of its own (run-cases.sh --each)");
		return;
	}
	// WHAT THE LAYOUT SAYS: 16 tables x 64 frames x kFrameStride floats, one contiguous allocation each (a vector of exactly that size).
	const long tableBytes = static_cast<long>(TableSet::kFrameStride) * wavetable::kBuiltinFrames * static_cast<long>(sizeof(float));
	const long layout = tableBytes * wavetable::kBuiltinCount;
	gAskedTotal = 0;
	gHeld = 0;
	gHeldPeak = 0;
	gMeasure = true;
	wavetable::ensureBuiltins();
	gMeasure = false;
	const long held = gHeld.load(), peak = gHeldPeak.load(), total = gAskedTotal.load();
	MESSAGE("layout " << layout << " bytes (" << TableSet::kFrameStride << " floats a frame); held after " << held << "; peak " << peak << "; allocated in all " << total);
	// HELD AFTER: the tables and nothing else worth a megabyte: within 1% of the layout above it (the sets' own small headers, the registry's pointers).
	CHECK(held >= layout);
	CHECK(held <= layout + layout / 100);
	// THE BUILD'S SCRATCH (source frames, spectra, transform buffers) is allocated and freed along the way: bounded, so a growth in the build is seen. The bound is the measured figure with room.
	// MEASURED: peak 51.97 MB (about 1 MB above what is held: the scratch of one table at a time), and 67.72 MB asked for in all, so 16.8 MB (about 1.05 MB a table) is allocated and freed on the way.
	CHECK(peak <= layout + 2L * 1024 * 1024);
	CHECK(total <= layout + 18L * 1024 * 1024);
}

TEST_CASE("wavetable threads: (6) an Oscillator of kind Wavetable: the tables are built when the Oscillator is prepared on the message thread, and switching the kind, the table and an import under held notes allocates and builds nothing on the audio road") {
	namespace fsrc = fx::fmsource;
	const bool fresh = wavetable::builtinSet(0) == nullptr;
	wavetable::setBuildObserverForTest(&observe);
	reset();
	Rig rig;
	CHECK(gMessageBuilds.load() == (fresh ? 1 : 0)); // the default lanes' Oscillators did it, before any block
	CHECK(wavetable::builtinSet(15) != nullptr);
	rack::RackBridge* lane = rig.lane(0);
	const DeviceInstanceId id = lane->deviceAtPosition(0);
	rig.synth.noteOn(0, 57, 57, 1.0);
	rig.render(8); // a Basic oscillator sounding
	reset();
	const auto set = [&](fsrc::Param p, float v) {
		lane->setField(id, static_cast<size_t>(p), v);
		lane->drain();
		rig.publish();
		rig.render(4);
	};
	set(fsrc::Param::Kind, static_cast<float>(fsrc::Kind::Wavetable)); // Basic to Wavetable under a held note
	set(fsrc::Param::Table, 5.0f);
	set(fsrc::Param::Position, 0.6f);
	set(fsrc::Param::RemoveFund, 1.0f);
	set(fsrc::Param::Table, static_cast<float>(fsrc::kImportedTable));
	rack::RackEngine& engine = fx::fmrack::laneOf(rig.surface, 0)->engine();
	void* const dev = engine.slotAtLane(engine.deviceAtPosition(0)).storage.get();
	std::vector<float> f(static_cast<size_t>(3) * 2048);
	for (size_t i = 0; i < f.size(); ++i) {
		f[i] = 0.4f * static_cast<float>(std::sin(2.0 * 3.14159265358979323846 * static_cast<double>(i % 2048) / 2048.0 * static_cast<double>(1 + i / 2048)));
	}
	REQUIRE(fx::wavetable::importFrames(dev, f.data(), 3, "a").ok);
	rig.render(8); // the drain adopts it
	CHECK(fx::wavetable::adoptedTable(dev) == fx::wavetable::importedSetForTest(dev));
	fx::wavetable::clearImported(dev);
	rig.render(8);
	CHECK(fx::wavetable::adoptedTable(dev) == nullptr);
	set(fsrc::Param::Kind, static_cast<float>(fsrc::Kind::Basic)); // and back
	expectAudioRoadClean();
	CHECK(gAudioAllocs.load() == 0);
	wavetable::setBuildObserverForTest(nullptr);
}
