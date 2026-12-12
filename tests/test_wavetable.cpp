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

// THE WAVETABLE (src/dsp/wavetable.*) AND THE FM VOICE'S TABLE SLOT, asserted by VALUE: each expected figure is restated here from its definition (a harmonic sum from a naive DFT of the
// source, the crossfade as two single-frame renders mixed by the weights, the Position ramp as a line), and a comparison of one render with another is only ever the second assertion.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "dsp/fm_voice.h"
#include "dsp/wavetable.h"
#include "dsp/wavetable_builtin.h"
#include "platform_pin.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

namespace {

using namespace feathers;

constexpr double kRate = 48000.0;
constexpr double kPi = 3.14159265358979323846;
constexpr int kN = TableSet::kSourceLength;

/// Frames of white-ish noise from a fixed LCG (every harmonic present), each in [-0.5, 0.5] (peak below one, so nothing is scaled).
std::vector<float> noiseFrames(int count, uint32_t seed) {
	std::vector<float> x(static_cast<size_t>(count) * kN);
	uint32_t s = seed;
	for (float& v : x) {
		s = s * 1664525u + 1013904223u;
		v = static_cast<float>(static_cast<double>(s >> 8) / 16777216.0 - 0.5);
	}
	return x;
}

/// One frame of `gain` times the saw with harmonics 1..1023 (the source's own band: harmonic 1024 cannot be a sine of 2048 points).
std::vector<float> sawFrame(double gain) {
	std::vector<float> x(kN);
	for (int n = 0; n < kN; ++n) {
		double a = 0.0;
		for (int k = 1; k < kN / 2; ++k) {
			a += 2.0 / (kPi * k) * std::sin(2.0 * kPi * k * n / kN);
		}
		x[static_cast<size_t>(n)] = static_cast<float>(gain * a);
	}
	return x;
}

std::vector<float> sineFrame(double gain, int harmonic = 1) {
	std::vector<float> x(kN);
	for (int n = 0; n < kN; ++n) {
		x[static_cast<size_t>(n)] = static_cast<float>(gain * std::sin(2.0 * kPi * harmonic * n / kN));
	}
	return x;
}

/// THE ROW'S EXPECTED VALUES BY AN INDEPENDENT RESTATEMENT: a naive DFT of the source frame, then the harmonic sum 1..keep (the source's Nyquist, harmonic 1024, a lone cosine of Re X / N)
/// evaluated at the row's `len` points.
std::vector<double> expectedRow(const float* src, int keep, int len, double scale) {
	std::vector<double> a(static_cast<size_t>(kN / 2 + 1)), b(static_cast<size_t>(kN / 2 + 1));
	for (int k = 1; k <= kN / 2; ++k) {
		double re = 0.0, im = 0.0;
		for (int n = 0; n < kN; ++n) {
			const double ph = 2.0 * kPi * (static_cast<long long>(k) * n % kN) / kN;
			re += static_cast<double>(src[n]) * std::cos(ph);
			im -= static_cast<double>(src[n]) * std::sin(ph);
		}
		const double amp = k == kN / 2 ? 1.0 / kN : 2.0 / kN;
		a[static_cast<size_t>(k)] = amp * re;
		b[static_cast<size_t>(k)] = amp * im; // the sine's coefficient is -Im
	}
	std::vector<double> row(static_cast<size_t>(len));
	for (int n = 0; n < len; ++n) {
		double v = 0.0;
		for (int k = 1; k <= keep; ++k) {
			const double ph = 2.0 * kPi * (static_cast<long long>(k) * n % len) / len;
			v += a[static_cast<size_t>(k)] * std::cos(ph) - b[static_cast<size_t>(k)] * std::sin(ph);
		}
		row[static_cast<size_t>(n)] = v * scale;
	}
	return row;
}

/// `samples` host samples of the mono signal, in calls of `cut` (a multiple of four).
std::vector<float> render(fmx::Voice& v, int samples, int cut = 32) {
	std::vector<float> out(static_cast<size_t>(samples));
	for (int at = 0; at < samples; at += cut) {
		v.renderMono(out.data() + at, std::min(cut, samples - at));
	}
	return out;
}

fmx::Controls tableControls(const TableSet* t, float position = 0.0f) {
	fmx::Controls c;
	c.slot[0].kind = fmx::Kind::Table;
	c.slot[0].table = t;
	c.slot[0].position = position;
	c.slot[0].level = 1.0f;
	return c;
}

fmx::Voice start(const fmx::Controls& c, double hz = 220.0) {
	fmx::Voice v;
	v.setSampleRate(kRate);
	v.setControls(c);
	v.noteOn(hz, 7);
	return v;
}

double maxAbsDiff(const std::vector<float>& x, const std::vector<float>& y, int from = 0) {
	double d = 0.0;
	for (size_t i = static_cast<size_t>(from); i < x.size(); ++i) {
		d = std::max(d, std::fabs(static_cast<double>(x[i]) - static_cast<double>(y[i])));
	}
	return d;
}

constexpr int kSamples = 4800;

} // namespace

