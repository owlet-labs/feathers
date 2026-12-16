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

// A CHAIN THAT OWNS ITS VOICES (`RackEngine::enableChainVoices`): the generator rule, the allocator after the note chain,
// and the promise that a chain with no Poly-on generator renders exactly as a rack without voices.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"
#include "test_heap.h"

#include "plugin/device_registry.h"
#include "rack/chain_voices.h"
#include "rack/rack_axes.h"
#include "rack/rack_device.h"
#include "rack/rack_engine.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <new>
#include <set>
#include <string>
#include <vector>

using namespace feathers;

//--------------------------------------------------------------------------------------------------//
// THE ALLOCATION COUNTER: a replacement operator new/delete for THIS TEST BINARY, counting while a  //
// case holds the window open. It says what a code path allocates in this process, nothing more.    //
//--------------------------------------------------------------------------------------------------//
namespace {
std::atomic<bool> g_countAllocs { false };
std::atomic<uint64_t> g_allocs { 0 };
struct AllocWindow {
	AllocWindow() {
		g_allocs.store(0);
		g_countAllocs.store(true);
	}
	~AllocWindow() { g_countAllocs.store(false); }
	uint64_t allocs() const { return g_allocs.load(); }
};
void noteAlloc() noexcept {
	if (g_countAllocs.load(std::memory_order_relaxed)) {
		g_allocs.fetch_add(1, std::memory_order_relaxed);
	}
}
} // namespace

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmismatched-new-delete"
[[gnu::noinline]] void* operator new(std::size_t n) {
	noteAlloc();
	void* p = feathers::test::heapAlloc(n == 0 ? 1 : n);
	if (p == nullptr) {
		throw std::bad_alloc();
	}
	return p;
}
[[gnu::noinline]] void* operator new[](std::size_t n) { return operator new(n); }
[[gnu::noinline]] void* operator new(std::size_t n, std::align_val_t al) {
	noteAlloc();
	void* p = nullptr;
	const std::size_t a = static_cast<std::size_t>(al);
	if (feathers::test::heapPosixMemalign(&p, a < sizeof(void*) ? sizeof(void*) : a, n == 0 ? 1 : n) != 0) {
		throw std::bad_alloc();
	}
	return p;
}
[[gnu::noinline]] void* operator new[](std::size_t n, std::align_val_t al) { return operator new(n, al); }
[[gnu::noinline]] void operator delete(void* p) noexcept { feathers::test::heapFree(p); }
void operator delete[](void* p) noexcept { operator delete(p); }
void operator delete(void* p, std::size_t) noexcept { operator delete(p); }
void operator delete[](void* p, std::size_t) noexcept { operator delete(p); }
void operator delete(void* p, std::align_val_t) noexcept { operator delete(p); }
void operator delete[](void* p, std::align_val_t) noexcept { operator delete(p); }
void operator delete(void* p, std::size_t, std::align_val_t) noexcept { operator delete(p); }
void operator delete[](void* p, std::size_t, std::align_val_t) noexcept { operator delete(p); }
#pragma GCC diagnostic pop
// THE NOTHROW FORMS, forwarded to the replacements above, so a nothrow allocation (std::stable_sort's buffer) is counted and
// freed by its own pair under ASan too.
#include "nothrow_new_forwarding.h"

