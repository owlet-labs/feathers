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

// THE SAMPLE'S PLAY STYLES (Keyed | Fixed | Raw) against an oracle of my own: how far the read head travels per host sample, read from the voice's head seam (`sampleHeadForTest`)
// and compared with a number written down from the rule, never taken from the voice:
//   KEYED  travel = |speed| * (fileRate / hostRate) * (noteHz / rootHz)^keyFollow * cells
//   FIXED  travel = |speed| * (fileRate / hostRate) * cells                       (the note is ignored; Ratio, Octave, Semitones, Coarse and Fine still move it)
//   RAW    travel = |speed| * (fileRate / hostRate)                               (no note, no cells; the speed and Reverse are the read's own and still apply)
// where cells = ratio * 2^((12 oct + semi + coarse + fine / 100) / 12). The rows go through `slotControlsOf`, the road a card's controls take to the voice.
// A STACKED SAMPLE reads the file once a part: each part from the play point, at the style's speed times its place in the fan (2^(fan x cents / 1200), fan = p/(n-1) - 1/2); Raw plays one part, whatever stack is stored.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "dsp/fm_voice.h"
#include "fx/fmsource/fm_source_slot.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace {

using namespace feathers;
namespace fsrc = feathers::fx::fmsource;

constexpr double kHostRate = 44100.0;
constexpr double kFileRate = 48000.0;
constexpr double kA4 = 440.0;
constexpr int kRoot = 69;
constexpr int kKeyed = 0, kFixed = 1, kRaw = 2;
constexpr int kBlock = 4096;
/// Over 4096 host samples at about 2.3 frames each: the fixed-point step and the float ratio leave well under half a frame.
constexpr double kTol = 0.5;

struct RampFile {
	double frames = 0.0;
	static float read(const void* data, int, double frame, double) noexcept {
		const auto* f = static_cast<const RampFile*>(data);
		return (frame >= 0.0 && frame < f->frames) ? static_cast<float>(frame / f->frames) : 0.0f;
	}
};

const RampFile kFile { 4.0 * kFileRate }; // 192000 frames: the longest run below is 10 000 host samples at under 4 frames

/// THE ROW the card would hold for a Sample slot in a style, with the cells the pins vary.
struct Row {
	int style = kKeyed;
	float keyFollow = 1.0f;
	int coarse = 0;
	float fine = 0.0f;
	int octave = 0;
	int semi = 0;
	int ratioNum = 1, ratioDen = 1;
	int stackCount = 1;
	float stackDetune = 0.0f;
	float stackSpread = 0.0f;
	double speed = 1.0;
	bool reverse = false;
};

fmx::Controls controlsOf(const Row& r) {
	fsrc::Settings st;
	st.kind = static_cast<int>(fsrc::Kind::Sample);
	st.sampleRoot = kRoot;
	st.samplePlayStyle = r.style;
	st.sampleKeyFollow = r.keyFollow;
	st.coarse = r.coarse;
	st.fine = r.fine;
	st.pitchOct = r.octave;
	st.pitchSemi = r.semi;
	st.ratioNum = r.ratioNum;
	st.ratioDen = r.ratioDen;
	st.stackCount = r.stackCount;
	st.stackDetune = r.stackDetune;
	st.stackSpread = r.stackSpread;
	st.sampleSpeed = static_cast<float>(r.speed);
	st.sampleReverse = r.reverse;
	fmx::Controls c;
	for (fmx::SlotControls& s : c.slot) {
		s.kind = fmx::Kind::Off;
		s.level = 0.0f;
	}
	fmx::SlotControls s = fsrc::slotControlsOf(st);
	s.sample.data = &kFile;
	s.sample.read = &RampFile::read;
	s.sample.frames = kFile.frames;
	s.sample.rate = kFileRate;
	s.sample.channels = 1;
	s.sampleSerial = 21;
	s.level = 1.0f;
	s.sampleStart = 1000.0;
	s.sampleEnd = kFile.frames;
	c.slot[0] = s;
	return c;
}

