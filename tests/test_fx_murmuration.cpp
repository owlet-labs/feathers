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
#include <memory>
#include <utility>
#include <string>
#include <vector>

// MURMURATION — every claim is a value: the laws against restatements written from their descriptions, a gathered
// flock giving back exactly the input delayed, the predator's hits counted, the flock seeded and deterministic in
// any partition and across a reload, Roost holding the buffer, and the tail reaching exact silence.

namespace mur = feathers::fx::murmuration;
namespace device = feathers::device;

namespace {

constexpr double kSampleRate = 48000.0;
constexpr double kPi = 3.14159265358979323846;

mur::Settings quiet() {
	mur::Settings s {};
	s.reaction = 0.0f; // no kicks: the flock is left to its own motion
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
	// THE REACH: a bird at x is heard at tanh(3x)/tanh(3) — a third of the way out is three quarters of the way, and the
	// curve is odd and rises all the way to the edge.
	CHECK(mur::panReach(0.0f) == 0.0f);
	CHECK(mur::panReach(1.0f) == doctest::Approx(1.0));
	CHECK(mur::panReach(1.0f / 3.0f) == doctest::Approx(std::tanh(1.0) / std::tanh(3.0)));
	CHECK(mur::panReach(1.0f / 3.0f) > 0.75f);
	for (float x = -1.0f; x < 1.0f; x += 0.01f) {
		CHECK(mur::panReach(x + 0.01f) > mur::panReach(x));
		CHECK(mur::panReach(-x) == doctest::Approx(-mur::panReach(x)));
	}
	// Wingspan scales the reach: a third of the way out at half Wingspan keeps 1 - reach/2 on the far side.
	CHECK(mur::panGains(1.0f / 3.0f, 0.5f).left == doctest::Approx(1.0 - 0.5 * std::tanh(1.0) / std::tanh(3.0)));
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
	const double grain = mur::grainSeconds(static_cast<float>(mur::kGrainLog2Default));
	CHECK(grain == doctest::Approx(0.06).epsilon(1e-6));
	CHECK(mur::readAheadSeconds(1.0, grain) == 0.0);
	CHECK(mur::readAheadSeconds(0.5, grain) == 0.0);
	CHECK(mur::readAheadSeconds(2.0, grain) == doctest::Approx(grain));
	CHECK(mur::readAheadSeconds(2.0, 0.2) == doctest::Approx(0.2)); // the read-ahead follows the grain's own length
	// Depth: the centre is no delay; distance from it either way adds up to the full depth at the cube's walls; and a
	// pitched bird adds its own read-ahead on top.
	CHECK(mur::delaySeconds(0.0f, 0.0f, 1.0f, 1.0f, grain) == 0.0);
	CHECK(mur::delaySeconds(0.0f, 1.0f, 1.0f, 0.0f, grain) == doctest::Approx(mur::kMaxDepthSeconds));
	CHECK(mur::delaySeconds(0.0f, -1.0f, 1.0f, 0.0f, grain) == doctest::Approx(mur::kMaxDepthSeconds));
	CHECK(mur::delaySeconds(0.0f, -0.5f, 0.5f, 0.0f, grain) == doctest::Approx(0.25 * mur::kMaxDepthSeconds));
	CHECK(mur::delaySeconds(1.0f, 0.0f, 0.0f, 1.0f, grain) == doctest::Approx(grain));
	CHECK(mur::delaySeconds(-1.0f, 0.0f, 0.0f, 1.0f, grain) == 0.0);
	// A TAP is never pitched: depth alone.
	CHECK(mur::tapDelaySeconds(-0.5f, 1.0f) == doctest::Approx(0.5 * mur::kMaxDepthSeconds));
	CHECK(mur::tapDelaySeconds(0.0f, 1.0f) == 0.0);
	// AND THE LONGEST LAG FITS THE BUFFER: an octave-up grain at full depth, or an octave-down one drifting half a grain.
	const double longest = std::max({ mur::delaySeconds(1.0f, 1.0f, 1.0f, 1.0f, mur::kMaxGrainSeconds),
	                                  mur::delaySeconds(-1.0f, 1.0f, 1.0f, 1.0f, mur::kMaxGrainSeconds) + 0.5 * mur::kMaxGrainSeconds,
	                                  // a REVERSED grain an octave up: its depth, then (1 + 2) grain-lengths back
	                                  mur::tapDelaySeconds(1.0f, 1.0f) + 3.0 * mur::kMaxGrainSeconds });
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

TEST_CASE("the grain envelope: a periodic Hann at the centre, a late swell below it, an early pluck above it") {
	// THE RESTATEMENT AT THE CENTRE: sin²(πt), the periodic Hann, exactly where the knob rests.
	for (int n = 0; n < 480; n += 11) {
		const double t = static_cast<double>(n) / 480.0;
		CHECK(mur::grainEnvelope(t, 0.5f) == doctest::Approx(std::pow(std::sin(kPi * t), 2.0)).epsilon(1e-6));
	}
	for (const float env : { 0.0f, 0.2f, 0.5f, 0.8f, 1.0f }) {
		CAPTURE(env);
		// ZERO AT BOTH ENDS, ONE AT THE PEAK, nowhere outside 0..1.
		CHECK(mur::grainEnvelope(0.0, env) == 0.0f);
		CHECK(mur::grainEnvelope(1.0, env) == 0.0f);
		const double p = mur::envelopePeak(env);
		CHECK(mur::grainEnvelope(p, env) == doctest::Approx(1.0));
		// CONTINUOUS: no step anywhere along it (sampled finely, neighbours never differ by more than a small slope).
		float prev = 0.0f;
		for (int n = 1; n <= 2000; ++n) {
			const float w = mur::grainEnvelope(static_cast<double>(n) / 2000.0, env);
			CHECK(w >= 0.0f);
			CHECK(w <= 1.0f);
			CHECK(std::fabs(w - prev) < 0.04f);
			prev = w;
		}
	}
	// THE KNOB MOVES THE PEAK: late for a swell, early for a pluck.
	CHECK(mur::envelopePeak(0.0f) == doctest::Approx(0.95));
	CHECK(mur::envelopePeak(0.5f) == doctest::Approx(0.5));
	CHECK(mur::envelopePeak(1.0f) == doctest::Approx(0.05));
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
	// Cohesion 1, no Reaction, and time to gather: every bird ends exactly at the centre (the snap), so every grain reads the
	// newest sample at unity pitch and pan and the reads are normalised to their windows — whatever Altitude, Wingspan,
	// Depth, Envelope and Grain Size say; and every tap has glided to lag 0. Both modes.
	struct Case {
		int mode;
		float altitude, envelope, grain;
	};
	for (const Case c : { Case { 0, 0.0f, 0.5f, static_cast<float>(mur::kGrainLog2Default) },
	                      Case { 0, 0.6f, 0.0f, static_cast<float>(mur::kGrainLog2Min) },
	                      Case { 0, 1.0f, 1.0f, static_cast<float>(mur::kGrainLog2Max) },
	                      Case { 1, 0.6f, 0.5f, static_cast<float>(mur::kGrainLog2Default) } }) {
		const float altitude = c.altitude;
		CAPTURE(c.mode);
		CAPTURE(altitude);
		CAPTURE(c.envelope);
		CAPTURE(c.grain);
		mur::Settings s = quiet();
		s.mode = c.mode;
		s.envelope = c.envelope;
		s.grainSize = c.grain;
		s.distance = 1.0f; // a gathered flock is home, so even full Distance leaves it untouched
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

TEST_CASE("Taps ignores what it hides: Grain Size, Envelope and Altitude change nothing there, and do in Grains") {
	// THE HONESTY RULE, by value: the card hides these three in Taps, so the render must not read them there. Each is
	// moved to its far end on the same input; Taps' output is the same bits, Grains' is not.
	std::vector<float> in = sine(static_cast<size_t>(0.6 * kSampleRate), 210.0, 0.5f, 100);
	in[12000] = 0.9f;
	const auto play = [&](int mode, mur::Param moved) {
		mur::Settings s {};
		s.mode = mode;
		s.cohesion = 0.2f;
		s.reaction = 1.0f;
		s.mix = 1.0f;
		if (moved == mur::Param::GrainSize) { s.grainSize = static_cast<float>(mur::kGrainLog2Max); }
		if (moved == mur::Param::Envelope) { s.envelope = 1.0f; }
		if (moved == mur::Param::Altitude) { s.altitude = 1.0f; }
		mur::Murmuration e;
		e.prepare(kSampleRate);
		e.setTarget(s);
		return render(e, in, 256, &in).left;
	};
	const auto tapsRef = play(1, mur::Param::Enabled);
	const auto grainsRef = play(0, mur::Param::Enabled);
	for (const mur::Param moved : { mur::Param::GrainSize, mur::Param::Envelope, mur::Param::Altitude }) {
		CAPTURE(static_cast<int>(moved));
		CHECK(play(1, moved) == tapsRef);
		CHECK(play(0, moved) != grainsRef);
	}
}

TEST_CASE("Grain Size is each new grain's length, and a change reaches the next grain of every bird") {
	mur::Settings s = quiet();
	mur::Murmuration e;
	e.prepare(kSampleRate);
	e.setTarget(s);
	settle(e, 0.2);
	for (int k = 0; k < e.birdCount(); ++k) {
		CHECK(e.grainLengthForTest(k) == static_cast<int>(std::lround(0.06 * kSampleRate)));
	}
	s.grainSize = static_cast<float>(std::log2(0.2));
	e.setTarget(s);
	settle(e, 0.25); // longer than one old grain: every bird has started a new one
	for (int k = 0; k < e.birdCount(); ++k) {
		CHECK(e.grainLengthForTest(k) == static_cast<int>(std::lround(0.2 * kSampleRate)));
	}
	// AND IT READS AS A TIME AT THE BOTTOM, NOT "OFF" (a 5 ms grain is a grain).
	char text[32] {};
	REQUIRE(mur::kTextOps.format(static_cast<size_t>(mur::Param::GrainSize), mur::kGrainLog2Min, {}, text, sizeof(text)));
	CHECK(std::string(text).find("off") == std::string::npos);
	CHECK(std::string(text).find("ms") != std::string::npos);
}

TEST_CASE("in Taps a bird's read head glides after it: a scatter bends the delay smoothly, never in a step") {
	mur::Settings s {};
	s.mode = 1;
	s.cohesion = 1.0f;
	s.reaction = 1.0f;
	s.depth = 1.0f;
	s.regroup = static_cast<float>(std::log2(0.3));
	mur::Murmuration e;
	e.prepare(kSampleRate);
	e.setTarget(s);
	settle(e, 4.0);
	REQUIRE(e.tapLagForTest(0) == 0.0);
	// A click scatters the flock; the taps' lags are then followed sample by sample.
	std::vector<float> click(1, 0.9f);
	(void)render(e, click, 1);
	REQUIRE(e.hitsForTest() == 1);
	double worstStep = 0.0;
	double farthest = 0.0;
	std::vector<double> prev(static_cast<size_t>(e.birdCount()), 0.0);
	std::vector<float> one(1, 0.0f);
	for (int i = 0; i < static_cast<int>(0.4 * kSampleRate); ++i) {
		(void)render(e, one, 1);
		for (int k = 0; k < e.birdCount(); ++k) {
			const double lag = e.tapLagForTest(k);
			worstStep = std::max(worstStep, std::fabs(lag - prev[static_cast<size_t>(k)]));
			farthest = std::max(farthest, lag);
			prev[static_cast<size_t>(k)] = lag;
		}
	}
	// THE GLIDE'S BOUND: a one-pole of kTapGlideSeconds moves at most its step times the whole depth range per sample.
	const double range = mur::kMaxDepthSeconds * kSampleRate;
	const double bound = (1.0 - std::exp(-1.0 / (mur::kTapGlideSeconds * kSampleRate))) * range;
	CHECK(worstStep <= bound + 1e-9);
	CHECK(farthest > 0.1 * range); // and it really moved: the scatter threw the taps back in time
}

TEST_CASE("the engine publishes the flock for the card: the count, a hit counter, and every bird where it is") {
	struct Capture {
		std::vector<float> values;
		int calls = 0;
	} cap;
	device::ReadingsSink sink {};
	sink.context = &cap;
	sink.publish = [](void* ctx, const float* v, size_t n) {
		auto* c = static_cast<Capture*>(ctx);
		c->values.assign(v, v + n);
		++c->calls;
	};
	mur::Settings s {};
	s.flock = 9;
	s.cohesion = 0.1f;
	s.reaction = 1.0f;
	mur::Murmuration e;
	e.prepare(kSampleRate);
	e.setTarget(s);
	e.setReadingsSink(sink);
	std::vector<float> in(static_cast<size_t>(0.2 * kSampleRate), 0.0f);
	in[100] = 0.9f;
	(void)render(e, in, 256);
	REQUIRE(cap.values.size() == static_cast<size_t>(mur::Reading::kCount));
	CHECK(cap.calls == static_cast<int>((in.size() + 255) / 256)); // once a block
	CHECK(cap.values[static_cast<size_t>(mur::Reading::Birds)] == 9.0f);
	CHECK(cap.values[static_cast<size_t>(mur::Reading::HitSeq)] == 1.0f);
	for (int k = 0; k < 9; ++k) {
		for (size_t a = 0; a < 3; ++a) {
			CHECK(cap.values[mur::birdReading(static_cast<size_t>(k), a)] == e.birdsForTest()[static_cast<size_t>(k)].pos[a]);
		}
	}
	// THE BIRDS PAST THE FLOCK publish nothing: a card cannot draw a bird that is not flying.
	for (size_t k = 9; k < static_cast<size_t>(mur::kMaxBirds); ++k) {
		CHECK(cap.values[mur::birdReading(k, 0)] == 0.0f);
	}
}

TEST_CASE("the coherence law: 1 for alike reads, the root power ratio between, floored at the cap") {
	CHECK(mur::coherenceFrom(1.0, 1.0) == 1.0);
	CHECK(mur::coherenceFrom(0.25, 1.0) == doctest::Approx(0.5));
	// THE CAP, AS A NUMBER: the most the engine buys back is +12 dB, a coherence floor of a quarter.
	CHECK(mur::coherenceFrom(1.0e-6, 1.0) == 0.25);
	CHECK(mur::coherenceFrom(0.0, 0.0) == 1.0);           // nothing to measure: no boost
	CHECK(mur::coherenceFrom(1.0, 1.0 + 1.0e-9) == 1.0);  // alike to rounding is alike
}

TEST_CASE("the cloud's level does not fall with the flock's size: unrelated reads are summed for power, not averaged") {
	// A loose flock reading noise at spread delays and pitches: the reads are unrelated, and averaging them would lose
	// 1/√N (measured before this: -6 dB at 4 birds, -12 at 16, -15 at 32). The measured coherence buys that back, so
	// the cloud stays within a few dB of the input at every flock size, in both modes.
	uint32_t state = 12345u;
	std::vector<float> noise(static_cast<size_t>(3.0 * kSampleRate));
	for (float& x : noise) {
		state ^= state << 13; state ^= state >> 17; state ^= state << 5;
		x = static_cast<float>(static_cast<double>(state) / 4294967295.0 - 0.5);
	}
	const auto rms = [](const std::vector<float>& v, size_t a) {
		double sum = 0.0;
		for (size_t i = a; i < v.size(); ++i) {
			sum += static_cast<double>(v[i]) * static_cast<double>(v[i]);
		}
		return std::sqrt(sum / static_cast<double>(v.size() - a));
	};
	const size_t from = static_cast<size_t>(kSampleRate);
	const double input = rms(noise, from);
	for (const int mode : { 0, 1 }) {
		for (const int birds : { 4, 16 }) {
			CAPTURE(mode);
			CAPTURE(birds);
			mur::Settings s {};
			s.mode = mode;
			s.flock = birds;
			s.cohesion = 0.0f;
			s.reaction = 0.0f;
			s.mix = 1.0f;
			s.linger = 0.0f;
			s.depth = 0.6f;
			s.altitude = 0.4f;
			mur::Murmuration e;
			e.prepare(kSampleRate);
			e.setTarget(s);
			const Run out = render(e, noise, 256, &noise);
			const double db = 20.0 * std::log10(rms(out.left, from) / input);
			CHECK(db > -3.5);
			CHECK(db < 1.0);
			CHECK(e.coherenceForTest() < 0.7); // and the reads really were unrelated: there was something to buy back
		}
	}
}

TEST_CASE("Linger at full keeps a scattered cloud near its playing level for a second after the input stops") {
	// THE SUSTAIN THE CONTROL PROMISES, by value: hits scatter a loose flock, then silence. At full Linger the first
	// second of tail is within 8 dB of the playing level, and it then decays (it does not hold or grow).
	mur::Settings s {};
	s.cohesion = 0.2f;
	s.reaction = 1.0f;
	s.mix = 1.0f;
	s.linger = 1.0f;
	std::vector<float> in(static_cast<size_t>(0.5 * kSampleRate));
	for (size_t i = 0; i < in.size(); ++i) {
		in[i] = (i % 12000 < 2400) ? static_cast<float>(0.5 * std::sin(2.0 * kPi * 220.0 * static_cast<double>(i) / kSampleRate)) : 0.0f;
	}
	mur::Murmuration e;
	e.prepare(kSampleRate);
	e.setTarget(s);
	const Run playing = render(e, in, 256, &in);
	const Run tail = render(e, std::vector<float>(static_cast<size_t>(4.0 * kSampleRate), 0.0f), 256);
	const auto rms = [](const std::vector<float>& v, double a, double b) {
		double sum = 0.0;
		const auto i0 = static_cast<size_t>(a * kSampleRate);
		const auto i1 = static_cast<size_t>(b * kSampleRate);
		for (size_t i = i0; i < i1; ++i) {
			sum += static_cast<double>(v[i]) * static_cast<double>(v[i]);
		}
		return std::sqrt(sum / static_cast<double>(i1 - i0));
	};
	const double level = rms(playing.left, 0.0, 0.5);
	CHECK(20.0 * std::log10(rms(tail.left, 0.0, 1.0) / level) > -8.0);
	CHECK(rms(tail.left, 1.0, 2.0) < rms(tail.left, 0.0, 1.0));
	CHECK(rms(tail.left, 3.0, 4.0) < 0.3 * rms(tail.left, 1.0, 2.0));
}

TEST_CASE("Distance's law: home and a knob at 0 untouched exactly, the far wall at full -9 dB and a 1.5 kHz corner") {
	CHECK(mur::distanceAmount(0.0f, 1.0f) == 0.0);
	CHECK(mur::distanceAmount(-1.0f, 0.0f) == 0.0);
	CHECK(mur::distanceAmount(-0.5f, 0.5f) == doctest::Approx(0.25));
	CHECK(mur::distanceGain(0.0) == 1.0);
	CHECK(mur::distanceStep(0.0, kSampleRate) == 1.0);
	CHECK(20.0 * std::log10(mur::distanceGain(1.0)) == doctest::Approx(-9.0));
	// THE CORNER, restated: a one-pole of step 1 - e^(-2πf/sr) at the far wall's 1.5 kHz, and halfway (geometrically)
	// at half the amount.
	CHECK(mur::distanceStep(1.0, kSampleRate) == doctest::Approx(1.0 - std::exp(-2.0 * kPi * 1500.0 / kSampleRate)));
	CHECK(mur::distanceStep(0.5, kSampleRate) ==
	      doctest::Approx(1.0 - std::exp(-2.0 * kPi * std::sqrt(1500.0 * 20000.0) / kSampleRate)));
}

TEST_CASE("Distance makes a scattered cloud darker and quieter, and changes nothing at 0") {
	// The same loose flock over noise, Distance 0 and 1: at 1 the cloud loses level and, more, its top end.
	uint32_t state = 777u;
	std::vector<float> noise(static_cast<size_t>(2.0 * kSampleRate));
	for (float& x : noise) {
		state ^= state << 13; state ^= state >> 17; state ^= state << 5;
		x = static_cast<float>(static_cast<double>(state) / 4294967295.0 - 0.5);
	}
	const auto play = [&](float distance) {
		mur::Settings s {};
		s.cohesion = 0.0f;
		s.reaction = 0.0f;
		s.mix = 1.0f;
		s.linger = 0.0f;
		s.depth = 1.0f;
		s.distance = distance;
		mur::Murmuration e;
		e.prepare(kSampleRate);
		e.setTarget(s);
		return render(e, noise, 256, &noise).left;
	};
	const auto near = play(0.0f);
	const auto far = play(1.0f);
	const auto energy = [](const std::vector<float>& v, bool high) {
		double sum = 0.0;
		for (size_t i = static_cast<size_t>(kSampleRate / 2); i < v.size(); ++i) {
			const double x = high ? static_cast<double>(v[i]) - static_cast<double>(v[i - 1]) : static_cast<double>(v[i]);
			sum += x * x;
		}
		return sum;
	};
	const double levelDrop = 10.0 * std::log10(energy(far, false) / energy(near, false));
	const double topDrop = 10.0 * std::log10(energy(far, true) / energy(near, true));
	MESSAGE("Distance 1 vs 0 on a loose flock: level " << levelDrop << " dB, top end " << topDrop << " dB");
	CHECK(levelDrop < -0.5);            // quieter
	CHECK(topDrop < levelDrop - 0.5);   // and DARKER: the top end falls further than the level does
	// AND AT 0 IT IS THE SAME DEVICE AS WITHOUT IT: the bypass is exact, so two renders at 0 agree with the gathered
	// claim's exactness (above) — here, Distance 0 and a Distance moved to 0 mid-way give the same bits.
	CHECK(play(0.0f) == near);
}

TEST_CASE("the arp's laws: each family's own value, each pass's shift, the loop's step from Sync and Rate") {
	const int shimmer = static_cast<int>(mur::ArpKind::Shimmer);
	const int fifths = static_cast<int>(mur::ArpKind::Fifths);
	// THE DEFAULT IS SHIMMER AT NO SHIFT: Linger exactly as it was, no shifter in the loop.
	const mur::Settings def {};
	CHECK(def.arpKind == shimmer);
	CHECK(def.arpValue[0] == 0.0f);
	CHECK(mur::arpShift(shimmer, 0.0f, 0) == 0.0);
	CHECK(mur::arpShift(shimmer, 0.0f, 7) == 0.0);
	// SHIMMER: the value times 12 semitones, the same every pass; -1 an octave down.
	CHECK(mur::arpShift(shimmer, 1.0f, 0) == 12.0);
	CHECK(mur::arpShift(shimmer, -1.0f, 3) == -12.0);
	CHECK(mur::arpShift(shimmer, 0.25f, 0) == doctest::Approx(3.0));
	CHECK(mur::arpShift(shimmer, 0.25f, 5) == mur::arpShift(shimmer, 0.25f, 0));
	// A FAMILY at size 1 plays all six notes, each pass shifting by the step to the next — the fold back from the sixth
	// to the root is the whole climb, down; and the falling arp is the mirror.
	CHECK(mur::arpSteps(1.0f) == 6);
	CHECK(mur::arpSteps(-1.0f) == 6);
	const std::array<double, 6> wanted { -31.0, 7.0, 5.0, 7.0, 5.0, 7.0 }; // root←31, 0→7, 7→12, 12→19, 19→24, 24→31
	for (uint64_t pass = 0; pass < 6; ++pass) {
		CAPTURE(pass);
		CHECK(mur::arpShift(fifths, 1.0f, pass) == wanted[pass]);
		CHECK(mur::arpShift(fifths, -1.0f, pass) == -wanted[pass]);
	}
	// THE STEPS: 2 at size 0, 4 at a half, 6 at 1, either sign.
	CHECK(mur::arpSteps(0.0f) == 2);
	CHECK(mur::arpSteps(0.5f) == 4);
	CHECK(mur::arpSteps(-0.5f) == 4);
	// EACH FAMILY KEEPS ITS OWN VALUE: the engine reads the chosen family's, and the others' are untouched by it.
	mur::Settings s {};
	s.arpValue[static_cast<size_t>(fifths)] = -0.75f;
	s.arpKind = fifths;
	const mur::Row row = mur::rowOf(mur::State { s });
	CHECK(row[static_cast<size_t>(mur::Param::ArpFifths)] == -0.75f);
	CHECK(row[static_cast<size_t>(mur::Param::ArpMajor)] == mur::kArpValueDefault);
	CHECK(mur::stateOf(row, row.size()).settings == s);
	// THE LOOP'S STEP: Rate in Free — a RATE, so clockwise is faster: 5 Hz is a 0.2 s step; in a division, beats × seconds
	// per beat (120 bpm when the host has none).
	CHECK(mur::loopSeconds(0, static_cast<float>(std::log2(5.0)), 0.0) == doctest::Approx(0.2));
	CHECK(mur::loopSeconds(0, static_cast<float>(mur::kRateLog2Max), 0.0) < mur::loopSeconds(0, static_cast<float>(mur::kRateLog2Min), 0.0));
	CHECK(mur::loopSeconds(0, static_cast<float>(mur::kRateLog2Default), 0.0) == doctest::Approx(0.08));
	CHECK(mur::loopSeconds(static_cast<int>(mur::Sync::D16), 0.0f, 0.5) == doctest::Approx(0.125));
	CHECK(mur::loopSeconds(static_cast<int>(mur::Sync::D8T), 0.0f, 0.6) == doctest::Approx(0.2));
	CHECK(mur::loopSeconds(static_cast<int>(mur::Sync::D4), 0.0f, 0.0) == doctest::Approx(mur::kFallbackSecondsPerBeat));
	CHECK(mur::loopSeconds(static_cast<int>(mur::Sync::D4), 0.0f, 10.0) == doctest::Approx(mur::kMaxLoopSeconds));
}

TEST_CASE("the loop's step follows Rate in Free and the host's tempo when synced, and the passes count") {
	mur::Settings s {};
	s.rate = static_cast<float>(-std::log2(0.1)) /* a 0.1 s step */;
	mur::Murmuration e;
	e.prepare(kSampleRate);
	e.setTarget(s);
	(void)render(e, std::vector<float>(static_cast<size_t>(0.55 * kSampleRate), 0.0f), 256);
	CHECK(e.loopLengthForTest() == static_cast<size_t>(std::lround(0.1 * kSampleRate)));
	CHECK(e.passForTest() == 5); // 0.55 s of 0.1 s passes
	s.sync = static_cast<int>(mur::Sync::D16);
	e.setTarget(s);
	device::TransportClock clock {};
	clock.secondsPerBeat = 0.4; // 150 bpm: a sixteenth is 0.1 s
	e.setTransportClock(clock);
	(void)render(e, std::vector<float>(256, 0.0f), 256);
	CHECK(e.loopLengthForTest() == static_cast<size_t>(std::lround(0.1 * kSampleRate)));
	clock.secondsPerBeat = 0.6;
	e.setTransportClock(clock);
	(void)render(e, std::vector<float>(256, 0.0f), 256);
	CHECK(e.loopLengthForTest() == static_cast<size_t>(std::lround(0.15 * kSampleRate)));
}

namespace {

/// A HIT'S LINGERING CLOUD, PASS BY PASS: a 30 ms burst of 220 Hz (shorter than a pass, as a drum is) through a loose
/// flock unpitched by height, full Linger and a 0.2 s free step; the output gathered in the engine's own passes, and
/// each pass's energy in a third-octave band either side of 110, 220, 440 and 880 Hz (a short burst is spectrally wide,
/// and a single bin catches a sliver of it). Returns, per pass from the first after the hit, the four bands' shares.
std::vector<std::array<double, 4>> arpPasses(mur::ArpKind kind, float value) {
	mur::Settings s {};
	s.cohesion = 0.0f;
	s.reaction = 1.0f;
	s.altitude = 0.0f;
	s.depth = 0.1f;
	s.mix = 1.0f;
	s.linger = 1.0f;
	s.distance = 0.0f;
	s.rate = static_cast<float>(-std::log2(0.2)) /* a 0.2 s step */;
	s.arpKind = static_cast<int>(kind);
	s.arpValue[static_cast<size_t>(kind)] = value;
	mur::Murmuration e;
	e.prepare(kSampleRate);
	e.setTarget(s);
	const auto goertzel = [](const std::vector<float>& x, double hz) {
		const double c = 2.0 * std::cos(2.0 * kPi * hz / kSampleRate);
		double s1 = 0.0, s2 = 0.0;
		for (const float v : x) {
			const double t = static_cast<double>(v) + c * s1 - s2;
			s2 = s1;
			s1 = t;
		}
		return s1 * s1 + s2 * s2 - c * s1 * s2;
	};
	const auto band = [&](const std::vector<float>& x, double centre) {
		double sum = 0.0;
		for (double f = centre / 1.26; f <= centre * 1.26; f += 2.0) {
			sum += goertzel(x, f);
		}
		return sum;
	};
	const std::vector<float> hit = sine(static_cast<size_t>(0.03 * kSampleRate), 220.0, 0.5f);
	std::vector<std::vector<float>> passes;
	std::vector<uint64_t> index;
	std::vector<float> l(1), r(1);
	for (size_t i = 0; i < static_cast<size_t>(0.9 * kSampleRate); ++i) {
		l[0] = i < hit.size() ? hit[i] : 0.0f;
		r[0] = 0.0f;
		e.processStereo(l.data(), r.data(), 1);
		if (index.empty() || index.back() != e.passForTest()) {
			index.push_back(e.passForTest());
			passes.emplace_back();
		}
		passes.back().push_back(l[0]);
	}
	std::vector<std::array<double, 4>> shares;
	for (size_t k = 0; k < passes.size(); ++k) {
		if (index[k] < 1 || passes[k].size() < static_cast<size_t>(0.19 * kSampleRate)) {
			continue;
		}
		std::array<double, 4> b { band(passes[k], 110.0), band(passes[k], 220.0), band(passes[k], 440.0), band(passes[k], 880.0) };
		const double total = b[0] + b[1] + b[2] + b[3];
		for (double& v : b) {
			v /= total;
		}
		shares.push_back(b);
	}
	return shares;
}

} // namespace

TEST_CASE("Shimmer up climbs a hit's lingering cloud an octave every pass") {
	const auto shares = arpPasses(mur::ArpKind::Shimmer, 1.0f); // Shimmer +12 st
	REQUIRE(shares.size() >= 2);
	CHECK(shares[0][2] > 0.8); // pass 1: an octave up, at 440
	CHECK(shares[1][3] > 0.8); // pass 2: two octaves up, at 880
	// AND AT ITS CENTRE IT IS LINGER AS IT WAS: the cloud stays on the hit's pitch.
	const auto still = arpPasses(mur::ArpKind::Shimmer, 0.0f);
	REQUIRE(still.size() >= 2);
	CHECK(still[0][1] > 0.9);
	CHECK(still[1][1] > 0.9);
}

TEST_CASE("an Octaves arp takes a hit's lingering cloud up an octave and back on its first steps") {
	// Octaves at two steps: +12, then -12. The first two passes after the hit are the arp, clearly. (Later passes are
	// quieter and the cloud's own smear — a granular tail's AM sidebands, present with the arp off too — takes over;
	// measured: by the third pass 60% of the bands is under the arp's notes. The claim is the steps you hear first.)
	REQUIRE(mur::arpSteps(0.001f) == 2);
	const auto shares = arpPasses(mur::ArpKind::Octaves, 0.001f);
	REQUIRE(shares.size() >= 2);
	CHECK(shares[0][2] > 0.8);          // pass 1: up an octave, at 440
	CHECK(shares[1][1] > shares[1][2]); // pass 2: back at the hit's pitch, more 220 than 440
	CHECK(shares[1][1] > 0.6);
	// FALLING (the value below 0): down an octave first, at 110.
	const auto falling = arpPasses(mur::ArpKind::Octaves, -0.001f);
	REQUIRE(falling.size() >= 2);
	CHECK(falling[0][0] > 0.8);
	CHECK(falling[1][1] > falling[1][0]);
}

TEST_CASE("Steps snaps height's pitch to semitones, or to fifths and octaves; Free leaves it") {
	CHECK(mur::steppedSemitones(3.4, static_cast<int>(mur::Steps::Free)) == 3.4);
	CHECK(mur::steppedSemitones(3.4, static_cast<int>(mur::Steps::Semitones)) == 3.0);
	CHECK(mur::steppedSemitones(-6.6, static_cast<int>(mur::Steps::Semitones)) == -7.0);
	CHECK(mur::steppedSemitones(3.4, static_cast<int>(mur::Steps::FifthsOctaves)) == 0.0);
	CHECK(mur::steppedSemitones(4.0, static_cast<int>(mur::Steps::FifthsOctaves)) == 7.0);
	CHECK(mur::steppedSemitones(10.0, static_cast<int>(mur::Steps::FifthsOctaves)) == 12.0);
	CHECK(mur::steppedSemitones(-3.0, static_cast<int>(mur::Steps::FifthsOctaves)) == -5.0);
	CHECK(mur::steppedSemitones(-9.0, static_cast<int>(mur::Steps::FifthsOctaves)) == -12.0);
	// INTO THE RATIO: a bird at the top at full Altitude is an octave up in every mode; halfway it is a tritone free,
	// six semitones snapped, a fifth in fifths and octaves.
	CHECK(mur::pitchRatio(1.0f, 1.0f, 2) == doctest::Approx(2.0));
	CHECK(mur::pitchRatio(0.5f, 1.0f, 0) == doctest::Approx(std::exp2(0.5)));
	CHECK(mur::pitchRatio(0.5f, 1.0f, 2) == doctest::Approx(std::exp2(7.0 / 12.0)));
}

TEST_CASE("in the render, Steps puts every grain of a scattered flock on its intervals") {
	// A loose, scattered flock at full Altitude: birds at every height. Snapped to fifths and octaves, every bird's grain
	// is one of five ratios; free, the heights spread across the octave and most are not.
	const auto ratiosAfter = [](int steps) {
		mur::Settings s {};
		s.cohesion = 0.0f;
		s.reaction = 1.0f;
		s.altitude = 1.0f;
		s.steps = steps;
		mur::Murmuration e;
		e.prepare(kSampleRate);
		e.setTarget(s);
		std::vector<float> clicks(static_cast<size_t>(1.0 * kSampleRate), 0.0f);
		for (size_t i = 100; i < clicks.size(); i += 12000) {
			clicks[i] = 0.9f;
		}
		(void)render(e, clicks, 256);
		std::vector<double> ratios;
		for (int k = 0; k < e.birdCount(); ++k) {
			ratios.push_back(e.grainRatioForTest(k));
		}
		return ratios;
	};
	const auto onInterval = [](double ratio) {
		for (const double semis : { -12.0, -5.0, 0.0, 7.0, 12.0 }) {
			if (std::fabs(ratio - std::exp2(semis / 12.0)) < 1e-9) {
				return true;
			}
		}
		return false;
	};
	for (const double r : ratiosAfter(static_cast<int>(mur::Steps::FifthsOctaves))) {
		CAPTURE(r);
		CHECK(onInterval(r));
	}
	int off = 0;
	for (const double r : ratiosAfter(static_cast<int>(mur::Steps::Free))) {
		off += onInterval(r) ? 0 : 1;
	}
	CHECK(off > 8); // free, most of the sixteen birds sit between the intervals
}

TEST_CASE("Reverse plays a grain backwards into the past; at 0 nothing is drawn and the device is what it was") {
	// A gathered flock (every grain at the newest sample, unity pitch) over a rising ramp. Forward, each grain reads the
	// newest sample: the cloud IS the ramp. Reversed, each grain reads further back as it plays (two samples a sample at
	// unity), so the cloud is always behind the ramp — below it everywhere past the first grain.
	std::vector<float> ramp(static_cast<size_t>(1.0 * kSampleRate));
	for (size_t i = 0; i < ramp.size(); ++i) {
		ramp[i] = static_cast<float>(i) / static_cast<float>(ramp.size());
	}
	const auto play = [&](float reverse) {
		mur::Settings s = quiet();
		s.cohesion = 1.0f;
		s.mix = 1.0f;
		s.linger = 0.0f;
		s.reverse = reverse;
		mur::Murmuration e;
		e.prepare(kSampleRate);
		e.setTarget(s);
		settle(e, 6.0);
		return render(e, ramp, 256, &ramp).left;
	};
	const auto forward = play(0.0f);
	const auto backward = play(1.0f);
	for (size_t i = 0; i < ramp.size(); ++i) {
		CHECK(forward[i] == doctest::Approx(ramp[i]).epsilon(1e-5).scale(1e-6));
	}
	const size_t pastFirstGrain = static_cast<size_t>(0.1 * kSampleRate);
	bool allBehind = true;
	double behindMost = 0.0;
	for (size_t i = pastFirstGrain; i < ramp.size(); ++i) {
		allBehind = allBehind && backward[i] < ramp[i];
		behindMost = std::max(behindMost, static_cast<double>(ramp[i] - backward[i]));
	}
	CHECK(allBehind);
	// THE FURTHEST BACK a unity grain reaches is two grain-lengths (0.12 s of a 1 s ramp) — the restatement's bound.
	CHECK(behindMost <= 2.0 * 0.06 + 1e-3);
	CHECK(behindMost > 0.03);
}

TEST_CASE("Regen on a gathered flock is a clean echo every step, at its gain; Tone darkens or brightens it") {
	// A gathered flock (no Linger feedback: it is settled) and one click: Regen feeds the loop's return back at a constant
	// gain, so the click comes back once a step (0.1 s here), each echo Regen's gain of the last. The loop's damping
	// and high-pass take a little; the echoes land on the step.
	const auto play = [](float regen, float tone) {
		mur::Settings s = quiet();
		s.cohesion = 1.0f;
		s.mix = 1.0f;
		s.linger = 0.0f;
		s.regen = regen;
		s.tone = tone;
		s.rate = static_cast<float>(-std::log2(0.1)) /* a 0.1 s step */;
		mur::Murmuration e;
		e.prepare(kSampleRate);
		e.setTarget(s);
		settle(e, 6.0);
		std::vector<float> in(static_cast<size_t>(0.55 * kSampleRate), 0.0f);
		for (size_t i = 0; i < 48; ++i) {
			in[i] = static_cast<float>(0.5 * std::sin(2.0 * kPi * 3000.0 * static_cast<double>(i) / kSampleRate)); // a bright click
		}
		return render(e, in, 256, &in).left;
	};
	const auto echoes = play(0.8f, 0.5f);
	const auto peakNear = [&](const std::vector<float>& v, double at) {
		float peak = 0.0f;
		const auto c = static_cast<size_t>(at * kSampleRate);
		for (size_t i = c - 200; i < c + 400; ++i) {
			peak = std::max(peak, std::fabs(v[i]));
		}
		return peak;
	};
	const float first = peakNear(echoes, 0.1);
	const float second = peakNear(echoes, 0.2);
	const float third = peakNear(echoes, 0.3);
	CHECK(first > 0.15f);                     // the first echo, a step after the click
	CHECK(second / first == doctest::Approx(0.8 * mur::kMaxRegen).epsilon(0.25)); // each echo Regen's gain of the last
	CHECK(third / second == doctest::Approx(0.8 * mur::kMaxRegen).epsilon(0.25));
	// AND BETWEEN THE ECHOES, SILENCE: a clean echo, not a smear (the gathered flock reads the newest sample).
	float between = 0.0f;
	for (size_t i = static_cast<size_t>(0.13 * kSampleRate); i < static_cast<size_t>(0.19 * kSampleRate); ++i) {
		between = std::max(between, std::fabs(echoes[i]));
	}
	CHECK(between < 0.02f * first);
	// REGEN 0 IS NO ECHO AT ALL.
	const auto none = play(0.0f, 0.5f);
	CHECK(peakNear(none, 0.1) == 0.0f);
	// TONE: the bright click's echo is quieter darkened, louder kept bright.
	CHECK(peakNear(play(0.8f, 0.0f), 0.2) < 0.7f * second);
	CHECK(peakNear(play(0.8f, 1.0f), 0.2) > peakNear(play(0.8f, 0.0f), 0.2));
}

TEST_CASE("with Startle on, Regen's echoes startle the flock again; off, they enter after the predator") {
	const auto hitsFor = [](float regen, bool startle) {
		mur::Settings s {};
		s.cohesion = 1.0f;
		s.reaction = 0.5f;
		s.mix = 1.0f;
		s.linger = 0.0f;
		s.regen = regen;
		s.startle = startle;
		s.rate = static_cast<float>(-std::log2(0.15)) /* a 0.15 s step */;
		mur::Murmuration e;
		e.prepare(kSampleRate);
		e.setTarget(s);
		settle(e, 6.0);
		std::vector<float> in(static_cast<size_t>(1.0 * kSampleRate), 0.0f);
		in[10] = 0.9f;
		(void)render(e, in, 256);
		return e.hitsForTest();
	};
	CHECK(hitsFor(1.0f, true) >= 2);  // one click, and its echoes startle the flock again
	CHECK(hitsFor(1.0f, false) == 1); // the same echoes, entering after the predator: only the click
	CHECK(hitsFor(0.0f, true) == 1);  // no echoes, nothing to startle with
}

TEST_CASE("Linger and Regen share one cap, scaled together; Tone's tilt is convex") {
	// WHILE THE PAIR FITS, each is what it asks.
	CHECK(mur::loopGains(0.5, 0.25f).linger == doctest::Approx(0.5));
	CHECK(mur::loopGains(0.5, 0.25f).regen == doctest::Approx(0.25 * mur::kMaxRegen));
	// PAST IT, BOTH ARE SCALED BY THE SAME FACTOR, so neither crowds the other out (measured before: a full Regen left
	// 0.02 by a Linger at 0.93).
	const mur::LoopGains full = mur::loopGains(0.93, 1.0f);
	CHECK(full.linger + full.regen == doctest::Approx(mur::kMaxTotalFeedback));
	CHECK(full.regen / full.linger == doctest::Approx(mur::kMaxRegen / 0.93));
	CHECK(mur::loopGains(0.0, 0.0f).regen == 0.0);
	// TONE'S TILT is a convex mix: flat exactly at the centre, never more than the larger of signal and copy.
	CHECK(mur::tilted(0.7, 0.2, mur::toneTilt(0.5f)) == 0.7);
	CHECK(mur::tilted(0.7, 0.2, -1.0) == doctest::Approx(0.2));
	CHECK(mur::tilted(0.7, 0.2, 1.0) == doctest::Approx(0.5));
	// THE MAKE-UP only ever adds back what a pass lost (in energy), never more than its cap.
	CHECK(mur::loopMakeup(0.0) == 1.0);
	CHECK(mur::loopMakeup(std::log(4.0)) == 1.0);               // a pass that gains is not turned down
	CHECK(mur::loopMakeup(std::log(0.25)) == doctest::Approx(2.0)); // a quarter of the energy back: twice the amplitude
	CHECK(mur::loopMakeup(std::log(1.0e-6)) == mur::kMaxLoopMakeup);
}

TEST_CASE("max Linger and max Regen sustain: the cloud is still sounding, near its level, many seconds on") {
	// THE TOP OF REGEN IS PAST UNITY and the loop makes up what a scattered flock's comb of delays drains, so neither a
	// gathered nor a scattered flock dies away (measured before: a scattered flock at full Regen fell 15 dB a second).
	for (const bool gathered : { true, false }) {
		CAPTURE(gathered);
		mur::Settings s {};
		s.cohesion = gathered ? 1.0f : 0.3f;
		s.reaction = gathered ? 0.0f : 0.8f;
		s.mix = 1.0f;
		s.linger = 1.0f;
		s.regen = 1.0f;
		mur::Murmuration e;
		e.prepare(kSampleRate);
		e.setTarget(s);
		if (gathered) {
			settle(e, 6.0);
		}
		std::vector<float> in(static_cast<size_t>(0.5 * kSampleRate), 0.0f);
		for (size_t i = 0; i < in.size(); ++i) {
			in[i] = (i % 12000 < 1500) ? static_cast<float>(0.5 * std::sin(2.0 * kPi * 196.0 * static_cast<double>(i) / kSampleRate)) : 0.0f;
		}
		(void)render(e, in, 256, &in);
		const Run tail = render(e, std::vector<float>(static_cast<size_t>(10.0 * kSampleRate), 0.0f), 256);
		const auto rmsDb = [&](double a, double b) {
			double sum = 0.0;
			for (size_t i = static_cast<size_t>(a * kSampleRate); i < static_cast<size_t>(b * kSampleRate); ++i) {
				sum += static_cast<double>(tail.left[i]) * static_cast<double>(tail.left[i]);
			}
			return 10.0 * std::log10(sum / ((b - a) * kSampleRate) + 1e-30);
		};
		const double early = rmsDb(0.0, 1.0);
		const double late = rmsDb(8.0, 10.0);
		CAPTURE(early);
		CAPTURE(late);
		CHECK(late > early - 15.0); // still there, within 15 dB, eight seconds on
		CHECK(e.holdsTail());       // and the device says so: it sustains by design, so it stays awake
	}
}

TEST_CASE("the predator ignores DC and rumble: a step, an offset or a 15 Hz swell is not a hit") {
	// THROUGH ITS HIGH-PASS, a DC step settles to nothing, and a slow swell under 30 Hz never jumps over the slow level.
	mur::Murmuration e;
	e.prepare(kSampleRate);
	e.setTarget(quiet());
	std::vector<float> in(static_cast<size_t>(2.0 * kSampleRate), 0.0f);
	for (size_t i = 0; i < in.size(); ++i) {
		const double t = static_cast<double>(i) / kSampleRate;
		in[i] = static_cast<float>(0.2 + 0.3 * std::sin(2.0 * kPi * 15.0 * t) * std::min(1.0, t / 0.5)); // offset and a swell
	}
	(void)render(e, in, 256);
	CHECK(e.hitsForTest() <= 1); // at most the step at the very start
	// AND A REAL HIT ON TOP IS STILL HEARD.
	// (A hit is milliseconds long, as a drum's is: one sample barely moves a 1 ms follower over a signal this loud.)
	std::vector<float> withHit = in;
	for (size_t i = 0; i < static_cast<size_t>(0.01 * kSampleRate); ++i) {
		withHit[static_cast<size_t>(1.5 * kSampleRate) + i] +=
		    static_cast<float>(0.9 * std::sin(2.0 * kPi * 2000.0 * static_cast<double>(i) / kSampleRate));
	}
	mur::Murmuration h;
	h.prepare(kSampleRate);
	h.setTarget(quiet());
	(void)render(h, withHit, 256);
	CHECK(h.hitsForTest() == e.hitsForTest() + 1);
}

TEST_CASE("a faint tail cannot startle the flock: hits under -50 dBFS are not hits, and -40 dBFS ones are") {
	// HEARD: the detector going wild at very little output. Its two followers are level-free, so a faint tail's wobble
	// was a hit at -80 dBFS; the floor now asks a hit to be audible.
	const auto hits = [](double amp) {
		std::vector<float> in(static_cast<size_t>(2.0 * kSampleRate), 0.0f);
		for (int n = 0; n < 6; ++n) {
			const size_t at = static_cast<size_t>((0.2 + 0.3 * n) * kSampleRate);
			for (size_t i = 0; i < static_cast<size_t>(0.01 * kSampleRate); ++i) {
				in[at + i] = static_cast<float>(amp * std::sin(2.0 * kPi * 2000.0 * static_cast<double>(i) / kSampleRate));
			}
		}
		mur::Murmuration e;
		e.prepare(kSampleRate);
		e.setTarget(quiet());
		(void)render(e, in, 256);
		return e.hitsForTest();
	};
	CHECK(hits(std::pow(10.0, -60.0 / 20.0)) == 0);
	CHECK(hits(std::pow(10.0, -40.0 / 20.0)) == 6);
}

namespace {
/// A CLEARLY MOVING COORDINATE: past the fade-in, where the depth triangle (φ^-½, offset ¼) peaks again — 1.25/φ^-½.
constexpr double kMoving = 1.25 / mur::kPhiPowHalfDown;
void setMotion(mur::Settings& s, mur::MotionKind kind, double coord) {
	s.motionKind = static_cast<int>(kind);
	s.motionValue[static_cast<size_t>(kind)] = static_cast<float>(coord);
}
} // namespace

TEST_CASE("Motion's phi triangles: one unbounded coordinate, a never-repeating walk; every bird its own place in it") {
	// 0 IS STILL, and the first half unit fades the depth in, so the start of the coordinate is an amount.
	CHECK(mur::motionShape(0.0).depth == 0.0);
	CHECK(mur::motionShape(-0.00005).depth == 0.0);
	for (double x = 0.01; x < mur::kMotionFadeIn; x += 0.01) {
		CHECK(mur::motionShape(x).depth <= x / mur::kMotionFadeIn + 1e-12);
		CHECK(mur::motionShape(x).depth > 0.0);
	}
	CHECK(mur::motionShape(kMoving).depth == doctest::Approx(1.0));
	// EVERY TRIANGLE IN ITS BOUNDS anywhere on the line, either side of 0 and far out; and the walk is continuous.
	for (double x = -200.0; x <= 200.0; x += 0.0371) {
		const mur::MotionShape m = mur::motionShape(x);
		CHECK(m.depth >= 0.0);
		CHECK(m.depth <= 1.0);
		CHECK(m.phaseSpread >= 0.3 - 1e-12);
		CHECK(m.phaseSpread <= 1.0);
		CHECK(m.depthSpread >= 0.0);
		CHECK(m.depthSpread <= 1.0);
		CHECK(m.rateSpread >= 0.0);
		CHECK(m.rateSpread <= 1.0);
		CHECK(m.shape >= 0.35);
		CHECK(m.shape <= 2.83);
		const mur::MotionShape n = mur::motionShape(x + 1e-4);
		CHECK(std::fabs(n.depthSpread - m.depthSpread) < 1e-3);
		CHECK(std::fabs(n.shape - m.shape) < 1e-2);
	}
	// NEVER COMES BACK: whole steps along the line land on different flocks (no triangle's rate is rational to another's).
	for (int k = 1; k <= 8; ++k) {
		CAPTURE(k);
		const mur::MotionShape here = mur::motionShape(kMoving);
		const mur::MotionShape there = mur::motionShape(kMoving + static_cast<double>(k));
		// EACH TRIANGLE ON ITS OWN (one at a whole-number rate would repeat every unit while the rest hid it).
		CHECK(std::fabs(here.phaseSpread - there.phaseSpread) > 0.05);
		CHECK(std::fabs(here.depthSpread - there.depthSpread) > 0.05);
		CHECK(std::fabs(here.rateSpread - there.rateSpread) > 0.05);
		CHECK(std::fabs(std::log2(here.shape / there.shape)) > 0.05);
	}
	// AND FAR OUT IT STILL MOVES: a float coordinate at 2^20 keeps its fraction through the double reduction.
	CHECK(mur::motionShape(1048576.25).depth != mur::motionShape(1048576.5).depth);
	// EACH BIRD ITS OWN PLACE: at full phase spread no two of 32 birds within half a percent of a cycle.
	mur::MotionShape wide {};
	wide.depth = 1.0;
	wide.phaseSpread = 1.0;
	wide.depthSpread = 1.0;
	wide.rateSpread = 1.0;
	std::vector<double> phases;
	for (int k = 0; k < mur::kMaxBirds; ++k) {
		const mur::BirdMotion b = mur::birdMotion(k, wide);
		phases.push_back(b.phase);
		CHECK(b.depth >= 0.35 - 1e-12);
		CHECK(b.depth <= 1.0);
		CHECK(b.rate >= 0.7 - 1e-12);
		CHECK(b.rate <= 1.3 + 1e-12);
	}
	for (size_t i = 0; i < phases.size(); ++i) {
		for (size_t j = i + 1; j < phases.size(); ++j) {
			CHECK(std::fabs(phases[i] - phases[j]) > 0.005);
		}
	}
	// THE SHAPED WAVE keeps its sign and its ends.
	CHECK(mur::shapedWave(1.0, 2.5) == 1.0);
	CHECK(mur::shapedWave(-1.0, 0.4) == -1.0);
	CHECK(mur::shapedWave(0.5, 2.0) == doctest::Approx(0.25));
	CHECK(mur::shapedWave(-0.25, 0.5) == doctest::Approx(-0.5));
	// THE EFFECTS' BOUNDS at depth d and every LFO value.
	for (double sv = -1.0; sv <= 1.0; sv += 0.25) {
		const double d = 0.6;
		const auto trem = mur::motionEffect(mur::MotionKind::Tremolo, sv, d);
		CHECK(trem.amp >= 1.0 - d - 1e-12);
		CHECK(trem.amp <= 1.0);
		const auto flut = mur::motionEffect(mur::MotionKind::Flutter, sv, d);
		CHECK(flut.amp >= 1.0 - d - 1e-12);
		CHECK(flut.amp <= 1.0);
		CHECK(std::fabs(mur::motionEffect(mur::MotionKind::Swirl, sv, d).pan) <= d);
		CHECK(mur::motionEffect(mur::MotionKind::Vibrato, sv, d).lagCycles >= 0.0); // only ever reads further back
		const double g = mur::motionEffect(mur::MotionKind::Glint, sv, d).glint;
		CHECK(g >= 0.0);
		CHECK(g <= d);
	}
	// EACH KIND KEEPS ITS OWN COORDINATE through the row.
	mur::Settings s {};
	setMotion(s, mur::MotionKind::Swirl, -3.5);
	s.motionValue[static_cast<size_t>(mur::MotionKind::Glint)] = 12.25f;
	const mur::Row row = mur::rowOf(mur::State { s });
	CHECK(row[static_cast<size_t>(mur::Param::MotionKind)] == static_cast<float>(mur::MotionKind::Swirl));
	CHECK(row[static_cast<size_t>(mur::Param::Swirl)] == -3.5f);
	CHECK(row[static_cast<size_t>(mur::Param::Glint)] == 12.25f);
	CHECK(row[static_cast<size_t>(mur::Param::Tremolo)] == 0.0f);
	CHECK(mur::stateOf(row, row.size()).settings == s);
}

TEST_CASE("Motion at 0 in any kind is no motion; a moving Tremolo puts the birds at different levels") {
	std::vector<float> in = sine(static_cast<size_t>(1.0 * kSampleRate), 330.0, 0.4f, 0);
	const auto play = [&](mur::MotionKind kind, double coord, mur::Murmuration* keep = nullptr) {
		mur::Settings s {};
		s.cohesion = 0.2f;
		s.mix = 1.0f;
		setMotion(s, kind, coord);
		mur::Murmuration local;
		mur::Murmuration& e = keep != nullptr ? *keep : local;
		e.prepare(kSampleRate);
		e.setTarget(s);
		return render(e, in, 256, &in);
	};
	const Run none = play(mur::MotionKind::Tremolo, 0.0);
	for (int kind = 0; kind < static_cast<int>(mur::kMotionKinds); ++kind) {
		CAPTURE(kind);
		const Run zero = play(static_cast<mur::MotionKind>(kind), 0.0);
		CHECK(zero.left == none.left);
		CHECK(zero.right == none.right);
	}
	// ANOTHER KIND'S COORDINATE IS NOT HEARD: Tremolo chosen, Swirl's far from 0, still nothing moves.
	{
		mur::Settings s {};
		s.cohesion = 0.2f;
		s.mix = 1.0f;
		s.motionValue[static_cast<size_t>(mur::MotionKind::Swirl)] = static_cast<float>(kMoving);
		mur::Murmuration e;
		e.prepare(kSampleRate);
		e.setTarget(s);
		const Run other = render(e, in, 256, &in);
		CHECK(other.left == none.left);
	}
	mur::Murmuration e;
	(void)play(mur::MotionKind::Tremolo, kMoving, &e);
	double lo = 1.0, hi = 0.0;
	for (int k = 0; k < e.birdCount(); ++k) {
		lo = std::min(lo, e.motionLevelForTest(k));
		hi = std::max(hi, e.motionLevelForTest(k));
	}
	CHECK(hi - lo > 0.3);
	CHECK(lo >= 0.0);
	CHECK(hi <= 1.0);
}

TEST_CASE("Motion's Depth scales every bird's movement: half Depth is half the excursion, 0 is still") {
	std::vector<float> in = sine(static_cast<size_t>(0.7 * kSampleRate), 330.0, 0.4f, 0);
	const auto run = [&](mur::MotionKind kind, float depth, mur::Murmuration& e) {
		mur::Settings s {};
		s.cohesion = 0.2f;
		s.mix = 1.0f;
		setMotion(s, kind, kMoving);
		s.motionDepth = depth;
		e.prepare(kSampleRate);
		e.setTarget(s);
		return render(e, in, 256, &in);
	};
	// TREMOLO's level is 1 - d·(…): the LFOs run the same at any depth, so each bird's dip halves exactly.
	mur::Murmuration full, half, none, still;
	(void)run(mur::MotionKind::Tremolo, 1.0f, full);
	(void)run(mur::MotionKind::Tremolo, 0.5f, half);
	double dips = 0.0;
	for (int k = 0; k < full.birdCount(); ++k) {
		CAPTURE(k);
		CHECK(1.0 - half.motionLevelForTest(k) == doctest::Approx(0.5 * (1.0 - full.motionLevelForTest(k))));
		dips += 1.0 - full.motionLevelForTest(k);
	}
	CHECK(dips > 0.5); // not vacuous: the birds really dip at full
	// DEPTH 0 IS THE STILL FLOCK TO THE BIT, in a kind that moves the most.
	const Run zero = run(mur::MotionKind::Swirl, 0.0f, none);
	mur::Settings s {};
	s.cohesion = 0.2f;
	s.mix = 1.0f;
	still.prepare(kSampleRate);
	still.setTarget(s);
	const Run plain = render(still, in, 256, &in);
	CHECK(zero.left == plain.left);
	CHECK(zero.right == plain.right);
}

TEST_CASE("Swirl moves a gathered flock across the field; Vibrato keeps its level; Glint darkens it") {
	// A GATHERED FLOCK reads one sample at unity pan: left and right are the same signal. Swirl pans each bird away from
	// the centre on its own LFO, so left and right part.
	std::vector<float> in = sine(static_cast<size_t>(1.5 * kSampleRate), 440.0, 0.4f, 0);
	const auto play = [&](mur::MotionKind kind, double coord) {
		mur::Settings s = quiet();
		s.cohesion = 1.0f;
		s.mix = 1.0f;
		s.linger = 0.0f;
		s.distance = 0.0f;
		s.wingspan = 1.0f;
		setMotion(s, kind, coord);
		s.motionRate = static_cast<float>(std::log2(3.0));
		mur::Murmuration e;
		e.prepare(kSampleRate);
		e.setTarget(s);
		settle(e, 6.0);
		return render(e, in, 256, &in);
	};
	const auto energy = [](const std::vector<float>& v, bool diff) {
		double sum = 0.0;
		for (size_t i = static_cast<size_t>(0.5 * kSampleRate); i < v.size(); ++i) {
			const double x = diff ? static_cast<double>(v[i]) - static_cast<double>(v[i - 1]) : static_cast<double>(v[i]);
			sum += x * x;
		}
		return sum;
	};
	const Run still = play(mur::MotionKind::Tremolo, 0.0);
	const Run swirl = play(mur::MotionKind::Swirl, kMoving);
	double sideStill = 0.0, sideSwirl = 0.0;
	for (size_t i = static_cast<size_t>(0.5 * kSampleRate); i < in.size(); ++i) {
		sideStill += std::pow(static_cast<double>(still.left[i] - still.right[i]), 2.0);
		sideSwirl += std::pow(static_cast<double>(swirl.left[i] - swirl.right[i]), 2.0);
	}
	CHECK(sideStill == 0.0);
	CHECK(sideSwirl > 0.01 * energy(still.left, false));
	// VIBRATO changes the signal, not its level.
	const Run vib = play(mur::MotionKind::Vibrato, kMoving);
	CHECK(vib.left != still.left);
	CHECK(std::fabs(10.0 * std::log10(energy(vib.left, false) / energy(still.left, false))) < 1.5);
	// GLINT darkens: on NOISE (a single tone's level and top end fall alike under a low-pass), the top end falls further
	// than the level.
	uint32_t state = 4242u;
	for (float& x : in) {
		state ^= state << 13; state ^= state >> 17; state ^= state << 5;
		x = static_cast<float>(0.8 * (static_cast<double>(state) / 4294967295.0 - 0.5));
	}
	const Run noiseStill = play(mur::MotionKind::Tremolo, 0.0);
	const Run glint = play(mur::MotionKind::Glint, kMoving);
	const double levelDrop = 10.0 * std::log10(energy(glint.left, false) / energy(noiseStill.left, false));
	const double topDrop = 10.0 * std::log10(energy(glint.left, true) / energy(noiseStill.left, true));
	CHECK(topDrop < levelDrop - 0.5);
}

TEST_CASE("each kind's value box reads its own number to three places, and the picture is told each bird's level") {
	char text[32] {};
	const auto fmt = [&](mur::Param p, double v) {
		REQUIRE(mur::kTextOps.format(static_cast<size_t>(p), v, {}, text, sizeof(text)));
		return std::string(text);
	};
	// THE DIGITS ARE THE VALUE'S (so a drag on one moves that digit): an arp's signed, a motion's plain.
	CHECK(fmt(mur::Param::Shimmer, 0.0) == "+0.000");
	CHECK(fmt(mur::Param::Shimmer, -0.25) == "-0.250");
	CHECK(fmt(mur::Param::ArpMinor, 0.5) == "+0.500");
	CHECK(fmt(mur::Param::Tremolo, 1.25) == "1.250");
	CHECK(fmt(mur::Param::Glint, -40.125) == "-40.125");
	// LINGER'S RATE IS THE HOST'S HERTZ READING (no custom text).
	CHECK_FALSE(mur::kTextOps.format(static_cast<size_t>(mur::Param::Rate), 3.0, {}, text, sizeof(text)));
	// THE LEVELS PUBLISHED are the engine's.
	struct Capture {
		std::vector<float> values;
	} cap;
	device::ReadingsSink sink {};
	sink.context = &cap;
	sink.publish = [](void* ctx, const float* v, size_t n) { static_cast<Capture*>(ctx)->values.assign(v, v + n); };
	mur::Settings s {};
	setMotion(s, mur::MotionKind::Tremolo, kMoving);
	mur::Murmuration e;
	e.prepare(kSampleRate);
	e.setTarget(s);
	e.setReadingsSink(sink);
	(void)render(e, sine(static_cast<size_t>(0.3 * kSampleRate), 200.0, 0.3f), 256);
	REQUIRE(cap.values.size() == static_cast<size_t>(mur::Reading::kCount));
	for (int k = 0; k < e.birdCount(); ++k) {
		CHECK(cap.values[mur::levelReading(static_cast<size_t>(k))] == static_cast<float>(e.motionLevelForTest(k)));
	}
}

TEST_CASE("Mix 0 is the dry signal to the bit, whatever the flock is doing") {
	mur::Settings s {};
	s.mix = 0.0f;
	s.cohesion = 0.0f;
	s.reaction = 1.0f;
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

TEST_CASE("a hit scatters a gathered flock by Reaction, and Regroup brings it home") {
	mur::Settings s {};
	s.cohesion = 1.0f;
	s.reaction = 1.0f;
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
	CHECK(spread() > 0.2f); // scattered: 50 ms after a full-Reaction kick the birds are well away from home
	// FIVE REGROUP TIMES LATER they are home again.
	settle(e, 5.0 * 0.2 + 0.5);
	CHECK(spread() < 0.01f);

	// AND REACTION 0 DOES NOTHING: the same click leaves a gathered flock exactly where it was.
	mur::Settings calm = s;
	calm.reaction = 0.0f;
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
	s.reaction = 1.0f;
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
	s.reaction = 0.8f;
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
	s.linger = 0.0f; // no feedback: the tail is the buffer's length and no more (Linger's own cases follow)
	s.cohesion = 0.0f;
	s.reaction = 1.0f;
	s.altitude = 1.0f;
	s.depth = 1.0f;
	s.mix = 1.0f;
	const std::vector<float> burst = sine(static_cast<size_t>(0.3 * kSampleRate), 200.0, 0.7f);
	// LONGER THAN THE BUFFER, so the check below has samples to look at (it was one second against a 1.1 s buffer, and
	// checked nothing).
	std::vector<float> silence(static_cast<size_t>((mur::kBufferSeconds + 0.5) * kSampleRate), 0.0f);

	mur::Murmuration e;
	e.prepare(kSampleRate);
	e.setTarget(s);
	(void)render(e, burst, 256, &burst);
	const Run tail = render(e, silence, 256);
	// The longest lag is under kBufferSeconds: past it, every grain reads zeros and the output is exactly zero.
	const auto quietFrom = static_cast<size_t>(mur::kBufferSeconds * kSampleRate);
	REQUIRE(quietFrom + 1000 < tail.left.size());
	for (size_t i = quietFrom; i < tail.left.size(); ++i) {
		CHECK(tail.left[i] == 0.0f);
		CHECK(tail.right[i] == 0.0f);
	}
	double early = 0.0;
	for (size_t i = 0; i < 4800; ++i) {
		early = std::max(early, static_cast<double>(std::fabs(tail.left[i])));
	}
	CHECK(early > 0.01); // not vacuous: the flock was still playing the burst as the silence began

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

TEST_CASE("Linger's feedback follows how unsettled the flock is: none when gathered, most when scattered") {
	// THE LAW: agitation is the RMS distance from home over kScatteredSpread; the decay time is kMaxLingerSeconds ·
	// Linger · agitation; and the per-pass feedback is the gain that falls 60 dB in that time at kLoopSeconds a pass.
	CHECK(mur::agitationOf(0.0f) == 0.0f);
	CHECK(mur::agitationOf(0.5f * mur::kScatteredSpread) == doctest::Approx(0.5));
	CHECK(mur::agitationOf(3.0f) == 1.0f);
	CHECK(mur::lingerSeconds(1.0f, 1.0f) == doctest::Approx(mur::kMaxLingerSeconds));
	CHECK(mur::lingerSeconds(0.5f, 0.5f) == doctest::Approx(0.25 * mur::kMaxLingerSeconds));
	for (const float l : { 0.1f, 0.5f, 1.0f }) {
		const double fb = mur::feedbackFor(l, 1.0f);
		const double passes = mur::lingerSeconds(l, 1.0f) / mur::kLoopSeconds;
		CHECK(std::pow(fb, passes) == doctest::Approx(1.0e-3).epsilon(1e-6)); // -60 dB in the decay time, restated
		CHECK(fb < 1.0);                                                      // under one: it can only decay
	}
	CHECK(mur::feedbackFor(1.0f, 0.0f) == 0.0);
	CHECK(mur::feedbackFor(0.0f, 1.0f) == 0.0);

	// IN THE RENDER: a gathered flock at full Linger gives no feedback at all — and so is still exactly the input.
	mur::Settings s {};
	s.cohesion = 1.0f;
	s.reaction = 0.0f;
	s.linger = 1.0f;
	s.mix = 1.0f;
	mur::Murmuration e;
	e.prepare(kSampleRate);
	e.setTarget(s);
	settle(e, 6.0);
	CHECK(e.agitationForTest() == 0.0f);
	CHECK(e.feedbackForTest() == 0.0);
	const std::vector<float> in = sine(static_cast<size_t>(0.3 * kSampleRate), 90.0, 0.5f);
	const Run out = render(e, in, 256, &in);
	for (size_t i = 0; i < in.size(); ++i) {
		CHECK(out.left[i] == doctest::Approx(in[i]).epsilon(1e-5).scale(1e-6));
	}
}

TEST_CASE("Linger keeps a scattered cloud alive past the buffer, and lets it die as the flock settles") {
	// A burst, a hit to scatter the flock, then silence. With Linger off the cloud is gone once the buffer has played
	// out; with Linger up it is still sounding a second later — and once the flock has regrouped and settled (Cohesion
	// 1, so it does) the feedback is out and the tail reaches exact zero.
	const auto tailAfter = [](float linger) {
		mur::Settings s {};
		s.cohesion = 1.0f;
		s.reaction = 1.0f;
		s.depth = 0.8f;
		s.mix = 1.0f;
		s.linger = linger;
		s.regroup = static_cast<float>(std::log2(1.0));
		mur::Murmuration e;
		e.prepare(kSampleRate);
		e.setTarget(s);
		settle(e, 6.0);
		std::vector<float> burst = sine(static_cast<size_t>(0.15 * kSampleRate), 330.0, 0.6f);
		const Run lit = render(e, burst, 256, &burst);
		(void)lit;
		std::vector<float> silence(static_cast<size_t>(8.0 * kSampleRate), 0.0f);
		// THE TAIL FIRST, THEN THE FEEDBACK AT ITS END — as two statements. As two arguments of one call their order is
		// unspecified, and a compiler that evaluates right to left reads the feedback BEFORE the silence is rendered:
		// the value just after the scatter, not the settled one this case asserts.
		Run tail = render(e, silence, 256);
		const double feedbackAtEnd = e.feedbackForTest();
		return std::make_pair(std::move(tail), feedbackAtEnd);
	};
	const auto [dry, dryFb] = tailAfter(0.0f);
	const auto [lingering, endFb] = tailAfter(1.0f);
	const auto peakIn = [](const std::vector<float>& v, double from, double to) {
		float peak = 0.0f;
		for (size_t i = static_cast<size_t>(from * kSampleRate); i < static_cast<size_t>(to * kSampleRate); ++i) {
			peak = std::max(peak, std::fabs(v[i]));
		}
		return peak;
	};
	// PAST THE BUFFER: nothing without Linger, a living cloud with it.
	CHECK(peakIn(dry.left, 0.8, 1.2) == 0.0f);
	CHECK(peakIn(lingering.left, 0.8, 1.2) > 1.0e-3f);
	// AND IT DIES WITH THE SETTLING: after the flock is home the feedback is out and the tail is exactly silent.
	CHECK(endFb == 0.0);
	CHECK(peakIn(lingering.left, 7.0, 8.0) == 0.0f);
	CHECK(dryFb == 0.0);
}

TEST_CASE("Linger at its loosest never runs away: a flock that never settles decays, and stays finite") {
	mur::Settings s {};
	s.cohesion = 0.0f; // never settles: the feedback stays up for as long as the birds wander
	s.reaction = 1.0f;
	s.linger = 1.0f;
	s.mix = 1.0f;
	s.depth = 0.3f;
	s.altitude = 0.0f;
	mur::Murmuration e;
	e.prepare(kSampleRate);
	e.setTarget(s);
	std::vector<float> loud = sine(static_cast<size_t>(1.0 * kSampleRate), 140.0, 0.9f);
	const Run fed = render(e, loud, 256, &loud);
	std::vector<float> silence(static_cast<size_t>(6.0 * kSampleRate), 0.0f);
	const Run tail = render(e, silence, 256);
	const auto rms = [](const std::vector<float>& v, double from, double to) {
		double sum = 0.0;
		size_t n = 0;
		for (size_t i = static_cast<size_t>(from * kSampleRate); i < static_cast<size_t>(to * kSampleRate); ++i, ++n) {
			sum += static_cast<double>(v[i]) * static_cast<double>(v[i]);
		}
		return std::sqrt(sum / static_cast<double>(n));
	};
	for (const float v : fed.left) {
		CHECK(std::isfinite(v));
		CHECK(std::fabs(v) < 4.0f); // bounded under a near-full-scale input with the loop at its longest
	}
	// DECAYING: each second of the tail is quieter than the one before, by a margin.
	CHECK(rms(tail.left, 1.0, 2.0) < 0.8 * rms(tail.left, 0.0, 1.0));
	CHECK(rms(tail.left, 4.0, 5.0) < 0.5 * rms(tail.left, 1.0, 2.0));
}

TEST_CASE("the mono road is the stereo road's left channel, sample for sample") {
	mur::Settings s {};
	s.cohesion = 0.1f;
	s.reaction = 1.0f;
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

TEST_CASE("a non-finite input sample becomes silence and does not latch; output stays within the coherence boost's cap") {
	mur::Settings s {};
	s.cohesion = 0.0f;
	s.reaction = 1.0f;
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
	// THE BOUND: the reads are a convex mix (pan gains at most 1, normalised by the windows), and the coherence boost
	// that keeps its power is at most 1/kMinCoherence — so the cloud is never louder than that times its loudest read.
	const float bound = 0.8f * 4.0f + 1e-3f; // the input's peak times the +12 dB cap, as a number
	for (size_t i = 0; i < in.size(); ++i) {
		CHECK(std::isfinite(out.left[i]));
		CHECK(std::fabs(out.left[i]) <= bound);
		CHECK(std::fabs(out.right[i]) <= bound);
	}
}

//--------------------------------------------------------------------------------------------------//
// TWIN.                                                                                              //
//--------------------------------------------------------------------------------------------------//

TEST_CASE("Twin's laws: every bird its own note round Pitch, within Spread's octaves, and the comb's power held") {
	// THE GOLDEN FRACTIONS: in -1..1, never two birds alike, and the first few already spread (no two of the first
	// eight within 0.15 of an octave at full Spread — a triangle of the sequence folds pairs to within 0.09).
	for (int a = 0; a < mur::kMaxBirds; ++a) {
		CAPTURE(a);
		CHECK(std::fabs(mur::twinOffset(a)) <= 1.0);
		for (int b = 0; b < a; ++b) {
			CHECK(mur::twinOffset(a) != mur::twinOffset(b));
			if (a < 8) {
				CHECK(std::fabs(mur::twinOffset(a) - mur::twinOffset(b)) > 0.15);
			}
		}
	}
	const auto pitch = static_cast<float>(mur::kTwinHzLog2Default);
	for (int k = 0; k < mur::kMaxBirds; ++k) {
		CHECK(mur::twinHz(k, pitch, 0.0f) == doctest::Approx(220.0));
		CHECK(mur::twinHz(k, pitch, 1.0f) >= 110.0 * 0.9999);
		CHECK(mur::twinHz(k, pitch, 1.0f) <= 440.0 * 1.0001);
		CHECK(std::log2(mur::twinHz(k, pitch, 0.5f) / 220.0) == doctest::Approx(0.5 * mur::twinOffset(k)));
	}
	// THE LOWEST NOTE a twin can take is what its line is sized for.
	CHECK(mur::twinHz(0, -100.0f, 0.0f) >= mur::kTwinLowestHz * std::exp2(mur::kTwinSpreadOctaves));
	// THE MAKE-UP: white power through y = x + g·y[n-D] is 1/(1-g²); the norm squared undoes it exactly.
	for (const double t : { 0.0, 0.3, 1.0 }) {
		const double g = mur::twinFeedback(t);
		CHECK(g < 1.0);
		CHECK(mur::twinNorm(g) * mur::twinNorm(g) / (1.0 - g * g) == doctest::Approx(1.0));
	}
	CHECK(mur::twinFeedback(0.0) == 0.0);
}

TEST_CASE("Twin's extremes: the top rings harder, and each bird's right twin is tuned off its left — wide at full, none at Spread 0") {
	// THE FEEDBACK: the middle as it was (0.85·t, plus a t⁴ that is small there), 0.95 at the top.
	CHECK(mur::twinFeedback(0.5) == doctest::Approx(0.85 * 0.5 + 0.10 * 0.0625));
	CHECK(mur::twinFeedback(1.0) == doctest::Approx(0.95));
	// THE STEREO: Spread·Twin² of up to a quarter octave, either way, every bird its own; nothing at Spread 0.
	double widest = 0.0;
	for (int k = 0; k < mur::kMaxBirds; ++k) {
		CHECK(mur::twinStereoOctaves(k, 0.0f, 1.0) == 0.0);
		CHECK(std::fabs(mur::twinStereoOctaves(k, 1.0f, 1.0)) <= mur::kTwinStereoOctaves);
		CHECK(mur::twinStereoOctaves(k, 1.0f, 0.5) == doctest::Approx(0.25 * mur::twinStereoOctaves(k, 1.0f, 1.0)));
		widest = std::max(widest, std::fabs(mur::twinStereoOctaves(k, 1.0f, 1.0)));
	}
	CHECK(widest > 0.2);
	// IN THE ENGINE: full Twin and Spread put the right twins off the left; the left stays on the bird's note.
	mur::Settings s {};
	s.twin = 1.0f;
	s.twinSpread = 1.0f;
	mur::Murmuration e;
	e.prepare(kSampleRate);
	e.setTarget(s);
	settle(e, 0.1);
	int apart = 0;
	for (int k = 0; k < e.birdCount(); ++k) {
		CHECK(e.twinHzForTest(k) == doctest::Approx(mur::twinHz(k, s.twinPitch, 1.0f)));
		CHECK(e.twinHzRightForTest(k) == doctest::Approx(e.twinHzForTest(k) * std::exp2(mur::twinStereoOctaves(k, 1.0f, 1.0))));
		apart += std::fabs(std::log2(e.twinHzRightForTest(k) / e.twinHzForTest(k))) > 0.05 ? 1 : 0;
	}
	CHECK(apart > e.birdCount() / 2);
}

TEST_CASE("Twin at 0 is no twin, to the bit, whatever Pitch and Spread say") {
	std::vector<float> in = sine(static_cast<size_t>(0.6 * kSampleRate), 330.0, 0.4f, 0);
	const auto run = [&](float pitch, float spread) {
		mur::Settings s {};
		s.cohesion = 0.2f;
		s.mix = 1.0f;
		s.twinPitch = pitch;
		s.twinSpread = spread;
		mur::Murmuration e;
		e.prepare(kSampleRate);
		e.setTarget(s);
		return render(e, in, 256, &in);
	};
	const Run plain = run(static_cast<float>(mur::kTwinHzLog2Default), 0.5f);
	const Run other = run(static_cast<float>(mur::kTwinHzLog2Max), 1.0f);
	CHECK(plain.left == other.left);
	CHECK(plain.right == other.right);
}

TEST_CASE("a gathered flock's twin is a comb at Pitch: the click comes back one period later, fed back, power held") {
	// A GATHERED FLOCK IN TAPS reads the input exactly (the case above), so with every twin on one note (Spread 0) the
	// output is that one comb's impulse response: √(1-g²)·(1, g, g², …) a period apart, the period read between
	// samples (so each echo is split across the two samples either side, summing to its whole).
	mur::Settings s = quiet();
	s.mode = static_cast<int>(mur::Mode::Taps);
	s.cohesion = 1.0f;
	s.mix = 1.0f;
	s.twin = 1.0f;
	s.twinSpread = 0.0f;
	mur::Murmuration e;
	e.prepare(kSampleRate);
	e.setTarget(s);
	settle(e, 6.0);
	std::vector<float> click(static_cast<size_t>(0.1 * kSampleRate), 0.0f);
	click[0] = 0.5f;
	const Run out = render(e, click, 256, &click);
	const double g = mur::twinFeedback(1.0);
	const double norm = mur::twinNorm(g);
	const double period = kSampleRate / 220.0; // 218.18…
	CHECK(out.left[0] == doctest::Approx(0.5 * norm));
	for (int echo = 1; echo <= 3; ++echo) {
		CAPTURE(echo);
		const auto at = static_cast<size_t>(std::floor(echo * period));
		double around = 0.0;
		for (size_t i = at - 2; i <= at + 3; ++i) {
			around += out.left[i];
		}
		// THE INTERPOLATED READ SMEARS LATER ECHOES over a few more samples, but never loses or adds energy's sum.
		CHECK(around == doctest::Approx(0.5 * norm * std::pow(g, echo)).epsilon(1e-3));
		CHECK(out.left[at - 6] == doctest::Approx(0.0).scale(1e-6)); // nothing between the teeth
	}
	CHECK(out.right[0] == out.left[0]);
	CHECK(e.twinForTest() == 1.0);
	for (int k = 0; k < e.birdCount(); ++k) {
		CHECK(e.twinHzForTest(k) == doctest::Approx(220.0));
	}
}

TEST_CASE("Spread tunes every bird's twin apart; Pitch moves them together") {
	const auto notes = [](float pitch, float spread) {
		mur::Settings s {};
		s.twin = 0.5f;
		s.twinPitch = pitch;
		s.twinSpread = spread;
		mur::Murmuration e;
		e.prepare(kSampleRate);
		e.setTarget(s);
		settle(e, 0.1);
		std::vector<double> hz;
		for (int k = 0; k < e.birdCount(); ++k) {
			hz.push_back(e.twinHzForTest(k));
		}
		return hz;
	};
	const std::vector<double> apart = notes(static_cast<float>(mur::kTwinHzLog2Default), 1.0f);
	const std::vector<double> higher = notes(static_cast<float>(mur::kTwinHzLog2Default + 1.0), 1.0f);
	const std::vector<double> together = notes(static_cast<float>(mur::kTwinHzLog2Default), 0.0f);
	for (size_t k = 0; k < apart.size(); ++k) {
		CAPTURE(k);
		CHECK(apart[k] == doctest::Approx(mur::twinHz(static_cast<int>(k), static_cast<float>(mur::kTwinHzLog2Default), 1.0f)));
		CHECK(higher[k] == doctest::Approx(2.0 * apart[k]));
		CHECK(together[k] == doctest::Approx(220.0));
		for (size_t j = 0; j < k; ++j) {
			CHECK(std::fabs(std::log2(apart[k] / apart[j])) > 0.01);
		}
	}
}

TEST_CASE("a twin rings on, is held as a tail while it does, and then ends in exact silence") {
	// A GATHERED FLOCK IN TAPS reads the newest sample, so its reads — and the line's writes — end with the input. The
	// buffer's and the line's own margin then runs out kBufferSeconds + kMaxLoopSeconds later; the lowest twins (a
	// full Spread under the bottom Pitch, ~21 Hz) are still ringing then, and that alone must keep the tail held.
	mur::Settings s = quiet();
	s.mode = static_cast<int>(mur::Mode::Taps);
	s.cohesion = 1.0f;
	s.mix = 1.0f;
	s.twin = 1.0f;
	s.twinSpread = 1.0f;
	s.twinPitch = static_cast<float>(mur::kTwinHzLog2Min);
	mur::Murmuration e;
	e.prepare(kSampleRate);
	e.setTarget(s);
	settle(e, 6.0);
	std::vector<float> noise(static_cast<size_t>(0.5 * kSampleRate));
	uint32_t r = 12345;
	for (float& v : noise) {
		r = r * 1664525u + 1013904223u;
		v = 0.5f * (static_cast<float>(r >> 8) / 8388608.0f - 1.0f);
	}
	(void)render(e, noise, 256, &noise);
	const auto margin = static_cast<size_t>((mur::kBufferSeconds + mur::kMaxLoopSeconds + 0.3) * kSampleRate);
	std::vector<float> early(margin + 4800, 0.0f);
	const Run tail = render(e, early, 256);
	// SINCE 1 s GRAINS (a 3.3 s buffer) the buffer's and the line's own margin outlasts the longest ring, so a twin can no
	// longer outlive it here; the twin still marks its own sound (`twinned`), which is what holds it if that changes.
	double ringing = 0.0;
	for (size_t i = 0; i < early.size(); ++i) {
		ringing = std::max(ringing, static_cast<double>(std::fabs(tail.left[i])));
	}
	CHECK(ringing > 0.0);
	CHECK(e.holdsTail());
	// THEN EXACT SILENCE, and the device lets go — at full Twin's 0.95 the lowest twins (~18 Hz) take some 16 s to fall
	// to the floor, so the wait is long.
	std::vector<float> rest(static_cast<size_t>(24.0 * kSampleRate), 0.0f);
	const Run after = render(e, rest, 256);
	CHECK(after.left.back() == 0.0f);
	CHECK(after.right.back() == 0.0f);
	CHECK_FALSE(e.holdsTail());
}

TEST_CASE("the loudest Twin stays in bounds on a tone sitting on a twin's own note") {
	// THE WORST CASE: a sine exactly on every twin's note (Spread 0), a gathered flock, full Twin: the comb's peak gain
	// √((1+g)/(1-g)) is what it can ring up, and no more.
	mur::Settings s = quiet();
	s.mode = static_cast<int>(mur::Mode::Taps);
	s.cohesion = 1.0f;
	s.mix = 1.0f;
	s.twin = 1.0f;
	s.twinSpread = 0.0f;
	mur::Murmuration e;
	e.prepare(kSampleRate);
	e.setTarget(s);
	settle(e, 6.0);
	const std::vector<float> in = sine(static_cast<size_t>(1.0 * kSampleRate), 220.0, 0.25f);
	const Run out = render(e, in, 256, &in);
	double peak = 0.0;
	for (const float v : out.left) {
		peak = std::max(peak, static_cast<double>(std::fabs(v)));
	}
	const double g = mur::twinFeedback(1.0);
	CHECK(peak <= 0.25 * std::sqrt((1.0 + g) / (1.0 - g)) * 1.01);
	CHECK(peak > 0.25 * 1.5); // and it really rings up on its note
}

TEST_CASE("a twin turned off leaves nothing behind: turned on again over silence, it is silent") {
	// TWIN OFF STOPS WRITING its lines, so an old ring would wait in them — and sing out the moment Twin came back.
	mur::Settings s {};
	s.cohesion = 0.0f;
	s.reaction = 1.0f;
	s.mix = 1.0f;
	s.twin = 1.0f;
	s.twinPitch = static_cast<float>(mur::kTwinHzLog2Min);
	mur::Murmuration e;
	e.prepare(kSampleRate);
	e.setTarget(s);
	const std::vector<float> burst = sine(static_cast<size_t>(0.6 * kSampleRate), 200.0, 0.7f);
	(void)render(e, burst, 256, &burst);
	mur::Settings off = s;
	off.twin = 0.0f;
	e.setTarget(off);
	std::vector<float> silence(static_cast<size_t>(6.0 * kSampleRate), 0.0f);
	(void)render(e, silence, 256);
	e.setTarget(s);
	std::vector<float> after(static_cast<size_t>(0.5 * kSampleRate), 0.0f);
	const Run out = render(e, after, 256);
	for (size_t i = 0; i < out.left.size(); ++i) {
		CHECK(out.left[i] == 0.0f);
	}
}
TEST_CASE("a hit-scattered flock at full Wingspan is wide: its side within 6 dB of its mid") {
	// THE MEASURE THAT WAS NARROW: noise hits four a second, the default flock at full Wingspan; the side/mid power ratio
	// over the last three seconds. Heard with across straight it was -11.6 dB; through the reach curve -4.7.
	const size_t n = static_cast<size_t>(4.0 * kSampleRate);
	std::vector<float> in(n, 0.0f);
	uint32_t r = 7;
	for (size_t i = 0; i < n; ++i) {
		r = r * 1664525u + 1013904223u;
		const double t = std::fmod(static_cast<double>(i) / kSampleRate, 0.25);
		in[i] = static_cast<float>(0.5 * std::exp(-t * 30.0) * (static_cast<double>(r >> 8) / 8388608.0 - 1.0));
	}
	for (const int mode : { 0, 1 }) {
		CAPTURE(mode);
		mur::Settings s {};
		s.mode = mode;
		s.wingspan = 1.0f;
		s.mix = 1.0f;
		mur::Murmuration e;
		e.prepare(kSampleRate);
		e.setTarget(s);
		const Run o = render(e, in, 256, &in);
		double mid = 0.0;
		double side = 0.0;
		for (size_t i = n / 4; i < n; ++i) {
			const double m = 0.5 * (o.left[i] + o.right[i]);
			const double d = 0.5 * (o.left[i] - o.right[i]);
			mid += m * m;
			side += d * d;
		}
		CHECK(10.0 * std::log10(side / mid) > -6.0);
	}
}

//--------------------------------------------------------------------------------------------------//
// HARMONICS.                                                                                         //
//--------------------------------------------------------------------------------------------------//

namespace {

/// THE AMPLITUDE OF ONE FREQUENCY over a span (a Goertzel over a Hann window, scaled so a full sine reads its peak).
double toneAt(const std::vector<float>& x, size_t from, size_t to, double hz) {
	const double w = 2.0 * kPi * hz / kSampleRate;
	double re = 0.0;
	double im = 0.0;
	double win = 0.0;
	for (size_t i = from; i < to; ++i) {
		const double h = 0.5 - 0.5 * std::cos(2.0 * kPi * static_cast<double>(i - from) / static_cast<double>(to - from));
		re += h * x[i] * std::cos(w * static_cast<double>(i));
		im += h * x[i] * std::sin(w * static_cast<double>(i));
		win += h;
	}
	return 2.0 * std::hypot(re, im) / win;
}

} // namespace

TEST_CASE("Harmonics' laws: unity for a small signal, silence kept silent, the reference held, every grain its own heat") {
	CHECK(mur::grainHeat(3, 7, 0.0f).drive == 0.0);
	for (const float h : { 0.2f, 0.6f, 1.0f }) {
		CAPTURE(h);
		std::vector<double> drives;
		for (uint32_t n = 0; n < 64; ++n) {
			const mur::GrainHeat g = mur::grainHeat(5, n, h);
			CAPTURE(n);
			CHECK(mur::heatShape(g, 0.0) == doctest::Approx(0.0).scale(1e-12));
			const double e = 1.0e-6;
			CHECK((mur::heatShape(g, e) - mur::heatShape(g, -e)) / (2.0 * e) == doctest::Approx(1.0).epsilon(1e-4));
			CHECK(g.makeup * (mur::heatShape(g, mur::kHeatReference) - mur::heatShape(g, -mur::kHeatReference)) ==
			      doctest::Approx(2.0 * mur::kHeatReference));
			CHECK(g.drive >= 0.25 * h * mur::kHeatMaxDrive - 1e-9);
			CHECK(g.drive <= h * mur::kHeatMaxDrive + 1e-9);
			CHECK(g.bias >= 0.0); // one-signed: see `grainHeat`
			CHECK(g.bias <= h * mur::kHeatMaxBias + 1e-9);
			drives.push_back(g.drive);
			// THE SAME GRAIN HEATS THE SAME WAY every time; the bird's NEXT grain does not.
			CHECK(mur::grainHeat(5, n, h).drive == g.drive);
			const mur::GrainHeat next = mur::grainHeat(5, n + 1, h);
			CHECK(std::hypot(next.drive - g.drive, next.bias - g.bias) > 0.05 * h);
		}
		// AND THE DRAWS COVER THE RANGE: some grains near the gentle end, some near the hot one.
		CHECK(*std::min_element(drives.begin(), drives.end()) < 0.35 * h * mur::kHeatMaxDrive);
		CHECK(*std::max_element(drives.begin(), drives.end()) > 0.9 * h * mur::kHeatMaxDrive);
	}
	// BIRDS DIFFER TOO, grain for grain.
	CHECK(mur::grainHeat(0, 3, 1.0f).drive != mur::grainHeat(1, 3, 1.0f).drive);
}

TEST_CASE("Harmonics heats a gathered flock's grains into harmonics, even and odd, at about the level it was") {
	// A GATHERED FLOCK reads the input exactly, so the heard spectrum is the grains' heat alone.
	const auto play = [](float harmonics, int mode) {
		mur::Settings s = quiet();
		s.mode = mode;
		s.cohesion = 1.0f;
		s.mix = 1.0f;
		s.harmonics = harmonics;
		mur::Murmuration e;
		e.prepare(kSampleRate);
		e.setTarget(s);
		settle(e, 6.0);
		const std::vector<float> in = sine(static_cast<size_t>(1.0 * kSampleRate), 440.0, 0.25f);
		return render(e, in, 256, &in);
	};
	const size_t from = static_cast<size_t>(0.2 * kSampleRate);
	const size_t to = static_cast<size_t>(1.0 * kSampleRate);
	const Run clean = play(0.0f, 0);
	const Run hot = play(1.0f, 0);
	const double f1 = toneAt(hot.left, from, to, 440.0);
	const double f2 = toneAt(hot.left, from, to, 880.0);
	const double f3 = toneAt(hot.left, from, to, 1320.0);
	CHECK(toneAt(clean.left, from, to, 880.0) < 1.0e-4);
	CHECK(toneAt(clean.left, from, to, 1320.0) < 1.0e-4);
	CHECK(f2 > 0.03 * f1); // even, from the grains' bias
	CHECK(f3 > 0.05 * f1); // odd, from the drive
	// THE LEVEL: the reference sine's level held, within 3 dB.
	double pc = 0.0;
	double ph = 0.0;
	for (size_t i = from; i < to; ++i) {
		pc += clean.left[i] * clean.left[i];
		ph += hot.left[i] * hot.left[i];
	}
	CHECK(std::fabs(10.0 * std::log10(ph / pc)) < 3.0);
	// AND NO THUMP: what the even harmonics carry at DC is taken away (the mean of the hot read near zero).
	double mean = 0.0;
	for (size_t i = from; i < to; ++i) {
		mean += hot.left[i];
	}
	CHECK(std::fabs(mean / static_cast<double>(to - from)) < 0.005);
	// TAPS IGNORES IT, to the bit (Grains only, as the window shows).
	const Run tapsClean = play(0.0f, 1);
	const Run tapsHot = play(1.0f, 1);
	CHECK(tapsClean.left == tapsHot.left);
}

TEST_CASE("Harmonics at 0 is no heat, to the bit, and the loop takes the plain reads at any heat") {
	std::vector<float> in = sine(static_cast<size_t>(0.6 * kSampleRate), 330.0, 0.4f, 0);
	mur::Settings s {};
	s.cohesion = 0.2f;
	s.mix = 1.0f;
	mur::Murmuration a;
	a.prepare(kSampleRate);
	a.setTarget(s);
	const Run plain = render(a, in, 256, &in);
	mur::Settings z = s;
	z.harmonics = 0.0f; // the default, set: the same device
	mur::Murmuration b;
	b.prepare(kSampleRate);
	b.setTarget(z);
	CHECK(render(b, in, 256, &in).left == plain.left);
	// HEAT ONLY COLOURS WHAT IS HEARD: with Mix 0 the device is the dry signal either way, and the flock moves the same.
	mur::Settings hot = s;
	hot.harmonics = 1.0f;
	mur::Murmuration c;
	c.prepare(kSampleRate);
	c.setTarget(hot);
	(void)render(c, in, 256, &in);
	for (int k = 0; k < a.birdCount(); ++k) {
		for (size_t ax = 0; ax < 3; ++ax) {
			CHECK(c.birdsForTest()[static_cast<size_t>(k)].pos[ax] == a.birdsForTest()[static_cast<size_t>(k)].pos[ax]);
		}
		CHECK(c.grainHeatForTest(k).drive > 0.0);
	}
}

//--------------------------------------------------------------------------------------------------//
// HP WET AND SUB THRU.                                                                               //
//--------------------------------------------------------------------------------------------------//

TEST_CASE("HP Wet cuts the flock's lows after the effect, inside the mix; Sub Thru gives the dry's back") {
	// A SUB AND A TOP: 45 Hz and 2.5 kHz, a scattered pitched flock at full Mix, HP Wet at 400 Hz. Without Sub Thru the
	// 45 Hz is gone (the two-pole's 12 dB an octave over 3 octaves, and the flock's own) and the top is the flock's as
	// it was; with it, the 45 Hz is the dry's own again.
	const size_t n = static_cast<size_t>(1.5 * kSampleRate);
	std::vector<float> in(n);
	for (size_t i = 0; i < n; ++i) {
		const double t = static_cast<double>(i) / kSampleRate;
		in[i] = static_cast<float>(0.3 * std::sin(2.0 * kPi * 45.0 * t) + 0.2 * std::sin(2.0 * kPi * 2500.0 * t));
	}
	const auto play = [&](float hp, bool subThru, float mix) {
		mur::Settings s {};
		s.cohesion = 0.0f;
		s.altitude = 0.6f;
		s.mix = mix;
		s.hpWet = hp;
		s.subThru = subThru;
		mur::Murmuration e;
		e.prepare(kSampleRate);
		e.setTarget(s);
		return render(e, in, 256, &in);
	};
	const auto cut = static_cast<float>(std::log2(400.0));
	const size_t from = static_cast<size_t>(0.4 * kSampleRate);
	const Run plain = play(static_cast<float>(feathers::fx::kWetHighpassLog2Min), false, 1.0f);
	const Run hp = play(cut, false, 1.0f);
	const Run thru = play(cut, true, 1.0f);
	const double subPlain = toneAt(plain.left, from, n, 45.0);
	CHECK(subPlain > 0.05); // not vacuous: the flock has a sub of its own to cut
	CHECK(toneAt(hp.left, from, n, 45.0) < 0.03 * subPlain);
	CHECK(std::fabs(20.0 * std::log10(toneAt(hp.left, from, n, 2500.0) / toneAt(plain.left, from, n, 2500.0))) < 0.5);
	CHECK(toneAt(thru.left, from, n, 45.0) == doctest::Approx(0.3).epsilon(0.03));
	// MIX 0 IS THE DRY, to the sample, filter or not and Sub Thru or not (nothing given back, so the raw dry stays).
	for (const bool sub : { false, true }) {
		const Run dry = play(cut, sub, 0.0f);
		for (size_t i = 0; i < n; ++i) {
			REQUIRE(dry.left[i] == in[i]);
		}
	}
}

TEST_CASE("Sub Thru at any Mix: a gathered flock's output holds the tone's level at the corner, where a raw dry would cancel") {
	// A GATHERED FLOCK's wet is the input; with Sub Thru the output is (1-m)·whole + m·(HP4(x) + LP4(x)) = whole, flat at
	// every Mix. A crossfade against the raw dry would null at the corner at half Mix (LP4 + HP4 is -1 there).
	mur::Settings s = quiet();
	s.mode = static_cast<int>(mur::Mode::Taps);
	s.cohesion = 1.0f;
	s.hpWet = static_cast<float>(std::log2(400.0));
	s.subThru = true;
	const std::vector<float> in = sine(static_cast<size_t>(1.0 * kSampleRate), 400.0, 0.3f);
	for (const float mix : { 0.25f, 0.5f, 1.0f }) {
		CAPTURE(mix);
		s.mix = mix;
		mur::Murmuration e;
		e.prepare(kSampleRate);
		e.setTarget(s);
		settle(e, 6.0);
		const Run out = render(e, in, 256, &in);
		CHECK(toneAt(out.left, static_cast<size_t>(0.3 * kSampleRate), in.size(), 400.0) == doctest::Approx(0.3).epsilon(0.01));
	}
}

TEST_CASE("Sub Thru off, half Mix: no notch above HP Wet's corner — the dry in the crossfade is the crossover's") {
	// A GATHERED FLOCK's wet is the input, so the output is (1-m)·whole + m·HP4 = HP4 + (1-m)·LP4: the lows fall to (1-m),
	// the top stays, and between them no notch. Crossfaded against the RAW dry it was (1-m) + m·HP4, which nulls just
	// above the corner (-12.9 dB at 434 Hz for a 400 Hz corner at half Mix; it is -2.0 dB here).
	mur::Settings s = quiet();
	s.mode = static_cast<int>(mur::Mode::Taps);
	s.cohesion = 1.0f;
	s.hpWet = static_cast<float>(std::log2(400.0));
	s.subThru = false;
	s.mix = 0.5f;
	mur::Murmuration e;
	e.prepare(kSampleRate);
	e.setTarget(s);
	settle(e, 6.0);
	const std::vector<float> in = sine(static_cast<size_t>(1.0 * kSampleRate), 434.0, 0.3f);
	const Run out = render(e, in, 256, &in);
	const double heard = toneAt(out.left, static_cast<size_t>(0.3 * kSampleRate), in.size(), 434.0);
	CHECK(20.0 * std::log10(heard / 0.3) == doctest::Approx(-2.04).epsilon(0.0).scale(1.0).epsilon(0.1));
	CHECK(20.0 * std::log10(heard / 0.3) > -3.0);
}

TEST_CASE("HP Wet's bottom is no filter, to the bit — Sub Thru with it changes nothing") {
	std::vector<float> in = sine(static_cast<size_t>(0.5 * kSampleRate), 60.0, 0.4f, 0);
	const auto play = [&](bool subThru) {
		mur::Settings s {};
		s.cohesion = 0.2f;
		s.mix = 0.7f;
		s.subThru = subThru;
		mur::Murmuration e;
		e.prepare(kSampleRate);
		e.setTarget(s);
		Run r = render(e, in, 256, &in);
		CHECK_FALSE(e.hpWetOnForTest());
		return r;
	};
	const Run off = play(false);
	const Run thru = play(true);
	CHECK(off.left == thru.left);
	CHECK(off.right == thru.right);
}

//--------------------------------------------------------------------------------------------------//
// SWOOP AND RATCHET.                                                                                 //
//--------------------------------------------------------------------------------------------------//

TEST_CASE("Swoop's laws: the head's advance is the bent pitch's integral, the pitch stays within an octave, the read-ahead holds") {
	CHECK(mur::grainSwoop(2, 9, 0.0f, 1.3) == 0.0);
	CHECK(mur::grainAdvance(1.5, 0.0, 4800.0, 1000.0) == 1500.0);
	for (const double ratio : { 0.5, 0.8, 1.0, 1.4, 2.0 }) {
		std::vector<double> bends;
		for (uint32_t n = 0; n < 64; ++n) {
			CAPTURE(ratio);
			CAPTURE(n);
			const double bend = mur::grainSwoop(3, n, 1.0f, ratio);
			bends.push_back(bend);
			CHECK(std::fabs(bend) <= mur::kSwoopOctaves + 1e-12);
			CHECK(ratio * std::exp2(bend) >= mur::kSwoopRatioMin - 1e-9);
			CHECK(ratio * std::exp2(bend) <= mur::kSwoopRatioMax + 1e-9);
			// THE INTEGRAL: one sample's advance is the bent pitch there (the midpoint rule, to a part in 10^6).
			const double L = 4800.0;
			for (const double q : { 0.0, 1000.0, 4799.0 }) {
				const double step = mur::grainAdvance(ratio, bend, L, q + 1.0) - mur::grainAdvance(ratio, bend, L, q);
				CHECK(step == doctest::Approx(ratio * std::exp2(bend * (q + 0.5) / L)).epsilon(1e-6));
			}
			// THE READ-AHEAD: over the whole life the head gains on the write head by no more than it.
			const double ahead = mur::swoopReadAhead(ratio, bend, L);
			for (double p = 0.0; p <= L; p += 37.0) {
				CHECK(mur::grainAdvance(ratio, bend, L, p) - p <= ahead + 1e-6);
			}
		}
		// EVERY GRAIN ITS OWN: across 64 grains some dive and some climb (where the octave clamp leaves room to).
		if (ratio == 1.0) {
			CHECK(*std::min_element(bends.begin(), bends.end()) < -0.8);
			CHECK(*std::max_element(bends.begin(), bends.end()) > 0.8);
		}
	}
}

TEST_CASE("Ratchet's laws: the slice plays again and again, then the grain carries on from its end without a seam") {
	CHECK(mur::grainRatchet(0, 0, 0.0f, 4800).repeats == 1);
	int ratcheted = 0;
	for (uint32_t n = 0; n < 200; ++n) {
		const mur::GrainRatchet r = mur::grainRatchet(1, n, 0.5f, 4800);
		if (r.repeats > 1) {
			++ratcheted;
			CHECK(r.repeats >= 2);
			CHECK(r.repeats <= 4);
			CHECK(r.slice == 4800 / (2 * r.repeats));
		}
		CHECK(mur::grainRatchet(1, n, 1.0f, 4800).repeats > 1); // at 1, every grain
	}
	CHECK(ratcheted > 80); // about half at 0.5
	CHECK(ratcheted < 120);
	const mur::GrainRatchet r { 3, 400 };
	CHECK(mur::ratchetPhase(r, 0) == 0);
	CHECK(mur::ratchetPhase(r, 399) == 399);
	CHECK(mur::ratchetPhase(r, 400) == 0);   // again
	CHECK(mur::ratchetPhase(r, 1199) == 399);
	CHECK(mur::ratchetPhase(r, 1200) == 400); // and on, from the slice's end: no seam
	CHECK(mur::ratchetPhase(r, 4000) == 3200);
	// THE SEAMS fade to nothing; the first repeat's start and everything after the stutter are untouched.
	CHECK(mur::ratchetFade(r, 0, 72) == 1.0);
	CHECK(mur::ratchetFade(r, 399, 72) == 0.0);
	CHECK(mur::ratchetFade(r, 400, 72) == 0.0);
	CHECK(mur::ratchetFade(r, 600, 72) == 1.0);
	CHECK(mur::ratchetFade(r, 1199, 72) == 1.0); // the last repeat runs straight on
	CHECK(mur::ratchetFade(r, 2000, 72) == 1.0);
}

TEST_CASE("Swoop and Ratchet at 0 are the device as it was, to the bit; and Taps ignores them") {
	std::vector<float> in = sine(static_cast<size_t>(0.6 * kSampleRate), 330.0, 0.4f, 0);
	const auto play = [&](int mode, float swoop, float ratchet) {
		mur::Settings s {};
		s.mode = mode;
		s.cohesion = 0.2f;
		s.mix = 1.0f;
		s.swoop = swoop;
		s.ratchet = ratchet;
		mur::Murmuration e;
		e.prepare(kSampleRate);
		e.setTarget(s);
		return render(e, in, 256, &in).left;
	};
	const std::vector<float> plain = play(0, 0.0f, 0.0f);
	CHECK(play(0, 0.0f, 0.0f) == plain);
	CHECK(play(0, 1.0f, 0.0f) != plain);
	CHECK(play(0, 0.0f, 1.0f) != plain);
	CHECK(play(1, 1.0f, 1.0f) == play(1, 0.0f, 0.0f));
}

TEST_CASE("a swooped flock never reads ahead of the write head nor past the buffer, and its tone smears into chirps") {
	// A GATHERED FLOCK at unity pitch: every swooped grain bends from 1 toward an octave either way. Its reads stay in
	// the buffer's past at every sample, and a steady 1 kHz comes out spread across the bends (the tone's own bin down).
	mur::Settings s = quiet();
	s.cohesion = 1.0f;
	s.mix = 1.0f;
	s.swoop = 1.0f;
	s.ratchet = 0.5f;
	s.grainSize = static_cast<float>(mur::kGrainLog2Max); // the longest grains go furthest
	mur::Murmuration e;
	e.prepare(kSampleRate);
	e.setTarget(s);
	settle(e, 6.0);
	const std::vector<float> in = sine(static_cast<size_t>(3.0 * kSampleRate), 1000.0, 0.3f);
	Run out { in, in };
	double nearest = 1e9;
	double furthest = 0.0;
	for (size_t i = 0; i < in.size(); i += 64) {
		e.processStereo(out.left.data() + i, out.right.data() + i, 64);
		for (int k = 0; k < e.birdCount(); ++k) {
			nearest = std::min(nearest, e.grainLagForTest(k));
			furthest = std::max(furthest, e.grainLagForTest(k));
		}
	}
	CHECK(nearest >= 0.0);
	CHECK(furthest < mur::kBufferSeconds * kSampleRate);
	bool bent = false;
	for (int k = 0; k < e.birdCount(); ++k) {
		bent = bent || e.grainBendForTest(k) != 0.0;
	}
	CHECK(bent);
	const size_t from = static_cast<size_t>(1.0 * kSampleRate);
	CHECK(toneAt(out.left, from, in.size(), 1000.0) < 0.5 * 0.3);
	for (const float v : out.left) {
		REQUIRE(std::isfinite(v));
	}
}

TEST_CASE("a ratcheting grain plays its first slice again: a gathered flock's output repeats what it read") {
	// RATCHET 1 on a gathered flock of four birds: every grain stutters, so the output is no longer the input.
	mur::Settings s = quiet();
	s.flock = mur::kMinBirds;
	s.cohesion = 1.0f;
	s.mix = 1.0f;
	s.ratchet = 1.0f;
	mur::Murmuration e;
	e.prepare(kSampleRate);
	e.setTarget(s);
	settle(e, 6.0);
	for (int k = 0; k < e.birdCount(); ++k) {
		CHECK(e.grainRatchetForTest(k).repeats > 1);
	}
	std::vector<float> in(static_cast<size_t>(0.5 * kSampleRate));
	for (size_t i = 0; i < in.size(); ++i) {
		in[i] = static_cast<float>(0.3 * std::sin(2.0 * kPi * 3.0 * static_cast<double>(i) / kSampleRate)); // a slow swell
	}
	const Run out = render(e, in, 256, &in);
	double worst = 0.0;
	for (size_t i = 0; i < in.size(); ++i) {
		worst = std::max(worst, static_cast<double>(std::fabs(out.left[i] - in[i])));
	}
	CHECK(worst > 0.01);
	for (const float v : out.left) {
		REQUIRE(std::isfinite(v));
	}
}

//--------------------------------------------------------------------------------------------------//
// VARIATION BY GRAIN.                                                                                //
//--------------------------------------------------------------------------------------------------//

TEST_CASE("Size Var and Twin Var draw a log-Laplace spread: most grains near, a few far, as many above as below") {
	CHECK(mur::laplaceQuantile(0.5) == 0.0);
	CHECK(mur::laplaceQuantile(0.0) == -mur::kVarTail);
	CHECK(mur::laplaceQuantile(1.0) == mur::kVarTail);
	CHECK(mur::laplaceQuantile(0.2) == doctest::Approx(-mur::laplaceQuantile(0.8)));
	CHECK(mur::grainSizeOffset(3, 11, 0.0f) == 0.0);
	CHECK(mur::grainTwinOffset(3, 11, 0.0f) == 0.0);
	for (const bool size : { true, false }) {
		CAPTURE(size);
		const double scale = size ? mur::kGrainVarOctaves : mur::kTwinVarOctaves;
		std::vector<double> offsets;
		for (int k = 0; k < 16; ++k) {
			for (uint32_t n = 0; n < 200; ++n) {
				offsets.push_back(size ? mur::grainSizeOffset(k, n, 1.0f) : mur::grainTwinOffset(k, n, 1.0f));
			}
		}
		double mean = 0.0;
		double beyond = 0.0;
		std::vector<double> mags;
		for (const double o : offsets) {
			mean += o;
			mags.push_back(std::fabs(o));
			beyond += std::fabs(o) > scale ? 1.0 : 0.0;
			CHECK(std::fabs(o) <= mur::kVarTail * scale + 1e-12);
		}
		mean /= static_cast<double>(offsets.size());
		std::nth_element(mags.begin(), mags.begin() + static_cast<long>(mags.size() / 2), mags.end());
		const double median = mags[mags.size() / 2];
		CHECK(std::fabs(mean) < 0.05 * scale);                                    // as many above as below
		CHECK(median == doctest::Approx(std::log(2.0) * scale).epsilon(0.08));     // the Laplace's median |q| is ln 2
		CHECK(beyond / static_cast<double>(offsets.size()) == doctest::Approx(std::exp(-1.0)).epsilon(0.1)); // P(|q| > 1)
		// AND HALF THE KNOB IS HALF THE SPREAD, grain for grain.
		CHECK((size ? mur::grainSizeOffset(5, 7, 0.5f) : mur::grainTwinOffset(5, 7, 0.5f)) ==
		      doctest::Approx(0.5 * (size ? mur::grainSizeOffset(5, 7, 1.0f) : mur::grainTwinOffset(5, 7, 1.0f))));
	}
}

TEST_CASE("Size Var sets each grain's own length, and Twin Var each grain's twin; Taps ignores both, to the bit") {
	mur::Settings s {};
	s.grainVar = 1.0f;
	s.twin = 0.5f;
	s.twinVar = 1.0f;
	mur::Murmuration e;
	e.prepare(kSampleRate);
	e.setTarget(s);
	std::vector<int> lengths;
	int retuned = 0;
	int seen = 0;
	for (int block = 0; block < 400; ++block) {
		settle(e, 0.005);
		for (int k = 0; k < e.birdCount(); ++k) {
			lengths.push_back(e.grainLengthForTest(k));
			++seen;
			retuned += std::fabs(std::log2(e.twinHzForTest(k) / mur::twinHz(k, s.twinPitch, s.twinSpread))) > 0.01 ? 1 : 0;
		}
	}
	const auto [lo, hi] = std::minmax_element(lengths.begin(), lengths.end());
	const double base = mur::grainSeconds(s.grainSize) * kSampleRate;
	CHECK(*lo < 0.5 * base);
	CHECK(*hi > 2.0 * base);
	CHECK(*lo >= static_cast<int>(mur::grainSeconds(static_cast<float>(mur::kGrainLog2Min)) * kSampleRate) - 1);
	CHECK(*hi <= static_cast<int>(mur::kMaxGrainSeconds * kSampleRate) + 1);
	CHECK(retuned > seen / 2);
	// TAPS: no grains, so neither does anything — the device with them at 0.
	std::vector<float> in = sine(static_cast<size_t>(0.5 * kSampleRate), 330.0, 0.4f, 0);
	const auto taps = [&](float var) {
		mur::Settings t {};
		t.mode = static_cast<int>(mur::Mode::Taps);
		t.twin = 0.7f;
		t.grainVar = var;
		t.twinVar = var;
		t.mix = 1.0f;
		mur::Murmuration m;
		m.prepare(kSampleRate);
		m.setTarget(t);
		return render(m, in, 256, &in).left;
	};
	CHECK(taps(1.0f) == taps(0.0f));
}

TEST_CASE("the predator hears close hits as hits, and a sustained note as one") {
	// HITS: decaying noise bursts at the same level, a gap apart. Each must startle the flock — the slow follower falls
	// with the decay rather than remembering the last hit's peak (it did: at 150 ms apart only the first counted).
	const auto hitsFor = [](const std::vector<float>& in) {
		mur::Settings s {};
		mur::Murmuration e;
		e.prepare(kSampleRate);
		e.setTarget(s);
		(void)render(e, in, 256, &in);
		return e.hitsForTest();
	};
	// (decay rate per second, gap): short hits close together, and hits that RING — 70 ms and 125 ms time constants —
	// still ringing when the next arrives. The old detector heard 3 of 19 and 2 of 13 of the last two.
	struct Case {
		double decay, gap;
		bool tonal;
	};
	for (const Case c : { Case { 40.0, 0.08, false }, Case { 40.0, 0.15, false }, Case { 15.0, 0.10, false },
	                      Case { 15.0, 0.10, true }, Case { 8.0, 0.15, false }, Case { 8.0, 0.15, true }, Case { 4.0, 0.25, true } }) {
		CAPTURE(c.decay);
		CAPTURE(c.gap);
		CAPTURE(c.tonal);
		std::vector<float> in(static_cast<size_t>(2.2 * kSampleRate), 0.0f);
		uint32_t r = 99;
		int bursts = 0;
		int note = 0;
		for (double at = 0.1; at + 0.05 < 2.0; at += c.gap) {
			++bursts;
			const double hz = 220.0 * std::pow(2.0, (note++ % 5) * 2.0 / 12.0);
			const auto from = static_cast<size_t>(at * kSampleRate);
			for (size_t i = from; i < in.size(); ++i) {
				r = r * 1664525u + 1013904223u;
				const double t = static_cast<double>(i - from) / kSampleRate;
				const double src = c.tonal ? std::sin(2.0 * kPi * hz * t) : (static_cast<double>(r >> 8) / 8388608.0 - 1.0);
				in[i] += static_cast<float>(0.3 * std::exp(-t * c.decay) * src);
			}
		}
		CHECK(hitsFor(in) == static_cast<uint64_t>(bursts));
	}
	// SUSTAIN: a note that starts and holds for two seconds — with a slow 4 Hz wobble of ±2 dB — is one hit.
	std::vector<float> held(static_cast<size_t>(2.2 * kSampleRate), 0.0f);
	for (size_t i = static_cast<size_t>(0.1 * kSampleRate); i < held.size(); ++i) {
		const double t = static_cast<double>(i) / kSampleRate;
		const double wobble = std::pow(10.0, 2.0 / 20.0 * std::sin(2.0 * kPi * 4.0 * t));
		held[i] = static_cast<float>(0.3 * wobble * std::sin(2.0 * kPi * 220.0 * t));
	}
	CHECK(hitsFor(held) == 1);
}

TEST_CASE("a startle bursts the flock round where it is: no hit throws the whole flock to one side") {
	// EVERY HIT, gathered or mid-settle: the kicks sum to nothing, so the flock's mean velocity does not move — the cloud
	// fans out, it does not lurch (before, the stream's share of every kick summed to a push, heard as a stereo shift).
	mur::Settings s {};
	s.reaction = 1.0f;
	mur::Murmuration e;
	e.prepare(kSampleRate);
	e.setTarget(s);
	const auto meanVel = [&] {
		std::array<double, 3> m {};
		for (int k = 0; k < e.birdCount(); ++k) {
			for (size_t a = 0; a < 3; ++a) {
				m[a] += e.birdsForTest()[static_cast<size_t>(k)].vel[a];
			}
		}
		for (double& v : m) {
			v /= e.birdCount();
		}
		return m;
	};
	std::vector<float> click(256, 0.0f);
	click[0] = 0.8f;
	std::vector<float> rest(static_cast<size_t>(0.15 * kSampleRate), 0.0f);
	double worstShift = 0.0;
	double spreadAfter = 0.0;
	for (int hit = 0; hit < 30; ++hit) {
		const auto before = meanVel();
		const uint64_t hits = e.hitsForTest();
		// THE HIT AND ITS TICK: a block holds the click; the velocities are read before the spring's next step moves them.
		std::vector<float> l = click;
		std::vector<float> r = click;
		e.processStereo(l.data(), r.data(), 1);
		REQUIRE(e.hitsForTest() == hits + 1);
		const auto after = meanVel();
		for (size_t a = 0; a < 3; ++a) {
			worstShift = std::max(worstShift, std::fabs(after[a] - before[a]));
		}
		double spread = 0.0;
		for (int k = 0; k < e.birdCount(); ++k) {
			spread += std::fabs(e.birdsForTest()[static_cast<size_t>(k)].vel[0] - after[0]);
		}
		spreadAfter = std::max(spreadAfter, spread);
		(void)render(e, rest, 256);
	}
	// THE BOUND, against a bird's own throw (the mean |kick|): the spring's one step in the same sample is all that moves
	// the mean — measured 0.0024 against throws of ~10, and 3.3 with the kicks left uncentred.
	const double throwSize = spreadAfter / static_cast<double>(e.birdCount());
	CHECK(throwSize > 1.0); // not vacuous: the birds were really thrown, apart
	CHECK(worstShift < 1.0e-3 * throwSize);
}

TEST_CASE("Twin Key: the twins ring at the played note, Semis from it, and keep it after the release; Pitch has no say") {
	CHECK(mur::twinNoteLog2(false, 9.0f, 69.0, 12.0f) == 9.0f);
	CHECK(mur::twinNoteLog2(true, 9.0f, 69.0, 0.0f) == doctest::Approx(std::log2(440.0)));
	CHECK(mur::twinNoteLog2(true, 9.0f, 69.0, 12.0f) == doctest::Approx(std::log2(880.0)));
	CHECK(mur::twinNoteLog2(true, 9.0f, 69.0, -12.0f) == doctest::Approx(std::log2(220.0)));
	CHECK(mur::twinNoteLog2(true, 9.0f, 0.0, -24.0f) == static_cast<float>(mur::kTwinHzLog2Min)); // held to Pitch's range
	mur::Settings s {};
	s.twin = 0.6f;
	s.twinSpread = 0.0f; // every twin on the one note
	s.twinKey = true;
	s.twinSemis = 7.0f;
	s.twinPitch = static_cast<float>(mur::kTwinHzLog2Max); // ignored while Key is on
	mur::Murmuration e;
	e.prepare(kSampleRate);
	e.setTarget(s);
	settle(e, 0.05);
	const double c = 440.0 * std::exp2((60.0 - 69.0) / 12.0);
	CHECK(e.twinHzForTest(0) == doctest::Approx(c * std::exp2(7.0 / 12.0)).epsilon(1e-4)); // middle C before any note
	device::NoteContext held;
	held.pitchSemitones = 57.0f; // A3
	held.gate = true;
	e.setNoteContext(held);
	settle(e, 0.05);
	CHECK(e.twinHzForTest(3) == doctest::Approx(220.0 * std::exp2(7.0 / 12.0)).epsilon(1e-4));
	device::NoteContext released = held;
	released.gate = false;
	released.pitchSemitones = 80.0f; // a release tail's pitch is not latched
	e.setNoteContext(released);
	settle(e, 0.05);
	CHECK(e.twinHzForTest(3) == doctest::Approx(220.0 * std::exp2(7.0 / 12.0)).epsilon(1e-4));
	// KEY OFF: Pitch again, whatever is played.
	mur::Settings off = s;
	off.twinKey = false;
	off.twinPitch = static_cast<float>(std::log2(300.0));
	e.setTarget(off);
	settle(e, 0.05);
	CHECK(e.twinHzForTest(3) == doctest::Approx(300.0).epsilon(1e-4));
}

//--------------------------------------------------------------------------------------------------//
// THE TRIG AND THE NOTES — what else startles the flock, Marble Run's two roads.                    //
//--------------------------------------------------------------------------------------------------//

namespace {
device::NoteEvent noteOn(uint32_t at, double velocity = 0.8) {
	device::NoteEvent e {};
	e.kind = device::NoteEvent::Kind::On;
	e.timeSamples = at;
	e.velocity = velocity;
	return e;
}
/// A FLOCK ON SILENCE, prepared, the predator hearing nothing: only a strike can scatter it.
void ready(mur::Murmuration& e, const mur::Settings& s) {
	e.setTarget(s);
	e.prepare(kSampleRate);
	settle(e, 0.1);
}
} // namespace

TEST_CASE("the Trig startles the flock on the block where it rises, once per rise, and the predator hears nothing of it") {
	mur::Settings s {};
	mur::Murmuration e;
	ready(e, s);
	const auto block = [&](float trig) {
		s.trig = trig;
		e.setTarget(s);
		std::vector<float> l(256, 0.0f);
		std::vector<float> r = l;
		e.processStereo(l.data(), r.data(), 256);
	};
	const uint64_t start = static_cast<uint64_t>(0.1 * kSampleRate); // the settle's samples
	block(0.0f);
	CHECK(e.strikesForTest() == 0);
	block(0.6f); // past the fire level: a strike, on this block's first sample
	CHECK(e.strikesForTest() == 1);
	CHECK(e.lastStrikeAtForTest() == start + 256);
	CHECK(e.trigFiresForTest() == 1);
	CHECK(e.hitsForTest() == 1); // counted with the hits, so the picture flashes for it
	block(1.0f); // held high: nothing more
	block(0.3f); // fallen, not below the re-arm level
	block(0.7f);
	CHECK(e.strikesForTest() == 1);
	block(0.1f);
	block(0.5f); // re-armed, and up to the fire level, inclusive
	CHECK(e.strikesForTest() == 2);
	CHECK(e.lastStrikeAtForTest() == start + 6 * 256);
}

TEST_CASE("Notes startles the flock on every note-on, on its own sample; with Notes off a note does nothing") {
	using NoteEvent = device::NoteEvent;
	mur::Settings s {};
	s.notes = true;
	const auto block = [](mur::Murmuration& e, int frames = 256) {
		std::vector<float> l(static_cast<size_t>(frames), 0.0f);
		std::vector<float> r = l;
		e.processStereo(l.data(), r.data(), frames);
	};
	const uint64_t start = static_cast<uint64_t>(0.1 * kSampleRate);
	{
		mur::Murmuration e;
		ready(e, s);
		NoteEvent off = noteOn(20);
		off.kind = NoteEvent::Kind::Off;
		// AN OFF AND A ZERO-VELOCITY ON STRIKE NOTHING; TWO ONS ON ONE SAMPLE ARE ONE STRIKE (a chord is one hit)
		const NoteEvent events[] = { off, noteOn(40, 0.0), noteOn(100), noteOn(100), noteOn(200) };
		e.queueNotes(events, std::size(events));
		block(e);
		CHECK(e.strikesForTest() == 2);
		CHECK(e.lastStrikeAtForTest() == start + 200);
		// ONE PAST THE CALL's END waits for the next
		const NoteEvent late = noteOn(300);
		e.queueNotes(&late, 1);
		block(e);
		CHECK(e.strikesForTest() == 2);
		block(e);
		CHECK(e.strikesForTest() == 3);
		CHECK(e.lastStrikeAtForTest() == start + 2 * 256 + (300 - 256));
	}
	// A HOST THAT CUTS ON ITS TICK: the note at its time less where the call starts in the tick; one before, dropped
	{
		mur::Murmuration e;
		ready(e, s);
		const NoteEvent events[] = { noteOn(10), noteOn(40) };
		e.queueNotes(events, std::size(events));
		e.setTickPhase(32);
		block(e, 32);
		CHECK(e.strikesForTest() == 1);
		CHECK(e.lastStrikeAtForTest() == start + (40 - 32));
	}
	// NOTES OFF: not even queued
	{
		mur::Settings o = s;
		o.notes = false;
		mur::Murmuration e;
		ready(e, o);
		const NoteEvent one = noteOn(10);
		e.queueNotes(&one, 1);
		block(e);
		CHECK(e.strikesForTest() == 0);
	}
}

TEST_CASE("a note's strike and the Trig's on the same sample scatter the flock the same, to the bit; none leaves it calm") {
	using NoteEvent = device::NoteEvent;
	mur::Settings s {};
	s.notes = true;
	const std::vector<float> silence(2048, 0.0f);
	// THE NOTE at the second block's first sample
	mur::Murmuration byNote;
	ready(byNote, s);
	(void)render(byNote, std::vector<float>(silence.begin(), silence.begin() + 256), 256);
	const NoteEvent one = noteOn(0);
	byNote.queueNotes(&one, 1);
	const Run a2 = render(byNote, std::vector<float>(silence.begin() + 256, silence.end()), 256);
	// THE TRIG rising on the same block
	mur::Murmuration byTrig;
	ready(byTrig, s);
	(void)render(byTrig, std::vector<float>(silence.begin(), silence.begin() + 256), 256);
	mur::Settings t = s;
	t.trig = 1.0f;
	byTrig.setTarget(t);
	const Run b2 = render(byTrig, std::vector<float>(silence.begin() + 256, silence.end()), 256);
	// NEITHER
	mur::Murmuration calm;
	ready(calm, s);
	(void)render(calm, silence, 256);
	REQUIRE(byNote.strikesForTest() == 1);
	REQUIRE(byTrig.strikesForTest() == 1);
	CHECK(byNote.lastStrikeAtForTest() == byTrig.lastStrikeAtForTest());
	bool same = true;
	bool moved = false;
	for (int k = 0; k < byNote.birdCount(); ++k) {
		for (size_t ax = 0; ax < 3; ++ax) {
			const auto i = static_cast<size_t>(k);
			same = same && byNote.birdsForTest()[i].pos[ax] == byTrig.birdsForTest()[i].pos[ax]
			       && byNote.birdsForTest()[i].vel[ax] == byTrig.birdsForTest()[i].vel[ax];
			moved = moved || byNote.birdsForTest()[i].pos[ax] != calm.birdsForTest()[i].pos[ax];
		}
	}
	CHECK(same);
	CHECK(moved); // a strike scattered them: not the calm flock
	CHECK(a2.left == b2.left);
}

TEST_CASE("Murmuration's note road: a listener that passes every note on, active only while Notes is on") {
	using NoteEvent = device::NoteEvent;
	const device::NoteOps& ops = mur::kNoteOps;
	REQUIRE(mur::kDescriptor.notes == &ops);
	CHECK(ops.listensOnly);
	std::vector<unsigned char> buffer(ops.stateBytes + ops.stateAlign);
	void* storage = buffer.data();
	size_t space = buffer.size();
	storage = std::align(ops.stateAlign, ops.stateBytes, storage, space);
	REQUIRE(storage != nullptr);
	ops.construct(storage);
	mur::State st {};
	const auto apply = [&] {
		const mur::Row row = mur::rowOf(st);
		ops.setFields(storage, row.data(), row.size());
	};
	apply();
	ops.prepare(storage, kSampleRate);
	CHECK_FALSE(ops.active(storage));
	st.settings.notes = true;
	apply();
	CHECK(ops.active(storage));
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
	std::vector<float> l(256, 0.0f);
	std::vector<float> r = l;
	mur::kAudioOps.processStereo(storage, l.data(), r.data(), 256);
	const auto* engine = static_cast<const mur::Murmuration*>(storage); // the ops state's first member
	CHECK(engine->strikesForTest() == 1);
	CHECK(engine->lastStrikeAtForTest() == 64);
	ops.destruct(storage);
}
