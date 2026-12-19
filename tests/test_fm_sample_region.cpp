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

// THE SAMPLE REGION READ (src/dsp/fm_sample_view.h, sampleRegionRead) against an INDEPENDENT ORACLE. The function under test is closed-form (a modulo, a
// triangle); the oracle here WALKS A HEAD: it starts at the read's origin and advances leg by leg, wrapping, turning and switching to the plain run at
// the release, in the coordinate that runs from where the read starts toward where it ends (a reversed read is the same walk mirrored). Where the two
// disagree, one of them is wrong. A handful of figures worked out by hand pin the oracle itself, so it is not just a second copy of an idea.
//
// THE RULES THE ORACLE TAKES (from the header's, with the points that were settled between its writers):
//   - an end at or before the start is the file's end; a start at or past the file's end is an empty region (finished, gain 0);
//   - the loop's two points are clamped into the region; a loop with loopEnd <= loopStart after that is Off;
//   - the crossfade is 0 .. half the loop, and no further than frame 0 behind the loop's start (reversed: than the file's end past its end), none for ping-pong;
//   - the fade in is by TRAVEL (the read's first frames, not again at a wrap); the fade out is by the distance left to the region's edge, and only on the
//     run to the edge: while a loop holds the read there is no fade out;
//   - a release (One-shot) from a loop fades out over no more than the way left from where it was released (min(fadeOut, span - u at the release)), so the gain does not step;
//   - a release (One-shot) plays on from the frame being read, in the region's direction, with no loop and no crossfade, to the edge.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "dsp/fm_sample_view.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace {

using namespace feathers::fmx;

constexpr double kHalfPi = 1.57079632679489661923;

struct Want {
	double frame = 0.0;
	double weight = 1.0;
	double partner = 0.0;
	double partnerWeight = 0.0;
	double gain = 1.0;
	bool finished = false;
};

/// WHERE THE HEAD IS after `t` of travel when a loop holds it, walked leg by leg in the read's own coordinate u (0 at the read's origin, growing
/// toward its end); the loop is [u0, u1].
double headInLoop(double t, SampleLoop loop, double u0, double u1) {
	double left = t;
	if (left < u1) {
		return left; // the first run, origin to the loop's far end
	}
	left -= u1;
	const double len = u1 - u0;
	if (loop == SampleLoop::Forward) {
		while (left >= len) {
			left -= len;
		}
		return u0 + left; // wrapped to the near end
	}
	bool down = true; // ping-pong: back toward the near end first
	for (;;) {
		if (left < len) {
			return down ? u1 - left : u0 + left;
		}
		left -= len;
		down = !down;
	}
}

