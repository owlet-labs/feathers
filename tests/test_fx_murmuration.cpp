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

#include "fx/murmuration/murmuration.h"
#include "fx/murmuration/murmuration_types.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <vector>

// MURMURATION — every claim is a value: the laws against restatements written from their descriptions, a gathered
// flock giving back exactly the input delayed, the predator's hits counted, the flock seeded and deterministic in
// any partition and across a reload, Roost holding the buffer, and the tail reaching exact silence.

namespace mur = feathers::fx::murmuration;

namespace {

constexpr double kSampleRate = 48000.0;
constexpr double kPi = 3.14159265358979323846;

mur::Settings quiet() {
	mur::Settings s {};
	s.fear = 0.0f; // no kicks: the flock is left to its own motion
	return s;
}

std::vector<float> sine(size_t frames, double hz, float level, size_t lead = 0) {
	std::vector<float> out(frames, 0.0f);
	for (size_t i = lead; i < frames; ++i) {
		out[i] = static_cast<float>(level * std::sin(2.0 * kPi * hz * static_cast<double>(i - lead) / kSampleRate));
	}
	return out;
}

/// A RUN THROUGH ONE ENGINE in blocks of `block` (the last one short), stereo: left = in, right = rightIn or silence.
struct Run {
	std::vector<float> left;
	std::vector<float> right;
};
Run render(mur::Murmuration& e, const std::vector<float>& in, int block, const std::vector<float>* rightIn = nullptr) {
	Run r { in, rightIn != nullptr ? *rightIn : std::vector<float>(in.size(), 0.0f) };
	for (size_t i = 0; i < in.size(); i += static_cast<size_t>(block)) {
		const int n = static_cast<int>(std::min(in.size() - i, static_cast<size_t>(block)));
		e.processStereo(r.left.data() + i, r.right.data() + i, n);
	}
	return r;
}

/// SETTLE A FLOCK: run silence so the birds do what their settings make them do with nothing to scatter them.
void settle(mur::Murmuration& e, double seconds) {
	std::vector<float> silence(static_cast<size_t>(seconds * kSampleRate), 0.0f);
	(void)render(e, silence, 256);
}

} // namespace

//--------------------------------------------------------------------------------------------------//
// THE LAWS.                                                                                          //
//--------------------------------------------------------------------------------------------------//

TEST_CASE("the pan law is unity at the centre on both sides and silences the far side at the edge") {
	CHECK(mur::panGains(0.0f, 1.0f).left == 1.0f);
	CHECK(mur::panGains(0.0f, 1.0f).right == 1.0f);
	CHECK(mur::panGains(-1.0f, 1.0f).left == 1.0f);
	CHECK(mur::panGains(-1.0f, 1.0f).right == 0.0f);
	CHECK(mur::panGains(1.0f, 1.0f).left == 0.0f);
	CHECK(mur::panGains(1.0f, 1.0f).right == 1.0f);
	// Halfway right at half Wingspan is a quarter of the way: the far side keeps three quarters.
	CHECK(mur::panGains(0.5f, 0.5f).left == doctest::Approx(0.75));
	// Wingspan 0 collapses the whole flock to the centre.
	CHECK(mur::panGains(1.0f, 0.0f).left == 1.0f);
	CHECK(mur::panGains(1.0f, 0.0f).right == 1.0f);
}