fmx::Voice makeVoice(const fmx::Controls& c, double hz) {
	fmx::Voice v;
	v.setSampleRate(kHostRate);
	v.setControls(c);
	v.noteOn(hz, 5);
	return v;
}

void render(fmx::Voice& v, int host) {
	std::vector<float> out(32);
	for (int at = 0; at < host; at += 32) {
		v.renderMono(out.data(), std::min(32, host - at));
	}
}

/// THE FRAMES PER HOST SAMPLE the head travels (signed: a reverse read is negative), over `kBlock` host samples after a warm-up block.
double travelOf(fmx::Voice& v) {
	render(v, 64);
	const double a = v.sampleHeadForTest(0).frame;
	render(v, kBlock);
	return (v.sampleHeadForTest(0).frame - a) / kBlock;
}

/// THE CELLS' PRODUCT, restated from the controls' meaning (semitones and cents, a ratio of whole numbers).
double cellsOf(const Row& r) {
	return (static_cast<double>(r.ratioNum) / r.ratioDen) * std::exp2((12.0 * r.octave + r.semi + r.coarse + r.fine / 100.0) / 12.0);
}

double fileOverHost() { return kFileRate / kHostRate; }

Row busyCells(int style) {
	Row r;
	r.style = style;
	r.ratioNum = 3;
	r.ratioDen = 2;
	r.coarse = 7;
	r.fine = 20.0f;
	return r;
}

} // namespace

TEST_CASE("sample play style: Keyed moves the head by the note, Key Follow and the cells, at the file's rate over the host's") {
	for (const double ratioToRoot : { 0.5, 1.0, 2.0 }) {
		for (const float kf : { 1.0f, 0.5f, 0.0f }) {
			CAPTURE(ratioToRoot);
			CAPTURE(kf);
			Row r = busyCells(kKeyed);
			r.keyFollow = kf;
			fmx::Voice v = makeVoice(controlsOf(r), kA4 * ratioToRoot);
			// THE CELLS PITCH THE FILE WHATEVER KEY FOLLOW SAYS, and Key Follow scales the NOTE's distance from the root only (the read scale is made of the note, not the cells)
			const double expected = fileOverHost() * cellsOf(r) * std::pow(ratioToRoot, kf);
			CHECK(std::fabs(travelOf(v) - expected) * kBlock < kTol);
		}
	}
}

TEST_CASE("sample play style: Fixed travels the same at half, equal and double the root, and by the cells alone") {
	// THE EXPECTED TRAVEL, by my own restatement: |speed| * fileRate / hostRate * cells. Ratio 3/2, Coarse +7, Fine +20 cents.
	const Row r = busyCells(kFixed);
	const double expected = fileOverHost() * cellsOf(r);
	for (const double ratioToRoot : { 0.5, 1.0, 2.0 }) {
		CAPTURE(ratioToRoot);
		fmx::Voice v = makeVoice(controlsOf(r), kA4 * ratioToRoot);
		CHECK(std::fabs(travelOf(v) - expected) * kBlock < kTol);
	}
	// KEY FOLLOW IS NOT READ in Fixed (the card greys it): any value gives the same travel
	for (const float kf : { 0.0f, 0.3f, 1.0f }) {
		Row k = r;
		k.keyFollow = kf;
		fmx::Voice v = makeVoice(controlsOf(k), kA4 * 2.0);
		CHECK(std::fabs(travelOf(v) - expected) * kBlock < kTol);
	}
	// EACH CELL MOVES IT, alone: Octave, Semitones, Coarse, Fine and the ratio each change the travel from the cell-free one, and by their own factor
	const double plain = fileOverHost();
	Row cells[5];
	cells[0].octave = 1;      // x2
	cells[1].semi = -5;       // x2^(-5/12)
	cells[2].coarse = 7;
	cells[3].fine = 20.0f;
	cells[4].ratioNum = 3;
	cells[4].ratioDen = 2;
	for (Row& c : cells) {
		c.style = kFixed;
		fmx::Voice v = makeVoice(controlsOf(c), kA4 * 0.5);
		const double got = travelOf(v);
		CHECK(std::fabs(got - plain * cellsOf(c)) * kBlock < kTol);
		CHECK(std::fabs(got - plain) > 1e-3); // not vacuous: the cell did something
	}
}

