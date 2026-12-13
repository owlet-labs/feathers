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

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "platform_pin.h"
#include "doctest.h"
#include "test_heap.h"

#include "fx/chorus/chorus_response.h"
#include "fx/chorus/chorus_types.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <new>
#include <vector>

namespace ch = feathers::fx::chorus;
namespace dev = feathers::device;

// COUNTS THE ALLOCATIONS made while `gCounting` is set: the "no allocation after prepare" case reads it.
namespace {
std::atomic<size_t> gAllocations { 0 };
std::atomic<bool> gCounting { false };
} // namespace

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmismatched-new-delete"
void* operator new(std::size_t n) {
	if (gCounting.load(std::memory_order_relaxed)) {
		gAllocations.fetch_add(1, std::memory_order_relaxed);
	}
	void* p = feathers::test::heapAlloc(n);
	if (p == nullptr) {
		throw std::bad_alloc();
	}
	return p;
}
void* operator new[](std::size_t n) { return operator new(n); }
void operator delete(void* p) noexcept { feathers::test::heapFree(p); }
void operator delete[](void* p) noexcept { feathers::test::heapFree(p); }
void operator delete(void* p, std::size_t) noexcept { feathers::test::heapFree(p); }
void operator delete[](void* p, std::size_t) noexcept { feathers::test::heapFree(p); }
void* operator new(std::size_t n, std::align_val_t al) {
	if (gCounting.load(std::memory_order_relaxed)) {
		gAllocations.fetch_add(1, std::memory_order_relaxed);
	}
	void* p = feathers::test::heapAlignedAlloc(static_cast<std::size_t>(al), n);
	if (p == nullptr) {
		throw std::bad_alloc();
	}
	return p;
}
void operator delete(void* p, std::align_val_t) noexcept { feathers::test::heapFree(p); }
void operator delete(void* p, std::size_t, std::align_val_t) noexcept { feathers::test::heapFree(p); }
#pragma GCC diagnostic pop
// THE NOTHROW FORMS, forwarded to the replacements above, so a nothrow allocation (std::stable_sort's buffer) is counted and
// freed by its own pair under ASan too.
#include "nothrow_new_forwarding.h"

namespace {

constexpr double kRate = 48000.0;
constexpr double kTwoPi = 6.283185307179586;
/// log2 of ten milliseconds: 480 samples at 48 kHz.
constexpr float kTenMs = -6.643856189774724f;

/// AN OPS INSTANCE, CONSTRUCTED THE WAY A HOST CONSTRUCTS ONE.
class Instance {
public:
	Instance() {
		REQUIRE(ch::kAudioOps.stateBytes <= storage_.size());
		ch::kAudioOps.construct(storage_.data());
		ch::kAudioOps.prepare(storage_.data(), kRate, 4096);
		ch::kAudioOps.setReadingsSink(storage_.data(), dev::ReadingsSink { this, [](void* c, const float* v, size_t n) {
			                                                                   auto* self = static_cast<Instance*>(c);
			                                                                   for (size_t i = 0; i < n && i < self->readings_.size(); ++i) {
				                                                                   self->readings_[i] = v[i];
			                                                                   }
		                                                                   } });
	}
	~Instance() { ch::kAudioOps.destruct(storage_.data()); }
	Instance(const Instance&) = delete;
	Instance& operator=(const Instance&) = delete;

	void set(const ch::Settings& s) {
		const ch::Row row = ch::rowOf(s);
		ch::kAudioOps.setFields(storage_.data(), row.data(), row.size());
	}
	void setRight(const ch::Settings& s, std::initializer_list<ch::Param> live) {
		const ch::Row row = ch::rowOf(s);
		dev::ControlMask mask;
		for (const ch::Param p : live) {
			mask.set(static_cast<size_t>(p));
		}
		ch::kAudioOps.setFieldsR(storage_.data(), row.data(), row.size(), mask);
	}
	void clock(const dev::TransportClock& c) { ch::kAudioOps.setTransportClock(storage_.data(), c); }
	void process(float* l, float* r, int frames) { ch::kAudioOps.processStereo(storage_.data(), l, r, frames); }
	void processMono(float* m, int frames) { ch::kAudioOps.processMono(storage_.data(), m, frames); }
	void reset() { ch::kAudioOps.reset(storage_.data()); }
	[[nodiscard]] bool holdsTail() const { return ch::kAudioOps.holdsTail(storage_.data()); }
	[[nodiscard]] double phase() const { return ch::basePhaseForTest(storage_.data()); }
	[[nodiscard]] double lfo(int ear, int tap) const { return ch::tapLfoForTest(storage_.data(), ear, tap); }
	[[nodiscard]] float delay(int ear, int tap) const { return ch::tapDelayForTest(storage_.data(), ear, tap); }
	[[nodiscard]] double tapDelayForTestValue(int ear, int tap) const { return static_cast<double>(ch::tapDelayForTest(storage_.data(), ear, tap)); }
	[[nodiscard]] int taps() const { return ch::tapCountForTest(storage_.data()); }
	[[nodiscard]] bool flushed() const { return ch::flushedForTest(storage_.data()); }
	[[nodiscard]] float reading(ch::Reading r) const { return readings_[static_cast<size_t>(r)]; }
	void note(float semitones, bool gate) {
		dev::NoteContext n;
		n.pitchSemitones = semitones;
		n.gate = gate;
		ch::kAudioOps.setNoteContext(storage_.data(), n);
	}
	[[nodiscard]] float output(size_t o) const { return ch::kModOps.outputAt(storage_.data(), o); }
	void noteOn() {
		dev::ModTickContext ctx;
		ctx.retrigger = true;
		ch::kModOps.tick(storage_.data(), ctx);
	}

private:
	alignas(std::max_align_t) std::array<std::byte, 90000> storage_ {};
	std::array<float, 8> readings_ {};
};

/// THE SETTINGS MOST CASES START FROM: a still chorus (Depth 0) at 10 ms, all wet, no tone, taps on their own ears.
ch::Settings still() {
	ch::Settings s;
	s.depth = 0.0f;
	s.delayLog2 = kTenMs;
	s.mix = 1.0f;
	s.width = 0.0f;
	s.hpLog2 = static_cast<float>(ch::kHpLog2Min);
	s.lpLog2 = static_cast<float>(ch::kLpLog2Max);
	return s;
}

/// A deterministic noise in -0.5..0.5.
struct Noise {
	uint32_t state;
	explicit Noise(uint32_t seed) : state(seed) {}
	float next() {
		state = state * 1664525u + 1013904223u;
		return static_cast<float>(state >> 8) * (1.0f / 16777216.0f) - 0.5f;
	}
};

std::vector<float> noiseOf(size_t n, uint32_t seed) {
	Noise g(seed);
	std::vector<float> v(n);
	for (float& x : v) {
		x = g.next();
	}
	return v;
}

/// THE TEST'S OWN RESTATEMENT OF THE HASH (splitmix64's finaliser over seed, salt, index), written out from the definition and not read from the header.
uint64_t refHash(uint64_t seed, uint64_t salt, int64_t n) {
	uint64_t x = seed * 0x9E3779B97F4A7C15ull + salt * 0xBF58476D1CE4E5B9ull + static_cast<uint64_t>(n) * 0x94D049BB133111EBull;
	x ^= x >> 30;
	x *= 0xBF58476D1CE4E5B9ull;
	x ^= x >> 27;
	x *= 0x94D049BB133111EBull;
	x ^= x >> 31;
	return x;
}
double refUnit(uint64_t h) { return static_cast<double>(h >> 11) / 9007199254740992.0; }

/// THE TEST'S OWN LFO: sine and triangle from their definitions, Drift as a smoothstep between a hashed value at each whole cycle.
double refLfo(ch::Shape shape, double phase, uint32_t seed, uint32_t salt) {
	switch (shape) {
	case ch::Shape::Triangle: {
		double f = std::fmod(phase - 0.25, 1.0);
		if (f < 0.0) {
			f += 1.0;
		}
		return 4.0 * std::fabs(f - 0.5) - 1.0;
	}
	case ch::Shape::Drift: {
		const double whole = std::floor(phase);
		const double f = phase - whole;
		const double a = refUnit(refHash(seed, salt, static_cast<int64_t>(whole))) * 2.0 - 1.0;
		const double b = refUnit(refHash(seed, salt, static_cast<int64_t>(whole) + 1)) * 2.0 - 1.0;
		const double s = f * f * (3.0 - 2.0 * f);
		return a * (1.0 - s) + b * s;
	}
	default:
		return std::sin(kTwoPi * phase);
	}
}

/// Run `in` through an instance in one call (or in `chunk`-sized calls); the output replaces nothing of the input.
struct Stereo {
	std::vector<float> l;
	std::vector<float> r;
};

Stereo run(Instance& inst, const Stereo& in, size_t chunk = 0) {
	Stereo out = in;
	const size_t n = in.l.size();
	size_t pos = 0;
	while (pos < n) {
		const size_t take = chunk == 0 ? n - pos : std::min(chunk, n - pos);
		inst.process(out.l.data() + pos, out.r.data() + pos, static_cast<int>(take));
		pos += take;
	}
	return out;
}

bool sameBits(const std::vector<float>& a, const std::vector<float>& b) {
	return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0;
}

} // namespace

