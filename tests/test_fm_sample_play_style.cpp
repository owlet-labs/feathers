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
// A STACK NEVER REACHES A SAMPLE SLOT (one part, no detune), so its pin here is that a stack in the row changes nothing in any style.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "dsp/fm_voice.h"
#include "fx/fmsource/fm_source_slot.h"

#include <algorithm>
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

TEST_CASE("sample play style: a stack in the row changes no style's travel (a Sample slot plays one part with no detune)") {
	// FINDING, not a choice: a stack's detune does not reach a Sample slot in ANY style today. If a ruling wants detune in Fixed, this case is the one that goes red when it is done.
	for (const int style : { kKeyed, kFixed, kRaw }) {
		CAPTURE(style);
		Row plain = busyCells(style);
		Row stacked = plain;
		stacked.stackCount = 3;
		stacked.stackDetune = 30.0f;
		fmx::Voice a = makeVoice(controlsOf(plain), kA4);
		fmx::Voice b = makeVoice(controlsOf(stacked), kA4);
		CHECK(std::fabs(travelOf(a) - travelOf(b)) * kBlock < kTol);
	}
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