TEST_CASE("wavetable: the layout is mips 0 and 1 at 4096 points, mip 2 at 2048, halving to 64, a guard on every row, about 49 KB a frame") {
	const int want[11] = { 4096, 4096, 2048, 1024, 512, 256, 128, 64, 64, 64, 64 };
	for (int m = 0; m < 11; ++m) {
		CHECK(TableSet::mipLength(m) == want[m]);
	}
	int sum = 0;
	for (int m = 0; m < 11; ++m) {
		sum += want[m] + 1;
	}
	CHECK(TableSet::kFrameStride == sum);
	CHECK(TableSet::kFrameStride * 4 > 49000);
	CHECK(TableSet::kFrameStride * 4 < 50000);
	const std::vector<float> src = noiseFrames(3, 5);
	const auto t = TableSet::build(src.data(), 3);
	REQUIRE(t != nullptr);
	CHECK(t->frames() == 3);
	for (int f = 0; f < 3; ++f) {
		for (int m = 0; m < 11; ++m) {
			const float* r = t->row(f, m);
			CHECK(r[TableSet::mipLength(m)] == r[0]); // the guard
			CHECK(r == t->row(0, 0) + static_cast<size_t>(f) * TableSet::kFrameStride + TableSet::mipOffset(m)); // one contiguous allocation
		}
	}
	CHECK(TableSet::build(src.data(), 0) == nullptr);
	CHECK(TableSet::build(src.data(), 257) == nullptr);
	CHECK(TableSet::build(nullptr, 1) == nullptr);
}

TEST_CASE("wavetable: each mip holds exactly its harmonics, the DC dropped") {
	std::vector<float> src = noiseFrames(2, 11);
	for (int i = 0; i < kN; ++i) {
		src[static_cast<size_t>(kN + i)] += 0.25f; // a DC offset on the second frame, still under one
	}
	const auto t = TableSet::build(src.data(), 2);
	REQUIRE(t != nullptr);
	CHECK_FALSE(t->scaledDown());
	double worst = 0.0;
	for (int f = 0; f < 2; ++f) {
		for (int m = 0; m < 11; ++m) {
			const int len = TableSet::mipLength(m);
			const std::vector<double> want = expectedRow(src.data() + static_cast<size_t>(f) * kN, 1024 >> m, len, 1.0);
			const float* r = t->row(f, m);
			double mean = 0.0;
			for (int n = 0; n < len; ++n) {
				worst = std::max(worst, std::fabs(static_cast<double>(r[n]) - want[static_cast<size_t>(n)]));
				mean += static_cast<double>(r[n]);
			}
			CHECK(std::fabs(mean / len) < 1e-5);
		}
	}
	// A float transform of 2048 random harmonics: the bound is single precision's accumulation, far under the content (about 0.29 rms per frame).
	CHECK(worst < 2e-4);
}

TEST_CASE("wavetable: a source whose peak exceeds one is scaled down as a whole, every frame and mip by the one factor") {
	std::vector<float> src = sineFrame(2.0);
	const std::vector<float> quiet = sineFrame(0.5);
	src.insert(src.end(), quiet.begin(), quiet.end());
	const auto t = TableSet::build(src.data(), 2);
	REQUIRE(t != nullptr);
	CHECK(t->scaledDown());
	CHECK(t->scale() == doctest::Approx(0.5).epsilon(1e-6));
	for (int m = 0; m < 11; ++m) {
		const int len = TableSet::mipLength(m);
		double peakA = 0.0, peakB = 0.0;
		for (int n = 0; n < len; ++n) {
			peakA = std::max(peakA, std::fabs(static_cast<double>(t->row(0, m)[n])));
			peakB = std::max(peakB, std::fabs(static_cast<double>(t->row(1, m)[n])));
		}
		CHECK(std::fabs(peakA - 1.0) < 1e-4); // 2.0 x 0.5
		CHECK(std::fabs(peakB - 0.25) < 1e-4); // 0.5 x 0.5: the quiet frame keeps its ratio
	}
	const std::vector<float> ok = sineFrame(0.9);
	CHECK_FALSE(TableSet::build(ok.data(), 1)->scaledDown());
}

TEST_CASE("wavetable: an imported table is not peak-normalised: a source under full scale keeps its samples, whatever the built-ins do") {
	// THE BUILT-INS ARE ONE SCALE EACH, loudest sample at full scale; an import is the user's own level, scaled down only when it is over one.
	const std::vector<float> src = sineFrame(0.5);
	const auto t = TableSet::build(src.data(), 1);
	REQUIRE(t != nullptr);
	CHECK(t->scale() == 1.0f);
	double peak = 0.0, worst = 0.0;
	for (int n = 0; n < TableSet::mipLength(0); ++n) {
		peak = std::max(peak, std::fabs(static_cast<double>(t->row(0, 0)[n])));
	}
	CHECK(std::fabs(peak - 0.5) < 1e-4);
	const int step = TableSet::mipLength(0) / TableSet::kSourceLength;
	for (int n = 0; n < TableSet::kSourceLength; ++n) {
		worst = std::max(worst, std::fabs(static_cast<double>(t->row(0, 0)[n * step]) - static_cast<double>(src[static_cast<size_t>(n)])));
	}
	CHECK(worst < 1e-5);
}