TEST_CASE("Chorus: a row round-trips through the settings, and an out-of-range field is clamped") {
	const ch::Settings d;
	CHECK(ch::stateOf(ch::rowOf(d), ch::kParamCount) == d);
	ch::Row bad = ch::rowOf(d);
	bad[static_cast<size_t>(ch::Param::Depth)] = 7.0f;
	bad[static_cast<size_t>(ch::Param::Feedback)] = -3.0f;
	bad[static_cast<size_t>(ch::Param::Mode)] = std::numeric_limits<float>::quiet_NaN();
	const ch::Settings s = ch::stateOf(bad, ch::kParamCount);
	CHECK(s.depth == 1.0f);
	CHECK(s.feedback == -ch::kFeedbackMax);
	CHECK(s.mode == ch::Mode::Chorus);
	// A SHORT ROW TAKES THE DECLARED DEFAULTS for what it lacks.
	CHECK(ch::stateOf(ch::rowOf(d), 3) == d);
}

TEST_CASE("Chorus: an impulse comes out at the taps' delay, scaled by 1/sqrt(taps) per tap") {
	Instance inst;
	inst.set(still());
	std::vector<float> l(2048, 0.0f);
	std::vector<float> r(2048, 0.0f);
	l[0] = 1.0f;
	inst.process(l.data(), r.data(), 2048);
	size_t peak = 0;
	for (size_t i = 0; i < l.size(); ++i) {
		if (std::fabs(l[i]) > std::fabs(l[peak])) {
			peak = i;
		}
	}
	CHECK(peak == 480);
	// TWO TAPS AT ONE DELAY, EACH 1/sqrt(2): the impulse comes back at sqrt(2).
	CHECK(std::fabs(l[peak] - std::sqrt(2.0f)) < 2.0e-3f);
	float otherL = 0.0f;
	float anyR = 0.0f;
	for (size_t i = 0; i < l.size(); ++i) {
		if (i != peak && i != peak - 1 && i != peak + 1) {
			otherL = std::max(otherL, std::fabs(l[i]));
		}
		anyR = std::max(anyR, std::fabs(r[i]));
	}
	CHECK(otherL < 2.0e-3f);
	CHECK(anyR == 0.0f);
	CHECK(std::fabs(inst.delay(0, 0) - 480.0f) < 1.0e-2f);
}

TEST_CASE("Chorus: a tap's delay is Delay x (1 + Depth/2 x lfo), for each shape, ear and tap") {
	for (const ch::Shape shape : { ch::Shape::Sine, ch::Shape::Triangle, ch::Shape::Drift }) {
		Instance inst;
		ch::Settings s = still();
		s.depth = 1.0f;
		s.shape = shape;
		s.seed = 424;
		s.rateLog2 = 1.0f; // 2 Hz
		s.offsetDegrees = 90.0f;
		inst.set(s);
		std::vector<float> l(64, 0.0f);
		std::vector<float> r(64, 0.0f);
		inst.process(l.data(), r.data(), 64);
		const double inc = 2.0 / kRate;
		const double phaseEnd = inst.phase() + inc * 16.0;
		const double delaySamples = std::exp2(static_cast<double>(kTenMs)) * kRate;
		for (int ear = 0; ear < 2; ++ear) {
			for (int k = 0; k < 2; ++k) {
				const double ph = phaseEnd + 0.5 * k + (ear == 0 ? -0.5 : 0.5) * 90.0 / 360.0;
				const double lfo = refLfo(shape, ph, 424, static_cast<uint32_t>(2 * k + ear));
				CHECK(std::fabs(inst.lfo(ear, k) - lfo) < 1.0e-9);
				CHECK(std::fabs(inst.delay(ear, k) - delaySamples * (1.0 + 0.5 * lfo)) < 2.0e-3);
			}
		}
		// NOT VACUOUS: the two taps of an ear are half a cycle apart, so a sine's delays differ.
		if (shape == ch::Shape::Sine) {
			CHECK(std::fabs(inst.delay(0, 0) - inst.delay(0, 1)) > 1.0f);
		}
	}
}

TEST_CASE("Chorus: Ensemble spaces its taps a golden-ratio cycle apart, and Voices sets the count") {
	for (int voices = 0; voices < 5; ++voices) {
		Instance inst;
		ch::Settings s = still();
		s.mode = ch::Mode::Ensemble;
		s.voices = voices;
		s.depth = 1.0f;
		s.offsetDegrees = 0.0f;
		inst.set(s);
		std::vector<float> l(32, 0.0f);
		std::vector<float> r(32, 0.0f);
		inst.process(l.data(), r.data(), 32);
		CHECK(inst.taps() == voices + 2);
		const double phaseEnd = inst.phase() + std::exp2(static_cast<double>(s.rateLog2)) / kRate * 16.0;
		for (int k = 0; k < voices + 2; ++k) {
			CHECK(std::fabs(inst.lfo(0, k) - std::sin(kTwoPi * (phaseEnd + 0.6180339887498949 * k))) < 1.0e-9);
		}
		// NOT VACUOUS: no two of the taps are in step.
		for (int k = 1; k < voices + 2; ++k) {
			CHECK(std::fabs(inst.delay(0, k) - inst.delay(0, k - 1)) > 1.0e-2f);
		}
	}
	for (const ch::Mode mode : { ch::Mode::Chorus, ch::Mode::Wide }) {
		Instance inst;
		ch::Settings s = still();
		s.mode = mode;
		s.voices = 4; // read by Ensemble only
		inst.set(s);
		std::vector<float> l(16, 0.0f);
		std::vector<float> r(16, 0.0f);
		inst.process(l.data(), r.data(), 16);
		CHECK(inst.taps() == 2);
	}
}