namespace {

constexpr double kRate = 48000.0;
constexpr int kBlock = 256;

/// MIDI's own rule, A4 = 69 = 440 Hz: the frequency a key names, restated here rather than read from the device.
double hzOf(int key) { return 440.0 * std::pow(2.0, (key - 69) / 12.0); }

/// THE AMPLITUDE OF ONE SINE AT `hz` in `x` (Hann-windowed Goertzel, scaled so a unit sine reads 1).
double amplitudeAt(const std::vector<float>& x, size_t from, size_t n, double hz) {
	const double w = 2.0 * M_PI * hz / kRate;
	double re = 0.0;
	double im = 0.0;
	double win = 0.0;
	for (size_t i = 0; i < n; ++i) {
		const double hann = 0.5 - 0.5 * std::cos(2.0 * M_PI * static_cast<double>(i) / static_cast<double>(n - 1));
		const double v = hann * static_cast<double>(x[from + i]);
		re += v * std::cos(w * static_cast<double>(i));
		im -= v * std::sin(w * static_cast<double>(i));
		win += hann;
	}
	return 2.0 * std::sqrt(re * re + im * im) / win;
}

std::vector<float> sine(size_t n, double hz, float amp, size_t offset = 0) {
	std::vector<float> v(n);
	for (size_t i = 0; i < n; ++i) {
		v[i] = amp * static_cast<float>(std::sin(2.0 * M_PI * hz * static_cast<double>(i + offset) / kRate));
	}
	return v;
}

device::NoteEvent note(device::NoteEvent::Kind kind, int16_t key, uint32_t at = 0) {
	device::NoteEvent e {};
	e.kind = kind;
	e.key = key;
	e.noteId = key;
	e.channel = 0;
	e.velocity = kind == device::NoteEvent::Kind::On ? 0.8 : 0.0;
	e.timeSamples = at;
	return e;
}

size_t keyIndex(const device::Descriptor& d, const char* key) {
	for (size_t i = 0; i < d.params.size(); ++i) {
		if (std::strcmp(d.params[i].key, key) == 0) {
			return i;
		}
	}
	FAIL("no control keyed " << key);
	return 0;
}

/// ONE ENGINE IN THE CHAIN PLUGIN'S SHAPE: voiced (`enableChainVoices`) or a rack with no voices, as the chain is today.
struct Rig {
	device::Catalogue catalogue = hostCatalogue();
	rack::RackEngine engine { rack::kRackAxes, catalogue };
	std::vector<float> l, r;
	std::vector<float> outL, outR;
	uint64_t now = 0;

	explicit Rig(bool voiced) {
		if (voiced) {
			engine.enableChainVoices();
		}
		engine.prepare(kRate, 4096);
	}
	size_t add(const char* tag) {
		const size_t slot = engine.addDevice(tag);
		REQUIRE(slot != rack::RackEngine::kNoSlot);
		return slot;
	}
	void set(size_t slot, const char* key, float value) {
		const device::Descriptor* d = catalogue(engine.slotAtLane(slot).live_desc()->traits.tag);
		REQUIRE(d != nullptr);
		engine.setField(slot, keyIndex(*d, key), value);
	}
	/// `blocks` host blocks, each handed `input` from its running position (null: silence), the notes at the first.
	void run(int blocks, const std::vector<device::NoteEvent>& notes = {}, const std::vector<float>* input = nullptr) {
		for (int b = 0; b < blocks; ++b) {
			l.assign(kBlock, 0.0f);
			r.assign(kBlock, 0.0f);
			if (input != nullptr) {
				for (int i = 0; i < kBlock; ++i) {
					const size_t at = static_cast<size_t>(now) + static_cast<size_t>(i);
					l[static_cast<size_t>(i)] = at < input->size() ? (*input)[at] : 0.0f;
					r[static_cast<size_t>(i)] = l[static_cast<size_t>(i)];
				}
			}
			const std::vector<device::NoteEvent> in = b == 0 ? notes : std::vector<device::NoteEvent> {};
			engine.setBlockNotes(in.data(), in.size());
			device::TransportClock clock = device::TransportClock::fromSecondsPerBeat(0.5);
			clock.playing = true;
			clock.songPositionSeconds = static_cast<double>(now) / kRate;
			clock.songPositionBeats = clock.songPositionSeconds / 0.5;
			engine.processStereo(l.data(), r.data(), kBlock, backplane::BlockContext { clock });
			outL.insert(outL.end(), l.begin(), l.end());
			outR.insert(outR.end(), r.begin(), r.end());
			now += kBlock;
		}
	}
	[[nodiscard]] std::multiset<int> soundingKeys() const {
		std::multiset<int> keys;
		const rack::ChainVoices* v = engine.chainVoices();
		for (size_t s = 0; v != nullptr && s < rack::ChainVoices::kSlots; ++s) {
			if (v->voice(s).sounding) {
				keys.insert(v->voice(s).key);
			}
		}
		return keys;
	}
};

constexpr int kSettle = 8;   // blocks before a measurement starts
constexpr int kMeasure = 64; // blocks measured: 16384 frames

/// ONE OSCILLATOR (its defaults: a sine at the note, Poly on) in a voiced chain, playing `keys`, measured at `hz`.
std::vector<double> oscillatorPartials(const std::vector<int16_t>& keys, const std::vector<double>& hz) {
	Rig rig(true);
	(void)rig.add("fmsrc");
	std::vector<device::NoteEvent> on;
	for (const int16_t k : keys) {
		on.push_back(note(device::NoteEvent::Kind::On, k));
	}
	rig.run(1, on);
	rig.run(kSettle + kMeasure - 1);
	std::vector<double> out;
	for (const double f : hz) {
		out.push_back(amplitudeAt(rig.outL, static_cast<size_t>(kSettle * kBlock), static_cast<size_t>(kMeasure * kBlock - kSettle * kBlock), f));
	}
	return out;
}

} // namespace