TEST_CASE("wavetable: two builds carry different, rising serials") {
	const std::vector<float> src = noiseFrames(1, 3);
	const auto a = TableSet::build(src.data(), 1);
	const auto b = TableSet::build(src.data(), 1);
	CHECK(a->buildSerial() != 0);
	CHECK(b->buildSerial() > a->buildSerial());
}

TEST_CASE("table slot: a null table is exact silence") {
	fmx::Voice v = start(tableControls(nullptr));
	const std::vector<float> out = render(v, 960);
	bool allZero = true;
	for (float s : out) {
		allZero = allZero && s == 0.0f;
	}
	CHECK(allZero);
}

TEST_CASE("table slot: a one-frame table of a saw's harmonics is the Basic saw slot, alone, as a PM receiver and as a PM sender") {
	const std::vector<float> src = sawFrame(0.8);
	const auto t = TableSet::build(src.data(), 1);
	REQUIRE(t != nullptr);
	CHECK_FALSE(t->scaledDown());
	// The bound is the linear read's, stated: the table's mip for these notes is 2048 points holding up to 256 harmonics (8 points per top partial cycle) where the Basic ladder spends 32, so each
	// partial k droops by about (pi k / 2048)^2 / 3 and its image sits at 2048 - k. Summed over a saw's partials that is under 0.5 percent of the signal's RMS (0.8 / sqrt 3 = 0.46) as an RMS
	// difference (measured 0.5 to 1.1e-3 across 110, 220 and 440 Hz, receiver and sender alike); the largest single sample (the saw's jump, which the 4x shorter table spreads over one more point) is not bounded by it, and is only asserted loosely.
	const auto rmsDiff = [](const std::vector<float>& x, const std::vector<float>& y, int from) {
		double e = 0.0;
		for (size_t i = static_cast<size_t>(from); i < x.size(); ++i) {
			const double d = static_cast<double>(x[i]) - static_cast<double>(y[i]);
			e += d * d;
		}
		return std::sqrt(e / static_cast<double>(x.size() - static_cast<size_t>(from)));
	};
	constexpr double kRmsBound = 0.0023; // 0.5 percent of 0.46
	// The Basic reference: a saw at level 0.8 (the table's source is the saw at 0.8).
	fmx::Controls basic;
	basic.slot[0].shapes = { 0.0f, 0.0f, 1.0f, 0.0f };
	basic.slot[0].level = 0.8f;
	for (double hz : { 110.0, 220.0, 440.0 }) {
		fmx::Voice vb = start(basic, hz), vt = start(tableControls(t.get()), hz);
		const std::vector<float> xb = render(vb, kSamples), xt = render(vt, kSamples);
		INFO("alone at ", hz, " Hz: rms ", rmsDiff(xb, xt, 960), " max ", maxAbsDiff(xb, xt, 960));
		CHECK(rmsDiff(xb, xt, 960) < kRmsBound);
		CHECK(maxAbsDiff(xb, xt, 960) < 0.02);
	}

	// As a PM receiver: slot B (a sine, level 0) takes A's phase by 0.3 cycles.
	fmx::Controls fb = basic;
	fb.slot[1].level = 0.0f;
	fb.route[fmx::routeIndex(0, 1)].fm = 0.3f;
	fmx::Controls ft = tableControls(t.get());
	ft.slot[1].level = 0.0f;
	ft.route[fmx::routeIndex(0, 1)].fm = 0.3f;
	{
		fmx::Voice vb = start(fb), vt = start(ft);
		const std::vector<float> xb = render(vb, kSamples), xt = render(vt, kSamples);
		INFO("receiver: rms ", rmsDiff(xb, xt, 960), " max ", maxAbsDiff(xb, xt, 960));
		CHECK(vb.mipForTest(0) == vt.mipForTest(0)); // the same mip and the same index scale: the receiver does not know the table is not a Basic
		CHECK(vb.fmScaleForTest(0) == vt.fmScaleForTest(0));
		CHECK(rmsDiff(xb, xt, 960) < kRmsBound);
	}

	// As a PM sender: slot B is a saw that is not in the mix, slot A the sine it modulates. A sender's signal is its output before its level, so the table's 0.8 amplitude is made up in the
	// index (0.25 x 0.8 = 0.2) and the two slots then drive the same phase.
	fmx::Controls sb;
	sb.slot[0].level = 1.0f;
	sb.slot[1].shapes = { 0.0f, 0.0f, 1.0f, 0.0f };
	sb.slot[1].level = 0.0f;
	sb.route[fmx::routeIndex(0, 1)].fm = 0.2f;
	fmx::Controls st = sb;
	st.slot[1].kind = fmx::Kind::Table;
	st.slot[1].table = t.get();
	st.route[fmx::routeIndex(0, 1)].fm = 0.25f;
	{
		fmx::Voice vsb = start(sb), vst = start(st);
		const std::vector<float> xb = render(vsb, kSamples), xt = render(vst, kSamples);
		INFO("sender: rms ", rmsDiff(xb, xt, 960), " max ", maxAbsDiff(xb, xt, 960));
		CHECK(rmsDiff(xb, xt, 960) < kRmsBound * 2.0); // a sine (rms 0.71) carries the phase error, so the bound is twice
	}
}

