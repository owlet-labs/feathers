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

// THE SAMPLE REGION'S REBASE (src/dsp/fm_sample_view.h: sampleRebase, sampleHeadAt, sampleGeometryDiffers) against an INDEPENDENT HEAD-WALKING ORACLE.
// A closed-form read moves its head when the region's geometry changes under it (a loop's modulus and phase are functions of its points), and the
// move grows with the loops already played. The rebase gives the travel under the new geometry at which the head is where it was. These cases state
// what that means from the rules alone, by walking the head the long way:
//   - the SAME FRAME, and the same way through the file where the new region lets it (a ping-pong's leg is kept);
//   - a released read continues from the same frame: the travel since the release is unchanged, EXCEPT where the new loop cannot hold
//     the place it was released at (loop end moved earlier, loop turned on): the frame is kept, the fade is that of a release at the head;
//   - not a geometry change (fades, crossfade, play): nothing moves;
//   - a head the new loop cannot hold (the loop end moved behind it): a FORWARD loop wraps it to the loop's start; a PING-PONG turns it at the new far end;
//   - a head past the new region's end, on a read nothing holds, is finished.
// The voice's own continuity (a ramp file under a modulated loop end, a flipped direction, a speed through zero) is asserted where the voice exposes
// those controls, in the voice-level cases that follow.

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

constexpr double kFile = 1000.0;

/// A REGION MADE SANE, as the rules say (the same statement the region oracle makes): its edges, its loop, in the read's own coordinate u.
struct Geo {
	bool valid = false;
	double s = 0.0, e = 0.0, span = 0.0;
	bool loops = false;
	SampleLoop mode = SampleLoop::Off;
	double u0 = 0.0, u1 = 0.0, len = 0.0;
	bool rev = false;
	double frameOf(double u) const { return rev ? (e - 1.0) - u : s + u; }
	double uOf(double frame) const { return rev ? (e - 1.0) - frame : frame - s; }
};

Geo geoOf(const SampleRegion& r) {
	Geo g;
	g.s = std::clamp(r.start, 0.0, kFile);
	g.e = std::clamp(r.end, 0.0, kFile);
	if (g.e <= g.s) {
		g.e = kFile;
	}
	if (g.s >= g.e) {
		return g;
	}
	g.valid = true;
	g.span = g.e - g.s;
	const double l0 = std::clamp(r.loopStart, g.s, g.e);
	const double l1 = std::clamp(r.loopEnd, g.s, g.e);
	g.mode = r.loop;
	g.loops = r.loop != SampleLoop::Off && l1 - l0 >= 1.0;
	g.len = l1 - l0;
	g.rev = r.reverse;
	g.u0 = g.rev ? g.e - l1 : l0 - g.s;
	g.u1 = g.rev ? g.e - l0 : l1 - g.s;
	return g;
}

/// WHERE THE HEAD IS, walked: its u, which way it moves in u (+1 toward the edge, -1 on a ping-pong's way back), whether a loop holds it, whether it has run off.
struct Walk {
	double u = 0.0;
	int leg = 1;
	bool held = false;
	bool finished = false;
};

Walk walkLoop(double t, const Geo& g) {
	Walk w;
	w.held = true;
	double left = t;
	if (left < g.u1) {
		w.u = left;
		return w;
	}
	left -= g.u1;
	if (g.mode == SampleLoop::Forward) {
		while (left >= g.len) {
			left -= g.len;
		}
		w.u = g.u0 + left;
		return w;
	}
	bool down = true;
	for (;;) {
		if (left < g.len) {
			w.u = down ? g.u1 - left : g.u0 + left;
			w.leg = down ? -1 : 1;
			return w;
		}
		left -= g.len;
		down = !down;
	}
}

Walk walk(double travel, const SampleRegion& r, const SampleGate& gate) {
	const Geo g = geoOf(r);
	const double t = std::max(0.0, travel);
	Walk w;
	if (!g.valid) {
		w.finished = true;
		return w;
	}
	const bool released = r.play == SamplePlay::OneShot && gate.released && t >= std::max(0.0, gate.releasedAt);
	if (g.loops && !released) {
		return walkLoop(t, g);
	}
	if (g.loops && released) {		const double at = std::max(0.0, gate.releasedAt);
		w.u = walkLoop(at, g).u + (t - at);
	}
	else {
		w.u = t;
	}
	w.finished = w.u >= g.span;
	return w;
}

SampleRegion region(double start, double end, double l0, double l1, SampleLoop loop, bool reverse = false, SamplePlay play = SamplePlay::Gated) {
	SampleRegion r;
	r.start = start;
	r.end = end;
	r.loopStart = l0;
	r.loopEnd = l1;
	r.loop = loop;
	r.reverse = reverse;
	r.play = play;
	return r;
}