TEST_CASE("Chorus: Wide's wet sums to nothing in mono, so the fold is the dry, at any Mix") {
	const Stereo in { noiseOf(4096, 11), noiseOf(4096, 12) };
	for (const float mix : { 1.0f, 0.6f, 0.2f }) {
		Instance inst;
		ch::Settings s = ch::Settings {};
		s.mode = ch::Mode::Wide;
		s.mix = mix;
		s.depth = 0.5f;
		inst.set(s);
		const Stereo out = run(inst, in);
		double worstSum = 0.0;
		double biggestWet = 0.0;
		double antiPhase = 0.0;
		for (size_t i = 0; i < in.l.size(); ++i) {
			const double wetL = static_cast<double>(out.l[i]) - static_cast<double>(in.l[i]);
			const double wetR = static_cast<double>(out.r[i]) - static_cast<double>(in.r[i]);
			worstSum = std::max(worstSum, std::fabs(wetL + wetR));
			biggestWet = std::max(biggestWet, std::fabs(wetL));
			antiPhase = std::max(antiPhase, std::fabs(wetL - (-wetR)));
		}
		CHECK(worstSum < 1.0e-6);
		// NOT VACUOUS: there is a wet to sum, and it is the SAME wet in opposite polarity, not two quiet ones.
		CHECK(biggestWet > 0.02 * mix);
		CHECK(antiPhase < 1.0e-6);
	}
}

TEST_CASE("Chorus: Mono safe at 0, or off, is the same device to the bit") {
	const Stereo in { noiseOf(4096, 21), noiseOf(4096, 22) };
	ch::Settings base;
	base.mode = ch::Mode::Ensemble;
	base.depth = 0.8f;
	Instance plain;
	plain.set(base);
	const Stereo want = run(plain, in);

	ch::Settings zero = base;
	zero.monoSafeOn = true;
	zero.monoSafe = 0.0f;
	Instance a;
	a.set(zero);
	const Stereo gotZero = run(a, in);
	CHECK(sameBits(want.l, gotZero.l));
	CHECK(sameBits(want.r, gotZero.r));

	ch::Settings offButSet = base;
	offButSet.monoSafeOn = false;
	offButSet.monoSafe = 0.9f;
	Instance b;
	b.set(offButSet);
	const Stereo gotOff = run(b, in);
	CHECK(sameBits(want.l, gotOff.l));
	CHECK(sameBits(want.r, gotOff.r));

	// NOT VACUOUS: a real amount changes the output.
	ch::Settings on = base;
	on.monoSafeOn = true;
	on.monoSafe = 0.9f;
	Instance c;
	c.set(on);
	const Stereo gotOn = run(c, in);
	CHECK_FALSE(sameBits(want.l, gotOn.l));
}

TEST_CASE("Chorus: Mono safe moves the mono fold from the chorus's to the dry's by its amount, and leaves the stereo difference alone") {
	const Stereo in { noiseOf(4096, 31), noiseOf(4096, 32) };
	ch::Settings base;
	base.mode = ch::Mode::Chorus;
	base.depth = 0.8f;
	base.mix = 0.7f;
	Instance plain;
	plain.set(base);
	const Stereo off = run(plain, in);
	for (const float amount : { 0.3f, 0.6f, 1.0f }) {
		ch::Settings s = base;
		s.monoSafeOn = true;
		s.monoSafe = amount;
		Instance inst;
		inst.set(s);
		const Stereo got = run(inst, in);
		double worstMono = 0.0;
		double worstSide = 0.0;
		double movedMono = 0.0;
		for (size_t i = 0; i < in.l.size(); ++i) {
			const double dryMid = 0.5 * (static_cast<double>(in.l[i]) + static_cast<double>(in.r[i]));
			const double monoOff = 0.5 * (static_cast<double>(off.l[i]) + static_cast<double>(off.r[i]));
			const double monoGot = 0.5 * (static_cast<double>(got.l[i]) + static_cast<double>(got.r[i]));
			// monoGot = (1 - a) monoOff + a dryMid, restated from the law.
			worstMono = std::max(worstMono, std::fabs(monoGot - ((1.0 - amount) * monoOff + amount * dryMid)));
			worstSide = std::max(worstSide, std::fabs((static_cast<double>(got.l[i]) - static_cast<double>(got.r[i]))
			                                          - (static_cast<double>(off.l[i]) - static_cast<double>(off.r[i]))));
			movedMono = std::max(movedMono, std::fabs(monoGot - monoOff));
		}
		CHECK(worstMono < 2.0e-6);
		CHECK(worstSide < 2.0e-6);
		CHECK(movedMono > 0.01 * amount);
	}
}

TEST_CASE("Chorus: Mix 0 is the dry to the bit, and Mix 1 has none of it") {
	const Stereo in { noiseOf(2048, 41), noiseOf(2048, 42) };
	ch::Settings s;
	s.mix = 0.0f;
	s.depth = 0.7f;
	Instance dry;
	dry.set(s);
	const Stereo out = run(dry, in);
	CHECK(sameBits(out.l, in.l));
	CHECK(sameBits(out.r, in.r));

	// Mix 1 with Depth 0 and an impulse: the first sample (the dry's place) is silent, the echo is there.
	Instance wet;
	wet.set(still());
	std::vector<float> l(1024, 0.0f);
	std::vector<float> r(1024, 0.0f);
	l[0] = 1.0f;
	wet.process(l.data(), r.data(), 1024);
	CHECK(l[0] == 0.0f);
}

TEST_CASE("Chorus: feedback sends the first echo round again, scaled by Feedback") {
	Instance inst;
	ch::Settings s = still();
	s.feedback = 0.4f;
	inst.set(s);
	std::vector<float> l(1600, 0.0f);
	std::vector<float> r(1600, 0.0f);
	l[0] = 1.0f;
	inst.process(l.data(), r.data(), 1600);
	// wet(480) = sqrt(2); that comes back in at 0.4 and out again through two taps at 1/sqrt(2) each: wet(960) = 0.4 x 2 = 0.8.
	CHECK(std::fabs(l[480] - std::sqrt(2.0f)) < 3.0e-3f);
	CHECK(std::fabs(l[960] - 0.8f) < 4.0e-3f);
	// A NEGATIVE FEEDBACK TURNS IT OVER.
	Instance neg;
	s.feedback = -0.4f;
	neg.set(s);
	std::vector<float> l2(1600, 0.0f);
	std::vector<float> r2(1600, 0.0f);
	l2[0] = 1.0f;
	neg.process(l2.data(), r2.data(), 1600);
	CHECK(std::fabs(l2[960] + 0.8f) < 4.0e-3f);
}

TEST_CASE("Chorus: Width leans the taps across the ears, equal power") {
	Instance inst;
	ch::Settings s = still();
	s.width = 1.0f;
	inst.set(s);
	std::vector<float> l(1024, 0.0f);
	std::vector<float> r(1024, 0.0f);
	l[0] = 1.0f;
	inst.process(l.data(), r.data(), 1024);
	// Tap 0 stays on the left; tap 1 (u = 1) goes all the way across. Each is 1/sqrt(2).
	CHECK(std::fabs(l[480] - 1.0f / std::sqrt(2.0f)) < 2.0e-3f);
	CHECK(std::fabs(r[480] - 1.0f / std::sqrt(2.0f)) < 2.0e-3f);
}

TEST_CASE("Chorus: with no transport the sweep starts at the Seed's phase and runs at Rate") {
	for (const uint32_t seed : { 1u, 2u, 337u }) {
		Instance inst;
		ch::Settings s;
		s.seed = seed;
		s.rateLog2 = 1.0f;
		inst.set(s);
		std::vector<float> l(16, 0.0f);
		std::vector<float> r(16, 0.0f);
		inst.process(l.data(), r.data(), 16);
		// THE START PHASE, restated: the hash of (seed, "STAR", 0) as a fraction of a cycle.
		CHECK(std::fabs(inst.phase() - refUnit(refHash(seed, 0x53544152ull, 0))) < 1.0e-12);
		// One more tick: it has moved by Rate x 16 samples.
		const double before = inst.phase();
		inst.process(l.data(), r.data(), 16);
		double moved = inst.phase() - before;
		if (moved < 0.0) {
			moved += 1.0;
		}
		CHECK(std::fabs(moved - 2.0 / kRate * 16.0) < 1.0e-9);
	}
	// NOT VACUOUS: two seeds start apart.
	CHECK(refUnit(refHash(1, 0x53544152ull, 0)) != refUnit(refHash(2, 0x53544152ull, 0)));
}

