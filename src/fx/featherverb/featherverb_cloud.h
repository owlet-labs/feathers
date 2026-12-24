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
#include <array>
#include <cmath>
#include <cstddef>
#include <numbers>

// THE WET'S PICTURE, AS NUMBERS: a filterbank over the wet, one band-pass pair (left, right) a band, and three sums a
// band (L², R², L·R). From them, per band: the LEVEL, the left/right BALANCE and the SIDE share of the width. The level
// follows the wet quickly; balance and width come from a second, slower set of the same sums, since on a dense tail the
// quick ones jump from side to side. No FFT, no allocation; the bands are kept side by side so the loop over them vectorises.

namespace feathers::fx::featherverb {

inline constexpr size_t kCloudBands = 20;
inline constexpr double kCloudLowHz = 40.0;
inline constexpr double kCloudHighHz = 16000.0;
/// The band-pass Q: about the spacing of the bands (400^(1/19), a little under half an octave).
inline constexpr double kCloudQ = 3.0;
/// How fast a band's picture follows the wet: up, and down.
inline constexpr double kCloudAttackSeconds = 0.02;
inline constexpr double kCloudReleaseSeconds = 0.2;
/// How long a band's balance and width are averaged over.
inline constexpr double kCloudPlaceSeconds = 1.0;
/// A band whose quick sum (L² + R²) is under this is not drawn (-66 dB, the picture's floor), and its place is
/// forgotten: what sounds in it next starts where it is instead of gliding there from where the last sound was.
inline constexpr float kCloudSilentSum = 5.0e-7f;

[[nodiscard]] inline double cloudBandHz(size_t band) noexcept {
	return kCloudLowHz * std::pow(kCloudHighHz / kCloudLowHz, static_cast<double>(band) / static_cast<double>(kCloudBands - 1));
}

struct CloudBand {
	float level = 0.0f;   ///< linear amplitude, the two channels' mean power rooted
	float balance = 0.0f; ///< -1 all left .. +1 all right
	float width = 0.0f;   ///< side / (mid + side): 0 mono, 0.5 unrelated channels, 1 inverted
};

class WetCloud {
public:
	void prepare(double sampleRate) noexcept {
		rate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
		for (size_t b = 0; b < kCloudBands; ++b) {
			const double g = std::tan(std::numbers::pi * std::min(cloudBandHz(b), 0.45 * rate_) / rate_);
			const double k = 1.0 / kCloudQ;
			const double a1 = 1.0 / (1.0 + g * (g + k));
			a1_[b] = static_cast<float>(a1);
			a2_[b] = static_cast<float>(g * a1);
			a3_[b] = static_cast<float>(g * g * a1);
			k_[b] = static_cast<float>(k);
		}
		reset();
	}

	void reset() noexcept {
		ic1_[0] = ic1_[1] = ic2_[0] = ic2_[1] = {};
		ll_ = rr_ = lr_ = {};
		pll_ = prr_ = plr_ = {};
	}

