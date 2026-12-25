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

#include "fx/candle/candle.h"
#include "fx/candle/candle_types.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

// CANDLE — every claim is a value: the drip law moving each layer's wax by the octaves the closed form gives, a frozen
// moment held at the input's level and pitch, Melt's slices summing to the input's power, the pool stopping the fall, the
// smoke rising, Halo's ears, the Stop wick's brake and spin against their laws and its return to the input to the bit,
// every addition inert at 0, and the tail reaching exact silence.

namespace candle = feathers::fx::candle;
using Engine = candle::Candle;

namespace {

constexpr double kSampleRate = 48000.0;
constexpr double kPi = 3.14159265358979323846;

struct Run {
	std::vector<float> left;
	std::vector<float> right;
};

/// A RENDER, `trig` (when given) the Trig's value per block start.
template <typename TrigAt>
Run render(Engine& e, candle::Settings s, const std::vector<float>& inL, const std::vector<float>& inR, int block, TrigAt trigAt) {
	Run r { inL, inR };
	for (size_t i = 0; i < inL.size(); i += static_cast<size_t>(block)) {
		s.trig = trigAt(i);
		e.setTarget(s);
		const int n = static_cast<int>(std::min(inL.size() - i, static_cast<size_t>(block)));
		e.processStereo(r.left.data() + i, r.right.data() + i, n);
	}
	return r;
}

Run render(Engine& e, const candle::Settings& s, const std::vector<float>& in, int block = 256) {
	return render(e, s, in, in, block, [&](size_t) { return s.trig; });
}

std::vector<float> sine(size_t frames, double hz, float level, size_t until = SIZE_MAX) {
	std::vector<float> out(frames, 0.0f);
	for (size_t i = 0; i < std::min(frames, until); ++i) {
		out[i] = static_cast<float>(level * std::sin(2.0 * kPi * hz * static_cast<double>(i) / kSampleRate));
	}
	return out;
}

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

double rms(const std::vector<float>& x, size_t from, size_t to) {
	double sum = 0.0;
	for (size_t i = from; i < to; ++i) {
		sum += static_cast<double>(x[i]) * x[i];
	}
	return std::sqrt(sum / static_cast<double>(to - from));
}

/// THE FREQUENCY of a sine-like stretch, from its upward zero crossings (interpolated), first to last.
double frequencyOf(const std::vector<float>& x, size_t from, size_t to) {
	double first = -1.0;
	double last = -1.0;
	int crossings = 0;
	for (size_t i = from + 1; i < to; ++i) {
		if (x[i - 1] < 0.0f && x[i] >= 0.0f) {
			const double t = static_cast<double>(i - 1) + x[i - 1] / static_cast<double>(x[i - 1] - x[i]);
			if (first < 0.0) {
				first = t;
			}
			else {
				++crossings;
			}
			last = t;
		}
	}
	return crossings > 0 ? crossings * kSampleRate / (last - first) : 0.0;
}

double db(double ratio) {
	return 20.0 * std::log10(ratio);
}

/// ALL WET, NOTHING ADDED: Mix 1, no Drip, Halo, Splat, Smear, Smoke, Blobs; hits off.
/// THE SLOWEST CLOCK STEP: Burn's top as a hold for a case's length (the first line that lets go is a step away).
int longestRate() {
	int best = 0;
	for (size_t d = 0; d < feathers::device::kDivisionCount; ++d) {
		if (feathers::device::kDivisionBeats[d] > feathers::device::kDivisionBeats[static_cast<size_t>(best)]) {
			best = static_cast<int>(d);
		}
	}
	return best;
}

candle::Settings allWet(candle::Wick wick) {
	candle::Settings s {};
	s.wick = static_cast<int>(wick);
	s.mix = 1.0f;
	s.drip = 0.0f;
	s.halo = 0.0f;
	s.splat = 0.0f;
	s.feedHits = false;
	return s;
}

} // namespace

TEST_CASE("Candle's laws, restated: the drip, the wax, Melt's level, the head's shadow, the tape's brake and spin") {
	// THE DRIP: heat^2 of 24 oct/s^2, half a t^2.
	CHECK(candle::accelOf(0.0f) == 0.0);
	CHECK(candle::accelOf(1.0f) == doctest::Approx(24.0));
	CHECK(candle::accelOf(0.5f) == doctest::Approx(6.0));
	CHECK(candle::fallOctaves(6.0, 1.0, 2.0) == doctest::Approx(12.0));
	CHECK(candle::dripSpeedOf(0.0f, 0.9) == 1.0);
	CHECK(candle::dripSpeedOf(1.0f, 1.0) == doctest::Approx(std::exp2(1.5)));
	// WAX: -60 dB over its seconds; at the top, the Clock — a Rate step in Melt.
	CHECK(candle::decayOver(2.0, 2.0) == doctest::Approx(1.0e-3));
	CHECK(candle::decayOver(1.0, 0.0) == 1.0);
	CHECK(candle::waxClocked(static_cast<float>(candle::kWaxLog2Max)));
	CHECK_FALSE(candle::waxClocked(2.0f));
	CHECK(candle::waxSecondsOf(candle::Wick::Melt, static_cast<float>(candle::kWaxLog2Max), 0.25) == 0.25);
	CHECK(candle::waxSecondsOf(candle::Wick::Freeze, 2.0f, 0.25) == doctest::Approx(4.0));
	CHECK(candle::clockStepSecondsOf(static_cast<int>(candle::kDefaultRate), 0.5)
	      == doctest::Approx(feathers::device::kDivisionBeats[candle::kDefaultRate] * 0.5));
	// MELT: the released slices' powers, each norm^2 g^(2(k + x)) at a share x through the slice being gathered, sum to 1
	// on average over x.
	for (const double wax : { 0.3, 4.0, 30.0 }) {
		const double slice = candle::meltSliceSeconds(wax);
		const double g = candle::decayOver(slice, wax);
		const double norm = candle::meltNormOf(slice, wax);
		double mean = 0.0;
		const int shares = 2000;
		for (int x = 0; x < shares; ++x) {
			const double at = (x + 0.5) / shares;
			double sum = 0.0;
			for (int k = 0; k < 20000; ++k) {
				sum += norm * norm * std::pow(g, 2.0 * (k + at));
			}
			mean += sum / shares;
		}
		CHECK(mean == doctest::Approx(1.0).scale(0.0).epsilon(1.0e-5));
	}
	CHECK(candle::meltSliceSeconds(0.5) == candle::kMeltLayerSeconds);
	CHECK(candle::meltSliceSeconds(24.0) == doctest::Approx(1.0));
	// THE SHADOW: -3 dB at its corner; the corner 3 octaves down at the side.
	CHECK(candle::shadowGainOf(5000.0, 5000.0) == doctest::Approx(1.0 / std::sqrt(2.0)));
	CHECK(candle::shadowHzOf(0.0) == candle::kShadowTopHz);
	CHECK(candle::shadowHzOf(-1.0) == doctest::Approx(candle::kShadowTopHz / 8.0));
	// THE TAPE: Heat 0 the longest stop, 1 the shortest; the lag is the speed's shortfall summed.
	CHECK(candle::stopSecondsOf(static_cast<float>(candle::kStopTimeLog2Max)) == doctest::Approx(4.0));
	CHECK(candle::stopSecondsOf(static_cast<float>(candle::kStopTimeLog2Min)) == doctest::Approx(0.08));
	CHECK(candle::stopSecondsOf(0.0f) == 1.0);
	const double T = 0.9;
	double lag = 0.0;
	const int steps = 90000;
	for (int i = 1; i <= steps; ++i) {
		lag += (1.0 - candle::brakeSpeed((i - 0.5) * T / steps, T)) * T / steps;
	}
	CHECK(lag == doctest::Approx(candle::brakeLag(T, T)).scale(0.0).epsilon(1.0e-6));
	CHECK(candle::brakeLag(T, T) == doctest::Approx(T / 3.0));
	CHECK(candle::brakeSpeed(0.0, T) == 1.0);
	CHECK(candle::brakeSpeed(T, T) == 0.0);
	CHECK(candle::spinSpeed(0.0, 0.4) == 0.0);
	CHECK(candle::spinSpeed(0.4, 0.4) == 1.0);
	CHECK(candle::spinSpeed(0.2, 0.4) == doctest::Approx(0.75));
	// HEAT's CURVE: even at 0, the square at the default, the fourth power at the top; the lag T / (p + 1) at the end.
	CHECK(candle::stopCurveOf(0.0f) == 1.0);
	CHECK(candle::stopCurveOf(candle::kHeatDefault) == doctest::Approx(2.0));
	CHECK(candle::stopCurveOf(1.0f) == doctest::Approx(4.0));
	CHECK(candle::brakeSpeed(0.5 * T, T, 1.0) == doctest::Approx(0.5));
	CHECK(candle::brakeSpeed(0.5 * T, T, 4.0) == doctest::Approx(1.0 - 1.0 / 16.0));
	CHECK(candle::brakeLag(T, T, 1.0) == doctest::Approx(T / 2.0));
	CHECK(candle::brakeLag(T, T, 4.0) == doctest::Approx(T / 5.0));
	CHECK(candle::spinSpeed(0.2, 0.4, 1.0) == doctest::Approx(0.5));
	// THE BACKSPIN's LAW: from the speed the tape had, through the hand's smoothstep over kBackAttackSeconds, onto the
	// whip kBackSpeed x (1 - t/R)^2 — continuous at the release, and the whip alone once the hand is in.
	CHECK(candle::backSpeed(0.0, 0.5, 0.0) == 0.0);
	CHECK(candle::backSpeed(0.0, 0.5, 0.7) == doctest::Approx(0.7));
	CHECK(std::fabs(candle::backSpeed(1.0e-4, 0.5, 0.0)) < 1.0e-4); // 3 x (t / attack)^2 x kBackSpeed, a tenth of a millisecond in
	const double afterHand = candle::kBackAttackSeconds;
	CHECK(candle::backSpeed(afterHand, 0.5, 0.7)
	      == doctest::Approx(-candle::kBackSpeed * (1.0 - afterHand / 0.5) * (1.0 - afterHand / 0.5)).scale(0.0).epsilon(1.0e-9));
	CHECK(candle::backSpeed(0.5, 0.5, 0.0) == 0.0);
	CHECK(candle::dropletsOf(0.0f) == 1);
	CHECK(candle::dropletsOf(1.0f) == candle::kMaxDroplets);
}

TEST_CASE("Freeze: a light holds the moment at the input's level and pitch, and at Wax's top it never burns away") {
	Engine e;
	e.prepare(kSampleRate);
	candle::Settings s = allWet(candle::Wick::Freeze);
	s.heat = 0.0f;
	s.wax = static_cast<float>(candle::kWaxLog2Max);
	s.rate = longestRate(); // BURN's CLOCK at its slowest: the first let-go a long step away, past this case
	const size_t frames = static_cast<size_t>(4.5 * kSampleRate);
	const std::vector<float> in = sine(frames, 1000.0, 0.5f, static_cast<size_t>(kSampleRate));
	const size_t lightAt = static_cast<size_t>(0.5 * kSampleRate);
	const Run r = render(e, s, in, in, 256, [&](size_t i) { return i >= lightAt && i < lightAt + 2048 ? 1.0f : 0.0f; });
	CHECK(e.lightsForTest() == 1);
	CHECK(e.layersForTest(Engine::Kind::Wax) == 1);
	const size_t a = static_cast<size_t>(2.0 * kSampleRate);
	const size_t b = static_cast<size_t>(2.5 * kSampleRate);
	const size_t c = static_cast<size_t>(4.0 * kSampleRate);
	const size_t d = static_cast<size_t>(4.5 * kSampleRate);
	// THE INPUT STOPPED AT 1 s: what sounds is the frozen moment, at the sine's level and pitch.
	CHECK(std::fabs(db(rms(r.left, a, b) / (0.5 / std::sqrt(2.0)))) < 1.0);
	CHECK(frequencyOf(r.left, a, b) == doctest::Approx(1000.0).scale(0.0).epsilon(0.002));
	// HELD: two seconds on, the same.
	CHECK(std::fabs(db(rms(r.left, c, d) / rms(r.left, a, b))) < 0.05);
	// HALO 0: the ears are one.
	CHECK(r.left == r.right);
}

TEST_CASE("the drip law: every hop, a layer's wax falls by accel x ((age + dt)^2 - age^2) / 2 octaves, and the output follows") {
	Engine e;
	e.prepare(kSampleRate);
	candle::Settings s = allWet(candle::Wick::Freeze);
	s.heat = 0.4f;
	s.wax = static_cast<float>(candle::kWaxLog2Max);
	s.rate = longestRate(); // BURN's CLOCK at its slowest: the first let-go a long step away, past this case
	const int hop = e.hopForTest();
	// A WHOLE NUMBER OF HOPS: the loop below hands the engine a hop at a time, and a last block that ran past the buffers'
	// end would be read and written outside them.
	const size_t frames = static_cast<size_t>(1.5 * kSampleRate) / static_cast<size_t>(hop) * static_cast<size_t>(hop);
	const std::vector<float> in = sine(frames, 4000.0, 0.5f);
	const size_t lightAt = static_cast<size_t>(0.25 * kSampleRate);
	std::vector<float> l = in;
	std::vector<float> rr = in;
	const double a = candle::accelOf(s.heat);
	const double dt = static_cast<double>(hop) / kSampleRate;
	int layer = -1;
	double lastF = 0.0;
	double lastAge = -1.0;
	int checked = 0;
	for (size_t i = 0; i < frames; i += static_cast<size_t>(hop)) {
		s.trig = i >= lightAt && i < lightAt + 2048 ? 1.0f : 0.0f;
		e.setTarget(s);
		e.processStereo(l.data() + i, rr.data() + i, hop);
		if (layer < 0) {
			for (int k = 0; k < candle::kLayers; ++k) {
				if (e.kindForTest(k) == Engine::Kind::Wax) {
					layer = k;
				}
			}
		}
		if (layer < 0 || e.kindForTest(layer) != Engine::Kind::Wax) {
			continue;
		}
		// THE LAYER's FREQUENCY, its wax's power-weighted mean: at Drip 0 every bin moves by the same ratio, so the mean does.
		double p = 0.0;
		double fp = 0.0;
		for (int k = 1; k < e.fftSizeForTest() / 2; ++k) {
			const double m = e.waxForTest(layer, k);
			p += m * m;
			fp += m * m * e.freqForTest(layer, k);
		}
		const double f = fp / p;
		const double age = e.ageForTest(layer);
		if (lastAge >= 0.0 && age > lastAge) {
			const double before = lastAge;
			const double expect = lastF * std::exp2(-0.5 * a * ((before + dt) * (before + dt) - before * before));
			CHECK(f == doctest::Approx(expect).scale(0.0).epsilon(1.0e-4));
			++checked;
		}
		lastF = f;
		lastAge = age;
	}
	CHECK(checked > 50);
	// THE FALL's TOTAL, from 4 kHz, at the layer's final age.
	CHECK(lastF * e.binHzForTest() == doctest::Approx(4000.0 * std::exp2(-candle::fallOctaves(a, 1.0, lastAge))).scale(0.0).epsilon(0.01));
}

