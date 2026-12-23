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

#include "fx/pond/pond_types.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace feathers::fx::pond {

namespace {

const device::ParamDesc* descOf(Param param) {
	const auto index = static_cast<size_t>(param);
	if (index >= std::size(kParamDescs)) {
		return nullptr;
	}
	return &kParamDescs[index];
}

float coerce(const device::ParamDesc& desc, float value) {
	if (!std::isfinite(value)) {
		return static_cast<float>(desc.def);
	}
	const float clamped = device::coerceControl(desc, value);
	return desc.stepped ? static_cast<float>(std::lround(clamped)) : clamped;
}

/// THE DISC'S ZEROS: every (m, j) with J_m(j) = 0 under kZeroCeiling, by a scan for sign changes and bisection.
constexpr double kZeroCeiling = 30.0; // about 225 modes lie under it, so the lowest kModes are all found
constexpr int kMaxOrder = 30;  // J_m's first zero is above m, so no higher order has one under the ceiling
constexpr double kScanStep = 0.02;

struct Zero {
	int m = 0;
	double j = 0.0;
};

DiscModes buildDiscModes() {
	std::vector<Zero> zeros;
	for (int m = 0; m <= kMaxOrder; ++m) {
		double x = std::max(0.5, static_cast<double>(m));
		double fx = besselJ(m, x);
		while (x < kZeroCeiling) {
			const double nx = x + kScanStep;
			const double fnx = besselJ(m, nx);
			if ((fx < 0.0) != (fnx < 0.0)) {
				double lo = x;
				double hi = nx;
				double flo = fx;
				for (int it = 0; it < 60; ++it) {
					const double mid = 0.5 * (lo + hi);
					const double fm = besselJ(m, mid);
					if ((fm < 0.0) == (flo < 0.0)) {
						lo = mid;
						flo = fm;
					}
					else {
						hi = mid;
					}
				}
				zeros.push_back({ m, 0.5 * (lo + hi) });
			}
			x = nx;
			fx = fnx;
		}
	}
	std::sort(zeros.begin(), zeros.end(), [](const Zero& a, const Zero& b) { return a.j < b.j; });

	DiscModes out;
	size_t at = 0;
	for (const Zero& z : zeros) {
		for (int s = 0; s < (z.m == 0 ? 1 : 2) && at < out.modes.size(); ++s, ++at) {
			DiscMode& mode = out.modes[at];
			mode.m = z.m;
			mode.j = z.j;
			mode.sine = s == 1;
			// THE RADIAL PROFILE, then its norm: the integral of J_m(j r)^2 r dr over 0..1 by Simpson's rule, times the
			// angular part's (2 pi for m = 0, pi otherwise), against the disc's area pi — so the mode has unit RMS.
			std::array<double, kRadialPoints + 1> prof {};
			for (int i = 0; i <= kRadialPoints; ++i) {
				prof[static_cast<size_t>(i)] = besselJ(z.m, z.j * static_cast<double>(i) / kRadialPoints);
			}
			double integral = 0.0;
			const double h = 1.0 / kRadialPoints;
			for (int i = 0; i <= kRadialPoints; ++i) {
				const double r = static_cast<double>(i) * h;
				const double w = (i == 0 || i == kRadialPoints) ? 1.0 : (i % 2 == 1 ? 4.0 : 2.0);
				integral += w * prof[static_cast<size_t>(i)] * prof[static_cast<size_t>(i)] * r;
			}
			integral *= h / 3.0;
			const double angular = z.m == 0 ? kTwoPi : kPi;
			const double scale = std::sqrt(kPi / std::max(1.0e-30, integral * angular));
			for (int i = 0; i <= kRadialPoints; ++i) {
				mode.radial[static_cast<size_t>(i)] = static_cast<float>(scale * prof[static_cast<size_t>(i)]);
			}
		}
		if (at >= out.modes.size()) {
			break;
		}
	}
	return out;
}

} // namespace