TEST_CASE("table slot: the crossfade at Position 0, 0.25, 0.5 and 1 between two frames equals the frames' own renders mixed by the weights") {
	std::vector<float> src = sineFrame(0.5);
	const std::vector<float> f1 = noiseFrames(1, 21);
	src.insert(src.end(), f1.begin(), f1.end());
	const auto two = TableSet::build(src.data(), 2);
	const auto oneA = TableSet::build(src.data(), 1);
	const auto oneB = TableSet::build(src.data() + kN, 1);
	REQUIRE(two != nullptr);
	fmx::Voice va = start(tableControls(oneA.get())), vb = start(tableControls(oneB.get()));
	const std::vector<float> a = render(va, 2400), b = render(vb, 2400);
	for (float p : { 0.0f, 0.25f, 0.5f, 1.0f }) {
		fmx::Voice v = start(tableControls(two.get(), p));
		const std::vector<float> got = render(v, 2400);
		std::vector<float> want(got.size());
		for (size_t i = 0; i < want.size(); ++i) {
			want[i] = static_cast<float>((1.0 - static_cast<double>(p)) * static_cast<double>(a[i]) + static_cast<double>(p) * static_cast<double>(b[i]));
		}
		INFO("position ", p);
		CHECK(maxAbsDiff(got, want) < 1e-5);
	}
	// And with three frames Position 0.5 is exactly the middle frame (2 pairs: floor(p (F - 1)) = 1, weight 0).
	std::vector<float> three = src;
	const std::vector<float> f2 = noiseFrames(1, 33);
	three.insert(three.end(), f2.begin(), f2.end());
	const auto tt = TableSet::build(three.data(), 3);
	fmx::Voice vm = start(tableControls(tt.get(), 0.5f));
	CHECK(maxAbsDiff(render(vm, 2400), b) < 1e-6);
	CHECK(maxAbsDiff(a, b) > 0.05); // the two frames are not the same (the checks above are not vacuous)
}

TEST_CASE("table slot: with one frame Position changes nothing, bit for bit, even while it moves") {
	const std::vector<float> src = noiseFrames(1, 9);
	const auto t = TableSet::build(src.data(), 1);
	fmx::Voice v0 = start(tableControls(t.get(), 0.0f)), v1 = start(tableControls(t.get(), 0.37f)), v2 = start(tableControls(t.get(), 0.0f));
	std::vector<float> x0 = render(v0, 1024), x1 = render(v1, 1024), x2(2048);
	CHECK(std::memcmp(x0.data(), x1.data(), x0.size() * sizeof(float)) == 0);
	for (int at = 0; at < 2048; at += 32) {
		v2.setControls(tableControls(t.get(), at < 1024 ? 0.0f : 1.0f));
		v2.renderMono(x2.data() + at, 32);
	}
	fmx::Voice v3 = start(tableControls(t.get(), 0.0f));
	const std::vector<float> ref = render(v3, 2048);
	CHECK(std::memcmp(ref.data(), x2.data(), ref.size() * sizeof(float)) == 0);
}