TEST_CASE("Melt: the slices still fading sum to the input's power, so the tail is as loud as what melts into it") {
	// MEASURED, at Wax 1 s and 4 s: a held tone within 0.5 dB; noise within 2 dB (+1.8 at 1 s) — the phase-locked
	// resynthesis gives a noisy bin's neighbours its peak's phase, which a tone's lobe has and noise's does not.
	for (const float wax : { 0.0f, 2.0f }) {
		for (int kind = 0; kind < 2; ++kind) {
			Engine e;
			e.prepare(kSampleRate);
			candle::Settings s = allWet(candle::Wick::Melt);
			s.heat = 0.0f;
			s.wax = wax;
			const size_t frames = static_cast<size_t>(8.0 * kSampleRate);
			const std::vector<float> in = kind == 0 ? sine(frames, 731.0, 0.3f) : noise(frames, 0.3f);
			const Run r = render(e, s, in);
			const double change = db(rms(r.left, frames / 2, frames) / rms(in, frames / 2, frames));
			CAPTURE(wax);
			CAPTURE(kind);
			CHECK(std::fabs(change) < (kind == 0 ? 0.5 : 2.0));
		}
	}
}

TEST_CASE("Stop: the tape brakes by 1 - (t/T)^2 to silence, stays stopped while the Trig is held, spins back up and returns to the input to the bit") {
	Engine e;
	e.prepare(kSampleRate);
	candle::Settings s = allWet(candle::Wick::Stop);
	s.stopTime = -0.5f; // 0.71 s
	s.restart = -1.3219280948873622f; // 0.4 s
	const double T = candle::stopSecondsOf(s.stopTime);
	const size_t frames = static_cast<size_t>(4.0 * kSampleRate);
	const std::vector<float> in = sine(frames, 500.0, 0.5f);
	const size_t lightAt = static_cast<size_t>(0.5 * kSampleRate);
	const size_t releaseAt = lightAt + static_cast<size_t>((T + 0.5) * kSampleRate);
	std::vector<float> l = in;
	std::vector<float> rr = in;
	const int block = 64;
	int brakes = 0;
	for (size_t i = 0; i < frames; i += block) {
		s.trig = i >= lightAt && i < releaseAt ? 1.0f : 0.0f;
		e.setTarget(s);
		e.processStereo(l.data() + i, rr.data() + i, block);
		const size_t end = i + block;
		if (e.stopPhaseForTest(0) == Engine::StopPhase::Brake) {
			// A BRAKE BEFORE THE LIGHT is wrong, and the restatement below would count from the future: say so and stop.
			REQUIRE(end > lightAt);
			// THE BRAKE's CLOCK started on the light's block's first sample.
			const double t = static_cast<double>(end - lightAt) / kSampleRate;
			CHECK(e.stopSpeedForTest(0) == doctest::Approx(candle::brakeSpeed(t, T)).scale(0.0).epsilon(1.0e-6));
			// THE LAG, the speed's shortfall summed sample by sample (brakeLag is its integral).
			double lag = 0.0;
			for (size_t n = 1; n <= end - lightAt; ++n) {
				lag += 1.0 - candle::brakeSpeed(static_cast<double>(n) / kSampleRate, T);
			}
			CHECK(e.stopLagForTest(0) == doctest::Approx(lag).scale(0.0).epsilon(1.0e-6));
			CHECK(lag == doctest::Approx(candle::brakeLag(t, T) * kSampleRate).scale(0.0).epsilon(3.0 / (end - lightAt)));
			++brakes;
		}
	}
	CHECK(brakes > 100);
	// STOPPED: silence while held.
	const size_t still0 = lightAt + static_cast<size_t>((T + 0.01) * kSampleRate);
	for (size_t i = still0; i < releaseAt; ++i) {
		REQUIRE(l[i] == 0.0f);
	}
	// BACK: after the spin and the fade, the input itself.
	const size_t back = releaseAt + static_cast<size_t>((0.4 + candle::kRestartFadeSeconds + 0.01) * kSampleRate);
	for (size_t i = back; i < frames; ++i) {
		REQUIRE(l[i] == in[i]);
		REQUIRE(rr[i] == in[i]);
	}
	CHECK(e.stopPhaseForTest(0) == Engine::StopPhase::Live);
	CHECK(e.stopLagForTest(0) == 0.0); // live again: the next brake starts from the input itself
}

TEST_CASE("Stop's curve is Heat's: the tape's speed at half the stop is 1 - (1/2)^stopCurveOf(Heat), cold even and hot late") {
	for (const float heat : { 0.0f, candle::kHeatDefault, 1.0f }) {
		CAPTURE(heat);
		candle::Settings s = allWet(candle::Wick::Stop);
		s.heat = heat;
		s.stopTime = 0.0f; // 1 s
		const double T = candle::stopSecondsOf(s.stopTime);
		Engine e;
		e.prepare(kSampleRate);
		const size_t lightAt = static_cast<size_t>(0.1 * kSampleRate);
		const size_t halfAt = lightAt + static_cast<size_t>(0.5 * T * kSampleRate);
		const size_t frames = halfAt;
		const std::vector<float> in = sine(frames, 300.0, 0.3f);
		(void) render(e, s, in, in, 64, [&](size_t i) { return i >= lightAt ? 1.0f : 0.0f; });
		const double p = candle::stopCurveOf(heat);
		CHECK(e.stopSpeedForTest(0) == doctest::Approx(1.0 - std::pow(0.5, p)).scale(0.0).epsilon(0.01));
	}
}

TEST_CASE("a layer is spent at -60 dB of its own peak, as Burn says: a frozen moment is gone, exactly, a Burn after it was caught") {
	candle::Settings s = allWet(candle::Wick::Freeze);
	s.heat = 0.0f;
	s.wax = 0.0f; // Burn 1 s
	const size_t frames = static_cast<size_t>(3.0 * kSampleRate);
	const std::vector<float> in = sine(frames, 440.0, 0.5f, static_cast<size_t>(0.3 * kSampleRate));
	Engine e;
	e.prepare(kSampleRate);
	const size_t lightAt = static_cast<size_t>(0.1 * kSampleRate);
	const Run r = render(e, s, in, in, 64, [&](size_t i) { return i >= lightAt && i < lightAt + 256 ? 1.0f : 0.0f; });
	size_t last = 0;
	for (size_t i = 0; i < frames; ++i) {
		if (r.left[i] != 0.0f) {
			last = i;
		}
	}
	// CAUGHT a little after the light (the gather and a frame); GONE a Burn on, give or take the frames it overlaps — at
	// the -100 dB floor it would ring on two thirds as long again.
	const double gone = static_cast<double>(last - lightAt) / kSampleRate;
	MESSAGE("gone " << gone << " s after the light");
	CHECK(gone > 0.9);
	CHECK(gone < 1.35);
}

TEST_CASE("the tail: a frozen moment with a finite Wax burns away to exact silence, and the engine lets go") {
	Engine e;
	e.prepare(kSampleRate);
	candle::Settings s = allWet(candle::Wick::Freeze);
	s.heat = 0.3f;
	s.wax = -1.0f; // 0.5 s
	s.halo = 0.6f;
	s.splat = 0.5f;
	s.smoke = 0.4f;
	const size_t frames = static_cast<size_t>(6.0 * kSampleRate);
	const std::vector<float> in = sine(frames, 1500.0, 0.5f, static_cast<size_t>(0.6 * kSampleRate));
	const size_t lightAt = static_cast<size_t>(0.3 * kSampleRate);
	const Run r = render(e, s, in, in, 256, [&](size_t i) { return i >= lightAt && i < lightAt + 2048 ? 1.0f : 0.0f; });
	CHECK(rms(r.left, lightAt, lightAt + 24000) > 0.01);
	for (size_t i = static_cast<size_t>(5.0 * kSampleRate); i < frames; ++i) {
		REQUIRE(r.left[i] == 0.0f);
		REQUIRE(r.right[i] == 0.0f);
	}
	CHECK_FALSE(e.holdsTail());
}


namespace {

/// A FROZEN MOMENT OF `hz`, lit at 0.25 s, run for `seconds`, on settings `s` (Freeze, Wax held unless set).
Run frozen(Engine& e, candle::Settings s, double hz, double seconds, size_t inputUntil = SIZE_MAX) {
	e.prepare(kSampleRate);
	s.wick = static_cast<int>(candle::Wick::Freeze);
	const size_t frames = static_cast<size_t>(seconds * kSampleRate);
	const std::vector<float> in = sine(frames, hz, 0.5f, std::min(inputUntil, frames));
	const size_t lightAt = static_cast<size_t>(0.25 * kSampleRate);
	return render(e, s, in, in, 256, [&](size_t i) { return i >= lightAt && i < lightAt + 2048 ? 1.0f : 0.0f; });
}

/// THE WAX's MEAN FREQUENCY over every sounding layer of `kind`, in hertz (power-weighted), its smoke if `smoke`.
double meanHz(const Engine& e, Engine::Kind kind, bool smoke = false) {
	double p = 0.0;
	double fp = 0.0;
	for (int l = 0; l < candle::kLayers; ++l) {
		if (e.kindForTest(l) != kind) {
			continue;
		}
		for (int k = 1; k < e.fftSizeForTest() / 2; ++k) {
			const double m = smoke ? e.smokeForTest(l, k) : e.waxForTest(l, k);
			p += m * m;
			fp += m * m * e.freqForTest(l, k);
		}
	}
	return p > 0.0 ? fp / p * e.binHzForTest() : 0.0;
}

} // namespace

TEST_CASE("Pool: the wax stops falling at Pool's height and rings there; without one it falls out of hearing") {
	candle::Settings s = allWet(candle::Wick::Freeze);
	s.heat = 0.6f;
	s.wax = static_cast<float>(candle::kWaxLog2Max);
	s.rate = longestRate(); // BURN's CLOCK at its slowest: the first let-go a long step away, past this case
	s.pool = static_cast<float>(std::log2(200.0));
	Engine e;
	const Run r = frozen(e, s, 3000.0, 4.0, static_cast<size_t>(0.5 * kSampleRate));
	// POOLED: the wax's every bin sits at the pool's frequency, to the fraction of a bin.
	REQUIRE(e.layersForTest(Engine::Kind::Wax) == 1);
	CHECK(meanHz(e, Engine::Kind::Wax) == doctest::Approx(200.0).scale(0.0).epsilon(1.0e-4));
	// AND HEARD THERE: the output is a 200 Hz tone.
	CHECK(frequencyOf(r.left, static_cast<size_t>(3.0 * kSampleRate), static_cast<size_t>(4.0 * kSampleRate))
	      == doctest::Approx(200.0).scale(0.0).epsilon(0.005));
	// WITHOUT A POOL the same fall leaves nothing: the layer is spent below the candle.
	candle::Settings none = s;
	none.pool = static_cast<float>(candle::kPoolLog2Min);
	Engine f;
	const Run q = frozen(f, none, 3000.0, 4.0, static_cast<size_t>(0.5 * kSampleRate));
	CHECK(f.layersForTest(Engine::Kind::Wax) == 0);
	CHECK(rms(q.left, static_cast<size_t>(3.5 * kSampleRate), static_cast<size_t>(4.0 * kSampleRate)) == 0.0);
}

TEST_CASE("Smoke: a share of each layer rises by the same law as the wax falls, Smoke x kMaxSmokeShare of its power") {
	candle::Settings s = allWet(candle::Wick::Freeze);
	s.heat = 0.3f;
	s.wax = static_cast<float>(candle::kWaxLog2Max);
	s.rate = longestRate(); // BURN's CLOCK at its slowest: the first let-go a long step away, past this case
	s.smoke = 0.8f;
	Engine e;
	(void) frozen(e, s, 1000.0, 0.6);
	// THE SHARE: at release, smoke's power over the wax's and the smoke's is Smoke x kMaxSmokeShare.
	double wax = 0.0;
	double smoke = 0.0;
	int layer = -1;
	for (int l = 0; l < candle::kLayers; ++l) {
		if (e.kindForTest(l) == Engine::Kind::Wax) {
			layer = l;
		}
	}
	REQUIRE(layer >= 0);
	for (int k = 1; k < e.fftSizeForTest() / 2; ++k) {
		wax += static_cast<double>(e.waxForTest(layer, k)) * e.waxForTest(layer, k);
		smoke += static_cast<double>(e.smokeForTest(layer, k)) * e.smokeForTest(layer, k);
	}
	// (THE HOLD keeps both, and both have moved by the same octaves the other way: their geometric mean is 1 kHz.)
	CHECK(smoke / (wax + smoke) == doctest::Approx(0.8 * candle::kMaxSmokeShare).scale(0.0).epsilon(0.02));
	const double down = meanHz(e, Engine::Kind::Wax);
	const double up = meanHz(e, Engine::Kind::Wax, true);
	CHECK(down < 990.0);
	CHECK(up > 1010.0);
	CHECK(std::sqrt(down * up) == doctest::Approx(1000.0).scale(0.0).epsilon(0.01));
	// SMOKE 0: none carried.
	candle::Settings clear = s;
	clear.smoke = 0.0f;
	Engine f;
	(void) frozen(f, clear, 1000.0, 0.6);
	for (int l = 0; l < candle::kLayers; ++l) {
		for (int k = 0; k < f.fftSizeForTest() / 2; ++k) {
			REQUIRE(f.smokeForTest(l, k) == 0.0f);
		}
	}
}