Want oracle(double travel, const SampleRegion& r, double fileFrames, const SampleGate& gate) {
	Want finishedNothing;
	finishedNothing.finished = true;
	finishedNothing.gain = 0.0;
	const double n = fileFrames;
	if (!(n >= 1.0)) {
		return finishedNothing;
	}
	const double t = std::max(0.0, travel);
	const double s = std::clamp(r.start, 0.0, n);
	double e = std::clamp(r.end, 0.0, n);
	if (e <= s) {
		e = n;
	}
	if (s >= e) {
		return finishedNothing;
	}
	const double span = e - s;
	// THE LOOP.
	const double l0 = std::clamp(r.loopStart, s, e);
	const double l1 = std::clamp(r.loopEnd, s, e);
	const bool loops = r.loop != SampleLoop::Off && l1 - l0 >= 1.0; // a loop shorter than one frame is Off
	const double len = l1 - l0;
	const bool rev = r.reverse;
	const double u0 = rev ? e - l1 : l0 - s;
	const double u1 = rev ? e - l0 : l1 - s;
	double xf = 0.0;
	if (loops && r.loop == SampleLoop::Forward) {
		xf = std::min(std::clamp(r.crossfade, 0.0, 0.5) * len, rev ? n - l1 : l0);
	}
	// THE FADES.
	double fi = std::max(0.0, r.fadeIn);
	double fo = std::max(0.0, r.fadeOut);
	if (fi + fo > span) {
		const double k = span / (fi + fo);
		fi *= k;
		fo *= k;
	}
	// WHERE THE HEAD IS, and whether a loop holds it.
	const bool released = r.play == SamplePlay::OneShot && gate.released && t >= std::max(0.0, gate.releasedAt); // at the release instant itself the read is already the released one (the frame is the same either way)
	bool holding = false;
	double u = t;
	double foNow = fo; // the fade out's length now: after a release from a loop it is no longer than the way left from where the release was (so the gain is continuous there)
	if (loops && !released) {
		holding = true;
		u = headInLoop(t, r.loop, u0, u1);
	}
	else if (loops && released) {
		const double at = std::max(0.0, gate.releasedAt);
		const double uAt = headInLoop(at, r.loop, u0, u1);
		u = uAt + (t - at); // continuous from the frame at the release, in the region's direction
		foNow = std::min(fo, span - uAt);
	}
	if (!holding && u >= span) {
		Want w = finishedNothing;
		w.frame = rev ? s : e;
		return w;
	}
	Want w;
	w.frame = rev ? (e - 1.0) - u : s + u; // a reversed read plays the same frames backwards: it starts on the region's LAST frame (end - 1), the mirror of forward never reading end
	w.partner = w.frame;
	w.gain = 1.0;
	if (fi > 0.0) {
		w.gain *= std::min(1.0, t / fi);
	}
	if (!holding && foNow > 0.0) {
		w.gain *= std::clamp((span - u) / foNow, 0.0, 1.0); // the two fades multiply (they never overlap but at a point)
	}
	if (holding && xf > 0.0 && u >= u1 - xf && u < u1) {
		const double x = (u - (u1 - xf)) / xf;
		w.weight = std::cos(x * kHalfPi);
		w.partnerWeight = std::sin(x * kHalfPi);
		w.partner = rev ? (e - 1.0) - (u - len) : s + (u - len);
	}
	return w;
}

std::string differ(const SampleRead& got, const Want& want) {
	if (got.finished != want.finished) {
		return std::string("finished: got ") + (got.finished ? "true" : "false") + ", want " + (want.finished ? "true" : "false");
	}
	if (want.finished) {
		return got.gain == 0.0f ? std::string() : "finished with a gain";
	}
	const auto off = [](double a, double b, double tol) { return std::fabs(a - b) > tol * std::max(1.0, std::fabs(b)); };
	if (off(got.frame, want.frame, 1e-9)) {
		return "frame " + std::to_string(got.frame) + " want " + std::to_string(want.frame);
	}
	if (off(static_cast<double>(got.weight), want.weight, 1e-6) || off(static_cast<double>(got.partnerWeight), want.partnerWeight, 1e-6)) {
		return "weights " + std::to_string(got.weight) + "/" + std::to_string(got.partnerWeight) + " want " + std::to_string(want.weight) + "/" + std::to_string(want.partnerWeight);
	}
	if (want.partnerWeight > 0.0 && off(got.partner, want.partner, 1e-9)) { // where the partner counts for nothing (weight 0, as at the window's first frame) either value will do
		return "partner " + std::to_string(got.partner) + " want " + std::to_string(want.partner);
	}
	if (off(static_cast<double>(got.gain), want.gain, 1e-6)) {
		return "gain " + std::to_string(got.gain) + " want " + std::to_string(want.gain);
	}
	return {};
}

SampleRegion region(double start, double end, double l0, double l1, SampleLoop loop) {
	SampleRegion r;
	r.start = start;
	r.end = end;
	r.loopStart = l0;
	r.loopEnd = l1;
	r.loop = loop;
	return r;
}

SampleGate unreleased() { return {}; }
SampleGate releasedAt(double travel) { return { true, travel }; }

/// ONE HAND-WORKED READ: the function's answer at `travel` has this frame (and these weights and gain), or is finished.
void expectRead(double travel, const SampleRegion& r, const SampleGate& gate, double frame, double gain = 1.0, double partnerWeight = 0.0, double partner = -1.0) {
	CAPTURE(travel);
	const SampleRead got = sampleRegionRead(travel, r, 1000.0, gate);
	CHECK_FALSE(got.finished);
	CHECK(got.frame == doctest::Approx(frame).epsilon(1e-9));
	CHECK(static_cast<double>(got.gain) == doctest::Approx(gain).epsilon(1e-6));
	CHECK(static_cast<double>(got.partnerWeight) == doctest::Approx(partnerWeight).epsilon(1e-6));
	if (partner >= 0.0) {
		CHECK(got.partner == doctest::Approx(partner).epsilon(1e-9));
	}
}
void expectFinished(double travel, const SampleRegion& r, const SampleGate& gate, double fileFrames = 1000.0) {
	CAPTURE(travel);
	const SampleRead got = sampleRegionRead(travel, r, fileFrames, gate);
	CHECK(got.finished);
	CHECK(got.gain == 0.0f);
}

} // namespace