TEST_CASE("table slot: Position ramps as a line, continuous across calls and identical for any cut") {
	const std::vector<float> src = noiseFrames(4, 17);
	const auto t = TableSet::build(src.data(), 4);
	std::vector<float> first;
	std::vector<float> firstTrace;
	for (int cut : { 4, 12, 20, 32 }) { // the voice takes at most 32 host samples a call, in fours
		fmx::Voice v = start(tableControls(t.get(), 0.0f));
		std::vector<float> trace;
		v.traceForTest(fmx::Probe::Position, 0, &trace);
		std::vector<float> out(3840);
		for (int at = 0; at < 3840; at += cut) {
			if (at == 1920) {
				v.setControls(tableControls(t.get(), 1.0f)); // the same instant for every cut (1920 is a multiple of all of them)
			}
			v.renderMono(out.data() + at, std::min(cut, 3840 - at));
		}
		// The ramp is the samples rendered since the last change (1920 of them, held at 1024): a line from 0 to 1 over 1024 host samples.
		REQUIRE(trace.size() == 3840);
		for (int i = 0; i < 1920; ++i) {
			CHECK(trace[static_cast<size_t>(i)] == 0.0f);
		}
		double worstLine = 0.0, worstStep = 0.0;
		for (int i = 0; i < 1024; ++i) {
			worstLine = std::max(worstLine, std::fabs(static_cast<double>(trace[static_cast<size_t>(1920 + i)]) - (i + 1.0) / 1024.0));
		}
		for (int i = 1; i < 3840; ++i) {
			worstStep = std::max(worstStep, std::fabs(static_cast<double>(trace[static_cast<size_t>(i)] - trace[static_cast<size_t>(i - 1)])));
		}
		CHECK(worstLine < 1e-6);
		CHECK(worstStep < 1.0 / 1024.0 + 1e-6); // no jump anywhere, the call boundaries included
		CHECK(trace.back() == 1.0f);
		if (cut == 4) {
			first = out;
			firstTrace = trace;
		}
		else {
			CHECK(std::memcmp(first.data(), out.data(), out.size() * sizeof(float)) == 0);
			CHECK(trace == firstTrace);
		}
	}
	// A note's first call takes its Position whole, with no ramp.
	fmx::Voice v = start(tableControls(t.get(), 0.7f));
	std::vector<float> trace;
	v.traceForTest(fmx::Probe::Position, 0, &trace);
	std::vector<float> out(64);
	v.renderMono(out.data(), 32);
	REQUIRE(trace.size() == 32);
	CHECK(trace.front() == doctest::Approx(0.7f).epsilon(1e-6));
	CHECK(trace.back() == doctest::Approx(0.7f).epsilon(1e-6));
}

// ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------
// THE SIXTEEN BUILT-IN TABLES.

namespace {

namespace wt = feathers::wavetable;

/// A frame's partials as the restatement holds them: sine and cosine amplitudes, index k = 1..1023.
struct Spec {
	std::vector<double> s = std::vector<double>(1024, 0.0);
	std::vector<double> c = std::vector<double>(1024, 0.0);
};

/// THE FOUR PINNED TABLES, RESTATED FROM THEIR DESCRIPTIONS (not from the generators): frame f of 64, t = f / 63.
Spec specShapes(int f) {
	// sine, triangle, saw, square, a linear morph of the four spectra: the triangle's odd partials fall as 8 / (pi k)^2 with alternating sign, the square's odd ones as 4 / (pi k).
	const double p = f / 63.0 * 3.0;
	const int a = std::min(static_cast<int>(p), 2);
	const double t = p - a;
	const auto shape = [](int which, int k) -> double {
		const bool odd = k % 2 == 1;
		switch (which) {
		case 0: return k == 1 ? 1.0 : 0.0;
		case 1: return odd ? ((k / 2) % 2 == 0 ? 1.0 : -1.0) * 8.0 / (kPi * kPi * k * k) : 0.0;
		case 2: return 2.0 / (kPi * k);
		default: return odd ? 4.0 / (kPi * k) : 0.0;
		}
	};
	Spec out;
	for (int k = 1; k <= 1023; ++k) {
		out.s[static_cast<size_t>(k)] = (1.0 - t) * shape(a, k) + t * shape(a + 1, k);
	}
	return out;
}
Spec specBuildUp(int f) {
	Spec out;
	for (int k = 1; k <= f + 1; ++k) {
		out.s[static_cast<size_t>(k)] = 1.0 / k;
	}
	return out;
}
Spec specPulse(int f) {
	// A pulse of width d (in cycles) from phase 0: cosine sin(2 pi k d) / (pi k), sine (1 - cos(2 pi k d)) / (pi k), the DC dropped; d runs 0.5 to 0.02.
	const double d = 0.5 + (0.02 - 0.5) * f / 63.0;
	Spec out;
	for (int k = 1; k <= 1023; ++k) {
		out.c[static_cast<size_t>(k)] = std::sin(2.0 * kPi * k * d) / (kPi * k);
		out.s[static_cast<size_t>(k)] = (1.0 - std::cos(2.0 * kPi * k * d)) / (kPi * k);
	}
	return out;
}
Spec specOddEven(int f) {
	// 1/k partials up to 256: the odd ones at weight min(1, 2 (1 - t)), the even ones at min(1, 2 t).
	const double t = f / 63.0;
	Spec out;
	for (int k = 1; k <= 256; ++k) {
		out.s[static_cast<size_t>(k)] = (k % 2 == 1 ? std::min(1.0, 2.0 * (1.0 - t)) : std::min(1.0, 2.0 * t)) / k;
	}
	return out;
}

struct Trig {
	std::vector<double> sn, cs;
	explicit Trig(int len) : sn(static_cast<size_t>(len)), cs(static_cast<size_t>(len)) {
		for (int i = 0; i < len; ++i) {
			sn[static_cast<size_t>(i)] = std::sin(2.0 * kPi * i / len);
			cs[static_cast<size_t>(i)] = std::cos(2.0 * kPi * i / len);
		}
	}
};

/// The cycle of `spec` at `len` points (its harmonics summed, by table lookup).
std::vector<double> cycle(const Spec& spec, int len, const Trig& tr) {
	std::vector<double> y(static_cast<size_t>(len), 0.0);
	for (int k = 1; k <= 1023; ++k) {
		const double a = spec.s[static_cast<size_t>(k)], b = spec.c[static_cast<size_t>(k)];
		if (a == 0.0 && b == 0.0) {
			continue;
		}
		int at = 0;
		for (int n = 0; n < len; ++n) {
			y[static_cast<size_t>(n)] += a * tr.sn[static_cast<size_t>(at)] + b * tr.cs[static_cast<size_t>(at)];
			at = (at + k) % len;
		}
	}
	return y;
}

void checkPinned(int table, Spec (*spec)(int), const char* name) {
	const Trig t2048(kN), t4096(4096);
	// THE WHOLE TABLE'S PEAK on the 2048-point cycles, from the restatement, and so the one scale: peak 0.9 at its largest sample.
	double peak = 0.0;
	for (int f = 0; f < 64; ++f) {
		for (double v : cycle(spec(f), kN, t2048)) {
			peak = std::max(peak, std::fabs(v));
		}
	}
	const double scale = static_cast<double>(wt::kBuiltinPeak) / peak;
	const auto set = wt::buildBuiltin(table);
	REQUIRE(set != nullptr);
	CHECK_FALSE(set->scaledDown());
	double worst = 0.0;
	for (int f : { 0, 1, 10, 21, 31, 32, 42, 55, 63 }) {
		const std::vector<double> want = cycle(spec(f), 4096, t4096); // mip 0 holds every partial the source does, at 4096 points
		const float* row = set->row(f, 0);
		for (int n = 0; n < 4096; ++n) {
			worst = std::max(worst, std::fabs(static_cast<double>(row[n]) - scale * want[static_cast<size_t>(n)]));
		}
	}
	INFO(name, ": worst ", worst);
	CHECK(worst < 3e-4);
}

} // namespace

