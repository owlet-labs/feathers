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

#pragma once

#include "dsp/fm_phase_warps.h"

#include <algorithm>
#include <array>
#include <cmath>

// **THE EDGE WARPS: HARD SYNC AND FLIP, WITH A BAND-LIMITED STEP.** Two warps of a slot that act on the MASTER phase (the slot's own un-warped phase, the one that wraps once a cycle) and that make a jump in
// the signal between one inner sample and the next; a jump sampled as it is folds back into the audio band. So each jump is found per inner sample, with its fractional position, and a two-point polynomial
// band-limited step (polyBLEP) residual, scaled by the jump, is added to the sample before it and the one after it.
//
//   SYNC  the slot reads at 1 + 7 a times its phase increment and is reset when the master wraps: read phase = frac((1 + 7 a) m). Its step is at the master's wrap.
//   FLIP  the OUTPUT's polarity turns over from the flip point f = 1 - a to the end of the cycle (the read is not moved): two steps a cycle, y to -y at f (a step of -2 y) and, at the wrap, the inverted tail's end
//         to the start (a step of 2 y(0), nil for a waveform that is odd about its ends). At a = 1 the whole cycle is inverted, with no step; at a = 0 the tail has no length and the output is the plain one.
//
// The editor's rows for these two are "Hard sync" and "Flip" in fm_warp.h.

namespace feathers::fmedge {

inline constexpr fmwarp::PhaseWarp kSync = fmwarp::PhaseWarp::Sync;
inline constexpr fmwarp::PhaseWarp kFlip = fmwarp::PhaseWarp::Flip;

[[nodiscard]] constexpr bool isEdge(fmwarp::PhaseWarp t) noexcept { return t == kSync || t == kFlip; }

[[nodiscard]] inline double clampAmount(float a) noexcept { return std::clamp(static_cast<double>(a), 0.0, 1.0); }
[[nodiscard]] inline double syncRatio(float a) noexcept { return 1.0 + 7.0 * clampAmount(a); }
[[nodiscard]] inline double flipPoint(float a) noexcept { return 1.0 - clampAmount(a); }

/// THE MOST THE READ CAN SPEED UP (for the mip choice): sync reads 1 + 7 a times faster; flip does not move the read.
[[nodiscard]] inline double speedUp(fmwarp::PhaseWarp t, float amount) noexcept { return t == kSync ? syncRatio(amount) : 1.0; }

[[nodiscard]] inline double frac(double x) noexcept { return x - std::floor(x); }
[[nodiscard]] inline double syncRead(double m, double ratio) noexcept { return frac(ratio * m); }
/// THE SAME WITH THE RESET PHASE: a separate function, because `+ 0.0` is not free (it is not removed: it would change a negative zero), and a slot at Variation 0 must run the read it always ran.
[[nodiscard]] inline double syncReadPhi(double m, double ratio, double phi) noexcept { return frac(ratio * m + phi); }
/// THE RESET PHASE hard sync's Variation sets: `v / 2` of a cycle (0 is the plain restart at the cycle's start).
[[nodiscard]] inline double syncResetPhase(float variation) noexcept { return 0.5 * clampAmount(variation); }

/// THE TWO-POINT RESIDUALS, for an edge `u` of a sample (0 <= u < 1) behind the sample after it: a step of height J adds J * stepBefore(u) to the sample before the edge and J * stepAfter(u) to the one after.
/// They are the smoothed step of a triangle two samples wide, less the plain one.
[[nodiscard]] inline float stepBefore(float u) noexcept { return 0.5f * u * u; }
[[nodiscard]] inline float stepAfter(float u) noexcept { const float v = 1.0f - u; return -0.5f * v * v; }
[[nodiscard]] inline float rampBefore(float u) noexcept { return u * u * u * (1.0f / 6.0f); }
[[nodiscard]] inline float rampAfter(float u) noexcept { const float v = 1.0f - u; return v * v * v * (1.0f / 6.0f); }

/// **WHAT A PICTURE READS AT PHASE `p` THROUGH A SLOT'S TWO WARPS, in the voice's order**: the edge warp first (it acts on the master phase: sync restarts a faster read, flip turns the sign over from its point), then the phase warps in slot order. Not the voice's band-limited
/// step, only the shape it makes.
[[nodiscard]] inline fmwarp::Warped applyAll(const std::array<fmwarp::Prepared, 2>& warps, double p) noexcept {
	double phase = p;
	float gain = 1.0f;
	for (const fmwarp::Prepared& w : warps) {
		if (w.type == kSync) {
			phase = frac(w.k * phase + w.k2);
		}
		else if (w.type == kFlip && p >= w.k) {
			gain = -gain;
		}
	}
	for (const fmwarp::Prepared& w : warps) {
		if (w.type != fmwarp::PhaseWarp::None && !isEdge(w.type)) {
			const fmwarp::Warped r = fmwarp::apply(w, phase);
			phase = r.phase;
			gain *= r.gain;
		}
	}
	return { phase, gain };
}

} // namespace feathers::fmedge
