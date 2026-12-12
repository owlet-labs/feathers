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

#include "dsp/wavetable_builtin.h"

#include "pffft/pffft.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <numbers>

namespace feathers::wavetable {

namespace {

constexpr double kPi = std::numbers::pi;
constexpr int kMaxK = kBuiltinMaxHarmonic;
constexpr int kOver = 8; // the time-domain tables are computed at this many times the source rate
constexpr int kSrc = TableSet::kSourceLength;

/// Frame position 0..1 across the table.
double along(int frame) { return static_cast<double>(frame) / static_cast<double>(kBuiltinFrames - 1); }

double mixd(double a, double b, double t) { return a + (b - a) * t; }

//--------------------------------------------------------------------------------------------------//
// THE SHAPES' SPECTRA (the Basic ladder's own series).

double sawAmp(int k) { return 2.0 / (kPi * k); }
double squareAmp(int k) { return (k % 2 == 1) ? 4.0 / (kPi * k) : 0.0; }
double triangleAmp(int k) { return (k % 2 == 1) ? (((k - 1) / 2) % 2 == 0 ? 1.0 : -1.0) * 8.0 / (kPi * kPi * k * k) : 0.0; }

/// A time-domain cycle of `len` points taken to harmonics 1..kMaxK (the partials the oversampled cycle holds, no more).
template <class Wave>
void harmonicsOfWave(Wave&& wave, Harmonics& out) {
	constexpr int len = kSrc * kOver;
	struct Fft {
		PFFFT_Setup* setup = pffft_new_setup(len, PFFFT_REAL);
		float* a = static_cast<float*>(pffft_aligned_malloc(sizeof(float) * len));
		float* b = static_cast<float*>(pffft_aligned_malloc(sizeof(float) * len));
		~Fft() {
			pffft_aligned_free(a);
			pffft_aligned_free(b);
			pffft_destroy_setup(setup);
		}
	};
	// One setup and two buffers per call is cheap beside the transform; the work is single threaded and on the message thread.
	Fft f;
	for (int n = 0; n < len; ++n) {
		f.a[n] = static_cast<float>(wave(static_cast<double>(n) / len));
	}
	pffft_transform_ordered(f.setup, f.a, f.b, nullptr, PFFFT_FORWARD);
	for (int k = 1; k <= kMaxK; ++k) {
		out.cosine[static_cast<size_t>(k)] = 2.0 * static_cast<double>(f.b[2 * k]) / len;
		out.sine[static_cast<size_t>(k)] = -2.0 * static_cast<double>(f.b[2 * k + 1]) / len;
	}
}

double triangleWave01(double u) { // a cycle of a triangle from -1 to 1, period 1
	const double f = u - std::floor(u);
	return f < 0.5 ? 4.0 * f - 1.0 : 3.0 - 4.0 * f;
}

/// The reflecting folder: wraps any value into -1..1 by reflection at the walls.
double fold(double v) {
	return triangleWave01(0.25 * v + 0.25) ; // v = 0 -> 0, v = 1 -> 1, v = 2 -> 0 ... a reflection at +-1
}

//--------------------------------------------------------------------------------------------------//
// THE SIXTEEN. Each writes frame `frame`'s harmonics (the arrays start zero).

void shapes(int frame, Harmonics& h) {
	// sine -> triangle -> saw -> square, a linear morph of the spectra between neighbours.
	const double p = along(frame) * 3.0;
	const int a = std::min(static_cast<int>(p), 2);
	const double t = p - a;
	const auto amp = [](int shape, int k) {
		switch (shape) {
		case 0: return k == 1 ? 1.0 : 0.0;
		case 1: return triangleAmp(k);
		case 2: return sawAmp(k);
		default: return squareAmp(k);
		}
	};
	for (int k = 1; k <= kMaxK; ++k) {
		h.sine[static_cast<size_t>(k)] = mixd(amp(a, k), amp(a + 1, k), t);
	}
}

void harmonicBuildUp(int frame, Harmonics& h) {
	for (int k = 1; k <= frame + 1; ++k) { // 1 to 64 partials, 1/k
		h.sine[static_cast<size_t>(k)] = 1.0 / k;
	}
}

void spectralTilt(int frame, Harmonics& h) {
	// A saw whose k-th partial falls as k^-slope, the slope running from 3 (dark) to 0 (a flat, bright buzz) across the table, 256 partials, EVERY FRAME AT THE SAME POWER: the amplitudes are divided by the
	// frame's own RMS, so the sweep is a change of colour at one energy and not a change of level (the old flat end was an impulse and every other frame a few hundredths of it). Partial k is delayed by the
	// share of the frame's energy in partials 1..k (its phase is 2 pi times the running sum of those shares), so a flat spectrum is a chirp that spreads the energy evenly over the cycle, and a steep one, whose
	// energy sits in the first partials, stays a plain sine-phase saw.
	constexpr int kPartials = 256;
	const double slope = mixd(3.0, 0.0, along(frame));
	double power = 0.0;
	for (int k = 1; k <= kPartials; ++k) {
		const double a = std::pow(static_cast<double>(k), -slope);
		power += a * a;
	}
	const double gain = 1.0 / std::sqrt(power * 0.5); // unit RMS: a sine of amplitude a has power a^2 / 2
	double cumulative = 0.0, phase = 0.0;
	for (int k = 1; k <= kPartials; ++k) {
		const double a = std::pow(static_cast<double>(k), -slope);
		cumulative += a * a;
		phase += 2.0 * kPi * (cumulative / power);
		h.sine[static_cast<size_t>(k)] = a * gain * std::cos(phase); // a sin(2 pi k t + phase), as sine and cosine parts
		h.cosine[static_cast<size_t>(k)] = a * gain * std::sin(phase);
	}
}

void oddEven(int frame, Harmonics& h) {
	const double t = along(frame);
	const double wOdd = std::min(1.0, 2.0 * (1.0 - t));
	const double wEven = std::min(1.0, 2.0 * t);
	for (int k = 1; k <= 256; ++k) {
		h.sine[static_cast<size_t>(k)] = (k % 2 == 1 ? wOdd : wEven) / k;
	}
}

void pulseWidth(int frame, Harmonics& h) {
	const double d = mixd(0.5, 0.02, along(frame));
	for (int k = 1; k <= kMaxK; ++k) {
		const double x = 2.0 * kPi * k * d;
		h.cosine[static_cast<size_t>(k)] = std::sin(x) / (kPi * k);
		h.sine[static_cast<size_t>(k)] = (1.0 - std::cos(x)) / (kPi * k);
	}
}

void syncSweep(int frame, Harmonics& h) {
	const double r = mixd(1.0, 8.0, along(frame));
	harmonicsOfWave([&](double u) { const double x = r * u; return 2.0 * (x - std::floor(x)) - 1.0; }, h);
}

void fmIndex(int frame, Harmonics& h) {
	const double index = mixd(0.0, 8.0, along(frame));
	harmonicsOfWave([&](double u) { return std::sin(2.0 * kPi * u + index * std::sin(2.0 * kPi * u)); }, h);
}

void fmRatio(int frame, Harmonics& h) {
	static constexpr int kRatios[6] = { 1, 2, 3, 4, 5, 7 };
	const int which = std::min(5, frame * 6 / kBuiltinFrames);
	const double ratio = kRatios[which];
	harmonicsOfWave([&](double u) { return std::sin(2.0 * kPi * u + 3.0 * std::sin(2.0 * kPi * ratio * u)); }, h);
}

void formantSweep(int frame, Harmonics& h) {
	// One peak whose centre runs from partial 2 to 40 (geometrically), over a soft saw.
	const double centre = 2.0 * std::pow(20.0, along(frame));
	for (int k = 1; k <= 512; ++k) {
		const double l = std::log(k / centre) / 0.3;
		h.sine[static_cast<size_t>(k)] = 0.12 / k + std::exp(-l * l);
	}
}

void vowels(int frame, Harmonics& h) {
	// Two peaks (the first two formants over a 110 Hz voice, in partials) through a e i o u, a morph between neighbours.
	static constexpr double kF[5][2] = { { 6.6, 9.9 }, { 4.8, 16.7 }, { 2.5, 20.8 }, { 5.2, 7.6 }, { 2.7, 7.9 } };
	const double p = along(frame) * 4.0;
	const int a = std::min(static_cast<int>(p), 3);
	const double t = p - a;
	const double f1 = mixd(kF[a][0], kF[a + 1][0], t), f2 = mixd(kF[a][1], kF[a + 1][1], t);
	for (int k = 1; k <= 256; ++k) {
		const double l1 = (k - f1) / (0.25 * f1 + 0.5), l2 = (k - f2) / (0.2 * f2 + 0.5);
		h.sine[static_cast<size_t>(k)] = 0.05 / k + std::exp(-l1 * l1) + 0.6 * std::exp(-l2 * l2);
	}
}

void comb(int frame, Harmonics& h) {
	// A saw with notches every `m` partials, m widening from 2 to 32.
	const double m = mixd(2.0, 32.0, along(frame));
	for (int k = 1; k <= 512; ++k) {
		const double s = std::sin(kPi * k / m);
		h.sine[static_cast<size_t>(k)] = s * s / k;
	}
}

void foldTable(int frame, Harmonics& h) {
	const double drive = mixd(1.0, 8.0, along(frame));
	harmonicsOfWave([&](double u) { return fold(drive * std::sin(2.0 * kPi * u)); }, h);
}

void clipTable(int frame, Harmonics& h) {
	const double drive = mixd(1.0, 24.0, along(frame));
	harmonicsOfWave([&](double u) { return std::clamp(drive * std::sin(2.0 * kPi * u), -1.0, 1.0); }, h);
}

void partialPairs(int frame, Harmonics& h) {
	// Octaves (1, 2), then fifths (2, 3), then thirds (4, 5): the second partial of each pair rising in over its third of the table.
	static constexpr int kPair[3][2] = { { 1, 2 }, { 2, 3 }, { 4, 5 } };
	const int g = std::min(2, frame * 3 / kBuiltinFrames);
	const int first = g * kBuiltinFrames / 3;
	const int next = (g + 1) * kBuiltinFrames / 3;
	const double t = static_cast<double>(frame - first) / static_cast<double>(next - first);
	h.sine[static_cast<size_t>(kPair[g][0])] = 1.0;
	h.sine[static_cast<size_t>(kPair[g][1])] = t;
}

void randomSpectra(int frame, Harmonics& h) {
	// Nine key spectra from a fixed LCG, eight frames apart, blended linearly between neighbours.
	constexpr int kKeys = 9, kPartials = 64;
	static const std::array<std::array<double, kPartials + 1>, kKeys> keys = [] {
		std::array<std::array<double, kPartials + 1>, kKeys> a {};
		uint32_t s = 0x1234ABCDu;
		for (auto& key : a) {
			for (int k = 1; k <= kPartials; ++k) {
				s = s * 1664525u + 1013904223u;
				key[static_cast<size_t>(k)] = (static_cast<double>(s >> 8) / 16777216.0) / std::sqrt(static_cast<double>(k));
			}
		}
		return a;
	}();
	const double p = along(frame) * (kKeys - 1);
	const int a = std::min(static_cast<int>(p), kKeys - 2);
	const double t = p - a;
	for (int k = 1; k <= kPartials; ++k) {
		h.sine[static_cast<size_t>(k)] = mixd(keys[static_cast<size_t>(a)][static_cast<size_t>(k)], keys[static_cast<size_t>(a + 1)][static_cast<size_t>(k)], t);
	}
}

void subToAir(int frame, Harmonics& h) {
	// An EQUAL-POWER CROSSFADE from a sub to air: cos(pi t / 2) of a sub (partials 1 to 3, 1 : 1/4 : 1/6) and sin(pi t / 2) of an air band (partials 12 to 90, flat, each at a fixed pseudo-random phase), each
	// at unit power, so every frame has the same power and the two band powers follow cos^2 and sin^2 of Position. The band is counted in partials of the NOTE, so it is under Nyquist for a note up to about
	// 240 Hz and survives, band-limited, above it (the old band, partials 128 to 512, was gone above about 190 Hz). The phases are one linear congruential sequence (x = 1664525 x + 1013904223 mod 2^32,
	// from 12345, one step per partial from 12 up, the phase 2 pi (x >> 8) / 2^24): the same on every platform and every build.
	const double t = along(frame);
	const double toSub = std::cos(0.5 * kPi * t), toAir = std::sin(0.5 * kPi * t);
	constexpr double kSub[4] = { 0.0, 1.0, 0.25, 1.0 / 6.0 };
	double subPower = 0.0;
	for (int k = 1; k <= 3; ++k) {
		subPower += kSub[k] * kSub[k] * 0.5;
	}
	const double subGain = toSub / std::sqrt(subPower);
	for (int k = 1; k <= 3; ++k) {
		h.sine[static_cast<size_t>(k)] = subGain * kSub[k];
	}
	constexpr int kAirLow = 12, kAirHigh = 90;
	const double airGain = toAir / std::sqrt((kAirHigh - kAirLow + 1) * 0.5);
	uint32_t x = 12345u;
	for (int k = kAirLow; k <= kAirHigh; ++k) {
		x = x * 1664525u + 1013904223u;
		const double phase = 2.0 * kPi * static_cast<double>(x >> 8) / 16777216.0;
		h.sine[static_cast<size_t>(k)] = airGain * std::cos(phase);
		h.cosine[static_cast<size_t>(k)] = airGain * std::sin(phase);
	}
}

using Gen = void (*)(int, Harmonics&);
constexpr Gen kGens[kBuiltinCount] = {
	shapes, harmonicBuildUp, spectralTilt, oddEven, pulseWidth, syncSweep, fmIndex, fmRatio, formantSweep, vowels, comb, foldTable, clipTable, partialPairs, randomSpectra, subToAir,
};

/// One frame's harmonics as 2048 time-domain floats (the inverse transform).
void frameOf(const Harmonics& h, float scale, float* out) {
	PFFFT_Setup* setup = pffft_new_setup(kSrc, PFFFT_REAL);
	float* a = static_cast<float*>(pffft_aligned_malloc(sizeof(float) * kSrc));
	float* b = static_cast<float*>(pffft_aligned_malloc(sizeof(float) * kSrc));
	std::fill_n(a, kSrc, 0.0f);
	for (int k = 1; k <= kMaxK; ++k) {
		a[2 * k] = static_cast<float>(0.5 * h.cosine[static_cast<size_t>(k)]);
		a[2 * k + 1] = static_cast<float>(-0.5 * h.sine[static_cast<size_t>(k)]);
	}
	pffft_transform_ordered(setup, a, b, nullptr, PFFFT_BACKWARD);
	for (int n = 0; n < kSrc; ++n) {
		out[n] = b[n] * scale;
	}
	pffft_aligned_free(a);
	pffft_aligned_free(b);
	pffft_destroy_setup(setup);
}

// THE REGISTRY IS CONSTANT-INITIALISED (`constinit`): nothing runs before main and nothing is built lazily where the audio thread could reach it. It holds plain pointers and one atomic flag, which every compiler
// accepts as a constant initialiser; the owners of the sets are heap objects made once by `ensureBuiltins` on the message thread and never freed ("never replaced, never freed" is what lets a voice hold a raw pointer).
struct Registry {
	std::array<const std::shared_ptr<const TableSet>*, kBuiltinCount> owned {};
	std::atomic<bool> built { false };
};
constinit Registry gRegistry;
Registry& registry() { return gRegistry; }

} // namespace

void builtinHarmonics(int table, int frame, Harmonics& out) {
	out = Harmonics {};
	kGens[std::clamp(table, 0, kBuiltinCount - 1)](std::clamp(frame, 0, kBuiltinFrames - 1), out);
}

std::vector<float> builtinSource(int table) {
	std::vector<float> src(static_cast<size_t>(kBuiltinFrames) * kSrc);
	Harmonics h;
	for (int f = 0; f < kBuiltinFrames; ++f) {
		builtinHarmonics(table, f, h);
		frameOf(h, 1.0f, src.data() + static_cast<size_t>(f) * kSrc);
	}
	float peak = 0.0f;
	for (float v : src) {
		peak = std::max(peak, std::fabs(v));
	}
	const float scale = peak > 0.0f ? kBuiltinPeak / peak : 1.0f;
	for (float& v : src) {
		v *= scale;
	}
	return src;
}

std::shared_ptr<const TableSet> buildBuiltin(int table) {
	const std::vector<float> src = builtinSource(table);
	return TableSet::build(src.data(), kBuiltinFrames, kBuiltinPeak); // scaled to the peak of its rows as played
}

namespace {
std::atomic<void (*)(bool)> gBuildObserver { nullptr };
}

void setBuildObserverForTest(void (*fn)(bool builtNow)) noexcept { gBuildObserver.store(fn, std::memory_order_release); }

void ensureBuiltins() {
	static std::once_flag once;
	bool builtNow = false;
	std::call_once(once, [&] {
		Registry& r = registry();
		for (int i = 0; i < kBuiltinCount; ++i) {
			r.owned[static_cast<size_t>(i)] = new std::shared_ptr<const TableSet>(buildBuiltin(i)); // immortal: reachable through the registry for the life of the process
		}
		r.built.store(true, std::memory_order_release);
		builtNow = true;
	});
	if (void (*observer)(bool) = gBuildObserver.load(std::memory_order_acquire); observer != nullptr) {
		observer(builtNow);
	}
}

const TableSet* builtinSet(int table) noexcept {
	Registry& r = registry();
	if (!r.built.load(std::memory_order_acquire) || table < 0 || table >= kBuiltinCount) {
		return nullptr;
	}
	return r.owned[static_cast<size_t>(table)]->get();
}

} // namespace feathers::wavetable
