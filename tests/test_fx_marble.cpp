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
 *
 * --- Additional terms under GNU GPL version 3 section 7 ---
 * This file requires preservation of the above copyright notice and author attribution
 * in all copies or substantial portions of this file.
 */

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "fx/marble/marble.h"
#include "fx/marble/marble_types.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <set>
#include <vector>

// MARBLE RUN — every claim is a value: the bounce train's landings at the times and gains the closed form gives, on
// every ramp, at any block size; a landing replaying the very slice the marble caught, through the envelope restated;
// the pan the track's position gives; the clock on the song's grid; Spin's rate per landing; the take-over at sixteen;
// the level normalised to the marbles sounding; every addition inert at 0; and the tail reaching exact silence.

namespace marble = feathers::fx::marble;
using Engine = marble::MarbleRun;

namespace {

constexpr double kSampleRate = 48000.0;
constexpr double kPi = 3.14159265358979323846;

struct Run {
	std::vector<float> left;
	std::vector<float> right;
};

Run render(Engine& e, const std::vector<float>& inL, const std::vector<float>& inR, int block) {
	Run r { inL, inR };
	for (size_t i = 0; i < inL.size(); i += static_cast<size_t>(block)) {
		const int n = static_cast<int>(std::min(inL.size() - i, static_cast<size_t>(block)));
		e.processStereo(r.left.data() + i, r.right.data() + i, n);
	}
	return r;
}

Run render(Engine& e, const std::vector<float>& in, int block = 256) {
	return render(e, in, in, block);
}

/// A RENDER WITH THE HOST'S CLOCK: each block told the song's beat at its start, at `secondsPerBeat`.
Run renderClocked(Engine& e, const std::vector<float>& in, int block, double secondsPerBeat, double startBeats) {
	Run r { in, in };
	for (size_t i = 0; i < in.size(); i += static_cast<size_t>(block)) {
		feathers::device::TransportClock clock {};
		clock.secondsPerBeat = secondsPerBeat;
		clock.songPositionBeats = startBeats + static_cast<double>(i) / (secondsPerBeat * kSampleRate);
		e.setTransportClock(clock);
		const int n = static_cast<int>(std::min(in.size() - i, static_cast<size_t>(block)));
		e.processStereo(r.left.data() + i, r.right.data() + i, n);
	}
	return r;
}

/// WHITE NOISE, uniform in -level..level, from its own xorshift (not the engine's).
std::vector<float> noise(size_t frames, float level, uint32_t seed = 12345u) {
	std::vector<float> out(frames);
	uint32_t s = seed;
	for (float& x : out) {
		s ^= s << 13;
		s ^= s >> 17;
		s ^= s << 5;
		x = level * (2.0f * static_cast<float>(s >> 8) / 16777216.0f - 1.0f);
	}
	return out;
}

/// ONE HIT: silence, then at `at` a 1 kHz burst decaying over `decay` seconds (a few milliseconds by default), then silence.
std::vector<float> hitAt(size_t frames, size_t at, float level = 0.8f, double decay = 0.002) {
	std::vector<float> out(frames, 0.0f);
	const auto span = static_cast<size_t>(std::ceil(4.17 * decay * kSampleRate)); // to about 1.5%, then cut
	for (size_t i = 0; i < span && at + i < frames; ++i) {
		const double t = static_cast<double>(i) / kSampleRate;
		out[at + i] = static_cast<float>(level * std::sin(2.0 * kPi * 1000.0 * t) * std::exp(-t / decay));
	}
	return out;
}

double power(const std::vector<float>& x, size_t from, size_t to) {
	double sum = 0.0;
	for (size_t i = from; i < to; ++i) {
		sum += static_cast<double>(x[i]) * x[i];
	}
	return sum / static_cast<double>(to - from);
}

/// ALL WET, NOTHING ADDED: the run's own sound at Mix 1, Width 0, no wobble, rumble, spin or clack.
marble::Settings allWet() {
	marble::Settings s {};
	s.mix = 1.0f;
	s.width = 0.0f;
	return s;
}

void prepared(Engine& e, const marble::Settings& s) {
	e.setTarget(s);
	e.prepare(kSampleRate);
}

std::vector<Engine::Event> eventsOf(const Engine& e) {
	std::vector<Engine::Event> out;
	const size_t n = e.eventsForTest();
	for (size_t i = n > Engine::kEventLog ? n - Engine::kEventLog : 0; i < n; ++i) {
		out.push_back(e.eventForTest(i));
	}
	return out;
}

/// THE LANDINGS ONE MARBLE MAKES, restated from the laws: (sample, level, k, gain) from its drop at `dropAt`. A marble
/// moves along its ramp from its first landing, so a ramp's landings are the closed-form train's up to where the marble
/// crosses the ramp's end, `crossings[level]` samples after the first landing (measured: a crossing is a sum of floats,
/// checked against the law within a sample on its own), and the next ramp's fall starts there.
struct Landing {
	uint64_t at = 0;
	int level = 0;
	int k = 0;
	double gain = 0.0;
};
std::vector<Landing> trainsOf(const marble::Settings& s, uint64_t dropAt, const std::vector<uint64_t>& crossings) {
	std::vector<Landing> out;
	const double fall = marble::fallSecondsOf(s.sync, s.height, s.heightBeats, 0.0);
	const double e = marble::restitutionOf(s.bounce);
	const auto fallSamples = static_cast<uint64_t>(std::llround(fall * kSampleRate));
	uint64_t t = dropAt;
	for (int level = 0; level < s.levels; ++level) {
		t += fallSamples;
		const uint64_t first = t;
		const uint64_t cross = first + crossings[static_cast<size_t>(level)];
		const double ramp = std::pow(marble::kLevelGain, level);
		// THE TRAIN'S LENGTH, restated: landing k sounds while e^k ramp >= -60 dB and the flight before it >= 15 ms
		int train = 1;
		while (std::pow(e, train) * ramp >= 1.0e-3 && 2.0 * fall * std::pow(e, train) >= 0.015) {
			++train;
		}
		for (int k = 0; k < train && t <= cross; ++k) {
			out.push_back({ t, level, k, ramp * std::pow(e, k) });
			t += static_cast<uint64_t>(std::llround(2.0 * fall * std::pow(e, k + 1) * kSampleRate));
		}
		t = cross;
	}
	return out;
}

} // namespace

//--------------------------------------------------------------------------------------------------//
// THE LAWS.                                                                                       //
//--------------------------------------------------------------------------------------------------//

TEST_CASE("the laws: restitution's span, the flights' geometric shrink, equal-power pans, the replay never passing the copy") {
	CHECK(marble::restitutionOf(0.0f) == doctest::Approx(0.30));
	CHECK(marble::restitutionOf(1.0f) == doctest::Approx(0.85));
	CHECK(marble::restitutionOf(0.5f) == doctest::Approx(0.575));
	CHECK(marble::bounceSeconds(0.2, 0.5, 0) == doctest::Approx(0.2));  // 2 x 0.2 x 0.5
	CHECK(marble::bounceSeconds(0.2, 0.5, 2) == doctest::Approx(0.05)); // 2 x 0.2 x 0.125
	for (double pan : { -1.0, -0.4, 0.0, 0.3, 1.0 }) {
		const marble::PanGains g = marble::panGains(pan);
		CHECK(g.left * g.left + g.right * g.right == doctest::Approx(1.0));
	}
	CHECK(marble::panGains(-1.0).right == doctest::Approx(0.0));
	CHECK(marble::panGains(1.0).left == doctest::Approx(0.0));
	// alternate ramps run opposite ways, so a ramp's end and the next one's start are on the same side
	CHECK(marble::acrossOf(0, 1.0) == doctest::Approx(marble::acrossOf(1, 0.0)));
	CHECK(marble::acrossOf(1, 1.0) == doctest::Approx(marble::acrossOf(2, 0.0)));
	CHECK(marble::panOf(0, 0.0, 0.5f) == doctest::Approx(-0.5));
	// the replay, faster than the copy, ends when it would catch it: rate r t = filled + t
	const double len = marble::playableSamples(4000.0, 1000.0, 2.0);
	CHECK(len == doctest::Approx(1000.0));
	CHECK(2.0 * len <= 1000.0 + len + 1e-9);
	CHECK(marble::playableSamples(4000.0, 1000.0, 0.5) == doctest::Approx(8000.0));
	CHECK(marble::playableSamples(4000.0, 4000.0, 2.0) == doctest::Approx(2000.0));
	// the synced fall is its division at the tempo, the house's fallback tempo while the host has said none
	CHECK(marble::fallSecondsOf(true, 0.0f, 9, 0.4) == doctest::Approx(0.2));  // 1/8 = half a beat
	CHECK(marble::fallSecondsOf(true, 0.0f, 9, 0.0) == doctest::Approx(0.25)); // at 120 BPM
	CHECK(marble::fallSecondsOf(false, -2.0f, 9, 0.4) == doctest::Approx(0.25));
	CHECK(marble::fallSecondsOf(false, -9.0f, 9, 0.4) == doctest::Approx(marble::kMinHeightSeconds));
	CHECK(marble::spinRate(50.0f, 3) == doctest::Approx(std::exp2(150.0 / 1200.0)));
	CHECK(marble::spinRate(100.0f, 40) == doctest::Approx(4.0)); // held at two octaves
}

//--------------------------------------------------------------------------------------------------//
// THE TRAIN.                                                                                      //
//--------------------------------------------------------------------------------------------------//

TEST_CASE("a hit drops one marble whose landings fall where and as loud as the closed form says, ramp after ramp") {
	// AT THE DEFAULTS the train is spent before the ramp is (0.49 s of bouncing on a 0.59 s ramp); AT FULL BOUNCE it is not,
	// and the ramp's end cuts it: the marble bounces off onto the ramp below mid-train.
	for (const float bounce : { 0.5f, 1.0f }) {
		CAPTURE(bounce);
		marble::Settings s = allWet();
		s.levels = 3;
		s.bounce = bounce;
		Engine e;
		prepared(e, s);
		(void)render(e, hitAt(static_cast<size_t>(8.0 * kSampleRate), 1000));
		REQUIRE(e.hitsForTest() == 1);
		REQUIRE(e.dropsForTest() == 1);
		const uint64_t dropAt = e.lastDropAtForTest();
		CHECK(dropAt >= 1000);
		CHECK(dropAt < 1010);
		const std::vector<Engine::Event> ev = eventsOf(e);
		REQUIRE(!ev.empty());

		// THE CROSSINGS, measured from the log: from a ramp's first landing to the next ramp's first, less the fall; the
		// last ramp's from the law. Each is (1 - kLandAt) of a ramp at the ramp's speed, to within a sample.
		const double fallSeconds = marble::fallSecondsOf(false, s.height, 0, 0.0);
		const auto fallSamples = static_cast<uint64_t>(std::llround(fallSeconds * kSampleRate));
		const double rollSamples = marble::rollSecondsOf(s.slope) * kSampleRate;
		const double law = (1.0 - marble::kLandAt) * rollSamples;
		std::vector<uint64_t> firsts { ev[0].at };
		for (size_t i = 1; i < ev.size(); ++i) {
			if (ev[i].level != ev[i - 1].level) {
				firsts.push_back(ev[i].at);
			}
		}
		REQUIRE(firsts.size() == 3);
		std::vector<uint64_t> crossings;
		for (size_t l = 0; l + 1 < firsts.size(); ++l) {
			crossings.push_back(firsts[l + 1] - fallSamples - firsts[l]);
			CHECK(std::fabs(static_cast<double>(crossings.back()) - law) <= 2.0); // a sum of a rising speed: within two
		}
		crossings.push_back(static_cast<uint64_t>(std::ceil(law)));

		const std::vector<Landing> want = trainsOf(s, dropAt, crossings);
		REQUIRE(ev.size() == want.size());
		for (size_t i = 0; i < want.size(); ++i) {
			CAPTURE(i);
			CHECK(ev[i].cause == Engine::Cause::Landing);
			CHECK(ev[i].at == want[i].at);
			CHECK(ev[i].level == want[i].level);
			CHECK(ev[i].k == want[i].k);
			CHECK(ev[i].gain == doctest::Approx(want[i].gain).epsilon(1e-12));
			CHECK(ev[i].rate == 1.0);
		}
		// AT FULL BOUNCE THE CUT WAS REAL: the top ramp's train is shorter than its closed form
		int topLandings = 0;
		for (const auto& x : ev) {
			topLandings += x.level == 0 ? 1 : 0;
		}
		const int closed = marble::landingsOf(fallSeconds, marble::restitutionOf(bounce), 1.0);
		CHECK((topLandings < closed) == (bounce == 1.0f));
		// every level ran its own train, and after the last ramp the marble is gone
		std::set<int> levels;
		for (const auto& x : ev) {
			levels.insert(x.level);
		}
		CHECK(levels == std::set<int> { 0, 1, 2 });
		CHECK(e.onTrackForTest() == 0);
		CHECK(e.phaseForTest(0) == Engine::Phase::Free);
	}
}

TEST_CASE("a bouncing marble moves along its ramp from its first landing") {
	marble::Settings s = allWet();
	s.levels = 1;
	s.bounce = 1.0f;
	Engine e;
	prepared(e, s);
	(void)render(e, hitAt(static_cast<size_t>(0.1 * kSampleRate), 1000));
	REQUIRE(e.phaseForTest(0) == Engine::Phase::Falling); // still in the air: it has not moved
	CHECK(e.alongForTest(0) == marble::kLandAt);
	(void)render(e, std::vector<float>(static_cast<size_t>(0.2 * kSampleRate), 0.0f));
	REQUIRE(e.phaseForTest(0) == Engine::Phase::Bouncing);
	const uint64_t first = eventsOf(e)[0].at;
	// IT ACCELERATES: n samples on (it moves from the sample after its landing), it has gone n v0 + a n (n - 1) / 2 —
	// v0 a quarter of the ramp's mean speed, a the even acceleration that crosses the ramp in its time (restated)
	const double n = static_cast<double>(static_cast<uint64_t>(0.3 * kSampleRate) - first - 1);
	const double roll = marble::rollSecondsOf(s.slope) * kSampleRate;
	const double cross = (1.0 - marble::kLandAt) * roll;
	const double v0 = 0.25 / roll;
	const double a = 2.0 * (1.0 - marble::kLandAt - v0 * cross) / (cross * cross);
	CHECK(e.alongForTest(0) == doctest::Approx(marble::kLandAt + n * v0 + a * n * (n - 1.0) / 2.0).epsilon(1e-6));
	// AND CROSSES IN THE RAMP'S TIME, ending faster than it began: at the crossing it is at 1.75 of the mean
	CHECK(v0 * cross + 0.5 * a * cross * cross == doctest::Approx(1.0 - marble::kLandAt));
	CHECK((v0 + a * cross) * roll == doctest::Approx(1.75));
	CHECK(marble::speedOf(1.0, cross, roll) == doctest::Approx(v0 + a * cross));
}