/// WHAT THE REBASE SHOULD DO, stated by the walk: returns a description of the first disagreement ("" when none), "skip" when the case is outside the stated rules.
std::string judge(double travel, const SampleGate& gate, const SampleRegion& prev, const SampleRegion& next) {
	const SampleRebase got = sampleRebase(travel, gate, prev, next, kFile);
	if (!sampleGeometryDiffers(prev, next)) {
		return got.travel == travel && got.gate == gate ? std::string() : "a read that is not a geometry change moved";
	}
	if (!std::isfinite(got.travel) || got.travel < 0.0) {
		return "the travel is not a travel: " + std::to_string(got.travel);
	}
	const Walk before = walk(travel, prev, gate);
	const Geo g1 = geoOf(prev);
	const Geo g2 = geoOf(next);
	if (before.finished || !g1.valid || !g2.valid) {
		return "skip";
	}
	const double frame = g1.frameOf(before.u);
	const double u2 = g2.uOf(frame);
	const bool releasedNow = prev.play == SamplePlay::OneShot && gate.released && travel >= std::max(0.0, gate.releasedAt);
	const bool holds = g2.loops && !releasedNow;
	const SampleHead head = sampleHeadAt(got.travel, next, kFile, got.gate);
	const int regionDir = g2.rev ? -1 : 1;
	// THE KEY MOVES WITH THE TRAVEL.
	if (releasedNow) {
		const double since = travel - gate.releasedAt;
		if (!got.gate.released) {
			return "the key changed";
		}
		// A released read whose place before the release the new loop cannot hold keeps its frame, not its time since.
		if (g2.loops && (u2 - since) >= g2.u1 - 1e-9) {
			if (u2 >= g2.span - 1e-9) {
				return head.finished ? std::string() : "a released read past the new end is not finished";
			}
			// THE FADE IS BY POSITION: the gain is that of a release made at the head, with no jump.
			const SampleRead now = sampleRegionRead(got.travel, next, kFile, got.gate);
			const SampleRead fresh = sampleRegionRead(got.travel, next, kFile, SampleGate {true, got.travel});
			if (!(now.gain >= 0.0f && now.gain <= 1.0f) || std::fabs(now.gain - fresh.gain) > 1e-6f) {
				return "unholdable release: the fade is not that of a release at the head: " + std::to_string(now.gain) + " want " + std::to_string(fresh.gain);
			}
		}
		else if (std::fabs((got.travel - got.gate.releasedAt) - since) > 1e-6) {
			return "the release moved relative to the head: since " + std::to_string(since) + " now " + std::to_string(got.travel - got.gate.releasedAt);
		}
	}
	else if (got.gate.released != gate.released) {
		return "the key changed";
	}
	if (u2 < -1e-9) {
		return "skip"; // the head is before the new read's origin: not a case the rules state
	}
	if (holds && u2 >= g2.u1 - 1e-9) {
		// A HEAD THE LOOP CANNOT HOLD.
		if (head.finished) {
			return "a held read finished";
		}
		if (g2.mode == SampleLoop::Forward) {
			if (std::fabs(head.frame - g2.frameOf(g2.u0)) > 1e-6) {
				return "forward: not wrapped to the loop's start: " + std::to_string(head.frame) + " want " + std::to_string(g2.frameOf(g2.u0));
			}
			return head.direction == regionDir ? std::string() : "forward wrap: the direction";
		}
		if (std::fabs(head.frame - g2.frameOf(g2.u1)) > 1e-6) {
			return "ping-pong: not turned at the far end: " + std::to_string(head.frame) + " want " + std::to_string(g2.frameOf(g2.u1));
		}
		return head.direction == -regionDir ? std::string() : "ping-pong turn: the direction";
	}
	if (!holds && u2 >= g2.span - 1e-9) {
		return head.finished ? std::string() : "a free read past the new end is not finished";
	}
	// THE SAME FRAME.
	if (head.finished) {
		return "finished where the head should be";
	}
	if (std::fabs(head.frame - frame) > 1e-6) {
		return "the frame moved: " + std::to_string(head.frame) + " want " + std::to_string(frame);
	}
	// THE SAME WAY THROUGH THE FILE (a ping-pong's leg is kept; a flip is skipped).
	if (g1.rev == g2.rev) {
		const bool legKept = holds && g2.mode == SampleLoop::PingPong && g1.loops && g1.mode == SampleLoop::PingPong && before.held && u2 >= g2.u0 - 1e-9;
		const int want = legKept ? before.leg * regionDir : regionDir;
		if (head.direction != want) {
			return "the direction " + std::to_string(head.direction) + " want " + std::to_string(want);
		}
	}
	return {};
}

struct Tally {
	size_t compared = 0, skipped = 0, bad = 0;
	std::string first;
};

} // namespace