TEST_CASE("Halo: a drip off to one side reaches the far ear late by the head's time and duller; at 0 the ears are one") {
	candle::Settings s = allWet(candle::Wick::Freeze);
	s.heat = 0.0f;
	s.wax = static_cast<float>(candle::kWaxLog2Max);
	s.rate = longestRate(); // BURN's CLOCK at its slowest: the first let-go a long step away, past this case
	s.halo = 1.0f;
	Engine e;
	const Run r = frozen(e, s, 600.0, 2.0, static_cast<size_t>(0.5 * kSampleRate));
	// THE PLACE of the tone's wax, restated from the engine's own: its power-weighted side x Halo.
	int layer = -1;
	for (int l = 0; l < candle::kLayers; ++l) {
		if (e.kindForTest(l) == Engine::Kind::Wax) {
			layer = l;
		}
	}
	REQUIRE(layer >= 0);
	double p = 0.0;
	double ps = 0.0;
	for (int k = 1; k < e.fftSizeForTest() / 2; ++k) {
		const double m = e.waxForTest(layer, k);
		p += m * m;
		ps += m * m * e.sideForTest(layer, k);
	}
	const double side = ps / p;
	REQUIRE(std::fabs(side) > 0.2); // the seed puts this tone well off the middle
	// THE FAR EAR's DELAY: the cross-correlation's peak lag, against kMaxItdSeconds x |side|.
	const size_t a = static_cast<size_t>(1.2 * kSampleRate);
	const size_t b = static_cast<size_t>(1.9 * kSampleRate);
	const std::vector<float>& nearEar = side > 0.0 ? r.right : r.left;
	const std::vector<float>& farEar = side > 0.0 ? r.left : r.right;
	int best = 0;
	double bestC = -1.0e30;
	for (int lag = 0; lag < 60; ++lag) {
		double c = 0.0;
		for (size_t i = a; i < b; ++i) {
			c += static_cast<double>(nearEar[i]) * farEar[i + static_cast<size_t>(lag)];
		}
		if (c > bestC) {
			bestC = c;
			best = lag;
		}
	}
	CHECK(std::fabs(best - candle::kMaxItdSeconds * std::fabs(side) * kSampleRate) <= 1.5);
	// DULLER: the far ear through the shadow, restated — at 600 Hz, and at 5 kHz where the shadow bites.
	const double shadow = candle::shadowGainOf(600.0, candle::shadowHzOf(side));
	CHECK(rms(farEar, a, b) / rms(nearEar, a, b) == doctest::Approx(shadow).scale(0.0).epsilon(0.002));
	{
		Engine h;
		const Run hr = frozen(h, s, 5000.0, 2.0, static_cast<size_t>(0.5 * kSampleRate));
		int hl = -1;
		for (int l = 0; l < candle::kLayers; ++l) {
			if (h.kindForTest(l) == Engine::Kind::Wax) {
				hl = l;
			}
		}
		REQUIRE(hl >= 0);
		double hp = 0.0;
		double hs = 0.0;
		for (int k = 1; k < h.fftSizeForTest() / 2; ++k) {
			const double m = h.waxForTest(hl, k);
			hp += m * m;
			hs += m * m * h.sideForTest(hl, k);
		}
		const double hside = hs / hp;
		const double hshadow = candle::shadowGainOf(5000.0, candle::shadowHzOf(hside));
		REQUIRE(hshadow < 0.95);
		const std::vector<float>& hNear = hside > 0.0 ? hr.right : hr.left;
		const std::vector<float>& hFar = hside > 0.0 ? hr.left : hr.right;
		// (THE SHADOW's TABLE holds |side| in kShadowSteps - 1 steps: within 3%.)
		CHECK(rms(hFar, a, b) / rms(hNear, a, b) == doctest::Approx(hshadow).scale(0.0).epsilon(0.03));
	}
	// HALO 0: the ears are one, to the bit (the Freeze case above asserts it).
}

TEST_CASE("Blobs: a clump Blob Size wide breaks off the thickest wax, falls without cling and splats into dropletsOf(Splat) droplets") {
	candle::Settings s = allWet(candle::Wick::Melt);
	s.heat = 0.2f;
	s.wax = 2.0f;
	s.blobs = 1.0f;
	s.blobSize = 0.5f;
	s.splat = 0.7f;
	s.feedHits = false;
	Engine e;
	e.prepare(kSampleRate);
	const size_t frames = static_cast<size_t>(20.0 * kSampleRate);
	const std::vector<float> in = noise(frames, 0.5f);
	(void) render(e, s, in);
	// THE RATE: Blobs x kMaxBlobsPerSecond x blobShareOf draws a second, a Bernoulli draw a hop. A loud steady input's
	// share is 1 (its rises a few percent on top at most): over ~19.8 s of wax about 59, within three standard
	// deviations; a blob breaks off at a draw when a layer is free for it, so never more blobs than draws.
	CHECK(e.blobShareForTest() >= 1.0);
	CHECK(e.blobShareForTest() < 1.1);
	const double expected = candle::kMaxBlobsPerSecond * 19.8;
	CHECK(std::fabs(static_cast<double>(e.blobDrawsForTest()) - expected) < 3.0 * std::sqrt(expected));
	CHECK(e.blobsForTest() <= e.blobDrawsForTest());
	CHECK(e.blobsForTest() > 0);
	// EVERY LANDED BLOB SPLATTED into dropletsOf(Splat) droplets, never more — fewer only when the layers are all
	// taken (a droplet rings for kDropletSeconds, so at this rate a few find none free): nine in ten and more.
	REQUIRE(e.splatsForTest() > 5);
	const uint64_t most = e.splatsForTest() * static_cast<uint64_t>(candle::dropletsOf(s.splat));
	CHECK(e.dropletsForTest() <= most);
	CHECK(static_cast<double>(e.dropletsForTest()) >= 0.9 * static_cast<double>(most));
	// THE LAW: none in silence, a quarter at a quarter of kBlobFull, the whole from kBlobFull; a rise adds its share,
	// held to kBlobShareMax.
	CHECK(candle::blobShareOf(0.0, 0.0) == 0.0);
	CHECK(candle::blobShareOf(0.25 * candle::kBlobFull, 0.0) == doctest::Approx(0.25).scale(0.0));
	CHECK(candle::blobShareOf(4.0 * candle::kBlobFull, 0.0) == 1.0);
	CHECK(candle::blobShareOf(0.0, candle::kBlobFull / candle::kBlobRiseSeconds) == doctest::Approx(1.0).scale(0.0));
	CHECK(candle::blobShareOf(0.0, -1.0) == 0.0); // a fall is no rise
	CHECK(candle::blobShareOf(candle::kBlobFull, 100.0) == candle::kBlobShareMax);
	// SILENCE IN: no draws at all, the wax or not.
	{
		Engine q;
		q.prepare(kSampleRate);
		(void) render(q, s, std::vector<float>(frames / 4, 0.0f));
		CHECK(q.blobDrawsForTest() == 0);
	}
	// AN ONSET SHAKES THEM LOOSE: quiet, then loud — the hop the level climbs, its share is above the steady whole.
	{
		std::vector<float> step = noise(frames / 10, 0.5f);
		for (size_t i = 0; i < step.size() / 2; ++i) {
			step[i] *= 0.01f;
		}
		Engine o;
		o.prepare(kSampleRate);
		double most = 0.0;
		const size_t onsetAt = step.size() / 2;
		for (size_t i = 0; i < step.size(); i += 256) {
			std::vector<float> l(step.begin() + static_cast<std::ptrdiff_t>(i), step.begin() + static_cast<std::ptrdiff_t>(std::min(step.size(), i + 256)));
			std::vector<float> r = l;
			o.setTarget(s);
			o.processStereo(l.data(), r.data(), static_cast<int>(l.size()));
			if (i >= onsetAt && i < onsetAt + 4800) {
				most = std::max(most, o.blobShareForTest());
			}
		}
		CHECK(most > 1.5);
	}
	// BLOBS 0: none, and no splats.
	candle::Settings calm = s;
	calm.blobs = 0.0f;
	Engine f;
	f.prepare(kSampleRate);
	(void) render(f, calm, in);
	CHECK(f.blobsForTest() == 0);
	CHECK(f.splatsForTest() == 0);
	// IN MELT A LIGHT KNOCKS ONE OFF, whatever Blobs is: one press of the Trig, one blob.
	Engine g;
	g.prepare(kSampleRate);
	const size_t pressAt = static_cast<size_t>(2.0 * kSampleRate);
	(void) render(g, calm, in, in, 256, [&](size_t i) { return i >= pressAt && i < pressAt + 2048 ? 1.0f : 0.0f; });
	CHECK(g.lightsForTest() == 1);
	CHECK(g.blobsForTest() == 1);
}

TEST_CASE("a splat: the blob lands with the power it broke off with, and its droplets bounce back up kRebound of its fall") {
	// ONE BLOB, KNOCKED OFF BY A LIGHT in Melt, a pool at 200 Hz so it lands well down from where it broke.
	candle::Settings s = allWet(candle::Wick::Melt);
	s.heat = 0.6f;
	s.blobs = 0.0f;
	s.splat = 1.0f;
	s.blobSize = 0.3f;
	s.pool = static_cast<float>(std::log2(200.0));
	const size_t frames = static_cast<size_t>(6.0 * kSampleRate);
	const std::vector<float> in = sine(frames, 2000.0, 0.3f);
	Engine e;
	e.prepare(kSampleRate);
	const size_t pressAt = static_cast<size_t>(1.0 * kSampleRate);
	(void) render(e, s, in, in, 256, [&](size_t i) { return i >= pressAt && i < pressAt + 2048 ? 1.0f : 0.0f; });
	REQUIRE(e.blobsForTest() == 1);
	REQUIRE(e.splatsForTest() == 1);
	// KEPT: what reached the pool is what broke off — the moves keep power, and a clump does not fade as it falls.
	CHECK(e.lastSplatPowerForTest() == doctest::Approx(e.lastBreakPowerForTest()).scale(0.0).epsilon(0.02));
	// IT FELL from 2 kHz to the pool, about 3.3 octaves; every droplet back up at least kReboundMin x kRebound of that.
	MESSAGE("fell " << e.lastSplatFallenForTest() << " octaves, least lift " << std::log2(e.lastLiftMinForTest()) << " octaves");
	CHECK(e.lastSplatFallenForTest() == doctest::Approx(std::log2(2000.0 / 200.0)).scale(0.0).epsilon(0.1));
	CHECK(std::log2(e.lastLiftMinForTest()) >= candle::kReboundMin * candle::kRebound * e.lastSplatFallenForTest() - 1.0e-9);
}

TEST_CASE("the record: Noise 0 is no noise to the bit; Play keeps it turning over silence; off, it stops with the sound") {
	const size_t frames = static_cast<size_t>(3.0 * kSampleRate);
	const std::vector<float> in = sine(frames, 440.0, 0.3f, static_cast<size_t>(1.0 * kSampleRate));
	// NOISE 0: every kind and value the same output, bit for bit.
	candle::Settings s = allWet(candle::Wick::Melt);
	s.noise = 0.0f;
	Engine a;
	a.prepare(kSampleRate);
	const Run base = render(a, s, in);
	for (int kind = 0; kind < static_cast<int>(candle::kNoiseKinds); ++kind) {
		candle::Settings t = s;
		t.noiseKind = kind;
		t.noiseValues.fill(0.9f);
		Engine b;
		b.prepare(kSampleRate);
		const Run r = render(b, t, in);
		CHECK(r.left == base.left);
		CHECK(r.right == base.right);
	}
	// PLAY: silence in, the record still plays, and the engine holds on.
	candle::Settings p = allWet(candle::Wick::Melt);
	p.noise = 1.0f;
	p.noiseKind = static_cast<int>(candle::NoiseKind::Record);
	p.play = true;
	const std::vector<float> quiet(frames, 0.0f);
	Engine c;
	c.prepare(kSampleRate);
	const Run played = render(c, p, quiet);
	CHECK(rms(played.left, frames / 2, frames) > 1.0e-3);
	CHECK(c.holdsTail());
	// OFF: over silence the record stops — exact zero once its run-out is done, and the engine lets go.
	p.play = false;
	Engine d;
	d.prepare(kSampleRate);
	const Run stopped = render(d, p, quiet);
	for (size_t i = frames / 2; i < frames; ++i) {
		REQUIRE(stopped.left[i] == 0.0f);
	}
	CHECK_FALSE(d.holdsTail());
}