TEST_CASE("Bounce sets the train's length: low thuds and stops, high chatters through many landings") {
	// A LONG SHALLOW RAMP (Slope 0, 7.5 s) AND A SHORT FALL (0.1 s), so even the longest train is spent before the ramp is
	auto landingsAt = [](float bounce, float slope = 0.0f) {
		marble::Settings s = allWet();
		s.levels = 1;
		s.bounce = bounce;
		s.slope = slope;
		s.height = static_cast<float>(std::log2(0.1));
		Engine e;
		prepared(e, s);
		(void)render(e, hitAt(static_cast<size_t>(4.0 * kSampleRate), 1000));
		return e.eventsForTest();
	};
	const double fall = 0.1;
	CHECK(landingsAt(0.0f) == static_cast<size_t>(marble::landingsOf(fall, 0.30, 1.0)));
	CHECK(landingsAt(1.0f) == static_cast<size_t>(marble::landingsOf(fall, 0.85, 1.0)));
	CHECK(landingsAt(0.0f) <= 3);
	CHECK(landingsAt(1.0f) >= 15);
	// AND A STEEP RAMP CUTS THE LONG TRAIN: the marble is off its end (0.19 s) before the train is spent (1.1 s)
	CHECK(landingsAt(1.0f, 1.0f) < landingsAt(1.0f));
}

TEST_CASE("a landing replays the very slice the marble caught, at the landing's gain, through the attack and release") {
	marble::Settings s = allWet();
	s.levels = 1;
	s.bounce = 0.0f; // the first replay ends before the second landing, so its release is in the window
	Engine e;
	prepared(e, s);
	// A LONG TAIL, so the slice still sounds where the release shapes its end
	const std::vector<float> in = hitAt(static_cast<size_t>(2.0 * kSampleRate), 1000, 0.8f, 0.050);
	const Run r = render(e, in);
	REQUIRE(e.hitsForTest() == 1);
	const uint64_t dropAt = e.lastDropAtForTest();
	// THE SLICE is the input from the drop on, Size long
	const int len = e.sliceLengthForTest(0);
	CHECK(len == static_cast<int>(std::lround(std::exp2(marble::kSizeLog2Default) * kSampleRate)));
	for (int i = 0; i < len; ++i) {
		REQUIRE(e.sliceForTest(0, i) == in[dropAt + static_cast<size_t>(i)]);
	}
	// NOTHING BEFORE THE FIRST LANDING (all wet, and the marble still in the air)
	const std::vector<Engine::Event> ev = eventsOf(e);
	for (uint64_t i = 0; i < ev[0].at; ++i) {
		REQUIRE(r.left[i] == 0.0f);
	}
	// THE FIRST LANDING, sample by sample, until the second starts: slice x gain x envelope, centred (Width 0)
	const int attack = static_cast<int>(std::lround(marble::kAttackSeconds * kSampleRate));
	const int release = static_cast<int>(std::lround(marble::kReleaseSeconds * kSampleRate));
	const double length = ev[0].length;
	CHECK(length == static_cast<double>(len));
	REQUIRE(ev[1].at > ev[0].at + static_cast<uint64_t>(length));
	const uint64_t until = ev[0].at + static_cast<uint64_t>(length) + 16; // and silence after it
	for (uint64_t n = ev[0].at; n < until; ++n) {
		const double t = static_cast<double>(n - ev[0].at);
		const double env = std::min(1.0, (t + 1.0) / attack) * std::clamp((length - 1.0 - t) / release, 0.0, 1.0);
		const double want = in[dropAt + (n - ev[0].at)] * ev[0].gain * env;
		CAPTURE(n);
		REQUIRE(r.left[n] == doctest::Approx(want).epsilon(1e-5).scale(1e-6));
		REQUIRE(r.right[n] == doctest::Approx(want).epsilon(1e-5).scale(1e-6));
	}
}

TEST_CASE("Width pans a marble where the track has it: a ramp's start is its side, at equal power") {
	marble::Settings s = allWet();
	s.levels = 1;
	s.width = 1.0f;
	Engine e;
	prepared(e, s);
	const Run r = render(e, hitAt(static_cast<size_t>(1.0 * kSampleRate), 1000));
	const std::vector<Engine::Event> ev = eventsOf(e);
	const marble::PanGains g = marble::panGains(marble::panOf(0, marble::kLandAt, 1.0f));
	double sl = 0.0;
	double sr = 0.0;
	// UNTIL THE NEXT TICK, where the pan is still the one taken before the landing: the marble moves from there on
	const uint64_t tick = (ev[0].at / marble::kTickSamples + 1) * marble::kTickSamples;
	for (uint64_t n = ev[0].at; n < tick; ++n) {
		sl += static_cast<double>(r.left[n]) * r.left[n];
		sr += static_cast<double>(r.right[n]) * r.right[n];
	}
	CHECK(std::sqrt(sr / sl) == doctest::Approx(g.right / g.left).epsilon(1e-5));
	CHECK(g.left > 4.0 * g.right); // a hard left start
	// AND THE NEXT RAMP RUNS BACK: the marble falls off the right end and lands on the right
	marble::Settings two = s;
	two.levels = 2;
	Engine f;
	prepared(f, two);
	(void)render(f, hitAt(static_cast<size_t>(1.0 * kSampleRate), 1000)); // just after its landing on the ramp below
	CHECK(f.levelForTest(0) == 1);
	CHECK(f.panForTest(0) == doctest::Approx(marble::panOf(1, f.alongForTest(0), 1.0f)).epsilon(0.02));
	CHECK(f.panForTest(0) > 0.5);
}

TEST_CASE("Spin moves each landing's rate by its cents, counted from the drop across every ramp") {
	marble::Settings s = allWet();
	s.levels = 2;
	s.spin = 37.0f;
	s.size = static_cast<float>(marble::kSizeLog2Max); // a slice longer than the fall: the early replays start on a part-copy
	Engine e;
	prepared(e, s);
	(void)render(e, hitAt(static_cast<size_t>(6.0 * kSampleRate), 1000));
	const std::vector<Engine::Event> ev = eventsOf(e);
	REQUIRE(ev.size() > 6);
	const double slice = e.sliceLengthForTest(0);
	const uint64_t dropAt = e.lastDropAtForTest();
	for (size_t n = 0; n < ev.size(); ++n) {
		CAPTURE(n);
		CHECK(ev[n].rate == doctest::Approx(std::exp2(37.0 * static_cast<double>(n) / 1200.0)).epsilon(1e-12));
		// A FASTER REPLAY IS CUT where it would catch the copy (copied through the landing's own sample), restated:
		// rate t < filled + t, so t < filled / (rate - 1); a slower one plays the whole slice at its rate
		const double filled = std::min(slice, static_cast<double>(ev[n].at - dropAt + 1));
		double want = slice / ev[n].rate;
		if (ev[n].rate > 1.0 && filled < slice) {
			want = std::min(want, filled / (ev[n].rate - 1.0));
		}
		CHECK(ev[n].length == std::floor(want));
	}
	// THE CUT ITSELF IS A GUARD NO RUN REACHES: a replay outruns the copy only at a rate past 2 within 0.2 s of the drop,
	// twelve landings that the 15 ms floor on a flight leaves no room for. Its law is asserted in "the laws" above.
	s.spin = -37.0f;
	Engine down;
	prepared(down, s);
	(void)render(down, hitAt(static_cast<size_t>(1.0 * kSampleRate), 1000));
	CHECK(eventsOf(down)[3].rate == doctest::Approx(std::exp2(-111.0 / 1200.0)));
}

TEST_CASE("with Sync on, the fall is Height Beats at the host's tempo, so the first landing is on the beat after the drop") {
	marble::Settings s = allWet();
	s.levels = 1;
	s.sync = true;
	s.heightBeats = 12; // 1/4: one beat
	Engine e;
	prepared(e, s);
	const double spb = 60.0 / 100.0; // 100 BPM
	(void)renderClocked(e, hitAt(static_cast<size_t>(2.0 * kSampleRate), 1000), 256, spb, 0.0);
	const std::vector<Engine::Event> ev = eventsOf(e);
	REQUIRE(!ev.empty());
	CHECK(ev[0].at - e.lastDropAtForTest() == static_cast<uint64_t>(std::llround(spb * kSampleRate)));
}

//--------------------------------------------------------------------------------------------------//
// THE FEED.                                                                                       //
//--------------------------------------------------------------------------------------------------//

TEST_CASE("the clock drops a marble on every grid line of the song while the input sounds, and none on silence") {
	marble::Settings s = allWet();
	s.feedHits = false;
	s.feedClock = true;
	s.rate = 6; // 1/16: a quarter beat
	Engine e;
	prepared(e, s);
	const double spb = 0.5;
	const size_t step = static_cast<size_t>(0.25 * spb * kSampleRate); // 6000 samples
	// THE SONG STARTS between lines: the first drop is on the next line, not at the block's start
	const double start = 0.1;
	const Run r = renderClocked(e, noise(10 * step, 0.3f), 333, spb, start);
	(void)r;
	CHECK(e.dropsForTest() == 10);
	const double firstLine = std::ceil(start / 0.25) * 0.25;
	const auto lastLine = static_cast<uint64_t>(std::llround((firstLine + 9 * 0.25 - start) * spb * kSampleRate));
	CHECK(std::llabs(static_cast<long long>(e.lastDropAtForTest()) - static_cast<long long>(lastLine)) <= 1);
	// hits are not listened to on Clock
	CHECK(e.hitsForTest() >= 1);

	Engine quiet;
	prepared(quiet, s);
	(void)renderClocked(quiet, std::vector<float>(10 * step, 0.0f), 333, spb, start);
	CHECK(quiet.dropsForTest() == 0);
	CHECK(!quiet.holdsTail());

	// BOTH: the clock's drops and the hits'
	s.feedHits = true;
	s.feedClock = true;
	Engine both;
	prepared(both, s);
	std::vector<float> in = noise(4 * step, 0.01f);
	const std::vector<float> hit = hitAt(4 * step, step + step / 2);
	for (size_t i = 0; i < in.size(); ++i) {
		in[i] += hit[i];
	}
	(void)renderClocked(both, in, 256, spb, 0.0);
	CHECK(both.hitsForTest() >= 1);
	CHECK(both.dropsForTest() == 4 + both.hitsForTest());
}

TEST_CASE("the Trig drops a marble on the block where it rises, whatever the feeds are, once per rise") {
	// THE CLOCK ALONE, the input a held tone that no grid line falls on within the run: only the Trig drops anything
	marble::Settings s = allWet();
	s.feedHits = false;
	s.feedClock = true;
	s.rate = 24; // 4 bars
	Engine e;
	prepared(e, s);
	const std::vector<float> tone = noise(256, 0.2f);
	auto block = [&](float trig) {
		s.trig = trig;
		e.setTarget(s);
		std::vector<float> l = tone;
		std::vector<float> r = tone;
		e.processStereo(l.data(), r.data(), 256);
	};
	block(0.0f);
	REQUIRE(e.dropsForTest() == 1); // the clock's line at the song's start
	const uint64_t clockDrops = e.dropsForTest();
	block(0.0f);
	block(0.6f); // rises past the fire level: a drop, on this block's first sample
	CHECK(e.dropsForTest() == clockDrops + 1);
	CHECK(e.lastDropAtForTest() == 2 * 256);
	CHECK(e.trigFiresForTest() == 1);
	block(1.0f); // held high: nothing more
	block(0.3f); // fallen, but not below the re-arm level
	block(0.7f);
	CHECK(e.dropsForTest() == clockDrops + 1);
	block(0.1f); // below the re-arm level
	block(0.5f); // and up to the fire level, inclusive
	CHECK(e.dropsForTest() == clockDrops + 2);
	CHECK(e.lastDropAtForTest() == 7 * 256);
	CHECK(e.trigFiresForTest() == 2);
	// AND ON SILENCE TOO: a trigger asks for a marble, so it gets one (it carries silence, and clacks on nothing)
	marble::Settings q = allWet();
	Engine quiet;
	prepared(quiet, q);
	std::vector<float> l(256, 0.0f);
	std::vector<float> r(256, 0.0f);
	q.trig = 1.0f;
	quiet.setTarget(q);
	quiet.processStereo(l.data(), r.data(), 256);
	CHECK(quiet.dropsForTest() == 1);
	CHECK(quiet.hitsForTest() == 0);

	// EVERY FEED OFF: the hits, the clock and the notes drop nothing, the Trig drops what it always does
	marble::Settings only = allWet();
	only.feedHits = false;
	only.feedClock = false;
	only.rate = 0; // 1/64: a line every 31 ms, which the clock would drop on
	Engine t;
	prepared(t, only);
	std::vector<float> in = noise(static_cast<size_t>(0.5 * kSampleRate), 0.05f);
	const std::vector<float> h = hitAt(in.size(), 6000);
	for (size_t i = 0; i < in.size(); ++i) {
		in[i] += h[i];
	}
	(void)render(t, in);
	CHECK(t.hitsForTest() >= 1);
	CHECK(t.dropsForTest() == 0);
	only.trig = 1.0f;
	t.setTarget(only);
	(void)render(t, std::vector<float>(512, 0.1f));
	CHECK(t.dropsForTest() == 1);
}

namespace {
feathers::device::NoteEvent noteOn(uint32_t at, double velocity = 0.8) {
	feathers::device::NoteEvent e {};
	e.kind = feathers::device::NoteEvent::Kind::On;
	e.timeSamples = at;
	e.velocity = velocity;
	return e;
}
} // namespace