TEST_CASE("sample play style: Raw travels at the file's own speed whatever the note and the cells are, and the speed and Reverse still apply") {
	for (const double ratioToRoot : { 0.5, 1.0, 2.0 }) {
		CAPTURE(ratioToRoot);
		fmx::Voice v = makeVoice(controlsOf(busyCells(kRaw)), kA4 * ratioToRoot);
		CHECK(std::fabs(travelOf(v) - fileOverHost()) * kBlock < kTol);
	}
	{
		Row r = busyCells(kRaw);
		r.octave = 2;
		r.semi = 11;
		fmx::Voice v = makeVoice(controlsOf(r), kA4 * 2.0);
		CHECK(std::fabs(travelOf(v) - fileOverHost()) * kBlock < kTol); // Octave and Semitones are cells too
	}
	{
		Row r = busyCells(kRaw);
		r.speed = 0.5;
		fmx::Voice v = makeVoice(controlsOf(r), kA4);
		CHECK(std::fabs(travelOf(v) - 0.5 * fileOverHost()) * kBlock < kTol);
	}
	{
		Row r = busyCells(kRaw);
		r.reverse = true;
		r.speed = 1.0;
		fmx::Voice v = makeVoice(controlsOf(r), kA4);
		render(v, 64);
		CHECK(v.sampleHeadForTest(0).direction == -1);
	}
}

/// WHERE PART `p` OF `n` STANDS IN THE FAN, restated from the rule (the lowest part half the width below the note, the highest half above, evenly spaced; one part on the note).
double fanOf(int p, int n) { return n <= 1 ? 0.0 : static_cast<double>(p) / (n - 1) - 0.5; }

/// A STACKED ROW: `n` parts, `cents` wide.
Row stackedRow(int style, int n, float cents) {
	Row r = busyCells(style);
	r.keyFollow = 0.7f;
	r.stackCount = n;
	r.stackDetune = cents;
	return r;
}

/// THE FRAMES PER HOST SAMPLE PART `p` travels over `kBlock` host samples after a warm-up block, from the per-part head seam.
double partTravelOf(fmx::Voice& v, int p) {
	render(v, 64);
	const double a = v.samplePartHeadForTest(0, p).frame;
	render(v, kBlock);
	return (v.samplePartHeadForTest(0, p).frame - a) / kBlock;
}

TEST_CASE("sample play style: in Keyed and Fixed each part of a stack reads the file at the style's speed times 2^(fan x cents / 1200), for 1, 2 and 8 parts") {
	constexpr float kCents = 40.0f;
	constexpr double kNote = 1.5 * kA4;
	for (const int style : { kKeyed, kFixed }) {
		for (const int n : { 1, 2, 8 }) {
			const Row r = stackedRow(style, n, kCents);
			// THE STYLE'S SPEED, restated: the cells and the file's rate; Keyed adds the note's distance from the root to the Key Follow power.
			const double base = fileOverHost() * cellsOf(r) * (style == kKeyed ? std::pow(kNote / kA4, static_cast<double>(r.keyFollow)) : 1.0);
			fmx::Voice v = makeVoice(controlsOf(r), kNote);
			REQUIRE(v.partsForTest(0) == n);
			render(v, 64);
			std::vector<double> before(static_cast<size_t>(n));
			for (int p = 0; p < n; ++p) {
				before[static_cast<size_t>(p)] = v.samplePartHeadForTest(0, p).frame;
			}
			render(v, kBlock);
			for (int p = 0; p < n; ++p) {
				CAPTURE(style);
				CAPTURE(n);
				CAPTURE(p);
				const double got = (v.samplePartHeadForTest(0, p).frame - before[static_cast<size_t>(p)]) / kBlock;
				const double expected = base * std::exp2(fanOf(p, n) * kCents / 1200.0);
				CHECK(std::fabs(got - expected) * kBlock < kTol);
			}
			if (n > 1) {
				// NOT VACUOUS: the top part is faster than the bottom by the whole fan's width.
				const double lo = v.samplePartHeadForTest(0, 0).frame, hi = v.samplePartHeadForTest(0, n - 1).frame;
				CHECK(hi > lo);
			}
			// PART 0 IS THE SLOT'S OWN SEAM.
			CHECK(v.sampleHeadForTest(0).frame == v.samplePartHeadForTest(0, 0).frame);
		}
	}
}

