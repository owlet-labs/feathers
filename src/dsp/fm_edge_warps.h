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
#include <cmath>

// **THE EDGE WARPS: HARD SYNC AND FLIP, WITH A BAND-LIMITED STEP.** Two warps of a slot that act on the MASTER phase (the slot's own un-warped phase, the one that wraps once a cycle) and that make an edge in
// the signal: the signal jumps (or turns a corner) between one inner sample and the next, and a jump sampled as it is folds back into the audio band. So each edge is found per inner sample, with its fractional
// position, and a two-point polynomial band-limited step (polyBLEP) or ramp (polyBLAMP) residual is added to the sample before the edge and the one after it.
//
//   SYNC  the slot reads at 1 + 7 a times its phase increment and is reset when the master wraps: read phase = frac((1 + 7 a) m). Its edge is at the master's wrap, a step of (value after - value before).
//   FLIP  the read phase REFLECTS at the flip point f = 1 - a: it is m below f and 2 f - m above it (read direction flips). The value is continuous at f but its slope turns, so f is a CORNER (polyBLAMP,
//         scaled by the change of slope); the master's wrap is a STEP, as the reflected read has not come back to where it started. At a = 0 the flip point is the end of the cycle and the read is the plain one.
//
// The model these were taken from stated no flip definition beyond "the read direction flips at the flip point", so a reflection is what is implemented; the editor's names for these two are not here
// (the kinds below stand in for the two rows the warp table does not have yet).

namespace feathers::fmedge {

inline constexpr fmwarp::PhaseWarp kSync = static_cast<fmwarp::PhaseWarp>(100);
inline constexpr fmwarp::PhaseWarp kFlip = static_cast<fmwarp::PhaseWarp>(101);

[[nodiscard]] constexpr bool isEdge(fmwarp::PhaseWarp t) noexcept { return t == kSync || t == kFlip; }

[[nodiscard]] inline double clampAmount(float a) noexcept { return std::clamp(static_cast<double>(a), 0.0, 1.0); }
[[nodiscard]] inline double syncRatio(float a) noexcept { return 1.0 + 7.0 * clampAmount(a); }
[[nodiscard]] inline double flipPoint(float a) noexcept { return 1.0 - clampAmount(a); }

/// THE MOST THE READ CAN SPEED UP (for the mip choice): sync reads 1 + 7 a times faster; a reflection moves at the master's speed.
[[nodiscard]] inline double speedUp(fmwarp::PhaseWarp t, float amount) noexcept { return t == kSync ? syncRatio(amount) : 1.0; }

[[nodiscard]] inline double frac(double x) noexcept { return x - std::floor(x); }
[[nodiscard]] inline double syncRead(double m, double ratio) noexcept { return frac(ratio * m); }
[[nodiscard]] inline double flipRead(double m, double point) noexcept { return frac(m < point ? m : 2.0 * point - m); }

/// THE TWO-POINT RESIDUALS, for an edge `u` of a sample (0 <= u < 1) behind the sample after it: a step of height J adds J * stepBefore(u) to the sample before the edge and J * stepAfter(u) to the one after; a
/// change of slope S (per sample) adds S * rampBefore(u) and S * rampAfter(u). They are the smoothed step and ramp of a triangle two samples wide, less the plain ones.
[[nodiscard]] inline float stepBefore(float u) noexcept { return 0.5f * u * u; }
[[nodiscard]] inline float stepAfter(float u) noexcept { const float v = 1.0f - u; return -0.5f * v * v; }
[[nodiscard]] inline float rampBefore(float u) noexcept { return u * u * u * (1.0f / 6.0f); }
[[nodiscard]] inline float rampAfter(float u) noexcept { const float v = 1.0f - u; return v * v * v * (1.0f / 6.0f); }

} // namespace feathers::fmedge
