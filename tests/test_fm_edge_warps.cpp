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

// THE EDGE WARPS (hard sync and flip, dsp/fm_edge_warps.h) IN THE VOICE: the closed form of what they make, what the band-limited step buys against aliasing in the real kernel, and the edges that fall on a
// call's boundary and under routed phase modulation.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "dsp/fm_edge_warps.h"
#include "dsp/fm_voice.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {

using namespace feathers;
namespace fe = feathers::fmedge;

constexpr double kRate = 48000.0;
constexpr double kPi = 3.14159265358979323846;

fmx::Controls sawSlot(fmwarp::PhaseWarp kind, float amount) {
	fmx::Controls c;
	c.slot[0].shapes = { 0.0f, 0.0f, 1.0f, 0.0f };
	c.slot[0].level = 1.0f;
	c.slot[0].warp[0] = { kind, amount, 0.0f };
	c.slot[1].level = 0.0f;
	return c;
}

std::vector<float> render(fmx::Voice& v, int samples, int cut = 32) {
	std::vector<float> out(static_cast<size_t>(samples));
	for (int at = 0; at < samples; at += cut) {
		v.renderMono(out.data() + at, std::min(cut, samples - at));
	}
	return out;
}

fmx::Voice start(const fmx::Controls& c, double hz, bool step = true) {
	fmx::Voice v;
	v.setSampleRate(kRate);
	v.setControls(c);
	v.noteOn(hz, 7);
	v.setEdgeStepForTest(step);
	return v;
}

/// A RADIX-2 COMPLEX FFT, in place (the test's own: nothing of the kernel's).
void fft(std::vector<std::complex<double>>& a) {
	const size_t n = a.size();
	for (size_t i = 1, j = 0; i < n; ++i) {
		size_t bit = n >> 1;
		for (; j & bit; bit >>= 1) {
			j ^= bit;
		}
		j ^= bit;
		if (i < j) {
			std::swap(a[i], a[j]);
		}
	}
	for (size_t len = 2; len <= n; len <<= 1) {
		const double ang = -2.0 * kPi / static_cast<double>(len);
		const std::complex<double> wl(std::cos(ang), std::sin(ang));
		for (size_t i = 0; i < n; i += len) {
			std::complex<double> w(1.0, 0.0);
			for (size_t k = 0; k < len / 2; ++k) {
				const std::complex<double> u = a[i + k], t = a[i + k + len / 2] * w;
				a[i + k] = u + t;
				a[i + k + len / 2] = u - t;
				w *= wl;
			}
		}
	}
}

/// THE ALIASED SHARE OF A SIGNAL'S ENERGY, in dB: a Hann-windowed spectrum of `n` samples after `skip`, less the bins within 4 of every harmonic of `f0` (the harmonics and their leakage), over the whole.
double aliasDb(const std::vector<float>& x, double f0, size_t skip = 4096, size_t n = 65536) {
	std::vector<std::complex<double>> a(n);
	for (size_t i = 0; i < n; ++i) {
		const double w = 0.5 - 0.5 * std::cos(2.0 * kPi * static_cast<double>(i) / static_cast<double>(n));
		a[i] = static_cast<double>(x[skip + i]) * w;
	}
	fft(a);
	std::vector<bool> harmonic(n / 2, false);
	for (double h = f0; h < kRate / 2.0; h += f0) {
		const long c = std::lround(h / kRate * static_cast<double>(n));
		for (long b = c - 4; b <= c + 4; ++b) {
			if (b >= 0 && b < static_cast<long>(n / 2)) {
				harmonic[static_cast<size_t>(b)] = true;
			}
		}
	}
	double total = 0.0, alias = 0.0;
	for (size_t b = 4; b < n / 2; ++b) {
		const double p = std::norm(a[b]);
		total += p;
		if (!harmonic[b]) {
			alias += p;
		}
	}
	return 10.0 * std::log10(alias / total);
}

