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

#include "fx/pond/pond.h"
#include "fx/pond/pond_types.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

// POND — every claim is a value: the disc's zeros against the published ones, every mode shape at unit RMS, the
// engine's pitches and pole radii against the laws restated, white noise in giving its own power out over every shore
// and surface, a splash's energy its amplitude squared, the additions inert at 0, Still holding without growing, the
// render the same in any partition, and the tail reaching exact silence.

namespace pond = feathers::fx::pond;

namespace {

constexpr double kSampleRate = 48000.0;
constexpr double kPi = 3.14159265358979323846;

struct Run {
	std::vector<float> left;
	std::vector<float> right;
};

Run render(pond::Pond& e, const std::vector<float>& inL, const std::vector<float>& inR, int block) {
	Run r { inL, inR };
	for (size_t i = 0; i < inL.size(); i += static_cast<size_t>(block)) {
		const int n = static_cast<int>(std::min(inL.size() - i, static_cast<size_t>(block)));
		e.processStereo(r.left.data() + i, r.right.data() + i, n);
	}
	return r;
}

Run render(pond::Pond& e, const std::vector<float>& in, int block = 256) {
	return render(e, in, in, block);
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

double power(const std::vector<float>& x, size_t from, size_t to) {
	double sum = 0.0;
	for (size_t i = from; i < to; ++i) {
		sum += static_cast<double>(x[i]) * x[i];
	}
	return sum / static_cast<double>(to - from);
}

double energy(const std::vector<float>& x) {
	double sum = 0.0;
	for (float v : x) {
		sum += static_cast<double>(v) * v;
	}
	return sum;
}

pond::Settings allWet() {
	pond::Settings s {};
	s.mix = 1.0f;
	return s;
}

void prepared(pond::Pond& e, const pond::Settings& s) {
	e.setTarget(s);
	e.prepare(kSampleRate);
}

double db(double ratio) {
	return 10.0 * std::log10(ratio);
}

} // namespace

//--------------------------------------------------------------------------------------------------//
// THE MODES.                                                                                     //
//--------------------------------------------------------------------------------------------------//

TEST_CASE("the disc's Bessel zeros are the published ones, in order, cos and sin for every order above 0") {
	// Abramowitz & Stegun, table 9.5: the lowest zeros of J_0, J_1, J_2, J_3 and the second of J_0.
	const pond::DiscModes& d = pond::discModes();
	CHECK(d.modes[0].m == 0);
	CHECK(d.modes[0].j == doctest::Approx(2.404825557695773).epsilon(1e-9));
	CHECK(d.modes[1].m == 1);
	CHECK(d.modes[1].j == doctest::Approx(3.831705970207512).epsilon(1e-9));
	CHECK(d.modes[2].m == 1);
	CHECK(d.modes[1].sine != d.modes[2].sine);
	CHECK(d.modes[3].m == 2);
	CHECK(d.modes[3].j == doctest::Approx(5.135622301840683).epsilon(1e-9));
	CHECK(d.modes[5].m == 0);
	CHECK(d.modes[5].j == doctest::Approx(5.520078110286311).epsilon(1e-9));
	CHECK(d.modes[6].m == 3);
	CHECK(d.modes[6].j == doctest::Approx(6.380161895923984).epsilon(1e-9));
	for (size_t i = 1; i < d.modes.size(); ++i) {
		CHECK(d.modes[i].j >= d.modes[i - 1].j);
		// the profile ends at the rim: a zero of J_m
		CHECK(std::fabs(d.modes[i].radial[pond::kRadialPoints]) < 1e-5f);
	}
}

TEST_CASE("every mode shape has unit RMS over its pond, square and round") {
	constexpr int kGrid = 400;
	for (const int m : { 0, 1, 13, 77, 143 }) {
		double sq = 0.0;
		for (int a = 0; a < kGrid; ++a) {
			for (int b = 0; b < kGrid; ++b) {
				const double v = pond::squareShape(m, (a + 0.5) / kGrid, (b + 0.5) / kGrid);
				sq += v * v;
			}
		}
		CHECK(sq / (kGrid * kGrid) == doctest::Approx(1.0).epsilon(1e-3));
		// THE DISC, integrated in polar coordinates directly (not through the square's map).
		const pond::DiscMode& mode = pond::discModes().modes[static_cast<size_t>(m)];
		size_t peak = 0;
		for (size_t i = 0; i < mode.radial.size(); ++i) {
			peak = std::fabs(mode.radial[i]) > std::fabs(mode.radial[peak]) ? i : peak;
		}
		const double scale = mode.radial[peak] / pond::besselJ(mode.m, mode.j * static_cast<double>(peak) / pond::kRadialPoints);
		double dsum = 0.0;
		constexpr int kR = 600;
		constexpr int kT = 256;
		for (int a = 0; a < kR; ++a) {
			const double r = (a + 0.5) / kR;
			const double radial = pond::besselJ(mode.m, mode.j * r) * scale;
			for (int b = 0; b < kT; ++b) {
				const double th = 2.0 * kPi * (b + 0.5) / kT;
				const double ang = mode.m == 0 ? 1.0 : (mode.sine ? std::sin(mode.m * th) : std::cos(mode.m * th));
				const double v = radial * ang;
				dsum += v * v * r * (1.0 / kR) * (2.0 * kPi / kT);
			}
		}
		CHECK(dsum / kPi == doctest::Approx(1.0).epsilon(2e-3));
	}
}

TEST_CASE("a mode's energy, in closed form, is the sum it stands for") {
	for (const double r : { 0.9, 0.999, 0.99995 }) {
		for (const double w : { 0.01, 0.3, 2.5 }) {
			double sum = 0.0;
			double rn = 1.0;
			for (int n = 0; n < 4000000 && rn > 1e-12; ++n) {
				const double v = rn * std::sin(w * n);
				sum += v * v;
				rn *= r;
			}
			CHECK(pond::modeEnergy(r, w) == doctest::Approx(sum).epsilon(1e-6));
		}
	}
}

TEST_CASE("two modes' cross energy, in closed form, is the sum it stands for") {
	for (const auto& [r1, w1, r2, w2] : { std::array<double, 4> { 0.999, 0.3, 0.998, 0.3 }, std::array<double, 4> { 0.9995, 0.1, 0.9990, 0.102 },
	                                     std::array<double, 4> { 0.99, 1.0, 0.995, 2.0 } }) {
		double sum = 0.0;
		double rn = 1.0;
		for (int n = 0; n < 4000000 && rn > 1e-14; ++n) {
			sum += rn * std::sin(w1 * n) * std::sin(w2 * n);
			rn *= r1 * r2;
		}
		CHECK(pond::modeCrossEnergy(r1, w1, r2, w2) == doctest::Approx(sum).epsilon(1e-6));
	}
}

TEST_CASE("the engine's pitches are f0 (k / k_lowest)^p and the lowest is Size, on every shore and surface") {
	for (const int shore : { 0, 1 }) {
		for (const float surface : { 0.0f, 0.5f, 1.0f }) {
			for (const float length : { 0.0f, 0.6f }) {
				pond::Settings s = allWet();
				s.shore = shore;
				s.surface = surface;
				s.length = length;
				s.size = static_cast<float>(std::log2(90.0));
				pond::Pond e;
				prepared(e, s);
				(void)render(e, std::vector<float>(64, 0.0f));
				const double f0 = std::exp2(static_cast<double>(s.size));
				const double p = 1.0 + surface;
				const double aspect = std::pow(4.0, static_cast<double>(length));
				CAPTURE(shore);
				CAPTURE(surface);
				CHECK(e.modeHzForTest(0) == doctest::Approx(f0).epsilon(1e-12));
				for (int m = 0; m < pond::kModes; m += 7) {
					double k = 0.0;
					if (shore == 1) {
						k = pond::discModes().modes[static_cast<size_t>(m)].j / 2.404825557695773;
					}
					else {
						const double mm = 1 + m / 12;
						const double nn = 1 + m % 12;
						k = std::sqrt((mm * mm / aspect + nn * nn * aspect) / (1.0 / aspect + aspect));
					}
					CHECK(e.modeHzForTest(m) == doctest::Approx(f0 * std::pow(k, p)).epsilon(1e-6));
				}
			}
		}
	}
}

TEST_CASE("every mode's pole radius gives its T60: Decay over (k / k_lowest)^(2 Murk)") {
	for (const float murk : { 0.0f, 0.5f, 1.0f }) {
		pond::Settings s = allWet();
		s.murk = murk;
		s.decay = static_cast<float>(std::log2(2.0));
		s.surface = 0.0f; // Skin: k is f / f0
		pond::Pond e;
		prepared(e, s);
		(void)render(e, std::vector<float>(64, 0.0f));
		for (int m = 0; m < pond::kModes; m += 11) {
			const double k = e.modeHzForTest(m) / e.modeHzForTest(0);
			const double t60 = std::max(pond::kMinModeT60, 2.0 / std::pow(k, 2.0 * murk));
			const double r = std::pow(1e-3, 1.0 / (t60 * kSampleRate));
			CHECK(e.modeRadiusForTest(m) == doctest::Approx(r).epsilon(1e-12));
		}
	}
}

TEST_CASE("modes near Nyquist fade out and above the ceiling take no input and give no output") {
	pond::Settings s = allWet();
	s.surface = 1.0f; // Ice: the top of the grid is far above Nyquist
	s.size = static_cast<float>(std::log2(1000.0));
	pond::Pond e;
	prepared(e, s);
	(void)render(e, std::vector<float>(64, 0.0f));
	int silent = 0;
	for (int m = 0; m < pond::kModes; ++m) {
		if (e.modeHzForTest(m) >= pond::kCeiling * kSampleRate) {
			++silent;
			CHECK(e.inputWeightForTest(m) == 0.0f);
			CHECK(e.leftWeightForTest(m) == 0.0f);
			CHECK(e.rightWeightForTest(m) == 0.0f);
		}
	}
	CHECK(silent > 0);
}

//--------------------------------------------------------------------------------------------------//
// THE LEVEL.                                                                                     //
//--------------------------------------------------------------------------------------------------//

TEST_CASE("white noise in gives its own power out, on every shore, length, surface, murk and handle") {
	struct Case {
		int shore;
		float length;
		float surface;
		float murk;
		float size;
		float sx, sy, lx, ly;
	};
	const Case cases[] = {
		{ 0, 0.25f, 0.5f, 0.5f, 110.0f, 0.37f, 0.41f, 0.22f, 0.70f },
		{ 0, 0.0f, 0.0f, 0.0f, 60.0f, 0.5f, 0.5f, 0.2f, 0.2f },
		{ 0, 1.0f, 1.0f, 1.0f, 400.0f, 0.1f, 0.85f, 0.9f, 0.3f },
		{ 1, 0.25f, 0.5f, 0.5f, 110.0f, 0.37f, 0.41f, 0.22f, 0.70f },
		{ 1, 0.25f, 0.0f, 0.2f, 200.0f, 0.5f, 0.5f, 0.8f, 0.5f },
		{ 1, 0.25f, 1.0f, 0.9f, 1500.0f, 0.95f, 0.5f, 0.05f, 0.6f },
	};
	const std::vector<float> in = noise(static_cast<size_t>(5.0 * kSampleRate), 0.5f);
	const double inPower = power(in, in.size() / 2, in.size());
	for (const Case& c : cases) {
		pond::Settings s = allWet();
		s.shore = c.shore;
		s.length = c.length;
		s.surface = c.surface;
		s.murk = c.murk;
		s.size = static_cast<float>(std::log2(static_cast<double>(c.size)));
		s.decay = static_cast<float>(std::log2(0.4));
		s.stoneX = c.sx;
		s.stoneY = c.sy;
		s.leftX = c.lx;
		s.leftY = c.ly;
		pond::Pond e;
		prepared(e, s);
		const Run r = render(e, in);
		const double outPower = power(r.left, in.size() / 2, in.size());
		CAPTURE(c.shore);
		CAPTURE(c.surface);
		CAPTURE(c.size);
		CHECK(std::fabs(db(outPower / inPower)) < 1.0);
	}
}

TEST_CASE("a splash's energy out is its amplitude squared") {
	// ONE HIT, rendered twice from one seed: with Splash and without. The pond is linear, so the difference is the
	// splash's own ring; struck at the stone, its energy on a float is a^2 (`Pond::strike`, the normalisation).
	std::vector<float> in(static_cast<size_t>(4.0 * kSampleRate), 0.0f);
	for (size_t i = 1000; i < 1240; ++i) {
		in[i] = 0.5f;
	}
	pond::Settings s = allWet();
	s.decay = static_cast<float>(std::log2(0.3));
	pond::Pond plain;
	prepared(plain, s);
	const Run a = render(plain, in);
	s.splash = 0.5f;
	pond::Pond splashed;
	prepared(splashed, s);
	const Run b = render(splashed, in);
	REQUIRE(splashed.hitsForTest() == 1);
	REQUIRE(splashed.lastSplashForTest() > 0.0);
	std::vector<float> diff(a.left.size());
	for (size_t i = 0; i < diff.size(); ++i) {
		diff[i] = b.left[i] - a.left[i];
	}
	const double want = splashed.lastSplashForTest() * splashed.lastSplashForTest();
	CHECK(std::fabs(db(energy(diff) / want)) < 1.0);
	CHECK(energy(diff) > 0.0);
}

//--------------------------------------------------------------------------------------------------//
// MIX, AND WHAT IS INERT AT 0.                                                                    //
//--------------------------------------------------------------------------------------------------//

TEST_CASE("at Mix 0 the output is the input, to the bit, whatever the pond does") {
	pond::Settings s {};
	s.mix = 0.0f;
	s.splash = 1.0f;
	s.rain = 1.0f;
	s.throwAmount = 1.0f;
	s.bob = 1.0f;
	s.hpWet = 9.0f;
	s.subThru = true;
	pond::Pond e;
	prepared(e, s);
	const std::vector<float> inL = noise(48000, 0.4f, 7u);
	const std::vector<float> inR = noise(48000, 0.4f, 8u);
	const Run r = render(e, inL, inR, 333);
	CHECK(r.left == inL);
	CHECK(r.right == inR);
}

TEST_CASE("Throw 0 lands every hit on the stone; Throw moves it within its reach, and back at 0 it comes home") {
	std::vector<float> in(static_cast<size_t>(3.0 * kSampleRate), 0.0f);
	for (size_t hit = 0; hit < 10; ++hit) {
		for (size_t i = 0; i < 200; ++i) {
			in[hit * 12000 + 500 + i] = 0.6f;
		}
	}
	pond::Settings s = allWet();
	pond::Pond still;
	prepared(still, s);
	(void)render(still, in);
	CHECK(still.hitsForTest() == 10);
	CHECK(still.landingForTest().u == doctest::Approx(pond::inPond(s.stoneX)));
	CHECK(still.landingForTest().v == doctest::Approx(pond::inPond(s.stoneY)));

	s.throwAmount = 0.6f;
	pond::Pond thrown;
	prepared(thrown, s);
	int moved = 0;
	for (size_t hit = 0; hit < 10; ++hit) {
		std::vector<float> chunk(in.begin() + static_cast<long>(hit * 12000), in.begin() + static_cast<long>((hit + 1) * 12000));
		(void)render(thrown, chunk);
		const pond::Point at = thrown.landingForTest();
		const double d = std::hypot(at.u - static_cast<double>(s.stoneX), at.v - static_cast<double>(s.stoneY));
		CHECK(d <= pond::kThrowReach * 0.6 + 1e-9);
		moved += d > 1e-6 ? 1 : 0;
	}
	CHECK(moved >= 9);
	s.throwAmount = 0.0f;
	thrown.setTarget(s);
	(void)render(thrown, std::vector<float>(256, 0.0f));
	CHECK(thrown.landingForTest().u == doctest::Approx(pond::inPond(s.stoneX)));
	CHECK(thrown.landingForTest().v == doctest::Approx(pond::inPond(s.stoneY)));
}

TEST_CASE("Rain 0 drops nothing; Rain drops at the rate the input's level sets, and none on silence") {
	const std::vector<float> loud = noise(static_cast<size_t>(10.0 * kSampleRate), 0.5f);
	pond::Settings s = allWet();
	pond::Pond dry;
	prepared(dry, s);
	(void)render(dry, loud);
	CHECK(dry.dropsForTest() == 0);

	// A SQUARE WAVE OF +-kRainReference: |x| is that, constantly, so the follower sits on it and the rate is Rain x
	// kMaxDropsPerSecond.
	std::vector<float> square(loud.size());
	for (size_t i = 0; i < square.size(); ++i) {
		square[i] = static_cast<float>((i / 240) % 2 == 0 ? pond::kRainReference : -pond::kRainReference);
	}
	s.rain = 0.5f;
	pond::Pond wet;
	prepared(wet, s);
	(void)render(wet, square);
	const double expected = 0.5 * pond::kMaxDropsPerSecond * 10.0;
	CHECK(static_cast<double>(wet.dropsForTest()) == doctest::Approx(expected).epsilon(0.08));

	pond::Pond silent;
	prepared(silent, s);
	(void)render(silent, std::vector<float>(static_cast<size_t>(2.0 * kSampleRate), 0.0f));
	CHECK(silent.dropsForTest() == 0);
}

TEST_CASE("Splash 0 and Rain 0 and Bob 0 change nothing: the render is the same as a pond that never heard of them") {
	// THE SAME RENDER with the additions at 0 and each at 0 after being up (the state they left must not linger in the
	// sound beyond what they rang): here, never raised, against the defaults — and Bob 0 holds the floats on the handles.
	pond::Settings s = allWet();
	s.bobRate = 1.5f; // a rate with no Bob moves nothing
	const std::vector<float> in = noise(24000, 0.3f);
	pond::Pond a;
	prepared(a, allWet());
	const Run ra = render(a, in);
	pond::Pond b;
	prepared(b, s);
	const Run rb = render(b, in);
	CHECK(ra.left == rb.left);
	CHECK(ra.right == rb.right);
	CHECK(b.leftFloatForTest().u == doctest::Approx(pond::inPond(s.leftX)));
	CHECK(b.rightFloatForTest().v == doctest::Approx(pond::inPond(s.rightY)));
}

TEST_CASE("Bob moves each float on its two sines, restated") {
	pond::Settings s = allWet();
	s.bob = 0.8f;
	s.bobRate = 0.0f; // 1 Hz
	pond::Pond e;
	prepared(e, s);
	const size_t n = 32 * 700; // a whole number of ticks: the floats are where the tick at the last block put them
	(void)render(e, std::vector<float>(n + 32, 0.0f), 32);
	const double t = static_cast<double>(n) / kSampleRate;
	const pond::Point l = pond::bobbed({ s.leftX, s.leftY }, s.bob, 1.0, t, 0);
	const pond::Point r = pond::bobbed({ s.rightX, s.rightY }, s.bob, 1.0, t, 1);
	CHECK(e.leftFloatForTest().u == doctest::Approx(l.u).epsilon(1e-12));
	CHECK(e.leftFloatForTest().v == doctest::Approx(l.v).epsilon(1e-12));
	CHECK(e.rightFloatForTest().u == doctest::Approx(r.u).epsilon(1e-12));
	CHECK(e.rightFloatForTest().v == doctest::Approx(r.v).epsilon(1e-12));
	CHECK(std::hypot(l.u - s.leftX, l.v - s.leftY) > 1e-3);
}

//--------------------------------------------------------------------------------------------------//
// KEY, STILL, THE TAIL, THE PARTITION.                                                           //
//--------------------------------------------------------------------------------------------------//

TEST_CASE("with Key on the lowest mode is the played note, Semis from it, and it keeps it when the note is let go") {
	pond::Settings s = allWet();
	s.key = true;
	s.semis = -12.0f;
	pond::Pond e;
	prepared(e, s);
	feathers::device::NoteContext note {};
	note.gate = true;
	note.pitchSemitones = 64.0f;
	e.setNoteContext(note);
	(void)render(e, std::vector<float>(24000, 0.0f));
	const double want = 440.0 * std::exp2((64.0 - 12.0 - 69.0) / 12.0);
	CHECK(e.rootHzForTest() == doctest::Approx(want).epsilon(1e-9));
	note.gate = false;
	note.pitchSemitones = 30.0f;
	e.setNoteContext(note);
	(void)render(e, std::vector<float>(24000, 0.0f));
	CHECK(e.rootHzForTest() == doctest::Approx(want).epsilon(1e-9));
}

TEST_CASE("Still holds the ring without growing, and lets the ring die once it is let go") {
	pond::Settings s = allWet();
	s.decay = static_cast<float>(std::log2(0.5));
	pond::Pond e;
	prepared(e, s);
	(void)render(e, noise(12000, 0.5f));
	s.still = true;
	e.setTarget(s);
	(void)render(e, std::vector<float>(4800, 0.0f)); // past kStillSeconds
	CHECK(e.stillForTest() == 1.0);
	CHECK(e.modeRadiusForTest(0) == pond::kStillRadius);
	const auto modeEnergy = [&] {
		double sum = 0.0;
		for (int m = 0; m < pond::kModes; ++m) {
			sum += static_cast<double>(e.modeReForTest(m)) * e.modeReForTest(m) + static_cast<double>(e.modeImForTest(m)) * e.modeImForTest(m);
		}
		return sum;
	};
	// EVERY ROTATION AS RUN IS INSIDE STILL'S RADIUS (so nothing grows) and within float's grain of it.
	for (int m = 0; m < pond::kModes; ++m) {
		CHECK(e.rotationNormForTest(m) <= pond::kStillRadius * pond::kStillRadius);
		CHECK(e.rotationNormForTest(m) > pond::kStillRadius * pond::kStillRadius - 4.0e-7);
	}
	const size_t heldFor = static_cast<size_t>(5.0 * kSampleRate);
	double held = 0.0;
	double expected = 0.0;
	for (int m = 0; m < pond::kModes; ++m) {
		const double em = static_cast<double>(e.modeReForTest(m)) * e.modeReForTest(m) + static_cast<double>(e.modeImForTest(m)) * e.modeImForTest(m);
		held += em;
		expected += em * std::pow(e.rotationNormForTest(m), static_cast<double>(heldFor));
	}
	REQUIRE(held > 0.0);
	(void)render(e, std::vector<float>(heldFor, 0.0f));
	const double later = modeEnergy();
	// HELD: each mode's energy falls by exactly its rotation's squared size a sample — a T60 of minutes.
	CHECK(later == doctest::Approx(expected).epsilon(2e-3));
	CHECK(later > 0.85 * held);
	CHECK(later < held);
	s.still = false;
	e.setTarget(s);
	(void)render(e, std::vector<float>(static_cast<size_t>(2.0 * kSampleRate), 0.0f));
	CHECK(modeEnergy() < held * 1e-6);
}

TEST_CASE("the tail reaches exact silence, and then the pond says it holds none") {
	pond::Settings s = allWet();
	s.decay = static_cast<float>(std::log2(1.0));
	s.hpWet = 8.0f;
	s.subThru = true;
	pond::Pond e;
	prepared(e, s);
	(void)render(e, noise(4800, 0.5f));
	CHECK(e.holdsTail());
	const Run r = render(e, std::vector<float>(static_cast<size_t>(8.0 * kSampleRate), 0.0f));
	CHECK(!e.holdsTail());
	const size_t tailFrom = static_cast<size_t>(7.0 * kSampleRate);
	bool silent = true;
	for (size_t i = tailFrom; i < r.left.size(); ++i) {
		silent = silent && r.left[i] == 0.0f && r.right[i] == 0.0f;
	}
	CHECK(silent);
}

TEST_CASE("the render is the same in any partition, rain, throws and bob included") {
	pond::Settings s = allWet();
	s.rain = 0.7f;
	s.throwAmount = 0.8f;
	s.splash = 0.6f;
	s.bob = 0.5f;
	s.seed = 42;
	std::vector<float> in = noise(48000, 0.3f, 99u);
	for (size_t i = 5000; i < 5200; ++i) {
		in[i] = 0.9f;
	}
	std::vector<Run> runs;
	for (const int block : { 1, 37, 512 }) {
		pond::Pond e;
		prepared(e, s);
		runs.push_back(render(e, in, block));
	}
	CHECK(runs[0].left == runs[1].left);
	CHECK(runs[0].left == runs[2].left);
	CHECK(runs[0].right == runs[2].right);
}

TEST_CASE("the same seed rains the same way; another seed another way") {
	pond::Settings s = allWet();
	s.rain = 0.8f;
	const std::vector<float> in = noise(48000, 0.3f);
	pond::Pond a;
	prepared(a, s);
	pond::Pond b;
	prepared(b, s);
	s.seed = 2;
	pond::Pond c;
	prepared(c, s);
	const Run ra = render(a, in);
	const Run rb = render(b, in);
	const Run rc = render(c, in);
	CHECK(ra.left == rb.left);
	CHECK(ra.left != rc.left);
}

TEST_CASE("the floats hear different things: the two channels are not one") {
	pond::Pond e;
	prepared(e, allWet());
	const Run r = render(e, noise(48000, 0.3f));
	double cross = 0.0;
	double pl = 0.0;
	double pr = 0.0;
	for (size_t i = 24000; i < r.left.size(); ++i) {
		cross += static_cast<double>(r.left[i]) * r.right[i];
		pl += static_cast<double>(r.left[i]) * r.left[i];
		pr += static_cast<double>(r.right[i]) * r.right[i];
	}
	CHECK(std::fabs(cross / std::sqrt(pl * pr)) < 0.5);
}

TEST_CASE("changing Shore mid-run takes the stone and the floats onto the new pond's modes, as a fresh pond of it has them") {
	pond::Settings s = allWet();
	pond::Pond e;
	prepared(e, s);
	(void)render(e, noise(4800, 0.3f));
	s.shore = static_cast<int>(pond::Shore::Round);
	e.setTarget(s);
	(void)render(e, std::vector<float>(256, 0.0f));
	pond::Pond fresh;
	prepared(fresh, s);
	(void)render(fresh, std::vector<float>(256, 0.0f));
	for (int m = 0; m < pond::kModes; ++m) {
		CHECK(e.inputWeightForTest(m) == doctest::Approx(fresh.inputWeightForTest(m)).epsilon(1e-6));
		CHECK(e.leftWeightForTest(m) == doctest::Approx(fresh.leftWeightForTest(m)).epsilon(1e-6));
		CHECK(e.rightWeightForTest(m) == doctest::Approx(fresh.rightWeightForTest(m)).epsilon(1e-6));
	}
	// and the round pond's input weights are its disc shapes at the stone, not the square's
	const double u = pond::inPond(s.stoneX);
	const double v = pond::inPond(s.stoneY);
	CHECK(std::fabs(e.inputWeightForTest(1)) > 0.0f);
	CHECK(e.inputWeightForTest(1) / e.inputWeightForTest(0)
	      == doctest::Approx((pond::shapeOf(pond::Shore::Round, 1, u, v) / pond::shapeOf(pond::Shore::Round, 0, u, v))
	                         * (std::sqrt(pond::modeEnergy(e.modeRadiusForTest(0), 2.0 * kPi * e.modeHzForTest(0) / kSampleRate))
	                            / std::sqrt(pond::modeEnergy(e.modeRadiusForTest(1), 2.0 * kPi * e.modeHzForTest(1) / kSampleRate))))
	          .epsilon(1e-4));
}

TEST_CASE("a NaN or Inf input sample is silence to the pond: what comes after is finite and the tail still ends") {
	pond::Settings s = allWet();
	s.hpWet = 8.0f;
	s.subThru = true;
	s.decay = static_cast<float>(std::log2(0.5));
	pond::Pond e;
	prepared(e, s);
	std::vector<float> inL = noise(4800, 0.3f);
	std::vector<float> inR = inL;
	inL[1000] = std::numeric_limits<float>::quiet_NaN();
	inR[2000] = std::numeric_limits<float>::infinity();
	const Run r = render(e, inL, inR, 256);
	for (size_t i = 2001; i < r.left.size(); ++i) {
		REQUIRE(std::isfinite(r.left[i]));
		REQUIRE(std::isfinite(r.right[i]));
	}
	for (int m = 0; m < pond::kModes; ++m) {
		REQUIRE(std::isfinite(e.modeReForTest(m)));
	}
	const Run tail = render(e, std::vector<float>(static_cast<size_t>(5.0 * kSampleRate), 0.0f));
	CHECK(tail.left.back() == 0.0f);
	CHECK(!e.holdsTail());
}