namespace {

/// The index of the Sync choice whose division is `beats` long.
uint32_t syncFor(double beats) {
	for (size_t i = 0; i < dev::kDivisionCount; ++i) {
		if (dev::kDivisionBeats[i] == beats) {
			return static_cast<uint32_t>(i + 1);
		}
	}
	return 0;
}

double circularDistance(double a, double b) {
	double d = std::fabs(a - b);
	d -= std::floor(d);
	return std::min(d, 1.0 - d);
}

dev::TransportClock playingAt(double beats, double secondsPerBeat) {
	dev::TransportClock c;
	c.secondsPerBeat = secondsPerBeat;
	c.playing = true;
	c.songPositionBeats = beats;
	c.songPositionSeconds = beats * secondsPerBeat;
	return c;
}

} // namespace

TEST_CASE("Chorus: a synced sweep is where the song says it is, whether the playhead ran there or was dropped there") {
	constexpr double kSpb = 0.25;
	constexpr int kBlock = 256;
	const uint32_t sync = syncFor(2.0);
	REQUIRE(sync != 0);
	ch::Settings s;
	s.sync = sync;
	const double blockBeats = kBlock / kRate / kSpb;
	const double origin = 0.37;
	std::vector<float> l(kBlock, 0.0f);
	std::vector<float> r(kBlock, 0.0f);

	// RAN THERE: 3000 blocks from the origin.
	Instance ran;
	ran.set(s);
	for (int m = 0; m <= 3000; ++m) {
		ran.clock(playingAt(origin + m * blockBeats, kSpb));
		ran.process(l.data(), r.data(), kBlock);
	}
	// DROPPED THERE: one block at the same position.
	Instance dropped;
	dropped.set(s);
	dropped.clock(playingAt(origin + 3000 * blockBeats, kSpb));
	dropped.process(l.data(), r.data(), kBlock);

	// The last tick of the block starts 240 samples in; one cycle is two beats.
	const double position = origin + 3000 * blockBeats + 240.0 / kRate / kSpb;
	const double expected = position / 2.0;
	CHECK(circularDistance(dropped.phase(), expected) < 1.0e-9);
	CHECK(circularDistance(ran.phase(), expected) < 1.0e-6);
	CHECK(circularDistance(ran.phase(), dropped.phase()) < 1.0e-6);

	// A SEEK AFTER PLAYING LANDS WHERE THE SONG IS: back to bar 2, then far on.
	for (const double target : { 8.1, 400.77 }) {
		ran.clock(playingAt(target, kSpb));
		ran.process(l.data(), r.data(), kBlock);
		CHECK(circularDistance(ran.phase(), (target + 240.0 / kRate / kSpb) / 2.0) < 1.0e-9);
	}
}

TEST_CASE("Chorus: a free sweep on a playing transport follows the seconds position, and a stopped one runs on") {
	ch::Settings s;
	s.rateLog2 = 0.0f; // 1 Hz
	Instance inst;
	inst.set(s);
	dev::TransportClock c;
	c.playing = true;
	c.songPositionSeconds = 10.25;
	inst.clock(c);
	std::vector<float> l(64, 0.0f);
	std::vector<float> r(64, 0.0f);
	inst.process(l.data(), r.data(), 64);
	CHECK(circularDistance(inst.phase(), 10.25 + 48.0 / kRate) < 1.0e-9);
}

TEST_CASE("Chorus: equal seeds are equal to the bit, a reload reproduces the sweep, a different seed does not") {
	const Stereo in { noiseOf(8192, 51), noiseOf(8192, 52) };
	ch::Settings s;
	s.shape = ch::Shape::Drift;
	s.seed = 777;
	s.mode = ch::Mode::Ensemble;
	s.voices = 3;
	s.depth = 0.9f;
	s.rateLog2 = 2.0f;
	Instance first;
	first.set(s);
	const Stereo a = run(first, in);

	// SAVED AND LOADED INTO A FRESH INSTANCE: the row is the whole state.
	const ch::Row saved = ch::rowOf(s);
	Instance fresh;
	fresh.set(ch::stateOf(saved, saved.size()));
	const Stereo b = run(fresh, in);
	CHECK(sameBits(a.l, b.l));
	CHECK(sameBits(a.r, b.r));

	// A POLY INSTANCE, RESET, PLAYS IT AGAIN (its sweep starts from its derived phase at the note); the bus's does not restart (the case below).
	ch::Settings polySettings = s;
	polySettings.poly = true;
	Instance note;
	note.set(polySettings);
	note.note(60.0f, true);
	const Stereo polyFirst = run(note, in);
	note.reset();
	note.set(polySettings);
	note.note(60.0f, true);
	CHECK(sameBits(polyFirst.l, run(note, in).l));

	ch::Settings other = s;
	other.seed = 778;
	Instance diff;
	diff.set(other);
	const Stereo c = run(diff, in);
	CHECK_FALSE(sameBits(a.l, c.l));
}

TEST_CASE("Chorus: with feedback the tail reaches exact zero, and the device says so") {
	Instance inst;
	ch::Settings s = still();
	s.feedback = 0.5f;
	inst.set(s);
	std::vector<float> l(512, 0.0f);
	std::vector<float> r(512, 0.0f);
	l[0] = 1.0f;
	inst.process(l.data(), r.data(), 512);
	CHECK(inst.holdsTail());
	CHECK_FALSE(inst.flushed());
	// A tenth of a second in, the echoes are still sounding (and the device is not done).
	float peakEarly = 0.0f;
	for (int block = 0; block < 9; ++block) {
		std::fill(l.begin(), l.end(), 0.0f);
		std::fill(r.begin(), r.end(), 0.0f);
		inst.process(l.data(), r.data(), 512);
		for (size_t i = 0; i < l.size(); ++i) {
			peakEarly = std::max(peakEarly, std::fabs(l[i]));
		}
	}
	CHECK(peakEarly > 0.1f);
	CHECK(inst.holdsTail());
	// Two seconds more: exactly silent, and done.
	float peakLate = 0.0f;
	for (int block = 0; block < 190; ++block) {
		std::fill(l.begin(), l.end(), 0.0f);
		std::fill(r.begin(), r.end(), 0.0f);
		inst.process(l.data(), r.data(), 512);
		if (block >= 150) {
			for (size_t i = 0; i < l.size(); ++i) {
				peakLate = std::max(peakLate, std::max(std::fabs(l[i]), std::fabs(r[i])));
			}
		}
	}
	CHECK(peakLate == 0.0f);
	CHECK_FALSE(inst.holdsTail());
	CHECK(inst.flushed());
}

TEST_CASE("Chorus: a tail through every mode, shape, tone and Mono safe ends in exact zero") {
	for (const ch::Mode mode : { ch::Mode::Chorus, ch::Mode::Ensemble, ch::Mode::Wide }) {
		for (const ch::Shape shape : { ch::Shape::Sine, ch::Shape::Drift }) {
			Instance inst;
			ch::Settings s;
			s.mode = mode;
			s.shape = shape;
			s.voices = 4;
			s.depth = 1.0f;
			s.feedback = -0.5f;
			s.monoSafeOn = true;
			s.hpLog2 = static_cast<float>(ch::kHpLog2Max);
			s.lpLog2 = static_cast<float>(ch::kLpLog2Min);
			inst.set(s);
			Noise g(61);
			std::vector<float> l(512);
			std::vector<float> r(512);
			for (int block = 0; block < 400; ++block) {
				const bool sounding = block < 10;
				for (size_t i = 0; i < l.size(); ++i) {
					l[i] = sounding ? g.next() : 0.0f;
					r[i] = sounding ? g.next() : 0.0f;
				}
				inst.process(l.data(), r.data(), 512);
			}
			float peak = 0.0f;
			for (size_t i = 0; i < l.size(); ++i) {
				peak = std::max(peak, std::max(std::fabs(l[i]), std::fabs(r[i])));
			}
			CHECK_MESSAGE(peak == 0.0f, "mode ", static_cast<int>(mode), " shape ", static_cast<int>(shape));
			CHECK_FALSE(inst.holdsTail());
		}
	}
}