/// THE IDEAL WAVE of the slot over one cycle of the master (a naive saw read through the edge map), and its harmonic amplitudes by a direct sum.
std::vector<double> idealHarmonics(fmwarp::PhaseWarp kind, float amount, int count) {
	constexpr int kPoints = 1 << 15;
	std::vector<double> w(kPoints);
	const double param = kind == fe::kSync ? fe::syncRatio(amount) : fe::flipPoint(amount);
	for (int i = 0; i < kPoints; ++i) {
		const double m = static_cast<double>(i) / kPoints;
		const double q = kind == fe::kSync ? fe::syncRead(m, param) : fe::flipRead(m, param);
		w[static_cast<size_t>(i)] = 2.0 * q - 1.0;
	}
	std::vector<double> amp(static_cast<size_t>(count) + 1, 0.0);
	for (int k = 1; k <= count; ++k) {
		double c = 0.0, s = 0.0;
		for (int i = 0; i < kPoints; ++i) {
			const double ph = 2.0 * kPi * static_cast<double>((static_cast<long long>(k) * i) % kPoints) / kPoints;
			c += w[static_cast<size_t>(i)] * std::cos(ph);
			s += w[static_cast<size_t>(i)] * std::sin(ph);
		}
		amp[static_cast<size_t>(k)] = 2.0 * std::sqrt(c * c + s * s) / kPoints;
	}
	return amp;
}

double amplitudeAt(const std::vector<float>& x, size_t from, size_t count, double hz) {
	double c = 0.0, s = 0.0;
	for (size_t i = 0; i < count; ++i) {
		const double t = static_cast<double>(from + i) / kRate;
		c += static_cast<double>(x[from + i]) * std::cos(2.0 * kPi * hz * t);
		s += static_cast<double>(x[from + i]) * std::sin(2.0 * kPi * hz * t);
	}
	return 2.0 * std::sqrt(c * c + s * s) / static_cast<double>(count);
}

} // namespace

TEST_CASE("edge warps: the residuals are the smoothed step and ramp of a triangle two samples wide, less the plain ones") {
	for (float u : { 0.0f, 0.1f, 0.5f, 0.9f }) {
		// the smoothed unit step at the sample before the edge (distance 1 - u) and after (u): S(t) = (t + 1)^2 / 2 below the edge, 1 - (1 - t)^2 / 2 above it
		const double tb = static_cast<double>(u) - 1.0, ta = static_cast<double>(u);
		CHECK(fe::stepBefore(u) == doctest::Approx((tb + 1.0) * (tb + 1.0) / 2.0).epsilon(1e-6));
		CHECK(fe::stepAfter(u) == doctest::Approx(1.0 - (1.0 - ta) * (1.0 - ta) / 2.0 - 1.0).epsilon(1e-6));
		// the two sum to the step's own area under the correction: the residual of a step integrates to zero over the two samples' worth of kernel
		CHECK(fe::rampBefore(u) == doctest::Approx(std::pow(tb + 1.0, 3.0) / 6.0).epsilon(1e-6));
		CHECK(fe::rampAfter(u) == doctest::Approx(std::pow(1.0 - ta, 3.0) / 6.0).epsilon(1e-6));
	}
	CHECK(fe::syncRatio(0.0f) == 1.0);
	CHECK(fe::syncRatio(0.25f) == 2.75);
	CHECK(fe::flipPoint(0.25f) == 0.75);
	CHECK(fe::speedUp(fe::kSync, 1.0f) == 8.0);
	CHECK(fe::speedUp(fe::kFlip, 1.0f) == 1.0);
}

TEST_CASE("edge warps: sync and flip on a saw have the harmonic amplitudes of the closed form (amounts 0.25 and 0.75)") {
	for (fmwarp::PhaseWarp kind : { fe::kSync, fe::kFlip }) {
		for (float amount : { 0.25f, 0.75f }) {
			INFO((kind == fe::kSync ? "sync " : "flip "), amount);
			const double f0 = 240.0; // 200 samples a cycle: whole cycles in the window
			fmx::Voice v = start(sawSlot(kind, amount), f0);
			const std::vector<float> x = render(v, 4000 + 2000);
			const std::vector<double> ideal = idealHarmonics(kind, amount, 24);
			double worst = 0.0, top = 0.0;
			for (int k = 1; k <= 24; ++k) {
				const double got = amplitudeAt(x, 2000, 4000, f0 * k);
				worst = std::max(worst, std::fabs(got - ideal[static_cast<size_t>(k)]));
				top = std::max(top, ideal[static_cast<size_t>(k)]);
			}
			CHECK(top > 0.1); // the harmonics are not all small
			CHECK(worst < 0.03 * top);
		}
	}
}