TEST_CASE("Notes drops a marble on every note-on, on its own sample; with Notes off a note drops nothing") {
	using NoteEvent = feathers::device::NoteEvent;
	marble::Settings s = allWet();
	s.feedHits = false;
	s.feedNotes = true;
	const auto block = [](Engine& e, int frames = 256) {
		std::vector<float> l(static_cast<size_t>(frames), 0.0f);
		std::vector<float> r = l;
		e.processStereo(l.data(), r.data(), frames);
	};
	// A HOST THAT SAYS NOTHING OF ITS TICK: a note's time is from the start of the call
	{
		Engine e;
		prepared(e, s);
		const NoteEvent one = noteOn(100);
		e.queueNotes(&one, 1);
		block(e);
		CHECK(e.dropsForTest() == 1);
		CHECK(e.lastDropAtForTest() == 100);
		// AN OFF AND A ZERO-VELOCITY ON DROP NOTHING; TWO ONS ON ONE SAMPLE ARE ONE DROP (a chord is one hit)
		NoteEvent off = noteOn(20);
		off.kind = NoteEvent::Kind::Off;
		const NoteEvent events[] = { off, noteOn(40, 0.0), noteOn(60), noteOn(60), noteOn(200) };
		e.queueNotes(events, std::size(events));
		block(e);
		CHECK(e.dropsForTest() == 3);
		CHECK(e.lastDropAtForTest() == 256 + 200);
		// ONE PAST THE CALL's END waits for the next, rebased onto its start
		const NoteEvent late = noteOn(300);
		e.queueNotes(&late, 1);
		block(e);
		CHECK(e.dropsForTest() == 3);
		block(e);
		CHECK(e.dropsForTest() == 4);
		CHECK(e.lastDropAtForTest() == 3 * 256 + (300 - 256));
	}
	// A HOST THAT CUTS ON ITS TICK: the note lands at its time less where the call starts in the tick; one before the call's
	// start was meant for a call that never ran, and is dropped, not fired late
	{
		Engine e;
		prepared(e, s);
		const NoteEvent events[] = { noteOn(10), noteOn(40) };
		e.queueNotes(events, std::size(events));
		e.setTickPhase(32);
		block(e, 32);
		CHECK(e.dropsForTest() == 1);
		CHECK(e.lastDropAtForTest() == 40 - 32);
	}
	// NOTES OFF: the note is not even queued
	{
		marble::Settings o = s;
		o.feedNotes = false;
		Engine e;
		prepared(e, o);
		const NoteEvent one = noteOn(10);
		e.queueNotes(&one, 1);
		o.feedNotes = true; // and turning Notes on after does not bring it back
		e.setTarget(o);
		block(e);
		CHECK(e.dropsForTest() == 0);
	}
}

TEST_CASE("the device's note road: a listener that passes every note on, active only while Notes is on") {
	using NoteEvent = feathers::device::NoteEvent;
	const feathers::device::NoteOps& ops = marble::kNoteOps;
	REQUIRE(marble::kDescriptor.notes == &ops);
	CHECK(ops.listensOnly);
	alignas(std::max_align_t) static unsigned char storage[1 << 20];
	REQUIRE(ops.stateBytes <= sizeof(storage));
	ops.construct(storage);
	marble::State st {};
	st.settings = allWet();
	st.settings.feedHits = false;
	const auto apply = [&] {
		const marble::Row row = marble::rowOf(st);
		ops.setFields(storage, row.data(), row.size());
	};
	apply();
	ops.prepare(storage, kSampleRate);
	CHECK_FALSE(ops.active(storage));
	st.settings.feedNotes = true;
	apply();
	CHECK(ops.active(storage));
	// EVERY EVENT LEAVES AS IT CAME
	NoteEvent off = noteOn(5);
	off.kind = NoteEvent::Kind::Off;
	off.key = 61;
	const NoteEvent in[] = { noteOn(64), off };
	NoteEvent out[4] {};
	size_t count = 0;
	ops.processNotes(storage, in, std::size(in), out, std::size(out), &count);
	REQUIRE(count == 2);
	CHECK(out[0].kind == NoteEvent::Kind::On);
	CHECK(out[0].timeSamples == 64);
	CHECK(out[1].kind == NoteEvent::Kind::Off);
	CHECK(out[1].key == 61);
	// AND THE ON DROPS A MARBLE IN THE AUDIO CALL
	std::vector<float> l(256, 0.0f);
	std::vector<float> r = l;
	marble::kAudioOps.processStereo(storage, l.data(), r.data(), 256);
	auto* engine = reinterpret_cast<Engine*>(storage); // the engine is the ops state's first member
	CHECK(engine->dropsForTest() == 1);
	CHECK(engine->lastDropAtForTest() == 64);
	ops.destruct(storage);
}

TEST_CASE("the track holds sixteen marbles: a drop with it full takes the oldest's place") {
	marble::Settings s = allWet();
	s.feedHits = false;
	s.feedClock = true;
	s.rate = 0; // 1/64
	s.levels = 6;
	s.slope = 0.0f;
	Engine e;
	prepared(e, s);
	int most = 0;
	const std::vector<float> in = noise(static_cast<size_t>(1.5 * kSampleRate), 0.3f);
	for (size_t i = 0; i < in.size(); i += 64) {
		std::vector<float> l(in.begin() + static_cast<long>(i), in.begin() + static_cast<long>(std::min(in.size(), i + 64)));
		std::vector<float> rr = l;
		e.processStereo(l.data(), rr.data(), static_cast<int>(l.size()));
		most = std::max(most, e.onTrackForTest());
	}
	CHECK(e.dropsForTest() > 40);
	CHECK(most == marble::kMarbles);
}

//--------------------------------------------------------------------------------------------------//
// THE LEVEL.                                                                                      //
//--------------------------------------------------------------------------------------------------//

TEST_CASE("the level is normalised to the marbles sounding: a pile-up is as loud as one marble, in phase or not") {
	// ONE RAMP, THE SLICE LONG: every marble replays 0.4 s of noise. ONE MARBLE (the clock's step four bars, so only its first
	// line drops) against A PILE-UP (one every 1/32, 62.5 ms: about seven sounding at once). Without Wobble every replay reads
	// the input at the same delay, so the pile-up is IN PHASE (+17 dB unnormalised, +8.5 under 1/sqrt(n)); with Wobble the
	// delays differ and it is not (+8.5 dB unnormalised).
	marble::Settings s = allWet();
	s.feedHits = false;
	s.feedClock = true;
	s.levels = 1;
	s.size = static_cast<float>(marble::kSizeLog2Max);
	s.height = static_cast<float>(marble::kHeightLog2Min);
	const std::vector<float> in = noise(static_cast<size_t>(4.0 * kSampleRate), 0.3f);

	// ONE MARBLE'S POWER over the time it sounds, first landing to the last replay's end
	s.rate = 24; // 4 bars
	Engine one;
	prepared(one, s);
	const Run a = render(one, in, in, 256);
	REQUIRE(one.dropsForTest() == 1);
	const std::vector<Engine::Event> ev = eventsOf(one);
	const auto from = static_cast<size_t>(ev.front().at);
	const auto to = static_cast<size_t>(ev.back().at + static_cast<uint64_t>(ev.back().length));
	const double single = power(a.left, from, to);

	for (const float wobble : { 0.0f, 1.0f }) {
		CAPTURE(wobble);
		marble::Settings p = s;
		p.rate = 3; // 1/32
		p.wobble = wobble;
		Engine pile;
		prepared(pile, p);
		const Run b = render(pile, in, in, 256);
		REQUIRE(pile.dropsForTest() > 50);
		const double db = 10.0 * std::log10(power(b.left, 48000, 3 * 48000 + 24000) / single);
		CAPTURE(db);
		CHECK(db > -2.0);
		CHECK(db < 2.0);
		CHECK(pile.normForTest() < 0.5); // and it was the normalisation that did it: several sounding
	}
}

//--------------------------------------------------------------------------------------------------//
// THE ADDITIONS.                                                                                  //
//--------------------------------------------------------------------------------------------------//

TEST_CASE("Rumble 0 replays nothing while rolling; raised, a rolling marble chatters at its speed and Rumble's gain") {
	marble::Settings s = allWet();
	s.levels = 2;
	Engine off;
	prepared(off, s);
	(void)render(off, hitAt(static_cast<size_t>(3.0 * kSampleRate), 1000));
	for (const auto& ev : eventsOf(off)) {
		CHECK(ev.cause == Engine::Cause::Landing);
	}
	s.rumble = 0.6f;
	Engine on;
	prepared(on, s);
	(void)render(on, hitAt(static_cast<size_t>(3.0 * kSampleRate), 1000));
	const std::vector<Engine::Event> ev = eventsOf(on);
	const double period = std::clamp(marble::rollSecondsOf(s.slope) / marble::kRumblePerRamp, marble::kMinRumbleSeconds,
	                                 marble::kMaxRumbleSeconds);
	(void)period;
	// EACH GAP FOLLOWS THE SPEED AT THE RUMBLE BEFORE IT (it quickens downhill): a ramp's length over kRumblePerRamp at that
	// speed, held within its bounds — restated from the ramp's first landing, to within two samples
	const double roll = marble::rollSecondsOf(s.slope) * kSampleRate;
	uint64_t first = 0;
	int lastLevel = -1;
	int rumbles = 0;
	double previousGap = 1.0e30;
	for (size_t i = 0; i < ev.size(); ++i) {
		if (ev[i].level != lastLevel && ev[i].cause == Engine::Cause::Landing) {
			first = ev[i].at;
			lastLevel = ev[i].level;
			previousGap = 1.0e30;
		}
		if (ev[i].cause != Engine::Cause::Rumble || i == 0) {
			continue;
		}
		++rumbles;
		CHECK(ev[i].gain == doctest::Approx(0.6 * marble::kRumbleGain * std::pow(marble::kLevelGain, ev[i].level)));
		const double t = static_cast<double>(ev[i - 1].at - first);
		const double want = std::clamp(1.0 / (marble::kRumblePerRamp * marble::speedOf(1.0, t, roll)),
		                               marble::kMinRumbleSeconds * kSampleRate, marble::kMaxRumbleSeconds * kSampleRate);
		const double gap = static_cast<double>(ev[i].at - ev[i - 1].at);
		CAPTURE(i);
		CHECK(std::fabs(gap - want) <= 2.0);
		CHECK(gap <= previousGap + 1.0); // never slower than the one before on its ramp
		previousGap = gap;
	}
	CHECK(rumbles >= 6); // and there was a roll to hear on both ramps
	// and the landings are where they were without it
	std::vector<uint64_t> a;
	std::vector<uint64_t> b;
	for (const auto& x : eventsOf(off)) {
		a.push_back(x.at);
	}
	for (const auto& x : ev) {
		if (x.cause == Engine::Cause::Landing) {
			b.push_back(x.at);
		}
	}
	CHECK(a == b);
}

TEST_CASE("Wobble 0 is exact whatever the seed; raised, the seed picks the wobble, and it stays within its reach") {
	marble::Settings s = allWet();
	s.feedHits = true;
	s.feedClock = true;
	s.bounce = 0.9f;
	const std::vector<float> in = noise(static_cast<size_t>(1.5 * kSampleRate), 0.2f);
	auto run = [&](float wobble, int seed) {
		marble::Settings t = s;
		t.wobble = wobble;
		t.seed = seed;
		Engine e;
		prepared(e, t);
		return render(e, in).left;
	};
	CHECK(run(0.0f, 1) == run(0.0f, 77));
	CHECK(run(1.0f, 1) == run(1.0f, 1));
	CHECK(run(1.0f, 1) != run(1.0f, 77));
	CHECK(run(1.0f, 1) != run(0.0f, 1));

	// THE REACH: every flight within kWobbleTime of the exact one, every landing's gain within kWobbleGain
	marble::Settings one = allWet();
	one.levels = 1;
	one.bounce = 1.0f;
	one.wobble = 1.0f;
	Engine e;
	prepared(e, one);
	(void)render(e, hitAt(static_cast<size_t>(4.0 * kSampleRate), 1000));
	const std::vector<Engine::Event> ev = eventsOf(e);
	const double fall = std::exp2(marble::kHeightLog2Default);
	const double r = marble::restitutionOf(1.0f);
	bool moved = false;
	for (size_t k = 1; k < ev.size(); ++k) {
		const double exact = 2.0 * fall * std::pow(r, static_cast<double>(k)) * kSampleRate;
		const double got = static_cast<double>(ev[k].at - ev[k - 1].at);
		CHECK(got >= exact * (1.0 - marble::kWobbleTime) - 1.0);
		CHECK(got <= exact * (1.0 + marble::kWobbleTime) + 1.0);
		const double exactGain = std::pow(r, static_cast<double>(k));
		CHECK(ev[k].gain >= exactGain * (1.0 - marble::kWobbleGain) - 1e-12);
		CHECK(ev[k].gain <= exactGain * (1.0 + marble::kWobbleGain) + 1e-12);
		moved = moved || std::fabs(got - exact) > 2.0;
	}
	CHECK(moved);
}

TEST_CASE("Clack 0 lets marbles pass through each other; raised, a marble landing on one knocks it on with a clack") {
	// TWO HITS 40 ms APART, a long train on a slow ramp: the second lands where the first is still bouncing, half a
	// marble's width on (40 ms of a 7.5 s ramp is 0.005 of it)
	marble::Settings s = allWet();
	s.levels = 1;
	s.bounce = 1.0f;
	s.slope = 0.0f;
	std::vector<float> in = hitAt(static_cast<size_t>(0.5 * kSampleRate), 1000);
	const std::vector<float> second = hitAt(in.size(), 1000 + 1920);
	for (size_t i = 0; i < in.size(); ++i) {
		in[i] += second[i];
	}
	Engine off;
	prepared(off, s);
	const Run quiet = render(off, in);
	REQUIRE(off.dropsForTest() == 2);
	CHECK(off.clacksForTest() == 0);
	CHECK(off.phaseForTest(0) == Engine::Phase::Bouncing);
	CHECK(off.phaseForTest(1) == Engine::Phase::Bouncing);

	s.clack = 1.0f;
	Engine on;
	prepared(on, s);
	const Run loud = render(on, in);
	CHECK(on.clacksForTest() == 1);
	// the resident is knocked off along the ramp; the newcomer keeps bouncing
	CHECK(on.phaseForTest(0) == Engine::Phase::Rolling);
	CHECK(on.phaseForTest(1) == Engine::Phase::Bouncing);
	CHECK(quiet.left != loud.left);

	// AND THE KNOCKED MARBLE'S TRAIN STOPPED: over the next half second, the resident lands no more, the newcomer as before
	const std::vector<float> rest(in.size(), 0.0f);
	(void)render(off, rest);
	(void)render(on, rest);
	auto landingsOf = [](const Engine& e, int slot) {
		int n = 0;
		for (const auto& ev : eventsOf(e)) {
			n += ev.slot == slot && ev.cause == Engine::Cause::Landing ? 1 : 0;
		}
		return n;
	};
	CHECK(landingsOf(on, 0) == 1);
	CHECK(landingsOf(off, 0) > 2);
	CHECK(landingsOf(on, 1) == landingsOf(off, 1));
}