TEST_CASE("chain voices: with no Poly-on generator a voiced chain renders bit for bit what a rack without voices renders, Poly-on effects included") {
	// THE EFFECT-ONLY CHAIN, with every Poly switch ON that can be, played a held chord: the one setting in which a voiced
	// host would run these devices per voice. The generator rule keeps them on the bus over the input.
	const std::vector<float> input = [] {
		std::vector<float> a = sine(static_cast<size_t>(40 * kBlock), 220.0, 0.4f);
		const std::vector<float> b = sine(a.size(), 3100.0, 0.2f);
		for (size_t i = 0; i < a.size(); ++i) {
			a[i] += b[i];
		}
		return a;
	}();
	const auto build = [](Rig& rig) {
		const size_t filter = rig.add("flt1");
		rig.set(filter, "filter_poly", 1.0f);
		rig.set(filter, "filter_cutoff_wide", std::log2(900.0f));
		const size_t smooth = rig.add("smth");
		rig.set(smooth, "smooth_poly", 1.0f); // its default, said again
		const size_t chorus = rig.add("CHOR");
		rig.set(chorus, "chorus_poly", 1.0f);
		(void)rig.add("cmps"); // a Chain inside: handed no voices
	};
	Rig plain(false);
	Rig voiced(true);
	build(plain);
	build(voiced);
	const std::vector<device::NoteEvent> chord = { note(device::NoteEvent::Kind::On, 60), note(device::NoteEvent::Kind::On, 64, 40),
		                                           note(device::NoteEvent::Kind::On, 67, 130) };
	for (Rig* rig : { &plain, &voiced }) {
		rig->run(1, chord, &input);
		rig->run(29, {}, &input);
		rig->run(1, { note(device::NoteEvent::Kind::Off, 64, 17) }, &input);
		rig->run(9, {}, &input);
	}
	// THE ALLOCATOR HEARD THE NOTES (the road it lives on ran), and no voice stage formed.
	CHECK(voiced.soundingKeys() == std::multiset<int> { 60, 67 });
	CHECK(voiced.engine.voiceJoinForTest() == rack::RackEngine::kNoSlot);
	CHECK_FALSE(voiced.engine.anyPerVoice());
	REQUIRE(plain.outL.size() == voiced.outL.size());
	CHECK(std::memcmp(plain.outL.data(), voiced.outL.data(), plain.outL.size() * sizeof(float)) == 0);
	CHECK(std::memcmp(plain.outR.data(), voiced.outR.data(), plain.outR.size() * sizeof(float)) == 0);
	// NOT VACUOUS: the chain did something to the input (the 900 Hz lowpass took most of the 3.1 kHz partial).
	const size_t from = static_cast<size_t>(10 * kBlock);
	const size_t n = static_cast<size_t>(16 * kBlock);
	CHECK(amplitudeAt(plain.outL, from, n, 3100.0) < 0.5 * amplitudeAt(input, from, n, 3100.0));
}