TEST_CASE("height is pitch, distance in depth is delay, and a pitched-up grain reads ahead by what its pitch needs") {
	// ±1 at full Altitude is ±12 semitones: an octave either way.
	CHECK(mur::pitchRatio(1.0f, 1.0f) == doctest::Approx(2.0));
	CHECK(mur::pitchRatio(-1.0f, 1.0f) == doctest::Approx(0.5));
	CHECK(mur::pitchRatio(0.0f, 1.0f) == 1.0);
	CHECK(mur::pitchRatio(0.5f, 0.5f) == doctest::Approx(std::exp2(3.0 / 12.0)));
	// THE READ-AHEAD: none at unity or below; an octave up starts a whole grain back, so it ends on the newest sample.
	CHECK(mur::readAheadSeconds(1.0) == 0.0);
	CHECK(mur::readAheadSeconds(0.5) == 0.0);
	CHECK(mur::readAheadSeconds(2.0) == doctest::Approx(mur::kGrainSeconds));
	// Depth: the centre is no delay; distance from it either way adds up to the full depth at the cube's walls; and a
	// pitched bird adds its own read-ahead on top.
	CHECK(mur::delaySeconds(0.0f, 0.0f, 1.0f, 1.0f) == 0.0);
	CHECK(mur::delaySeconds(0.0f, 1.0f, 1.0f, 0.0f) == doctest::Approx(mur::kMaxDepthSeconds));
	CHECK(mur::delaySeconds(0.0f, -1.0f, 1.0f, 0.0f) == doctest::Approx(mur::kMaxDepthSeconds));
	CHECK(mur::delaySeconds(0.0f, -0.5f, 0.5f, 0.0f) == doctest::Approx(0.25 * mur::kMaxDepthSeconds));
	CHECK(mur::delaySeconds(1.0f, 0.0f, 0.0f, 1.0f) == doctest::Approx(mur::kGrainSeconds));
	CHECK(mur::delaySeconds(-1.0f, 0.0f, 0.0f, 1.0f) == 0.0);
	// AND THE LONGEST LAG FITS THE BUFFER: an octave-up grain at full depth, or an octave-down one drifting half a grain.
	const double longest = std::max(mur::delaySeconds(1.0f, 1.0f, 1.0f, 1.0f), mur::delaySeconds(-1.0f, 1.0f, 1.0f, 1.0f) + 0.5 * mur::kGrainSeconds);
	CHECK(longest < mur::kBufferSeconds);
}

TEST_CASE("the regroup knob's bottom means no time at all, and the spring settles in about the time") {
	const auto& d = mur::kParamDescs[static_cast<size_t>(mur::Param::Regroup)];
	CHECK(mur::regroupSeconds(static_cast<float>(d.min)) == 0.0);
	CHECK(mur::springFor(0.0) == 0.0);
	CHECK(mur::regroupSeconds(static_cast<float>(d.def)) == doctest::Approx(0.6).epsilon(1e-5));
	CHECK(mur::regroupSeconds(static_cast<float>(d.max)) == doctest::Approx(4.0).epsilon(1e-5));
	CHECK(mur::springFor(0.5) == doctest::Approx(8.0));
}

TEST_CASE("the birds' grain windows, evenly staggered, sum to exactly half the flock at every sample") {
	// THE RESTATEMENT: a periodic Hann written out, summed over N copies started L/N apart, for every flock size.
	for (int birds = mur::kMinBirds; birds <= mur::kMaxBirds; ++birds) {
		CAPTURE(birds);
		const int length = mur::grainSamples(kSampleRate, birds);
		REQUIRE(length % birds == 0);
		CHECK(std::fabs(static_cast<double>(length) / kSampleRate - mur::kGrainSeconds) < static_cast<double>(birds) / kSampleRate);
		const int spacing = length / birds;
		for (int n = 0; n < length; n += 7) {
			double sum = 0.0;
			for (int k = 0; k < birds; ++k) {
				const int phase = (n + k * spacing) % length;
				sum += 0.5 - 0.5 * std::cos(2.0 * kPi * phase / length);
				CHECK(mur::grainWindow(phase, length) == doctest::Approx(0.5 - 0.5 * std::cos(2.0 * kPi * phase / length)));
			}
			CHECK(sum == doctest::Approx(0.5 * birds).epsilon(1e-9));
		}
	}
}

TEST_CASE("the row round-trips every control, and an absent field lands at its declared default") {
	mur::State state {};
	mur::setValueOf(&state, mur::Param::Flock, 9.0f);
	mur::setValueOf(&state, mur::Param::Cohesion, 0.25f);
	mur::setValueOf(&state, mur::Param::Roost, 1.0f);
	mur::setValueOf(&state, mur::Param::Seed, 4242.0f);
	const mur::Row row = mur::rowOf(state);
	CHECK(row[static_cast<size_t>(mur::Param::Flock)] == 9.0f);
	CHECK(row[static_cast<size_t>(mur::Param::Cohesion)] == doctest::Approx(0.25));
	CHECK(row[static_cast<size_t>(mur::Param::Roost)] == 1.0f);
	CHECK(row[static_cast<size_t>(mur::Param::Seed)] == 4242.0f);
	const mur::State back = mur::stateOf(row, row.size());
	CHECK(back == state);
	// A short row: every absent field is the DECLARED DEFAULT, not zero.
	const mur::State partial = mur::stateOf(row, 1);
	CHECK(partial.settings.flock == 16);
	CHECK(partial.settings.mix == doctest::Approx(mur::kParamDescs[static_cast<size_t>(mur::Param::Mix)].def));
	// Out of range clamps: a flock cannot be asked for more birds than it has.
	mur::setValueOf(&state, mur::Param::Flock, 500.0f);
	CHECK(state.settings.flock == mur::kMaxBirds);
}

