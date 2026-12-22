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

#pragma once

#include <algorithm>
#include <cmath>
#include <complex>
#include <numbers>

namespace feathers::fx {

/// THE HP WET CONTROL'S RANGE, log2 hertz: the bottom of it is "no filter at all", the top 8 kHz.
inline constexpr double kWetHighpassLog2Min = 4.321928094887362;  // 20 Hz
inline constexpr double kWetHighpassLog2Max = 12.965784284662087; // 8 kHz
/// The wet highpass's Q: Butterworth.
inline constexpr double kWetHighpassQ = 0.7071067811865476;

/// **WHAT A `WetHighpass` RUNS ON**: off at the bottom of the control, else the trapezoidal coefficients of one of its
/// Butterworth two-poles at `hz` (it runs two in series a side: `WetHighpass`).
struct HighpassSettings {
	bool on = false;
	double hz = 0.0;
	float a1 = 1.0f;
	float a2 = 0.0f;
	float a3 = 0.0f;
	float k = 0.0f;
};

/// THE COEFFICIENTS of a two-pole highpass at `hz` (held under `nyquistFraction` of the rate), `on` as given.
[[nodiscard]] inline HighpassSettings highpassAt(bool on, double hz, double rate, double nyquistFraction) noexcept {
	HighpassSettings h;
	h.on = on;
	h.hz = std::min(hz, nyquistFraction * rate);
	const double g = std::tan(std::numbers::pi * h.hz / rate);
	const double k = 1.0 / kWetHighpassQ;
	const double a1 = 1.0 / (1.0 + g * (g + k));
	h.a1 = static_cast<float>(a1);
	h.a2 = static_cast<float>(g * a1);
	h.a3 = static_cast<float>(g * g * a1);
	h.k = static_cast<float>(k);
	return h;
}

/// THE WET HIGHPASS'S RESPONSE at `hz` — what a picture draws, as the engine has it: the bilinear prototype s =
/// j tan(w/2) / tan(pi fc / fs) of the two Butterworth two-poles in series (`WetHighpass::wet`), the corner held as
/// `highpassAt` holds it.
[[nodiscard]] inline std::complex<double> wetHighpassResponse(double hz, double cornerHz, double rate,
                                                              double nyquistFraction) noexcept {
	using C = std::complex<double>;
	const double t = std::tan(std::numbers::pi * hz / rate);
	const double g = std::tan(std::numbers::pi * std::min(cornerHz, nyquistFraction * rate) / rate);
	const C x { 0.0, t / g };
	const C one = (x * x) / (x * x + x / kWetHighpassQ + 1.0);
	return one * one;
}

/// **A WET HIGHPASS WITH A SUB THRU: A LINKWITZ-RILEY CROSSOVER, 24 dB/oct** — two Butterworth two-poles in series a
/// side (`HighpassSettings` is one of them). The wet is highpassed (`wet`); with Sub Thru, the dry is SPLIT (`split`)
/// into its low, which the device adds to its wet, and its WHOLE (low + high, an allpass: flat, its phase turned round
/// the corner), which the device crossfades IN PLACE OF THE RAW DRY. That last is what makes it a crossover: the wet's
/// lows are the dry's own, and the dry in the crossfade is in the same phase, so nothing cancels at any Mix.
///
/// It was `dry - highpass(dry)` added back (until 2026-12-22): exact at Mix 0, but the complement of a two-pole is not
/// a lowpass — it let the dry's top back in with the sub (measured: 13 dB under at 2.5 kHz for a 400 Hz corner, at Mix
/// 1). And the raw dry against a Linkwitz-Riley low would cancel at the corner at mid Mix, hence the whole.
///
/// Shared by every device that offers HP Wet and Sub Thru (the Eroder, the Smooth Shaper, Murmuration, OWLTT,
/// Balance) and by the Chorus's wet highpass. Trapezoidal, so it is stable to the top of its range; a filter that has
/// rung down to nothing is set there, so a tail ends. The settings are latched by the device on its own control grid
/// (`set`); nothing here allocates.
class WetHighpass {
public:
	void reset() noexcept {
		for (Channel& c : channels_) {
			c = Channel {};
		}
	}
	void set(const HighpassSettings& settings) noexcept { settings_ = settings; }
	[[nodiscard]] bool on() const noexcept { return settings_.on; }

	/// THE WET, highpassed: 24 dB/oct.
	[[nodiscard]] float wet(int channel, float x) noexcept {
		Channel& c = channels_[channel & 1];
		return run(c.wet2, run(c.wet1, x).high).high;
	}
	/// THE DRY, SPLIT: its low (what the wet's highpass took — the device adds it to its wet) and its whole (low + high,
	/// the dry as the crossover passes it — the device crossfades this in place of the raw dry).
	struct Split {
		float low = 0.0f;
		float whole = 0.0f;
	};
	[[nodiscard]] Split split(int channel, float dry) noexcept {
		Channel& c = channels_[channel & 1];
		const Out first = run(c.dry1, dry);
		const float low = run(c.dryLow2, first.low).low;
		const float high = run(c.dryHigh2, first.high).high;
		return { low, low + high };
	}

private:
	struct State {
		float ic1 = 0.0f;
		float ic2 = 0.0f;
	};
	struct Channel {
		State wet1 {};
		State wet2 {};
		State dry1 {};
		State dryLow2 {};
		State dryHigh2 {};
	};
	struct Out {
		float low = 0.0f;
		float high = 0.0f;
	};
	[[nodiscard]] Out run(State& state, float x) const noexcept {
		const HighpassSettings& s = settings_;
		const float v3 = x - state.ic2;
		const float v1 = s.a1 * state.ic1 + s.a2 * v3;
		const float v2 = state.ic2 + s.a2 * state.ic1 + s.a3 * v3;
		state.ic1 = 2.0f * v1 - state.ic1;
		state.ic2 = 2.0f * v2 - state.ic2;
		if (x == 0.0f && std::abs(state.ic1) < kFloor && std::abs(state.ic2) < kFloor) {
			state.ic1 = state.ic2 = 0.0f;
			return {};
		}
		return { v2, x - s.k * v1 - v2 };
	}
	static constexpr float kFloor = 1.0e-9f;

	HighpassSettings settings_ {};
	Channel channels_[2] = {};
};

} // namespace feathers::fx