TEST_CASE("the region read, by hand: a forward read with no loop plays start to end, then is finished") {
	const SampleRegion r = region(100.0, 300.0, 0.0, 0.0, SampleLoop::Off);
	expectRead(0.0, r, unreleased(), 100.0);
	expectRead(50.0, r, unreleased(), 150.0);
	expectRead(199.5, r, unreleased(), 299.5);
	expectFinished(200.0, r, unreleased());
	expectFinished(5000.0, r, unreleased());
	expectRead(-10.0, r, unreleased(), 100.0); // a travel below 0 is 0
}

TEST_CASE("the region read, by hand: a reversed read starts at the region's end and travels to its start") {
	SampleRegion r = region(100.0, 300.0, 0.0, 0.0, SampleLoop::Off);
	r.reverse = true;
	expectRead(0.0, r, unreleased(), 299.0); // the region's last frame, not the frame end
	expectRead(50.0, r, unreleased(), 249.0);
	expectRead(199.5, r, unreleased(), 99.5);
	expectFinished(200.0, r, unreleased());
}

TEST_CASE("the region read, by hand: a forward loop runs to the loop's end, then wraps to its start for good") {
	const SampleRegion r = region(100.0, 500.0, 200.0, 400.0, SampleLoop::Forward);
	expectRead(250.0, r, unreleased(), 350.0); // the first run: 100 + 250
	expectRead(299.0, r, unreleased(), 399.0);
	expectRead(300.0, r, unreleased(), 200.0); // arrived at 400: wrapped to 200
	expectRead(350.0, r, unreleased(), 250.0);
	expectRead(500.0, r, unreleased(), 200.0); // one full loop (200) later
	expectRead(550.0, r, unreleased(), 250.0);
	expectRead(100000.0 + 300.0, r, unreleased(), 200.0); // however far
}

TEST_CASE("the region read, by hand: a ping-pong loop is a triangle of twice the loop's length after the first arrival") {
	const SampleRegion r = region(100.0, 500.0, 200.0, 400.0, SampleLoop::PingPong);
	expectRead(299.0, r, unreleased(), 399.0);
	expectRead(300.0, r, unreleased(), 400.0); // arrived
	expectRead(400.0, r, unreleased(), 300.0); // back down
	expectRead(500.0, r, unreleased(), 200.0); // the near end
	expectRead(600.0, r, unreleased(), 300.0); // forward again
	expectRead(700.0, r, unreleased(), 400.0);
	expectRead(900.0, r, unreleased(), 200.0);
}

TEST_CASE("the region read, by hand: reversed, a forward loop wraps from the loop's start back to its end, and a ping-pong turns at the loop's start first") {
	SampleRegion f = region(100.0, 500.0, 200.0, 400.0, SampleLoop::Forward);
	f.reverse = true;
	expectRead(0.0, f, unreleased(), 499.0);
	expectRead(100.0, f, unreleased(), 399.0);
	expectRead(199.0, f, unreleased(), 300.0);
	expectRead(300.0, f, unreleased(), 399.0); // one frame past the loop's first (200): wrapped to its last (399)
	expectRead(400.0, f, unreleased(), 299.0);
	SampleRegion p = f;
	p.loop = SampleLoop::PingPong;
	expectRead(300.0, p, unreleased(), 199.0); // one frame past the loop's start, where it turns
	expectRead(400.0, p, unreleased(), 299.0);
	expectRead(500.0, p, unreleased(), 399.0);
	expectRead(600.0, p, unreleased(), 299.0);
}