//--------------------------------------------------------------------------------------------------//
// THE GATHERED FLOCK IS THE INPUT, DELAYED — the claim the design rests on.                          //
//--------------------------------------------------------------------------------------------------//

TEST_CASE("a gathered flock gives back exactly the input, so any Mix of it is the dry signal") {
	// Cohesion 1, no Fear, and time to gather: every bird ends exactly at the centre (the snap), so every grain reads the
	// newest sample at unity pitch and pan, and the windows sum to one — whatever Altitude, Wingspan and Depth say.
	for (const float altitude : { 0.0f, 0.6f }) {
		CAPTURE(altitude);
		mur::Settings s = quiet();
		s.cohesion = 1.0f;
		s.altitude = altitude;
		s.mix = 1.0f;
		s.wingspan = 1.0f;
		s.depth = 1.0f;
		mur::Murmuration e;
		e.prepare(kSampleRate);
		e.setTarget(s);
		settle(e, 6.0);
		for (int k = 0; k < e.birdCount(); ++k) {
			const auto& b = e.birdsForTest()[static_cast<size_t>(k)];
			for (size_t a = 0; a < 3; ++a) {
				REQUIRE(b.pos[a] == 0.0f);
			}
		}
		const std::vector<float> in = sine(static_cast<size_t>(0.5 * kSampleRate), 330.0, 0.5f);
		const std::vector<float> inR = sine(in.size(), 517.0, 0.3f);
		const Run out = render(e, in, 256, &inR);
		for (size_t i = 0; i < in.size(); ++i) {
			CHECK(out.left[i] == doctest::Approx(in[i]).epsilon(1e-5).scale(1e-6));
			CHECK(out.right[i] == doctest::Approx(inR[i]).epsilon(1e-5).scale(1e-6));
		}
	}
}

TEST_CASE("Mix 0 is the dry signal to the bit, whatever the flock is doing") {
	mur::Settings s {};
	s.mix = 0.0f;
	s.cohesion = 0.0f;
	s.fear = 1.0f;
	mur::Murmuration e;
	e.prepare(kSampleRate);
	e.setTarget(s);
	const std::vector<float> in = sine(static_cast<size_t>(0.4 * kSampleRate), 220.0, 0.6f);
	const Run out = render(e, in, 128, &in);
	for (size_t i = 0; i < in.size(); ++i) {
		CHECK(out.left[i] == in[i]);
		CHECK(out.right[i] == in[i]);
	}
}

//--------------------------------------------------------------------------------------------------//
// THE PREDATOR.                                                                                      //
//--------------------------------------------------------------------------------------------------//

TEST_CASE("the predator counts one hit per burst, not one per cycle of a held tone") {
	mur::Murmuration e;
	e.prepare(kSampleRate);
	e.setTarget(quiet());
	// THREE BURSTS of a 120 Hz tone, 100 ms on and 250 ms off: three hits, not one per cycle.
	std::vector<float> in(static_cast<size_t>(1.2 * kSampleRate), 0.0f);
	for (int b = 0; b < 3; ++b) {
		const auto start = static_cast<size_t>((0.05 + 0.35 * b) * kSampleRate);
		for (size_t i = 0; i < static_cast<size_t>(0.1 * kSampleRate); ++i) {
			in[start + i] = static_cast<float>(0.5 * std::sin(2.0 * kPi * 120.0 * static_cast<double>(i) / kSampleRate));
		}
	}
	(void)render(e, in, 256);
	CHECK(e.hitsForTest() == 3);

	// A HELD TONE is one hit: its onset, and nothing after.
	mur::Murmuration held;
	held.prepare(kSampleRate);
	held.setTarget(quiet());
	(void)render(held, sine(static_cast<size_t>(2.0 * kSampleRate), 55.0, 0.5f, 480), 256);
	CHECK(held.hitsForTest() == 1);
}