TEST_CASE("sample play style: Raw plays one part at any stored stack, sample for sample as a stack of one does, and it reads the file at its own rate") {
	for (const int n : { 2, 4, 8 }) {
		CAPTURE(n);
		const Row one = stackedRow(kRaw, 1, 0.0f);
		Row many = stackedRow(kRaw, n, 40.0f);
		many.stackSpread = 0.8f;
		fmx::Voice a = makeVoice(controlsOf(one), 1.3 * kA4);
		fmx::Voice b = makeVoice(controlsOf(many), 1.3 * kA4);
		CHECK(b.partsForTest(0) == 1);
		std::vector<float> oa(4096), ob(4096);
		for (size_t at = 0; at < oa.size(); at += 32) {
			a.renderMono(oa.data() + at, 32);
			b.renderMono(ob.data() + at, 32);
		}
		CHECK(oa == ob); // the same level and the same samples
		CHECK(*std::max_element(oa.begin(), oa.end()) > 0.01f); // not vacuous: it sounds
		CHECK(std::fabs(partTravelOf(b, 0) - fileOverHost()) * kBlock < kTol);
	}
}

TEST_CASE("sample play style: a stack of one part is the lone read: the detune beside it changes nothing, bit for bit, and its head is the slot's") {
	for (const int style : { kKeyed, kFixed, kRaw }) {
		CAPTURE(style);
		Row lone = busyCells(style);
		lone.stackDetune = 0.0f;
		Row one = lone;
		one.stackCount = 1;
		one.stackDetune = 40.0f; // a fan of one part has no width
		fmx::Voice a = makeVoice(controlsOf(lone), kA4);
		fmx::Voice b = makeVoice(controlsOf(one), kA4);
		std::vector<float> oa(2048), ob(2048);
		for (size_t at = 0; at < oa.size(); at += 32) {
			a.renderMono(oa.data() + at, 32);
			b.renderMono(ob.data() + at, 32);
		}
		CHECK(oa == ob);
		CHECK(a.sampleHeadForTest(0).frame == b.samplePartHeadForTest(0, 0).frame);
		CHECK(b.partsForTest(0) == 1);
	}
}