TEST_CASE("the noise follows the wet against its own recent peak: whole at the wet's height however quiet, falling with it") {
	// STOP, TAPE LIVE: the wet is the input itself, so the follower's peak is the sine's.
	const auto presenceAt = [](float level, double seconds) {
		candle::Settings s = allWet(candle::Wick::Stop);
		s.noise = 1.0f;
		s.noiseKind = static_cast<int>(candle::NoiseKind::Hiss);
		Engine e;
		e.prepare(kSampleRate);
		const size_t frames = static_cast<size_t>(seconds * kSampleRate);
		(void) render(e, s, sine(frames, 440.0, level));
		return e.presenceForTest();
	};
	// A QUIET WET EXCITES IT AS FULLY AS A LOUD ONE: at its own height, the whole of Noise; under the floor, a share.
	for (const float level : { 0.05f, 0.2f, 0.5f }) {
		CAPTURE(level);
		CHECK(presenceAt(level, 0.5) == doctest::Approx(1.0).scale(0.0).epsilon(0.01));
	}
	CHECK(presenceAt(0.01f, 0.5) == doctest::Approx(0.01 / candle::kNoiseFollowFloor).scale(0.0).epsilon(0.02));
	// THE SOUND STOPS: the follower falls by Decay and the reference by kNoiseRefSeconds, so the share falls as
	// exp(-t (1/decay - 1/ref)) and the noise is gone, exactly, when it is kNoiseOff.
	const size_t frames = static_cast<size_t>(4.0 * kSampleRate);
	const size_t onFor = static_cast<size_t>(1.0 * kSampleRate);
	const float level = 0.2f;
	const std::vector<float> in = sine(frames, 440.0, level, onFor);
	candle::Settings s = allWet(candle::Wick::Stop);
	s.noise = 0.0f;
	Engine a;
	a.prepare(kSampleRate);
	const Run dry = render(a, s, in);
	s.noise = 1.0f;
	s.noiseKind = static_cast<int>(candle::NoiseKind::Hiss);
	Engine b;
	b.prepare(kSampleRate);
	const Run both = render(b, s, in);
	size_t lastNoise = 0;
	for (size_t i = 0; i < frames; ++i) {
		if (both.left[i] != dry.left[i]) {
			lastNoise = i;
		}
	}
	const double gone = static_cast<double>(lastNoise - onFor) / kSampleRate;
	const double expected = std::log(1.0 / candle::kNoiseOff) / (1.0 / candle::kNoiseRelease - 1.0 / candle::kNoiseRefSeconds);
	MESSAGE("noise gone " << gone << " s after the sound, the law " << expected << " s");
	CHECK(gone == doctest::Approx(expected).scale(0.0).epsilon(0.05));
	CHECK(gone < 1.0); // no hold
	// MELT: it follows the wax, not the input: a fifth of a second after the input stops the wax still burns, and so
	// does the noise.
	candle::Settings m = allWet(candle::Wick::Melt);
	m.noise = 1.0f;
	m.noiseKind = static_cast<int>(candle::NoiseKind::Hiss);
	Engine c;
	c.prepare(kSampleRate);
	const size_t mframes = onFor + static_cast<size_t>(0.2 * kSampleRate);
	const Run melt = render(c, m, sine(mframes, 440.0, 0.3f, onFor));
	CHECK(rms(melt.left, mframes - 2400, mframes) > 0.01); // the wax burns on
	CHECK(c.presenceForTest() > 0.3);
	// AND NOT THE DRY: Freeze with nothing caught has no wet, so a sound coming in wakes no noise.
	candle::Settings fz = allWet(candle::Wick::Freeze);
	fz.noise = 1.0f;
	fz.noiseKind = static_cast<int>(candle::NoiseKind::Hiss);
	Engine z;
	z.prepare(kSampleRate);
	(void) render(z, fz, sine(onFor, 440.0, 0.3f));
	CHECK(z.presenceForTest() == 0.0);
}

TEST_CASE("the noise's follower: Attack rises and Decay falls as time constants; Attack's bottom is at once") {
	// STOP, TAPE LIVE: the follower hears the input itself. A level of 0.2 for a second, then silence: the share rises
	// to the whole (the reference is the level itself) by 1 - exp(-t / attack), and falls by exp(-t / decay) over the
	// reference's own fall, exp(-t / kNoiseRefSeconds) (the presence's smoothing, 5 ms, is a percent or so of either).
	const auto presenceAt = [](float attackLog2, float decayLog2, double seconds) {
		candle::Settings s = allWet(candle::Wick::Stop);
		s.noise = 1.0f;
		s.noiseKind = static_cast<int>(candle::NoiseKind::Hiss);
		s.noiseAttack = attackLog2;
		s.noiseDecay = decayLog2;
		const size_t frames = static_cast<size_t>(seconds * kSampleRate);
		std::vector<float> in(frames, 0.0f);
		std::fill(in.begin(), in.begin() + static_cast<std::ptrdiff_t>(std::min(frames, static_cast<size_t>(kSampleRate))), 0.2f);
		Engine e;
		e.prepare(kSampleRate);
		(void) render(e, s, in);
		return e.presenceForTest();
	};
	const double full = 1.0;
	const double r = candle::kNoiseRefSeconds;
	const float tenth = static_cast<float>(std::log2(0.1));
	const float half = -1.0f;
	CHECK(presenceAt(tenth, half, 0.1) == doctest::Approx(full * (1.0 - std::exp(-1.0))).scale(0.0).epsilon(0.05));
	CHECK(presenceAt(tenth, half, 0.3) == doctest::Approx(full * (1.0 - std::exp(-3.0))).scale(0.0).epsilon(0.02));
	CHECK(presenceAt(tenth, half, 1.5) == doctest::Approx(full * std::exp(-0.5 / 0.5 + 0.5 / r)).scale(0.0).epsilon(0.05));
	CHECK(presenceAt(tenth, 1.0f, 1.5) == doctest::Approx(full * std::exp(-0.5 / 2.0 + 0.5 / r)).scale(0.0).epsilon(0.05)); // 2 s decay
	// AT ATTACK's BOTTOM, AT ONCE: a hundredth of a second in, the whole share.
	CHECK(presenceAt(static_cast<float>(candle::kNoiseAttackLog2Min), half, 0.05) == doctest::Approx(full).scale(0.0).epsilon(0.01));
}

TEST_CASE("the mixer: each generator at its fader's square — the wax, the blobs, the smoke — and the noise still follows the wax unfaded") {
	CHECK(candle::levelOf(1.0f) == 1.0);
	CHECK(candle::levelOf(0.5f) == 0.25);
	CHECK(candle::levelOf(0.0f) == 0.0);
	const size_t frames = static_cast<size_t>(2.0 * kSampleRate);
	const std::vector<float> in = sine(frames, 440.0, 0.3f, static_cast<size_t>(1.0 * kSampleRate));
	const auto run = [&](candle::Settings s) {
		Engine e;
		e.prepare(kSampleRate);
		const Run r = render(e, s, in);
		return std::pair<Run, double> { r, e.presenceForTest() };
	};
	const auto ratio = [&](const Run& a, const Run& b) { return rms(a.left, 0, frames) / rms(b.left, 0, frames); };
	candle::Settings melt = allWet(candle::Wick::Melt);
	// THE WAX ALONE (no blobs, no smoke): its fader scales the whole wet by its square.
	{
		const Run whole = run(melt).first;
		candle::Settings half = melt;
		half.waxLevel = 0.5f;
		CHECK(ratio(run(half).first, whole) == doctest::Approx(0.25).scale(0.0).epsilon(1e-4));
		candle::Settings none = melt;
		none.waxLevel = 0.0f;
		const Run silent = run(none).first;
		for (const float v : silent.left) {
			REQUIRE(v == 0.0f);
		}
	}
	// THE SMOKE: with the wax down, what is left is the smoke, at its fader's square.
	{
		candle::Settings s = melt;
		s.smoke = 0.8f;
		s.waxLevel = 0.0f;
		const Run smoke = run(s).first;
		CHECK(rms(smoke.left, 0, frames) > 1.0e-4);
		candle::Settings half = s;
		half.smokeLevel = 0.5f;
		CHECK(ratio(run(half).first, smoke) == doctest::Approx(0.25).scale(0.0).epsilon(1e-4));
		half.smokeLevel = 0.0f;
		for (const float v : run(half).first.left) {
			REQUIRE(v == 0.0f);
		}
	}
	// THE BLOBS: with the wax down, only the blobs — their fall, droplets and splats — and their fader takes them out.
	{
		candle::Settings s = melt;
		s.blobs = 1.0f;
		s.splat = 1.0f;
		s.waxLevel = 0.0f;
		const Run blobs = run(s).first;
		CHECK(rms(blobs.left, 0, frames) > 1.0e-4);
		// THE SPLATS ARE SPLAT's: the blobs' fall down, what is left is their droplets and bursts, and Splat's fader at
		// its square — to four times (+12 dB) at its top.
		candle::Settings splats = s;
		splats.blobLevel = 0.0f;
		const Run only = run(splats).first;
		CHECK(rms(only.left, 0, frames) > 1.0e-5);
		candle::Settings loud = splats;
		loud.splatLevel = static_cast<float>(candle::kSplatLevelMax);
		CHECK(ratio(run(loud).first, only) == doctest::Approx(4.0).scale(0.0).epsilon(1e-3));
		candle::Settings none = splats;
		none.splatLevel = 0.0f;
		for (const float v : run(none).first.left) {
			REQUIRE(v == 0.0f);
		}
	}
	// STOP: the wax fader is what goes onto the tape of the sound; live, the input at its square, to the bit.
	{
		candle::Settings s = allWet(candle::Wick::Stop);
		s.waxLevel = 0.5f;
		const Run r = run(s).first;
		for (size_t i = 0; i < frames; ++i) {
			REQUIRE(r.left[i] == 0.25f * in[i]);
		}
	}
	// THE NOISE FOLLOWS THE WAX AS IT WOULD BE UNFADED: half a second into the wax's tail its share is the same at any
	// fader above none.
	{
		candle::Settings s = melt;
		s.noise = 1.0f;
		s.noiseKind = static_cast<int>(candle::NoiseKind::Hiss);
		const size_t tail = static_cast<size_t>(1.15 * kSampleRate);
		const auto presenceAt = [&](float level) {
			candle::Settings t = s;
			t.waxLevel = level;
			Engine e;
			e.prepare(kSampleRate);
			(void) render(e, t, std::vector<float>(in.begin(), in.begin() + static_cast<std::ptrdiff_t>(tail)));
			return e.presenceForTest();
		};
		const double up = presenceAt(1.0f);
		REQUIRE(up > 0.2);
		CHECK(presenceAt(0.5f) == doctest::Approx(up).scale(0.0).epsilon(1e-3));
		CHECK(presenceAt(0.2f) == doctest::Approx(up).scale(0.0).epsilon(1e-3));
	}
}

TEST_CASE("Wax's feeds, Marble Run's: Clock lights it every Rate while sound comes in, Poisson Rate apart on average, a note on its own sample") {
	const double spb = candle::kFallbackSecondsPerBeat; // no host clock
	const double div = feathers::device::kDivisionBeats[candle::kDefaultRate];
	const double gap = div * spb;
	const auto asksOver = [&](candle::Settings s, double seconds, float level, std::vector<uint64_t>* at = nullptr) {
		Engine e;
		e.prepare(kSampleRate);
		e.setTarget(s);
		const int block = 64;
		const auto frames = static_cast<size_t>(seconds * kSampleRate);
		std::vector<float> l(block);
		std::vector<float> r(block);
		uint64_t was = 0;
		for (size_t i = 0; i < frames; i += block) {
			for (int k = 0; k < block; ++k) {
				l[static_cast<size_t>(k)] = r[static_cast<size_t>(k)] =
				    level * static_cast<float>(std::sin(2.0 * std::numbers::pi * 300.0 * static_cast<double>(i + static_cast<size_t>(k)) / kSampleRate));
			}
			e.processStereo(l.data(), r.data(), block);
			if (at != nullptr && e.asksForTest() != was) {
				at->push_back(e.lastAskAtForTest());
			}
			was = e.asksForTest();
		}
		return e.asksForTest();
	};
	candle::Settings s = allWet(candle::Wick::Melt);
	s.feedClock = true;
	// ON THE GRID: a light on each line, Rate's step apart, exactly.
	std::vector<uint64_t> at;
	const uint64_t clocked = asksOver(s, 4.0, 0.3f, &at);
	CHECK(std::fabs(static_cast<double>(clocked) - 4.0 / gap) <= 1.0); // the line at 0 may fall before the sine sounds
	REQUIRE(at.size() >= 3);
	for (size_t i = 1; i < at.size(); ++i) {
		CHECK(static_cast<double>(at[i] - at[i - 1]) == doctest::Approx(gap * kSampleRate).scale(0.0).epsilon(1.5 / (gap * kSampleRate)));
	}
	// ONLY WHILE SOUND COMES IN.
	CHECK(asksOver(s, 2.0, 0.0f) == 0);
	// OFF: nothing.
	candle::Settings off = s;
	off.feedClock = false;
	CHECK(asksOver(off, 2.0, 0.3f) == 0);
	// POISSON: at random, Rate's step their mean gap — over 60 s within a sixth, and the gaps as uneven as an exponential's
	// (their spread about their mean, where the grid's is none).
	candle::Settings p = s;
	p.poisson = true;
	std::vector<uint64_t> times;
	const uint64_t rained = asksOver(p, 60.0, 0.3f, &times);
	CHECK(static_cast<double>(rained) == doctest::Approx(60.0 / gap).scale(0.0).epsilon(1.0 / 6.0));
	REQUIRE(times.size() > 20);
	double mean = 0.0;
	double sq = 0.0;
	for (size_t i = 1; i < times.size(); ++i) {
		const double g = static_cast<double>(times[i] - times[i - 1]);
		mean += g;
		sq += g * g;
	}
	const double n = static_cast<double>(times.size() - 1);
	mean /= n;
	const double cv = std::sqrt(std::max(0.0, sq / n - mean * mean)) / mean;
	CHECK(cv > 0.6);
	// NOTES: a note-on lights it on its own sample — in Stop, the tape brakes there; with Notes off, nothing.
	using NoteEvent = feathers::device::NoteEvent;
	NoteEvent note {};
	note.kind = NoteEvent::Kind::On;
	note.timeSamples = 100;
	note.velocity = 0.8;
	for (const bool on : { true, false }) {
		CAPTURE(on);
		candle::Settings st = allWet(candle::Wick::Stop);
		st.feedNotes = on;
		Engine e;
		e.prepare(kSampleRate);
		e.setTarget(st);
		e.queueNotes(&note, 1);
		std::vector<float> l(256, 0.2f);
		std::vector<float> r = l;
		e.processStereo(l.data(), r.data(), 256);
		CHECK(e.asksForTest() == (on ? 1u : 0u));
		if (on) {
			CHECK(e.lastAskAtForTest() == 100u);
			CHECK(e.stopPhaseForTest(0) == Engine::StopPhase::Brake);
		}
		// THE BUG THIS PINS (2026-12-24): the queue was never told the call ended, so the note fired again on every
		// block after — the tape held stopped for good. A second block, and a tenth: still the one light.
		for (int k = 0; k < 10; ++k) {
			std::fill(l.begin(), l.end(), 0.2f);
			std::fill(r.begin(), r.end(), 0.2f);
			e.processStereo(l.data(), r.data(), 256);
		}
		CHECK(e.asksForTest() == (on ? 1u : 0u));
	}
	CHECK(candle::kDescriptor.notes == &candle::kNoteOps);
	CHECK(candle::kNoteOps.listensOnly);
}