TEST_CASE("the rebase, by hand: a loop end moved while a note has looped many times keeps the head's frame") {
	const SampleRegion prev = region(0.0, 1000.0, 200.0, 400.0, SampleLoop::Forward);
	SampleRegion next = prev;
	next.loopEnd = 430.0;
	// 20 loops and a bit in: the head is at 200 + (T - 400) mod 200. At T = 4000 + 25: u = 225 (frame 225).
	const SampleRebase r = sampleRebase(4025.0, {}, prev, next, kFile);
	CHECK(sampleHeadAt(r.travel, next, kFile, r.gate).frame == doctest::Approx(225.0).epsilon(1e-9));
	// WITHOUT THE REBASE the same travel under the new loop is elsewhere (the case is not vacuous): 200 + (4025 - 430) mod 230 = 345.
	CHECK(sampleHeadAt(4025.0, next, kFile, {}).frame == doctest::Approx(200.0 + std::fmod(4025.0 - 430.0, 230.0)).epsilon(1e-9));
	CHECK(std::fabs(sampleHeadAt(4025.0, next, kFile, {}).frame - 225.0) > 10.0);
}

TEST_CASE("the rebase, by hand: a flip turns the head round about the same frame, and a ping-pong leg is kept") {
	const SampleRegion prev = region(0.0, 1000.0, 200.0, 400.0, SampleLoop::PingPong);
	// T = 550: 400 - 150 = 250 on the way down.
	CHECK(sampleHeadAt(550.0, prev, kFile, {}).frame == doctest::Approx(250.0));
	CHECK(sampleHeadAt(550.0, prev, kFile, {}).direction == -1);
	SampleRegion next = prev;
	next.loopStart = 100.0;
	const SampleRebase kept = sampleRebase(550.0, {}, prev, next, kFile);
	const SampleHead h = sampleHeadAt(kept.travel, next, kFile, kept.gate);
	CHECK(h.frame == doctest::Approx(250.0));
	CHECK(h.direction == -1); // still going down
	SampleRegion flipped = prev;
	flipped.reverse = true;
	const SampleRebase turned = sampleRebase(550.0, {}, prev, flipped, kFile);
	CHECK(sampleHeadAt(turned.travel, flipped, kFile, turned.gate).frame == doctest::Approx(250.0));
}

TEST_CASE("the rebase, by hand: a loop end moved behind the head wraps a forward loop to its start and turns a ping-pong at its new far end") {	SampleRegion f = region(0.0, 1000.0, 200.0, 400.0, SampleLoop::Forward);
	SampleRegion fNext = f;
	fNext.loopEnd = 300.0; // the head is at 350 (T = 550): behind the new end
	const SampleRebase fr = sampleRebase(550.0, {}, f, fNext, kFile);
	CHECK(sampleHeadAt(fr.travel, fNext, kFile, fr.gate).frame == doctest::Approx(200.0)); // as a wrap puts it
	SampleRegion p = f;
	p.loop = SampleLoop::PingPong;
	SampleRegion pNext = p;
	pNext.loopEnd = 300.0;
	// THE HEAD AT 350 ON THE WAY UP (T = 400 + 200 + 150 = 750), the loop end moved to 300: it turns there, going down.
	const SampleRebase up = sampleRebase(750.0, {}, p, pNext, kFile);
	const SampleHead uh = sampleHeadAt(up.travel, pNext, kFile, up.gate);
	CHECK(uh.frame == doctest::Approx(300.0));
	CHECK(uh.direction == -1);
}

TEST_CASE("the rebase, by hand: a release keeps its time since, and a read nothing holds is finished when the end moves past the head") {
	SampleRegion prev = region(0.0, 1000.0, 200.0, 400.0, SampleLoop::Forward, false, SamplePlay::OneShot);
	SampleRegion next = prev;
	next.loopEnd = 450.0;
	const SampleGate gate { true, 4025.0 };
	const SampleRebase r = sampleRebase(4125.0, gate, prev, next, kFile);
	CHECK(r.gate.released);
	CHECK(r.travel - r.gate.releasedAt == doctest::Approx(100.0).epsilon(1e-9));
	CHECK(sampleHeadAt(r.travel, next, kFile, r.gate).frame == doctest::Approx(sampleHeadAt(4125.0, prev, kFile, gate).frame).epsilon(1e-9));
	// THE END MOVED PAST A FREE READ'S HEAD: finished from there.
	const SampleRegion free = region(0.0, 1000.0, 0.0, 0.0, SampleLoop::Off);
	SampleRegion shorter = free;
	shorter.end = 300.0;
	const SampleRebase f = sampleRebase(500.0, {}, free, shorter, kFile);
	CHECK(sampleHeadAt(f.travel, shorter, kFile, f.gate).finished);
}