TEST_CASE("built-in tables: sixteen, 64 frames each, band-limited to 1023 partials, DC-free, the whole table at one peak") {
	const Trig t4096(4096);
	for (int tb = 0; tb < wt::kBuiltinCount; ++tb) {
		INFO("table ", tb, " ", wt::kBuiltinNames[tb]);
		const std::vector<float> src = wt::builtinSource(tb);
		REQUIRE(src.size() == static_cast<size_t>(64) * kN);
		double peak = 0.0, minFrame = 1e9;
		for (int f = 0; f < 64; ++f) {
			double mean = 0.0, fp = 0.0;
			for (int n = 0; n < kN; ++n) {
				const double v = static_cast<double>(src[static_cast<size_t>(f) * kN + static_cast<size_t>(n)]);
				mean += v;
				fp = std::max(fp, std::fabs(v));
			}
			CHECK(std::fabs(mean / kN) < 2e-5); // no DC
			peak = std::max(peak, fp);
			minFrame = std::min(minFrame, fp);
		}
		CHECK(peak == doctest::Approx(wt::kBuiltinPeak).epsilon(1e-4)); // one peak for the table...
		if (tb == 1) {
			CHECK(minFrame < 0.6 * peak); // ...and not one per frame: the build-up's first frame (one sine) is far under its last
		}
		const auto set = wt::buildBuiltin(tb);
		REQUIRE(set != nullptr);
		CHECK(set->frames() == 64);
		// THE WHOLE TABLE IS AT THE PEAK OF ITS ROWS AS PLAYED: mip 0, every frame, no sample above 0.9 and the loudest at it (it was the source's peak that sat at 0.9, and the rows overshot it at a sharp edge).
		double rowPeak = 0.0;
		for (int f = 0; f < 64; ++f) {
			for (int n = 0; n < feathers::TableSet::mipLength(0); ++n) {
				rowPeak = std::max(rowPeak, static_cast<double>(std::fabs(set->row(f, 0)[n])));
			}
		}
		CHECK(rowPeak <= static_cast<double>(wt::kBuiltinPeak) + 1e-6);
		CHECK(rowPeak == doctest::Approx(wt::kBuiltinPeak).epsilon(1e-5));
		CHECK(rowPeak == doctest::Approx(1.0).epsilon(1e-5)); // full scale, stated here as a number: the loudest frame of the table peaks at 0 dBFS
		// NO HARMONIC ABOVE 1023: the source's Nyquist bin and the bins of the 4096-point row above 1024 are empty.
		for (int f : { 0, 31, 63 }) {
			const float* row = set->row(f, 0);
			for (int k : { 1024, 1025, 1100, 1500, 2047 }) {
				double re = 0.0, im = 0.0;
				for (int n = 0; n < 4096; ++n) {
					re += static_cast<double>(row[n]) * t4096.cs[static_cast<size_t>((static_cast<long long>(k) * n) % 4096)];
					im += static_cast<double>(row[n]) * t4096.sn[static_cast<size_t>((static_cast<long long>(k) * n) % 4096)];
				}
				CHECK(std::sqrt(re * re + im * im) / 4096.0 < 2e-5);
			}
		}
	}
}