TEST_CASE("marbles meet only when the one behind is the faster, bouncing or not, or when one lands on another") {
	// A BUSY RUN WITH WOBBLE, so marbles move at different speeds and meet in every combination; every meeting is checked
	// against the rule, which is the whole of what decides one.
	int checked = 0;
	int moving = 0; // meetings where a bouncing marble was moving into, or away from, a rolling one
	for (const int seed : { 1, 2, 3, 4, 5 }) {
		marble::Settings s = allWet();
		s.feedHits = false;
		s.feedClock = true;
		s.rate = 3; // 1/32
		s.levels = 2;
		s.bounce = 0.8f;
		s.slope = 0.56f; // a ramp of about a second: short enough that rolling marbles catch bouncing ones
		s.wobble = 1.0f;
		s.clack = 1.0f;
		s.seed = seed;
		Engine e;
		prepared(e, s);
		(void)render(e, noise(static_cast<size_t>(1.2 * kSampleRate), 0.3f, 777u + static_cast<uint32_t>(seed)));
		const uint64_t n = std::min<uint64_t>(e.clacksForTest(), Engine::kMeetingLog);
		for (uint64_t i = 0; i < n; ++i) {
			const Engine::Meeting& m = e.meetingForTest(i);
			CAPTURE(seed);
			CAPTURE(i);
			CHECK(std::fabs(m.xB - m.xA) < marble::kMarbleWidth);
			const bool landedOn = m.bouncingA && m.bouncingB;
			const bool behindFaster = (m.xB > m.xA && m.speedA > m.speedB) || (m.xA > m.xB && m.speedB > m.speedA);
			CHECK((landedOn || behindFaster));
			moving += (m.bouncingA != m.bouncingB) ? 1 : 0;
			++checked;
		}
	}
	CHECK(checked >= 10);
	// A ROLLER CATCHING A MARBLE STILL BOUNCING IS RARE NOW (a marble accelerates from its landing, so one that landed later
	// is slower than those ahead of it, and only Wobble's spread or a knock reverses that): counted, not required.
	MESSAGE("meetings between a bouncing and a rolling marble: " << moving << " of " << checked);
}

//--------------------------------------------------------------------------------------------------//
// THE CLACK'S MATERIALS, THE VARS AND POISSON.                                                      //
//--------------------------------------------------------------------------------------------------//

TEST_CASE("Clack Material: eight materials, each its value's parameter across its span, every one as loud as Glass's centre") {
	using K = marble::ClackKind;
	// THE PLACE TRIANGLE: 0 is the centre, ±½ the ends, and it folds back beyond — never into another material
	CHECK(marble::placeOf(K::Steel, 0.0f).position == doctest::Approx(0.5));
	CHECK(marble::placeOf(K::Steel, 0.5f).position == doctest::Approx(1.0));
	CHECK(marble::placeOf(K::Steel, -0.5f).position == doctest::Approx(0.0));
	CHECK(marble::placeOf(K::Steel, 1.0f).position == doctest::Approx(0.5));
	CHECK(marble::placeOf(K::Steel, 0.25f).position == doctest::Approx(0.75));
	CHECK(marble::placeOf(K::Steel, 517.3f).kind == K::Steel);
	// GLASS AT 0 IS THE FIRST TICK THIS DEVICE HAD: the base and kClackRatio above, half as loud, a 45 ms T60
	const marble::ClackRecipe glass = marble::clackRecipe(K::Glass, 0.0f, 2600.0, 0.0, 0.0, 48000.0);
	CHECK(glass[0].hz == doctest::Approx(2600.0));
	CHECK(glass[1].hz == doctest::Approx(2600.0 * marble::kClackRatio));
	CHECK(glass[0].amp == doctest::Approx(1.0));
	CHECK(glass[1].amp == doctest::Approx(0.5));
	CHECK(glass[2].amp == 0.0);
	CHECK(glass[0].t60 == doctest::Approx(marble::kClackT60));
	// EVERY MATERIAL, EVERY VALUE, THE SAME ENERGY (sum of a^2 T60): Clack is the loudness, the material only the colour
	const double reference = 1.0 * 1.0 * marble::kClackT60 + 0.5 * 0.5 * marble::kClackT60;
	for (int k = 0; k < static_cast<int>(marble::kClackMaterials); ++k) {
		for (const float value : { 0.0f, -0.5f, 0.3f, 0.5f, 7.9f, -44.1f }) {
			CAPTURE(k);
			CAPTURE(value);
			const marble::ClackRecipe r = marble::clackRecipe(static_cast<K>(k), value, 1000.0, 0.0, 0.0, 1.0e9);
			CHECK(marble::clackEnergy(r) == doctest::Approx(reference).epsilon(1e-9));
		}
	}
	// EACH ONE'S PARAMETER, restated at its ends: Glass's and Tin's pitch an octave either way, Steel's ring 40 .. 320 ms,
	// Chime's beat, Wood's and Stone's ring
	const auto at = [](K k, double place) { return marble::clackPartials({ k, place }, 1000.0); };
	CHECK(at(K::Glass, 0.0)[0].hz == doctest::Approx(500.0));
	CHECK(at(K::Glass, 1.0)[0].hz == doctest::Approx(2000.0));
	CHECK(at(K::Tin, 1.0)[2].hz == doctest::Approx(2000.0 * 2.14));
	CHECK(at(K::Steel, 0.0)[0].t60 == doctest::Approx(0.040));
	CHECK(at(K::Steel, 1.0)[0].t60 == doctest::Approx(0.320));
	CHECK(at(K::Chime, 0.0)[1].hz / at(K::Chime, 0.0)[0].hz == doctest::Approx(1.003));
	CHECK(at(K::Chime, 1.0)[1].hz / at(K::Chime, 1.0)[0].hz == doctest::Approx(1.053));
	CHECK(at(K::Wood, 1.0)[0].t60 > at(K::Wood, 0.0)[0].t60);
	CHECK(at(K::Stone, 0.5)[0].hz == doctest::Approx(180.0));
	CHECK(at(K::Click, 0.5)[1].amp == 0.0);
	// A PARTIAL ABOVE THE CEILING IS DROPPED
	CHECK(marble::clackRecipe(K::Tin, 0.0f, 20000.0, 0.0, 0.0, 48000.0)[2].amp == 0.0);
}

TEST_CASE("a material's value: four phi triangles colour it and a fifth sets its ramp tick, all neutral at 0") {
	// AT 0 every triangle reads its middle: no bend, and the ramp tick at half
	const marble::ClackColour none = marble::clackColour(0.0f);
	CHECK(none.bright == 0.0);
	CHECK(none.stretch == 0.0);
	CHECK(none.ring == 0.0);
	CHECK(none.tune == 0.0);
	CHECK(none.ramp == 0.5);
	// THE BANK, restated: triangle i at c x rate_i + 1/4
	const auto tri = [](double x) {
		const double f = x - std::floor(x);
		return 1.0 - std::fabs(2.0 * f - 1.0);
	};
	const double phi = 1.618033988749895;
	const double rates[] = { std::pow(phi, -0.5), std::pow(phi, 0.5), phi, std::pow(phi, 1.5) };
	for (const float c : { 0.2f, 1.0625f, 3.7f, -2.3f, 517.4f }) {
		CAPTURE(c);
		const marble::ClackColour k = marble::clackColour(c);
		const double d = static_cast<double>(c);
		CHECK(k.bright == doctest::Approx(2.0 * tri(d * rates[0] + 0.25) - 1.0).epsilon(1e-9));
		CHECK(k.stretch == doctest::Approx(2.0 * tri(d * rates[1] + 0.25) - 1.0).epsilon(1e-9));
		CHECK(k.ring == doctest::Approx(2.0 * tri(d * rates[2] + 0.25) - 1.0).epsilon(1e-9));
		CHECK(k.tune == doctest::Approx(2.0 * tri(d * rates[3] + 0.25) - 1.0).epsilon(1e-9));
		CHECK(k.ramp == doctest::Approx(tri(d / phi + 0.25)).epsilon(1e-9));
	}
	// THE BENDS ON A TICK, restated: Steel at its centre with the bank at full tilt one way
	const marble::ClackColour full { 1.0, 1.0, 1.0, 1.0, 1.0 };
	const marble::ClackRecipe plain = marble::clackPartials({ marble::ClackKind::Steel, 0.5 }, 1000.0);
	const marble::ClackRecipe bent = marble::coloured(plain, full);
	const double tune = std::exp2(marble::kClackTuneOctaves);
	CHECK(bent[0].hz == doctest::Approx(1000.0 * tune));
	CHECK(bent[1].hz == doctest::Approx(1000.0 * std::pow(2.76, 1.0 + marble::kClackStretch) * tune));
	CHECK(bent[2].amp == doctest::Approx(plain[2].amp * std::exp2(marble::kClackBrightOctaves)));
	CHECK(bent[0].amp == doctest::Approx(plain[0].amp)); // the first partial is the tick's body: never brightened
	CHECK(bent[1].t60 == doctest::Approx(plain[1].t60 * std::exp2(marble::kClackRingOctaves)));
	// THE SAME PLACE ON ANOTHER FOLD IS ANOTHER TICK, as loud (value 2 is the centre again, coloured)
	const marble::ClackRecipe at0 = marble::clackRecipe(marble::ClackKind::Glass, 0.0f, 2600.0, 0.0, 0.0, 1.0e9);
	const marble::ClackRecipe at2 = marble::clackRecipe(marble::ClackKind::Glass, 2.0f, 2600.0, 0.0, 0.0, 1.0e9);
	CHECK(marble::placeOf(marble::ClackKind::Glass, 2.0f).position == doctest::Approx(0.5));
	CHECK(at2[0].hz != doctest::Approx(at0[0].hz));
	CHECK(marble::clackEnergy(at2) == doctest::Approx(marble::clackEnergy(at0)).epsilon(1e-9));
}

namespace {

/// TWO MARBLES 40 ms APART ON A SLOW RAMP, so the second lands on the first and they clack (the Clack case's setup).
std::vector<float> twoHits() {
	std::vector<float> in = hitAt(static_cast<size_t>(0.5 * kSampleRate), 1000);
	const std::vector<float> second = hitAt(in.size(), 1000 + 1920);
	for (size_t i = 0; i < in.size(); ++i) {
		in[i] += second[i];
	}
	return in;
}

marble::Settings clacking() {
	marble::Settings s = allWet();
	s.levels = 1;
	s.bounce = 1.0f;
	s.slope = 0.0f;
	s.clack = 1.0f;
	return s;
}

double peakOfSlice(const Engine& e, int slot) {
	double peak = 0.0;
	for (int i = 0; i < e.sliceLengthForTest(slot); ++i) {
		peak = std::max(peak, static_cast<double>(std::fabs(e.sliceForTest(slot, i))));
	}
	return peak;
}

} // namespace

TEST_CASE("a tick rings the chosen material at its value: pitches, rings and amplitudes are the recipe's, meeting or ramp") {
	using K = marble::ClackKind;
	for (const auto& [kind, value] : std::initializer_list<std::pair<K, float>> {
	         { K::Glass, 0.0f }, { K::Steel, 0.3f }, { K::Bell, -1.7f }, { K::Stone, 4.2f } }) {
		CAPTURE(static_cast<int>(kind));
		CAPTURE(value);
		marble::Settings s = clacking();
		s.clackMaterial = static_cast<int>(kind);
		s.clackValues[static_cast<size_t>(kind)] = value;
		Engine e;
		prepared(e, s);
		(void)render(e, twoHits());
		REQUIRE(e.clacksForTest() == 1);
		REQUIRE(e.rampTicksForTest() >= 2); // and each marble's landing ticked against the ramp
		for (int slot = 0; slot < 2; ++slot) {
			// THE LAST TICK, whichever it was: a meeting (share 1, at pitch) or a ramp tick (lower, its share)
			const double share = e.lastTickShareForTest(slot);
			const double octaves = e.lastTickOctavesForTest(slot);
			CHECK((octaves == 0.0 || octaves == marble::kRampClackOctaves));
			const marble::ClackRecipe r =
			    marble::clackRecipe(kind, value, marble::clackHzOf(std::exp2(s.size)), octaves, 0.0, kSampleRate);
			// THE AMPLITUDE: Clack x kClackGain x the ramp's gain x how loud its slice is x the tick's share, x the partial's
			const double loud = std::min(1.0, peakOfSlice(e, slot) / 0.25);
			for (int i = 0; i < marble::kClackPartials; ++i) {
				CAPTURE(slot);
				CAPTURE(i);
				const auto q = r[static_cast<size_t>(i)];
				CHECK(e.clackStruckForTest(slot, i) == doctest::Approx(marble::kClackGain * loud * share * q.amp).epsilon(1e-9));
				if (q.amp > 0.0) {
					CHECK(e.clackHzForTest(slot, i) == doctest::Approx(q.hz).epsilon(1e-4));
					CHECK(e.clackT60ForTest(slot, i) == doctest::Approx(q.t60).epsilon(1e-3));
				}
			}
		}
	}
}

namespace {
/// TWIST's WEIGHT FOR KIND k, restated: a triangle 0..1..0 over one unit, read at value x ½ φ^(k/2 - 1) + ½.
double twistWeight(size_t k, double value) {
	const double phi = (1.0 + std::sqrt(5.0)) / 2.0;
	const double x = value * 0.5 * std::pow(phi, 0.5 * static_cast<double>(k) - 1.0) + 0.5;
	return 1.0 - std::fabs(2.0 * (x - std::floor(x)) - 1.0);
}
} // namespace