TEST_CASE("chain voices: a Chain device inside a voiced chain is handed no voices") {
	Rig voiced(true);
	CHECK(voiced.engine.voiceCount() == rack::ChainVoices::kSlots);
	const size_t chain = voiced.add("cmps");
	auto* storage = const_cast<void*>(static_cast<const void*>(voiced.engine.slotAtLane(chain).storage.get()));
	rack::RackEngine* inner = rack::engineOf(storage);
	REQUIRE(inner != nullptr);
	CHECK(inner->voiceCount() == 0);
}

TEST_CASE("chain voices: a three-note chord through an Oscillator sounds three partials at its keys, each as loud as the note alone") {
	const std::vector<int16_t> chord = { 57, 64, 69 };
	std::vector<double> hz;
	for (const int16_t k : chord) {
		hz.push_back(hzOf(k));
	}
	const double between = hzOf(61); // a key nobody played
	std::vector<double> withBetween = hz;
	withBetween.push_back(between);
	const std::vector<double> together = oscillatorPartials(chord, withBetween);
	for (size_t i = 0; i < chord.size(); ++i) {
		CAPTURE(chord[i]);
		// THE NOTE ALONE, the reference: the same Oscillator, the same frequency, one voice.
		const double alone = oscillatorPartials({ chord[i] }, { hz[i] })[0];
		CHECK(alone > 0.25);
		CHECK(together[i] == doctest::Approx(alone).epsilon(0.02));
	}
	CHECK(together[3] < 0.01 * together[2]);
}

TEST_CASE("chain voices: one note through an Oscillator sounds one partial, at its key") {
	const std::vector<double> a = oscillatorPartials({ 69 }, { hzOf(69), hzOf(57), hzOf(64) });
	CHECK(a[0] > 0.25);
	CHECK(a[1] < 0.01 * a[0]);
	CHECK(a[2] < 0.01 * a[0]);
}

TEST_CASE("chain voices: the ninth note steals the oldest of eight, and a note-off frees its voice") {
	Rig rig(true);
	const size_t osc = rig.add("fmsrc");
	std::vector<device::NoteEvent> ons;
	for (int16_t k = 60; k < 69; ++k) {
		ons.push_back(note(device::NoteEvent::Kind::On, k, static_cast<uint32_t>((k - 60) * 20)));
	}
	rig.run(1, ons);
	rig.run(1);
	const rack::ChainVoices& v = *rig.engine.chainVoices();
	CHECK(v.limit() == 8);
	CHECK(rig.soundingKeys() == std::multiset<int> { 61, 62, 63, 64, 65, 66, 67, 68 });
	CHECK(v.stealsForTest() == 1);
	CHECK(rig.engine.voiceJoinForTest() == osc);
	rig.run(1, { note(device::NoteEvent::Kind::Off, 64, 100) });
	CHECK(rig.soundingKeys() == std::multiset<int> { 61, 62, 63, 65, 66, 67, 68 });
	// A WILDCARD CHOKE ends every voice.
	device::NoteEvent all = note(device::NoteEvent::Kind::Choke, -1);
	all.noteId = -1;
	all.channel = -1;
	rig.run(1, { all });
	CHECK(rig.soundingKeys().empty());
}

TEST_CASE("chain voices: an Arp ahead of the Oscillator gets voices for the notes it emits, and only those") {
	Rig rig(true);
	(void)rig.add("ARP");
	(void)rig.add("fmsrc");
	const std::vector<int> chord = { 60, 64, 67 };
	std::vector<device::NoteEvent> on;
	for (const int k : chord) {
		on.push_back(note(device::NoteEvent::Kind::On, static_cast<int16_t>(k)));
	}
	std::set<uint64_t> serials;
	std::set<int> started;
	size_t mostAtOnce = 0;
	const auto look = [&] {
		const rack::ChainVoices& v = *rig.engine.chainVoices();
		size_t sounding = 0;
		for (size_t s = 0; s < rack::ChainVoices::kSlots; ++s) {
			if (v.voice(s).sounding) {
				++sounding;
				if (serials.insert(v.voice(s).serial).second) {
					started.insert(v.voice(s).key);
				}
			}
		}
		mostAtOnce = std::max(mostAtOnce, sounding);
	};
	rig.run(1, on);
	look();
	for (int b = 0; b < 400; ++b) { // ~2.1 s at 120 BPM
		rig.run(1);
		look();
	}
	// THE ARP'S STEPS STARTED VOICES — more than the chord's three notes — at the chord's keys, one step at a time.
	CHECK(serials.size() > chord.size());
	CHECK(started == std::set<int>(chord.begin(), chord.end()));
	CHECK(mostAtOnce <= 2); // a step and, at most, the one it overlaps: never the held chord itself
}

