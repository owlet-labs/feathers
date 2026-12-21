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

// THE FM VOICE'S SAMPLE, CHANGED UNDER A SOUNDING NOTE (src/dsp/fm_voice.*): what the listener hears is the head's frame, so every case here
// states where the head must be after a control moved (a loop point, the direction, the speed, the key) and reads it from the voice
// (`sampleHeadForTest`). The expected frame is written down from the rule (the head does not move when the region around it does; it then
// travels |speed| frames per host sample, toward the region's end or back toward its start), never from what the voice returns.
// A host sample is one frame of travel at speed 1, a file at the host rate, a note at the slot's root.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "dsp/fm_voice.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace {

using namespace feathers;

constexpr double kRate = 48000.0;
constexpr double kA4 = 440.0;
constexpr float kA4Key = 69.0f;
/// The head is read after whole blocks; the rule's frame is reached to within the fixed-point unit and the first read's quarter step.
constexpr double kTol = 0.5;

/// A FILE OF RAMP: its value is the frame it is read at, so a read's frame is its own witness (the voice never looks at it here: the head is).
struct RampFile {
	double frames = 0.0;
	static float read(const void* data, int, double frame, double) noexcept {
		const auto* f = static_cast<const RampFile*>(data);
		return (frame >= 0.0 && frame < f->frames) ? static_cast<float>(frame / f->frames) : 0.0f;
	}
};

const RampFile kFile { 8.0 * kRate };

fmx::Controls sampleSlot() {
	fmx::Controls c;
	for (fmx::SlotControls& s : c.slot) {
		s.kind = fmx::Kind::Off;
		s.level = 0.0f;
	}
	fmx::SlotControls& s = c.slot[0];
	s.kind = fmx::Kind::Sample;
	s.sample.data = &kFile;
	s.sample.read = &RampFile::read;
	s.sample.frames = kFile.frames;
	s.sample.rate = kRate;
	s.sample.channels = 1;
	s.sampleSerial = 11;
	s.sampleRootKey = kA4Key;
	s.level = 1.0f;
	s.sampleStart = 1000.0;
	s.sampleEnd = 3000.0;
	return c;
}

fmx::Voice makeVoice(const fmx::Controls& c, double hz = kA4) {
	fmx::Voice v;
	v.setSampleRate(kRate);
	v.setControls(c);
	v.noteOn(hz, 3);
	return v;
}

/// `host` host samples in blocks of 32 (the last cut short).
void render(fmx::Voice& v, int host) {
	std::vector<float> out(32);
	for (int at = 0; at < host; at += 32) {
		v.renderMono(out.data(), std::min(32, host - at));
	}
}

} // namespace

TEST_CASE("sample voice, continuity: a loop's end moved after twenty loops leaves the head where it was, and wraps it to the loop's start only when the new end is behind it") {
	for (const bool behind : { false, true }) {
		CAPTURE(behind);
		fmx::Controls c = sampleSlot();
		c.slot[0].sampleLoopMode = fmx::SampleLoop::Forward;
		c.slot[0].sampleLoopStart = 0.1; // THE LOOP POINTS ARE SHARES of the latched Start .. the live End (1000 .. 3000 here): 1200 and 1300
		c.slot[0].sampleLoopEnd = 0.15;  // a loop of 100 frames
		fmx::Voice v = makeVoice(c);
		render(v, 2048); // twenty loops and a bit
		const double f0 = v.sampleHeadForTest(0).frame;
		REQUIRE(f0 >= 1200.0);
		REQUIRE(f0 < 1300.0);
		const double newEnd = behind ? f0 - 10.0 : f0 + 40.0;
		REQUIRE(newEnd > 1200.0);
		c.slot[0].sampleLoopEnd = (newEnd - 1000.0) / 2000.0;
		v.setControls(c);
		render(v, 32);
		const double f1 = v.sampleHeadForTest(0).frame;
		if (!behind) {
			// THE HEAD DID NOT MOVE WITH THE LOOP: it goes on from f0, thirty-two frames, and has not wrapped (the end is forty on).
			CHECK(std::fabs(f1 - (f0 + 32.0)) < kTol);
		}
		else {
			// THE HEAD IS PAST THE NEW END: a Forward loop sends it to the loop's start, from where it travels the thirty-two frames (the loop is 38 long: no second wrap).
			CHECK(std::fabs(f1 - (1200.0 + 32.0)) < kTol);
		}
	}
}