TEST_CASE("Twist's laws, restated: every kind fully in at 0, each by its own phi triangle, the marbles dealt by the golden sequence") {
	for (size_t k = 0; k < marble::kClackMaterials; ++k) {
		CAPTURE(k);
		CHECK(marble::twistWeightOf(k, 0.0f) == 1.0);
		for (const float value : { 0.37f, -1.3f, 2.9f, 41.0f }) {
			CAPTURE(value);
			CHECK(marble::twistWeightOf(k, value) == doctest::Approx(twistWeight(k, value)).epsilon(1e-9));
		}
	}
	// TURNED, THE KINDS COME APART: a combination, not all of them at once
	std::set<double> apart;
	for (size_t k = 0; k < 4; ++k) {
		apart.insert(std::round(1000.0 * marble::twistWeightOf(k, 1.3f)));
	}
	CHECK(apart.size() == 4);
	// HOW MUCH OF EACH KIND: the chosen one at Amount, the rest none; Twist every one at Amount x its weight; Amount 0 none
	const std::array<float, 4> chosen = marble::obstacleAmountsOf(static_cast<int>(marble::ObstacleKind::Bumpers), 0.6f, 9.0f);
	CHECK(chosen == std::array<float, 4> { 0.0f, 0.6f, 0.0f, 0.0f });
	const std::array<float, 4> twisted = marble::spaceAmountsOf(static_cast<int>(marble::SpaceKind::Twist), 0.6f, 1.3f);
	for (size_t k = 0; k < 4; ++k) {
		CAPTURE(k);
		CHECK(twisted[k] == doctest::Approx(0.6 * twistWeight(k, 1.3)).epsilon(1e-6));
	}
	CHECK(marble::obstacleAmountsOf(static_cast<int>(marble::ObstacleKind::Twist), 0.0f, 1.3f) == std::array<float, 4> {});
	// THE MATERIALS DEALT: marble n's golden place, n x φ^-1, against the weights end to end — at 0 the eight evenly
	// (the golden sequence's discrepancy), turned each in its weight's share
	for (const float value : { 0.0f, 1.3f, -2.2f }) {
		CAPTURE(value);
		constexpr int kMarbles = 4000;
		std::array<int, marble::kClackMaterials> count {};
		for (uint64_t n = 1; n <= kMarbles; ++n) {
			++count[static_cast<size_t>(marble::twistMaterialOf(n, value))];
		}
		double total = 0.0;
		for (size_t k = 0; k < marble::kClackMaterials; ++k) {
			total += twistWeight(k, value);
		}
		for (size_t k = 0; k < marble::kClackMaterials; ++k) {
			CAPTURE(k);
			CHECK(std::abs(count[k] - kMarbles * twistWeight(k, value) / total) <= 8.0);
		}
	}
	// THE FIRST TWO MARBLES AT 0: 0.618 x 8 is the fifth material (Click), 0.236 x 8 the second (Steel)
	CHECK(marble::twistMaterialOf(1, 0.0f) == marble::ClackKind::Click);
	CHECK(marble::twistMaterialOf(2, 0.0f) == marble::ClackKind::Steel);
	// A CHOSEN MATERIAL IS EVERY MARBLE's
	CHECK(marble::materialOf(static_cast<int>(marble::ClackKind::Bell), 2, 0.0f) == marble::ClackKind::Bell);
}

TEST_CASE("Clack Twist: each marble rings its own material, dealt at its drop, at that material's own value") {
	marble::Settings s = clacking();
	s.clackMaterial = static_cast<int>(marble::ClackKind::Twist);
	for (size_t k = 0; k < marble::kClackMaterials; ++k) {
		s.clackValues[k] = 0.37f * static_cast<float>(k) - 0.6f;
	}
	Engine e;
	prepared(e, s);
	(void)render(e, twoHits());
	REQUIRE(e.clacksForTest() == 1);
	// THE FIRST TWO MARBLES DROPPED, Click's and Steel's (above): two materials in the one meeting
	const std::array<marble::ClackKind, 2> dealt { marble::ClackKind::Click, marble::ClackKind::Steel };
	for (int slot = 0; slot < 2; ++slot) {
		CAPTURE(slot);
		REQUIRE(e.serialForTest(slot) == static_cast<uint64_t>(slot + 1));
		const marble::ClackKind kind = dealt[static_cast<size_t>(slot)];
		const float value = s.clackValues[static_cast<size_t>(kind)];
		const double octaves = e.lastTickOctavesForTest(slot);
		const marble::ClackRecipe r =
		    marble::clackRecipe(kind, value, marble::clackHzOf(std::exp2(s.size)), octaves, 0.0, kSampleRate);
		const double loud = std::min(1.0, peakOfSlice(e, slot) / 0.25);
		for (int i = 0; i < marble::kClackPartials; ++i) {
			CAPTURE(i);
			const auto q = r[static_cast<size_t>(i)];
			CHECK(e.clackStruckForTest(slot, i)
			      == doctest::Approx(marble::kClackGain * loud * e.lastTickShareForTest(slot) * q.amp).epsilon(1e-9));
			if (q.amp > 0.0) {
				CHECK(e.clackHzForTest(slot, i) == doctest::Approx(q.hz).epsilon(1e-4));
				CHECK(e.clackT60ForTest(slot, i) == doctest::Approx(q.t60).epsilon(1e-3));
			}
		}
	}
	// AND NOT VACUOUS: the two rang different partials
	CHECK(e.clackHzForTest(0, 0) != doctest::Approx(e.clackHzForTest(1, 0)).epsilon(1e-3));
}

TEST_CASE("a landing ticks against its ramp at the landing's gain and its value's ramp share; Clack 0 ticks nothing") {
	marble::Settings s = allWet();
	s.levels = 1;
	s.clack = 1.0f;
	s.clackMaterial = static_cast<int>(marble::ClackKind::Wood);
	s.clackValues[static_cast<size_t>(marble::ClackKind::Wood)] = 0.37f;
	// RENDER UP TO JUST AFTER THE SECOND LANDING, so the last tick is that landing's
	Engine probe;
	prepared(probe, s);
	(void)render(probe, hitAt(static_cast<size_t>(1.0 * kSampleRate), 1000));
	const std::vector<Engine::Event> ev = eventsOf(probe);
	REQUIRE(ev.size() >= 2);
	Engine e;
	prepared(e, s);
	(void)render(e, hitAt(static_cast<size_t>(ev[1].at + 10), 1000));
	CHECK(e.rampTicksForTest() == 2);
	CHECK(e.clacksForTest() == 0);
	const double share = marble::clackColour(0.37f).ramp;
	CHECK(e.lastTickShareForTest(0) == doctest::Approx(marble::kRampClackGain * marble::landingGain(marble::restitutionOf(s.bounce), 1) * share));
	CHECK(e.lastTickOctavesForTest(0) == marble::kRampClackOctaves);
	s.clack = 0.0f;
	Engine quiet;
	prepared(quiet, s);
	(void)render(quiet, hitAt(static_cast<size_t>(1.0 * kSampleRate), 1000));
	CHECK(quiet.rampTicksForTest() == 0);
}

TEST_CASE("Clack Var 0 gives every marble the same tick whatever the seed; raised, each its own, within its reach") {
	const auto ticks = [](float var, int seed) {
		marble::Settings s = clacking();
		s.clackVar = var;
		s.seed = seed;
		Engine e;
		prepared(e, s);
		(void)render(e, twoHits());
		REQUIRE(e.clacksForTest() == 1);
		std::array<double, 4> out { e.clackHzForTest(0, 0), e.clackHzForTest(1, 0), e.clackT60ForTest(0, 0),
			                         e.clackT60ForTest(1, 0) };
		return out;
	};
	const auto still = ticks(0.0f, 1);
	CHECK(still == ticks(0.0f, 77));
	// AT VAR 0 THE TWO MARBLES' TICKS ARE ONE PITCH — or a ramp tick's half octave apart, if one marble's last was that
	const double apart = std::fabs(std::log2(still[0] / still[1]));
	const bool alike = apart < 1e-6 || std::fabs(apart - std::fabs(marble::kRampClackOctaves)) < 1e-6;
	CHECK(alike);
	const auto varied = ticks(1.0f, 1);
	CHECK(varied == ticks(1.0f, 1));
	CHECK(varied != ticks(1.0f, 77));
	CHECK(std::fabs(std::log2(varied[0] / varied[1])) > 0.01); // the two marbles' ticks differ
	for (int m = 0; m < 2; ++m) {
		// each marble against itself at Var 0 (the same tick, meeting or ramp, at the same moment)
		const double octaves = std::log2(varied[static_cast<size_t>(m)] / still[static_cast<size_t>(m)]);
		const double ring = std::log2(varied[static_cast<size_t>(2 + m)] / still[static_cast<size_t>(2 + m)]);
		CHECK(std::fabs(octaves) <= marble::kClackVarOctaves + 1e-6);
		CHECK(std::fabs(ring) <= marble::kClackVarRing + 1e-3);
	}
}

TEST_CASE("Bounce Var 0 gives every marble the knob's springiness; raised, each its own, within its reach") {
	const auto springs = [](float var, int seed) {
		marble::Settings s = allWet();
		s.feedHits = false;
		s.feedClock = true;
		s.rate = 6; // 1/16
		s.levels = 6;
		s.slope = 0.0f;
		s.bounceVar = var;
		s.seed = seed;
		Engine e;
		prepared(e, s);
		(void)render(e, noise(static_cast<size_t>(0.9 * kSampleRate), 0.2f));
		std::vector<double> out;
		for (int slot = 0; slot < marble::kSlots; ++slot) {
			if (e.phaseForTest(slot) != Engine::Phase::Free) {
				out.push_back(e.restitutionForTest(slot));
			}
		}
		return out;
	};
	const std::vector<double> alike = springs(0.0f, 1);
	REQUIRE(alike.size() >= 6);
	for (const double r : alike) {
		CHECK(r == marble::restitutionOf(0.5f));
	}
	CHECK(alike == springs(0.0f, 99));
	const std::vector<double> own = springs(1.0f, 1);
	CHECK(own == springs(1.0f, 1));
	CHECK(own != springs(1.0f, 99));
	double lo = 1.0;
	double hi = 0.0;
	for (const double r : own) {
		CHECK(r >= marble::restitutionOf(0.0f) - 1e-12);
		CHECK(r <= marble::restitutionOf(1.0f) + 1e-12);
		lo = std::min(lo, r);
		hi = std::max(hi, r);
	}
	CHECK(hi - lo > 0.1); // and they spread
	CHECK(marble::bounceOf(0.5f, 1.0f, 1.0) == doctest::Approx(1.0));
	CHECK(marble::bounceOf(0.5f, 0.4f, -1.0) == doctest::Approx(0.3));
	CHECK(marble::bounceOf(0.5f, 0.0f, -1.0) == 0.5f);
}

TEST_CASE("Poisson drops the clock's marbles at random, Rate apart on average, off the grid; off, every drop is on it") {
	const auto dropTimes = [](bool poisson, int seed) {
		marble::Settings s = allWet();
		s.feedHits = false;
		s.feedClock = true;
		s.rate = 6; // 1/16: 6000 samples at the fallback tempo
		s.levels = 1;
		s.slope = 1.0f;
		s.poisson = poisson;
		s.seed = seed;
		Engine e;
		prepared(e, s);
		const std::vector<float> in = noise(static_cast<size_t>(12.0 * kSampleRate), 0.2f);
		std::vector<uint64_t> drops;
		uint64_t seen = 0;
		for (size_t i = 0; i < in.size(); i += 32) {
			std::vector<float> l(in.begin() + static_cast<long>(i), in.begin() + static_cast<long>(i + 32));
			std::vector<float> r = l;
			e.processStereo(l.data(), r.data(), 32);
			if (e.dropsForTest() != seen) {
				seen = e.dropsForTest();
				drops.push_back(e.lastDropAtForTest());
			}
		}
		return drops;
	};
	const std::vector<uint64_t> grid = dropTimes(false, 1);
	REQUIRE(grid.size() == 96);
	for (const uint64_t t : grid) {
		CHECK((t % 6000 <= 1 || t % 6000 == 5999)); // the free clock's beat is a sum of floats: within a sample of the line
	}
	const std::vector<uint64_t> rain = dropTimes(true, 1);
	// ON AVERAGE RATE APART: 96 expected in 12 s, a Poisson count's spread is its root (about 10): within four of them
	CAPTURE(rain.size());
	CHECK(rain.size() >= 56);
	CHECK(rain.size() <= 136);
	int offGrid = 0;
	for (const uint64_t t : rain) {
		offGrid += (t % 6000 > 32 && t % 6000 < 6000 - 32) ? 1 : 0;
	}
	CHECK(offGrid > static_cast<int>(rain.size()) / 2);
	// THE GAPS ARE EXPONENTIAL: their spread is about their mean (a grid's is 0)
	double mean = 0.0;
	double sq = 0.0;
	for (size_t i = 1; i < rain.size(); ++i) {
		const double g = static_cast<double>(rain[i] - rain[i - 1]);
		mean += g;
		sq += g * g;
	}
	mean /= static_cast<double>(rain.size() - 1);
	const double sd = std::sqrt(sq / static_cast<double>(rain.size() - 1) - mean * mean);
	CHECK(sd / mean > 0.6);
	CHECK(sd / mean < 1.4);
	// THE SEED DECIDES THEM: the same seed falls the same way
	CHECK(rain == dropTimes(true, 1));
	CHECK(rain != dropTimes(true, 2));
}

//--------------------------------------------------------------------------------------------------//
// OBSTACLES AND SPACE.                                                                              //
//--------------------------------------------------------------------------------------------------//