	/// ONE BLOCK OF THE WET. The sums are smoothed a block at a time.
	void process(const float* left, const float* right, int frames) noexcept {
		if (frames <= 0) {
			return;
		}
		Bands sll {};
		Bands srr {};
		Bands slr {};
		sums(left, right, frames, sll, srr, slr);
		const double seconds = static_cast<double>(frames) / rate_;
		const float up = static_cast<float>(1.0 - std::exp(-seconds / kCloudAttackSeconds));
		const float down = static_cast<float>(1.0 - std::exp(-seconds / kCloudReleaseSeconds));
		const float slow = static_cast<float>(1.0 - std::exp(-seconds / kCloudPlaceSeconds));
		const float inv = 1.0f / static_cast<float>(frames);
		for (size_t b = 0; b < kCloudBands; ++b) {
			const float c = (sll[b] + srr[b]) * inv > ll_[b] + rr_[b] ? up : down;
			ll_[b] += c * (sll[b] * inv - ll_[b]);
			rr_[b] += c * (srr[b] * inv - rr_[b]);
			lr_[b] += c * (slr[b] * inv - lr_[b]);
			// From empty, the ratios of these are those of what has come in since, so there is no glide from the centre.
			if (ll_[b] + rr_[b] < kCloudSilentSum) {
				pll_[b] = prr_[b] = plr_[b] = 0.0f;
			}
			else {
				pll_[b] += slow * (sll[b] * inv - pll_[b]);
				prr_[b] += slow * (srr[b] * inv - prr_[b]);
				plr_[b] += slow * (slr[b] * inv - plr_[b]);
			}
			// A tail that has run out is put at zero rather than left to fall through the denormals.
			if (ll_[b] + rr_[b] < 1.0e-14f) {
				ll_[b] = rr_[b] = lr_[b] = 0.0f;
			}
			for (int ch = 0; ch < 2; ++ch) {
				if (std::fabs(ic1_[ch][b]) < 1.0e-12f && std::fabs(ic2_[ch][b]) < 1.0e-12f) {
					ic1_[ch][b] = ic2_[ch][b] = 0.0f;
				}
			}
		}
	}

	/// THE WHOLE OF A RESPONSE, unsmoothed: every block's energy added up, so a band's balance and width are those of
	/// all it gave back. Its level is then the root of the total, not of a mean. Not to be mixed with `process`.
	void integrate(const float* left, const float* right, int frames) noexcept {
		Bands sll {};
		Bands srr {};
		Bands slr {};
		sums(left, right, frames, sll, srr, slr);
		for (size_t b = 0; b < kCloudBands; ++b) {
			ll_[b] += sll[b];
			rr_[b] += srr[b];
			lr_[b] += slr[b];
		}
	}

	[[nodiscard]] CloudBand band(size_t b) const noexcept {
		const float sum = ll_[b] + rr_[b];
		if (!(sum > 0.0f)) {
			return {};
		}
		// The slow sums where `process` has filled them; else the only ones there are (`integrate`, or under the floor).
		const bool placed = pll_[b] + prr_[b] > 0.0f;
		const float ll = placed ? pll_[b] : ll_[b];
		const float rr = placed ? prr_[b] : rr_[b];
		const float lr = placed ? plr_[b] : lr_[b];
		return { std::sqrt(0.5f * sum), std::clamp((rr - ll) / (ll + rr), -1.0f, 1.0f),
			     std::clamp(0.5f - lr / (ll + rr), 0.0f, 1.0f) };
	}

private:
	using Bands = std::array<float, kCloudBands>;
	void sums(const float* left, const float* right, int frames, Bands& sll, Bands& srr, Bands& slr) noexcept {
		for (int n = 0; n < frames; ++n) {
			const float xl = left[n];
			const float xr = right[n];
			for (size_t b = 0; b < kCloudBands; ++b) {
				const float l = run(0, b, xl);
				const float r = run(1, b, xr);
				sll[b] += l * l;
				srr[b] += r * r;
				slr[b] += l * r;
			}
		}
	}
	[[nodiscard]] float run(int ch, size_t b, float x) noexcept {
		const float v3 = x - ic2_[ch][b];
		const float v1 = a1_[b] * ic1_[ch][b] + a2_[b] * v3;
		const float v2 = ic2_[ch][b] + a2_[b] * ic1_[ch][b] + a3_[b] * v3;
		ic1_[ch][b] = 2.0f * v1 - ic1_[ch][b];
		ic2_[ch][b] = 2.0f * v2 - ic2_[ch][b];
		return k_[b] * v1; // unity at the centre
	}

	double rate_ = 48000.0;
	Bands a1_ {};
	Bands a2_ {};
	Bands a3_ {};
	Bands k_ {};
	Bands ic1_[2] {};
	Bands ic2_[2] {};
	Bands ll_ {};
	Bands rr_ {};
	Bands lr_ {};
	Bands pll_ {}; // the slow three, for balance and width
	Bands prr_ {};
	Bands plr_ {};
};

} // namespace feathers::fx::featherverb