TEST_CASE("a hit scatters a gathered flock by Fear, and Regroup brings it home") {
	mur::Settings s {};
	s.cohesion = 1.0f;
	s.fear = 1.0f;
	s.regroup = static_cast<float>(std::log2(0.2));
	mur::Murmuration e;
	e.prepare(kSampleRate);
	e.setTarget(s);
	settle(e, 4.0);
	const auto spread = [&] {
		float worst = 0.0f;
		for (int k = 0; k < e.birdCount(); ++k) {
			for (const float p : e.birdsForTest()[static_cast<size_t>(k)].pos) {
				worst = std::max(worst, std::fabs(p));
			}
		}
		return worst;
	};
	REQUIRE(spread() == 0.0f);
	// One click: a single sample of full level, then silence.
	std::vector<float> click(static_cast<size_t>(0.05 * kSampleRate), 0.0f);
	click[10] = 0.9f;
	(void)render(e, click, 64);
	REQUIRE(e.hitsForTest() == 1);
	CHECK(spread() > 0.2f); // scattered: 50 ms after a full-Fear kick the birds are well away from home
	// FIVE REGROUP TIMES LATER they are home again.
	settle(e, 5.0 * 0.2 + 0.5);
	CHECK(spread() < 0.01f);

	// AND FEAR 0 DOES NOTHING: the same click leaves a gathered flock exactly where it was.
	mur::Settings calm = s;
	calm.fear = 0.0f;
	mur::Murmuration c;
	c.prepare(kSampleRate);
	c.setTarget(calm);
	settle(c, 4.0);
	(void)render(c, click, 64);
	REQUIRE(c.hitsForTest() == 1);
	for (int k = 0; k < c.birdCount(); ++k) {
		for (const float p : c.birdsForTest()[static_cast<size_t>(k)].pos) {
			CHECK(p == 0.0f);
		}
	}
}

TEST_CASE("Regroup at its bottom holds the flock home: hits and wandering move nothing") {
	mur::Settings s {};
	s.cohesion = 0.0f; // the loosest flock, which would otherwise wander
	s.fear = 1.0f;
	s.regroup = static_cast<float>(mur::kParamDescs[static_cast<size_t>(mur::Param::Regroup)].min);
	mur::Murmuration e;
	e.prepare(kSampleRate);
	e.setTarget(s);
	std::vector<float> clicks(static_cast<size_t>(1.0 * kSampleRate), 0.0f);
	for (size_t i = 100; i < clicks.size(); i += 9600) {
		clicks[i] = 0.9f;
	}
	(void)render(e, clicks, 256);
	CHECK(e.hitsForTest() >= 4);
	for (int k = 0; k < e.birdCount(); ++k) {
		for (const float p : e.birdsForTest()[static_cast<size_t>(k)].pos) {
			CHECK(p == 0.0f);
		}
	}
}

//--------------------------------------------------------------------------------------------------//
// DETERMINISM — partition, seed and reload.                                                          //
//--------------------------------------------------------------------------------------------------//

TEST_CASE("the same samples in any partition are the same samples out") {
	mur::Settings s {};
	s.cohesion = 0.3f;
	s.fear = 0.8f;
	s.altitude = 0.5f;
	s.depth = 0.6f;
	std::vector<float> in = sine(static_cast<size_t>(1.0 * kSampleRate), 180.0, 0.4f, 300);
	for (size_t i = 24000; i < in.size(); i += 6000) {
		in[i] = 0.95f; // hits to scatter the flock mid-stream
	}
	const auto runWith = [&](int block) {
		mur::Murmuration e;
		e.prepare(kSampleRate);
		e.setTarget(s);
		return render(e, in, block, &in);
	};
	const Run ref = runWith(256);
	for (const int block : { 1, 7, 64, 333, 1024 }) {
		CAPTURE(block);
		const Run other = runWith(block);
		CHECK(other.left == ref.left);
		CHECK(other.right == ref.right);
	}
}

TEST_CASE("a seed is a flock: the same seed replays it after a reload, another seed is another flock") {
	mur::Settings s {};
	s.cohesion = 0.2f;
	s.seed = 77;
	const std::vector<float> in = sine(static_cast<size_t>(0.6 * kSampleRate), 260.0, 0.4f, 100);
	// THE RELOAD SHAPE (CLAUDE.md): capture the row, load it into a fresh instance, compare.
	const mur::Row saved = mur::rowOf(mur::State { s });
	const auto play = [&](const mur::Settings& settings) {
		mur::Murmuration e;
		e.prepare(kSampleRate);
		e.setTarget(settings);
		return render(e, in, 256, &in);
	};
	const Run first = play(s);
	const Run reloaded = play(mur::stateOf(saved, saved.size()).settings);
	CHECK(first.left == reloaded.left);
	CHECK(first.right == reloaded.right);
	// AND A RESET replays it too: the stream is re-seeded, not continued.
	mur::Murmuration e;
	e.prepare(kSampleRate);
	e.setTarget(s);
	(void)render(e, in, 256, &in);
	e.reset();
	const Run again = render(e, in, 256, &in);
	CHECK(again.left == first.left);

	mur::Settings other = s;
	other.seed = 78;
	const Run different = play(other);
	CHECK(different.left != first.left);
}

