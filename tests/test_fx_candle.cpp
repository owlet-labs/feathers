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
	// WAX: -60 dB over its seconds; a hold at the top in Freeze, kMeltTopSeconds in Melt.
	CHECK(candle::decayOver(2.0, 2.0) == doctest::Approx(1.0e-3));
	CHECK(candle::decayOver(1.0, 0.0) == 1.0);
	CHECK(candle::waxHolds(static_cast<float>(candle::kWaxLog2Max)));
	CHECK_FALSE(candle::waxHolds(2.0f));
	CHECK(candle::waxSecondsOf(candle::Wick::Melt, static_cast<float>(candle::kWaxLog2Max)) == 60.0);
	CHECK(candle::waxSecondsOf(candle::Wick::Freeze, 2.0f) == doctest::Approx(4.0));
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
		CHECK(mean == doctest::Approx(1.0).epsilon(1.0e-5));
	}
	CHECK(candle::meltSliceSeconds(0.5) == candle::kMeltLayerSeconds);
	CHECK(candle::meltSliceSeconds(24.0) == doctest::Approx(1.0));
	// THE SHADOW: -3 dB at its corner; the corner 3 octaves down at the side.
	CHECK(candle::shadowGainOf(5000.0, 5000.0) == doctest::Approx(1.0 / std::sqrt(2.0)));
	CHECK(candle::shadowHzOf(0.0) == candle::kShadowTopHz);
	CHECK(candle::shadowHzOf(-1.0) == doctest::Approx(candle::kShadowTopHz / 8.0));
	// THE TAPE: Heat 0 the longest stop, 1 the shortest; the lag is the speed's shortfall summed.
	CHECK(candle::stopSecondsOf(0.0f) == doctest::Approx(4.0));
	CHECK(candle::stopSecondsOf(1.0f) == doctest::Approx(0.08));
	const double T = 0.9;
	double lag = 0.0;
	const int steps = 90000;
	for (int i = 1; i <= steps; ++i) {
		lag += (1.0 - candle::brakeSpeed((i - 0.5) * T / steps, T)) * T / steps;
	}
	CHECK(lag == doctest::Approx(candle::brakeLag(T, T)).epsilon(1.0e-6));
	CHECK(candle::brakeLag(T, T) == doctest::Approx(T / 3.0));
	CHECK(candle::brakeSpeed(0.0, T) == 1.0);
	CHECK(candle::brakeSpeed(T, T) == 0.0);
	CHECK(candle::spinSpeed(0.0, 0.4) == 0.0);
	CHECK(candle::spinSpeed(0.4, 0.4) == 1.0);
	CHECK(candle::spinSpeed(0.2, 0.4) == doctest::Approx(0.75));
	CHECK(candle::dropletsOf(0.0f) == 1);
	CHECK(candle::dropletsOf(1.0f) == candle::kMaxDroplets);
}

TEST_CASE("Freeze: a light holds the moment at the input's level and pitch, and at Wax's top it never burns away") {
	Engine e;
	e.prepare(kSampleRate);
	candle::Settings s = allWet(candle::Wick::Freeze);
	s.heat = 0.0f;
	s.wax = static_cast<float>(candle::kWaxLog2Max);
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
	CHECK(frequencyOf(r.left, a, b) == doctest::Approx(1000.0).epsilon(0.002));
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
	const int hop = e.hopForTest();
	const size_t frames = static_cast<size_t>(1.5 * kSampleRate);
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
			CHECK(f == doctest::Approx(expect).epsilon(1.0e-4));
			++checked;
		}
		lastF = f;
		lastAge = age;
	}
	CHECK(checked > 50);
	// THE FALL's TOTAL, from 4 kHz, at the layer's final age.
	CHECK(lastF * e.binHzForTest() == doctest::Approx(4000.0 * std::exp2(-candle::fallOctaves(a, 1.0, lastAge))).epsilon(0.01));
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
	s.heat = 0.5f;
	s.restart = -1.3219280948873622f; // 0.4 s
	const double T = candle::stopSecondsOf(s.heat);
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
			// THE BRAKE's CLOCK started on the light's block's first sample.
			const double t = static_cast<double>(end - lightAt) / kSampleRate;
			CHECK(e.stopSpeedForTest(0) == doctest::Approx(candle::brakeSpeed(t, T)).epsilon(1.0e-6));
			CHECK(e.stopLagForTest(0) == doctest::Approx(candle::brakeLag(t, T) * kSampleRate).epsilon(2.0e-3));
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
	s.pool = static_cast<float>(std::log2(200.0));
	Engine e;
	const Run r = frozen(e, s, 3000.0, 4.0, static_cast<size_t>(0.5 * kSampleRate));
	// POOLED: the wax's every bin sits at the pool's frequency, to the fraction of a bin.
	REQUIRE(e.layersForTest(Engine::Kind::Wax) == 1);
	CHECK(meanHz(e, Engine::Kind::Wax) == doctest::Approx(200.0).epsilon(1.0e-4));
	// AND HEARD THERE: the output is a 200 Hz tone.
	CHECK(frequencyOf(r.left, static_cast<size_t>(3.0 * kSampleRate), static_cast<size_t>(4.0 * kSampleRate))
	      == doctest::Approx(200.0).epsilon(0.005));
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
	CHECK(smoke / (wax + smoke) == doctest::Approx(0.8 * candle::kMaxSmokeShare).epsilon(0.02));
	const double down = meanHz(e, Engine::Kind::Wax);
	const double up = meanHz(e, Engine::Kind::Wax, true);
	CHECK(down < 990.0);
	CHECK(up > 1010.0);
	CHECK(std::sqrt(down * up) == doctest::Approx(1000.0).epsilon(0.01));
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
	// DULLER: the far ear through the shadow at 600 Hz, restated.
	const double shadow = candle::shadowGainOf(600.0, candle::shadowHzOf(side));
	CHECK(rms(farEar, a, b) / rms(nearEar, a, b) == doctest::Approx(shadow).epsilon(0.02));
	CHECK(shadow < 1.0);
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
	const size_t frames = static_cast<size_t>(6.0 * kSampleRate);
	const std::vector<float> in = noise(frames, 0.3f);
	(void) render(e, s, in);
	// THE RATE: Blobs x kMaxBlobsPerSecond a second, a Bernoulli draw a hop — over ~5.8 s of wax, about 17, within
	// four standard deviations.
	const double expected = candle::kMaxBlobsPerSecond * 5.8;
	CHECK(std::fabs(static_cast<double>(e.blobsForTest()) - expected) < 4.0 * std::sqrt(expected));
	// EVERY LANDED BLOB SPLATTED into exactly dropletsOf(Splat) droplets (enough layers free, at this rate).
	REQUIRE(e.splatsForTest() > 5);
	CHECK(e.dropletsForTest() == e.splatsForTest() * static_cast<uint64_t>(candle::dropletsOf(s.splat)));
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