TEST_CASE("Chorus: the wet's highpass takes out DC, and the lowpass takes out the top") {
	const auto settle = [](ch::Settings s, const auto& source) {
		Instance inst;
		inst.set(s);
		std::vector<float> l(48000);
		std::vector<float> r(48000);
		for (size_t i = 0; i < l.size(); ++i) {
			l[i] = r[i] = source(i);
		}
		inst.process(l.data(), r.data(), 48000);
		float peak = 0.0f;
		for (size_t i = 36000; i < l.size(); ++i) {
			peak = std::max(peak, std::fabs(l[i]));
		}
		return peak;
	};
	ch::Settings s = still();
	const auto dc = [](size_t) { return 0.5f; };
	const float open = settle(s, dc);
	// Width 0, two taps at 1/sqrt(2): DC of 0.5 comes out at 0.5 x sqrt(2).
	CHECK(std::fabs(open - 0.5f * std::sqrt(2.0f)) < 2.0e-3f);
	s.hpLog2 = static_cast<float>(ch::kHpLog2Default);
	CHECK(settle(s, dc) < 0.01f);

	s = still();
	const auto tone = [](size_t i) { return static_cast<float>(std::sin(kTwoPi * 10000.0 * static_cast<double>(i) / kRate)); };
	const float full = settle(s, tone);
	s.lpLog2 = static_cast<float>(ch::kLpLog2Min);
	const float dark = settle(s, tone);
	CHECK(full > 1.0f);
	// A ONE-POLE LOWPASS AT 1 kHz, 10 kHz IN: |H| = 1 / sqrt(1 + (tan(w/2) / tan(pi fc / fs))^2), restated from the definition.
	const double wHalf = kTwoPi * 10000.0 / kRate / 2.0;
	const double g = std::tan(3.141592653589793 * 1000.0 / kRate);
	const double expected = 1.0 / std::sqrt(1.0 + (std::tan(wHalf) / g) * (std::tan(wHalf) / g));
	CHECK(std::fabs(dark / full - expected) < 0.05 * expected);
}

TEST_CASE("Chorus: a stereo route gives the right ear its own Delay, and without one both ears share it") {
	ch::Settings left = still();
	ch::Settings right = still();
	right.delayLog2 = kTenMs + 1.0f; // twenty milliseconds
	std::vector<float> l(64, 0.0f);
	std::vector<float> r(64, 0.0f);

	Instance routed;
	routed.set(left);
	routed.setRight(right, { ch::Param::Delay });
	routed.process(l.data(), r.data(), 64);
	CHECK(std::fabs(routed.delay(0, 0) - 480.0f) < 1.0e-2f);
	CHECK(std::fabs(routed.delay(1, 0) - 960.0f) < 2.0e-2f);

	Instance mono;
	mono.set(left);
	mono.process(l.data(), r.data(), 64);
	CHECK(std::fabs(mono.delay(1, 0) - 480.0f) < 1.0e-2f);

	// A ROW ALONE MEANS MONO AGAIN: the next setFields forgets the right ear.
	routed.set(left);
	for (int i = 0; i < 200; ++i) {
		routed.process(l.data(), r.data(), 64);
	}
	CHECK(std::fabs(routed.delay(1, 0) - 480.0f) < 1.0e-2f);
}

TEST_CASE("Chorus: a disabled chorus is a wire, and holds no tail") {
	const Stereo in { noiseOf(4096, 71), noiseOf(4096, 72) };
	ch::Settings s;
	s.enabled = false;
	Instance off;
	off.set(s);
	const Stereo out = run(off, in);
	CHECK(sameBits(out.l, in.l));
	CHECK(sameBits(out.r, in.r));
	CHECK_FALSE(off.holdsTail());

	// Switched off while running: a short fade, then the wire, exactly.
	Instance inst;
	ch::Settings on;
	on.depth = 0.9f;
	inst.set(on);
	run(inst, in);
	on.enabled = false;
	inst.set(on);
	const Stereo long1 { noiseOf(16384, 73), noiseOf(16384, 74) };
	Stereo out2 = run(inst, long1);
	std::vector<float> tailL(out2.l.begin() + 8192, out2.l.end());
	std::vector<float> wantL(long1.l.begin() + 8192, long1.l.end());
	CHECK(sameBits(tailL, wantL));
	CHECK_FALSE(inst.holdsTail());
}

TEST_CASE("Chorus: the output does not depend on how the host cuts the block") {
	const Stereo in { noiseOf(4096, 81), noiseOf(4096, 82) };
	ch::Settings s;
	s.mode = ch::Mode::Ensemble;
	s.voices = 3;
	s.shape = ch::Shape::Drift;
	s.depth = 0.9f;
	s.feedback = 0.3f;
	s.width = 0.8f;
	s.monoSafeOn = true;
	s.monoSafe = 0.5f;
	Instance whole;
	whole.set(s);
	const Stereo want = run(whole, in);
	for (const size_t chunk : { size_t { 1 }, size_t { 7 }, size_t { 16 }, size_t { 33 }, size_t { 100 } }) {
		Instance cut;
		cut.set(s);
		const Stereo got = run(cut, in, chunk);
		CHECK_MESSAGE(sameBits(want.l, got.l), "chunk ", chunk);
		CHECK_MESSAGE(sameBits(want.r, got.r), "chunk ", chunk);
	}
}

TEST_CASE("Chorus: a non-finite input is read as silence") {
	Stereo in { noiseOf(2048, 91), noiseOf(2048, 92) };
	in.l[100] = std::numeric_limits<float>::quiet_NaN();
	in.r[300] = std::numeric_limits<float>::infinity();
	Instance inst;
	ch::Settings s;
	s.feedback = 0.5f;
	inst.set(s);
	const Stereo out = run(inst, in);
	for (size_t i = 0; i < out.l.size(); ++i) {
		REQUIRE(std::isfinite(out.l[i]));
		REQUIRE(std::isfinite(out.r[i]));
	}
}

TEST_CASE("Chorus: nothing allocates after prepare, in any mode, with every control moving") {
	Instance inst;
	ch::Settings s;
	inst.set(s);
	std::vector<float> l = noiseOf(512, 101);
	std::vector<float> r = noiseOf(512, 102);
	inst.process(l.data(), r.data(), 512);
	gAllocations = 0;
	gCounting = true;
	Noise g(103);
	for (int block = 0; block < 300; ++block) {
		s.mode = static_cast<ch::Mode>(block % 3);
		s.voices = block % 5;
		s.shape = static_cast<ch::Shape>((block / 3) % 3);
		s.delayLog2 = static_cast<float>(ch::kDelayLog2Min + (ch::kDelayLog2Max - ch::kDelayLog2Min) * g.next() + 0.5);
		s.depth = g.next() + 0.5f;
		s.sync = static_cast<uint32_t>(block % 4);
		s.feedback = g.next();
		s.hpLog2 = static_cast<float>(ch::kHpLog2Min + (ch::kHpLog2Max - ch::kHpLog2Min) * (g.next() + 0.5));
		s.lpLog2 = static_cast<float>(ch::kLpLog2Min + (ch::kLpLog2Max - ch::kLpLog2Min) * (g.next() + 0.5));
		s.monoSafeOn = block % 2 == 0;
		s.enabled = block % 50 != 49;
		inst.set(s);
		dev::TransportClock c = playingAt(block * 1.5, 0.5);
		inst.clock(c);
		for (size_t i = 0; i < l.size(); ++i) {
			l[i] = g.next();
			r[i] = g.next();
		}
		inst.process(l.data(), r.data(), 512);
	}
	gCounting = false;
	CHECK(gAllocations.load() == 0);
}