//--------------------------------------------------------------------------------------------------//
// ROOST, THE TAIL, AND THE ROADS.                                                                    //
//--------------------------------------------------------------------------------------------------//

TEST_CASE("the tail reaches exact silence once the buffer has played out, and Roost holds it instead") {
	mur::Settings s {};
	s.cohesion = 0.0f;
	s.fear = 1.0f;
	s.altitude = 1.0f;
	s.depth = 1.0f;
	s.mix = 1.0f;
	const std::vector<float> burst = sine(static_cast<size_t>(0.3 * kSampleRate), 200.0, 0.7f);
	std::vector<float> silence(static_cast<size_t>(1.0 * kSampleRate), 0.0f);

	mur::Murmuration e;
	e.prepare(kSampleRate);
	e.setTarget(s);
	(void)render(e, burst, 256, &burst);
	const Run tail = render(e, silence, 256);
	// The longest lag is under kBufferSeconds: past it, every grain reads zeros and the output is exactly zero.
	for (size_t i = static_cast<size_t>(mur::kBufferSeconds * kSampleRate); i < tail.left.size(); ++i) {
		CHECK(tail.left[i] == 0.0f);
		CHECK(tail.right[i] == 0.0f);
	}

	// ROOST: the same burst, then Roost on and the same silence — the flock keeps playing what it holds.
	mur::Murmuration r;
	r.prepare(kSampleRate);
	r.setTarget(s);
	(void)render(r, burst, 256, &burst);
	mur::Settings roosted = s;
	roosted.roost = true;
	r.setTarget(roosted);
	const Run held = render(r, silence, 256);
	double late = 0.0;
	for (size_t i = held.left.size() / 2; i < held.left.size(); ++i) {
		late = std::max(late, static_cast<double>(std::fabs(held.left[i])));
	}
	CHECK(late > 0.05); // a second later, still sounding
}

TEST_CASE("the mono road is the stereo road's left channel, sample for sample") {
	mur::Settings s {};
	s.cohesion = 0.1f;
	s.fear = 1.0f;
	s.altitude = 0.7f;
	std::vector<float> in = sine(static_cast<size_t>(0.5 * kSampleRate), 150.0, 0.5f, 200);
	in[9000] = 0.9f;

	mur::Murmuration stereo;
	stereo.prepare(kSampleRate);
	stereo.setTarget(s);
	const Run st = render(stereo, in, 256); // right channel silent

	mur::Murmuration mono;
	mono.prepare(kSampleRate);
	mono.setTarget(s);
	std::vector<float> m = in;
	for (size_t i = 0; i < m.size(); i += 256) {
		mono.processMono(m.data() + i, static_cast<int>(std::min<size_t>(256, m.size() - i)));
	}
	CHECK(m == st.left);
}

TEST_CASE("a non-finite input sample becomes silence and does not latch; output never exceeds the input's peak") {
	mur::Settings s {};
	s.cohesion = 0.0f;
	s.fear = 1.0f;
	s.altitude = 1.0f;
	s.wingspan = 1.0f;
	s.depth = 1.0f;
	s.mix = 1.0f;
	s.flock = mur::kMaxBirds;
	std::vector<float> in = sine(static_cast<size_t>(0.8 * kSampleRate), 97.0, 0.8f);
	in[1000] = std::numeric_limits<float>::quiet_NaN();
	in[1001] = std::numeric_limits<float>::infinity();
	mur::Murmuration e;
	e.prepare(kSampleRate);
	e.setTarget(s);
	const Run out = render(e, in, 256, &in);
	// THE BOUND: each grain's pan gain is at most 1 and the windows sum to N/2, scaled by 2/N, so the cloud can never be
	// louder than the loudest sample it reads.
	for (size_t i = 0; i < in.size(); ++i) {
		CHECK(std::isfinite(out.left[i]));
		CHECK(std::fabs(out.left[i]) <= 0.8f + 1e-4f);
		CHECK(std::fabs(out.right[i]) <= 0.8f + 1e-4f);
	}
}