namespace {
/// A TONE's AMPLITUDE in `x` from `from` to `to`, by correlation with sine and cosine at `hz`.
double toneIn(const std::vector<float>& x, size_t from, size_t to, double hz) {
	double c = 0.0;
	double q = 0.0;
	for (size_t i = from; i < to; ++i) {
		const double w = 2.0 * kPi * hz * static_cast<double>(i) / kSampleRate;
		c += x[i] * std::cos(w);
		q += x[i] * std::sin(w);
	}
	return 2.0 * std::hypot(c, q) / static_cast<double>(to - from);
}
} // namespace

TEST_CASE("Burn's Clock: a frozen moment held to the next grid line and let go over a step; a stop held to the next line") {
	// A BAR's STEP (four beats at the fallback 0.5 s a beat: 2 s), found in the table.
	int bar = -1;
	for (size_t d = 0; d < feathers::device::kDivisionCount; ++d) {
		if (feathers::device::kDivisionBeats[d] == 4.0) {
			bar = static_cast<int>(d);
		}
	}
	REQUIRE(bar >= 0);
	const double step = candle::clockStepSecondsOf(bar, candle::kFallbackSecondsPerBeat);
	REQUIRE(step == 2.0);
	// FREEZE: 440 Hz caught by a light at 0.2 s, the input then silent. Held to the line at 2 s (it is 1.8 s old, past
	// half a step), then let go over a step: -30 dB a second after the line, gone two after it.
	const size_t frames = static_cast<size_t>(4.6 * kSampleRate);
	const std::vector<float> in = sine(frames, 440.0, 0.3f, static_cast<size_t>(0.6 * kSampleRate));
	candle::Settings s = allWet(candle::Wick::Freeze);
	s.heat = 0.0f;
	s.wax = static_cast<float>(candle::kWaxLog2Max);
	s.rate = bar;
	Engine e;
	e.prepare(kSampleRate);
	const size_t lightAt = static_cast<size_t>(0.2 * kSampleRate);
	const Run r = render(e, s, in, in, 64, [&](size_t i) { return i >= lightAt && i < lightAt + 256 ? 1.0f : 0.0f; });
	const auto at = [&](double t) {
		const auto i = static_cast<size_t>(t * kSampleRate);
		return toneIn(r.left, i - 1200, i + 1200, 440.0);
	};
	const double held = at(1.0);
	MESSAGE("held " << held << " at 1 s, " << at(1.9) << " at 1.9 s, " << at(3.0) << " at 3 s, " << at(4.3) << " at 4.3 s");
	REQUIRE(held > 0.01);
	CHECK(at(1.9) == doctest::Approx(held).scale(0.0).epsilon(0.03)); // held to the line
	CHECK(at(3.0) / held == doctest::Approx(candle::decayOver(1.0, step)).scale(0.0).epsilon(0.3));
	CHECK(at(4.3) < 0.002 * held);
	// STOP: a note at 0.3 s brakes the tape; at Burn's Clock it stays stopped to the line at 2 s and spins up from it.
	candle::Settings st = allWet(candle::Wick::Stop);
	st.wax = static_cast<float>(candle::kWaxLog2Max);
	st.rate = bar;
	st.feedNotes = true;
	st.stopTime = -3.0f; // an eighth of a second
	Engine g;
	g.prepare(kSampleRate);
	g.setTarget(st);
	feathers::device::NoteEvent note {};
	note.kind = feathers::device::NoteEvent::Kind::On;
	note.timeSamples = 0;
	note.velocity = 0.8;
	const int block = 64;
	std::vector<float> l(block, 0.2f);
	std::vector<float> rr(block, 0.2f);
	Engine::StopPhase at19 = Engine::StopPhase::Live;
	Engine::StopPhase at21 = Engine::StopPhase::Live;
	for (size_t i = 0; i < static_cast<size_t>(2.2 * kSampleRate); i += block) {
		if (i == static_cast<size_t>(0.3 * kSampleRate) / block * block) {
			g.queueNotes(&note, 1);
		}
		std::fill(l.begin(), l.end(), 0.2f);
		std::fill(rr.begin(), rr.end(), 0.2f);
		g.processStereo(l.data(), rr.data(), block);
		if (i == static_cast<size_t>(1.9 * kSampleRate) / block * block) {
			at19 = g.stopPhaseForTest(0);
		}
		if (i == static_cast<size_t>(2.1 * kSampleRate) / block * block) {
			at21 = g.stopPhaseForTest(0);
		}
	}
	CHECK(at19 == Engine::StopPhase::Stopped);
	CHECK(at21 == Engine::StopPhase::Spin);
}

TEST_CASE("Soak: a frozen layer drinks in the input at soakShareOf, the louder the faster, and keeps it when the sound stops") {
	// THE LAW: at full Soak and a loud input, a time constant of kSoakFastestSeconds; each step of Soak down a power of
	// two over three; half as loud, twice as long; none at 0 or in silence.
	const double dt = 0.01;
	CHECK(candle::soakShareOf(1.0f, candle::kSoakFull, dt) == doctest::Approx(1.0 - std::exp(-dt / candle::kSoakFastestSeconds)).scale(0.0));
	CHECK(candle::soakShareOf(1.0f, 4.0 * candle::kSoakFull, dt) == candle::soakShareOf(1.0f, candle::kSoakFull, dt));
	CHECK(candle::soakShareOf(0.5f, candle::kSoakFull, dt) == doctest::Approx(1.0 - std::exp(-dt / (candle::kSoakFastestSeconds * std::exp2(1.5)))).scale(0.0));
	CHECK(candle::soakShareOf(1.0f, 0.5 * candle::kSoakFull, dt) == doctest::Approx(1.0 - std::exp(-dt / (2.0 * candle::kSoakFastestSeconds))).scale(0.0));
	CHECK(candle::soakShareOf(0.0f, candle::kSoakFull, dt) == 0.0);
	CHECK(candle::soakShareOf(1.0f, 0.0, dt) == 0.0);
	// IN THE ENGINE: Freeze with the longest Burn short of the Clock, no light at all, a loud tone for 6 s then silence.
	// The held power soaks in at ks = 1 / kSoakFastestSeconds and burns away at kd (Burn's -60 dB, in power), so it
	// rises as 1 - exp(-(ks + kd) t): at 1 s sqrt of that over its value at 5.8 s (within a tenth: the slow level takes a
	// moment to rise); after the sound stops it burns as Burn says, decayOver.
	const size_t frames = static_cast<size_t>(8.0 * kSampleRate);
	const size_t stopAt = static_cast<size_t>(6.0 * kSampleRate);
	const std::vector<float> in = sine(frames, 440.0, 0.3f, stopAt);
	candle::Settings s = allWet(candle::Wick::Freeze);
	s.heat = 0.0f;
	const double burn = 29.5;
	s.wax = static_cast<float>(std::log2(burn));
	REQUIRE_FALSE(candle::waxClocked(s.wax));
	s.soak = 1.0f;
	Engine e;
	e.prepare(kSampleRate);
	const Run r = render(e, s, in);
	const auto at = [&](double t) {
		const auto i = static_cast<size_t>(t * kSampleRate);
		return toneIn(r.left, i - 2400, i + 2400, 440.0);
	};
	const double full = at(5.8);
	MESSAGE("soaked: 1 s " << at(1.0) << ", 5.8 s " << full << ", held at 7.5 s " << at(7.5));
	REQUIRE(full > 0.01);
	const double ks = 1.0 / candle::kSoakFastestSeconds;
	const double kd = 6.0 * std::log(10.0) / burn;
	const double rise = std::sqrt((1.0 - std::exp(-(ks + kd) * 1.0)) / (1.0 - std::exp(-(ks + kd) * 5.8)));
	CHECK(at(1.0) / full == doctest::Approx(rise).scale(0.0).epsilon(0.1));
	CHECK(at(7.5) / at(6.2) == doctest::Approx(candle::decayOver(1.3, burn)).scale(0.0).epsilon(0.05)); // kept, burning
	// SOAK 0: no light, nothing frozen, the wax silent to the bit.
	s.soak = 0.0f;
	Engine z;
	z.prepare(kSampleRate);
	const Run none = render(z, s, in);
	for (const float v : none.left) {
		REQUIRE(v == 0.0f);
	}
}

TEST_CASE("Fuzz bends the wave at any level: c sign(x) (|x| / c)^(1 - kFuzzBend at), clipped at the ceiling c") {
	const double c = 0.1;
	CHECK(candle::fuzzOf(0.5, 0.5, c) == c);   // past the ceiling: clipped
	CHECK(candle::fuzzOf(-0.5, 0.5, c) == -c);
	CHECK(candle::fuzzOf(0.0, 1.0, c) == 0.0);
	// A QUIET VALUE, a hundredth of the ceiling, lifted — the law, and well above where it was.
	const double q = 0.001;
	CHECK(candle::fuzzOf(q, 1.0, c) == doctest::Approx(c * std::pow(q / c, 1.0 - candle::kFuzzBend)).scale(0.0));
	CHECK(candle::fuzzOf(q, 1.0, c) > 10.0 * q);
	CHECK(candle::fuzzOf(-q, 1.0, c) == -candle::fuzzOf(q, 1.0, c));
	CHECK(candle::fuzzOf(q, 0.0, c) == doctest::Approx(q).scale(0.0)); // none at 0
}

TEST_CASE("Tone On All: the Filter and the Grit shape the whole wet, not the noise alone; at a neutral tone All is Noise to the bit") {
	// STOP, TAPE LIVE: the wet is the input, so the tone on it is all there is to hear (no noise).
	const size_t frames = static_cast<size_t>(0.5 * kSampleRate);
	const std::vector<float> low = sine(frames, 100.0, 0.3f);
	const auto through = [&](candle::Settings s) {
		Engine e;
		e.prepare(kSampleRate);
		return render(e, s, low);
	};
	candle::Settings s = allWet(candle::Wick::Stop);
	const Run plain = through(s);
	CHECK(plain.left == low);
	s.toneOn = static_cast<int>(candle::ToneOn::All);
	CHECK(through(s).left == low); // a neutral tone: nothing, to the bit
	// THE HIGH FILTER AT ITS TOP: a 100 Hz tone down by 20 dB and more under All; under Noise the wet untouched.
	candle::Settings high = s;
	high.noiseFilterKind = static_cast<int>(candle::NoiseFilterZone::High);
	high.noiseFilterValues[static_cast<size_t>(candle::NoiseFilterZone::High)] = 1.0f;
	const double cut = rms(through(high).left, frames / 2, frames) / rms(low, frames / 2, frames);
	MESSAGE("High at its top under All: 100 Hz at " << 20.0 * std::log10(cut) << " dB");
	CHECK(cut < 0.1);
	high.toneOn = static_cast<int>(candle::ToneOn::Noise);
	CHECK(through(high).left == low);
	// CRUSH AT ITS TOP: the wet stepped, the same curve the noise gets, at the noise's scale.
	candle::Settings crush = s;
	crush.gritKind = static_cast<int>(candle::GritZone::Crush);
	crush.gritValues[static_cast<size_t>(candle::GritZone::Crush)] = 1.0f;
	const Run crushed = through(crush);
	const double q = std::exp2(candle::crushBitsOf(1.0) - 1.0) * candle::kNoiseGain;
	for (size_t i = 0; i < frames; i += 97) {
		const double x = static_cast<double>(low[i]) / candle::kNoiseGain;
		const double want = std::round(x * q) / q * candle::kNoiseGain;
		CHECK(std::fabs(static_cast<double>(crushed.left[i]) - want) <= 1e-6 * std::fabs(want)); // a step's 0 exactly 0
	}	// THE NOISE IS TONED ONCE UNDER ALL: over silence, with only the record playing, All and Noise are the same sound
	// (Warm's drive is no curve that shrugs off a second pass).
	candle::Settings rec = allWet(candle::Wick::Melt);
	rec.noise = 1.0f;
	rec.play = true;
	rec.noiseKind = static_cast<int>(candle::NoiseKind::Hiss);
	rec.gritKind = static_cast<int>(candle::GritZone::Warm);
	rec.gritValues[static_cast<size_t>(candle::GritZone::Warm)] = 1.0f;
	const std::vector<float> quiet(frames, 0.0f);
	Engine n;
	n.prepare(kSampleRate);
	const Run byNoise = render(n, rec, quiet);
	rec.toneOn = static_cast<int>(candle::ToneOn::All);
	Engine w;
	w.prepare(kSampleRate);
	const Run byAll = render(w, rec, quiet);
	REQUIRE(rms(byNoise.left, 0, frames) > 1.0e-3);
	double worst = 0.0;
	for (size_t i = 0; i < frames; ++i) {
		worst = std::max(worst, std::fabs(static_cast<double>(byAll.left[i]) - byNoise.left[i]));
	}
	CHECK(worst < 1.0e-6);
}