TEST_CASE("sample voice, continuity: Reverse flipped mid-note turns the head round on its frame, and flipped back it turns again") {
	fmx::Controls c = sampleSlot();
	fmx::Voice v = makeVoice(c);
	render(v, 512);
	const double f0 = v.sampleHeadForTest(0).frame; // 1512
	CHECK(std::fabs(f0 - 1512.0) < kTol);
	c.slot[0].sampleReverse = true;
	v.setControls(c);
	render(v, 32);
	const fmx::SampleHead back = v.sampleHeadForTest(0);
	CHECK(std::fabs(back.frame - (f0 - 32.0)) < kTol);
	CHECK(back.direction == -1);
	c.slot[0].sampleReverse = false;
	v.setControls(c);
	render(v, 32);
	const fmx::SampleHead fwd = v.sampleHeadForTest(0);
	CHECK(std::fabs(fwd.frame - f0) < kTol); // back where the flip happened: the same thirty-two frames on
	CHECK(fwd.direction == 1);
}

TEST_CASE("sample voice, continuity: the speed through 0 and below keeps the frame, moves |speed| frames a host sample, and turns round at 0") {
	fmx::Controls c = sampleSlot();
	fmx::Voice v = makeVoice(c);
	render(v, 256);
	double at = v.sampleHeadForTest(0).frame;
	CHECK(std::fabs(at - 1256.0) < kTol);
	struct Step { double speed; int dir; };
	// each speed for 64 host samples; the head moves speed * 64 frames, a negative speed backwards, 0 not at all
	for (const Step s : { Step { 1.0, 1 }, Step { 0.5, 1 }, Step { 0.0, 1 }, Step { -1.0, -1 }, Step { -0.5, -1 }, Step { 0.0, -1 }, Step { 1.0, 1 } }) {
		CAPTURE(s.speed);
		c.slot[0].sampleSpeed = s.speed;
		v.setControls(c);
		render(v, 64);
		const fmx::SampleHead h = v.sampleHeadForTest(0);
		at += s.speed * 64.0;
		CHECK(std::fabs(h.frame - at) < kTol);
		CHECK_FALSE(h.finished);
		if (s.speed != 0.0) {
			CHECK(h.direction == s.dir);
		}
	}
}

TEST_CASE("sample voice, continuity: Reverse turns round the direction the speed's sign gives, so Reverse with a negative speed reads forward") {
	fmx::Controls c = sampleSlot();
	c.slot[0].sampleSpeed = -1.0;
	c.slot[0].sampleReverse = true;
	c.slot[0].sampleLoopMode = fmx::SampleLoop::Off;
	fmx::Voice v = makeVoice(c);
	render(v, 64);
	const fmx::SampleHead h = v.sampleHeadForTest(0);
	CHECK(h.direction == 1);
	CHECK(std::fabs(h.frame - (1000.0 + 64.0)) < kTol); // forward from Start
	// and without Reverse the same speed reads from the end (its last frame, End - 1), backwards
	c.slot[0].sampleReverse = false;
	fmx::Voice w = makeVoice(c);
	render(w, 64);
	CHECK(w.sampleHeadForTest(0).direction == -1);
	CHECK(std::fabs(w.sampleHeadForTest(0).frame - ((3000.0 - 1.0) - 64.0)) < kTol); // the mirror: frame = (End - 1) - travel
}