TEST_CASE("chain voices: a device ahead of the generator processes the input on the bus, and the voices join after it unfiltered") {
	// A 150 Hz LOWPASS (Poly on) BEFORE AN OSCILLATOR, input a 6 kHz tone, an A4 held. The filter must act on the input as it
	// does in a rack without voices, and the voice must join after it: at the generator's place, not through the filter.
	const std::vector<float> input = sine(static_cast<size_t>(80 * kBlock), 6000.0, 0.5f);
	const auto build = [](Rig& rig, bool withOscillator) {
		const size_t filter = rig.add("flt1");
		rig.set(filter, "filter_poly", 1.0f);
		rig.set(filter, "filter_cutoff_wide", std::log2(150.0f));
		if (withOscillator) {
			(void)rig.add("fmsrc");
		}
	};
	Rig voiced(true);
	build(voiced, true);
	Rig reference(false);
	build(reference, false); // the filter alone, on the bus, the input alone
	voiced.run(1, { note(device::NoteEvent::Kind::On, 69) }, &input);
	voiced.run(kSettle + kMeasure - 1, {}, &input);
	reference.run(kSettle + kMeasure, {}, &input);
	CHECK(voiced.engine.anyPerVoice());
	const size_t from = static_cast<size_t>(kSettle * kBlock);
	const size_t n = static_cast<size_t>((kMeasure - kSettle) * kBlock);
	const double inputHigh = amplitudeAt(input, from, n, 6000.0);
	const double refHigh = amplitudeAt(reference.outL, from, n, 6000.0);
	const double gotHigh = amplitudeAt(voiced.outL, from, n, 6000.0);
	CHECK(refHigh < 0.05 * inputHigh); // the filter does filter
	CHECK(gotHigh == doctest::Approx(refHigh).epsilon(0.02).scale(0.0));
	CHECK(std::abs(gotHigh - refHigh) < 0.002 * inputHigh);
	// THE VOICE IS AS LOUD AS AN OSCILLATOR ALONE: it did not pass the 150 Hz lowpass.
	const double alone = oscillatorPartials({ 69 }, { 440.0 })[0];
	CHECK(alone > 0.25);
	CHECK(amplitudeAt(voiced.outL, from, n, 440.0) == doctest::Approx(alone).epsilon(0.02));
}