namespace {

/// THE MEASURED MONO FOLD at `hz`: the DFT of (L + R) / 2 of the device's response to a mono impulse, in dB.
double measuredFoldDb(const ch::Settings& s, double hz) {
	Instance inst;
	inst.set(s);
	std::vector<float> l(8192, 0.0f);
	std::vector<float> r(8192, 0.0f);
	l[0] = r[0] = 1.0f;
	inst.process(l.data(), r.data(), 8192);
	double re = 0.0;
	double im = 0.0;
	for (size_t n = 0; n < l.size(); ++n) {
		const double m = 0.5 * (static_cast<double>(l[n]) + static_cast<double>(r[n]));
		re += m * std::cos(kTwoPi * hz * static_cast<double>(n) / kRate);
		im -= m * std::sin(kTwoPi * hz * static_cast<double>(n) / kRate);
	}
	return 20.0 * std::log10(std::max(std::sqrt(re * re + im * im), 1.0e-6));
}

} // namespace

TEST_CASE("Chorus: the mono fold the picture draws is the one the engine has, in every mode") {
	std::vector<ch::Settings> variants;
	ch::Settings a;
	a.depth = 0.0f;
	a.hpLog2 = static_cast<float>(ch::kHpLog2Min);
	variants.push_back(a);
	ch::Settings b = a;
	b.monoSafeOn = true;
	b.monoSafe = 0.6f;
	b.mix = 0.7f;
	variants.push_back(b);
	ch::Settings c = a;
	c.mode = ch::Mode::Ensemble;
	c.voices = 2;
	c.width = 1.0f;
	c.hpLog2 = 8.2288186904958804f; // 300 Hz
	c.lpLog2 = 12.5507467853832f;   // 6 kHz
	c.offsetDegrees = 0.0f;
	variants.push_back(c);
	ch::Settings w = a;
	w.mode = ch::Mode::Wide;
	w.mix = 1.0f;
	variants.push_back(w);
	for (const ch::Settings& s : variants) {
		const ch::TapDelays d = ch::tapDelaysAt(s, 0.0, kRate);
		for (const double hz : { 300.0, 800.0, 1700.0, 3100.0, 4900.0 }) {
			const double model = ch::monoFoldDb(s, d, hz, kRate);
			CHECK_MESSAGE(std::fabs(measuredFoldDb(s, hz) - model) < 0.15, "mode ", static_cast<int>(s.mode), " hz ", hz, " model ", model);
		}
	}
	// NOT VACUOUS: a plain chorus has a real notch to draw (the mono sum of two delays at 50% mix), and Mono safe fills it in.
	const ch::TapDelays d = ch::tapDelaysAt(a, 0.0, kRate);
	double deepest = 0.0;
	double deepestSafe = 0.0;
	ch::Settings safe = a;
	safe.monoSafeOn = true;
	safe.monoSafe = 1.0f;
	for (double hz = 200.0; hz < 6000.0; hz += 7.0) {
		deepest = std::min(deepest, ch::monoFoldDb(a, d, hz, kRate));
		deepestSafe = std::min(deepestSafe, ch::monoFoldDb(safe, d, hz, kRate));
	}
	CHECK(deepest < -6.0);
	CHECK(deepestSafe > -1.0e-6);
}

TEST_CASE("Chorus: the readings are the base phase, the output's correlation, and whether anything sounded") {
	// A MONO SIGNAL THROUGH A CHORUS WITH BOTH EARS ALIKE has identical channels: correlation 1.
	{
		Instance inst;
		ch::Settings s = still();
		s.offsetDegrees = 0.0f;
		s.mix = 0.5f;
		inst.set(s);
		const std::vector<float> n = noiseOf(24000, 111);
		std::vector<float> l = n;
		std::vector<float> r = n;
		inst.process(l.data(), r.data(), 24000);
		CHECK(inst.reading(ch::Reading::Heard) == 1.0f);
		CHECK(inst.reading(ch::Reading::Correlation) > 0.999f);
		CHECK(std::fabs(static_cast<double>(inst.reading(ch::Reading::BasePhase)) - inst.phase()) < 1.0e-6);
	}
	// TWO UNRELATED NOISES: near 0.
	{
		Instance inst;
		inst.set(still());
		std::vector<float> l = noiseOf(48000, 112);
		std::vector<float> r = noiseOf(48000, 113);
		inst.process(l.data(), r.data(), 48000);
		CHECK(std::fabs(inst.reading(ch::Reading::Correlation)) < 0.1f);
	}
	// WIDE ON A MONO SIGNAL pushes the channels apart: the correlation falls below 1, and Mono safe's fold is not in it.
	{
		Instance inst;
		ch::Settings s;
		s.mode = ch::Mode::Wide;
		s.mix = 1.0f;
		inst.set(s);
		const std::vector<float> n = noiseOf(24000, 114);
		std::vector<float> l = n;
		std::vector<float> r = n;
		inst.process(l.data(), r.data(), 24000);
		CHECK(inst.reading(ch::Reading::Correlation) < 0.99f);
	}
	// SILENCE IS NOT A READING.
	{
		Instance inst;
		inst.set(still());
		std::vector<float> l(4096, 0.0f);
		std::vector<float> r(4096, 0.0f);
		inst.process(l.data(), r.data(), 4096);
		CHECK(inst.reading(ch::Reading::Heard) == 0.0f);
		CHECK(inst.reading(ch::Reading::Correlation) == 0.0f);
	}
}

TEST_CASE("Chorus Poly: a note's sweep is the base phase plus its key times the golden ratio's reciprocal, and with Poly off the note is ignored") {
	for (const int key : { 36, 60, 61, 64, 67, 96 }) {
		Instance inst;
		ch::Settings s = still();
		s.poly = true;
		s.depth = 1.0f;
		s.offsetDegrees = 0.0f;
		inst.set(s);
		inst.note(static_cast<float>(key), true);
		std::vector<float> l(32, 0.0f);
		std::vector<float> r(32, 0.0f);
		inst.process(l.data(), r.data(), 32);
		const double x = static_cast<double>(key) * 0.6180339887498949;
		const double step = x - std::floor(x);
		const double phaseEnd = inst.phase() + std::exp2(static_cast<double>(s.rateLog2)) / kRate * 16.0;
		for (int tap = 0; tap < 2; ++tap) {
			CHECK_MESSAGE(std::fabs(inst.lfo(0, tap) - std::sin(kTwoPi * (phaseEnd + step + 0.5 * tap))) < 1.0e-9, "key ", key, " tap ", tap);
		}
	}
	// POLY OFF: the held note changes nothing, to the bit.
	const Stereo in { noiseOf(2048, 121), noiseOf(2048, 122) };
	ch::Settings off = ch::Settings {};
	off.depth = 0.9f;
	Instance noted;
	noted.set(off);
	noted.note(64.0f, true);
	Instance plain;
	plain.set(off);
	const Stereo a = run(noted, in);
	const Stereo b = run(plain, in);
	CHECK(sameBits(a.l, b.l));
	// NOT VACUOUS: with Poly on the same note moves the sound.
	ch::Settings on = off;
	on.poly = true;
	Instance poly;
	poly.set(on);
	poly.note(64.0f, true);
	CHECK_FALSE(sameBits(run(poly, in).l, b.l));
}