TEST_CASE("sample voice, continuity: Start is latched by a note and by nothing else: a Start moved mid-note and a legato pitch change keep it, a retrigger and a steal take the new one, and a retrigger clears the release") {
	fmx::Controls c = sampleSlot();
	c.slot[0].samplePlay = fmx::SamplePlay::OneShot;
	fmx::Voice v = makeVoice(c);
	render(v, 64);
	CHECK(v.sampleStartForTest(0) == 1000.0);
	c.slot[0].sampleStart = 2000.0;
	v.setControls(c);
	v.setFrequency(kA4 * 2.0); // LEGATO: no latch
	render(v, 64);
	CHECK(v.sampleStartForTest(0) == 1000.0);
	v.release();
	render(v, 32);
	CHECK(v.sampleReleasedForTest(0));
	const double at = v.sampleReleasedAtForTest(0);
	CHECK(at > 0.0);
	v.noteOn(kA4, 4); // RETRIGGER (a steal re-latches the same way): the new Start, a travel from nothing, no release
	render(v, 32);
	CHECK(v.sampleStartForTest(0) == 2000.0);
	CHECK_FALSE(v.sampleReleasedForTest(0));
	CHECK(v.sampleHeadForTest(0).frame < 2100.0); // read from the new Start, not on from the old
}

TEST_CASE("sample voice, continuity: Key Follow 0 reads the file at its own speed whatever the note, 1 follows the note") {
	for (const double hz : { kA4 * 0.5, kA4, kA4 * 2.0 }) {
		CAPTURE(hz);
		fmx::Controls c = sampleSlot();
		c.slot[0].sampleKeyFollow = 0.0f;
		fmx::Voice v = makeVoice(c, hz);
		render(v, 128);
		CHECK(std::fabs(v.sampleHeadForTest(0).frame - (1000.0 + 128.0)) < kTol);
		c.slot[0].sampleKeyFollow = 1.0f;
		fmx::Voice w = makeVoice(c, hz);
		render(w, 128);
		CHECK(std::fabs(w.sampleHeadForTest(0).frame - (1000.0 + 128.0 * hz / kA4)) < kTol);
	}
}
TEST_CASE("sample voice, continuity: a glide (the frequency moved every 64 samples, as the synth's tick hands it) latches no Start, and at Key Follow 0 moves the read not at all, while at Key Follow 1 the read follows the summed ratios") {
	const auto glideHz = [](int tick) { return kA4 * std::exp2((24.0 * (1.0 - std::exp(-tick / 4.0))) / 12.0); }; // two octaves up
	fmx::Controls c = sampleSlot();
	c.slot[0].sampleKeyFollow = 0.0f;
	c.slot[0].sampleEnd = 8000.0;
	fmx::Voice v = makeVoice(c);
	render(v, 64); // Start latched at the note's first rendered sample
	c.slot[0].sampleStart = 2000.0; // moved under the note: a glide must not take it up
	v.setControls(c);
	for (int tick = 1; tick <= 24; ++tick) {
		v.setFrequency(glideHz(tick)); // setFrequency is not a noteOn
		render(v, 64);
	}
	CHECK(v.sampleStartForTest(0) == 1000.0);
	CHECK(std::fabs(v.sampleHeadForTest(0).frame - (1000.0 + 25.0 * 64.0)) < kTol);

	c = sampleSlot();
	c.slot[0].sampleKeyFollow = 1.0f;
	c.slot[0].sampleEnd = 8000.0;
	fmx::Voice w = makeVoice(c);
	render(w, 64);
	double want = 1000.0 + 64.0;
	for (int tick = 1; tick <= 24; ++tick) {
		w.setFrequency(glideHz(tick));
		render(w, 64);
		want += 64.0 * glideHz(tick) / kA4;
	}
	CHECK(w.sampleStartForTest(0) == 1000.0);
	CHECK(std::fabs(w.sampleHeadForTest(0).frame - want) < kTol);
	CHECK(want > 1000.0 + 25.0 * 64.0 * 2.0); // not vacuous: the glide moved this read well past the Key Follow 0 one
}