TEST_CASE("the region read, by hand: the forward loop's seam crossfades equal-power with the frame one loop length earlier") {
	SampleRegion r = region(0.0, 0.0, 200.0, 400.0, SampleLoop::Forward); // end 0: the file's end (1000)
	r.crossfade = 0.25;                                                   // 50 frames of a 200-frame loop
	expectRead(349.0, r, unreleased(), 349.0);                            // before the window: the plain read
	expectRead(350.0, r, unreleased(), 350.0, 1.0, 0.0);                  // the window's first frame: all primary
	expectRead(375.0, r, unreleased(), 375.0, 1.0, std::sin(0.5 * kHalfPi), 175.0);
	const SampleRead mid = sampleRegionRead(375.0, r, 1000.0, unreleased());
	CHECK(static_cast<double>(mid.weight) == doctest::Approx(std::cos(0.5 * kHalfPi)).epsilon(1e-6));
	CHECK(static_cast<double>(mid.weight * mid.weight + mid.partnerWeight * mid.partnerWeight) == doctest::Approx(1.0).epsilon(1e-6));
	// A CROSSFADE LONGER THAN HALF THE LOOP IS HALF THE LOOP, and none reaches before frame 0: a loop starting at 20 has at most 20.
	SampleRegion early = region(0.0, 0.0, 20.0, 220.0, SampleLoop::Forward);
	early.crossfade = 0.9;
	expectRead(210.0, early, unreleased(), 210.0, 1.0, std::sin(0.5 * kHalfPi), 10.0); // window [200, 220): the middle
	// PING-PONG HAS NO SEAM.
	SampleRegion pp = r;
	pp.loop = SampleLoop::PingPong;
	expectRead(375.0, pp, unreleased(), 375.0, 1.0, 0.0);
}

TEST_CASE("the region read, by hand: reversed, the seam's partner is one loop length LATER, and the crossfade stops short of the file's end") {
	SampleRegion r = region(0.0, 0.0, 200.0, 400.0, SampleLoop::Forward);
	r.reverse = true;
	r.crossfade = 0.25; // u runs from the file's end (1000) down: the loop in u is [600, 800]; the window [750, 800), frames [250, 200)
	expectRead(775.0, r, unreleased(), 224.0, 1.0, std::sin(0.5 * kHalfPi), 424.0);
	SampleRegion near = region(0.0, 0.0, 600.0, 950.0, SampleLoop::Forward); // 50 frames from the file's end: the crossfade is at most 50
	near.reverse = true;
	near.crossfade = 0.5;
	// u0 = 50, u1 = 400; window [350, 400): the middle (375): frame 625, partner 625 + 350 = 975
	expectRead(375.0, near, unreleased(), 624.0, 1.0, std::sin(0.5 * kHalfPi), 974.0);
}

TEST_CASE("the region read, by hand: a One-shot's release plays on from the frame being read, in the region's direction, with no loop") {
	const SampleRegion r = [] {
		SampleRegion x = region(0.0, 0.0, 200.0, 400.0, SampleLoop::Forward);
		x.play = SamplePlay::OneShot;
		return x;
	}();
	// KEY DOWN: the loop holds.
	expectRead(650.0, r, unreleased(), 250.0);
	// RELEASED AT 450 (in the loop, 250 on its frame): plays on, 250 + (T - 450).
	expectRead(450.0, r, releasedAt(450.0), 250.0);
	expectRead(650.0, r, releasedAt(450.0), 450.0);
	expectRead(1199.0, r, releasedAt(450.0), 999.0);
	expectFinished(1200.0, r, releasedAt(450.0));
	// RELEASED BEFORE THE LOOP IS REACHED: no loop at all.
	expectRead(500.0, r, releasedAt(100.0), 500.0);
	expectFinished(1000.0, r, releasedAt(100.0));
	// A GATED PLAY IGNORES THE KEY.
	SampleRegion g = r;
	g.play = SamplePlay::Gated;
	expectRead(650.0, g, releasedAt(450.0), 250.0);
	// A RELEASE ON A ONE-SHOT WITH NO LOOP CHANGES NOTHING.
	SampleRegion plain = region(100.0, 300.0, 0.0, 0.0, SampleLoop::Off);
	plain.play = SamplePlay::OneShot;
	expectRead(50.0, plain, releasedAt(10.0), 150.0);
	expectFinished(200.0, plain, releasedAt(10.0));
	// REVERSED: toward the start.
	SampleRegion back = r;
	back.reverse = true;
	// u0 = 600, u1 = 800; released at 850: u_r = 600 + 50 = 650 (frame 350); at 900: u = 700 (frame 300)
	expectRead(850.0, back, releasedAt(850.0), 349.0);
	expectRead(900.0, back, releasedAt(850.0), 299.0);
}