TEST_CASE("built-in tables: two builds are equal, bit for bit") {
	for (int tb = 0; tb < wt::kBuiltinCount; ++tb) {
		const std::vector<float> a = wt::builtinSource(tb), b = wt::builtinSource(tb);
		CHECK(std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0);
	}
	const auto x = wt::buildBuiltin(7), y = wt::buildBuiltin(7);
	CHECK(x->buildSerial() != y->buildSerial()); // two builds, two serials...
	bool same = true;
	for (int f = 0; f < 64; ++f) {
		for (int m = 0; m < 11; ++m) {
			same = same && std::memcmp(x->row(f, m), y->row(f, m), sizeof(float) * static_cast<size_t>(feathers::TableSet::mipLength(m))) == 0;
		}
	}
	CHECK(same); // ...and the same rows
}

TEST_CASE("built-in tables: Shapes, Harmonic Build-up, Pulse Width and Odd-Even hold the spectra their descriptions give, scaled as a whole") {
	checkPinned(0, specShapes, "Shapes");
	checkPinned(1, specBuildUp, "Harmonic Build-up");
	checkPinned(4, specPulse, "Pulse Width");
	checkPinned(3, specOddEven, "Odd-Even");
}

TEST_CASE("built-in tables: the registry builds the sixteen once and hands out the same immutable sets") {
	wt::ensureBuiltins();
	for (int tb = 0; tb < wt::kBuiltinCount; ++tb) {
		const feathers::TableSet* a = wt::builtinSet(tb);
		REQUIRE(a != nullptr);
		CHECK(a == wt::builtinSet(tb));
		CHECK(a->frames() == 64);
	}
	CHECK(wt::builtinSet(-1) == nullptr);
	CHECK(wt::builtinSet(wt::kBuiltinCount) == nullptr);
	CHECK(wt::builtinSet(0)->buildSerial() != wt::builtinSet(1)->buildSerial());
}

namespace {
double harmonicPower(const wt::Harmonics& h, int lo, int hi) {
	double p = 0.0;
	for (int k = lo; k <= hi; ++k) {
		p += 0.5 * (h.sine[static_cast<size_t>(k)] * h.sine[static_cast<size_t>(k)] + h.cosine[static_cast<size_t>(k)] * h.cosine[static_cast<size_t>(k)]);
	}
	return p;
}
double rmsOf(const std::vector<float>& x, size_t from) {
	double e = 0.0;
	for (size_t i = from; i < x.size(); ++i) {
		e += static_cast<double>(x[i]) * static_cast<double>(x[i]);
	}
	return std::sqrt(e / static_cast<double>(x.size() - from));
}
} // namespace

TEST_CASE("built-in tables: Spectral Tilt has the same power in every frame, and its flat end is a chirp, not an impulse") {
	wt::Harmonics h;
	for (int f = 0; f < wt::kBuiltinFrames; ++f) {
		wt::builtinHarmonics(2, f, h);
		CHECK(harmonicPower(h, 1, wt::kBuiltinMaxHarmonic) == doctest::Approx(1.0).epsilon(1e-9)); // unit power by construction, stated here as a number
		CHECK(harmonicPower(h, 257, wt::kBuiltinMaxHarmonic) == 0.0);                               // 256 partials
	}
	// The slope: frame 0 (slope 3) holds its energy in the first partials, the last (slope 0) is flat over all 256.
	wt::builtinHarmonics(2, 0, h);
	CHECK(harmonicPower(h, 1, 1) > 0.98); // 1 / (1 + 2^-6 + 3^-6 ...) = 0.983
	wt::builtinHarmonics(2, 63, h);
	CHECK(harmonicPower(h, 1, 128) == doctest::Approx(0.5).epsilon(1e-3));
	// The rows as the voice reads them: equal RMS in every frame within 0.05 dB, and no frame peaks above 10.5 dB over its RMS (the old flat end was 24 dB over, and the other frames 40 dB under it).
	const auto set = wt::buildBuiltin(2);
	REQUIRE(set != nullptr);
	const int len = feathers::TableSet::mipLength(0);
	double lo = 1e9, hi = 0.0, worstCrest = 0.0;
	for (int f = 0; f < 64; ++f) {
		double pk = 0.0, e = 0.0;
		for (int n = 0; n < len; ++n) {
			const double v = static_cast<double>(set->row(f, 0)[n]);
			pk = std::max(pk, std::fabs(v));
			e += v * v;
		}
		const double rms = std::sqrt(e / len);
		lo = std::min(lo, rms);
		hi = std::max(hi, rms);
		worstCrest = std::max(worstCrest, 20.0 * std::log10(pk / rms));
	}
	INFO("rms spread dB ", 20.0 * std::log10(hi / lo), ", worst crest dB ", worstCrest);
	CHECK(20.0 * std::log10(hi / lo) < 0.05);
	CHECK(worstCrest < 10.5);
	CHECK(worstCrest > 9.0); // not vacuous: the mid frames are the peaky ones, as measured
}

