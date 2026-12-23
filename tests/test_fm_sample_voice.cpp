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
 */

// THE FM VOICE'S SAMPLE STATE (src/dsp/fm_voice.*): the travel, the Start latched at the note, the key latched at the release, and a
// One-shot's hold on its voice. The read itself (`sampleRegionRead`) has its own oracle in test_fm_sample_region.cpp; here the voice is
// asserted to drive it: the frames it reads, by value against the rule restated, and the life it gives the voice.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "dsp/fm_voice.h"
#include "fx/fmsource/fm_source_slot.h"
#include "test_heap.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <new>
#include <tuple>
#include <vector>

// ALLOCATIONS ON THE AUDIO ROAD ARE COUNTED while a case arms the counter (the thread that renders).
namespace {
thread_local bool gArmed = false;
thread_local long gAllocs = 0;
} // namespace

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmismatched-new-delete"
void* operator new(std::size_t n) {
	if (gArmed) {
		++gAllocs;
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
	if (gArmed) {
		++gAllocs;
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
#include "nothrow_new_forwarding.h"

namespace {

using namespace feathers;

constexpr double kRate = 48000.0;
constexpr double kPi = 3.14159265358979323846;
constexpr double kA4 = 440.0;
constexpr float kA4Key = 69.0f;

/// A SINE FILE in closed form: `period` frames a cycle, `frames` long, silent outside.
struct ClosedFormFile {
	double period = 0.0;
	double frames = 0.0;
	static float read(const void* data, int, double frame, double) noexcept {
		const auto* f = static_cast<const ClosedFormFile*>(data);
		if (!(frame >= 0.0) || frame >= f->frames) {
			return 0.0f;
		}
		return static_cast<float>(std::sin(2.0 * kPi * frame / f->period));
	}
};

/// THE SAME FILE, every frame the voice reads written down (into room reserved before the render: no allocation on the road).
struct RecordedFile {
	const ClosedFormFile* file = nullptr;
	std::vector<double>* frames = nullptr;
	static float read(const void* data, int channel, double frame, double step) noexcept {
		const auto* r = static_cast<const RecordedFile*>(data);
		if (r->frames != nullptr && r->frames->size() < r->frames->capacity()) {
			r->frames->push_back(frame);
		}
		return ClosedFormFile::read(r->file, channel, frame, step);
	}
};

fmx::Controls allOffSlots() {
	fmx::Controls c;
	for (fmx::SlotControls& s : c.slot) {
		s.kind = fmx::Kind::Off;
		s.level = 0.0f;
	}
	return c;
}

/// SLOT `s` A SAMPLE of `f` at its root A4: at a note of A4 it plays the file at its own speed, a quarter frame per inner sample (one per host sample).
void asSample(fmx::SlotControls& s, const ClosedFormFile& f, uint64_t serial) {
	s.kind = fmx::Kind::Sample;
	s.sample.data = &f;
	s.sample.read = &ClosedFormFile::read;
	s.sample.frames = f.frames;
	s.sample.rate = kRate;
	s.sample.channels = 1;
	s.sampleSerial = serial;
	s.sampleRootKey = kA4Key;
	s.level = 1.0f;
}

fmx::Voice makeVoice(const fmx::Controls& c, double hz = kA4) {
	fmx::Voice v;
	v.setSampleRate(kRate);
	v.setControls(c);
	v.noteOn(hz, 7);
	return v;
}

/// `samples` host samples in calls of `cut`.
std::vector<float> render(fmx::Voice& v, int samples, int cut = 32) {
	std::vector<float> out(static_cast<size_t>(samples));
	for (int at = 0; at < samples; at += cut) {
		v.renderMono(out.data() + at, std::min(cut, samples - at));
	}
	return out;
}

float worstOf(const std::vector<float>& a, const std::vector<float>& b, size_t from) {
	float w = 0.0f;
	for (size_t i = from; i < a.size() && i < b.size(); ++i) {
		w = std::max(w, std::fabs(a[i] - b[i]));
	}
	return w;
}

} // namespace

TEST_CASE("sample voice: a Sample slot that stood idle for a while, then sounds, has travelled exactly as far as one that sounded all along, and then sounds as it does") {
	const ClosedFormFile file { kRate / kA4, 8.0 * kRate };
	fmx::Controls idle = allOffSlots();
	asSample(idle.slot[0], file, 3);
	idle.slot[0].level = 0.0f; // out of the mix, reaching nothing: not rendered
	idle.slot[0].sampleLoopMode = fmx::SampleLoop::Forward;
	idle.slot[0].sampleStart = 500.0;
	idle.slot[0].sampleEnd = 2500.0;
	fmx::Controls sounding = idle;
	sounding.slot[0].level = 1.0f;
	fmx::Voice v = makeVoice(idle);
	fmx::Voice all = makeVoice(sounding);
	for (const int n : { 1024, 2048 + 512, 4000 }) { // steady idle calls of 32, the travel added as one product per call
		CAPTURE(n);
		(void)render(v, n);
		(void)render(all, n);
		CHECK_FALSE(v.renderedForTest(0));
		CHECK(all.renderedForTest(0));
		CHECK(v.samplePosForTest(0) == all.samplePosForTest(0)); // exactly: the travel is a sum of whole units
	}
	// BY VALUE: a quarter frame per inner sample, so the travel is the host samples rendered (to the travel's unit).
	CHECK(std::fabs(v.samplePosForTest(0) - (1024.0 + 2560.0 + 4000.0)) < 1.0e-5);
	// BROUGHT IN: once its level's ramp and the decimators' memory of it are past, it is the slot that sounded all along.
	v.setControls(sounding);
	const std::vector<float> a = render(v, 4096);
	const std::vector<float> b = render(all, 4096);
	CHECK(v.samplePosForTest(0) == all.samplePosForTest(0));
	CHECK(worstOf(a, b, 2048) < 1.0e-6f);
	CHECK(worstOf(a, b, 0) > 1.0e-3f); // not vacuous: the ramp in is heard
}

TEST_CASE("sample voice: a looped Sample read renders the same samples whether the host cuts its calls into 4, 8 or 32") {
	const ClosedFormFile file { kRate / kA4 * 1.37, 4.0 * kRate };
	fmx::Controls c = allOffSlots();
	asSample(c.slot[0], file, 4);
	c.slot[0].sampleLoopMode = fmx::SampleLoop::Forward;
	c.slot[0].sampleStart = 300.25;
	c.slot[0].sampleEnd = 1000.5; // a loop of 700.25 frames: the wrap falls between host samples
	fmx::Voice v4 = makeVoice(c, kA4 * 1.19);
	fmx::Voice v8 = makeVoice(c, kA4 * 1.19);
	fmx::Voice v32 = makeVoice(c, kA4 * 1.19);
	const std::vector<float> a = render(v4, 4096, 4);
	const std::vector<float> b = render(v8, 4096, 8);
	const std::vector<float> d = render(v32, 4096, 32);
	CHECK(a == b);
	CHECK(a == d);
	CHECK(v4.samplePosForTest(0) == v32.samplePosForTest(0));
	CHECK(v4.samplePosForTest(0) > 2.0 * 700.25); // not vacuous: it wrapped at least twice
}

TEST_CASE("sample voice: a note latches Start as it stands at its first rendered sample; a Start moved mid-note moves the next note only") {
	const ClosedFormFile file { kRate / kA4 * 0.913, 4.0 * kRate };
	fmx::Controls at1000 = allOffSlots();
	asSample(at1000.slot[0], file, 5);
	at1000.slot[0].sampleStart = 1000.0;
	fmx::Controls at3000 = at1000;
	at3000.slot[0].sampleStart = 3000.0;
	// LATCHED AT THE FIRST RENDERED SAMPLE, not at the note-on: a Start set between the two is the note's.
	fmx::Voice early = makeVoice(at1000);
	early.setControls(at3000);
	(void)render(early, 32);
	CHECK(early.sampleStartForTest(0) == 3000.0);
	// MOVED MID-NOTE: the note keeps its Start, and sounds as one never moved.
	fmx::Voice v = makeVoice(at1000);
	fmx::Voice kept = makeVoice(at1000);
	const std::vector<float> before = render(v, 512);
	(void)render(kept, 512);
	v.setControls(at3000);
	const std::vector<float> after = render(v, 1024);
	const std::vector<float> keptAfter = render(kept, 1024);
	CHECK(v.sampleStartForTest(0) == 1000.0);
	CHECK(after == keptAfter);
	// THE NEXT NOTE starts at the new Start, as a voice made there does.
	v.noteOn(kA4, 7);
	const std::vector<float> next = render(v, 1024);
	CHECK(v.sampleStartForTest(0) == 3000.0);
	fmx::Voice fresh = makeVoice(at3000);
	const std::vector<float> freshOut = render(fresh, 1024);
	CHECK(worstOf(next, freshOut, 256) < 1.0e-6f); // past the decimators' memory of the note before
	CHECK(worstOf(next, keptAfter, 256) > 0.05f);  // not vacuous: the two Starts sound apart
	(void)before;
}

TEST_CASE("sample voice: Loop off and on read the frames the rule names: Start plus the travel, wrapped into Start..End with Loop on, and nothing once a one-shot has run off End") {
	const ClosedFormFile file { kRate / kA4, 4.0 * kRate };
	constexpr double kStart = 1000.0;
	constexpr double kEnd = 1600.1; // 600.1 frames: the run-off falls between two reads
	for (const bool loop : { false, true }) {
		CAPTURE(loop);
		std::vector<double> frames;
		frames.reserve(1u << 15);
		const RecordedFile rec { &file, &frames };
		fmx::Controls c = allOffSlots();
		asSample(c.slot[0], file, 6);
		c.slot[0].sample.data = &rec;
		c.slot[0].sample.read = &RecordedFile::read;
		c.slot[0].sampleStart = kStart;
		c.slot[0].sampleEnd = kEnd;
		c.slot[0].sampleLoopMode = loop ? fmx::SampleLoop::Forward : fmx::SampleLoop::Off;
		fmx::Voice v = makeVoice(c);
		(void)render(v, 4096); // 16384 inner samples
		// THE RULE, RESTATED: at A4 on a root of A4 the read moves a quarter frame per inner sample, first moved and then read.
		const double len = kEnd - kStart;
		const size_t expected = loop ? 4u * 4096u : 2400u; // a one-shot reads while 0.25 k < 600.1
		REQUIRE(frames.size() == expected);
		double worst = 0.0;
		for (size_t k = 0; k < frames.size(); ++k) {
			const double travel = 0.25 * static_cast<double>(k + 1);
			const double want = kStart + (loop ? std::fmod(travel, len) : travel);
			worst = std::max(worst, std::fabs(frames[k] - want));
		}
		// THE BOUND, DERIVED: each step is rounded once into the travel's fixed point (at most half a unit, 2^-33 frames), so after k steps the travel is within k / 2^33 frames of the
		// exact sum; the frame's own double rounding adds an ulp or two at a few thousand frames (under 1e-12). The old read summed the steps in double instead, which is off by about as much.
		const double bound = static_cast<double>(frames.size()) * 0.5 * fmx::kSampleTravelUnit + 1.0e-9;
		CAPTURE(worst);
		CAPTURE(bound);
		CHECK(worst <= bound);
	}
}

TEST_CASE("sample voice: a One-shot holds its voice past the key until it has run off End and its tail has rung out, the output then exactly zero; Gated never holds") {
	const ClosedFormFile file { kRate / kA4, 4.0 * kRate };
	fmx::Controls c = allOffSlots();
	asSample(c.slot[0], file, 7);
	c.slot[0].sampleEnd = 600.0; // 600 frames: 600 host samples at the file's speed
	c.slot[0].samplePlay = fmx::SamplePlay::OneShot;
	fmx::Voice v = makeVoice(c);
	CHECK(v.sampleHolding()); // not run off: it holds from the note's start
	const std::vector<float> start = render(v, 64);
	CHECK(v.sampleHolding());
	v.release(); // a short key: the One-shot plays on
	CHECK(v.sampleHolding());
	int host = 64;
	int firstFree = -1;
	std::vector<float> block(32);
	while (host < 4096) {
		v.renderMono(block.data(), 32);
		host += 32;
		if (!v.sampleHolding()) {
			firstFree = host;
			// THE BLOCK IT LET GO IN IS EXACTLY ZERO, and every one after.
			for (const float x : block) {
				REQUIRE(x == 0.0f);
			}
			break;
		}
		const bool early = v.sampleDoneForTest(0) && host < 600;
		CHECK_FALSE(early); // not run off before End
	}
	CAPTURE(firstFree);
	REQUIRE(firstFree > 0);
	CHECK(v.sampleDoneForTest(0));
	CHECK(firstFree > 600 + fmx::kSilentTail); // never at the read's end alone: the tail rings out first
	CHECK(firstFree <= 600 + fmx::kSilentTail + 3 * 32);
	for (int i = 0; i < 8; ++i) {
		v.renderMono(block.data(), 32);
		for (const float x : block) {
			REQUIRE(x == 0.0f);
		}
		CHECK_FALSE(v.sampleHolding());
	}
	CHECK(std::fabs(start[40]) > 0.0f); // not vacuous: it sounded
	// GATED (every patch so far): never holds, before or after the key.
	fmx::Controls gated = c;
	gated.slot[0].samplePlay = fmx::SamplePlay::Gated;
	fmx::Voice g = makeVoice(gated);
	CHECK_FALSE(g.sampleHolding());
	(void)render(g, 256);
	g.release();
	(void)render(g, 2048);
	CHECK_FALSE(g.sampleHolding());
	// A NEW NOTE ON THE SAME VOICE holds again from its start.
	v.noteOn(kA4, 7);
	CHECK_FALSE(v.sampleDoneForTest(0));
	CHECK(v.sampleHolding());
}

TEST_CASE("sample voice: a looped Sample read allocates nothing, a release and the hold included") {
	const ClosedFormFile file { kRate / kA4, 4.0 * kRate };
	fmx::Controls c = allOffSlots();
	asSample(c.slot[0], file, 8);
	c.slot[0].sampleLoopMode = fmx::SampleLoop::Forward;
	c.slot[0].sampleStart = 200.0;
	c.slot[0].sampleEnd = 900.0;
	c.slot[0].samplePlay = fmx::SamplePlay::OneShot;
	fmx::Voice v = makeVoice(c);
	std::vector<float> block(32);
	gAllocs = 0;
	gArmed = true;
	for (int i = 0; i < 64; ++i) {
		v.renderMono(block.data(), 32);
	}
	v.release();
	bool holding = true;
	for (int i = 0; i < 128; ++i) {
		v.renderMono(block.data(), 32);
		holding = v.sampleHolding();
	}
	gArmed = false;
	CHECK(gAllocs == 0);
	CHECK_FALSE(holding); // released, the read ran on to End and off it
}

namespace {
/// AN ALL-ZERO FILE.
float silentRead(const void*, int, double, double) noexcept { return 0.0f; }
/// A FILE THAT COUNTS EVERY READ OUTSIDE ITS OWN FRAMES (a read the region should never ask for).
struct BoundedFile {
	const ClosedFormFile* file = nullptr;
	double frames = 0.0;
	mutable long outside = 0;
	static float read(const void* data, int channel, double frame, double step) noexcept {
		const auto* b = static_cast<const BoundedFile*>(data);
		if (!(frame >= 0.0) || frame >= b->frames) {
			++b->outside;
			return 0.0f;
		}
		return ClosedFormFile::read(b->file, channel, frame, step);
	}
};
} // namespace

TEST_CASE("sample voice: a Gated one-shot that has run off End reaches exact zero after its tail; a Gated loop sounds on and holds nothing; an all-zero One-shot holds nothing") {
	const ClosedFormFile file { kRate / kA4, 4.0 * kRate };
	// GATED, LOOP OFF: the voice's own output is exactly zero once the tail has rung out (so the host's silence can let it go); it never held the voice itself.
	fmx::Controls once = allOffSlots();
	asSample(once.slot[0], file, 9);
	once.slot[0].sampleEnd = 600.0;
	fmx::Voice v = makeVoice(once);
	const std::vector<float> out = render(v, 2048);
	CHECK(std::fabs(out[100]) > 0.0f);
	CHECK(v.sampleDoneForTest(0));
	CHECK_FALSE(v.sampleHolding());
	for (size_t i = 608 + fmx::kSilentTail + 64; i < out.size(); ++i) {
		CAPTURE(i);
		REQUIRE(out[i] == 0.0f);
	}
	// GATED, LOOPED: sounds on as long as the voice lives (its envelope ends it), never held by the read.
	fmx::Controls looped = once;
	looped.slot[0].sampleLoopMode = fmx::SampleLoop::Forward;
	fmx::Voice l = makeVoice(looped);
	(void)render(l, 4096);
	l.release();
	const std::vector<float> late = render(l, 8192);
	double e = 0.0;
	for (size_t i = late.size() - 1024; i < late.size(); ++i) {
		e += static_cast<double>(late[i]) * static_cast<double>(late[i]);
	}
	CHECK(e > 100.0);
	CHECK_FALSE(l.sampleDoneForTest(0));
	CHECK_FALSE(l.sampleHolding());
	// ONE-SHOT OVER AN ALL-ZERO FILE (its peak, as the holder stamps it at the build, is 0): nothing held, before and after the key.
	fmx::Controls zero = once;
	zero.slot[0].samplePlay = fmx::SamplePlay::OneShot;
	zero.slot[0].sample.read = &silentRead;
	zero.slot[0].sample.peak = 0.0f;
	CHECK_FALSE(makeVoice(zero).sampleHolding());
	fmx::Voice z = makeVoice(zero);
	(void)render(z, 256);
	CHECK_FALSE(z.sampleHolding());
	z.release();
	(void)render(z, 256);
	CHECK_FALSE(z.sampleHolding());
}

TEST_CASE("sample voice: a retrigger and a steal latch Start again and restart the read; a legato note or a glide is a pitch change only, the read going on and nothing latched; two notes of a sample-and-hold Start latch two values") {
	const ClosedFormFile file { kRate / kA4, 4.0 * kRate };
	fmx::Controls c = allOffSlots();
	asSample(c.slot[0], file, 10);
	c.slot[0].sampleStart = 1000.0;
	fmx::Voice v = makeVoice(c);
	(void)render(v, 512);
	CHECK(v.sampleStartForTest(0) == 1000.0);
	// A RETRIGGER (or a steal: both are a note-on on a sounding voice): the new Start, the read from it.
	c.slot[0].sampleStart = 2000.0;
	v.setControls(c);
	v.noteOn(kA4, 7);
	(void)render(v, 32);
	CHECK(v.sampleStartForTest(0) == 2000.0);
	CHECK(std::fabs(v.sampleHeadForTest(0).frame - (2000.0 + 32.0)) < 1.0e-5); // one frame per host sample from the new Start
	// A LEGATO NOTE MID-READ, an octave up, while the Start is modulated elsewhere: the read goes on from where it was at the new pitch (two frames a host sample), and the Start does not move it.
	c.slot[0].sampleStart = 500.0;
	v.setControls(c);
	const double before = v.sampleHeadForTest(0).frame;
	v.setFrequency(2.0 * kA4);
	(void)render(v, 32);
	CHECK(v.sampleStartForTest(0) == 2000.0);
	CHECK(v.sampleBiasForTest(0) == 0);
	CHECK(std::fabs(v.sampleHeadForTest(0).frame - (before + 64.0)) < 1.0e-5);
	// SAMPLE-AND-HOLD: two notes, each with the Start its hold gave it as it began, each latched by value.
	for (const double held : { 1234.5, 2718.25 }) {
		CAPTURE(held);
		fmx::Controls h = c;
		h.slot[0].sampleStart = held;
		fmx::Voice n = makeVoice(h);
		(void)render(n, 32);
		h.slot[0].sampleStart = held + 777.0; // the hold moves on mid-note
		n.setControls(h);
		(void)render(n, 32);
		CHECK(n.sampleStartForTest(0) == held);
		CHECK(std::fabs(n.sampleHeadForTest(0).frame - (held + 64.0)) < 1.0e-5);
	}
}

TEST_CASE("sample voice: a One-shot beside a Basic slot that still sounds lets go of the voice at its own run-off and tail, while the output goes on; alone it lets go at exact zero") {
	const ClosedFormFile file { kRate / kA4, 4.0 * kRate };
	fmx::Controls c = allOffSlots();
	asSample(c.slot[0], file, 14);
	c.slot[0].sampleEnd = 600.0;
	c.slot[0].samplePlay = fmx::SamplePlay::OneShot;
	c.slot[1].kind = fmx::Kind::Basic;
	c.slot[1].level = 0.5f; // a sine at the note, in the mix all along (the voice's own rules end it)
	fmx::Voice v = makeVoice(c);
	std::vector<float> block(32);
	int host = 0;
	int firstFree = -1;
	while (host < 4096 && firstFree < 0) {
		v.renderMono(block.data(), 32);
		host += 32;
		if (!v.sampleHolding()) {
			firstFree = host;
		}
	}
	CAPTURE(firstFree);
	// THE SAMPLE SLOT'S HOLD ENDS WHERE IT ENDS ALONE: run off at the call ending 608, then the tail (the same count the lone One-shot gives).
	CHECK(firstFree == 608 + fmx::kSilentTail + 32);
	float loud = 0.0f;
	for (const float x : block) {
		loud = std::max(loud, std::fabs(x));
	}
	CHECK(loud > 0.1f); // the Basic slot still sounds: it is not the sample's hold that ends it
	// ALONE: the same count, and the output exactly zero there.
	fmx::Controls alone = c;
	alone.slot[1].kind = fmx::Kind::Off;
	alone.slot[1].level = 0.0f;
	fmx::Voice a = makeVoice(alone);
	host = 0;
	int aloneFree = -1;
	while (host < 4096 && aloneFree < 0) {
		a.renderMono(block.data(), 32);
		host += 32;
		if (!a.sampleHolding()) {
			aloneFree = host;
			for (const float x : block) {
				REQUIRE(x == 0.0f);
			}
		}
	}
	CHECK(aloneFree == firstFree);
}

TEST_CASE("sample voice: a sample swapped under a note keeps the travel and the latch; a shorter file under the head finishes the read, and no read falls outside the file") {
	const ClosedFormFile file { kRate / kA4, 4.0 * kRate };
	const ClosedFormFile shortFile { kRate / kA4, 800.0 };
	BoundedFile longB { &file, file.frames };
	BoundedFile shortB { &shortFile, shortFile.frames };
	fmx::Controls c = allOffSlots();
	asSample(c.slot[0], file, 11);
	c.slot[0].sample.data = &longB;
	c.slot[0].sample.read = &BoundedFile::read;
	c.slot[0].sampleStart = 500.0;
	fmx::Voice v = makeVoice(c);
	(void)render(v, 1024);
	const double travel = v.samplePosForTest(0);
	// THE SWAP: the same travel, the same latch, no rebase.
	fmx::Controls swapped = c;
	swapped.slot[0].sample.data = &shortB;
	swapped.slot[0].sample.frames = shortFile.frames;
	swapped.slot[0].sampleSerial = 12;
	v.setControls(swapped);
	(void)render(v, 32);
	CHECK(v.sampleStartForTest(0) == 500.0);
	CHECK(v.sampleBiasForTest(0) == 0);
	CHECK(std::fabs(v.samplePosForTest(0) - (travel + 32.0)) < 1.0e-5);
	// THE HEAD (500 + 1056) IS PAST THE SHORTER FILE'S END (800): the read has run off.
	CHECK(v.sampleDoneForTest(0));
	CHECK(v.sampleHeadForTest(0).finished);
	(void)render(v, 1024);
	CHECK(longB.outside == 0);
	CHECK(shortB.outside == 0);
}

TEST_CASE("sample voice: a looped read whose End moves under the note, rebased, allocates nothing") {
	const ClosedFormFile file { kRate / kA4, 4.0 * kRate };
	fmx::Controls c = allOffSlots();
	asSample(c.slot[0], file, 13);
	c.slot[0].sampleLoopMode = fmx::SampleLoop::Forward;
	c.slot[0].sampleStart = 100.0;
	c.slot[0].sampleEnd = 900.0;
	fmx::Voice v = makeVoice(c);
	std::vector<float> block(32);
	(void)render(v, 2048);
	gAllocs = 0;
	gArmed = true;
	for (int i = 0; i < 64; ++i) {
		c.slot[0].sampleEnd = 900.0 + 7.0 * static_cast<double>(i % 9);
		v.setControls(c);
		v.renderMono(block.data(), 32);
	}
	gArmed = false;
	CHECK(gAllocs == 0);
	CHECK(v.sampleBiasForTest(0) != 0); // not vacuous: the moves were rebased
}

namespace {
/// A FILE THAT IS SILENT FOR ITS FIRST `quiet` FRAMES, then the sine.
struct LateFile {
	const ClosedFormFile* file = nullptr;
	double quiet = 0.0;
	static float read(const void* data, int channel, double frame, double step) noexcept {
		const auto* l = static_cast<const LateFile*>(data);
		return frame < l->quiet ? 0.0f : ClosedFormFile::read(l->file, channel, frame, step);
	}
};
} // namespace

TEST_CASE("sample voice: a One-shot whose file opens with silence holds its voice through the silence, after a key released inside it, and sounds") {
	const ClosedFormFile file { kRate / kA4, 4.0 * kRate };
	const LateFile late { &file, 400.0 };
	fmx::Controls c = allOffSlots();
	asSample(c.slot[0], file, 15);
	c.slot[0].sample.data = &late;
	c.slot[0].sample.read = &LateFile::read;
	c.slot[0].sampleEnd = 1200.0;
	c.slot[0].samplePlay = fmx::SamplePlay::OneShot;
	fmx::Voice v = makeVoice(c);
	const std::vector<float> quiet = render(v, 64);
	for (const float x : quiet) {
		REQUIRE(x == 0.0f); // nothing yet
	}
	v.release(); // inside the silence
	CHECK(v.sampleHolding());
	const std::vector<float> rest = render(v, 640);
	CHECK(v.sampleHolding());
	float loud = 0.0f;
	for (size_t i = 400; i < rest.size(); ++i) {
		loud = std::max(loud, std::fabs(rest[i]));
	}
	CHECK(loud > 0.5f); // it was kept, and it sounded
}

TEST_CASE("sample voice: a read that has run off stays run off until the next note: a longer file swapped in, the loop turned on and End moved past the head bring nothing back") {
	const ClosedFormFile file { kRate / kA4, 4.0 * kRate };
	const ClosedFormFile longer { kRate / kA4, 8.0 * kRate };
	for (int how = 0; how < 3; ++how) {
		CAPTURE(how);
		fmx::Controls c = allOffSlots();
		asSample(c.slot[0], file, 16);
		c.slot[0].sampleEnd = 600.0;
		c.slot[0].samplePlay = fmx::SamplePlay::OneShot;
		fmx::Voice v = makeVoice(c);
		(void)render(v, 1024);
		REQUIRE(v.sampleDoneForTest(0));
		fmx::Controls after = c;
		if (how == 0) {
			after.slot[0].sample.data = &longer;
			after.slot[0].sample.frames = longer.frames;
			after.slot[0].sampleSerial = 17;
			after.slot[0].sampleEnd = 0.0; // the whole of the longer file
		}
		else if (how == 1) {
			after.slot[0].sampleLoopMode = fmx::SampleLoop::Forward;
		}
		else {
			after.slot[0].sampleEnd = 3000.0; // past the head (about 1024 frames in)
		}
		v.setControls(after);
		const std::vector<float> out = render(v, 2048);
		CHECK(v.sampleDoneForTest(0));
		for (const float x : out) {
			REQUIRE(x == 0.0f);
		}
		CHECK_FALSE(v.sampleHolding());
		// THE NEXT NOTE plays again.
		v.noteOn(kA4, 7);
		CHECK_FALSE(v.sampleDoneForTest(0));
		const std::vector<float> again = render(v, 256);
		CHECK(std::fabs(again[100]) > 0.0f);
	}
}

TEST_CASE("sample voice: a rebase that leaves a free read past End marks it run off, as the read would") {
	const ClosedFormFile file { kRate / kA4, 4.0 * kRate };
	fmx::Controls c = allOffSlots();
	asSample(c.slot[0], file, 18);
	c.slot[0].sampleEnd = 3000.0;
	fmx::Voice v = makeVoice(c);
	(void)render(v, 1024); // the head about 1024 frames in
	CHECK_FALSE(v.sampleDoneForTest(0));
	c.slot[0].sampleEnd = 800.0; // End moved behind the head: a free read is finished from here
	v.setControls(c);
	(void)render(v, 32);
	CHECK(v.sampleDoneForTest(0));
	CHECK(v.sampleHeadForTest(0).finished);
}

TEST_CASE("sample voice: under phase modulation the read is Start plus the travel, then the move ((s + u) + m), within the rounding of the old order (s + (u + m))") {
	const ClosedFormFile file { kRate / kA4, 4.0 * kRate };
	fmx::Controls c = allOffSlots();
	asSample(c.slot[0], file, 19);
	c.slot[0].sampleStart = 1500.0;
	c.slot[1].kind = fmx::Kind::Basic;
	c.slot[1].coarseSemitones = 7.0f;
	c.slot[1].level = 0.0f; // heard only through the route
	c.route[static_cast<size_t>(fmx::routeIndex(0, 1))].fm = 0.6f;
	fmx::Voice v = makeVoice(c);
	std::vector<fmx::Voice::SampleReadTrace> reads;
	reads.reserve(1u << 14);
	v.traceSampleReadsForTest(0, &reads);
	(void)render(v, 2048);
	v.traceSampleReadsForTest(0, nullptr);
	REQUIRE(reads.size() == 4u * 2048u);
	// THE BOUND, DERIVED: each of the two orders rounds twice, each rounding within half an ulp (2^-53 relative) of the value it makes, so the two differ by at most
	// 2^-53 (|s + u| + |u + m| + 2 |s + u + m|).
	constexpr double kHalfUlp = 1.0 / 9007199254740992.0;
	double worst = 0.0;
	double moved = 0.0;
	for (const auto& r : reads) {
		const double oldOrder = r.start + (r.travel + r.moved);
		const double bound = kHalfUlp * (std::fabs(r.start + r.travel) + std::fabs(r.travel + r.moved) + 2.0 * std::fabs(r.start + r.travel + r.moved));
		worst = std::max(worst, std::fabs(r.frame - oldOrder) - bound);
		moved = std::max(moved, std::fabs(r.moved));
	}
	CAPTURE(worst);
	CHECK(worst <= 0.0);
	CHECK(moved > 1.0); // not vacuous: the route moves the read by frames
}

TEST_CASE("sample voice: a release latches each Sample slot's travel once; a second release changes nothing, and a note-on clears it") {
	const ClosedFormFile file { kRate / kA4, 4.0 * kRate };
	fmx::Controls c = allOffSlots();
	asSample(c.slot[0], file, 20);
	c.slot[0].sampleLoopMode = fmx::SampleLoop::Forward;
	c.slot[0].sampleEnd = 900.0;
	fmx::Voice v = makeVoice(c);
	(void)render(v, 320);
	CHECK_FALSE(v.sampleReleasedForTest(0));
	const double travel = v.samplePosForTest(0);
	v.release();
	CHECK(v.sampleReleasedForTest(0));
	CHECK(v.sampleReleasedAtForTest(0) == travel);
	(void)render(v, 320);
	v.release();
	CHECK(v.sampleReleasedAtForTest(0) == travel);
	v.noteOn(kA4, 7);
	CHECK_FALSE(v.sampleReleasedForTest(0));
}

TEST_CASE("sample voice: Reverse turns round the direction the speed's sign gives: forward at speed 1, backward with Reverse or at speed -1, and forward again with both; speed 0 holds the read still") {
	const ClosedFormFile file { kRate / kA4, 4.0 * kRate };
	constexpr double kStart = 1000.0;
	constexpr double kEnd = 3000.0;
	for (const auto& [speed, reverse, forward] : { std::tuple<double, bool, bool> { 1.0, false, true }, std::tuple<double, bool, bool> { 1.0, true, false },
	                                               std::tuple<double, bool, bool> { -1.0, false, false }, std::tuple<double, bool, bool> { -1.0, true, true } }) {
		CAPTURE(speed);
		CAPTURE(reverse);
		std::vector<double> frames;
		frames.reserve(1u << 12);
		const RecordedFile rec { &file, &frames };
		fmx::Controls c = allOffSlots();
		asSample(c.slot[0], file, 21);
		c.slot[0].sample.data = &rec;
		c.slot[0].sample.read = &RecordedFile::read;
		c.slot[0].sampleStart = kStart;
		c.slot[0].sampleEnd = kEnd;
		c.slot[0].sampleSpeed = speed;
		c.slot[0].sampleReverse = reverse;
		fmx::Voice v = makeVoice(c);
		(void)render(v, 256);
		REQUIRE(frames.size() == 4u * 256u);
		// BY VALUE: a quarter frame per inner sample from Start forward, or from End - 1 back.
		const double first = forward ? kStart + 0.25 : (kEnd - 1.0) - 0.25;
		const double last = forward ? kStart + 0.25 * 1024.0 : (kEnd - 1.0) - 0.25 * 1024.0;
		CHECK(std::fabs(frames.front() - first) < 1.0e-6);
		CHECK(std::fabs(frames.back() - last) < 1.0e-5);
	}
	// SPEED 0: the travel and the frame stay where they are.
	fmx::Controls c = allOffSlots();
	asSample(c.slot[0], file, 22);
	c.slot[0].sampleStart = kStart;
	fmx::Voice v = makeVoice(c);
	(void)render(v, 128);
	const double travel = v.samplePosForTest(0);
	const double frame = v.sampleHeadForTest(0).frame;
	c.slot[0].sampleSpeed = 0.0;
	v.setControls(c);
	(void)render(v, 1024 + 128); // past the ramp
	const double held = v.samplePosForTest(0);
	(void)render(v, 512);
	CHECK(v.samplePosForTest(0) == held);
	CHECK(v.sampleHeadForTest(0).frame == doctest::Approx(frame + (held - travel)));
	CHECK(v.sampleBiasForTest(0) == 0); // a speed's size alone never rebases
}

namespace {
/// THE LARGEST MAGNITUDE OF `x` from `from` on.
float peakFrom(const std::vector<float>& x, size_t from) {
	float p = 0.0f;
	for (size_t i = from; i < x.size(); ++i) {
		p = std::max(p, std::fabs(x[i]));
	}
	return p;
}
} // namespace

TEST_CASE("sample voice: a read held still (Speed 0) at the release fades out over Fade Out in host time, then is exactly silent and holds no voice, One-shot or Gated; the choice is latched at the release") {
	const ClosedFormFile file { kRate / kA4 * 3.3, 4.0 * kRate };
	for (const fmx::SamplePlay play : { fmx::SamplePlay::OneShot, fmx::SamplePlay::Gated }) {
		for (const bool speedBack : { false, true }) {
			CAPTURE(static_cast<int>(play));
			CAPTURE(speedBack);
			fmx::Controls c = allOffSlots();
			asSample(c.slot[0], file, 30);
			c.slot[0].sampleStart = 1234.0; // a frame where the file is far from zero: the held read is a steady level
			c.slot[0].sampleSpeed = 0.0;
			c.slot[0].samplePlay = play;
			fmx::Voice v = makeVoice(c);
			const std::vector<float> held = render(v, 1024);
			const float level = std::fabs(held.back());
			REQUIRE(level > 0.1f);
			CHECK(v.sampleHolding() == (play == fmx::SamplePlay::OneShot)); // held while the key is down, as before
			v.release();
			if (speedBack) {
				c.slot[0].sampleSpeed = 1.0; // moved off 0 during the fade: latched, so the note still ends on the same schedule
				v.setControls(c);
			}
			// THE FADE, IN HOST TIME: 2 ms of the file (96 frames) at the host's 48 kHz is 96 host samples. Half way through it the level is about half (the decimators' delay a few samples).
			const std::vector<float> fade = render(v, 96 + 32);
			CHECK(std::fabs(fade[48]) < 0.75f * level);
			CHECK(std::fabs(fade[48]) > 0.25f * level);
			CHECK(peakFrom(fade, 104) < 0.05f * level); // faded out
			// THEN OUT OF THE MIX: exact zero once the tail has rung out, and no voice held.
			const std::vector<float> after = render(v, fmx::kSilentTail + 64);
			for (size_t i = static_cast<size_t>(fmx::kSilentTail) + 32; i < after.size(); ++i) {
				REQUIRE(after[i] == 0.0f);
			}
			CHECK_FALSE(v.sampleHolding());
			CHECK(v.sampleQuiet());
		}
	}
	// SPEED 0 BEFORE A RELEASE, WITH A LOOP, ONE-SHOT: held while the key is down, unchanged.
	fmx::Controls c = allOffSlots();
	asSample(c.slot[0], file, 31);
	c.slot[0].sampleStart = 1234.0;
	c.slot[0].sampleSpeed = 0.0;
	c.slot[0].sampleLoopMode = fmx::SampleLoop::Forward;
	c.slot[0].samplePlay = fmx::SamplePlay::OneShot;
	fmx::Voice v = makeVoice(c);
	const std::vector<float> out = render(v, 8192);
	CHECK(std::fabs(out.back()) > 0.1f);
	CHECK(v.sampleHolding());
	CHECK_FALSE(v.sampleQuiet());
}

TEST_CASE("sample voice: a sample cleared under a sounding note: the step it makes against the note's own, exact zero once the tail has rung out, and a sample loaded again plays in the same note and the next") {
	const ClosedFormFile file { kRate / kA4, 4.0 * kRate };
	fmx::Controls c = allOffSlots();
	asSample(c.slot[0], file, 40);
	c.slot[0].sampleLoopMode = fmx::SampleLoop::Forward;
	c.slot[0].samplePlay = fmx::SamplePlay::OneShot;
	fmx::Voice v = makeVoice(c);
	const std::vector<float> before = render(v, 1024);
	float noteStep = 0.0f;
	for (size_t i = 513; i < before.size(); ++i) {
		noteStep = std::max(noteStep, std::fabs(before[i] - before[i - 1]));
	}
	// THE CLEAR (the view gone, as an adopted empty sample leaves it).
	fmx::Controls cleared = c;
	cleared.slot[0].sample = fmx::SampleView {};
	v.setControls(cleared);
	const std::vector<float> clearBlock = render(v, 32);
	float clearStep = std::fabs(clearBlock[0] - before.back());
	for (size_t i = 1; i < clearBlock.size(); ++i) {
		clearStep = std::max(clearStep, std::fabs(clearBlock[i] - clearBlock[i - 1]));
	}
	MESSAGE("note's largest step " << noteStep << ", largest step in the block of the clear " << clearStep << ", ratio " << clearStep / noteStep);
	// (b) THEN EXACT ZERO once the tail has rung out, and nothing held.
	const std::vector<float> after = render(v, fmx::kSilentTail + 64);
	for (size_t i = static_cast<size_t>(fmx::kSilentTail) + 32; i < after.size(); ++i) {
		REQUIRE(after[i] == 0.0f);
	}
	CHECK_FALSE(v.sampleHolding());
	// (c) LOADED AGAIN, IN THE SAME NOTE: it plays; and in a new note.
	v.setControls(c);
	const std::vector<float> again = render(v, 512);
	CHECK(peakFrom(again, 256) > 0.3f);
	v.noteOn(kA4, 7);
	CHECK(peakFrom(render(v, 512), 256) > 0.3f);
}

TEST_CASE("sample voice: a read is held still at the release by its effective advance, under 1/256 frame a host sample: just above it holds and runs off, just below, at 0, through 0 and at a tiny negative speed it fades out as Gated") {
	const ClosedFormFile file { kRate / kA4 * 3.3, 4.0 * kRate };
	// AT A4 ON A ROOT OF A4 THE READ ADVANCES `speed` FRAMES A HOST SAMPLE: the speeds below put it either side of the line.
	const auto released = [&](double speed, double speedAfter) {
		fmx::Controls c = allOffSlots();
		asSample(c.slot[0], file, 50);
		c.slot[0].sampleStart = 1234.0;
		c.slot[0].sampleEnd = 1236.0; // two frames: a read just above the line runs off them in a few hundred host samples
		c.slot[0].sampleSpeed = speed;
		c.slot[0].samplePlay = fmx::SamplePlay::OneShot;
		fmx::Voice v = makeVoice(c);
		(void)render(v, 64);
		v.release();
		if (speedAfter != speed) {
			c.slot[0].sampleSpeed = speedAfter; // the modulation moves on after the key's fall: latched at the fall
			v.setControls(c);
		}
		return v;
	};
	// JUST ABOVE: held past the key (a One-shot), and then it runs off its two frames.
	{
		fmx::Voice v = released(1.5 * fmx::kHaltedAdvance, 1.5 * fmx::kHaltedAdvance);
		(void)render(v, 128); // past a fade's 96 host samples
		CHECK(v.sampleHolding());
		(void)render(v, 2048);
		CHECK(v.sampleDoneForTest(0));
		(void)render(v, fmx::kSilentTail + 64);
		CHECK_FALSE(v.sampleHolding());
	}
	// UNDER THE LINE: Gated (the fade, then out of the mix): no hold once the fade and the tail are past.
	for (const auto& [speed, after] : { std::pair { 0.5 * fmx::kHaltedAdvance, 0.5 * fmx::kHaltedAdvance }, std::pair { 0.0, 0.0 }, std::pair { 1.0e-6, 1.0e-6 }, std::pair { 1.0e-6, 1.0 },
	                                    std::pair { -1.0e-6, -1.0e-6 } }) {
		CAPTURE(speed);
		CAPTURE(after);
		fmx::Voice v = released(speed, after);
		(void)render(v, 128);
		CHECK(v.sampleDoneForTest(0)); // faded out in its 96 host samples
		const std::vector<float> tail = render(v, fmx::kSilentTail + 64);
		CHECK(peakFrom(tail, static_cast<size_t>(fmx::kSilentTail) + 32) == 0.0f); // exact zero (a CHECK, so every speed here is reported)
		CHECK_FALSE(v.sampleHolding());
	}
}

TEST_CASE("sample play style: Keyed follows the note, Fixed ignores it and keeps Ratio, Coarse and Fine, Raw plays the file at its own speed whatever the pitch cells say, and every style starts the note at the play point") {
	namespace fsrc = feathers::fx::fmsource;
	const ClosedFormFile file { kRate / kA4, 4.0 * kRate };
	// THE FRAMES A HOST SAMPLE MOVES THE READ, from a row's settings and a note: `n` samples rendered, the head's distance from Start over `n`.
	const auto speed = [&](int style, double noteHz, int coarse, float fine, float keyFollow, int ratioNum = 1, int ratioDen = 1, double fileRate = kRate) {
		fsrc::Settings st;
		st.kind = static_cast<int>(fsrc::Kind::Sample);
		st.sampleRoot = 69;
		st.samplePlayStyle = style;
		st.sampleKeyFollow = keyFollow;
		st.coarse = coarse;
		st.fine = fine;
		st.ratioNum = ratioNum;
		st.ratioDen = ratioDen;
		fmx::Controls c = allOffSlots();
		fmx::SlotControls sc = fsrc::slotControlsOf(st);
		asSample(sc, file, 10);
		sc.sample.rate = fileRate;
		sc.sampleStart = 1000.0;
		c.slot[0] = sc;
		fmx::Voice v = makeVoice(c, noteHz);
		(void)render(v, 64);
		CHECK(v.sampleStartForTest(0) == 1000.0); // EVERY NOTE STARTS AT THE PLAY POINT, whatever the style says of the pitch
		return (v.sampleHeadForTest(0).frame - 1000.0) / 64.0;
	};
	const double octaveUp = 2.0 * kA4;
	constexpr int kKeyed = 0, kFixed = 1, kRaw = 2;
	// KEYED: the file at the note's pitch, by as much as Key Follow says.
	CHECK(speed(kKeyed, kA4, 0, 0.0f, 1.0f) == doctest::Approx(1.0).epsilon(1e-4));
	CHECK(speed(kKeyed, octaveUp, 0, 0.0f, 1.0f) == doctest::Approx(2.0).epsilon(1e-4));
	CHECK(speed(kKeyed, octaveUp, 0, 0.0f, 0.5f) == doctest::Approx(std::sqrt(2.0)).epsilon(1e-4));
	// FIXED: the note is ignored (and Key Follow with it), the pitch cells still move it.
	CHECK(speed(kFixed, octaveUp, 0, 0.0f, 1.0f) == doctest::Approx(1.0).epsilon(1e-4));
	CHECK(speed(kFixed, 0.5 * kA4, 0, 0.0f, 0.3f) == doctest::Approx(1.0).epsilon(1e-4));
	CHECK(speed(kFixed, octaveUp, 12, 0.0f, 1.0f) == doctest::Approx(2.0).epsilon(1e-4));              // Coarse an octave up
	CHECK(speed(kFixed, kA4, 0, 50.0f, 1.0f) == doctest::Approx(std::exp2(0.5 / 12.0)).epsilon(1e-4)); // Fine, in cents
	CHECK(speed(kFixed, kA4, 0, 0.0f, 1.0f, 3, 2) == doctest::Approx(1.5).epsilon(1e-4));              // the harmonic ratio
	// RAW: no pitch at all.
	CHECK(speed(kRaw, octaveUp, 12, 50.0f, 1.0f) == doctest::Approx(1.0).epsilon(1e-4));
	CHECK(speed(kRaw, 0.5 * kA4, -7, -30.0f, 0.2f, 3, 2) == doctest::Approx(1.0).epsilon(1e-4));
	// FIXED READS THE SAME AT TWO NOTES and tracks a Coarse change by 2^(c/12), for any c.
	for (const int c : { -12, -5, 7, 19 }) {
		CAPTURE(c);
		const double at = speed(kFixed, kA4, c, 0.0f, 1.0f);
		CHECK(at == doctest::Approx(std::exp2(static_cast<double>(c) / 12.0)).epsilon(1e-4));
		CHECK(speed(kFixed, 3.0 * kA4, c, 0.0f, 1.0f) == doctest::Approx(at).epsilon(1e-6));
	}
	// RAW AT A NOTE THAT IS NOT THE ROOT IS THE FILE'S OWN RATE: frames of the file per host sample are the file's rate over the host's (Speed, as set, is the read's and stays at 1 here).
	for (const double fileRate : { 44100.0, 96000.0 }) {
		CAPTURE(fileRate);
		CHECK(speed(kRaw, 1.7 * kA4, 5, 20.0f, 0.4f, 1, 1, fileRate) == doctest::Approx(fileRate / kRate).epsilon(1e-4));
	}
}