TEST_CASE("the region read, by hand: a ping-pong released on a backward leg turns to the region's direction and plays on, the frame continuous") {
	SampleRegion r = region(0.0, 0.0, 200.0, 400.0, SampleLoop::PingPong);
	r.play = SamplePlay::OneShot;
	expectRead(550.0, r, unreleased(), 250.0); // 400 - 150: on the way down
	expectRead(550.0, r, releasedAt(550.0), 250.0);
	expectRead(600.0, r, releasedAt(550.0), 300.0); // plays on UP from 250
	expectRead(550.0 + 749.5, r, releasedAt(550.0), 999.5);   // 250 + 749.5: the last half frame
	expectFinished(550.0 + 750.0, r, releasedAt(550.0)); // 250 + 750 = 1000: the boundary frame is not read
}

TEST_CASE("the region read, by hand: the fades are linear, the fade in is by travel, and no fade out is heard while a loop holds the read") {
	SampleRegion r = region(0.0, 0.0, 0.0, 0.0, SampleLoop::Off);
	r.fadeIn = 100.0;
	r.fadeOut = 100.0;
	expectRead(0.0, r, unreleased(), 0.0, 0.0);
	expectRead(50.0, r, unreleased(), 50.0, 0.5);
	expectRead(500.0, r, unreleased(), 500.0, 1.0);
	expectRead(950.0, r, unreleased(), 950.0, 0.5);
	// FADES THAT TOGETHER EXCEED THE REGION SHRINK IN PROPORTION: 600 + 600 over 1000 is 500 + 500.
	SampleRegion big = r;
	big.fadeIn = 600.0;
	big.fadeOut = 600.0;
	expectRead(250.0, big, unreleased(), 250.0, 0.5);
	expectRead(750.0, big, unreleased(), 750.0, 0.5);
	// NEGATIVE FADES ARE NONE.
	SampleRegion neg = r;
	neg.fadeIn = -10.0;
	neg.fadeOut = -10.0;
	expectRead(0.0, neg, unreleased(), 0.0, 1.0);
	// A LOOP HOLDS THE READ: the fade in is not heard again at a wrap, and the fade out is not heard inside it.
	SampleRegion held = region(0.0, 0.0, 600.0, 1000.0, SampleLoop::Forward);
	held.fadeIn = 100.0;
	held.fadeOut = 200.0;
	expectRead(950.0, held, unreleased(), 950.0, 1.0);
	expectRead(1500.0, held, unreleased(), 700.0, 1.0); // wrapped (1000 + 500 -> 600 + 100 = 700)
	// BUT ON THE RUN TO THE EDGE AFTER A RELEASE IT IS.
	held.play = SamplePlay::OneShot;
	expectRead(1500.0, held, releasedAt(1500.0), 700.0, 1.0);
	expectRead(1700.0, held, releasedAt(1500.0), 900.0, 0.5); // 100 frames left of a 200-frame fade out
}

