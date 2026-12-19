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

#include "fx/sampler/sample_reader.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>

namespace feathers::fx::sampler {

namespace {

double besselI0(double x) noexcept {
	double sum = 1.0;
	double term = 1.0;
	const double q = x * x / 4.0;
	for (int k = 1; k < 64; ++k) {
		term *= q / (static_cast<double>(k) * static_cast<double>(k));
		sum += term;
		if (term < sum * 1e-17) {
			break;
		}
	}
	return sum;
}

/// KAISER AT beta 5.65: about 60 dB down in the stopband. Its transition over `kTaps` taps, in cycles per sample
/// ((A - 8) / (2.285 * 2 pi * N)): the passband ends this far below the stopband's edge.
constexpr double kBeta = 5.65;
constexpr double kTransition = (60.0 - 8.0) / (2.285 * 2.0 * std::numbers::pi * SincBank::kTaps);

double bandStep(int band) noexcept {
	return band <= 0 ? 1.0 : std::exp2(static_cast<double>(band) / static_cast<double>(SincBank::kBands));
}

} // namespace

int SincBank::bandFor(double stepInOctave) noexcept {
	if (!(stepInOctave > 1.0)) {
		return 0;
	}
	const double b = std::ceil(static_cast<double>(kBands) * std::log2(stepInOctave) - 1e-9);
	return std::clamp(static_cast<int>(b), 0, kBands);
}

double SincBank::tapAt(int band, double t) noexcept {
	const double u = t / static_cast<double>(kHalf);
	if (!(std::abs(u) < 1.0)) {
		return 0.0;
	}
	// THE STOPBAND STARTS AT THE OUTPUT'S NYQUIST, read in this level's samples: 0.5 / step.
	const double fc = 0.5 / bandStep(band) - 0.5 * kTransition;
	const double x = 2.0 * fc * t;
	const double sinc = x == 0.0 ? 1.0 : std::sin(std::numbers::pi * x) / (std::numbers::pi * x);
	const double w = besselI0(kBeta * std::sqrt(std::max(0.0, 1.0 - u * u))) / besselI0(kBeta);
	return 2.0 * fc * sinc * w;
}

SincBank::SincBank() {
	for (int b = 0; b <= kBands; ++b) {
		auto& rows = coeff_[static_cast<size_t>(b)];
		for (int row = 0; row <= kPhases; ++row) {
			const double f = static_cast<double>(row) / static_cast<double>(kPhases);
			double sum = 0.0;
			std::array<double, kTaps> taps {};
			for (int j = 0; j < kTaps; ++j) {
				// Tap j weights the sample at floor(p) - kHalf + 1 + j, so t = j - kHalf + 1 - frac.
				taps[static_cast<size_t>(j)] = tapAt(b, static_cast<double>(j - kHalf + 1) - f);
				sum += taps[static_cast<size_t>(j)];
			}
			// UNITY AT DC IN EVERY ROW, so a held level does not ripple as the fraction moves.
			for (int j = 0; j < kTaps; ++j) {
				rows[static_cast<size_t>(row)][static_cast<size_t>(j)] = static_cast<float>(taps[static_cast<size_t>(j)] / sum);
			}
		}
		auto& d = delta_[static_cast<size_t>(b)];
		for (int row = 0; row < kPhases; ++row) {
			for (int j = 0; j < kTaps; ++j) {
				d[static_cast<size_t>(row)][static_cast<size_t>(j)]
				    = rows[static_cast<size_t>(row) + 1][static_cast<size_t>(j)] - rows[static_cast<size_t>(row)][static_cast<size_t>(j)];
			}
		}
		d[static_cast<size_t>(kPhases)] = {};
	}
}

void SincBank::kernel(int band, float frac, float* out) const noexcept {
	const auto b = static_cast<size_t>(std::clamp(band, 0, kBands));
	const float position = frac * static_cast<float>(kPhases);
	int row = static_cast<int>(position);
	row = std::clamp(row, 0, kPhases - 1);
	const float w = position - static_cast<float>(row);
	const Row& c = coeff_[b][static_cast<size_t>(row)];
	const Row& d = delta_[b][static_cast<size_t>(row)];
	for (int j = 0; j < kTaps; ++j) {
		out[j] = c[static_cast<size_t>(j)] + w * d[static_cast<size_t>(j)];
	}
}

const SincBank& sincBank() {
	static const SincBank bank;
	return bank;
}

void warmSincBank() { (void)sincBank(); }

void ReadHead::prepare(double hostRate) noexcept { hostRate_ = std::max(hostRate, 1.0); }

void ReadHead::begin(const Region& region, bool reverse) noexcept {
	pos_ = reverse ? region.end : region.start;
	playing_ = region.end > region.start;
	stopped_ = false;
	fade_ = 1.0f;
	wraps_ = 0;
	lastLeft_ = 0.0f;
	lastRight_ = 0.0f;
}

void ReadHead::stop() noexcept { playing_ = false; }

float readPoint(const SampleBuffers& data, int channel, double frame, double step) noexcept {
	if (data.levels.empty() || data.frames == 0 || !(frame >= 0.0) || frame >= static_cast<double>(data.frames)) {
		return 0.0f;
	}
	// THE LEVEL AND THE BAND, as `render` takes them: k = floor(log2 r) within the levels there are, and the step left inside it.
	double rEff = std::abs(step);
	int k = 0;
	const int maxLevel = static_cast<int>(data.levels.size()) - 1;
	while (rEff >= 2.0 && k < maxLevel) {
		rEff *= 0.5;
		++k;
	}
	const int band = SincBank::bandFor(rEff);
	const SampleLevel& lv = data.levels[static_cast<size_t>(k)];
	const bool second = channel == 1 && data.channels == 2 && !lv.ch[1].empty();
	const float* c = second ? lv.ch[1].data() : lv.ch[0].data();
	const auto size = static_cast<long long>(lv.ch[0].size());
	const double p = frame / static_cast<double>(1LL << k);
	const double base = std::floor(p);
	const long long first = static_cast<long long>(kPad) + static_cast<long long>(base) - SincBank::kHalf + 1;
	if (first < 0 || first + SincBank::kTaps > size) {
		return 0.0f;
	}
	std::array<float, SincBank::kTaps> taps {};
	sincBank().kernel(band, static_cast<float>(p - base), taps.data());
	const float* a = c + first;
	float s = 0.0f;
	for (int j = 0; j < SincBank::kTaps; ++j) {
		s += taps[static_cast<size_t>(j)] * a[j];
	}
	return s;
}

void ReadHead::render(const SampleBuffers& data, const Region& regionIn, double step, float gain, float* left, float* right, int n) noexcept {
	if (!playing_ || data.levels.empty() || data.frames == 0 || n <= 0) {
		return;
	}
	const auto frames = static_cast<double>(data.frames);
	Region region = regionIn;
	region.start = std::clamp(region.start, 0.0, frames);
	region.end = std::clamp(region.end, region.start, frames);
	region.loopStart = std::clamp(region.loopStart, region.start, region.end);
	region.loopEnd = std::clamp(region.loopEnd, region.loopStart, region.end);
	const bool loop = region.loop && region.loopEnd - region.loopStart >= 1.0;
	const double loopLen = region.loopEnd - region.loopStart;

	const double r = std::abs(step);
	const bool wantStop = !(r >= kStoppedStep);
	// THE LEVEL AND THE BAND, once a call: k = floor(log2 r) within the levels there are, and the step left inside it.
	int k = 0;
	double rEff = r;
	const int maxLevel = static_cast<int>(data.levels.size()) - 1;
	while (rEff >= 2.0 && k < maxLevel) {
		rEff *= 0.5;
		++k;
	}
	level_ = k;
	band_ = SincBank::bandFor(rEff);
	const SincBank& bank = sincBank();
	const SampleLevel& lv = data.levels[static_cast<size_t>(k)];
	const bool stereo = data.channels == 2 && !lv.ch[1].empty();
	const float* c0 = lv.ch[0].data();
	const float* c1 = stereo ? lv.ch[1].data() : c0;
	const auto size = static_cast<long long>(lv.ch[0].size());
	const double scale = 1.0 / static_cast<double>(1LL << k);
	const auto fadeStep = static_cast<float>(1.0 / std::max(1.0, kFadeSeconds * hostRate_));
	const double edgeLen = std::max(1.0, kFadeSeconds * hostRate_ * r);
	const bool forward = step > 0.0;
	std::array<float, SincBank::kTaps> taps {};

	stopped_ = wantStop;
	for (int i = 0; i < n; ++i) {
		fade_ = wantStop ? std::max(0.0f, fade_ - fadeStep) : std::min(1.0f, fade_ + fadeStep);
		if (wantStop && fade_ <= 0.0f) {
			return; // a stopped head is silent and holds its place
		}
		double dist = std::numeric_limits<double>::infinity();
		if (forward || wantStop) {
			if (loop && pos_ >= region.loopEnd) {
				pos_ = region.loopStart + std::fmod(pos_ - region.loopStart, loopLen);
				++wraps_;
			}
			if (!loop) {
				if (pos_ >= region.end) {
					playing_ = false;
					return;
				}
				dist = region.end - pos_;
			}
		}
		else {
			if (loop && pos_ < region.loopStart) {
				pos_ = region.loopEnd - std::fmod(region.loopStart - pos_, loopLen);
				++wraps_;
			}
			if (!loop) {
				if (pos_ <= region.start) {
					playing_ = false;
					return;
				}
				dist = pos_ - region.start;
			}
		}
		const float edge = dist < edgeLen ? static_cast<float>(dist / edgeLen) : 1.0f;
		const double p = pos_ * scale;
		const double base = std::floor(p);
		const auto frac = static_cast<float>(p - base);
		const long long first = static_cast<long long>(kPad) + static_cast<long long>(base) - SincBank::kHalf + 1;
		float s0 = 0.0f;
		float s1 = 0.0f;
		if (first >= 0 && first + SincBank::kTaps <= size) {
			bank.kernel(band_, frac, taps.data());
			const float* a = c0 + first;
			const float* b = c1 + first;
			if (stereo) {
				for (int j = 0; j < SincBank::kTaps; ++j) {
					s0 += taps[static_cast<size_t>(j)] * a[j];
					s1 += taps[static_cast<size_t>(j)] * b[j];
				}
			}
			else {
				for (int j = 0; j < SincBank::kTaps; ++j) {
					s0 += taps[static_cast<size_t>(j)] * a[j];
				}
				s1 = s0;
			}
		}
		const float g = gain * fade_ * edge;
		lastLeft_ = g * s0;
		lastRight_ = g * s1;
		if (right != nullptr) {
			left[i] += g * s0;
			right[i] += g * s1;
		}
		else {
			left[i] += stereo ? g * 0.5f * (s0 + s1) : g * s0;
		}
		if (!wantStop) {
			pos_ += step;
		}
	}
}

} // namespace feathers::fx::sampler