TEST_CASE("built-in tables: Sub to Air crosses from a sub to an air band of partials 12 to 90 at equal power, and the air is there at every pitch") {
	wt::Harmonics h;
	for (int f = 0; f < wt::kBuiltinFrames; ++f) {
		const double t = f / 63.0;
		wt::builtinHarmonics(15, f, h);
		INFO("frame ", f);
		const double c = std::cos(0.5 * 3.14159265358979323846 * t), s = std::sin(0.5 * 3.14159265358979323846 * t);
		CHECK(harmonicPower(h, 1, 3) == doctest::Approx(c * c).epsilon(1e-9));    // the sub's share is cos^2 of Position...
		CHECK(harmonicPower(h, 12, 90) == doctest::Approx(s * s).epsilon(1e-9));  // ...the air's sin^2
		CHECK(harmonicPower(h, 4, 11) == 0.0);                                    // a hollow between them
		CHECK(harmonicPower(h, 91, wt::kBuiltinMaxHarmonic) == 0.0);              // nothing above partial 90
		for (int k = 1; k <= 3; ++k) {
			CHECK(h.cosine[static_cast<size_t>(k)] == 0.0); // the sub is sine-phase
		}
	}
	// THE OLD DEFECT: the last frame was silent above about 190 Hz. Played through the kernel at its last Position, at 110, 220 and 880 Hz, it is at an RMS above 0.1 (measured 0.119 at 880 Hz, where the band keeps partials 12 to 27, and 0.27 at the lower pitches); the first frame too.
	wt::ensureBuiltins();
	const auto set = wt::builtinSet(15);
	REQUIRE(set != nullptr);
	for (const double hz : { 110.0, 220.0, 880.0 }) {
		for (const float pos : { 0.0f, 1.0f }) {
			fmx::Voice v = start(tableControls(set, pos), hz);
			const std::vector<float> out = render(v, 9600);
			INFO(hz, " Hz at Position ", pos);
			CHECK(rmsOf(out, 4800) > 0.1);
		}
	}
}

#if FEATHERS_PINNED_PLATFORM
TEST_CASE("built-in tables: the sixteen tables' bits are pinned on the platform that pins bits") {
	// FNV-1a over the bit patterns of every source frame (the generators' output) and of mips 0 and 5 of every frame (the builder's): a change to either moves it.
	// ALL SIXTEEN MOVED when the whole-table scale went from 0.9 to full scale (the rows' peak is 1.0, the sources' too). The values beside them (the peak, and the restated rows) are in the cases above.
	// (Earlier: SIX OF THE SIXTEEN PINS MOVED when the whole-table scale began to use the peak of the rows as played (mip 0) and not the peak of the source frames: the old pins held tables a hair off 0.9 (Sub to Air as much
	// as 8% over). The ten whose rows already peaked at 0.9 to the bit are unchanged.
	constexpr uint64_t kPin[16] = { 15745711644866198843ull, 441269585420096985ull, 11848606041666384445ull, 5768945943028323961ull, 7696619752530205242ull, 16747188384430750559ull, 8906936696456121994ull, 13176385799081260973ull,
	                              15005625555619628726ull, 12098230432783150183ull, 11099093182478995773ull, 283357374191555375ull, 7274913308502039094ull, 3038879168070541876ull, 2937648191917432081ull, 10826605336371279168ull };
	for (int tb = 0; tb < wt::kBuiltinCount; ++tb) {
		uint64_t h = 1469598103934665603ull;
		const auto mix = [&h](float v) {
			uint32_t b;
			std::memcpy(&b, &v, 4);
			for (int i = 0; i < 4; ++i) {
				h = (h ^ ((b >> (8 * i)) & 0xFFu)) * 1099511628211ull;
			}
		};
		const std::vector<float> src = wt::builtinSource(tb);
		for (float v : src) {
			mix(v);
		}
		const auto set = wt::buildBuiltin(tb);
		for (int f = 0; f < 64; ++f) {
			for (int m : { 0, 5 }) {
				for (int n = 0; n < feathers::TableSet::mipLength(m); ++n) {
					mix(set->row(f, m)[n]);
				}
			}
		}
		INFO("table ", tb, " hash ", h);
		CHECK(h == kPin[tb]);
	}
}
#endif