TEST_CASE("the obstacles' and the space's laws, restated: none of anything at Amount 0") {
	// GAPS: two holes at 0, each Amount x the widest, off the ramp's ends
	CHECK(marble::gapsOf(0, 0.0f, 0.0f).count == 0);
	for (int level = 0; level < marble::kMaxLevels; ++level) {
		const marble::Gaps g = marble::gapsOf(level, 0.0f, 0.5f);
		CHECK(g.count == 2);
		for (int j = 0; j < g.count; ++j) {
			const marble::Gap h = g.gap[static_cast<size_t>(j)];
			CHECK(h.to - h.from == doctest::Approx(0.5 * marble::kMaxGapWidth));
			CHECK(h.from >= marble::kGapFrom - 1e-12);
			CHECK(h.to <= marble::kGapTo + 1e-12);
			CHECK(marble::inGap(g, 0.5 * (h.from + h.to)));
		}
		CHECK_FALSE(marble::inGap(g, marble::kLandAt)); // a marble's landing spot is never in a hole
	}
	CHECK(marble::gapsOf(0, 0.5f, 1.0f).count == 3); // the value deals how many
	CHECK(marble::gapsOf(0, -0.5f, 1.0f).count == 1);
	// BUMPERS: the first throw Amount x (0.15 + 0.35 x ½), each next 0.6 of the last at 0
	const marble::Bumper b = marble::bumperOf(0.0f, 1.0f);
	CHECK(b.reach == doctest::Approx(0.325));
	CHECK(b.decay == doctest::Approx(0.6));
	CHECK(marble::bumpReach(b, 2) == doctest::Approx(0.325 * 0.36));
	CHECK(marble::bumperOf(0.0f, 0.0f).reach == 0.0);
	{
		// THE ROLL BACK: in its time a marble from a quarter of a 1 s ramp's mean speed, gaining speed evenly so it crosses
		// (1 - kLandAt) of the ramp in the ramp's time, covers exactly the throw (restated: v0 t + a t² / 2).
		const double roll = kSampleRate;
		const double v0 = 0.25 / roll;
		const double a = 2.0 * (1.0 - marble::kLandAt) * 0.75 / ((1.0 - marble::kLandAt) * roll * (1.0 - marble::kLandAt) * roll);
		for (const double r : { 0.325, 0.05, 0.001 }) {
			CAPTURE(r);
			const double t = marble::bumpSamplesOf(r, 1.0, roll);
			CHECK(v0 * t + 0.5 * a * t * t == doctest::Approx(r).epsilon(1e-9));
			// at twice the speed, half the distance in the same time... and a small throw is nearly r / v0: a coin's
			// geometric gaps
			CHECK(marble::bumpSamplesOf(r, 2.0, roll) < t);
		}
		CHECK(marble::bumpSamplesOf(0.001, 1.0, roll) == doctest::Approx(0.001 / v0).epsilon(0.02));
		// IT THROWS WHILE THE ROLL BACK IS A KNOCK OF ITS OWN, kMinBumpSeconds or more; never past kMaxBumps.
		int last = 0;
		while (marble::bumpThrows(b, last, 1.0, roll, kSampleRate)) {
			++last;
		}
		CHECK(marble::bumpSamplesOf(marble::bumpReach(b, last - 1), 1.0, roll) >= 0.012 * kSampleRate);
		CHECK(marble::bumpSamplesOf(marble::bumpReach(b, last), 1.0, roll) < 0.012 * kSampleRate);
		CHECK(last > 4); // a rattle, not two or three knocks
		const marble::Bumper sticky { 0.5, 0.8 };
		CHECK_FALSE(marble::bumpThrows(sticky, 48, 1.0, 1.0e9, kSampleRate)); // never past kMaxBumps
		CHECK(marble::bumpThrows(sticky, 47, 1.0, 1.0e9, kSampleRate));
		CHECK_FALSE(marble::bumpThrows(marble::Bumper {}, 0, 1.0, roll, kSampleRate));
	}
	// RAMP VAR: the knob's slope at Amount 0, each ramp within Amount x ½ of it otherwise
	for (int level = 0; level < marble::kMaxLevels; ++level) {
		CHECK(marble::rampSlopeOf(level, 0.4f, 1.3f, 0.0f) == 0.4f);
		CHECK(std::fabs(marble::rampSlopeOf(level, 0.5f, 1.3f, 1.0f) - 0.5f) <= 0.5f + 1e-6f);
	}
	CHECK(marble::rampSlopeOf(0, 0.5f, 1.3f, 1.0f) != marble::rampSlopeOf(1, 0.5f, 1.3f, 1.0f));
	// GRAVITY: floaty at 0 (an octave longer at full Amount), heavy at 1 (an octave shorter), none at Amount 0
	CHECK(marble::gravityTimeOf(0.0f, 1.0f) == doctest::Approx(2.0));
	CHECK(marble::gravityTimeOf(1.0f, 1.0f) == doctest::Approx(0.5));
	CHECK(marble::gravityTimeOf(0.7f, 0.0f) == 1.0);
	// DEPTH: the top ramp untouched; ramp L at value 0 halved 1/2 L A times and darkened 1.5 L A octaves
	CHECK(marble::depthOf(0, 0.0f, 1.0f).gain == 1.0);
	CHECK(marble::depthOf(2, 0.0f, 1.0f).gain == doctest::Approx(std::exp2(-2.0 * 0.5 * 1.0)));
	CHECK(marble::depthOf(2, 0.0f, 1.0f).hz == doctest::Approx(18000.0 * std::exp2(-2.0 * 1.5 * 1.0)));
	CHECK(marble::depthOf(3, 0.0f, 0.0f).gain == 1.0);
	// SPREAD: within Amount of the track's pan, none at 0
	CHECK(marble::spreadOf(7, 0.3f, 0.0f) == 0.0);
	CHECK(std::fabs(marble::spreadOf(7, 0.3f, 0.6f)) <= 0.6 + 1e-12);
	CHECK(marble::spreadOf(7, 0.3f, 0.6f) != marble::spreadOf(8, 0.3f, 0.6f));
	// BINAURAL: none in the middle or at Amount 0; at the side, at value 0, the far ear ¾ of the widest head (0.7 ms)
	// late and 3 octaves under 20 kHz, both with how far to the side x Amount
	CHECK(marble::binauralOf(0.0, 0.0f, 1.0f).delaySeconds == 0.0);
	CHECK(marble::binauralOf(0.0, 0.0f, 1.0f).shadowHz == doctest::Approx(20000.0));
	CHECK(marble::binauralOf(-1.0, 0.0f, 1.0f).delaySeconds == doctest::Approx(0.75 * 0.0007));
	CHECK(marble::binauralOf(1.0, 0.0f, 1.0f).shadowHz == doctest::Approx(20000.0 / 8.0));
	CHECK(marble::binauralOf(0.5, 0.0f, 0.5f).delaySeconds == doctest::Approx(0.25 * 0.75 * 0.0007));
	CHECK(marble::binauralOf(0.5, 0.0f, 0.5f).shadowHz == doctest::Approx(20000.0 * std::exp2(-0.25 * 3.0)));
	CHECK(marble::binauralOf(1.0, 0.7f, 0.0f).delaySeconds == 0.0);
	CHECK(marble::binauralOf(1.0, 0.7f, 1.0f).delaySeconds != doctest::Approx(marble::binauralOf(1.0, 0.0f, 1.0f).delaySeconds));
	// THE SIDEWAYS BOUNCE: away exactly where the golden gate (n x φ^-1 + serial x φ^-2) is under ½, so on half the
	// landings; within Amount x 0.6; none at Amount 0
	{
		const double phi = (1.0 + std::sqrt(5.0)) / 2.0;
		int away = 0;
		for (int n = 0; n < 1000; ++n) {
			CAPTURE(n);
			const double h = marble::binauralHopOf(3, n, 0.4f, 0.8f);
			const double gate = n / phi + 3.0 / (phi * phi);
			CHECK((h != 0.0) == (gate - std::floor(gate) < 0.5));
			CHECK(std::fabs(h) <= 0.8 * 0.6 + 1e-12);
			away += h != 0.0 ? 1 : 0;
		}
		CHECK(std::abs(away - 500) <= 10);
		CHECK(marble::binauralHopOf(3, 0, 0.4f, 0.0f) == 0.0);
	}
	// AND IT GLIDES THERE over the landing's decay, easing out, held after
	CHECK(marble::binauralGlideOf(0.2, 0.6, 0.0) == doctest::Approx(0.2));
	CHECK(marble::binauralGlideOf(0.2, 0.6, 0.5) == doctest::Approx(0.2 + 0.4 * 0.75));
	CHECK(marble::binauralGlideOf(0.2, 0.6, 1.0) == doctest::Approx(0.6));
	CHECK(marble::binauralGlideOf(0.2, 0.6, 3.0) == doctest::Approx(0.6));
	// ECHO: every comb within its span, the feedback within its own
	const marble::Echo e = marble::echoOf(0.8f);
	for (const double sec : e.seconds) {
		CHECK(sec >= marble::kEchoMinSeconds);
		CHECK(sec <= marble::kEchoMaxSeconds);
	}
	CHECK(e.feedback >= marble::kEchoMinFeedback);
	CHECK(e.feedback <= marble::kEchoMaxFeedback);
}

TEST_CASE("every obstacle and space at Amount 0 renders the device without them, to the bit, whatever the kind and value") {
	marble::Settings base = allWet();
	base.feedHits = true;
	base.feedClock = true;
	base.width = 1.0f;
	base.rumble = 0.5f;
	base.clack = 1.0f;
	base.levels = 3;
	const std::vector<float> in = noise(static_cast<size_t>(1.5 * kSampleRate), 0.2f);
	Engine plain;
	prepared(plain, base);
	const Run want = render(plain, in);
	for (int k = 0; k < static_cast<int>(marble::kObstacleKinds); ++k) { // Twist among them
		CAPTURE(k);
		marble::Settings s = base;
		s.obstacleKind = k;
		s.spaceKind = k;
		s.obstacleValues[static_cast<size_t>(k)] = 1.7f;
		s.spaceValues[static_cast<size_t>(k)] = -0.9f;
		Engine e;
		prepared(e, s);
		const Run got = render(e, in);
		CHECK(got.left == want.left);
		CHECK(got.right == want.right);
	}
}

TEST_CASE("Gaps: a rolling marble over a hole drops straight through, onto the ramp below at the same place across") {
	marble::Settings s = allWet();
	s.levels = 2;
	s.bounce = 0.0f; // a short train, so it is rolling by the first hole
	s.obstacleKind = static_cast<int>(marble::ObstacleKind::Gaps);
	s.obstacleAmount = 1.0f;
	Engine e;
	prepared(e, s);
	(void)render(e, hitAt(static_cast<size_t>(3.0 * kSampleRate), 1000));
	REQUIRE(e.fallThroughsForTest() >= 1);
	CHECK(marble::inGap(marble::gapsOf(0, 0.0f, 1.0f), e.lastFallFromForTest()));
	// IT REACHED THE RAMP BELOW BEFORE IT WOULD HAVE ROLLED OFF THE END
	const std::vector<Engine::Event> ev = eventsOf(e);
	uint64_t top = 0;
	uint64_t below = 0;
	for (const auto& x : ev) {
		if (x.level == 0 && x.k == 0 && top == 0) {
			top = x.at;
		}
		if (x.level == 1 && x.k == 0 && below == 0) {
			below = x.at;
		}
	}
	REQUIRE(below > top);
	const double crossing = (1.0 - marble::kLandAt) * marble::rollSecondsOf(s.slope) * kSampleRate;
	const double fall = std::exp2(marble::kHeightLog2Default) * kSampleRate;
	CHECK(static_cast<double>(below - top) < crossing + fall - 100.0);
}

TEST_CASE("Bumpers: a ramp's end throws the marble back, each throw the decay of the last, and it settles like a coin - each knock sooner and quieter, into a buzz - then falls off") {
	marble::Settings s = allWet();
	s.levels = 1;
	s.bounce = 0.0f;
	s.slope = 1.0f; // quick ramps, so the throws come soon
	s.obstacleKind = static_cast<int>(marble::ObstacleKind::Bumpers);
	s.obstacleAmount = 1.0f;
	Engine e;
	prepared(e, s);
	(void)render(e, hitAt(static_cast<size_t>(3.0 * kSampleRate), 1000));
	const marble::Bumper b = marble::bumperOf(0.0f, 1.0f);
	// THE ROLL BACK, RESTATED: from rest at the throw, the k-th sample on moves v0 + a k (the ramp's own start speed and
	// even gain), so it is back at the bumper on the first n with n v0 + a n (n - 1) / 2 >= the throw.
	const double roll = marble::rollSecondsOf(s.slope) * kSampleRate;
	const double cross = (1.0 - marble::kLandAt) * roll;
	const double v0 = 0.25 / roll;
	const double a = 2.0 * (1.0 - marble::kLandAt) * 0.75 / (cross * cross);
	const auto backAfter = [&](double r) {
		const double t = (std::sqrt(v0 * v0 + 2.0 * a * r) - v0) / a;
		return t;
	};
	// IT THROWS WHILE THE ROLL BACK IS 12 ms OR MORE.
	int expected = 0;
	while (backAfter(b.reach * std::pow(b.decay, expected)) >= 0.012 * kSampleRate) {
		++expected;
	}
	REQUIRE(expected >= 6);
	CHECK(e.bumpsForTest() == static_cast<uint64_t>(expected));
	int k = 0;
	uint64_t prev = 0;
	double prevGap = 1.0e18;
	for (const auto& x : eventsOf(e)) {
		if (x.cause != Engine::Cause::Bump) {
			continue;
		}
		CAPTURE(k);
		CHECK(x.gain == doctest::Approx(b.reach * std::pow(b.decay, k) / b.reach)); // the top ramp's gain is 1
		if (k > 0) {
			// EACH KNOCK THE ROLL BACK OVER THE LAST THROW AFTER THE ONE BEFORE, to within a sample — sooner each time
			const double gap = static_cast<double>(x.at - prev);
			CHECK(std::fabs(gap - backAfter(b.reach * std::pow(b.decay, k - 1))) <= 1.5);
			CHECK(gap < prevGap);
			prevGap = gap;
		}
		prev = x.at;
		++k;
	}
	CHECK(k == expected);
	// IT ENDS IN THE BUZZ: the last throw's roll back is 12 ms or more and the throw after it would be under, so the last
	// gap heard — the roll back over the throw before the last — is under 12 ms / decay² (each roll back about decay of
	// the one before)
	CHECK(prevGap < 0.012 * kSampleRate / (b.decay * b.decay));
	CHECK(e.onTrackForTest() == 0); // and it fell off in the end
}