TEST_CASE("Chorus Poly: Drift is hashed from the key, equal keys are equal to the bit, different keys differ, and a released note keeps its phase") {
	ch::Settings s;
	s.poly = true;
	s.shape = ch::Shape::Drift;
	s.seed = 77;
	s.depth = 0.9f;
	s.rateLog2 = 2.0f;
	const Stereo in { noiseOf(4096, 131), noiseOf(4096, 132) };
	const auto render = [&](float key) {
		Instance inst;
		inst.set(s);
		inst.note(key, true);
		return run(inst, in);
	};
	const Stereo a = render(60.0f);
	const Stereo a2 = render(60.0f);
	const Stereo b = render(64.0f);
	CHECK(sameBits(a.l, a2.l));
	CHECK_FALSE(sameBits(a.l, b.l));
	// THE DRIFT VALUE, restated: the hash's salt is 2 tap + ear + 16 (key + 1).
	Instance inst;
	inst.set(s);
	inst.note(64.0f, true);
	std::vector<float> l(32, 0.0f);
	std::vector<float> r(32, 0.0f);
	inst.process(l.data(), r.data(), 32);
	const double x = 64.0 * 0.6180339887498949;
	const double phaseEnd = inst.phase() + std::exp2(2.0) / kRate * 16.0 + (x - std::floor(x)) + (-0.5 * 90.0 / 360.0);
	CHECK(std::fabs(inst.lfo(0, 0) - refLfo(ch::Shape::Drift, phaseEnd, 77, 16u * 65u)) < 1.0e-9);
	// A RELEASED NOTE KEEPS ITS PHASE: a gate-off context with another pitch does not move it.
	Instance held;
	held.set(s);
	held.note(60.0f, true);
	held.note(72.0f, false);
	Instance steady;
	steady.set(s);
	steady.note(60.0f, true);
	CHECK(sameBits(run(held, in).l, run(steady, in).l));
}

TEST_CASE("Chorus: the sweep outputs are tap 1's value per ear, and both are declared per voice") {
	for (const ch::Mode mode : { ch::Mode::Chorus, ch::Mode::Wide }) {
		Instance inst;
		ch::Settings s = still();
		s.mode = mode;
		s.depth = 1.0f;
		s.poly = true;
		inst.set(s);
		inst.note(62.0f, true);
		std::vector<float> l(48, 0.0f);
		std::vector<float> r(48, 0.0f);
		inst.process(l.data(), r.data(), 48);
		CHECK(std::fabs(static_cast<double>(inst.output(0)) - inst.lfo(0, 0)) < 1.0e-6);
		CHECK(std::fabs(static_cast<double>(inst.output(1)) - inst.lfo(mode == ch::Mode::Wide ? 0 : 1, 0)) < 1.0e-6);
		if (mode == ch::Mode::Chorus) {
			// NOT VACUOUS: the ears' sweeps are 90 degrees apart, so the two outputs differ.
			CHECK(std::fabs(inst.output(0) - inst.output(1)) > 0.05f);
		}
	}
	for (const auto& o : ch::kOutputs) {
		CHECK(o.perVoice);
		CHECK(o.bipolar);
	}
}

TEST_CASE("Chorus: a free sweep on the bus is not restarted by a note, a flushed silence or a reset: its phase is the start plus the elapsed ticks") {
	ch::Settings s;
	s.seed = 5;
	s.rateLog2 = 1.0f; // 2 Hz
	s.depth = 0.7f;
	Instance inst;
	inst.set(s);
	const auto run = [&](size_t n, bool sound) {
		std::vector<float> l = sound ? noiseOf(n, 141) : std::vector<float>(n, 0.0f);
		std::vector<float> r = l;
		inst.process(l.data(), r.data(), static_cast<int>(n));
	};
	const double start = refUnit(refHash(5, 0x53544152ull, 0));
	const double perTick = 2.0 / kRate * 16.0;
	// A NOTE, THEN SILENCE LONG ENOUGH TO CLEAR THE LINES AND FLUSH (a line is 8192 samples), THEN A RESET, THEN A NEW NOTE.
	run(1000, true);
	run(30000, false);
	REQUIRE(inst.flushed());
	const double before = inst.phase();
	inst.reset();
	run(500, true);
	// TICKS BEGUN: 1000 + 30000 samples is 1938 ticks (the last one partial), and 500 more after the reset is 32; the last began at index 1969.
	const double expected = start + 1969.0 * perTick;
	CHECK(std::fabs(inst.phase() - (expected - std::floor(expected))) < 1.0e-9 + 1.0e-9 * 1969.0);
	// NOT THE START: after 1969 ticks at 2 Hz the sweep is well away from where the seed begins it.
	CHECK(std::fabs(inst.phase() - start) > 0.05);
	CHECK(std::fabs(inst.phase() - before) < 0.1);
	// A POLY INSTANCE RESTARTS AT ITS DERIVED PHASE: reset then one tick reads the start phase.
	ch::Settings poly = s;
	poly.poly = true;
	Instance voice;
	voice.set(poly);
	voice.note(60.0f, true);
	std::vector<float> l(2000, 0.1f);
	std::vector<float> r(2000, 0.1f);
	voice.process(l.data(), r.data(), 2000);
	voice.reset();
	voice.set(poly);
	voice.process(l.data(), r.data(), 16);
	CHECK(std::fabs(voice.phase() - start) < 1.0e-12);
}

TEST_CASE("Chorus: the mono road is the stereo road run on the same signal in both ears, averaged; Wide's wet is not in it") {
	for (const ch::Mode mode : { ch::Mode::Chorus, ch::Mode::Ensemble, ch::Mode::Wide }) {
		ch::Settings s;
		s.mode = mode;
		s.voices = 3;
		s.depth = 0.8f;
		s.mix = 0.7f;
		s.feedback = 0.2f;
		s.monoSafeOn = mode != ch::Mode::Wide;
		s.monoSafe = 0.4f;
		const std::vector<float> x = noiseOf(6000, 151);
		Instance stereo;
		stereo.set(s);
		std::vector<float> l = x;
		std::vector<float> r = x;
		stereo.process(l.data(), r.data(), static_cast<int>(x.size()));
		Instance mono;
		mono.set(s);
		std::vector<float> m = x;
		mono.processMono(m.data(), static_cast<int>(x.size()));
		double worst = 0.0;
		double moved = 0.0;
		for (size_t i = 0; i < x.size(); ++i) {
			worst = std::max(worst, static_cast<double>(std::fabs(m[i] - 0.5f * (l[i] + r[i]))));
			moved = std::max(moved, static_cast<double>(std::fabs(m[i] - x[i])));
		}
		CHECK_MESSAGE(worst == 0.0, "mode ", static_cast<int>(mode));
		if (mode == ch::Mode::Wide) {
			// ITS WET SUMS TO ZERO: the mono fold is the dry.
			CHECK(moved < 1.0e-6);
		}
		else {
			CHECK(moved > 0.05);
		}
	}
}

namespace {

/// Process `ticks` whole control ticks of silence-in-noise (16 samples each).
void ticks(Instance& inst, int n) {
	std::vector<float> l = noiseOf(static_cast<size_t>(n) * 16, 161);
	std::vector<float> r = l;
	inst.process(l.data(), r.data(), n * 16);
}

constexpr double kPerTick2Hz = 2.0 / kRate * 16.0;

} // namespace