TEST_CASE("the rebase, by hand: what is not a geometry change comes back unchanged") {
	SampleRegion prev = region(100.0, 900.0, 200.0, 400.0, SampleLoop::PingPong, false, SamplePlay::OneShot);
	SampleRegion next = prev;
	next.fadeIn = 30.0;
	next.fadeOut = 40.0;
	next.crossfade = 0.3;
	next.play = SamplePlay::Gated;
	CHECK_FALSE(sampleGeometryDiffers(prev, next));
	const SampleGate gate { true, 321.5 };
	const SampleRebase r = sampleRebase(777.25, gate, prev, next, kFile);
	CHECK(r.travel == 777.25);
	CHECK(r.gate == gate);
	const auto changedBy = [&](auto edit) {
		SampleRegion c = prev;
		edit(c);
		return sampleGeometryDiffers(prev, c);
	};
	CHECK(changedBy([](SampleRegion& c) { c.start += 1.0; }));
	CHECK(changedBy([](SampleRegion& c) { c.end += 1.0; }));
	CHECK(changedBy([](SampleRegion& c) { c.loop = SampleLoop::Forward; }));
	CHECK(changedBy([](SampleRegion& c) { c.loopStart += 1.0; }));
	CHECK(changedBy([](SampleRegion& c) { c.loopEnd += 1.0; }));
	CHECK(changedBy([](SampleRegion& c) { c.reverse = true; }));
}

TEST_CASE("the rebase against the head-walking oracle, over geometry changes, loops, directions, plays, keys and travels") {
	struct Shape {
		double start, end, l0, l1;
	};
	const Shape shapes[] = { { 0.0, 0.0, 0.0, 0.0 }, { 0.0, 1000.0, 200.0, 400.0 }, { 100.0, 500.0, 200.0, 400.0 }, { 0.0, 300.0, 100.0, 250.0 }, { 250.0, 900.0, 250.0, 900.0 }, { 100.0, 800.0, 120.0, 180.0 } };
	const SampleLoop modes[] = { SampleLoop::Off, SampleLoop::Forward, SampleLoop::PingPong };
	const SampleGate gates[] = { {}, { true, 300.0 }, { true, 450.0 }, { true, 3000.0 } };
	std::vector<double> travels;
	for (double t = 0.37; t < 4000.0; t += 19.3) {
		travels.push_back(t);
	}
	Tally tally;
	for (const Shape& sh : shapes) {
		for (const SampleLoop mode : modes) {
			for (const bool rev : { false, true }) {
				for (const SamplePlay play : { SamplePlay::Gated, SamplePlay::OneShot }) {
					const SampleRegion prev = region(sh.start, sh.end, sh.l0, sh.l1, mode, rev, play);
					// EACH CHANGE ON ITS OWN.
					std::vector<SampleRegion> nexts;
					for (const double d : { -150.0, -30.0, 30.0, 150.0 }) {
						SampleRegion n = prev;
						n.loopEnd = sh.l1 + d;
						nexts.push_back(n);
						n = prev;
						n.loopStart = sh.l0 + d;
						nexts.push_back(n);
						n = prev;
						n.end = (sh.end == 0.0 ? 1000.0 : sh.end) + d;
						nexts.push_back(n);
					}
					for (const SampleLoop m2 : modes) {
						SampleRegion n = prev;
						n.loop = m2;
						nexts.push_back(n);
					}
					SampleRegion flip = prev;
					flip.reverse = !rev;
					nexts.push_back(flip);
					SampleRegion fades = prev; // not a geometry change
					fades.fadeOut = 50.0;
					nexts.push_back(fades);
					for (const SampleRegion& next : nexts) {
						for (const SampleGate& gate : gates) {
							for (const double t : travels) {
								const std::string why = judge(t, gate, prev, next);
								if (why == "skip") {
									++tally.skipped;
									continue;
								}
								++tally.compared;
								if (!why.empty() && ++tally.bad == 1) {
									tally.first = why + " [prev " + std::to_string(sh.start) + "," + std::to_string(sh.end) + "," + std::to_string(sh.l0) + "," + std::to_string(sh.l1) + " mode " +
									              std::to_string(static_cast<int>(mode)) + (rev ? " reverse" : "") + (play == SamplePlay::OneShot ? " oneshot" : " gated") + "; next " + std::to_string(next.start) +
									              "," + std::to_string(next.end) + "," + std::to_string(next.loopStart) + "," + std::to_string(next.loopEnd) + " mode " + std::to_string(static_cast<int>(next.loop)) +
									              (next.reverse ? " reverse" : "") + "; key " + (gate.released ? std::to_string(gate.releasedAt) : std::string("down")) + " travel " + std::to_string(t) + "]";
								}
							}
						}
					}
				}
			}
		}
	}
	CAPTURE(tally.first);
	CAPTURE(tally.compared);
	CAPTURE(tally.skipped);
	CHECK(tally.bad == 0);
	CHECK(tally.compared > 100000);
}