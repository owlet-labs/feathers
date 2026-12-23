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

// THE SAMPLER: its read head by value against the sine it reads, its file road's refusals, the pointer a patch stores,
// and the device in a chain that owns its voices — one shared sample, a one-shot that outlives its key, and the engine's
// promises about voices nothing holds.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"
#include "test_heap.h"

#include "fx/sampler/sample_data.h"
#include "fx/sampler/sample_file.h"
#include "fx/sampler/sample_reader.h"
#include "fx/sampler/sampler_types.h"
#include "plugin/device_registry.h"
#include "rack/chain_voices.h"
#include "rack/rack_axes.h"
#include "rack/rack_engine.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <new>
#include <set>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#include <process.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

using namespace feathers;
namespace fs = std::filesystem;
namespace smp = feathers::fx::sampler;

//--------------------------------------------------------------------------------------------------//
// THE ALLOCATION COUNTER, PER THREAD: only the thread that opened the window is counted, so a      //
// second thread loading files while the audio thread renders is not mistaken for the audio thread. //
//--------------------------------------------------------------------------------------------------//
namespace {
thread_local bool tCounting = false;
std::atomic<uint64_t> gAllocs { 0 };
std::atomic<uint64_t> gFrees { 0 };
struct AudioWindow {
	AudioWindow() {
		gAllocs.store(0);
		gFrees.store(0);
		tCounting = true;
	}
	~AudioWindow() { tCounting = false; }
};
void noteAlloc() noexcept {
	if (tCounting) {
		gAllocs.fetch_add(1, std::memory_order_relaxed);
	}
}
void noteFree(void* p) noexcept {
	if (tCounting && p != nullptr) {
		gFrees.fetch_add(1, std::memory_order_relaxed);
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
[[gnu::noinline]] void operator delete(void* p) noexcept {
	noteFree(p);
	feathers::test::heapFree(p);
}
void operator delete[](void* p) noexcept { operator delete(p); }
void operator delete(void* p, std::size_t) noexcept { operator delete(p); }
void operator delete[](void* p, std::size_t) noexcept { operator delete(p); }
void operator delete(void* p, std::align_val_t) noexcept { operator delete(p); }
void operator delete[](void* p, std::align_val_t) noexcept { operator delete(p); }
void operator delete(void* p, std::size_t, std::align_val_t) noexcept { operator delete(p); }
void operator delete[](void* p, std::size_t, std::align_val_t) noexcept { operator delete(p); }
#pragma GCC diagnostic pop
#include "nothrow_new_forwarding.h"

namespace {

constexpr double kRate = 48000.0;
constexpr int kBlock = 256;
constexpr double kPi = 3.14159265358979323846;

/// THE AMPLITUDE OF ONE SINE AT `hz` in `x` (Hann-windowed Goertzel, scaled so a unit sine reads 1).
double amplitudeAt(const std::vector<float>& x, size_t from, size_t n, double hz) {
	const double w = 2.0 * kPi * hz / kRate;
	double re = 0.0;
	double im = 0.0;
	double win = 0.0;
	for (size_t i = 0; i < n; ++i) {
		const double hann = 0.5 - 0.5 * std::cos(2.0 * kPi * static_cast<double>(i) / static_cast<double>(n - 1));
		const double v = hann * static_cast<double>(x[from + i]);
		re += v * std::cos(w * static_cast<double>(i));
		im -= v * std::sin(w * static_cast<double>(i));
		win += hann;
	}
	return 2.0 * std::sqrt(re * re + im * im) / win;
}

/// A SINE OF `frames` SAMPLES at `hz` and file rate `rate`, amplitude `amp`: the sample a case plays, written down here.
std::vector<float> sineFrames(size_t frames, double hz, double rate, float amp = 0.5f) {
	std::vector<float> v(frames);
	for (size_t i = 0; i < frames; ++i) {
		v[i] = amp * static_cast<float>(std::sin(2.0 * kPi * hz * static_cast<double>(i) / rate));
	}
	return v;
}

/// THE SINE'S VALUE AT A FRACTIONAL POSITION, restated from its formula (never from the device).
double sineAt(double pos, double hz, double rate, double amp = 0.5) { return amp * std::sin(2.0 * kPi * hz * pos / rate); }

//--------------------------------------------------------------------------------------------------//
// FILES, WRITTEN BY HAND FROM THE FORMATS' OWN LAYOUTS.                                            //
//--------------------------------------------------------------------------------------------------//

void put(std::vector<uint8_t>& b, uint64_t v, int n) {
	for (int i = 0; i < n; ++i) {
		b.push_back(static_cast<uint8_t>(v >> (8 * i)));
	}
}
void putBE(std::vector<uint8_t>& b, uint64_t v, int n) {
	for (int i = n - 1; i >= 0; --i) {
		b.push_back(static_cast<uint8_t>(v >> (8 * i)));
	}
}
void tag(std::vector<uint8_t>& b, const char* t) { b.insert(b.end(), t, t + 4); }

/// RIFF/WAVE, IEEE float 32 (format 3), interleaved. `declaredFrames` overrides what the data chunk claims (a truncation).
std::vector<uint8_t> wavF32(const std::vector<std::vector<float>>& ch, unsigned rate, size_t declaredFrames = 0) {
	const size_t channels = ch.size();
	const size_t frames = ch.empty() ? 0 : ch[0].size();
	const size_t claim = declaredFrames != 0 ? declaredFrames : frames;
	std::vector<uint8_t> b;
	tag(b, "RIFF");
	put(b, 36 + claim * channels * 4, 4);
	tag(b, "WAVE");
	tag(b, "fmt ");
	put(b, 16, 4);
	put(b, 3, 2);
	put(b, channels, 2);
	put(b, rate, 4);
	put(b, rate * channels * 4, 4);
	put(b, channels * 4, 2);
	put(b, 32, 2);
	tag(b, "data");
	put(b, claim * channels * 4, 4);
	for (size_t i = 0; i < frames; ++i) {
		for (size_t c = 0; c < channels; ++c) {
			uint32_t bits = 0;
			std::memcpy(&bits, &ch[c][i], 4);
			put(b, bits, 4);
		}
	}
	return b;
}

/// A RIFF/WAVE HEADER ONLY, PCM 8-bit mono, claiming `frames` frames; the caller extends the file to hold them.
std::vector<uint8_t> wav8Header(uint64_t frames, unsigned rate) {
	std::vector<uint8_t> b;
	tag(b, "RIFF");
	put(b, 36 + frames, 4);
	tag(b, "WAVE");
	tag(b, "fmt ");
	put(b, 16, 4);
	put(b, 1, 2);
	put(b, 1, 2);
	put(b, rate, 4);
	put(b, rate, 4);
	put(b, 1, 2);
	put(b, 8, 2);
	tag(b, "data");
	put(b, frames, 4);
	return b;
}

/// AIFF, 16-bit big-endian PCM, mono, at 48 kHz (its rate as an 80-bit extended: exponent 16383 + 15, mantissa 48000 << 48).
std::vector<uint8_t> aiff16(const std::vector<int16_t>& s) {
	std::vector<uint8_t> b;
	tag(b, "FORM");
	putBE(b, 4 + 8 + 18 + 8 + 8 + s.size() * 2, 4);
	tag(b, "AIFF");
	tag(b, "COMM");
	putBE(b, 18, 4);
	putBE(b, 1, 2);
	putBE(b, s.size(), 4);
	putBE(b, 16, 2);
	putBE(b, 0x400E, 2);
	putBE(b, 48000ull << 48, 8);
	tag(b, "SSND");
	putBE(b, 8 + s.size() * 2, 4);
	putBE(b, 0, 4);
	putBE(b, 0, 4);
	for (const int16_t v : s) {
		putBE(b, static_cast<uint16_t>(v), 2);
	}
	return b;
}

/// FLAC, from the format's own layout: a STREAMINFO block, then frames of 4096 samples, one mono channel, 16-bit, each a single
/// VERBATIM subframe (no prediction), every header closed by its CRC-8 and every frame by its CRC-16. `s.size()` a multiple of 4096.
std::vector<uint8_t> flac16(const std::vector<int16_t>& s) {
	const auto crc8 = [](const std::vector<uint8_t>& b, size_t from, size_t to) {
		uint8_t c = 0;
		for (size_t i = from; i < to; ++i) {
			c ^= b[i];
			for (int k = 0; k < 8; ++k) {
				c = static_cast<uint8_t>((c & 0x80) != 0 ? (c << 1) ^ 0x07 : c << 1);
			}
		}
		return c;
	};
	const auto crc16 = [](const std::vector<uint8_t>& b, size_t from, size_t to) {
		uint16_t c = 0;
		for (size_t i = from; i < to; ++i) {
			c ^= static_cast<uint16_t>(b[i] << 8);
			for (int k = 0; k < 8; ++k) {
				c = static_cast<uint16_t>((c & 0x8000) != 0 ? (c << 1) ^ 0x8005 : c << 1);
			}
		}
		return c;
	};
	constexpr size_t kBlockSize = 4096;
	std::vector<uint8_t> b;
	tag(b, "fLaC");
	b.push_back(0x80); // last metadata block, type 0 (STREAMINFO)
	putBE(b, 34, 3);
	putBE(b, kBlockSize, 2);
	putBE(b, kBlockSize, 2);
	putBE(b, 0, 3);
	putBE(b, 0, 3);
	// sample rate (20 bits) 48000, channels - 1 (3 bits) 0, bits - 1 (5 bits) 15, total samples (36 bits)
	const uint64_t packed = (static_cast<uint64_t>(48000) << 44) | (static_cast<uint64_t>(0) << 41) | (static_cast<uint64_t>(15) << 36)
	                        | static_cast<uint64_t>(s.size());
	putBE(b, packed, 8);
	for (int i = 0; i < 16; ++i) {
		b.push_back(0); // no MD5
	}
	for (size_t f = 0; f * kBlockSize < s.size(); ++f) {
		const size_t start = b.size();
		b.push_back(0xFF);
		b.push_back(0xF8);         // sync, fixed block size
		b.push_back(0xCA);         // 4096 samples (1100), 48 kHz (1010)
		b.push_back(0x08);         // mono (0000), 16 bits (100), reserved 0
		b.push_back(static_cast<uint8_t>(f)); // the frame number, one byte while it is under 128
		b.push_back(crc8(b, start, b.size()));
		b.push_back(0x02);         // subframe: VERBATIM, no wasted bits
		for (size_t i = 0; i < kBlockSize; ++i) {
			putBE(b, static_cast<uint16_t>(s[f * kBlockSize + i]), 2);
		}
		putBE(b, crc16(b, start, b.size()), 2);
	}
	return b;
}

void writeFile(const fs::path& p, const std::vector<uint8_t>& bytes) {
	fs::create_directories(p.parent_path());
	std::ofstream out(p, std::ios::binary | std::ios::trunc);
	out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

int processId() {
#if defined(_WIN32)
	return _getpid();
#else
	return static_cast<int>(::getpid());
#endif
}

void setSampleRoot(const fs::path* root) {
#if defined(_WIN32)
	_putenv_s("FEATHERS_SAMPLE_ROOT", root != nullptr ? root->string().c_str() : "");
#else
	if (root != nullptr) {
		::setenv("FEATHERS_SAMPLE_ROOT", root->string().c_str(), 1);
	}
	else {
		::unsetenv("FEATHERS_SAMPLE_ROOT");
	}
#endif
}

/// A SCRATCH FOLDER FOR ONE CASE, with the sample folder inside it named by `FEATHERS_SAMPLE_ROOT` (never a real home).
struct Scratch {
	fs::path dir;
	fs::path root;
	Scratch() {
		static int n = 0;
		dir = fs::temp_directory_path() / ("feathers-sampler-" + std::to_string(processId()) + "-" + std::to_string(++n));
		fs::remove_all(dir);
		root = dir / "Samples";
		fs::create_directories(root);
		setSampleRoot(&root);
	}
	~Scratch() {
		setSampleRoot(nullptr);
		std::error_code ec;
		fs::remove_all(dir, ec);
	}
	Scratch(const Scratch&) = delete;
	Scratch& operator=(const Scratch&) = delete;
};

//--------------------------------------------------------------------------------------------------//
// THE KERNEL ALONE.                                                                                 //
//--------------------------------------------------------------------------------------------------//

std::shared_ptr<const smp::SampleBuffers> buffersOf(const std::vector<float>& left, double rate, const std::vector<float>* right = nullptr) {
	smp::Decoded d;
	d.error = smp::LoadError::Ok;
	d.channels = right != nullptr ? 2u : 1u;
	d.rate = rate;
	d.frames = left.size();
	d.left = left;
	if (right != nullptr) {
		d.right = *right;
	}
	auto b = smp::buildSampleBuffers(d);
	REQUIRE(b != nullptr);
	return b;
}

smp::Region whole(const smp::SampleBuffers& b) {
	smp::Region r;
	r.start = 0.0;
	r.end = static_cast<double>(b.frames);
	return r;
}

/// RENDER `n` FRAMES of `head` at `step` into a fresh buffer.
std::vector<float> renderHead(smp::ReadHead& head, const smp::SampleBuffers& b, const smp::Region& r, double step, int n) {
	std::vector<float> out(static_cast<size_t>(n), 0.0f);
	head.render(b, r, step, 1.0f, out.data(), nullptr, n);
	return out;
}

//--------------------------------------------------------------------------------------------------//
// THE DEVICE IN A CHAIN THAT OWNS ITS VOICES (the chain plugin's shape).                            //
//--------------------------------------------------------------------------------------------------//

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

struct Rig {
	device::Catalogue catalogue = hostCatalogue();
	rack::RackEngine engine { rack::kRackAxes, catalogue };
	std::vector<float> l, r;
	std::vector<float> outL, outR;
	uint64_t now = 0;

	Rig() {
		engine.enableChainVoices();
		engine.prepare(kRate, 4096);
		l.reserve(kBlock);
		r.reserve(kBlock);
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
	void* bus(size_t slot) { return const_cast<void*>(static_cast<const void*>(engine.slotAtLane(slot).storage.get())); }
	const void* voice(size_t slot, size_t v) { return engine.slotAtLane(slot).voices.at(v).get(); }
	/// One host block, `notes` in it; appended to the output.
	void block(const std::vector<device::NoteEvent>& notes = {}) {
		l.assign(kBlock, 0.0f);
		r.assign(kBlock, 0.0f);
		engine.setBlockNotes(notes.data(), notes.size());
		device::TransportClock clock = device::TransportClock::fromSecondsPerBeat(0.5);
		clock.songPositionSeconds = static_cast<double>(now) / kRate;
		engine.processStereo(l.data(), r.data(), kBlock, backplane::BlockContext { clock });
		outL.insert(outL.end(), l.begin(), l.end());
		outR.insert(outR.end(), r.begin(), r.end());
		now += kBlock;
	}
	void run(int blocks, const std::vector<device::NoteEvent>& first = {}) {
		for (int b = 0; b < blocks; ++b) {
			block(b == 0 ? first : std::vector<device::NoteEvent> {});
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

/// A RIG WITH A SAMPLER, the file at `path` loaded through the editor's road.
size_t addSamplerWith(Rig& rig, const fs::path& path) {
	const size_t s = rig.add("sampler");
	const smp::LoadResult lr = smp::loadFile(rig.bus(s), path.string());
	REQUIRE_MESSAGE(lr.ok, lr.reason);
	return s;
}

/// THE BODY THE DEVICE WRITES.
std::vector<uint8_t> bodyOf(const void* storage) {
	std::vector<uint8_t> out;
	device::ByteSink sink { &out, [](void* ctx, const uint8_t* data, size_t bytes) {
		                       auto* v = static_cast<std::vector<uint8_t>*>(ctx);
		                       v->insert(v->end(), data, data + bytes);
	                       } };
	REQUIRE(smp::kBodyOps.saveState(storage, sink));
	return out;
}

constexpr double kToneHz = 375.0; // 128 samples a period at 48 kHz
constexpr size_t kEdge = 96;      // the chain voice's 2 ms attack edge at 48 kHz

} // namespace

//==================================================================================================//
// THE READ HEAD, BY VALUE                                                                           //
//==================================================================================================//

TEST_CASE("sampler kernel: a sine read at steps 1, 2 and 0.5 is the sine at the stepped positions, by value") {
	smp::warmSincBank();
	const auto b = buffersOf(sineFrames(48000, kToneHz, kRate), kRate);
	for (const double step : { 1.0, 2.0, 0.5 }) {
		CAPTURE(step);
		smp::ReadHead head;
		head.prepare(kRate);
		head.begin(whole(*b), false);
		const std::vector<float> out = renderHead(head, *b, whole(*b), step, 4096);
		// THE LEVEL AND BAND the step takes: level 1 at a step of 2 (one octave up), level 0 otherwise; band 0 at every step
		// that is a whole octave or less.
		CHECK(head.levelForTest() == (step >= 2.0 ? 1 : 0));
		CHECK(head.bandForTest() == 0);
		double worst = 0.0;
		for (size_t i = 64; i < out.size(); ++i) { // past the file's first 32 samples' reach into its zero padding
			worst = std::max(worst, std::abs(static_cast<double>(out[i]) - sineAt(static_cast<double>(i) * step, kToneHz, kRate)));
		}
		CHECK(worst < 2.0e-3);
		CHECK(head.position() == doctest::Approx(4096.0 * step));
	}
}

TEST_CASE("sampler kernel: reversed, the head plays from End back to Start and stops there") {
	smp::warmSincBank();
	const auto b = buffersOf(sineFrames(4800, kToneHz, kRate), kRate);
	smp::Region r = whole(*b);
	r.start = 1000.0;
	r.end = 3000.0;
	smp::ReadHead head;
	head.prepare(kRate);
	head.begin(r, true);
	CHECK(head.position() == doctest::Approx(3000.0));
	const std::vector<float> out = renderHead(head, *b, r, -1.0, 2100);
	double worst = 0.0;
	for (size_t i = 0; i < 1800; ++i) { // before the last 2 ms' fade toward Start
		worst = std::max(worst, std::abs(static_cast<double>(out[i]) - sineAt(3000.0 - static_cast<double>(i), kToneHz, kRate)));
	}
	CHECK(worst < 2.0e-3);
	CHECK_FALSE(head.playing());
	for (size_t i = 2000; i < out.size(); ++i) {
		REQUIRE(out[i] == 0.0f); // nothing after Start
	}
}

TEST_CASE("sampler kernel: Start, End and the loop place the head where the region says, wrapping by the loop's length") {
	smp::warmSincBank();
	const auto b = buffersOf(sineFrames(48000, kToneHz, kRate), kRate);
	smp::Region r;
	r.start = 12000.0;
	r.end = 36000.0;
	r.loop = true;
	r.loopStart = 19200.0;
	r.loopEnd = 28800.0;
	for (const double step : { 1.0, 1.5 }) {
		CAPTURE(step);
		smp::ReadHead head;
		head.prepare(kRate);
		head.begin(r, false);
		CHECK(head.position() == doctest::Approx(12000.0));
		int done = 0;
		for (const int n : { 1000, 9000, 20000, 33000 }) {
			(void)renderHead(head, *b, r, step, n - done);
			done = n;
			// RESTATED: the head moves by `step` a sample; once it passes Loop End it is Loop Start plus how far past, modulo the loop.
			const double straight = 12000.0 + step * static_cast<double>(n);
			const double expected = straight < 28800.0 ? straight : 19200.0 + std::fmod(straight - 19200.0, 9600.0);
			const auto wraps = straight < 28800.0 ? 0u : static_cast<uint64_t>(std::floor((straight - 19200.0) / 9600.0));
			CAPTURE(n);
			CHECK(head.position() == doctest::Approx(expected).epsilon(1e-9));
			CHECK(head.wrapsForTest() == wraps);
			CHECK(head.playing());
		}
	}
	// REVERSED, it wraps at Loop Start back to Loop End.
	smp::ReadHead back;
	back.prepare(kRate);
	back.begin(r, true);
	(void)renderHead(back, *b, r, -1.0, 7200 + 9600 + 100); // End to Loop End (7200), round the loop once, 100 more
	CHECK(back.position() == doctest::Approx(28800.0 - 100.0));
	CHECK(back.wrapsForTest() == 1);
}

TEST_CASE("sampler kernel: a region played to End stops there, exactly silent after, faded over its last 2 ms") {
	smp::warmSincBank();
	const auto b = buffersOf(std::vector<float>(48000, 0.5f), kRate); // a constant: what the fade does is all that moves
	smp::Region r;
	r.start = 0.0;
	r.end = 4800.0;
	smp::ReadHead head;
	head.prepare(kRate);
	head.begin(r, false);
	const std::vector<float> out = renderHead(head, *b, r, 1.0, 6000);
	CHECK_FALSE(head.playing());
	CHECK(out[2000] == doctest::Approx(0.5).epsilon(1e-4));
	// THE FADE, restated: the gain is (End - position) / 96 over the last 96 samples.
	CHECK(std::abs(out[4800 - 48] - 0.5f * 48.0f / 96.0f) < 1e-3f);
	CHECK(std::abs(out[4799]) <= 0.5f / 96.0f + 1e-4f);
	for (size_t i = 4800; i < out.size(); ++i) {
		REQUIRE(out[i] == 0.0f);
	}
}

TEST_CASE("sampler kernel: content above the output's Nyquist is cut, not folded back, when the sample is pitched up") {
	smp::warmSincBank();
	const auto low = buffersOf(sineFrames(96000, 1000.0, kRate, 1.0f), kRate);
	// A STEP OF 1.5: 19.2 kHz would land at 28.8 kHz and fold to 19.2 kHz; a step of 2.3: at 44.16 kHz, folding to 3.84 kHz;
	// a step of 3: 9.6 kHz (inside the file's passband, so only an octave level can take it out) at 28.8 kHz, folding to 19.2 kHz.
	struct Case {
		double step;
		double tone;
		double alias;
	};
	for (const Case c : { Case { 1.5, 19200.0, 19200.0 }, Case { 2.3, 19200.0, 48000.0 - 19200.0 * 2.3 }, Case { 3.0, 9600.0, 19200.0 } }) {
		CAPTURE(c.step);
		const auto high = buffersOf(sineFrames(96000, c.tone, kRate, 1.0f), kRate);
		smp::ReadHead h;
		h.prepare(kRate);
		h.begin(whole(*high), false);
		const std::vector<float> folded = renderHead(h, *high, whole(*high), c.step, 16384);
		CHECK(amplitudeAt(folded, 1024, 8192, c.alias) < 3.0e-3); // more than 50 dB down
		// NOT VACUOUS: the passband is still there, at its stepped frequency, at full level.
		smp::ReadHead p;
		p.prepare(kRate);
		p.begin(whole(*low), false);
		const std::vector<float> passed = renderHead(p, *low, whole(*low), c.step, 16384);
		CHECK(amplitudeAt(passed, 1024, 8192, 1000.0 * c.step) == doctest::Approx(1.0).epsilon(0.01));
	}
}

TEST_CASE("sampler kernel: a stopped head (Speed 0) fades out over 2 ms, is then exactly silent, and holds its place") {
	smp::warmSincBank();
	const auto b = buffersOf(std::vector<float>(48000, 0.5f), kRate);
	smp::ReadHead head;
	head.prepare(kRate);
	head.begin(whole(*b), false);
	(void)renderHead(head, *b, whole(*b), 1.0, 1000);
	const std::vector<float> out = renderHead(head, *b, whole(*b), 0.0, 400);
	CHECK(head.position() == doctest::Approx(1000.0));
	CHECK(out[0] == doctest::Approx(0.5f * 95.0f / 96.0f).epsilon(1e-3));
	for (size_t i = 96; i < out.size(); ++i) {
		REQUIRE(out[i] == 0.0f);
	}
	CHECK_FALSE(head.playing());
	CHECK(head.running());
}

//==================================================================================================//
// THE FILE ROAD                                                                                     //
//==================================================================================================//

TEST_CASE("sampler file: a float WAV and a 16-bit AIFF are taken, at their rate and channels, sample for sample") {
	const Scratch s;
	const std::vector<float> left = sineFrames(1000, kToneHz, 44100.0);
	const std::vector<float> right = sineFrames(1000, 2.0 * kToneHz, 44100.0);
	writeFile(s.root / "two.wav", wavF32({ left, right }, 44100));
	std::vector<uint8_t> bytes;
	REQUIRE(smp::readFileBounded((s.root / "two.wav").string(), bytes) == smp::LoadError::Ok);
	const smp::Decoded d = smp::decodeBytes(bytes.data(), bytes.size());
	REQUIRE(d.error == smp::LoadError::Ok);
	CHECK(d.channels == 2);
	CHECK(d.rate == 44100.0);
	CHECK(d.frames == 1000);
	CHECK(d.left == left);
	CHECK(d.right == right);

	std::vector<int16_t> pcm(500);
	for (size_t i = 0; i < pcm.size(); ++i) {
		pcm[i] = static_cast<int16_t>(static_cast<int>(i * 61) % 30000 - 15000);
	}
	writeFile(s.root / "one.aiff", aiff16(pcm));
	REQUIRE(smp::readFileBounded((s.root / "one.aiff").string(), bytes) == smp::LoadError::Ok);
	const smp::Decoded a = smp::decodeBytes(bytes.data(), bytes.size());
	REQUIRE(a.error == smp::LoadError::Ok);
	CHECK(a.channels == 1);
	CHECK(a.rate == 48000.0);
	REQUIRE(a.frames == pcm.size());
	for (size_t i = 0; i < pcm.size(); ++i) {
		REQUIRE(a.left[i] == doctest::Approx(static_cast<double>(pcm[i]) / 32768.0).epsilon(1e-6));
	}
}

#if !defined(_WIN32)
TEST_CASE("sampler file: a FIFO, a device, a directory and a link to a FIFO are refused as not a file, a link to a WAV is taken through it") {
	const Scratch s;
	std::vector<uint8_t> bytes;
	const fs::path fifo = s.dir / "pipe.wav";
	REQUIRE(::mkfifo(fifo.c_str(), 0600) == 0);
	CHECK(smp::readFileBounded(fifo.string(), bytes) == smp::LoadError::NotRegular);
	const fs::path dev = s.dir / "null.wav";
	fs::create_symlink("/dev/null", dev);
	CHECK(smp::readFileBounded(dev.string(), bytes) == smp::LoadError::NotRegular);
	fs::create_directories(s.dir / "folder.wav");
	CHECK(smp::readFileBounded((s.dir / "folder.wav").string(), bytes) == smp::LoadError::NotRegular);
	const fs::path toFifo = s.dir / "tofifo.wav";
	fs::create_symlink(fifo, toFifo);
	CHECK(smp::readFileBounded(toFifo.string(), bytes) == smp::LoadError::NotRegular);
	// A LINK TO A REAL WAV is the WAV.
	writeFile(s.dir / "real.wav", wavF32({ sineFrames(100, kToneHz, kRate) }, 48000));
	fs::create_symlink(s.dir / "real.wav", s.dir / "link.wav");
	CHECK(smp::readFileBounded((s.dir / "link.wav").string(), bytes) == smp::LoadError::Ok);
	CHECK(bytes.size() == fs::file_size(s.dir / "real.wav"));
	CHECK(smp::readFileBounded((s.dir / "absent.wav").string(), bytes) == smp::LoadError::Missing);
}
#endif

TEST_CASE("sampler file: a wrong extension and a file over 256 MiB are refused before a byte is read") {
	const Scratch s;
	std::vector<uint8_t> bytes;
	writeFile(s.dir / "tone.txt", wavF32({ sineFrames(100, kToneHz, kRate) }, 48000));
	CHECK(smp::readFileBounded((s.dir / "tone.txt").string(), bytes) == smp::LoadError::BadExtension);
	// SPARSE: the size is what the check reads, so the case costs no disk.
	const fs::path big = s.dir / "big.wav";
	writeFile(big, wav8Header(16, 48000));
	fs::resize_file(big, smp::kMaxFileBytes + 1);
	CHECK(smp::readFileBounded(big.string(), bytes) == smp::LoadError::TooLarge);
	CHECK(bytes.empty());
}

TEST_CASE("sampler file: malformed, cut short, too long, three channels and a 4 kHz rate are refused with their reasons") {
	std::vector<uint8_t> junk(4096);
	for (size_t i = 0; i < junk.size(); ++i) {
		junk[i] = static_cast<uint8_t>(i * 37 + 11);
	}
	CHECK(smp::decodeBytes(junk.data(), junk.size()).error == smp::LoadError::Malformed);
	std::vector<uint8_t> flacJunk = junk;
	std::memcpy(flacJunk.data(), "fLaC", 4);
	CHECK(smp::decodeBytes(flacJunk.data(), flacJunk.size()).error == smp::LoadError::Malformed);

	// CUT SHORT: the data chunk claims 2000 frames and holds 1000.
	const std::vector<uint8_t> cut = wavF32({ sineFrames(1000, kToneHz, kRate) }, 48000, 2000);
	CHECK(smp::decodeBytes(cut.data(), cut.size()).error == smp::LoadError::Truncated);

	// TOO LONG: 8-bit mono claiming one sample over the cap, refused from its header before a decode buffer is made.
	std::vector<uint8_t> longOne = wav8Header(smp::kMaxDecodedSamples + 1, 48000);
	longOne.resize(longOne.size() + static_cast<size_t>(smp::kMaxDecodedSamples) + 1, 128);
	CHECK(smp::decodeBytes(longOne.data(), longOne.size()).error == smp::LoadError::TooLong);
	longOne = {};

	const std::vector<float> t = sineFrames(100, kToneHz, kRate);
	const std::vector<uint8_t> three = wavF32({ t, t, t }, 48000);
	CHECK(smp::decodeBytes(three.data(), three.size()).error == smp::LoadError::TooManyChannels);
	const std::vector<uint8_t> slow = wavF32({ t }, 4000);
	CHECK(smp::decodeBytes(slow.data(), slow.size()).error == smp::LoadError::BadRate);
	// NOT VACUOUS: the same writer's ordinary file is taken.
	const std::vector<uint8_t> fine = wavF32({ t }, 48000);
	CHECK(smp::decodeBytes(fine.data(), fine.size()).error == smp::LoadError::Ok);
	// AND A FLOAT FILE'S NON-FINITE SAMPLES are silence, its huge ones held to +18 dB.
	std::vector<float> wild = t;
	wild[3] = std::numeric_limits<float>::quiet_NaN();
	wild[4] = std::numeric_limits<float>::infinity();
	wild[5] = 1.0e30f;
	const std::vector<uint8_t> w = wavF32({ wild }, 48000);
	const smp::Decoded dw = smp::decodeBytes(w.data(), w.size());
	REQUIRE(dw.error == smp::LoadError::Ok);
	CHECK(dw.left[3] == 0.0f);
	CHECK(dw.left[4] == 0.0f);
	CHECK(dw.left[5] == smp::kMaxSampleMagnitude);
}

//==================================================================================================//
// THE POINTER A PATCH STORES                                                                        //
//==================================================================================================//

TEST_CASE("sampler pointer: a file under the sample folder is saved relative, and a fresh instance loads it and plays the same samples") {
	const Scratch s;
	const fs::path file = s.root / "kit" / "tone.wav";
	const std::vector<uint8_t> bytes = wavF32({ sineFrames(24000, kToneHz, kRate) }, 48000);
	writeFile(file, bytes);
	Rig a;
	const size_t sa = addSamplerWith(a, file);
	const std::vector<uint8_t> body = bodyOf(a.bus(sa));
	bool has = false;
	smp::SamplePointer p;
	REQUIRE(smp::decodePointer(body.data(), body.size(), has, p));
	CHECK(has);
	CHECK(p.relative);
	CHECK(p.path == "kit/tone.wav");
	CHECK(p.bytes == bytes.size());
	CHECK(p.hash == smp::fnv1a64(bytes.data(), bytes.size())); // restated over the bytes this case wrote
	CHECK(smp::locationNote(a.bus(sa)).empty());

	Rig b;
	const size_t sb = b.add("sampler");
	REQUIRE(smp::kBodyOps.loadState(b.bus(sb), body.data(), body.size()));
	CHECK(smp::hasSample(b.bus(sb)));
	CHECK(smp::unavailableReason(b.bus(sb)).empty());
	CHECK(bodyOf(b.bus(sb)) == body);
	a.run(16, { note(device::NoteEvent::Kind::On, 60) });
	b.run(16, { note(device::NoteEvent::Kind::On, 60) });
	CHECK(a.outL == b.outL);
	CHECK(a.outR == b.outR);
	// NOT VACUOUS: what both played is the file's sine at the root, by value, past the voice's attack edge.
	double worst = 0.0;
	for (size_t i = 200; i < 4000; ++i) {
		worst = std::max(worst, std::abs(static_cast<double>(b.outL[i]) - sineAt(static_cast<double>(i), kToneHz, kRate)));
	}
	CHECK(worst < 2.0e-3);
}

TEST_CASE("sampler pointer: a missing file leaves the device silent, says missing, and saving writes the same pointer") {
	const Scratch s;
	const fs::path file = s.root / "gone.wav";
	writeFile(file, wavF32({ sineFrames(24000, kToneHz, kRate) }, 48000));
	Rig a;
	const std::vector<uint8_t> body = bodyOf(a.bus(addSamplerWith(a, file)));
	fs::remove(file);
	Rig b;
	const size_t sb = b.add("sampler");
	REQUIRE(smp::kBodyOps.loadState(b.bus(sb), body.data(), body.size()));
	CHECK_FALSE(smp::hasSample(b.bus(sb)));
	CHECK(smp::hasPointer(b.bus(sb)));
	CHECK(smp::unavailableReason(b.bus(sb)) == "missing");
	CHECK(bodyOf(b.bus(sb)) == body);
	b.run(8, { note(device::NoteEvent::Kind::On, 60) });
	CHECK(std::all_of(b.outL.begin(), b.outL.end(), [](float x) { return x == 0.0f; }));
}

TEST_CASE("sampler pointer: a file whose content or size changed since the save is a different file: silent, the pointer kept") {
	const Scratch s;
	const fs::path file = s.root / "tone.wav";
	std::vector<uint8_t> bytes = wavF32({ sineFrames(24000, kToneHz, kRate) }, 48000);
	writeFile(file, bytes);
	const auto before = fs::last_write_time(file); // THE FILE'S IDENTITY IS ITS CONTENT: every rewrite below puts the modification time back, as a rewrite within one clock tick leaves it
	Rig a;
	const std::vector<uint8_t> body = bodyOf(a.bus(addSamplerWith(a, file)));
	// THE SAME SIZE, ONE SAMPLE CHANGED.
	bytes[bytes.size() - 2] ^= 0x40;
	writeFile(file, bytes);
	fs::last_write_time(file, before);
	REQUIRE(fs::last_write_time(file) == before);
	{
		Rig b;
		const size_t sb = b.add("sampler");
		REQUIRE(smp::kBodyOps.loadState(b.bus(sb), body.data(), body.size()));
		CHECK_FALSE(smp::hasSample(b.bus(sb)));
		CHECK(smp::unavailableReason(b.bus(sb)) == "different file");
		CHECK(bodyOf(b.bus(sb)) == body);
		b.run(8, { note(device::NoteEvent::Kind::On, 60) });
		CHECK(std::all_of(b.outL.begin(), b.outL.end(), [](float x) { return x == 0.0f; }));
	}
	// A DIFFERENT SIZE.
	bytes.push_back(0);
	writeFile(file, bytes);
	fs::last_write_time(file, before);
	{
		Rig b;
		const size_t sb = b.add("sampler");
		REQUIRE(smp::kBodyOps.loadState(b.bus(sb), body.data(), body.size()));
		CHECK(smp::unavailableReason(b.bus(sb)) == "different file");
		CHECK(bodyOf(b.bus(sb)) == body);
	}
}

TEST_CASE("sampler pointer: a file outside the sample folder is stored absolute, with a note that is not an error") {
	const Scratch s;
	const fs::path file = s.dir / "elsewhere" / "tone.wav";
	writeFile(file, wavF32({ sineFrames(2400, kToneHz, kRate) }, 48000));
	Rig a;
	const size_t sa = addSamplerWith(a, file);
	const std::vector<uint8_t> body = bodyOf(a.bus(sa));
	bool has = false;
	smp::SamplePointer p;
	REQUIRE(smp::decodePointer(body.data(), body.size(), has, p));
	CHECK_FALSE(p.relative);
	CHECK(fs::path(p.path) == fs::canonical(file));
	CHECK(smp::locationNote(a.bus(sa)) == "outside the sample folder");
	CHECK(smp::unavailableReason(a.bus(sa)).empty());
	CHECK(smp::hasSample(a.bus(sa)));
}

TEST_CASE("sampler pointer: a body this build cannot read is refused, and the device keeps what it had") {
	const Scratch s;
	const fs::path file = s.root / "tone.wav";
	writeFile(file, wavF32({ sineFrames(2400, kToneHz, kRate) }, 48000));
	Rig a;
	const size_t sa = addSamplerWith(a, file);
	const std::vector<uint8_t> good = bodyOf(a.bus(sa));
	std::vector<uint8_t> bad = good;
	bad[4] = 9; // a version this build does not know
	CHECK_FALSE(smp::kBodyOps.loadState(a.bus(sa), bad.data(), bad.size()));
	bad = good;
	bad.pop_back(); // a path shorter than it says
	CHECK_FALSE(smp::kBodyOps.loadState(a.bus(sa), bad.data(), bad.size()));
	CHECK(smp::hasSample(a.bus(sa)));
	CHECK(bodyOf(a.bus(sa)) == good);
}

//==================================================================================================//
// THE DEVICE IN A CHAIN THAT OWNS ITS VOICES                                                        //
//==================================================================================================//

TEST_CASE("sampler engine: two notes play two voices at their pitches from one shared sample") {
	const Scratch s;
	const fs::path file = s.root / "tone.wav";
	writeFile(file, wavF32({ sineFrames(96000, kToneHz, kRate) }, 48000));
	const long buffersBefore = smp::liveSampleBuffersForTest();
	Rig rig;
	const size_t sm = addSamplerWith(rig, file);
	CHECK(smp::liveSampleBuffersForTest() == buffersBefore + 1);
	rig.run(1, { note(device::NoteEvent::Kind::On, 60), note(device::NoteEvent::Kind::On, 67) });
	rig.run(40);
	CHECK(rig.soundingKeys() == std::multiset<int> { 60, 67 });
	// EVERY VOICE READS THE BUS INSTANCE'S ONE SAMPLE: its serial, and still one buffer in the process.
	const uint64_t serial = smp::adoptedSerialForTest(rig.bus(sm));
	CHECK(serial != 0);
	size_t playing = 0;
	for (size_t v = 0; v < rack::ChainVoices::kSlots; ++v) {
		const smp::HeadReading h = smp::headForTest(rig.voice(sm, v));
		if (h.playing) {
			++playing;
			CHECK(h.serial == serial);
		}
	}
	CHECK(playing == 2);
	CHECK(smp::liveSampleBuffersForTest() == buffersBefore + 1);
	// THE PITCHES, restated: root 60 plays the file's 375 Hz; 67 plays it seven semitones up.
	const double a60 = amplitudeAt(rig.outL, 1024, 8192, kToneHz);
	const double a67 = amplitudeAt(rig.outL, 1024, 8192, kToneHz * std::pow(2.0, 7.0 / 12.0));
	CHECK(a60 == doctest::Approx(0.5).epsilon(0.01));
	CHECK(a67 == doctest::Approx(0.5).epsilon(0.01));
	CHECK(amplitudeAt(rig.outL, 1024, 8192, kToneHz * std::pow(2.0, 3.0 / 12.0)) < 0.005);
}

TEST_CASE("sampler engine: Key Follow off plays every key at the root, Coarse and Fine transpose it, Speed -1 plays it backwards") {
	const Scratch s;
	const fs::path file = s.root / "tone.wav";
	writeFile(file, wavF32({ sineFrames(96000, kToneHz, kRate) }, 48000));
	{
		Rig rig;
		const size_t sm = addSamplerWith(rig, file);
		rig.set(sm, "smp_keyfollow", 0.0f);
		rig.set(sm, "smp_coarse", 12.0f);
		rig.set(sm, "smp_fine", 50.0f);
		rig.run(24, { note(device::NoteEvent::Kind::On, 40) });
		const double hz = kToneHz * std::pow(2.0, 12.5 / 12.0); // the key ignored, 12.5 semitones up
		CHECK(amplitudeAt(rig.outL, 1024, 4096, hz) == doctest::Approx(0.5).epsilon(0.01));
	}
	{
		Rig rig;
		const size_t sm = addSamplerWith(rig, file);
		rig.set(sm, "smp_speed", -1.0f);
		rig.run(8, { note(device::NoteEvent::Kind::On, 60) });
		double worst = 0.0;
		for (size_t i = 200; i < 1800; ++i) {
			worst = std::max(worst, std::abs(static_cast<double>(rig.outL[i]) - sineAt(96000.0 - static_cast<double>(i), kToneHz, kRate)));
		}
		CHECK(worst < 2.0e-3);
	}
}

TEST_CASE("sampler engine: a one-shot outlives a short note, plays to its end by value, then frees its voice to exact silence") {
	const Scratch s;
	const fs::path file = s.root / "tone.wav";
	writeFile(file, wavF32({ sineFrames(24000, kToneHz, kRate) }, 48000)); // half a second
	Rig rig;
	const size_t sm = addSamplerWith(rig, file);
	rig.set(sm, "smp_mode", 1.0f);
	CHECK(rig.engine.offersVoicePlaying() == false); // nothing has run per voice yet
	rig.block({ note(device::NoteEvent::Kind::On, 60), note(device::NoteEvent::Kind::Off, 60, 200) });
	CHECK(rig.engine.offersVoicePlaying());
	rig.run(80); // 0.43 s more: the one-shot plays on
	CHECK(rig.soundingKeys() == std::multiset<int> { 60 });
	double worst = 0.0;
	for (size_t i = 1000; i < 20000; ++i) { // long after the key: the sample, at full level
		worst = std::max(worst, std::abs(static_cast<double>(rig.outL[i]) - sineAt(static_cast<double>(i), kToneHz, kRate)));
	}
	CHECK(worst < 2.0e-3);
	rig.run(20); // past its end (24000 frames; the output is 25856 long now)
	CHECK(rig.soundingKeys().empty());
	// FROM THE SAMPLE'S END ON, NOTHING: the first sample that is not zero, if any, named.
	size_t firstAfter = 0;
	for (size_t i = 24000; i < rig.outL.size() && firstAfter == 0; ++i) {
		if (rig.outL[i] != 0.0f) {
			firstAfter = i;
		}
	}
	CAPTURE(firstAfter);
	CAPTURE(firstAfter != 0 ? rig.outL[firstAfter] : 0.0f);
	CHECK(firstAfter == 0);
}

TEST_CASE("sampler engine: a gated note ends at its release edge on the same frame an Oscillator's does, and both offer a player (the Oscillator's Sample kind can hold a One-shot's voice)") {
	const Scratch s;
	const fs::path file = s.root / "tone.wav";
	writeFile(file, wavF32({ sineFrames(96000, kToneHz, kRate) }, 48000));
	const auto lastSound = [](Rig& rig) {
		rig.block({ note(device::NoteEvent::Kind::On, 60) });
		rig.block({ note(device::NoteEvent::Kind::Off, 60, 100) });
		rig.run(4);
		size_t last = 0;
		for (size_t i = 0; i < rig.outL.size(); ++i) {
			if (rig.outL[i] != 0.0f) {
				last = i;
			}
		}
		CHECK(rig.soundingKeys().empty());
		return last;
	};
	Rig osc;
	(void)osc.add("fmsrc");
	const size_t oscLast = lastSound(osc);
	// THE FM OSCILLATOR OFFERS voicePlaying WHATEVER ITS KIND (the hook is on its descriptor, so any chain holding one offers a player); it answers true only while a One-shot Sample
	// slot still sounds, so a gated Basic note is not held by it. A device without the hook offers none: a Noise generator.
	CHECK(osc.engine.offersVoicePlaying());
	Rig noise;
	(void)noise.add("noise");
	CHECK_FALSE(noise.engine.offersVoicePlaying());
	Rig sampler;
	(void)addSamplerWith(sampler, file);
	const size_t smpLast = lastSound(sampler);
	CHECK(sampler.engine.offersVoicePlaying());
	CHECK(smpLast == oscLast);
	// RESTATED: the off at frame 100 of the second block, then the 2 ms edge's 96 samples.
	CHECK(smpLast <= static_cast<size_t>(kBlock) + 100 + kEdge);
	CHECK(smpLast >= static_cast<size_t>(kBlock) + 100 + kEdge - 2);
}

TEST_CASE("sampler engine: a one-shot held past its key is still stolen by a note over the limit") {
	const Scratch s;
	const fs::path file = s.root / "tone.wav";
	writeFile(file, wavF32({ sineFrames(96000, kToneHz, kRate) }, 48000));
	Rig rig;
	const size_t sm = addSamplerWith(rig, file);
	rig.set(sm, "smp_mode", 1.0f);
	std::vector<device::NoteEvent> ev;
	for (int16_t k = 60; k < 68; ++k) {
		ev.push_back(note(device::NoteEvent::Kind::On, k, static_cast<uint32_t>((k - 60) * 10)));
		ev.push_back(note(device::NoteEvent::Kind::Off, k, static_cast<uint32_t>((k - 60) * 10 + 5)));
	}
	rig.block(ev);
	rig.run(2);
	CHECK(rig.soundingKeys().size() == 8); // all eight released and all still playing
	rig.block({ note(device::NoteEvent::Kind::On, 70) });
	rig.run(2);
	CHECK(rig.engine.chainVoices()->stealsForTest() == 1);
	const std::multiset<int> keys = rig.soundingKeys();
	CHECK(keys.count(70) == 1);
	CHECK(keys.count(60) == 0); // the oldest went
}

TEST_CASE("sampler engine: a one-shot held past its key is ended by a choke, and by a reset") {
	const Scratch s;
	const fs::path file = s.root / "tone.wav";
	writeFile(file, wavF32({ sineFrames(96000, kToneHz, kRate) }, 48000));
	for (const bool choke : { true, false }) {
		CAPTURE(choke);
		Rig rig;
		const size_t sm = addSamplerWith(rig, file);
		rig.set(sm, "smp_mode", 1.0f);
		rig.block({ note(device::NoteEvent::Kind::On, 60), note(device::NoteEvent::Kind::Off, 60, 50) });
		rig.run(2);
		REQUIRE(rig.soundingKeys().size() == 1);
		if (choke) {
			rig.block({ note(device::NoteEvent::Kind::Choke, 60) });
		}
		else {
			rig.engine.reset();
			rig.block();
		}
		rig.run(2);
		CHECK(rig.soundingKeys().empty());
		const size_t from = rig.outL.size() - 2 * kBlock;
		CHECK(std::all_of(rig.outL.begin() + static_cast<std::ptrdiff_t>(from), rig.outL.end(), [](float x) { return x == 0.0f; }));
	}
}

TEST_CASE("sampler engine: a one-shot longer than any envelope's tail plays to its end, bounded by no timeout") {
	const Scratch s;
	const fs::path file = s.root / "long.wav";
	writeFile(file, wavF32({ std::vector<float>(static_cast<size_t>(15.0 * kRate), 0.25f) }, 48000)); // 15 s
	Rig rig;
	const size_t sm = addSamplerWith(rig, file);
	rig.set(sm, "smp_mode", 1.0f);
	rig.block({ note(device::NoteEvent::Kind::On, 60), note(device::NoteEvent::Kind::Off, 60, 10) });
	const int blocks = static_cast<int>(14.9 * kRate / kBlock);
	rig.run(blocks);
	CHECK(rig.soundingKeys().size() == 1);
	CHECK(rig.outL.back() == doctest::Approx(0.25).epsilon(1e-3));
	rig.run(static_cast<int>(0.3 * kRate / kBlock));
	CHECK(rig.soundingKeys().empty());
}

TEST_CASE("sampler engine: a one-shot with a stretch of digital silence inside it is not freed at the silence") {
	const Scratch s;
	const fs::path file = s.root / "gap.wav";
	std::vector<float> x = sineFrames(48000, kToneHz, kRate);
	std::fill(x.begin() + 12000, x.begin() + 24000, 0.0f); // a quarter second of exact zeros, then the tone again
	writeFile(file, wavF32({ x }, 48000));
	Rig rig;
	const size_t sm = addSamplerWith(rig, file);
	rig.set(sm, "smp_mode", 1.0f);
	rig.block({ note(device::NoteEvent::Kind::On, 60), note(device::NoteEvent::Kind::Off, 60, 10) });
	rig.run(140); // 0.75 s: through the gap and into the tone after it
	CHECK(rig.soundingKeys().size() == 1);
	double worst = 0.0;
	for (size_t i = 26000; i < 34000; ++i) {
		worst = std::max(worst, std::abs(static_cast<double>(rig.outL[i]) - static_cast<double>(x[i])));
	}
	CHECK(worst < 2.0e-3);
	CHECK(amplitudeAt(rig.outL, 26000, 8000, kToneHz) == doctest::Approx(0.5).epsilon(0.01));
}

TEST_CASE("sampler engine: a new sample under a held note stops its voice, and the next note plays the new one") {
	const Scratch s;
	writeFile(s.root / "a.wav", wavF32({ sineFrames(96000, kToneHz, kRate) }, 48000));
	writeFile(s.root / "b.wav", wavF32({ sineFrames(96000, 2.0 * kToneHz, kRate) }, 48000));
	Rig rig;
	const size_t sm = addSamplerWith(rig, s.root / "a.wav");
	rig.run(4, { note(device::NoteEvent::Kind::On, 60) });
	REQUIRE(smp::loadFile(rig.bus(sm), (s.root / "b.wav").string()).ok);
	rig.run(4);
	const size_t mark = rig.outL.size();
	rig.run(4);
	CHECK(std::all_of(rig.outL.begin() + static_cast<std::ptrdiff_t>(mark), rig.outL.end(), [](float x) { return x == 0.0f; }));
	rig.block({ note(device::NoteEvent::Kind::Off, 60), note(device::NoteEvent::Kind::On, 62, 10) });
	rig.run(40);
	const double hz = 2.0 * kToneHz * std::pow(2.0, 2.0 / 12.0);
	CHECK(amplitudeAt(rig.outL, rig.outL.size() - 8192, 8192, hz) == doctest::Approx(0.5).epsilon(0.01));
	smp::collect(rig.bus(sm));
}

TEST_CASE("sampler engine: adopting and retiring samples allocates and frees nothing on the audio thread while another thread loads") {
	const Scratch s;
	writeFile(s.root / "a.wav", wavF32({ sineFrames(4800, kToneHz, kRate) }, 48000));
	writeFile(s.root / "b.wav", wavF32({ sineFrames(4800, 2.0 * kToneHz, kRate) }, 48000));
	Rig rig;
	const size_t sm = addSamplerWith(rig, s.root / "a.wav");
	rig.set(sm, "smp_mode", 1.0f);
	rig.run(4, { note(device::NoteEvent::Kind::On, 60) });
	rig.outL.reserve(rig.outL.size() + 1024 * kBlock);
	rig.outR.reserve(rig.outR.size() + 1024 * kBlock);
	std::atomic<bool> stop { false };
	std::atomic<int> loads { 0 };
	const uint64_t serialBefore = smp::adoptedSerialForTest(rig.bus(sm));
	uint64_t allocs = 0;
	uint64_t frees = 0;
	uint64_t serialsSeen = 0;
	std::thread audio([&] {
		std::vector<device::NoteEvent> notes(2);
		uint64_t last = serialBefore;
		{
			const AudioWindow window;
			for (int b = 0; b < 600; ++b) {
				size_t n = 0;
				if (b % 16 == 0) {
					notes[n++] = note(device::NoteEvent::Kind::On, static_cast<int16_t>(60 + (b / 16) % 12));
				}
				if (b % 16 == 4) {
					notes[n++] = note(device::NoteEvent::Kind::Off, static_cast<int16_t>(60 + (b / 16) % 12));
				}
				std::fill(rig.l.begin(), rig.l.end(), 0.0f);
				std::fill(rig.r.begin(), rig.r.end(), 0.0f);
				rig.engine.setBlockNotes(notes.data(), n);
				rig.engine.processStereo(rig.l.data(), rig.r.data(), kBlock, backplane::BlockContext { device::TransportClock::fromSecondsPerBeat(0.5) });
				std::this_thread::sleep_for(std::chrono::microseconds(200)); // room for the loader to post between blocks
				const uint64_t now = smp::adoptedSerialForTest(rig.bus(sm));
				if (now != last) {
					++serialsSeen;
					last = now;
				}
			}
			allocs = gAllocs.load();
			frees = gFrees.load();
		}
		stop.store(true);
	});
	int i = 0;
	while (!stop.load()) {
		(void)smp::loadFile(rig.bus(sm), (s.root / (i++ % 2 == 0 ? "b.wav" : "a.wav")).string());
		loads.fetch_add(1);
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	audio.join();
	CHECK(allocs == 0);
	CHECK(frees == 0);
	// NOT VACUOUS: the audio thread adopted new samples in the window, and retired the ones they replaced.
	CHECK(loads.load() > 4);
	CHECK(serialsSeen > 4);
	smp::collect(rig.bus(sm));
}

TEST_CASE("sampler engine: a one-shot with Loop on loops while its key is held, then plays on from the loop to End") {
	const Scratch s;
	const fs::path file = s.root / "ramp.wav";
	std::vector<float> ramp(48000);
	for (size_t i = 0; i < ramp.size(); ++i) {
		ramp[i] = 0.5f * static_cast<float>(i) / 48000.0f;
	}
	writeFile(file, wavF32({ ramp }, 48000));
	Rig rig;
	const size_t sm = addSamplerWith(rig, file);
	rig.set(sm, "smp_mode", 1.0f);
	rig.set(sm, "smp_loop", 1.0f);
	rig.set(sm, "smp_loop_start", 0.1f);
	rig.set(sm, "smp_loop_end", 0.2f);
	rig.run(60, { note(device::NoteEvent::Kind::On, 60) }); // 15360 frames held: past the loop's end (9600) once
	const auto playingHead = [&] {
		for (size_t v = 0; v < rack::ChainVoices::kSlots; ++v) {
			const smp::HeadReading h = smp::headForTest(rig.voice(sm, v));
			if (h.running) {
				return h;
			}
		}
		return smp::HeadReading {};
	};
	smp::HeadReading held = playingHead();
	REQUIRE(held.running);
	// RESTATED: 15360 frames from 0 with a loop over 4800 .. 9600 stands at 4800 + (15360 - 4800) mod 4800.
	CHECK(held.wraps == 2);
	CHECK(held.position == doctest::Approx(4800.0 + std::fmod(15360.0 - 4800.0, 4800.0)));
	rig.run(40, { note(device::NoteEvent::Kind::Off, 60) }); // let go: 10240 frames more, straight on
	const smp::HeadReading after = playingHead();
	REQUIRE(after.running);
	CHECK(after.wraps == 2);
	CHECK(after.position == doctest::Approx(held.position + 10240.0));
	CHECK(rig.soundingKeys().size() == 1);
}

TEST_CASE("sampler engine: a one-shot released inside its voice's 2 ms rise finishes the rise, by value, then plays to its own end") {
	const Scratch s;
	const fs::path file = s.root / "dc.wav";
	writeFile(file, wavF32({ std::vector<float>(4800, 0.25f) }, 48000)); // 100 ms
	Rig rig;
	const size_t sm = addSamplerWith(rig, file);
	rig.set(sm, "smp_mode", 1.0f);
	rig.block({ note(device::NoteEvent::Kind::On, 60), note(device::NoteEvent::Kind::Off, 60, 20) });
	rig.run(24);
	// RESTATED: the edge rises by 1/96 a sample from the note's first sample, as if the key were still down, to 1 at sample 95 (from
	// sample 32 on, past the read kernel's reach into the zeros before the file's first sample).
	for (size_t k = 32; k < kEdge; ++k) {
		CAPTURE(k);
		REQUIRE(std::abs(rig.outL[k] - 0.25f * static_cast<float>(k + 1) / 96.0f) < 1.0e-5f);
	}
	// THEN THE SAMPLE AT FULL LEVEL, to the last 2 ms before its End, and nothing after it.
	for (size_t k = kEdge; k < 4800 - kEdge; ++k) {
		REQUIRE(std::abs(rig.outL[k] - 0.25f) < 1.0e-5f);
	}
	for (size_t k = 4800; k < rig.outL.size(); ++k) {
		REQUIRE(rig.outL[k] == 0.0f);
	}
	CHECK(rig.soundingKeys().empty());
}

TEST_CASE("sampler engine: a new sample under a playing note fades the voice out over 2 ms, by value, and the next note plays the new one") {
	const Scratch s;
	writeFile(s.root / "a.wav", wavF32({ std::vector<float>(96000, 0.25f) }, 48000));
	writeFile(s.root / "b.wav", wavF32({ std::vector<float>(96000, 0.125f) }, 48000));
	Rig rig;
	const size_t sm = addSamplerWith(rig, s.root / "a.wav");
	rig.run(4, { note(device::NoteEvent::Kind::On, 60) });
	REQUIRE(std::abs(rig.outL.back() - 0.25f) < 1.0e-5f);
	REQUIRE(smp::loadFile(rig.bus(sm), (s.root / "b.wav").string()).ok);
	const size_t at = rig.outL.size();
	rig.block(); // its drain adopts b.wav
	// RESTATED: from 0.25 down by 1/96 a sample, starting at once (95/96 at the first), and silent from the 96th on.
	for (size_t k = 0; k < kEdge; ++k) {
		CAPTURE(k);
		REQUIRE(std::abs(rig.outL[at + k] - 0.25f * static_cast<float>(95 - k) / 96.0f) < 1.0e-5f);
	}
	for (size_t k = kEdge; k < static_cast<size_t>(kBlock); ++k) {
		REQUIRE(rig.outL[at + k] == 0.0f);
	}
	rig.block({ note(device::NoteEvent::Kind::Off, 60), note(device::NoteEvent::Kind::On, 62, 10) });
	rig.run(4);
	CHECK(std::abs(rig.outL.back() - 0.125f) < 1.0e-5f);
	smp::collect(rig.bus(sm));
}

TEST_CASE("sampler pointer: two devices loading one unchanged file share one buffer, which goes only with the last of them") {
	const Scratch s;
	const fs::path file = s.root / "tone.wav";
	writeFile(file, wavF32({ sineFrames(4800, kToneHz, kRate) }, 48000));
	const long before = smp::liveSampleBuffersForTest();
	Rig a;
	const size_t sa = addSamplerWith(a, file);
	const std::vector<uint8_t> body = bodyOf(a.bus(sa));
	{
		Rig b;
		const size_t sb = b.add("sampler");
		REQUIRE(smp::kBodyOps.loadState(b.bus(sb), body.data(), body.size())); // a patch's pointer: the cache's road
		CHECK(smp::hasSample(b.bus(sb)));
		CHECK(smp::liveSampleBuffersForTest() == before + 1);
	}
	CHECK(smp::liveSampleBuffersForTest() == before + 1); // the first still holds it
	smp::clearSample(a.bus(sa));
	a.run(2); // the drain retires it
	smp::collect(a.bus(sa));
	CHECK(smp::liveSampleBuffersForTest() == before);
}

TEST_CASE("sampler engine: a FLAC file and an AIFF file load through the device and play their samples, by value") {
	const Scratch s;
	std::vector<int16_t> pcm(8192);
	for (size_t i = 0; i < pcm.size(); ++i) {
		pcm[i] = static_cast<int16_t>(std::lround(16000.0 * std::sin(2.0 * kPi * kToneHz * static_cast<double>(i) / kRate)));
	}
	writeFile(s.root / "tone.flac", flac16(pcm));
	writeFile(s.root / "tone.aiff", aiff16(pcm));
	for (const char* name : { "tone.flac", "tone.aiff" }) {
		CAPTURE(name);
		Rig rig;
		const size_t sm = rig.add("sampler");
		const smp::LoadResult lr = smp::loadFile(rig.bus(sm), (s.root / name).string());
		REQUIRE_MESSAGE(lr.ok, lr.reason);
		CHECK(smp::sampleFrames(rig.bus(sm)) == pcm.size());
		CHECK(smp::sampleRate(rig.bus(sm)) == kRate);
		rig.run(24, { note(device::NoteEvent::Kind::On, 60) });
		// RESTATED: the file's own 16-bit samples over 32768, at the root's pitch, past the voice's rise and the kernel's reach.
		double worst = 0.0;
		for (size_t i = 200; i < 6000; ++i) {
			worst = std::max(worst, std::abs(static_cast<double>(rig.outL[i]) - static_cast<double>(pcm[i]) / 32768.0));
		}
		CHECK(worst < 2.0e-3);
	}
}

//==================================================================================================//
// A HAND LOAD'S FAILURE, SAID AND KEPT; A PORTAL DOCUMENT'S POINTER                                  //
//==================================================================================================//

#include "fx/fmsource/fm_source_types.h"
#include "fx/sampler/sample_holder.h"

namespace {

/// THE TWO SURFACES' INSTANCES THE CASE LOADS INTO: a Sampler and an FM Oscillator, each in storage of its own.
struct TwoHolders {
	void* sampler = nullptr;
	void* oscillator = nullptr;
	TwoHolders() {
		sampler = make(smp::kAudioOps);
		oscillator = make(feathers::fx::fmsource::kAudioOps);
	}
	~TwoHolders() {
		drop(smp::kAudioOps, sampler);
		drop(feathers::fx::fmsource::kAudioOps, oscillator);
	}
	TwoHolders(const TwoHolders&) = delete;
	TwoHolders& operator=(const TwoHolders&) = delete;
	static void* make(const device::AudioOps& ops) {
		void* s = ::operator new(ops.stateBytes, std::align_val_t(ops.stateAlign));
		ops.construct(s);
		ops.prepare(s, 48000.0, 256);
		return s;
	}
	static void drop(const device::AudioOps& ops, void* s) {
		ops.destruct(s);
		::operator delete(s, std::align_val_t(ops.stateAlign));
	}
	/// A hand load into each; whether each took.
	std::pair<bool, bool> load(const std::string& path) const {
		const bool a = smp::loadFile(sampler, path).ok;
		const bool b = feathers::fx::fmsource::loadSample(oscillator, path).ok;
		return { a, b };
	}
	[[nodiscard]] std::string samplerLine() const { return smp::loadFailure(sampler); }
	[[nodiscard]] std::string oscillatorLine() const { return feathers::fx::fmsource::sampleLoadFailure(oscillator); }
};

/// THE LINE, RESTATED: the words the contract names, the reason's phrase and the path handed over.
std::string expectedLine(smp::LoadError e, const std::string& path) { return std::string("Not loaded: ") + smp::reasonText(e) + " (" + path + ")"; }

#if !defined(_WIN32) // only the portal case's scratch half uses them
std::string gMappedTo;
std::string fakeMapper(const std::string&) { return gMappedTo; }
#endif

} // namespace

TEST_CASE("sampler load: every refusal of a hand load leaves the line 'Not loaded: <reason> (<path>)' on the Sampler and on the FM Oscillator, until the next good load clears it") {
	const Scratch s;
	const std::vector<float> t = sineFrames(1000, kToneHz, kRate);
	struct Refusal {
		smp::LoadError error;
		std::string path;
	};
	std::vector<Refusal> refusals;
	refusals.push_back({ smp::LoadError::Missing, (s.dir / "nowhere.wav").string() });
	fs::create_directories(s.dir / "folder.wav");
	refusals.push_back({ smp::LoadError::NotRegular, (s.dir / "folder.wav").string() });
	writeFile(s.dir / "tone.txt", wavF32({ t }, 48000));
	refusals.push_back({ smp::LoadError::BadExtension, (s.dir / "tone.txt").string() });
	writeFile(s.dir / "big.wav", wav8Header(16, 48000));
	fs::resize_file(s.dir / "big.wav", smp::kMaxFileBytes + 1); // sparse
	refusals.push_back({ smp::LoadError::TooLarge, (s.dir / "big.wav").string() });
	std::vector<uint8_t> junk(4096);
	for (size_t i = 0; i < junk.size(); ++i) {
		junk[i] = static_cast<uint8_t>(i * 37 + 11);
	}
	writeFile(s.dir / "junk.wav", junk);
	refusals.push_back({ smp::LoadError::Malformed, (s.dir / "junk.wav").string() });
	writeFile(s.dir / "cut.wav", wavF32({ t }, 48000, 2000));
	refusals.push_back({ smp::LoadError::Truncated, (s.dir / "cut.wav").string() });
	writeFile(s.dir / "three.wav", wavF32({ t, t, t }, 48000));
	refusals.push_back({ smp::LoadError::TooManyChannels, (s.dir / "three.wav").string() });
	writeFile(s.dir / "slow.wav", wavF32({ t }, 4000));
	refusals.push_back({ smp::LoadError::BadRate, (s.dir / "slow.wav").string() });
	writeFile(s.dir / "empty.wav", wavF32({ std::vector<float> {} }, 48000));
	refusals.push_back({ smp::LoadError::Empty, (s.dir / "empty.wav").string() });
	refusals.push_back({ smp::LoadError::BadPath, std::string(smp::kMaxPathBytes + 1, 'a') + ".wav" });
#if !defined(_WIN32)
	if (::geteuid() != 0) { // root reads anything
		writeFile(s.dir / "locked.wav", wavF32({ t }, 48000));
		fs::permissions(s.dir / "locked.wav", fs::perms::none);
		refusals.push_back({ smp::LoadError::Unreadable, (s.dir / "locked.wav").string() });
	}
#endif
	TwoHolders h;
	for (const Refusal& r : refusals) {
		CAPTURE(smp::reasonText(r.error));
		CAPTURE(r.path.size() > 200 ? r.path.substr(0, 40) + "..." : r.path);
		const auto [a, b] = h.load(r.path);
		CHECK_FALSE(a);
		CHECK_FALSE(b);
		CHECK(h.samplerLine() == expectedLine(r.error, r.path));
		CHECK(h.oscillatorLine() == expectedLine(r.error, r.path));
	}
	// AND EVERY REASON THE LINE CAN CARRY HAS WORDS (the ones only a patch's pointer meets included).
	for (int e = static_cast<int>(smp::LoadError::Missing); e <= static_cast<int>(smp::LoadError::BadPath); ++e) {
		CAPTURE(e);
		CHECK(std::string(smp::reasonText(static_cast<smp::LoadError>(e))).size() > 2);
	}
	// A GOOD LOAD CLEARS IT, on both.
	writeFile(s.root / "tone.wav", wavF32({ t }, 48000));
	const auto [a, b] = h.load((s.root / "tone.wav").string());
	CHECK(a);
	CHECK(b);
	CHECK(h.samplerLine().empty());
	CHECK(h.oscillatorLine().empty());
	// AND A FAILURE BEFORE THE FILE WAS REACHED (the dialog's) IS SET ON THE SAME LINE by the editor's road.
	smp::noteLoadFailure(h.sampler, smp::notLoadedLine("The desktop portal did not answer", {}));
	CHECK(h.samplerLine() == "Not loaded: The desktop portal did not answer");
}

TEST_CASE("sampler load: a file handed over at a portal-shaped path, through a bind-like folder outside home, loads; its pointer is the host path the portal names, and without an answer it is the handed path, said to be good for this session only") {
	// The document portal is a POSIX desktop's: it hands out '/'-separated paths under a mount like `/run/user/<uid>/doc`.
	// The scratch half below builds such a path from the platform's own separators and a directory symlink, so it runs
	// where those are the portal's shape; the string shapes at the end are platform-free and run everywhere.
#if !defined(_WIN32)
	const Scratch s;
	const std::vector<float> t = sineFrames(2000, kToneHz, kRate);
	// THE FILE WHERE THE HOST KEEPS IT, and a portal-like mount of its folder: `<scratch>/doc/<id>` linked to it (never the user's real folders).
	const fs::path host = s.dir / "host-files";
	writeFile(host / "tone.wav", wavF32({ t }, 48000));
	const fs::path docRoot = s.dir / "doc";
	fs::create_directories(docRoot);
	fs::create_directory_symlink(host, docRoot / "a1b2c3");
	const std::string handed = (docRoot / "a1b2c3" / "tone.wav").string();
	smp::setDocumentPortalRootsForTest({ docRoot.string() });
	CHECK(smp::documentPortalId(handed) == std::optional<std::string>("a1b2c3"));
	CHECK_FALSE(smp::documentPortalId((host / "tone.wav").string()).has_value());
	const auto pointerOf = [](const void* storage) {
		const std::vector<uint8_t> body = bodyOf(storage);
		bool has = false;
		smp::SamplePointer p;
		REQUIRE(smp::decodePointer(body.data(), body.size(), has, p));
		REQUIRE(has);
		return p;
	};
	// THE PORTAL ANSWERS: the pointer is the host's own path (absolute: outside the sample folder), and nothing is said about the session.
	gMappedTo = (host / "tone.wav").string();
	smp::setHostPathMapper(&fakeMapper);
	{
		TwoHolders h;
		const auto [a, b] = h.load(handed);
		CHECK(a);
		CHECK(b);
		const smp::SamplePointer p = pointerOf(h.sampler);
		CHECK_FALSE(p.relative);
		CHECK(p.path == gMappedTo);
		CHECK(smp::locationNote(h.sampler).find(smp::kSessionOnlyNote) == std::string::npos);
		CHECK(feathers::fx::fmsource::sampleSessionNote(h.oscillator).empty());
	}
	// NO ANSWER: the handed path is kept, and the note says it is good for this session only; the sample loaded all the same.
	gMappedTo.clear();
	{
		TwoHolders h;
		const auto [a, b] = h.load(handed);
		CHECK(a);
		CHECK(b);
		CHECK(pointerOf(h.sampler).path == handed);
		CHECK(smp::locationNote(h.sampler).find(smp::kSessionOnlyNote) != std::string::npos);
		CHECK(feathers::fx::fmsource::sampleSessionNote(h.oscillator) == smp::kSessionOnlyNote);
		CHECK(smp::hasSample(h.sampler));
	}
	smp::setHostPathMapper(nullptr);
	smp::setDocumentPortalRootsForTest({});
#endif
	// THE REAL SHAPES, by their strings.
	CHECK(smp::documentPortalId("/run/user/1000/doc/9f3a/kick.wav") == std::optional<std::string>("9f3a"));
	CHECK(smp::documentPortalId("/run/flatpak/doc/77/kick.wav") == std::optional<std::string>("77"));
	CHECK_FALSE(smp::documentPortalId("/run/user/abc/doc/9f3a/kick.wav").has_value());
	CHECK_FALSE(smp::documentPortalId("/run/user/1000/doc/9f3a").has_value()); // no file under the id
	CHECK_FALSE(smp::documentPortalId("/home/someone/doc/9f3a/kick.wav").has_value());
}

namespace {
std::string gDocumentPath;
std::string fakeFinder(const std::string&) { return gDocumentPath; }
} // namespace

TEST_CASE("sampler load: a recalled pointer whose host path cannot be read here is tried through the portal's path before the line says Not loaded, and the line names every path tried") {
	const Scratch s;
	const std::vector<float> t = sineFrames(2000, kToneHz, kRate);
	// THE FILE THE SANDBOX CAN READ, at a portal-like path; the pointer names a host path that is not there.
	const fs::path real = s.dir / "exported";
	writeFile(real / "tone.wav", wavF32({ t }, 48000));
	const std::string reachable = (real / "tone.wav").string();
	const std::string hostPath = (s.dir / "host-only" / "tone.wav").string();
	std::vector<uint8_t> fileBytes;
	REQUIRE(smp::readFileBounded(reachable, fileBytes) == smp::LoadError::Ok);
	smp::SamplePointer p;
	p.relative = false;
	p.path = hostPath;
	p.bytes = fileBytes.size();
	p.hash = smp::fnv1a64(fileBytes.data(), fileBytes.size());
	const std::vector<uint8_t> body = smp::encodePointer(true, p);
	// THE PORTAL HAS IT: it loads from there, nothing is said, and the pointer stays the host's.
	gDocumentPath = reachable;
	smp::setDocumentPathFinder(&fakeFinder);
	{
		TwoHolders h;
		REQUIRE(smp::kBodyOps.loadState(h.sampler, body.data(), body.size()));
		CHECK(smp::hasSample(h.sampler));
		CHECK(smp::loadFailure(h.sampler).empty());
		CHECK(smp::unavailableReason(h.sampler).empty());
		CHECK(bodyOf(h.sampler) == body); // the same pointer saved again
	}
	// THE PORTAL NAMES A PATH THAT IS NOT THERE EITHER: the line names both.
	gDocumentPath = (s.dir / "gone" / "tone.wav").string();
	{
		TwoHolders h;
		REQUIRE(smp::kBodyOps.loadState(h.sampler, body.data(), body.size()));
		CHECK_FALSE(smp::hasSample(h.sampler));
		CHECK(smp::loadFailure(h.sampler) == std::string("Not loaded: ") + smp::reasonText(smp::LoadError::Missing) + " (" + hostPath + ", then " + gDocumentPath + ")");
	}
	// NO PORTAL ROAD: the line names the host path alone.
	smp::setDocumentPathFinder(nullptr);
	{
		TwoHolders h;
		REQUIRE(smp::kBodyOps.loadState(h.sampler, body.data(), body.size()));
		CHECK(smp::loadFailure(h.sampler) == std::string("Not loaded: ") + smp::reasonText(smp::LoadError::Missing) + " (" + hostPath + ")");
	}
}