TEST_CASE("sample play style: every part of a stack starts at the play point, in each style, and a new note puts them all back there") {
	for (const int style : { kKeyed, kFixed, kRaw }) {
		CAPTURE(style);
		const Row r = stackedRow(style, 5, 40.0f);
		fmx::Voice v = makeVoice(controlsOf(r), kA4);
		// EACH PART'S OWN SPEED, restated (the note is the root, so Key Follow reads 1): the cells and the file's rate, and its place in the fan; Raw is one part at the file's rate.
		const auto speedOf = [&](int p) { return style == kRaw ? fileOverHost() : fileOverHost() * cellsOf(r) * std::exp2(fanOf(p, 5) * 40.0 / 1200.0); };
		render(v, 64);
		REQUIRE(v.partsForTest(0) == (style == kRaw ? 1 : 5)); // Raw plays one part
		for (int p = 0; p < v.partsForTest(0); ++p) {
			CAPTURE(p);
			// 64 host samples from the play point: at most that part's speed times 64, and not less than it by more than the fixed-point step.
			const double at = v.samplePartHeadForTest(0, p).frame - 1000.0;
			CHECK(at > 0.0);
			CHECK(at <= 64.0 * speedOf(p) + 0.5);
			CHECK(at >= 64.0 * speedOf(p) - 0.5);
		}
		render(v, 5000);
		v.noteOn(kA4, 9); // a retrigger: every part from the play point again
		render(v, 64);
		for (int p = 0; p < v.partsForTest(0); ++p) {
			CAPTURE(p);
			const double at = v.samplePartHeadForTest(0, p).frame - 1000.0;
			CHECK(at > 0.0);
			CHECK(at <= 64.0 * speedOf(p) + 0.5);
			CHECK(at >= 64.0 * speedOf(p) - 0.5);
		}
	}
}

TEST_CASE("sample play style: turning the loop off under a sounding note with a stack of 4 rebases every part's travel, so no part's head jumps") {
	for (const int style : { kKeyed, kFixed }) {
		CAPTURE(style);
		const Row r = stackedRow(style, 4, 40.0f);
		fmx::Controls looped = controlsOf(r);
		looped.slot[0].sampleLoopMode = fmx::SampleLoop::Forward;
		looped.slot[0].sampleLoopEnd = 0.005; // a loop about 950 frames long from Start: each part has wrapped a different number of times
		fmx::Voice v = makeVoice(looped, kA4);
		render(v, 2000);
		REQUIRE(v.partsForTest(0) == 4);
		std::array<double, 4> before {};
		for (int p = 0; p < 4; ++p) {
			before[static_cast<size_t>(p)] = v.samplePartHeadForTest(0, p).frame;
			CHECK(v.samplePartHeadForTest(0, p).frame < 1000.0 + 960.0); // inside the loop
		}
		fmx::Controls free = looped;
		free.slot[0].sampleLoopMode = fmx::SampleLoop::Off; // the geometry changes: the head must stay where it is
		v.setControls(free);
		render(v, 4);
		for (int p = 0; p < 4; ++p) {
			CAPTURE(p);
			const double moved = v.samplePartHeadForTest(0, p).frame - before[static_cast<size_t>(p)];
			CHECK(moved > 0.0);
			CHECK(moved < 4.0 * 3.5 * 1.1); // four host samples at the part's speed (about 2.5 frames, 2.7 for the top of the fan), not a jump of a loop's worth
		}
	}
}

TEST_CASE("sample play style: a stacked one-shot has run off only when every part has, and each part's release latch is its own travel") {
	Row r = stackedRow(kKeyed, 2, 50.0f);
	r.keyFollow = 1.0f;
	fmx::Controls c = controlsOf(r);
	c.slot[0].samplePlay = fmx::SamplePlay::OneShot;
	c.slot[0].sampleEnd = 1000.0 + 9600.0;
	fmx::Voice v = makeVoice(c, kA4);
	// THE FAN'S TWO PARTS: the cells' speed times 2^(-25/1200) and 2^(+25/1200): the end is 9600 frames on, so the fast one runs off first.
	const double base = fileOverHost() * cellsOf(r);
	const double slow = base * std::exp2(-25.0 / 1200.0), fast = base * std::exp2(25.0 / 1200.0);
	const int fastHost = static_cast<int>(9600.0 / fast), slowHost = static_cast<int>(9600.0 / slow);
	REQUIRE(fastHost + 100 < slowHost);
	render(v, fastHost + 50);
	CHECK_FALSE(v.sampleDoneForTest(0)); // the fast part has run off; the slow one is still reading
	render(v, slowHost + 50 - (fastHost + 50));
	CHECK(v.sampleDoneForTest(0));
	// THE RELEASE LATCH, per part, in a fresh note: the travel each part had at the key.
	fmx::Voice w = makeVoice(c, kA4);
	render(w, 2000);
	w.release();
	const double lo = w.sampleReleasedAtForTest(0, 0), hi = w.sampleReleasedAtForTest(0, 1);
	CHECK(lo > 0.0);
	CHECK(hi / lo == doctest::Approx(std::exp2(50.0 / 1200.0)).epsilon(1e-3)); // the ratio of their speeds
}