TEST_CASE("the region read, by hand: a release from a loop inside the fade-out zone fades out over the way left, so the gain does not step at the release") {
	// A 400-frame region (100..500), a ping-pong 200..400 (u 100..300), a fade out of 200 (the zone starts at u = 200: the loop's far half lies in it).
	SampleRegion r = region(100.0, 500.0, 200.0, 400.0, SampleLoop::PingPong);
	r.play = SamplePlay::OneShot;
	r.fadeOut = 200.0;
	expectRead(300.0, r, unreleased(), 400.0, 1.0); // held on the loop's far end: no fade out while the key is down
	// RELEASED AT 300 (u = 300, 100 frames from the edge): the fade out is 100 frames, not 200, so it starts at 1.
	expectRead(300.0, r, releasedAt(300.0), 400.0, 1.0);   // no step at the release
	expectRead(350.0, r, releasedAt(300.0), 450.0, 0.5);
	expectRead(399.0, r, releasedAt(300.0), 499.0, 0.01);
	expectFinished(400.0, r, releasedAt(300.0));
	// RELEASED OUTSIDE THE ZONE (before u = 200): the fade out is the whole 200 frames, as without the rule.
	expectRead(150.0, r, releasedAt(150.0), 250.0, 1.0);   // u = 150: 250 left, more than the fade
	expectRead(300.0, r, releasedAt(150.0), 400.0, 0.5);   // u = 300: 100 left of 200
	// A READ WITH NO LOOP is faded the same before and after a release: the rule belongs to a release FROM a loop.
	SampleRegion plain = region(100.0, 500.0, 0.0, 0.0, SampleLoop::Off);
	plain.play = SamplePlay::OneShot;
	plain.fadeOut = 200.0;
	expectRead(250.0, plain, unreleased(), 350.0, 0.75);   // u = 250: 150 left of 200
	expectRead(250.0, plain, releasedAt(220.0), 350.0, 0.75);
}

TEST_CASE("the region read, by hand: every degenerate input has an answer") {
	// AN EMPTY FILE, A START PAST THE FILE, AN END AT OR BEFORE THE START.
	expectFinished(0.0, region(0.0, 0.0, 0.0, 0.0, SampleLoop::Off), unreleased(), 0.5);
	expectFinished(0.0, region(1000.0, 0.0, 0.0, 0.0, SampleLoop::Off), unreleased());
	expectFinished(0.0, region(2000.0, 0.0, 0.0, 0.0, SampleLoop::Off), unreleased());
	const SampleRegion backwards = region(100.0, 50.0, 0.0, 0.0, SampleLoop::Off);
	expectRead(0.0, backwards, unreleased(), 100.0); // an end before the start is the file's end
	expectRead(899.0, backwards, unreleased(), 999.0);
	expectFinished(900.0, backwards, unreleased());
	// A LOOP OF NO LENGTH, OR OF LESS THAN ONE FRAME, IS OFF.
	const SampleRegion sliver = region(0.0, 400.0, 300.0, 300.5, SampleLoop::Forward);
	expectRead(399.0, sliver, unreleased(), 399.0);
	expectFinished(400.0, sliver, unreleased());
	const SampleRegion none = region(0.0, 400.0, 300.0, 300.0, SampleLoop::Forward);
	expectRead(399.0, none, unreleased(), 399.0);
	expectFinished(400.0, none, unreleased());
	// AN END PAST THE FILE IS THE FILE'S END.
	expectFinished(900.0, region(100.0, 5000.0, 0.0, 0.0, SampleLoop::Off), unreleased());
	// A LOOP OUTSIDE THE REGION IS CLAMPED INTO IT: 50 .. 600 in a region of 100 .. 500 is the whole region.
	const SampleRegion clamped = region(100.0, 500.0, 50.0, 600.0, SampleLoop::Forward);
	expectRead(400.0, clamped, unreleased(), 100.0); // arrived at 500 after 400: wrapped to 100
	expectRead(450.0, clamped, unreleased(), 150.0);
}