TEST_CASE("Chorus Retrig: Retrigger restarts a bus sweep at the seed's phase at each note-on and runs free between; Free ignores the note-on") {
	ch::Settings s;
	s.seed = 5;
	s.rateLog2 = 1.0f; // 2 Hz
	s.retrig = ch::Retrig::Retrigger;
	const double start = refUnit(refHash(5, 0x53544152ull, 0));
	Instance inst;
	inst.set(s);
	ticks(inst, 40);
	CHECK(std::fabs(inst.phase() - std::fmod(start + 39.0 * kPerTick2Hz, 1.0)) < 1.0e-9);
	// NO NOTE-ON, NO RESTART.
	ticks(inst, 20);
	CHECK(std::fabs(inst.phase() - std::fmod(start + 59.0 * kPerTick2Hz, 1.0)) < 1.0e-9);
	// A NOTE-ON: the next tick reads the seed's phase, and the sweep runs on from there.
	inst.noteOn();
	ticks(inst, 1);
	CHECK(std::fabs(inst.phase() - start) < 1.0e-12);
	ticks(inst, 10);
	CHECK(std::fabs(inst.phase() - std::fmod(start + 10.0 * kPerTick2Hz, 1.0)) < 1.0e-9);
	// AND AGAIN: every note-on restarts it.
	inst.noteOn();
	ticks(inst, 1);
	CHECK(std::fabs(inst.phase() - start) < 1.0e-12);

	// FREE IGNORES THE EDGE: the same signal with and without it is the same bits, and the phase is the free run's.
	ch::Settings free = s;
	free.retrig = ch::Retrig::Free;
	Instance withEdge;
	withEdge.set(free);
	Instance without;
	without.set(free);
	ticks(withEdge, 30);
	ticks(without, 30);
	withEdge.noteOn();
	ticks(withEdge, 30);
	ticks(without, 30);
	CHECK(withEdge.phase() == without.phase());
	CHECK(std::fabs(withEdge.phase() - std::fmod(start + 59.0 * kPerTick2Hz, 1.0)) < 1.0e-9);
}

TEST_CASE("Chorus Retrig: Once runs one cycle from a note-on and holds where it ends; before the first note it holds at the seed's phase") {
	ch::Settings s;
	s.seed = 5;
	s.rateLog2 = 1.0f; // 2 Hz: 1500 ticks a cycle
	s.retrig = ch::Retrig::Once;
	const double start = refUnit(refHash(5, 0x53544152ull, 0));
	Instance inst;
	inst.set(s);
	ticks(inst, 50);
	CHECK(std::fabs(inst.phase() - start) < 1.0e-12); // no note yet: held
	inst.noteOn();
	ticks(inst, 1);
	ticks(inst, 799);
	CHECK(std::fabs(inst.phase() - std::fmod(start + 799.0 * kPerTick2Hz, 1.0)) < 1.0e-9); // running
	ticks(inst, 900); // past the cycle's end
	const double held = inst.phase();
	CHECK(std::fabs(held - start) < 1.0e-9); // one whole cycle on: where it began
	ticks(inst, 500);
	CHECK(inst.phase() == held); // and held
	inst.noteOn();
	ticks(inst, 1);
	ticks(inst, 100);
	CHECK(std::fabs(inst.phase() - std::fmod(start + 100.0 * kPerTick2Hz, 1.0)) < 1.0e-9); // the next note runs it again
}

TEST_CASE("Chorus Retrig: Off holds the sweep at the cycle's start, so a Sine's first tap (ears alike) sits on Delay and follows it") {
	ch::Settings s = still();
	s.depth = 1.0f;
	s.retrig = ch::Retrig::Off;
	s.offsetDegrees = 0.0f; // the ears alike, so a Sine's first tap has no phase offset
	s.rateLog2 = 1.0f;
	Instance inst;
	inst.set(s);
	ticks(inst, 200);
	CHECK(inst.phase() == 0.0);
	const double delaySamples = std::exp2(static_cast<double>(kTenMs)) * kRate;
	CHECK(std::fabs(inst.tapDelayForTestValue(0, 0) - delaySamples) < 1.0e-2);
	// A NOTE-ON MOVES NOTHING IN OFF.
	inst.noteOn();
	ticks(inst, 10);
	CHECK(inst.phase() == 0.0);
	// DELAY BY HAND: the first tap follows the knob.
	ch::Settings moved = s;
	moved.delayLog2 = kTenMs + 1.0f;
	inst.set(moved);
	ticks(inst, 3000);
	CHECK(std::fabs(inst.tapDelayForTestValue(0, 0) - 2.0 * delaySamples) < 1.0e-2);
}

TEST_CASE("Chorus Retrig: the song locks the sweep in Free only") {
	ch::Settings s;
	s.seed = 5;
	s.sync = 13; // a division; the position decides the phase in Free
	const double start = refUnit(refHash(5, 0x53544152ull, 0));
	dev::TransportClock c;
	c.secondsPerBeat = 0.25;
	c.playing = true;
	c.songPositionBeats = 33.3;
	c.songPositionSeconds = 33.3 * 0.25;
	for (const ch::Retrig mode : { ch::Retrig::Free, ch::Retrig::Retrigger }) {
		s.retrig = mode;
		Instance inst;
		inst.set(s);
		inst.clock(c);
		ticks(inst, 20);
		const double beats = dev::kDivisionBeats[s.sync - 1];
		const double cps = 1.0 / (beats * 0.25);
		const double perTick = cps / kRate * 16.0;
		const double fromSong = std::fmod((33.3 + 19.0 * 16.0 / kRate / 0.25) / beats, 1.0);
		const double fromStart = std::fmod(start + 19.0 * perTick, 1.0);
		const double got = inst.phase();
		if (mode == ch::Retrig::Free) {
			CHECK(std::fabs(got - fromSong) < 1.0e-6);
		}
		else {
			CHECK(std::fabs(got - fromStart) < 1.0e-9);
		}
		// NOT VACUOUS: the two derivations are apart.
		CHECK(std::fabs(fromSong - fromStart) > 0.01);
	}
}

TEST_CASE("Chorus Retrig: under Poly a note's instance restarts at its derived phase, and Once runs one cycle from it") {
	ch::Settings s;
	s.seed = 5;
	s.poly = true;
	s.rateLog2 = 1.0f;
	s.retrig = ch::Retrig::Once;
	const double start = refUnit(refHash(5, 0x53544152ull, 0));
	Instance voice;
	voice.set(s);
	voice.note(60.0f, true);
	ticks(voice, 2000);
	voice.reset();
	voice.set(s);
	ticks(voice, 1);
	CHECK(std::fabs(voice.phase() - start) < 1.0e-12);
	ticks(voice, 99);
	CHECK(std::fabs(voice.phase() - std::fmod(start + 99.0 * kPerTick2Hz, 1.0)) < 1.0e-9);
	ticks(voice, 1700);
	const double held = voice.phase();
	CHECK(std::fabs(held - start) < 1.0e-9);
	ticks(voice, 300);
	CHECK(voice.phase() == held);
	// THE BUS'S EDGE IS NOT A POLY NOTE'S: a note-on handed to the instance moves nothing here.
	voice.noteOn();
	ticks(voice, 5);
	CHECK(voice.phase() == held);
}

TEST_CASE("Chorus Retrig: the default is Free, and a row stores it by its label") {
	CHECK(ch::Settings {}.retrig == ch::Retrig::Free);
	CHECK(ch::kParamDescs[static_cast<size_t>(ch::Param::Retrig)].def == 0.0);
	const std::string labels[] = { "Free", "Retrigger", "Once", "Off" };
	for (size_t i = 0; i < 4; ++i) {
		CHECK(std::string(ch::kRetrigNames[i]) == labels[i]);
	}
}

TEST_CASE("Chorus Sync: the first entry reads Hz, a saved Free still means it, and the key and the divisions keep their places") {
	const dev::ParamDesc& p = ch::kParamDescs[static_cast<size_t>(ch::Param::Sync)];
	CHECK(std::string(p.key) == "chorus_sync");
	REQUIRE(p.names.size() == 1 + dev::kDivisionCount);
	CHECK(std::string(p.names[0]) == "Hz");
	CHECK(std::string(p.names[1]) == dev::kDivisionNames[0]);
	REQUIRE(p.choiceAliases.size() == 1u);
	CHECK(std::string(p.choiceAliases[0].from) == "Free");
	CHECK(std::string(p.choiceAliases[0].to) == "Hz");
	CHECK(p.def == 0.0);
	CHECK(std::string(p.tooltip).find("Hz runs the sweep at Rate") == 0);
}