TEST_CASE("sample play style: legato changes the note and Fixed and Raw do not move; Keyed does") {
	for (const int style : { kKeyed, kFixed, kRaw }) {
		CAPTURE(style);
		const Row r = busyCells(style);
		fmx::Voice v = makeVoice(controlsOf(r), kA4);
		const double before = travelOf(v);
		v.setFrequency(kA4 * 2.0); // LEGATO: no latch
		const double after = travelOf(v);
		if (style == kKeyed) {
			CHECK(std::fabs(after - 2.0 * before) * kBlock < kTol);
		}
		else {
			CHECK(std::fabs(after - before) * kBlock < kTol);
		}
		CHECK(v.sampleStartForTest(0) == 1000.0);
	}
}

TEST_CASE("sample play style: switching style on a sounding note keeps the head and settles on the new travel") {
	// Keyed -> Raw -> Fixed -> Keyed on one note: the head moves on from where it was (it never jumps), and each style's own travel is reached after the ramp.
	Row r = busyCells(kKeyed);
	fmx::Voice v = makeVoice(controlsOf(r), kA4 * 2.0);
	render(v, 256);
	double head = v.sampleHeadForTest(0).frame;
	for (const int next : { kRaw, kFixed, kKeyed }) {
		CAPTURE(next);
		r.style = next;
		v.setControls(controlsOf(r));
		render(v, 2048); // the ramp (a few hundred host samples) is over
		const double settledAt = v.sampleHeadForTest(0).frame;
		CHECK(settledAt > head); // forward, no jump back to Start
		// the travel on the other side of the ramp is the style's
		const double expected = next == kRaw ? fileOverHost() : next == kFixed ? fileOverHost() * cellsOf(r) : fileOverHost() * 2.0 * cellsOf(r);
		CHECK(std::fabs(travelOf(v) - expected) * kBlock < kTol);
		head = v.sampleHeadForTest(0).frame;
	}
}

TEST_CASE("sample play style: every note starts at the play point, in every style, and a second note re-latches it and clears the release") {
	for (const int style : { kKeyed, kFixed, kRaw }) {
		CAPTURE(style);
		Row r = busyCells(style);
		fmx::Controls c = controlsOf(r);
		c.slot[0].samplePlay = fmx::SamplePlay::OneShot;
		fmx::Voice v = makeVoice(c, kA4);
		render(v, 128);
		CHECK(v.sampleStartForTest(0) == 1000.0);
		c.slot[0].sampleStart = 5000.0;
		v.setControls(c);
		render(v, 64);
		CHECK(v.sampleStartForTest(0) == 1000.0); // Start moved mid-note: no re-latch
		v.release();
		render(v, 32);
		CHECK(v.sampleReleasedForTest(0));
		v.noteOn(kA4 * 0.5, 6); // a second note: the new Start (latched at its first block), a travel from nothing, no release
		render(v, 96);
		CHECK(v.sampleStartForTest(0) == 5000.0);
		CHECK_FALSE(v.sampleReleasedForTest(0));
		const double expected = style == kKeyed ? fileOverHost() * 0.5 * cellsOf(r) : style == kFixed ? fileOverHost() * cellsOf(r) : fileOverHost();
		CHECK(std::fabs((v.sampleHeadForTest(0).frame - 5000.0) / 96.0 - expected) < 0.05); // 96 samples: the first read's quarter step is a few thousandths of a frame
	}
}