TEST_CASE("edge warps: amount 0 is no warp, to the bit, for sync and for flip") {
	fmx::Voice plain = start(sawSlot(fmwarp::PhaseWarp::None, 0.0f), 330.0);
	const std::vector<float> base = render(plain, 4096);
	for (fmwarp::PhaseWarp kind : { fe::kSync, fe::kFlip }) {
		fmx::Voice v = start(sawSlot(kind, 0.0f), 330.0);
		const std::vector<float> got = render(v, 4096);
		CHECK(std::memcmp(got.data(), base.data(), got.size() * sizeof(float)) == 0);
	}
}

TEST_CASE("edge warps: the band-limited step takes the aliasing down, saw at amount 0.25 at three pitches") {
	// MEASURED (this kernel, saw at amount 0.25): sync gains 5.9 dB at 220 Hz and 7.0 at 880 and loses 1.5 at 2000 (the saw there has about 20 harmonics, so the residual's own energy is as large as what it removes); flip gains 0.0 at all three (a
	// reflection's corner is small, and its wrap step is nil at this amount for a saw, whose table passes through zero at both ends). The kernel is deterministic, so the margins below sit 0.3 dB under the measurement: tight enough that a residual put on the wrong samples (5.1 and 5.9 dB) is red.
	struct Row {
		const char* name;
		fmwarp::PhaseWarp kind;
		double minGain[3]; // the least improvement in dB asserted at 220, 880 and 2000 Hz
	};
	const Row kinds[] = { { "sync", fe::kSync, { 5.6, 6.6, -3.0 } }, { "flip", fe::kFlip, { -0.5, -0.5, -0.5 } } };
	const double pitches[3] = { 220.0, 880.0, 2000.0 };
	for (const Row& r : kinds) {
		for (size_t pi = 0; pi < 3; ++pi) {
			const double hz = pitches[pi];
			fmx::Voice with = start(sawSlot(r.kind, 0.25f), hz, true), without = start(sawSlot(r.kind, 0.25f), hz, false);
			const double a = aliasDb(render(with, 4096 + 65536), hz), b = aliasDb(render(without, 4096 + 65536), hz);
			std::printf("ALIAS %s %5.0f Hz: plain %.1f dB, with the step %.1f dB (gain %.1f)\n", r.name, hz, b, a, b - a);
			CHECK(b - a > r.minGain[pi]);
		}
	}
}

TEST_CASE("edge warps: whatever the call cut, the output is the same, edges on a call's first sample included") {
	for (fmwarp::PhaseWarp kind : { fe::kSync, fe::kFlip }) {
		std::vector<float> first;
		for (int cut : { 4, 12, 20, 32 }) {
			fmx::Voice v = start(sawSlot(kind, 0.4f), 313.0);
			const std::vector<float> out = render(v, 6000, cut);
			if (cut == 4) {
				first = out;
			}
			else {
				CHECK(std::memcmp(first.data(), out.data(), out.size() * sizeof(float)) == 0);
			}
		}
		CHECK(std::fabs(first[3000]) + std::fabs(first[3001]) > 0.0);
	}
}

TEST_CASE("edge warps: under routed phase modulation the edge is found on the un-modulated phase, so the step still takes the aliasing down") {
	fmx::Controls c = sawSlot(fe::kSync, 0.25f);
	c.slot[1].coarseSemitones = 12.0f; // B a sine an octave up, silent in the mix
	c.route[static_cast<size_t>(fmx::routeIndex(0, 1))].fm = 0.15f;
	const double hz = 880.0;
	fmx::Voice with = start(c, hz, true), without = start(c, hz, false);
	const double a = aliasDb(render(with, 4096 + 65536), hz), b = aliasDb(render(without, 4096 + 65536), hz);
	std::printf("ALIAS under PM: plain %.1f dB, with the step %.1f dB (gain %.1f)\n", b, a, b - a);
	CHECK(b - a > 3.0);
}