TEST_CASE("every control's row is its own: the descriptor's key at each Param, by name, and nothing left over") {
	// THE BUG THIS PINS (2026-12-24): Attack and Decay's rows went in before Play's while their Params came after, so
	// Play's chip drove Attack, Attack's pill Decay, and Decay's pill read Play's On and Off.
	const std::pair<candle::Param, const char*> rows[] = {
		{ candle::Param::Enabled, "candle_enabled" },
		{ candle::Param::Wick, "candle_wick" },
		{ candle::Param::FeedHits, "candle_hits" },
		{ candle::Param::FeedClock, "candle_clock" },
		{ candle::Param::FeedNotes, "candle_notes" },
		{ candle::Param::Rate, "candle_rate" },
		{ candle::Param::Poisson, "candle_poisson" },
		{ candle::Param::Trig, "candle_trig" },
		{ candle::Param::Catch, "candle_catch" },
		{ candle::Param::Soak, "candle_soak" },
		{ candle::Param::Restart, "candle_restart" },
		{ candle::Param::Heat, "candle_heat" },
		{ candle::Param::StopTime, "candle_stop_time" },
		{ candle::Param::Wax, "candle_wax" },
		{ candle::Param::Drip, "candle_drip" },
		{ candle::Param::Smear, "candle_smear" },
		{ candle::Param::Blobs, "candle_blobs" },
		{ candle::Param::BlobSize, "candle_blob_size" },
		{ candle::Param::Splat, "candle_splat" },
		{ candle::Param::Pool, "candle_pool" },
		{ candle::Param::PoolTrack, "candle_pool_track" },
		{ candle::Param::Smoke, "candle_smoke" },
		{ candle::Param::Halo, "candle_halo" },
		{ candle::Param::Flicker, "candle_flicker" },
		{ candle::Param::DryLevel, "candle_level_dry" },
		{ candle::Param::WaxLevel, "candle_level_wax" },
		{ candle::Param::BlobLevel, "candle_level_blobs" },
		{ candle::Param::SplatLevel, "candle_level_splat" },
		{ candle::Param::SmokeLevel, "candle_level_smoke" },
		{ candle::Param::Noise, "candle_noise" },
		{ candle::Param::DryOn, "candle_dry_on" },
		{ candle::Param::WaxOn, "candle_wax_on" },
		{ candle::Param::BlobsOn, "candle_blobs_on" },
		{ candle::Param::SplatOn, "candle_splat_on" },
		{ candle::Param::SmokeOn, "candle_smoke_on" },
		{ candle::Param::NoiseOn, "candle_noise_on" },
		{ candle::Param::Play, "candle_play" },
		{ candle::Param::NoiseAttack, "candle_noise_attack" },
		{ candle::Param::NoiseDecay, "candle_noise_decay" },
		{ candle::Param::NoiseKind, "candle_noise_kind" },
		{ candle::Param::NoiseCrackle, "candle_noise_crackle" },
		{ candle::Param::NoiseDigicrack, "candle_noise_digicrack" },
		{ candle::Param::NoiseHiss, "candle_noise_hiss" },
		{ candle::Param::NoiseRumble, "candle_noise_rumble" },
		{ candle::Param::NoiseSputter, "candle_noise_sputter" },
		{ candle::Param::NoiseRecord, "candle_noise_record" },
		{ candle::Param::NoiseFilterKind, "candle_noise_filter" },
		{ candle::Param::NoiseFilterLow, "candle_noise_filter_low" },
		{ candle::Param::NoiseFilterBand, "candle_noise_filter_band" },
		{ candle::Param::NoiseFilterHigh, "candle_noise_filter_high" },
		{ candle::Param::NoiseFilterPhone, "candle_noise_filter_phone" },
		{ candle::Param::GritKind, "candle_noise_grit" },
		{ candle::Param::GritWarm, "candle_grit_warm" },
		{ candle::Param::GritFuzz, "candle_grit_fuzz" },
		{ candle::Param::GritCrush, "candle_grit_crush" },
		{ candle::Param::GritDecimate, "candle_grit_decimate" },
		{ candle::Param::ToneOn, "candle_tone_on" },
		{ candle::Param::NoiseDensity, "candle_noise_density" },
		{ candle::Param::NoiseSize, "candle_noise_size" },
		{ candle::Param::NoiseAmbient, "candle_noise_ambient" },
		{ candle::Param::Cut, "candle_cut" },
		{ candle::Param::Wear, "candle_wear" },
		{ candle::Param::Wow, "candle_wow" },
		{ candle::Param::Back, "candle_back" },
		{ candle::Param::HpWet, "candle_hp_wet" },
		{ candle::Param::SubThru, "candle_sub_thru" },
		{ candle::Param::Mix, "candle_mix" },
		{ candle::Param::Dub, "candle_dub" },
		{ candle::Param::Seed, "candle_seed" },
	};
	REQUIRE(std::size(rows) == static_cast<size_t>(candle::Param::kCount));
	REQUIRE(candle::kDescriptor.params.size() == static_cast<size_t>(candle::Param::kCount));
	for (const auto& [param, key] : rows) {
		CAPTURE(key);
		CHECK(std::string_view(candle::kDescriptor.params[static_cast<size_t>(param)].key) == key);
	}
}

TEST_CASE("the mixer's Dry: the input sent into the wet at its fader's square, through the Wow, the Tone and the Cut, and heard by the noise") {
	const size_t frames = static_cast<size_t>(1.0 * kSampleRate);
	const std::vector<float> in = sine(frames, 440.0, 0.3f);
	const auto run = [&](candle::Settings s, Engine* keep = nullptr) {
		Engine local;
		Engine& e = keep != nullptr ? *keep : local;
		e.prepare(kSampleRate);
		return render(e, s, in);
	};
	// A RECORD: every candle fader down, the dry up, Mix whole — no wow, no tone, no cut: the input itself, to the bit.
	candle::Settings s = allWet(candle::Wick::Melt);
	s.waxLevel = s.blobLevel = s.splatLevel = s.smokeLevel = 0.0f;
	s.dryLevel = 1.0f;
	CHECK(run(s).left == in);
	// AT ITS SQUARE.
	candle::Settings half = s;
	half.dryLevel = 0.5f;
	const Run h = run(half);
	for (size_t i = 0; i < frames; i += 101) {
		CHECK(h.left[i] == doctest::Approx(0.25 * in[i]).scale(1e-9));
	}
	// DRY 0 (the default): nothing sent — the candle's faders down, silence, to the bit.
	candle::Settings none = s;
	none.dryLevel = 0.0f;
	for (const float v : run(none).left) {
		REQUIRE(v == 0.0f);
	}
	// THROUGH THE CUT AND THE TONE: each changes the dry it was sent.
	candle::Settings cut = s;
	cut.cut = 1.0f;
	CHECK(run(cut).left != in);
	candle::Settings tone = s;
	tone.toneOn = static_cast<int>(candle::ToneOn::All);
	tone.gritKind = static_cast<int>(candle::GritZone::Warm);
	tone.gritValues[static_cast<size_t>(candle::GritZone::Warm)] = 1.0f;
	CHECK(run(tone).left != in);
	// THROUGH THE WOW: the dry drifts in time about kDryWowDelaySeconds behind, its level kept — no one fixed delay is
	// it (the best such fit, over the last second of four, misses by a tenth of the tone and more).
	{
		const size_t long4 = static_cast<size_t>(4.0 * kSampleRate);
		const std::vector<float> tone4 = sine(long4, 440.0, 0.3f);
		candle::Settings wow = s;
		wow.wow = 1.0f;
		Engine we;
		we.prepare(kSampleRate);
		const Run w = render(we, wow, tone4);
		const size_t from = long4 - static_cast<size_t>(kSampleRate);
		CHECK(rms(w.left, from, long4) == doctest::Approx(rms(tone4, from, long4)).scale(0.0).epsilon(0.02));
		double best = 1.0e9;
		for (size_t d = 200; d < 700; ++d) {
			double e2 = 0.0;
			for (size_t i = from; i < long4; ++i) {
				const double diff = static_cast<double>(w.left[i]) - tone4[i - d];
				e2 += diff * diff;
			}
			best = std::min(best, std::sqrt(e2 / static_cast<double>(long4 - from)));
		}
		MESSAGE("the wow's best fixed-delay miss " << best << " of a tone at rms " << rms(tone4, from, long4));
		CHECK(best > 0.1 * rms(tone4, from, long4));
	}
	// IN STOP THE DRY GOES ON THE TAPE: the tape's own sound off, the dry sent — a stop stops it, to silence while held.
	{
		candle::Settings st = allWet(candle::Wick::Stop);
		st.waxOn = false;
		st.dryLevel = 1.0f;
		st.stopTime = -3.0f; // an eighth of a second
		Engine se;
		se.prepare(kSampleRate);
		const size_t lightAt = static_cast<size_t>(0.2 * kSampleRate);
		const Run sr = render(se, st, in, in, 64, [&](size_t i) { return i >= lightAt ? 1.0f : 0.0f; });
		for (size_t i = 0; i < lightAt - 64; i += 101) {
			CHECK(sr.left[i] == in[i]); // live: the dry itself
		}
		for (size_t i = lightAt + static_cast<size_t>(0.2 * kSampleRate); i < frames; ++i) {
			REQUIRE(sr.left[i] == 0.0f); // stopped, the Trig held: silence
		}
	}
	// HEARD BY THE NOISE: with only the dry sent, the noise follows it — whole while it sounds.
	candle::Settings rec = s;
	rec.noise = 1.0f;
	rec.noiseKind = static_cast<int>(candle::NoiseKind::Hiss);
	Engine e;
	(void) run(rec, &e);
	CHECK(e.presenceForTest() == doctest::Approx(1.0).scale(0.0).epsilon(0.01));
	rec.dryLevel = 0.0f;
	Engine q;
	(void) run(rec, &q);
	CHECK(q.presenceForTest() == 0.0); // nothing sent, the candle's faders down: nothing to follow
}

TEST_CASE("the mixer's switches: a channel off is not made at all, as silent as its fader at 0; Dub keeps the dry whole beside the wax") {
	const size_t frames = static_cast<size_t>(1.0 * kSampleRate);
	const std::vector<float> in = sine(frames, 440.0, 0.3f, static_cast<size_t>(0.6 * kSampleRate));
	const auto run = [&](candle::Settings s, Engine* keep = nullptr) {
		Engine local;
		Engine& e = keep != nullptr ? *keep : local;
		e.prepare(kSampleRate);
		return render(e, s, in);
	};
	const auto silent = [](const Run& r) {
		return std::all_of(r.left.begin(), r.left.end(), [](float v) { return v == 0.0f; });
	};
	candle::Settings melt = allWet(candle::Wick::Melt);
	REQUIRE_FALSE(silent(run(melt)));
	// WAX OFF: the melt not heard (blobs, smoke and noise none here), to the bit.
	candle::Settings w = melt;
	w.waxOn = false;
	CHECK(silent(run(w)));
	// SMOKE OFF: with the wax off and smoke up, what is left is smoke — and off, none.
	candle::Settings sm = w;
	sm.smoke = 0.8f;
	REQUIRE_FALSE(silent(run(sm)));
	sm.smokeOn = false;
	CHECK(silent(run(sm)));
	// SPLAT OFF: blobs land without droplets.
	candle::Settings sp = melt;
	sp.blobs = 1.0f;
	sp.splat = 1.0f;
	Engine a;
	(void) run(sp, &a);
	REQUIRE(a.splatsForTest() > 0);
	REQUIRE(a.dropletsForTest() > 0);
	sp.splatOn = false;
	Engine b;
	(void) run(sp, &b);
	CHECK(b.dropletsForTest() == 0);
	// BLOBS OFF: with the wax off and blobs breaking, their fall not heard (splats off too): silence.
	candle::Settings bl = sp;
	bl.waxOn = false;
	bl.blobsOn = false;
	CHECK(silent(run(bl)));
	// NOISE OFF: the record playing at full over the melt, and off it is the melt alone, to the bit.
	candle::Settings n = melt;
	n.noise = 1.0f;
	n.play = true;
	n.noiseOn = false;
	CHECK(run(n).left == run(melt).left);
	// DRY OFF: the dry sent at full, every candle channel off, and the dry off too: silence.
	candle::Settings d = melt;
	d.waxOn = false;
	d.dryLevel = 1.0f;
	REQUIRE_FALSE(silent(run(d)));
	d.dryOn = false;
	CHECK(silent(run(d)));
	// DUB: Stop with its tape live (the wet the input itself), Mix a half — crossfaded, the input; under Dub, the input
	// whole and half of it again beside it.
	candle::Settings st = allWet(candle::Wick::Stop);
	st.mix = 0.5f;
	const Run cross = run(st);
	st.dub = true;
	const Run dub = run(st);
	for (size_t i = 0; i < frames; i += 97) {
		CHECK(cross.left[i] == doctest::Approx(in[i]).scale(1e-7));
		CHECK(dub.left[i] == doctest::Approx(1.5 * in[i]).scale(1e-7));
	}
}

TEST_CASE("Track: the pool follows the played note, Pool its transposition from middle C; the notes heard though Notes is off") {
	using NoteEvent = feathers::device::NoteEvent;
	const auto noteOn = [](int16_t key) {
		NoteEvent e {};
		e.kind = NoteEvent::Kind::On;
		e.key = key;
		e.velocity = 0.8;
		e.timeSamples = 10;
		return e;
	};
	candle::Settings s = allWet(candle::Wick::Melt);
	s.pool = static_cast<float>(std::log2(candle::kPoolTrackRefHz));
	s.poolTrack = true;
	Engine e;
	e.prepare(kSampleRate);
	e.setTarget(s);
	std::vector<float> l(256, 0.1f);
	std::vector<float> r = l;
	const auto block = [&] {
		std::fill(l.begin(), l.end(), 0.1f);
		std::fill(r.begin(), r.end(), 0.1f);
		e.processStereo(l.data(), r.data(), 256);
	};
	// NO NOTE YET: where Pool says.
	block();
	CHECK(e.poolLog2ForTest() == doctest::Approx(static_cast<double>(s.pool)).scale(0.0));
	// A5 (880 Hz) played: at middle C the pool is the note itself.
	const NoteEvent a5 = noteOn(81);
	e.queueNotes(&a5, 1);
	block();
	CHECK(e.poolLog2ForTest() == doctest::Approx(std::log2(880.0)).scale(0.0).epsilon(1e-6)); // Pool a float
	CHECK(e.asksForTest() == 0u); // Notes is off: heard for the pool, no light
	// POOL AN OCTAVE UP: an octave above the note.
	s.pool += 1.0f;
	e.setTarget(s);
	block();
	CHECK(e.poolLog2ForTest() == doctest::Approx(std::log2(1760.0)).scale(0.0).epsilon(1e-6));
	// TRACK OFF: where Pool says again.
	s.poolTrack = false;
	e.setTarget(s);
	block();
	CHECK(e.poolLog2ForTest() == doctest::Approx(static_cast<double>(s.pool)).scale(0.0));
	// THE NOTE ROAD IS LIVE FOR TRACK as for Notes.
	CHECK(candle::kNoteOps.active != nullptr);
	CHECK(candle::trackedPoolLog2(static_cast<float>(std::log2(candle::kPoolTrackRefHz)), 0) > candle::kPoolLog2Min); // held in range
}