TEST_CASE("Ramp Var gives each ramp its own roll; Gravity stretches every fall, and every roll, by its time") {
	marble::Settings s = allWet();
	s.levels = 6;
	s.obstacleKind = static_cast<int>(marble::ObstacleKind::RampVar);
	s.obstacleValues[static_cast<size_t>(marble::ObstacleKind::RampVar)] = 0.4f;
	s.obstacleAmount = 0.8f;
	Engine e;
	prepared(e, s);
	(void)render(e, std::vector<float>(64, 0.0f));
	for (int level = 0; level < marble::kMaxLevels; ++level) {
		CAPTURE(level);
		CHECK(e.rollSamplesForTest(level)
		      == doctest::Approx(marble::rollSecondsOf(marble::rampSlopeOf(level, s.slope, 0.4f, 0.8f)) * kSampleRate));
	}
	CHECK(e.rollSamplesForTest(0) != doctest::Approx(e.rollSamplesForTest(1)));

	marble::Settings g = allWet();
	g.levels = 1;
	g.obstacleKind = static_cast<int>(marble::ObstacleKind::Gravity);
	g.obstacleAmount = 0.7f;
	Engine h;
	prepared(h, g);
	(void)render(h, hitAt(static_cast<size_t>(0.1 * kSampleRate), 1000));
	const double time = marble::gravityTimeOf(0.0f, 0.7f);
	CHECK(h.fallForTest(0) == doctest::Approx(std::exp2(marble::kHeightLog2Default) * time));
	CHECK(h.rollSamplesForTest(0) == doctest::Approx(marble::rollSecondsOf(g.slope) * kSampleRate * time));
	(void)render(h, std::vector<float>(static_cast<size_t>(1.0 * kSampleRate), 0.0f));
	CHECK(eventsOf(h)[0].at - h.lastDropAtForTest()
	      == static_cast<uint64_t>(std::llround(std::exp2(marble::kHeightLog2Default) * time * kSampleRate)));
}

TEST_CASE("Depth makes the lower ramps quieter; Spread deals each marble its own line; Binaural lags and shadows the far ear") {
	// DEPTH: the second ramp's replays against the first's, with and without it
	const auto ratio = [](float amount) {
		marble::Settings s = allWet();
		s.levels = 2;
		s.spaceKind = static_cast<int>(marble::SpaceKind::Depth);
		s.spaceAmount = amount;
		Engine e;
		prepared(e, s);
		const Run r = render(e, hitAt(static_cast<size_t>(3.0 * kSampleRate), 1000, 0.8f, 0.05));
		const std::vector<Engine::Event> ev = eventsOf(e);
		size_t second = 0;
		while (second < ev.size() && ev[second].level == 0) {
			++second;
		}
		REQUIRE(second < ev.size());
		const auto win = static_cast<size_t>(0.03 * kSampleRate);
		const double top = power(r.left, static_cast<size_t>(ev[0].at), static_cast<size_t>(ev[0].at) + win);
		const double low = power(r.left, static_cast<size_t>(ev[second].at), static_cast<size_t>(ev[second].at) + win);
		return low / top;
	};
	const double near = ratio(0.0f);
	const double far = ratio(1.0f);
	CHECK(far < 0.6 * near); // the second ramp further away: quieter and darker together
	// SPREAD: each marble's pan is the track's plus its own line, restated
	marble::Settings s = allWet();
	s.width = 0.5f;
	s.spaceKind = static_cast<int>(marble::SpaceKind::Spread);
	s.spaceValues[static_cast<size_t>(marble::SpaceKind::Spread)] = 0.2f;
	s.spaceAmount = 0.7f;
	Engine e;
	prepared(e, s);
	(void)render(e, hitAt(static_cast<size_t>(0.1 * kSampleRate), 1000));
	CHECK(e.panForTest(0)
	      == doctest::Approx(std::clamp(marble::panOf(0, e.alongForTest(0), 0.5f) + marble::spreadOf(1, 0.2f, 0.7f), -1.0, 1.0)));
	// BINAURAL: one marble, the tick's far-ear lag and shadow its pan's (the track's and its sideways bounce), the law's
	marble::Settings b = allWet();
	b.width = 1.0f;
	b.levels = 1;
	b.size = static_cast<float>(marble::kSizeLog2Min); // a short replay, so its glide is over before the next landing
	b.spaceKind = static_cast<int>(marble::SpaceKind::Binaural);
	b.spaceAmount = 1.0f;
	Engine g;
	prepared(g, b);
	const double fall = std::exp2(marble::kHeightLog2Default);
	const size_t first = 1000 + static_cast<size_t>((fall + 0.02) * kSampleRate); // the hit at 1000, then the fall
	const std::vector<float> in = hitAt(static_cast<size_t>((3.0 * fall + 0.1) * kSampleRate), 1000, 0.8f, 0.01);
	Run out { std::vector<float>(in.begin(), in.begin() + static_cast<std::ptrdiff_t>(first)),
		      std::vector<float>(in.begin(), in.begin() + static_cast<std::ptrdiff_t>(first)) };
	for (size_t i = 0; i < first; i += 256) {
		const int n = static_cast<int>(std::min<size_t>(256, first - i));
		g.processStereo(out.left.data() + i, out.right.data() + i, n);
	}
	const std::vector<Engine::Event> landed = eventsOf(g);
	REQUIRE(landed.size() == 1);
	REQUIRE(landed[0].cause == Engine::Cause::Landing);
	// RENDERED ON past the first landing's replay (its glide) and not to the second landing
	const uint64_t glided = landed[0].at + static_cast<uint64_t>(landed[0].length) + 64;
	const double flight = 2.0 * fall * marble::restitutionOf(b.bounce);
	REQUIRE(static_cast<double>(glided - landed[0].at) < 0.9 * flight * kSampleRate);
	const size_t more = static_cast<size_t>(glided) > first ? static_cast<size_t>(glided) - first : 0;
	std::vector<float> l2(more, 0.0f);
	std::vector<float> r2(more, 0.0f);
	if (more > 0) {
		g.processStereo(l2.data(), r2.data(), static_cast<int>(more));
	}
	REQUIRE(eventsOf(g).size() == 1);
	// THE FIRST LANDING (landing 0 of drop 1: 0.382 under ½) SENT IT AWAY, and it has glided all the way
	const double hop = marble::binauralHopOf(1, 0, 0.0f, 1.0f);
	REQUIRE(hop != 0.0);
	CHECK(g.hopForTest(0) == doctest::Approx(hop));
	const double pan = std::clamp(marble::panOf(0, g.alongForTest(0), 1.0f) + hop, -1.0, 1.0);
	CHECK(g.panForTest(0) == doctest::Approx(pan).epsilon(1e-3));
	const marble::Binaural want = marble::binauralOf(g.panForTest(0), 0.0f, 1.0f);
	CHECK(g.binauralDelayForTest(0) == doctest::Approx(want.delaySeconds * kSampleRate));
	CHECK(g.shadowCoefForTest(0) == doctest::Approx(1.0 - std::exp(-2.0 * kPi * want.shadowHz / kSampleRate)));
	CHECK(g.farLeftForTest(0) == (g.panForTest(0) > 0.0));
	// AND HEARD: across the first landing's replay the far ear's copy of it comes late — the lag that best lines the two
	// ears up is on the far side, within the widest head
	const auto at = static_cast<size_t>(landed[0].at);
	const auto span = static_cast<size_t>(landed[0].length);
	REQUIRE(at + span < out.left.size());
	const int widest = static_cast<int>(std::ceil(0.0007 * kSampleRate)) + 3;
	int best = 0;
	double bestScore = -1.0;
	for (int lag = -widest; lag <= widest; ++lag) {
		double score = 0.0;
		for (size_t i = at + static_cast<size_t>(widest); i + static_cast<size_t>(widest) < at + span; ++i) {
			score += static_cast<double>(out.left[i]) * out.right[static_cast<size_t>(static_cast<long>(i) + lag)];
		}
		if (score > bestScore) {
			bestScore = score;
			best = lag;
		}
	}
	const bool rightLate = marble::panOf(0, marble::kLandAt, 1.0f) < 0.0; // on the left at its landing: the right ear far
	CAPTURE(best);
	CHECK((rightLate ? best > 0 : best < 0));
	CHECK(std::abs(best) >= 3);
}

TEST_CASE("Binaural's far ear is the near ear's sound, late by the head's time and through its shadow, to the sample") {
	// WIDTH 0, so a marble's pan is its sideways bounce alone, which holds still from its last landing's glide on: its
	// roll's rumble is then heard by the near ear as it is and by the far ear late and shadowed, by the tick's numbers.
	// Half the landings send a marble home, so the case takes the first Bounce whose last landing sent it away.
	const std::vector<float> in = hitAt(static_cast<size_t>(3.0 * kSampleRate), 1000, 0.8f, 0.01);
	Engine e;
	Run r;
	size_t from = 0;
	size_t to = 0;
	double pan = 0.0;
	for (int step = 0; step <= 20 && std::fabs(pan) <= 0.1; ++step) {
		marble::Settings s = allWet();
		s.width = 0.0f;
		s.levels = 1;
		s.bounce = 0.025f * static_cast<float>(step);
		s.rumble = 1.0f;
		s.size = static_cast<float>(marble::kSizeLog2Min);
		s.spaceKind = static_cast<int>(marble::SpaceKind::Binaural);
		s.spaceAmount = 1.0f;
		s.spaceValues[static_cast<size_t>(marble::SpaceKind::Binaural)] = 0.318f; // a dark shadow: 4 octaves at the side
		prepared(e, s);
		r = Run { in, in };
		// RENDERED UNTIL IT ROLLS, then a window of the roll, its last landing's glide long over
		size_t done = 0;
		while (done < in.size() && e.phaseForTest(0) != Engine::Phase::Rolling) {
			const int n = static_cast<int>(std::min<size_t>(256, in.size() - done));
			e.processStereo(r.left.data() + done, r.right.data() + done, n);
			done += static_cast<size_t>(n);
		}
		REQUIRE(e.phaseForTest(0) == Engine::Phase::Rolling);
		uint64_t lastLanding = 0;
		double glide = 0.0;
		for (const auto& x : eventsOf(e)) {
			if (x.cause == Engine::Cause::Landing) {
				lastLanding = x.at;
				glide = x.length;
			}
		}
		from = std::max(done, static_cast<size_t>(lastLanding + static_cast<uint64_t>(glide))) + 2000;
		to = from + static_cast<size_t>(0.25 * kSampleRate);
		REQUIRE(to < in.size());
		e.processStereo(r.left.data() + done, r.right.data() + done, static_cast<int>(to - done));
		REQUIRE(e.phaseForTest(0) == Engine::Phase::Rolling);
		pan = e.panForTest(0);
	}
	REQUIRE(std::fabs(pan) > 0.1);
	REQUIRE(e.binauralDelayForTest(0) > 1.0);
	// THE NEAR EAR's SOUND, back through its gain; the far ear's restated: a line read the lag back, between two samples,
	// then the one-pole shadow
	const bool farLeft = e.farLeftForTest(0);
	CHECK(farLeft == (pan > 0.0));
	const marble::PanGains g = marble::panGains(pan);
	const double nearGain = std::sqrt(2.0) * (farLeft ? g.right : g.left);
	const double farGain = std::sqrt(2.0) * (farLeft ? g.left : g.right);
	const std::vector<float>& nearOut = farLeft ? r.right : r.left;
	const std::vector<float>& farOut = farLeft ? r.left : r.right;
	const double lag = e.binauralDelayForTest(0);
	const double coef = e.shadowCoefForTest(0);
	const auto whole = static_cast<size_t>(lag);
	const double fr = lag - static_cast<double>(whole);
	double state = 0.0;
	double peak = 0.0;
	double worst = 0.0;
	double plain = 0.0; // the far ear against the near one without the shadow: not vacuous
	const size_t warm = from - 1500; // the shadow's state from here is the window's, to well under the tolerance
	for (size_t i = warm; i < to; ++i) {
		const double near0 = nearOut[i - whole] / nearGain;
		const double near1 = nearOut[i - whole - 1] / nearGain;
		const double late = near0 * (1.0 - fr) + near1 * fr;
		state += (late - state) * coef;
		if (i >= from) {
			peak = std::max(peak, std::fabs(static_cast<double>(farOut[i])));
			worst = std::max(worst, std::fabs(farOut[i] - farGain * state));
			plain = std::max(plain, std::fabs(farOut[i] - farGain * late));
		}
	}
	REQUIRE(peak > 1.0e-3);
	CAPTURE(peak);
	CHECK(worst <= 1.0e-4 * peak + 1.0e-6);
	CHECK(plain > 0.05 * peak);
}

TEST_CASE("Binaural switched off at any moment of a marble's run leaves no far ear ringing: the tail still reaches exact silence") {
	marble::Settings s = allWet();
	s.width = 1.0f;
	s.levels = 1;
	s.bounce = 0.6f;
	s.rumble = 0.5f;
	s.spaceKind = static_cast<int>(marble::SpaceKind::Binaural);
	s.spaceAmount = 1.0f;
	s.spaceValues[static_cast<size_t>(marble::SpaceKind::Binaural)] = 0.318f;
	const std::vector<float> hit = hitAt(static_cast<size_t>(2.0 * kSampleRate), 1000, 0.8f, 0.01);
	const std::vector<float> quiet(static_cast<size_t>(6.0 * kSampleRate), 0.0f);
	for (size_t off = 2000; off < hit.size(); off += 2111) {
		CAPTURE(off);
		Engine e;
		prepared(e, s);
		Run a { std::vector<float>(hit.begin(), hit.begin() + static_cast<std::ptrdiff_t>(off)),
			    std::vector<float>(hit.begin(), hit.begin() + static_cast<std::ptrdiff_t>(off)) };
		e.processStereo(a.left.data(), a.right.data(), static_cast<int>(off));
		marble::Settings o = s;
		o.spaceAmount = 0.0f;
		e.setTarget(o);
		std::vector<float> rest(hit.begin() + static_cast<std::ptrdiff_t>(off), hit.end());
		rest.insert(rest.end(), quiet.begin(), quiet.end());
		const Run tail = render(e, rest);
		CHECK_FALSE(e.holdsTail());
		bool silent = true;
		for (size_t i = tail.left.size() - 4800; i < tail.left.size(); ++i) {
			silent = silent && tail.left[i] == 0.0f && tail.right[i] == 0.0f;
		}
		CHECK(silent);
	}
}