TEST_CASE("the region read against the head-walking oracle, over regions, loops, crossfades, fades, directions, plays, keys and travels") {
	struct Shape {
		double start, end, l0, l1;
	};
	const Shape shapes[] = { { 0.0, 0.0, 0.0, 0.0 },       { 0.0, 1000.0, 200.0, 400.0 }, { 100.0, 500.0, 200.0, 400.0 }, { 100.0, 500.0, 50.0, 600.0 },
		                     { 0.0, 300.0, 250.0, 260.0 }, { 250.0, 900.0, 250.0, 900.0 }, { -5.0, 300.0, 20.0, 200.0 },   { 100.0, 1500.0, 200.0, 1400.0 } };
	const SampleLoop loops[] = { SampleLoop::Off, SampleLoop::Forward, SampleLoop::PingPong };
	const double crossfades[] = { 0.0, 0.1, 0.5, 0.9 };
	const double fades[][2] = { { 0.0, 0.0 }, { 10.0, 20.0 }, { 400.0, 400.0 }, { -5.0, -3.0 } };
	const SampleGate gates[] = { unreleased(), releasedAt(0.0), releasedAt(300.0), releasedAt(450.0), releasedAt(5000.0) };
	std::vector<double> travels { -5.0 };
	for (double t = 0.0; t < 3200.0; t += 7.3) {
		travels.push_back(t);
	}
	for (double t = 0.0; t < 400.0; t += 1.0) {
		travels.push_back(t);
	}
	size_t compared = 0;
	size_t bad = 0;
	std::string first;
	for (const Shape& sh : shapes) {
		for (const SampleLoop loop : loops) {
			for (const double xf : crossfades) {
				for (const auto& fd : fades) {
					for (const bool reverse : { false, true }) {
						for (const SamplePlay play : { SamplePlay::Gated, SamplePlay::OneShot }) {
							SampleRegion r = region(sh.start, sh.end, sh.l0, sh.l1, loop);
							r.crossfade = xf;
							r.fadeIn = fd[0];
							r.fadeOut = fd[1];
							r.reverse = reverse;
							r.play = play;
							for (const SampleGate& gate : gates) {
								for (const double t : travels) {
									const SampleRead got = sampleRegionRead(t, r, 1000.0, gate);
									const std::string why = differ(got, oracle(t, r, 1000.0, gate));
									++compared;
									if (!why.empty() && ++bad == 1) {
										first = why + " [shape " + std::to_string(sh.start) + "," + std::to_string(sh.end) + "," + std::to_string(sh.l0) + "," + std::to_string(sh.l1) + " loop " +
										        std::to_string(static_cast<int>(loop)) + " xf " + std::to_string(xf) + " fades " + std::to_string(fd[0]) + "," + std::to_string(fd[1]) + (reverse ? " reverse" : "") +
										        (play == SamplePlay::OneShot ? " oneshot" : " gated") + " released " + (gate.released ? std::to_string(gate.releasedAt) : std::string("no")) + " travel " + std::to_string(t) + "]";
									}
								}
							}
						}
					}
				}
			}
		}
	}
	CAPTURE(first);
	CAPTURE(compared);
	CHECK(bad == 0);
	CHECK(compared > 1000000);
}

TEST_CASE("the region read: the seam's weights are equal power everywhere, and nothing is ever NaN, negative or past the file") {
	const double files[] = { 0.0, 0.25, 1.0, 64.0, 1000.0 };
	for (const double n : files) {
		for (const double a : { -50.0, 0.0, 10.0, 500.0, 5000.0 }) {
			for (const double b : { -50.0, 0.0, 10.0, 300.0, 500.0, 5000.0 }) {
				for (const SampleLoop loop : { SampleLoop::Off, SampleLoop::Forward, SampleLoop::PingPong }) {
					for (const bool reverse : { false, true }) {
						SampleRegion r = region(a, b, a + 5.0, b - 5.0, loop);
						r.crossfade = 0.5;
						r.fadeIn = 30.0;
						r.fadeOut = 30.0;
						r.reverse = reverse;
						r.play = SamplePlay::OneShot;
						for (const double t : { 0.0, 1.0, 17.5, 250.0, 999.9, 4000.0 }) {
							for (const SampleGate& gate : { unreleased(), releasedAt(100.0) }) {
								const SampleRead got = sampleRegionRead(t, r, n, gate);
								CAPTURE(n);
								CAPTURE(a);
								CAPTURE(b);
								CAPTURE(t);
								REQUIRE(std::isfinite(got.frame));
								REQUIRE(std::isfinite(got.partner));
								REQUIRE(std::isfinite(static_cast<double>(got.weight)));
								REQUIRE(std::isfinite(static_cast<double>(got.partnerWeight)));
								REQUIRE(std::isfinite(static_cast<double>(got.gain)));
								CHECK(got.gain >= 0.0f);
								CHECK(got.gain <= 1.0f);
								CHECK(got.frame >= -1.0); // a reversed read runs down to start - 1, the mirror of forward's up to end
								CHECK(got.frame <= std::max(n, 0.0));
								CHECK(got.partner >= -1.0);
								CHECK(got.partner <= std::max(n, 0.0));
								CHECK(static_cast<double>(got.weight * got.weight + got.partnerWeight * got.partnerWeight) == doctest::Approx(1.0).epsilon(1e-5));
							}
						}
					}
				}
			}
		}
	}
}
