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

#pragma once

#include "dsp/basic_shapes.h"
#include "dsp/fm_edge_warps.h"
#include "dsp/fm_phase_warps.h"
#include "dsp/wavetable.h"

#include <algorithm>
#include <array>
#include <cmath>

// **THE FIRST HARMONIC OF ONE WARPED CYCLE, for a picture.** Remove Fundamental takes the note's fundamental out of what the slot plays; a picture of the slot's cycle that wants to show the truth draws the cycle
// less this pair. It is a pure function of the frame pair (position, mip), the slot's two warps and the frame levelling, evaluated by a 1024-point sum over the master phase (the same read the voice makes:
// the edge warps on the master phase, the phase warps bending what that made, the two frames' rows read linearly and crossfaded with the levelling gains as the weights, the warps' gain). It allocates
// nothing: the cosine and sine tables are the caller's scratch, filled on first use. Message thread (or anywhere: it has no state but the scratch). Where a warp makes a jump in the cycle the sum is
// good to about -45 dB at 1024 points (6 dB a doubling); the voice's own estimate is of the samples it plays, which this approximates.

namespace feathers::wavetable {

struct CycleWarp {
	fmwarp::PhaseWarp type = fmwarp::PhaseWarp::None;
	float amount = 0.0f;
	float var = 0.0f;
};

/// x(p) ~ a cos(2 pi p) + b sin(2 pi p): the cycle's first harmonic.
struct FirstHarmonic {
	float a = 0.0f;
	float b = 0.0f;
};

inline constexpr int kFirstHarmonicPoints = 1024;

/// THE CALLER'S SCRATCH: the cosine and sine at the sum's points, built by the first call that is given it.
struct FirstHarmonicScratch {
	std::array<float, kFirstHarmonicPoints> cosAt {};
	std::array<float, kFirstHarmonicPoints> sinAt {};
	bool built = false;
};

[[nodiscard]] inline FirstHarmonic firstHarmonicOfCycle(const TableSet& set, float position, int mip, const std::array<CycleWarp, 2>& warps, bool frameNormalize, FirstHarmonicScratch& scratch) noexcept {
	if (!scratch.built) {
		for (int i = 0; i < kFirstHarmonicPoints; ++i) {
			const double ang = 6.283185307179586 * static_cast<double>(i) / static_cast<double>(kFirstHarmonicPoints);
			scratch.cosAt[static_cast<size_t>(i)] = static_cast<float>(std::cos(ang));
			scratch.sinAt[static_cast<size_t>(i)] = static_cast<float>(std::sin(ang));
		}
		scratch.built = true;
	}
	const int frames = set.frames();
	if (frames < 1) {
		return {};
	}
	const int m = std::clamp(mip, 0, TableSet::kMips - 1);
	int fa = 0;
	float w = 0.0f;
	if (frames > 1) {
		const double at01 = static_cast<double>(std::clamp(position, 0.0f, 1.0f)) * static_cast<double>(frames - 1);
		fa = std::min(static_cast<int>(at01), frames - 2);
		w = static_cast<float>(at01 - static_cast<double>(fa));
	}
	const float* const rowA = set.row(fa, m);
	const float* const rowB = w != 0.0f ? set.row(fa + 1, m) : rowA;
	const int len = TableSet::mipLength(m);
	float weightA = 1.0f - w, weightB = w;
	if (frameNormalize) {
		weightA *= set.frameGain(fa);
		weightB *= w != 0.0f ? set.frameGain(fa + 1) : 0.0f;
	}
	const std::array<fmwarp::Prepared, 2> prepared { fmwarp::prepare(warps[0].type, warps[0].amount, warps[0].var), fmwarp::prepare(warps[1].type, warps[1].amount, warps[1].var) };
	double sa = 0.0, sb = 0.0;
	for (int i = 0; i < kFirstHarmonicPoints; ++i) {
		const fmwarp::Warped r = fmedge::applyAll(prepared, static_cast<double>(i) / static_cast<double>(kFirstHarmonicPoints));
		const float xa = shapes_detail::lerpAt(rowA, len, r.phase);
		const float xb = w != 0.0f ? shapes_detail::lerpAt(rowB, len, r.phase) : 0.0f;
		const double y = static_cast<double>(xa * weightA + xb * weightB) * static_cast<double>(r.gain);
		sa += y * static_cast<double>(scratch.cosAt[static_cast<size_t>(i)]);
		sb += y * static_cast<double>(scratch.sinAt[static_cast<size_t>(i)]);
	}
	return { static_cast<float>(sa * 2.0 / kFirstHarmonicPoints), static_cast<float>(sb * 2.0 / kFirstHarmonicPoints) };
}

} // namespace feathers::wavetable