TEST_CASE("Crackle: pops at crackleRateOf(age) a second on average, and a scratch every turn, exactly") {
	candle::Settings s = allWet(candle::Wick::Melt);
	s.noise = 1.0f;
	s.noiseKind = static_cast<int>(candle::NoiseKind::Crackle);
	s.noiseValues[static_cast<size_t>(candle::NoiseKind::Crackle)] = 0.9f;
	s.play = true;
	const double seconds = 40.0;
	const size_t frames = static_cast<size_t>(seconds * kSampleRate);
	const std::vector<float> quiet(frames, 0.0f);
	Engine e;
	e.prepare(kSampleRate);
	(void) render(e, s, quiet, quiet, 512, [](size_t) { return 0.0f; });
	// THE SCRATCHES: scratchesOf(0.9) of them, each once a turn — a turn every kTurnSeconds.
	const int scratches = candle::scratchesOf(0.9);
	REQUIRE(scratches > 0);
	const double turns = seconds / candle::kTurnSeconds;
	CHECK(std::fabs(static_cast<double>(e.scratchHitsForTest()) - scratches * turns) <= scratches + 0.5);
	// THE POPS: the scratches are pops too; the rest come at crackleRateOf x (0.5 + cluster), the dust's bunching a
	// walk over 0..1 with mean a half, so on average crackleRateOf — within a third over 40 s (a pop's burst blocks
	// another for its couple of milliseconds, a share of a percent at this rate).
	const double random = static_cast<double>(e.popsForTest() - e.scratchHitsForTest());
	CHECK(random / seconds == doctest::Approx(candle::crackleRateOf(0.9)).scale(0.0).epsilon(0.33));
	// AN UNWORN RECORD HAS NO SCRATCHES.
	CHECK(candle::scratchesOf(0.3) == 0);
	CHECK(candle::scratchesOf(1.0) == candle::kMaxScratches);
}

TEST_CASE("Cut: the wet through the lacquer band (Butterworth corners at cutHighpassOf and cutLowpassOf) and its squeeze; 0 is none to the bit") {
	// STOP's TAPE LIVE IS THE INPUT ITSELF, so the wet is the input and Cut's effect on it is all there is.
	const size_t frames = static_cast<size_t>(1.0 * kSampleRate);
	const auto through = [&](float cut, double hz, float level) {
		candle::Settings s = allWet(candle::Wick::Stop);
		s.cut = cut;
		Engine e;
		e.prepare(kSampleRate);
		const std::vector<float> in = sine(frames, hz, level);
		const Run r = render(e, s, in);
		return std::pair<double, double> { rms(r.left, frames / 2, frames), rms(in, frames / 2, frames) };
	};
	{
		candle::Settings s = allWet(candle::Wick::Stop);
		Engine e;
		e.prepare(kSampleRate);
		const std::vector<float> in = sine(frames, 100.0, 0.3f);
		const Run r = render(e, s, in);
		CHECK(r.left == in);
	}
	// BELOW THE SQUEEZE (a quiet tone), the band alone: a two-pole highpass's |H| at 100 Hz against a 150 Hz corner.
	const double hp = candle::cutHighpassOf(1.0f);
	CHECK(hp == doctest::Approx(150.0));
	const auto [quietOut, quietIn] = through(1.0f, 100.0, 0.01f);
	// THE BILINEAR PROTOTYPE's ratio of tangents, as the two-pole is built (`fx/wet_highpass.h`).
	const auto warp = [](double f, double corner) { return std::tan(kPi * f / kSampleRate) / std::tan(kPi * corner / kSampleRate); };
	const double r2 = warp(100.0, hp) * warp(100.0, hp);
	CHECK(quietOut / quietIn == doctest::Approx(r2 / std::sqrt(1.0 + r2 * r2)).scale(0.0).epsilon(0.03));
	// AND THE TOP: a two-pole lowpass's at 8 kHz against a 4 kHz corner.
	const double lp = candle::cutLowpassOf(1.0f);
	const auto [topOut, topIn] = through(1.0f, 8000.0, 0.01f);
	const double q2 = warp(8000.0, lp) * warp(8000.0, lp);
	CHECK(topOut / topIn == doctest::Approx(1.0 / std::sqrt(1.0 + q2 * q2)).scale(0.0).epsilon(0.05));
	// THE SQUEEZE: a loud tone in the band is held to (env / thr)^(1 / ratio - 1), env its peak.
	const auto [loudOut, loudIn] = through(1.0f, 1000.0, 0.5f);
	const double gain = std::pow(0.5 / candle::cutThresholdOf(1.0f), 1.0 / candle::cutRatioOf(1.0f) - 1.0);
	CHECK(loudOut / loudIn == doctest::Approx(gain).scale(0.0).epsilon(0.06));
}

TEST_CASE("Wear: each bin above kWearFromHz fades the more the higher, decayOver(hop, wearSecondsOf(Wear, f)) a hop; 0 is none") {
	candle::Settings s = allWet(candle::Wick::Freeze);
	s.wear = 0.7f;
	Engine e;
	e.prepare(kSampleRate);
	std::vector<float> in(4096, 0.0f);
	(void) render(e, s, in);
	const double dt = static_cast<double>(e.hopForTest()) / kSampleRate;
	for (int k = 1; k < e.fftSizeForTest() / 2; k += 7) {
		const double hz = k * e.binHzForTest();
		const double t = candle::wearSecondsOf(0.7f, hz);
		CHECK(e.wearGainForTest(k) == doctest::Approx(t > 0.0 ? candle::decayOver(dt, t) : 1.0).scale(0.0).epsilon(1.0e-6));
		if (hz <= candle::kWearFromHz) {
			CHECK(e.wearGainForTest(k) == 1.0f);
		}
	}
	CHECK(e.wearGainForTest(e.fftSizeForTest() / 4) < e.wearGainForTest(e.fftSizeForTest() / 16));
	s.wear = 0.0f;
	e.setTarget(s);
	(void) render(e, s, in);
	for (int k = 0; k < e.fftSizeForTest() / 2; ++k) {
		REQUIRE(e.wearGainForTest(k) == 1.0f);
	}
}

TEST_CASE("Wow: a held tone's pitch drifts within Wow x kWowCents + Wow^2 x kFlutterCents; at 0 it does not") {
	candle::Settings s = allWet(candle::Wick::Freeze);
	s.heat = 0.0f;
	s.wax = static_cast<float>(candle::kWaxLog2Max);
	s.rate = longestRate(); // BURN's CLOCK at its slowest: the first let-go a long step away, past this case
	s.wow = 1.0f;
	Engine e;
	const Run r = frozen(e, s, 1000.0, 6.0, static_cast<size_t>(0.6 * kSampleRate));
	double lo = 1.0e9;
	double hi = 0.0;
	for (double t = 1.5; t + 0.05 < 6.0; t += 0.05) {
		const double f = frequencyOf(r.left, static_cast<size_t>(t * kSampleRate), static_cast<size_t>((t + 0.05) * kSampleRate));
		lo = std::min(lo, f);
		hi = std::max(hi, f);
	}
	const double bound = candle::kWowCents + candle::kFlutterCents;
	CHECK(1200.0 * std::log2(hi / 1000.0) <= bound + 3.0);
	CHECK(1200.0 * std::log2(1000.0 / lo) <= bound + 3.0);
	CHECK(1200.0 * std::log2(hi / lo) > 10.0); // it does drift
	CHECK(std::fabs(e.wowCentsForTest()) <= bound);
	s.wow = 0.0f;
	Engine f;
	(void) frozen(f, s, 1000.0, 1.0);
	CHECK(f.wowCentsForTest() == 0.0);
}

TEST_CASE("Back: the release whips the tape backwards at backSpeed(t, R), then spins it forward back up and blends into the input") {
	Engine e;
	e.prepare(kSampleRate);
	candle::Settings s = allWet(candle::Wick::Stop);
	s.stopTime = -2.0f; // 0.25 s
	s.back = true;
	s.restart = -1.0f; // 0.5 s
	const double T = candle::stopSecondsOf(s.stopTime);
	const double R = std::clamp(0.5, candle::kBackMinSeconds, candle::kBackMaxSeconds);
	const size_t frames = static_cast<size_t>(3.5 * kSampleRate);
	const std::vector<float> in = sine(frames, 500.0, 0.5f);
	const size_t lightAt = static_cast<size_t>(0.5 * kSampleRate);
	const size_t releaseAt = lightAt + static_cast<size_t>((T + 0.3) * kSampleRate);
	std::vector<float> l = in;
	std::vector<float> rr = in;
	const int block = 64;
	int backs = 0;
	int spins = 0;
	size_t backFrom = 0;
	for (size_t i = 0; i < frames; i += block) {
		s.trig = i >= lightAt && i < releaseAt ? 1.0f : 0.0f;
		e.setTarget(s);
		e.processStereo(l.data() + i, rr.data() + i, block);
		if (backFrom > 0 && e.stopPhaseForTest(0) == Engine::StopPhase::Spin) {
			CHECK(e.stopSpeedForTest(0) >= 0.0); // forward again
			++spins;
		}
		if (e.stopPhaseForTest(0) == Engine::StopPhase::Back) {
			if (backFrom == 0) {
				backFrom = i; // the release's block: the backspin's clock started on its first sample
			}
			const double t = static_cast<double>(i + block - backFrom) / kSampleRate;
			// FROM A STANDSTILL (the tape was stopped): the hand's attack, then the whip slowing.
			CHECK(e.stopSpeedForTest(0) == doctest::Approx(candle::backSpeed(t, R, 0.0)).scale(0.0).epsilon(1.0e-6));
			CHECK(e.stopSpeedForTest(0) <= 0.0);
			++backs;
		}
	}
	CHECK(backs > 100);
	CHECK(spins > 100);
	// SMOOTH: from the release to the input again, no step larger than the tone could make at the whip's top speed —
	// a 500 Hz sine of 0.5 read kBackSpeed x as fast moves at most 2 pi 500 x 0.5 x 3 / 48000 a sample (0.098). A
	// jump to full speed or full level, or the drop-in as a cut, steps by up to the tone's whole swing.
	// THEN IT SPINS UP: the whip spent, the tape forward again over Restart (0.5 s), then blended into the input — and the
	// whole way, from the release to the input again, smooth.
	const size_t back = backFrom + static_cast<size_t>((R + 0.5 + candle::kRestartFadeSeconds + 0.01) * kSampleRate);
	double worst = 0.0;
	for (size_t i = backFrom + 1; i < back && i < frames; ++i) {
		worst = std::max(worst, std::fabs(static_cast<double>(l[i]) - l[i - 1]));
	}
	CHECK(worst < 0.12);
	for (size_t i = back; i < frames; ++i) {
		REQUIRE(l[i] == in[i]);
	}
	CHECK(e.stopPhaseForTest(0) == Engine::StopPhase::Live);
}

TEST_CASE("Stop and Back with Drip and Halo up: from the light to the input again, no step the tone could not make") {
	// A 500 Hz sine of 0.5, its bands braking at their own times and placed round the head. Its steepest step a sample
	// is 2 pi 500 x 0.5 / 48000 (0.033) at full speed; the crossfade's equal-power sum is at most sqrt 2 of the tone, and
	// Back reads kBackSpeed x as fast. A jump — Halo let go of at the last step, the bands' allpassed sum switched to the
	// input itself, a band split started cold — steps by up to the tone's swing.
	const double tone = 2.0 * std::numbers::pi * 500.0 * 0.5 / kSampleRate;
	for (const bool back : { false, true }) {
		CAPTURE(back);
		Engine e;
		e.prepare(kSampleRate);
		candle::Settings s = allWet(candle::Wick::Stop);
		s.drip = 1.0f;
		s.halo = 1.0f;
		s.back = back;
		s.stopTime = -1.0f; // 0.5 s
		s.restart = -1.0f;  // 0.5 s
		const size_t frames = static_cast<size_t>(5.0 * kSampleRate);
		const std::vector<float> in = sine(frames, 500.0, 0.5f);
		const size_t lightAt = static_cast<size_t>(0.5 * kSampleRate);
		const size_t releaseAt = static_cast<size_t>(2.5 * kSampleRate);
		std::vector<float> l = in;
		std::vector<float> rr = in;
		const int block = 64;
		for (size_t i = 0; i < frames; i += block) {
			s.trig = i >= lightAt && i < releaseAt ? 1.0f : 0.0f;
			e.setTarget(s);
			e.processStereo(l.data() + i, rr.data() + i, block);
		}
		REQUIRE(e.stopBandsForTest() == candle::kStopBands);
		const double bound = (back ? candle::kBackSpeed : 1.0) * std::sqrt(2.0) * tone * 1.15;
		double worst = 0.0;
		for (size_t i = lightAt - 4800; i < frames; ++i) {
			worst = std::max({ worst, std::fabs(static_cast<double>(l[i]) - l[i - 1]), std::fabs(static_cast<double>(rr[i]) - rr[i - 1]) });
		}
		CHECK(worst < bound);
		// AND IT IS THE INPUT ITSELF AGAIN, to the bit, by the end.
		for (size_t i = frames - 4800; i < frames; ++i) {
			REQUIRE(l[i] == in[i]);
			REQUIRE(rr[i] == in[i]);
		}
	}
}

