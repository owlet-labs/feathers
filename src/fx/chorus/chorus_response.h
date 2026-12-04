/*
 * Copyright © 2026 Owlet Records
 *
 * This file is part of Feathers.
 *
 * Feathers is free software: you can redistribute it and/or modify it under the terms of the GNU
 * General Public License as published by the Free Software Foundation,
 * either version 3 of the License, or (at your option) any later version.
 *
 * Feathers is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 * without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with Feathers. If not, see
 * <https://www.gnu.org/licenses/>.
 */

#pragma once

#include "fx/chorus/chorus_types.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <numbers>

// WHAT THE PICTURE DRAWS, AS THE ENGINE'S OWN PURE ARITHMETIC: each tap's delay along the sweep (`sweptDelay`, the engine's), and the magnitude the MONO FOLD of
// the device's output has at a frequency, for a mono input. The fold is `(L + R) / 2` of `(1 - mix) dry + mix wet`, the wet's mid traded for the dry's by Mono safe
// (`monoSafeWet`), so it is one closed-form sum over the taps; the wet's HP and LP are the same bilinear prototypes the engine's filters are.
//
// **WHAT IT LEAVES OUT, AND SAYS SO**: Feedback (it adds a comb to each ear's line, and the picture is the feed-forward fold) and the sinc read's own ripple above
// about 0.9 of Nyquist. Wide is exactly flat, by construction (its wet sums to zero).

namespace feathers::fx::chorus {

struct TapDelays {
	int taps = 0;
	int ears = 0;
	/// Seconds, per ear and tap.
	double seconds[2][kMaxTaps] {};
};

/// ONE TAP'S DELAY AT A SWEEP PHASE (cycles), in seconds, for the ear it sits on.
[[nodiscard]] inline double tapDelaySeconds(const Settings& s, int ear, int tap, double phase, double sampleRate) noexcept {
	const double lfo = lfoValue(s.shape, phase + static_cast<double>(tap) * tapPhaseStep(s.mode) + earPhaseOffset(ear, static_cast<double>(s.offsetDegrees)), s.seed,
	                            static_cast<uint32_t>(2 * tap + ear));
	const double samples = std::exp2(static_cast<double>(s.delayLog2)) * sampleRate;
	return static_cast<double>(sweptDelay(samples, static_cast<double>(s.depth), lfo)) / sampleRate;
}

[[nodiscard]] inline TapDelays tapDelaysAt(const Settings& s, double phase, double sampleRate) noexcept {
	TapDelays d;
	d.taps = tapCountFor(s.mode, s.voices);
	d.ears = s.mode == Mode::Wide ? 1 : 2;
	for (int e = 0; e < d.ears; ++e) {
		for (int k = 0; k < d.taps; ++k) {
			d.seconds[e][k] = tapDelaySeconds(s, e, k, phase, sampleRate);
		}
	}
	return d;
}

/// THE WET'S HP AND LP AT `hz`, as the engine's filters have them: s = j tan(w/2) / tan(pi fc / fs) on the analog prototypes (a one-pole, and a 2-pole at Q = 1/sqrt 2).
[[nodiscard]] inline std::complex<double> toneAt(const Settings& s, double hz, double sampleRate) noexcept {
	using C = std::complex<double>;
	const double t = std::tan(std::numbers::pi * hz / sampleRate);
	C h { 1.0, 0.0 };
	if (!lpOpen(s.lpLog2)) {
		const double g = std::tan(std::numbers::pi * std::min(std::exp2(static_cast<double>(s.lpLog2)), 0.45 * sampleRate) / sampleRate);
		h *= 1.0 / (C { 1.0, 0.0 } + C { 0.0, t / g });
	}
	if (!hpOff(s.hpLog2)) {
		const double g = std::tan(std::numbers::pi * std::min(std::exp2(static_cast<double>(s.hpLog2)), 0.45 * sampleRate) / sampleRate);
		const C x = C { 0.0, t / g };
		h *= (x * x) / (x * x + x * std::numbers::sqrt2 + 1.0);
	}
	return h;
}

/// THE MONO FOLD'S COMPLEX GAIN at `hz` for the device as set, the taps at `d`: dry and wet through Mix and Mono safe.
[[nodiscard]] inline std::complex<double> monoFoldAt(const Settings& s, const TapDelays& d, double hz, double sampleRate) noexcept {
	using C = std::complex<double>;
	if (s.mode == Mode::Wide || d.taps == 0) {
		return C { 1.0, 0.0 };
	}
	const double w = 2.0 * std::numbers::pi * hz;
	C wetL {};
	C wetR {};
	for (int k = 0; k < d.taps; ++k) {
		const Pan pan = panOf(s.width, k, d.taps);
		const C eL = std::polar(1.0, -w * d.seconds[0][k]);
		const C eR = std::polar(1.0, -w * d.seconds[1][k]);
		wetL += static_cast<double>(pan.same) * eL + static_cast<double>(pan.cross) * eR;
		wetR += static_cast<double>(pan.same) * eR + static_cast<double>(pan.cross) * eL;
	}
	const C wetMid = 0.5 * (wetL + wetR) * static_cast<double>(tapNorm(d.taps)) * toneAt(s, hz, sampleRate);
	const double a = s.monoSafeOn ? static_cast<double>(s.monoSafe) : 0.0;
	const double mix = static_cast<double>(s.mix);
	return (1.0 - mix) + mix * ((1.0 - a) * wetMid + a);
}

/// ITS MAGNITUDE IN dB, floored so a perfect null reads -120 and not minus infinity.
[[nodiscard]] inline double monoFoldDb(const Settings& s, const TapDelays& d, double hz, double sampleRate) noexcept {
	return 20.0 * std::log10(std::max(std::abs(monoFoldAt(s, d, hz, sampleRate)), 1.0e-6));
}

} // namespace feathers::fx::chorus