double besselJ(int m, double x) noexcept {
	// J_m(x) = (1 / 2 pi) * integral over a full period of cos(m t - x sin t): periodic and smooth, so the trapezoid
	// converges geometrically once the points outnumber x + m by a margin.
	constexpr int kPoints = 192;
	double sum = 0.0;
	for (int k = 0; k < kPoints; ++k) {
		const double t = kTwoPi * static_cast<double>(k) / kPoints;
		sum += std::cos(static_cast<double>(m) * t - x * std::sin(t));
	}
	return sum / kPoints;
}

const DiscModes& discModes() {
	static const DiscModes table = buildDiscModes();
	return table;
}

Row rowOf(const State& state) {
	Row row {};
	const Settings& s = state.settings;
	const auto put = [&](Param p, float v) { row[static_cast<size_t>(p)] = v; };
	put(Param::Enabled, s.enabled ? 1.0f : 0.0f);
	put(Param::Size, s.size);
	put(Param::Key, s.key ? 1.0f : 0.0f);
	put(Param::Semis, s.semis);
	put(Param::Shore, static_cast<float>(s.shore));
	put(Param::Length, s.length);
	put(Param::Surface, s.surface);
	put(Param::Decay, s.decay);
	put(Param::Murk, s.murk);
	put(Param::StoneX, s.stoneX);
	put(Param::StoneY, s.stoneY);
	put(Param::Throw, s.throwAmount);
	put(Param::Splash, s.splash);
	put(Param::Rain, s.rain);
	put(Param::LeftX, s.leftX);
	put(Param::LeftY, s.leftY);
	put(Param::RightX, s.rightX);
	put(Param::RightY, s.rightY);
	put(Param::Bob, s.bob);
	put(Param::BobRate, s.bobRate);
	put(Param::Still, s.still ? 1.0f : 0.0f);
	put(Param::HpWet, s.hpWet);
	put(Param::SubThru, s.subThru ? 1.0f : 0.0f);
	put(Param::Mix, s.mix);
	put(Param::Seed, static_cast<float>(s.seed));
	return row;
}

State stateOf(const Row& row, size_t fieldsPresent) {
	State out {};
	const auto read = [&](Param p) {
		const device::ParamDesc* d = descOf(p);
		if (d == nullptr) {
			return 0.0f;
		}
		return static_cast<size_t>(p) < fieldsPresent ? coerce(*d, row[static_cast<size_t>(p)])
		                                              : static_cast<float>(d->def);
	};
	Settings& s = out.settings;
	s.enabled = read(Param::Enabled) >= 0.5f;
	s.size = read(Param::Size);
	s.key = read(Param::Key) >= 0.5f;
	s.semis = read(Param::Semis);
	s.shore = std::clamp(static_cast<int>(std::lround(read(Param::Shore))), 0, static_cast<int>(Shore::kCount) - 1);
	s.length = read(Param::Length);
	s.surface = read(Param::Surface);
	s.decay = read(Param::Decay);
	s.murk = read(Param::Murk);
	s.stoneX = read(Param::StoneX);
	s.stoneY = read(Param::StoneY);
	s.throwAmount = read(Param::Throw);
	s.splash = read(Param::Splash);
	s.rain = read(Param::Rain);
	s.leftX = read(Param::LeftX);
	s.leftY = read(Param::LeftY);
	s.rightX = read(Param::RightX);
	s.rightY = read(Param::RightY);
	s.bob = read(Param::Bob);
	s.bobRate = read(Param::BobRate);
	s.still = read(Param::Still) >= 0.5f;
	s.hpWet = read(Param::HpWet);
	s.subThru = read(Param::SubThru) >= 0.5f;
	s.mix = read(Param::Mix);
	s.seed = static_cast<int>(std::lround(read(Param::Seed)));
	return out;
}

float valueOf(const State& state, Param param) {
	return rowOf(state)[static_cast<size_t>(param)];
}

void setValueOf(State* state, Param param, float value) {
	Row row = rowOf(*state);
	row[static_cast<size_t>(param)] = value;
	*state = stateOf(row, static_cast<size_t>(Param::kCount));
}

} // namespace feathers::fx::pond