TEST_CASE("the noise's tone: each Filter and Grit kind its own unbounded value, swept there and back; every value's 0 is none to the bit") {
	// THE SWEEP: 0 at 0, 1 at 1, 0 at 2, the same each way, never off an end.
	CHECK(candle::sweepOf(0.0f) == 0.0);
	CHECK(candle::sweepOf(1.0f) == 1.0);
	CHECK(candle::sweepOf(2.0f) == 0.0);
	CHECK(candle::sweepOf(-1.0f) == 1.0);
	CHECK(candle::sweepOf(0.25f) == doctest::Approx(0.25).scale(0.0).epsilon(1.0e-9));
	CHECK(candle::sweepOf(1.75f) == doctest::Approx(0.25).scale(0.0).epsilon(1.0e-9));
	CHECK(candle::sweepOf(1001.0f) == 1.0);
	// THE FILTER's ENDS: Open, Low and High are none at 0; Low comes down to 600 Hz, High up to 4 kHz.
	const auto none = [](const candle::NoiseFilter& f) { return f.lowpass == 0.0 && f.highpass == 0.0 && f.bandHz == 0.0; };
	CHECK(none(candle::noiseFilterOf(candle::NoiseFilterZone::Open, 0.0)));
	CHECK(none(candle::noiseFilterOf(candle::NoiseFilterZone::Low, 0.0)));
	CHECK(none(candle::noiseFilterOf(candle::NoiseFilterZone::High, 0.0)));
	CHECK(candle::noiseFilterOf(candle::NoiseFilterZone::Low, 1.0).lowpass == doctest::Approx(600.0));
	CHECK(candle::noiseFilterOf(candle::NoiseFilterZone::High, 1.0).highpass == doctest::Approx(4000.0));
	CHECK(candle::noiseFilterOf(candle::NoiseFilterZone::Phone, 1.0).drive == doctest::Approx(7.0));
	// AT 0 NONE, TO THE BIT: the record with every Grit kind and every 0-is-none Filter kind at 0 is the record bare.
	const size_t frames = static_cast<size_t>(1.0 * kSampleRate);
	const std::vector<float> quiet(frames, 0.0f);
	candle::Settings s = allWet(candle::Wick::Melt);
	s.noise = 1.0f;
	s.noiseKind = static_cast<int>(candle::NoiseKind::Record);
	s.noiseValues.fill(0.8f);
	s.play = true;
	Engine a;
	a.prepare(kSampleRate);
	const Run bare = render(a, s, quiet);
	REQUIRE(rms(bare.left, 0, frames) > 1.0e-3);
	for (int g = 0; g < static_cast<int>(candle::kGritZones); ++g) {
		for (const int f : { 0, 1, 3 }) {
			candle::Settings t = s;
			t.gritKind = g;
			t.noiseFilterKind = f;
			Engine b;
			b.prepare(kSampleRate);
			const Run r = render(b, t, quiet);
			CAPTURE(g);
			CAPTURE(f);
			CHECK(r.left == bare.left);
		}
	}
	// AND NOT NONE ONCE TURNED: each kind's value at 1 moves the sound.
	for (int g = 0; g < static_cast<int>(candle::kGritZones); ++g) {
		candle::Settings t = s;
		t.gritKind = g;
		t.gritValues[static_cast<size_t>(g)] = 1.0f;
		Engine b;
		b.prepare(kSampleRate);
		const Run r = render(b, t, quiet);
		CAPTURE(g);
		CHECK(r.left != bare.left);
	}
}

TEST_CASE("Digicrack is the synthetic ticks and Crackle the dust and pops; Density scales how often, a quarter to four times") {
	const size_t frames = static_cast<size_t>(20.0 * kSampleRate);
	const std::vector<float> quiet(frames, 0.0f);
	const auto run = [&](candle::NoiseKind kind, float density) {
		candle::Settings s = allWet(candle::Wick::Melt);
		s.noise = 1.0f;
		s.noiseKind = static_cast<int>(kind);
		s.noiseValues.fill(0.3f); // no scratches
		s.noiseDensity = density;
		s.play = true;
		auto e = std::make_unique<Engine>();
		e->prepare(kSampleRate);
		(void) render(*e, s, quiet);
		return e;
	};
	const auto digi = run(candle::NoiseKind::Digicrack, 0.5f);
	const auto crackle = run(candle::NoiseKind::Crackle, 0.5f);
	CHECK(digi->clicksForTest() > 0);
	CHECK(digi->popsForTest() == 0);
	CHECK(crackle->clicksForTest() == 0);
	CHECK(crackle->popsForTest() > 0);
	// DENSITY 1 IS densityOf(1) = 4 times the pops of 0.5, over 20 s (the dust's bunching is one walk for both: the same seed).
	CHECK(candle::densityOf(0.5f) == 1.0);
	CHECK(candle::densityOf(1.0f) == doctest::Approx(4.0));
	CHECK(candle::densityOf(0.0f) == doctest::Approx(0.25));
	const auto dense = run(candle::NoiseKind::Crackle, 1.0f);
	CHECK(static_cast<double>(dense->popsForTest()) / static_cast<double>(crackle->popsForTest())
	      == doctest::Approx(4.0).scale(0.0).epsilon(0.25));
}

TEST_CASE("the picture's readings: a falling ring's Fall is the drip law's speed, accel x (age + dt / 2) octaves a second, and all of it running") {
	candle::Settings s = allWet(candle::Wick::Freeze);
	s.heat = 0.5f;
	s.wax = static_cast<float>(candle::kWaxLog2Max);
	s.rate = longestRate(); // BURN's CLOCK at its slowest: the first let-go a long step away, past this case
	Engine e;
	e.prepare(kSampleRate);
	std::vector<float> got(static_cast<size_t>(candle::Reading::kCount), 0.0f);
	feathers::device::ReadingsSink sink {};
	sink.context = &got;
	sink.publish = [](void* c, const float* v, size_t n) {
		auto* out = static_cast<std::vector<float>*>(c);
		std::copy(v, v + std::min(n, out->size()), out->begin());
	};
	e.setReadingsSink(sink);
	const int hop = e.hopForTest();
	// A WHOLE NUMBER OF HOPS, so the last block ends inside the buffers (as the drip law's case).
	const size_t frames = static_cast<size_t>(1.0 * kSampleRate) / static_cast<size_t>(hop) * static_cast<size_t>(hop);
	const std::vector<float> in = sine(frames, 4000.0, 0.5f);
	std::vector<float> l = in;
	std::vector<float> r = in;
	const size_t lightAt = static_cast<size_t>(0.25 * kSampleRate);
	int layer = -1;
	int checked = 0;
	const double a = candle::accelOf(s.heat);
	const double dt = static_cast<double>(hop) / kSampleRate;
	for (size_t i = 0; i < frames; i += static_cast<size_t>(hop)) {
		s.trig = i >= lightAt && i < lightAt + 2048 ? 1.0f : 0.0f;
		e.setTarget(s);
		e.processStereo(l.data() + i, r.data() + i, hop); // a block a hop: one frame, one publish
		if (layer < 0) {
			for (int k = 0; k < candle::kLayers; ++k) {
				if (e.kindForTest(k) == Engine::Kind::Wax) {
					layer = k;
				}
			}
			continue;
		}
		// THE RING its wax is in now (the loudest ring), and the age it fell from this frame.
		size_t ring = 0;
		for (size_t q = 1; q < static_cast<size_t>(candle::kRings); ++q) {
			if (got[static_cast<size_t>(candle::Reading::Rings) + q] > got[static_cast<size_t>(candle::Reading::Rings) + ring]) {
				ring = q;
			}
		}
		const double before = e.ageForTest(layer) - dt;
		if (before < 0.05) {
			continue;
		}
		// THE OCTAVES THIS HOP over the hop: 0.5 a ((t + dt)^2 - t^2) / dt = a (t + dt / 2).
		const double fall = got[static_cast<size_t>(candle::Reading::Fall) + ring];
		CHECK(fall == doctest::Approx(a * (before + 0.5 * dt)).scale(0.0).epsilon(1.0e-3));
		CHECK(got[static_cast<size_t>(candle::Reading::Running) + ring] == doctest::Approx(1.0).scale(0.0).epsilon(1.0e-6));
		++checked;
	}
	CHECK(checked > 20);
}


TEST_CASE("Stop at the defaults: the sound's own hits do not stop the tape — only a light the player gives does (Hits is off)") {
	// THE BUG THIS PINS (2026-12-24): with Hits on by default, a sound's first onset braked the tape and held it for Burn,
	// so a Trig press later found it already stopped and its release spun it up — "the slowdown only on release".
	Engine e;
	e.prepare(kSampleRate);
	candle::Settings s {};
	CHECK_FALSE(s.feedHits);
	s.wick = static_cast<int>(candle::Wick::Stop);
	s.mix = 1.0f;
	const size_t frames = static_cast<size_t>(2.0 * kSampleRate);
	std::vector<float> in = sine(frames, 300.0, 0.5f);
	for (size_t i = 0; i < frames / 2; ++i) {
		in[i] *= 0.02f; // quiet, then loud at 1 s: an onset
	}
	const Run r = render(e, s, in);
	CHECK(e.hitsForTest() >= 1);
	CHECK(e.lightsForTest() == 0);
	CHECK(r.left == in);
	// AND A PRESS STARTS THE BRAKE AT ONCE, on the light's block: the speed falls from that block on.
	Engine g;
	g.prepare(kSampleRate);
	const size_t pressAt = static_cast<size_t>(1.2 * kSampleRate);
	std::vector<float> l = in;
	std::vector<float> rr = in;
	for (size_t i = 0; i < frames; i += 256) {
		s.trig = i >= pressAt ? 1.0f : 0.0f;
		g.setTarget(s);
		g.processStereo(l.data() + i, rr.data() + i, 256);
		if (i == pressAt) {
			CHECK(g.stopPhaseForTest(0) == Engine::StopPhase::Brake);
			CHECK(g.stopSpeedForTest(0) < 1.0);
		}
	}
}

TEST_CASE("the noise's shape: every kind hears Density, Size and Ambient, each in its own way") {
	const size_t frames = static_cast<size_t>(4.0 * kSampleRate);
	const std::vector<float> quiet(frames, 0.0f);
	struct Out {
		Run run;
		std::unique_ptr<Engine> engine;
	};
	const auto run = [&](candle::NoiseKind kind, float density, float size, float ambient) {
		candle::Settings s = allWet(candle::Wick::Melt);
		s.noise = 0.5f;
		s.noiseKind = static_cast<int>(kind);
		s.noiseValues.fill(0.4f);
		s.play = true;
		s.noiseDensity = density;
		s.noiseSize = size;
		s.noiseAmbient = ambient;
		auto e = std::make_unique<Engine>();
		e->prepare(kSampleRate);
		Run r = render(*e, s, quiet);
		return Out { std::move(r), std::move(e) };
	};
	const auto diffRms = [&](const Run& a, const Run& b) {
		double sum = 0.0;
		for (size_t i = 0; i < frames; ++i) {
			const double d = static_cast<double>(a.left[i]) - b.left[i];
			sum += d * d;
		}
		return std::sqrt(sum / static_cast<double>(frames));
	};
	// THE LAWS.
	CHECK(candle::sizeOf(0.5f) == 1.0);
	CHECK(candle::sizeOf(1.0f) == doctest::Approx(3.0));
	CHECK(candle::ambientOf(0.0f) == 0.0);
	CHECK(candle::ambientOf(0.5f) == 1.0);
	CHECK(candle::ambientOf(1.0f) == 4.0);
	CHECK(candle::hissGrainOf(0.5f) == 0.0);
	CHECK(candle::hissGrainOf(1.0f) == 1.0);
	CHECK(candle::hissBreathOf(0.5f) == 1.0);
	CHECK(candle::hissBreathOf(0.0f) == 0.0);
	CHECK(candle::hissSizeOf(0.5f) == 1.0);
	CHECK(candle::rumbleDepthOf(1.0f) == doctest::Approx(std::exp2(-0.75)));
	for (int k = 0; k < static_cast<int>(candle::kNoiseKinds); ++k) {
		const auto kind = static_cast<candle::NoiseKind>(k);
		CAPTURE(k);
		const Out base = run(kind, 0.5f, 0.5f, 0.5f);
		REQUIRE(rms(base.run.left, 0, frames) > 1.0e-4);
		// EVERY ONE OF THE THREE MOVES EVERY KIND.
		CHECK(diffRms(run(kind, 1.0f, 0.5f, 0.5f).run, base.run) > 1.0e-5);
		CHECK(diffRms(run(kind, 0.5f, 1.0f, 0.5f).run, base.run) > 1.0e-5);
		CHECK(diffRms(run(kind, 0.5f, 0.5f, 1.0f).run, base.run) > 1.0e-5);
		// AMBIENT IS A BED, LINEAR IN ITS LEVEL: what it adds at 1 is ambientOf(1) / ambientOf(0.5) = 4 times what it adds at a half
		// (every bed draws its own stream, so the rest is the same sample for sample).
		const Out none = run(kind, 0.5f, 0.5f, 0.0f);
		const Out full = run(kind, 0.5f, 0.5f, 1.0f);
		CHECK(diffRms(full.run, none.run) / diffRms(base.run, none.run) == doctest::Approx(4.0).scale(0.0).epsilon(1.0e-3));
	}
	// SIZE ON THE CRACKLE, its bed off: linear in its sources, so sizeOf(1) times, sample for sample.
	const Out small = run(candle::NoiseKind::Crackle, 0.5f, 0.5f, 0.0f);
	const Out big = run(candle::NoiseKind::Crackle, 0.5f, 1.0f, 0.0f);
	CHECK(rms(big.run.left, 0, frames) / rms(small.run.left, 0, frames) == doctest::Approx(3.0).scale(0.0).epsilon(1.0e-3));
	// DENSITY ON THE HISS: past a half, grains; ON THE RUMBLE: thumps at densityOf times the rate (4 s, within a half).
	CHECK(run(candle::NoiseKind::Hiss, 1.0f, 0.5f, 0.5f).engine->grainsForTest() > 100);
	CHECK(run(candle::NoiseKind::Hiss, 0.5f, 0.5f, 0.5f).engine->grainsForTest() == 0);
	const double thumpsHalf = static_cast<double>(run(candle::NoiseKind::Rumble, 0.5f, 0.5f, 0.5f).engine->thumpsForTest());
	const double thumpsFull = static_cast<double>(run(candle::NoiseKind::Rumble, 1.0f, 0.5f, 0.5f).engine->thumpsForTest());
	CHECK(thumpsHalf == doctest::Approx(candle::kThumpsPerSecond * 4.0).scale(0.0).epsilon(0.75));
	CHECK(thumpsFull / std::max(1.0, thumpsHalf) > 2.0);
}