TEST_CASE("chain voices: the voiced road allocates nothing on the audio thread, through notes, steals and offs") {
	Rig rig(true);
	(void)rig.add("ARP");
	(void)rig.add("fmsrc");
	(void)rig.add("smth");
	rig.run(4);
	// THE TRANSPORT PLAYS, so the Arp steps inside the window (with no tempo it plays nothing, and a window over it proved nothing
	// about its steps): each block's clock is computed here, a value with nothing to allocate.
	const auto clockAt = [&](uint64_t at) {
		device::TransportClock clock = device::TransportClock::fromSecondsPerBeat(0.5);
		clock.playing = true;
		clock.songPositionSeconds = static_cast<double>(at) / kRate;
		clock.songPositionBeats = clock.songPositionSeconds / 0.5;
		return backplane::BlockContext { clock };
	};
	const rack::ChainVoices& voices = *rig.engine.chainVoices();
	uint64_t newestBefore = 0;
	for (size_t s = 0; s < rack::ChainVoices::kSlots; ++s) {
		newestBefore = std::max(newestBefore, voices.voice(s).serial);
	}
	std::vector<device::NoteEvent> many;
	for (int16_t k = 48; k < 60; ++k) {
		many.push_back(note(device::NoteEvent::Kind::On, k, static_cast<uint32_t>(k - 48) * 7));
	}
	rig.outL.reserve(rig.outL.size() + 64 * kBlock);
	rig.outR.reserve(rig.outR.size() + 64 * kBlock);
	rig.l.reserve(kBlock);
	rig.r.reserve(kBlock);
	uint64_t allocs = 0;
	{
		const AllocWindow window;
		std::vector<device::NoteEvent> none;
		for (int b = 0; b < 256; ++b) { // 1.4 s at 120 BPM: ten and more of the Arp's sixteenths
			const std::vector<device::NoteEvent>& in = b == 0 ? many : none;
			rig.engine.setBlockNotes(in.data(), in.size());
			std::fill(rig.l.begin(), rig.l.end(), 0.0f);
			std::fill(rig.r.begin(), rig.r.end(), 0.0f);
			rig.engine.processStereo(rig.l.data(), rig.r.data(), kBlock, clockAt(rig.now));
			rig.now += kBlock;
		}
		allocs = window.allocs();
	}
	CHECK(allocs == 0);
	// NOT VACUOUS: the Arp stepped in the window, each step a voice the allocator started.
	uint64_t newestAfter = 0;
	for (size_t s = 0; s < rack::ChainVoices::kSlots; ++s) {
		newestAfter = std::max(newestAfter, voices.voice(s).serial);
	}
	CHECK(newestAfter > newestBefore + 4);
}

TEST_CASE("chain voices: a dense MIDI controller stream through an Arp and the voices allocates nothing, and every controller arrives") {
	Rig rig(true);
	(void)rig.add("ARP");
	(void)rig.add("fmsrc");
	rig.run(4);
	const auto clockAt = [&](uint64_t at) {
		device::TransportClock clock = device::TransportClock::fromSecondsPerBeat(0.5);
		clock.playing = true;
		clock.songPositionSeconds = static_cast<double>(at) / kRate;
		clock.songPositionBeats = clock.songPositionSeconds / 0.5;
		return backplane::BlockContext { clock };
	};
	// EVERY BLOCK: 64 PITCH-BEND MESSAGES, one every four samples (a dense wheel), and a chord in the first.
	std::vector<device::NoteEvent> first, rest;
	for (uint32_t i = 0; i < 64; ++i) {
		device::NoteEvent e {};
		e.kind = device::NoteEvent::Kind::Midi;
		e.timeSamples = i * 4;
		e.noteId = -1;
		e.key = -1;
		e.channel = 0;
		e.midiStatus = 0xE0;
		e.midiData1 = static_cast<uint8_t>(i);
		e.midiData2 = 0x40;
		rest.push_back(e);
	}
	first = rest;
	first.insert(first.begin(), note(device::NoteEvent::Kind::On, 64));
	first.insert(first.begin(), note(device::NoteEvent::Kind::On, 60));
	rig.l.reserve(kBlock);
	rig.r.reserve(kBlock);
	uint64_t allocs = 0;
	size_t controllersOut = 0;
	{
		const AllocWindow window;
		for (int b = 0; b < 128; ++b) {
			const std::vector<device::NoteEvent>& in = b == 0 ? first : rest;
			rig.engine.setBlockNotes(in.data(), in.size());
			std::fill(rig.l.begin(), rig.l.end(), 0.0f);
			std::fill(rig.r.begin(), rig.r.end(), 0.0f);
			rig.engine.processStereo(rig.l.data(), rig.r.data(), kBlock, clockAt(rig.now));
			rig.now += kBlock;
			for (const device::NoteEvent& e : rig.engine.blockNotesOut()) {
				controllersOut += device::isControllerEvent(e) ? 1u : 0u;
			}
		}
		allocs = window.allocs();
	}
	CHECK(allocs == 0);
	// NOT VACUOUS: every bend came out the far side of the Arp.
	CHECK(controllersOut == 128u * 64u);
}
