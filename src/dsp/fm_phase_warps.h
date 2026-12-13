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

#include "dsp/compiler_attrs.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

// **THE PHASE WARPS OF AN OSCILLATOR**: each bends the READ PHASE of one cycle (and, for the two windowed ones, scales what is read). Pure functions of (type, amount, variation, phase): no state, no table, nothing built lazily.
// `prepare` does the work that depends on the amount alone; `apply` is the per-sample half. AMOUNT 0 IS THE IDENTITY TO THE BIT for every type but Mirror, which is a mirror at every amount (the amount places its turn).
// `speedUp` is a BOUND on the slope of the phase map: how many times faster than the plain ramp the read can move, for the table's mip choice. Two warps in series multiply.

namespace feathers::fmwarp {

/// THE TWELVE WARPS, then three PREPARED VARIANTS (`prepare` makes them, nothing else does, and no control or patch names them): Fold, Clip and Sync window with their Variation above 0. They are separate cases so that a slot at
/// Variation 0 runs exactly the code it ran before the Variation existed.
enum class PhaseWarp : uint8_t { None, Bend, Asym, PulseWidth, SyncWindow, Mirror, Filter, Clip, Fold, Quantize, PhaseDist, Sync, Flip, FoldBiased, ClipSoft, SyncWindowLong };

struct Warped {
	double phase; ///< in [0, 1)
	float gain;   ///< what the value read there is multiplied by
};

struct Prepared {
	PhaseWarp type = PhaseWarp::None;
	double k = 1.0;      ///< the type's own constant (bend: g; ratio; squeeze; drive; steps; knee)
	double window = 0.0; ///< how much of its window a windowed type has faded in, 0..1
	double k2 = 0.0;     ///< the Variation's own constant (fold: the bias; soft clip: the knee's half-width; long sync window: the window's reciprocal length; hard sync: the reset phase in cycles)
	friend bool operator==(const Prepared&, const Prepared&) = default;
};

/// A rational bend of 0..1 with its ends fixed: monotonic, steepest slope max(g, 1/g).
[[nodiscard]] inline double rationalBend(double p, double g) noexcept { return p / (p + (1.0 - p) * g); }

// **THE VARIATION** (0..1, default 0) is a second parameter of four warps and is ignored by the other eight. At 0 each is exactly its plain self. FOLD: a bias, the driven read offset by `v` (in the fold's own units, 1 is a quarter of
// its period) before it folds, which makes the fold asymmetric. CLIP: the knee's softness, the hard stop rounded over a half-width of `v / 2` of the range. SYNC WINDOW: the window's length, from the last eighth of the cycle (0) to
// the whole cycle (1). HARD SYNC (an edge warp, read by the voice's edge path): where the restarted read begins, `v / 2` of a cycle in. Pure functions of (type, amount, variation, phase) like the rest.
[[nodiscard]] inline Prepared prepare(PhaseWarp type, float amount, float var) noexcept {
	const double a = std::clamp(static_cast<double>(amount), 0.0, 1.0);
	const double v = std::clamp(static_cast<double>(var), 0.0, 1.0);
	Prepared out;
	if (type == PhaseWarp::None || (a == 0.0 && type != PhaseWarp::Mirror)) {
		return out;
	}
	out.type = type;
	switch (type) {
	case PhaseWarp::Bend:
	case PhaseWarp::Asym: out.k = std::exp2(3.0 * a); break;                // g 1..8
	case PhaseWarp::PulseWidth: out.k = 1.0 / (1.0 - 0.875 * a); break;     // the cycle in 1 .. 1/8 of the period
	case PhaseWarp::SyncWindow:
	case PhaseWarp::Filter:
		out.k = 1.0 + 7.0 * a;                                             // read ratio 1..8
		out.window = std::min(1.0, 8.0 * a);                               // the window comes in over the first eighth of the knob, so 0 is plain
		if (type == PhaseWarp::SyncWindow && v > 0.0) {
			out.type = PhaseWarp::SyncWindowLong;
			out.k2 = 8.0 - 7.0 * v;                                        // the window is 1 / k2 of the cycle
		}
		break;
	case PhaseWarp::Mirror: out.k = std::exp2(3.0 * (a - 0.5)); break;      // where the turn is
	case PhaseWarp::Clip:
	case PhaseWarp::Fold:
		out.k = 1.0 + 3.0 * a;                                             // drive 1..4 about the middle of the cycle
		if (v > 0.0) {
			out.type = type == PhaseWarp::Fold ? PhaseWarp::FoldBiased : PhaseWarp::ClipSoft;
			out.k2 = type == PhaseWarp::Fold ? v : 0.5 * v;
		}
		break;
	case PhaseWarp::Quantize: out.k = std::exp2(11.0 - 9.0 * a); break;     // steps in a cycle, 2048 .. 4
	case PhaseWarp::PhaseDist: out.k = 0.5 - 0.45 * a; break;              // where the cycle's half is reached
	case PhaseWarp::Sync:
		out.k = 1.0 + 7.0 * a;                                             // the read runs this many times faster, restarting each cycle (the voice's edge path: see fm_edge_warps.h)
		out.k2 = 0.5 * v;                                                  // and starts each restart this far into the cycle
		break;
	case PhaseWarp::Flip: out.k = 1.0 - a; break;                           // where the polarity turns over
	case PhaseWarp::None:
	case PhaseWarp::FoldBiased:
	case PhaseWarp::ClipSoft:
	case PhaseWarp::SyncWindowLong: break;
	}
	return out;
}

/// A read at 1 is a read at 0: the cycle's end held there.
[[nodiscard]] inline double wrappedEnd(double q) noexcept { return q < 1.0 ? q : 0.0; }

template <PhaseWarp W>
[[nodiscard]] inline Warped apply(const Prepared& w, double p) noexcept {
	if constexpr (W == PhaseWarp::Bend) {
		const double x = 2.0 * p - 1.0;
		const double y = rationalBend(std::abs(x), w.k);
		return { wrappedEnd(0.5 + 0.5 * std::copysign(y, x)), 1.0f };
	}
	else if constexpr (W == PhaseWarp::Asym) {
		return { wrappedEnd(rationalBend(p, w.k)), 1.0f };
	}
	else if constexpr (W == PhaseWarp::PulseWidth) {
		return { wrappedEnd(p * w.k), 1.0f };
	}
	else if constexpr (W == PhaseWarp::SyncWindow || W == PhaseWarp::SyncWindowLong || W == PhaseWarp::Filter) {
		const double q = p * w.k;
		// SYNC WINDOW: the last eighth of the cycle tapers to the reset. FILTER: the whole cycle decays to it, a resonance at the ratio.
		const double shape = W == PhaseWarp::SyncWindow ? std::min(1.0, (1.0 - p) * 8.0) : W == PhaseWarp::SyncWindowLong ? std::min(1.0, (1.0 - p) * w.k2) : 1.0 - p;
		return { q - std::floor(q), static_cast<float>(1.0 - w.window * (1.0 - shape)) };
	}
	else if constexpr (W == PhaseWarp::Mirror) {
		return { wrappedEnd(1.0 - std::abs(1.0 - 2.0 * rationalBend(p, w.k))), 1.0f };
	}
	else if constexpr (W == PhaseWarp::Clip) {
		return { wrappedEnd(std::clamp(0.5 + (p - 0.5) * w.k, 0.0, 1.0)), 1.0f };
	}
	else if constexpr (W == PhaseWarp::ClipSoft) {
		// THE KNEE: the read about the middle, driven, then held at the range's ends through a quadratic knee of half-width k2 (a knee of 0 is the plain clamp: the same arithmetic, which is why the plain one stays its own case).
		const double x = (p - 0.5) * w.k;
		const double ax = std::abs(x);
		const double t = std::min(std::max(ax - (0.5 - w.k2), 0.0), 2.0 * w.k2);
		const double y = w.k2 > 0.0 ? std::min(ax - t * t / (4.0 * w.k2), 0.5) : std::min(ax, 0.5); // `prepare` makes this case only for a knee above 0; the guard keeps a knee of 0 the plain clamp
		return { wrappedEnd(0.5 + std::copysign(y, x)), 1.0f };
	}
	else if constexpr (W == PhaseWarp::Fold || W == PhaseWarp::FoldBiased) {
		// the driven read turns back at each end instead of stopping there; the biased one is offset first
		double x = W == PhaseWarp::FoldBiased ? (2.0 * p - 1.0) * w.k + (1.0 + w.k2) : (2.0 * p - 1.0) * w.k + 1.0;
		x -= 4.0 * std::floor(x * 0.25);
		x = (x < 2.0 ? x : 4.0 - x) - 1.0;
		return { wrappedEnd(0.5 + 0.5 * x), 1.0f };
	}
	else if constexpr (W == PhaseWarp::Quantize) {
		return { wrappedEnd(std::floor(p * w.k) / w.k), 1.0f };
	}
	else if constexpr (W == PhaseWarp::PhaseDist) {
		// two straight pieces: the first half of the cycle read by `k` of the period, the second half by the rest
		return { wrappedEnd(p < w.k ? 0.5 * p / w.k : 0.5 + 0.5 * (p - w.k) / (1.0 - w.k)), 1.0f };
	}
	else {
		return { p, 1.0f };
	}
}

// FORCED INLINE: with the variation cases the switch is larger, and the compiler otherwise stops inlining it into the slot loops, which would cost every warp a call per sample.
[[nodiscard]] FEATHERS_ALWAYS_INLINE Warped apply(const Prepared& w, double p) noexcept {
	switch (w.type) {
	case PhaseWarp::Bend: return apply<PhaseWarp::Bend>(w, p);
	case PhaseWarp::Asym: return apply<PhaseWarp::Asym>(w, p);
	case PhaseWarp::PulseWidth: return apply<PhaseWarp::PulseWidth>(w, p);
	case PhaseWarp::SyncWindow: return apply<PhaseWarp::SyncWindow>(w, p);
	case PhaseWarp::Mirror: return apply<PhaseWarp::Mirror>(w, p);
	case PhaseWarp::Filter: return apply<PhaseWarp::Filter>(w, p);
	case PhaseWarp::Clip: return apply<PhaseWarp::Clip>(w, p);
	case PhaseWarp::Fold: return apply<PhaseWarp::Fold>(w, p);
	case PhaseWarp::FoldBiased: return apply<PhaseWarp::FoldBiased>(w, p);
	case PhaseWarp::ClipSoft: return apply<PhaseWarp::ClipSoft>(w, p);
	case PhaseWarp::SyncWindowLong: return apply<PhaseWarp::SyncWindowLong>(w, p);
	case PhaseWarp::Quantize: return apply<PhaseWarp::Quantize>(w, p);
	case PhaseWarp::PhaseDist: return apply<PhaseWarp::PhaseDist>(w, p);
	// THE TWO EDGE WARPS ARE NOT PHASE MAPS HERE: the voice does them on the master phase, per sample, with a band-limited step (fm_edge_warps.h; a picture reads them through `fmedge::applyAll`).
	case PhaseWarp::Sync:
	case PhaseWarp::Flip: break;
	case PhaseWarp::None: break;
	}
	return { p, 1.0f };
}

[[nodiscard]] inline double speedUp(PhaseWarp type, float amount, float var) noexcept {
	const Prepared w = prepare(type, amount, var);
	if (w.type == PhaseWarp::Mirror) {
		return 2.0 * std::max(w.k, 1.0 / w.k);
	}
	if (w.type == PhaseWarp::Quantize) {
		return 1.0; // a staircase: flat between its jumps, which no slower read would soften
	}
	if (w.type == PhaseWarp::PhaseDist) {
		return 0.5 / w.k;
	}
	return w.k; // every other type's steepest slope is its own constant (1 where it is the identity)
}

} // namespace feathers::fmwarp