TEST_CASE("Echo rings the marbles in a short room of combs the value sizes, and the room's tail reaches exact silence") {
	marble::Settings s = allWet();
	s.levels = 1;
	s.spaceKind = static_cast<int>(marble::SpaceKind::Echo);
	s.spaceValues[static_cast<size_t>(marble::SpaceKind::Echo)] = 0.33f;
	s.spaceAmount = 1.0f;
	Engine e;
	prepared(e, s);
	const Run r = render(e, hitAt(static_cast<size_t>(1.0 * kSampleRate), 1000));
	const marble::Echo want = marble::echoOf(0.33f);
	for (size_t i = 0; i < want.seconds.size(); ++i) {
		CAPTURE(i);
		CHECK(e.echoLengthsForTest()[i] == static_cast<int>(std::lround(want.seconds[i] * kSampleRate)));
	}
	// THE ROOM IS HEARD: more after the last replay than without it
	marble::Settings dry = s;
	dry.spaceAmount = 0.0f;
	Engine d;
	prepared(d, dry);
	const Run rd = render(d, hitAt(static_cast<size_t>(1.0 * kSampleRate), 1000));
	const auto from = static_cast<size_t>(eventsOf(e).back().at + static_cast<uint64_t>(eventsOf(e).back().length));
	CHECK(power(r.left, from, from + 2400) > 10.0 * power(rd.left, from, from + 2400) + 1e-12);
	const Run tail = render(e, std::vector<float>(static_cast<size_t>(6.0 * kSampleRate), 0.0f));
	CHECK(!e.holdsTail());
	for (size_t i = tail.left.size() - 4800; i < tail.left.size(); ++i) {
		REQUIRE(tail.left[i] == 0.0f);
		REQUIRE(tail.right[i] == 0.0f);
	}
}

TEST_CASE("Obstacle and Space Twist: every kind at once, each at Amount x its weight and shaped by its own value") {
	using O = marble::ObstacleKind;
	using S = marble::SpaceKind;
	constexpr float kTwist = 0.7f;
	const auto weight = [&](auto k) { return twistWeight(static_cast<size_t>(k), kTwist); };
	// NEITHER NONE NOR ALL, so a Twist that ignored its weights, or any kind, would be seen
	for (size_t k = 0; k < 4; ++k) {
		CAPTURE(k);
		REQUIRE(twistWeight(k, kTwist) > 0.05);
		REQUIRE(twistWeight(k, kTwist) < 0.95);
	}
	// RAMP VAR AND GRAVITY TOGETHER: every ramp's roll its own slope's, stretched by gravity's time
	marble::Settings s = allWet();
	s.levels = 6;
	s.obstacleKind = static_cast<int>(O::Twist);
	s.obstacleAmount = 0.8f;
	s.obstacleValues[static_cast<size_t>(O::RampVar)] = 0.4f;
	s.obstacleValues[static_cast<size_t>(O::Gravity)] = 0.3f;
	s.obstacleValues[static_cast<size_t>(O::Twist)] = kTwist;
	Engine e;
	prepared(e, s);
	(void)render(e, std::vector<float>(64, 0.0f));
	const double time = marble::gravityTimeOf(0.3f, static_cast<float>(0.8 * weight(O::Gravity)));
	for (int level = 0; level < marble::kMaxLevels; ++level) {
		CAPTURE(level);
		const float slope = marble::rampSlopeOf(level, s.slope, 0.4f, static_cast<float>(0.8 * weight(O::RampVar)));
		CHECK(e.rollSamplesForTest(level) == doctest::Approx(marble::rollSecondsOf(slope) * kSampleRate * time).epsilon(1e-6));
	}
	// GAPS AMONG THEM: a marble dropped through one of the holes Twist's share of Amount makes
	marble::Settings g = allWet();
	g.levels = 2;
	g.bounce = 0.0f;
	g.obstacleKind = static_cast<int>(O::Twist);
	g.obstacleAmount = 1.0f;
	g.obstacleValues[static_cast<size_t>(O::Twist)] = kTwist;
	Engine h;
	prepared(h, g);
	(void)render(h, hitAt(static_cast<size_t>(4.0 * kSampleRate), 1000));
	REQUIRE(h.fallThroughsForTest() >= 1);
	CHECK(marble::inGap(marble::gapsOf(0, 0.0f, static_cast<float>(weight(O::Gaps))), h.lastFallFromForTest()));
	for (int level = 0; level < 2; ++level) {
		CAPTURE(level);
		const marble::Gaps want = marble::gapsOf(level, 0.0f, static_cast<float>(weight(O::Gaps)));
		const marble::Gaps& got = h.gapsForTest(level);
		REQUIRE(got.count == want.count);
		for (int j = 0; j < want.count; ++j) {
			CHECK(got.gap[static_cast<size_t>(j)].from == doctest::Approx(want.gap[static_cast<size_t>(j)].from).epsilon(1e-9));
			CHECK(got.gap[static_cast<size_t>(j)].to == doctest::Approx(want.gap[static_cast<size_t>(j)].to).epsilon(1e-9));
		}
	}

	// THE SPACES: Depth's gains, Spread's line and Echo's room each at its share, each its own value
	marble::Settings p = allWet();
	p.width = 0.5f;
	p.spaceKind = static_cast<int>(S::Twist);
	p.spaceAmount = 0.9f;
	p.spaceValues[static_cast<size_t>(S::Depth)] = 0.2f;
	p.spaceValues[static_cast<size_t>(S::Spread)] = -0.4f;
	p.spaceValues[static_cast<size_t>(S::Echo)] = 1.1f;
	p.spaceValues[static_cast<size_t>(S::Twist)] = kTwist;
	Engine q;
	prepared(q, p);
	(void)render(q, hitAt(static_cast<size_t>(0.1 * kSampleRate), 1000));
	for (int level = 0; level < marble::kMaxLevels; ++level) {
		CAPTURE(level);
		CHECK(q.depthGainForTest(level)
		      == doctest::Approx(marble::depthOf(level, 0.2f, static_cast<float>(0.9 * weight(S::Depth))).gain).epsilon(1e-6));
	}
	CHECK(q.depthGainForTest(2) < 1.0);
	CHECK(q.panForTest(0)
	      == doctest::Approx(std::clamp(marble::panOf(0, q.alongForTest(0), 0.5f)
	                                        + marble::spreadOf(1, -0.4f, static_cast<float>(0.9 * weight(S::Spread))),
	                                    -1.0, 1.0))
	             .epsilon(1e-6));
	const marble::Echo room = marble::echoOf(1.1f);
	for (size_t i = 0; i < room.seconds.size(); ++i) {
		CAPTURE(i);
		CHECK(q.echoLengthsForTest()[i] == static_cast<int>(std::lround(room.seconds[i] * kSampleRate)));
	}
	// BINAURAL AMONG THEM: the far ear's lag at its share, from the marble's pan
	marble::Settings d = allWet();
	d.width = 1.0f;
	d.spaceKind = static_cast<int>(S::Twist);
	d.spaceAmount = 1.0f;
	d.spaceValues[static_cast<size_t>(S::Twist)] = kTwist;
	Engine f;
	prepared(f, d);
	(void)render(f, hitAt(static_cast<size_t>(0.1 * kSampleRate), 1000)); // still falling: no landing, no sideways bounce
	REQUIRE(std::fabs(f.panForTest(0)) > 0.3);
	CHECK(f.binauralDelayForTest(0)
	      == doctest::Approx(marble::binauralOf(f.panForTest(0), 0.0f, static_cast<float>(weight(S::Binaural))).delaySeconds
	                         * kSampleRate));
	CHECK(f.binauralDelayForTest(0) > 1.0);
}

TEST_CASE("Mix 0 is the dry signal to the bit, whatever the marbles do") {
	marble::Settings s {};
	s.mix = 0.0f;
	s.hpWet = 8.0f; // the crossover in the road too: at Mix 0 its split of the dry must not be what comes out
	s.subThru = true;
	s.feedHits = true;
	s.feedClock = true;
	s.rumble = 1.0f;
	s.clack = 1.0f;
	s.wobble = 1.0f;
	Engine e;
	prepared(e, s);
	const std::vector<float> in = noise(48000, 0.4f);
	const Run r = render(e, in, in, 128);
	CHECK(r.left == in);
	CHECK(r.right == in);
}

TEST_CASE("the render is the same in any partition of the blocks, everything on") {
	marble::Settings s = allWet();
	s.feedHits = true;
	s.feedClock = true;
	s.width = 1.0f;
	s.rumble = 0.7f;
	s.clack = 1.0f;
	s.wobble = 0.6f;
	s.spin = 23.0f;
	s.bounce = 0.8f;
	s.hpWet = 8.0f;
	s.subThru = true;
	s.mix = 0.6f;
	std::vector<float> in = noise(static_cast<size_t>(2.0 * kSampleRate), 0.05f);
	for (size_t at : { 2000u, 9000u, 15000u, 33000u, 40000u, 61000u }) {
		const std::vector<float> h = hitAt(in.size(), at);
		for (size_t i = 0; i < in.size(); ++i) {
			in[i] += h[i];
		}
	}
	auto run = [&](int block) {
		Engine e;
		prepared(e, s);
		return render(e, in, in, block);
	};
	const Run a = run(1);
	const Run b = run(37);
	const Run c = run(4096);
	CHECK(a.left == b.left);
	CHECK(a.right == b.right);
	CHECK(a.left == c.left);
	CHECK(a.right == c.right);
}

//--------------------------------------------------------------------------------------------------//
// THE END.                                                                                        //
//--------------------------------------------------------------------------------------------------//

TEST_CASE("the tail reaches exact silence when the last marble settles, and then the run says it holds none") {
	marble::Settings s = allWet();
	s.levels = 2;
	s.clack = 1.0f;
	s.rumble = 0.5f;
	s.hpWet = 8.0f;
	Engine e;
	prepared(e, s);
	(void)render(e, hitAt(static_cast<size_t>(0.2 * kSampleRate), 1000));
	CHECK(e.holdsTail());
	// THE RUN'S LENGTH, restated: two falls, two trains, one roll, the last roll, the last replay and the HP's quiet
	const double fall = std::exp2(marble::kHeightLog2Default);
	const double r = marble::restitutionOf(s.bounce);
	double total = 0.0;
	for (int level = 0; level < 2; ++level) {
		total += fall;
		const int train = marble::landingsOf(fall, r, marble::rampGain(level));
		for (int k = 0; k + 1 < train; ++k) {
			total += marble::bounceSeconds(fall, r, k);
		}
		total += marble::rollSecondsOf(s.slope);
	}
	total += std::exp2(marble::kSizeLog2Default) + 0.25 + 0.1;
	const Run tail = render(e, std::vector<float>(static_cast<size_t>(total * kSampleRate), 0.0f));
	CHECK(!e.holdsTail());
	const size_t lastBlock = tail.left.size() - 4800;
	for (size_t i = lastBlock; i < tail.left.size(); ++i) {
		REQUIRE(tail.left[i] == 0.0f);
		REQUIRE(tail.right[i] == 0.0f);
	}
}

TEST_CASE("a NaN or Inf input sample is silence to the run: what comes after is finite and the tail still ends") {
	marble::Settings s = allWet();
	s.feedHits = true;
	s.feedClock = true;
	s.hpWet = 8.0f;
	s.subThru = true;
	s.levels = 1;
	Engine e;
	prepared(e, s);
	std::vector<float> inL = noise(4800, 0.3f);
	std::vector<float> inR = inL;
	inL[1000] = std::numeric_limits<float>::quiet_NaN();
	inR[2000] = std::numeric_limits<float>::infinity();
	const Run r = render(e, inL, inR, 256);
	for (size_t i = 0; i < r.left.size(); ++i) {
		REQUIRE(std::isfinite(r.left[i]));
		REQUIRE(std::isfinite(r.right[i]));
	}
	const Run tail = render(e, std::vector<float>(static_cast<size_t>(8.0 * kSampleRate), 0.0f));
	CHECK(tail.left.back() == 0.0f);
	CHECK(!e.holdsTail());
}

TEST_CASE("reset forgets the marbles and the clock, as if just switched on") {
	marble::Settings s = allWet();
	s.feedHits = true;
	s.feedClock = true;
	Engine e;
	prepared(e, s);
	(void)render(e, noise(24000, 0.3f));
	REQUIRE(e.dropsForTest() > 0);
	// a Trig held high across the reset: a fresh device has risen from nothing, so it fires — and so must this one
	s.trig = 1.0f;
	e.setTarget(s);
	(void)render(e, std::vector<float>(256, 0.0f));
	REQUIRE(e.trigFiresForTest() == 1);
	e.reset();
	CHECK(e.trigFiresForTest() == 0);
	CHECK(e.dropsForTest() == 0);
	CHECK(e.onTrackForTest() == 0);
	CHECK(!e.holdsTail());
	const std::vector<float> in = noise(24000, 0.3f, 999u);
	Engine fresh;
	prepared(fresh, s);
	CHECK(render(e, in).left == render(fresh, in).left);
	CHECK(e.trigFiresForTest() == 1);
	CHECK(fresh.trigFiresForTest() == 1);
}

TEST_CASE("the mono road renders the stereo road's mid") {
	marble::Settings s = allWet();
	s.width = 1.0f;
	s.feedHits = true;
	s.feedClock = true;
	const std::vector<float> in = noise(24000, 0.3f);
	Engine st;
	prepared(st, s);
	const Run r = render(st, in);
	Engine mo;
	prepared(mo, s);
	std::vector<float> m = in;
	for (size_t i = 0; i < m.size(); i += 256) {
		mo.processMono(m.data() + i, static_cast<int>(std::min<size_t>(256, m.size() - i)));
	}
	for (size_t i = 0; i < m.size(); ++i) {
		// THE SAME SUM BY TWO ROADS, to float rounding of the output (a millionth of full scale)
		REQUIRE(m[i] == doctest::Approx(0.5 * (r.left[i] + r.right[i])).epsilon(1e-6).scale(1.0));
	}
}
