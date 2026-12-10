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

// THE COST OF REMOVE FUNDAMENTAL on a Table slot, with and without a warp that acts, in ns per host sample (the minimum over alternated repeats). Run it pinned to one core: `taskset -c 5 bench_wavetable_played`.
// Built against an older voice header it measures the same loops of that voice (the switch's fields are the same).

#include "dsp/basic_shapes.h"
#include "dsp/fm_voice.h"
#include "dsp/wavetable_builtin.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <vector>

using namespace feathers;

namespace {

double run(bool warp, bool remove, int blocks) {
	fmx::Controls c;
	for (fmx::SlotControls& s : c.slot) {
		s.kind = fmx::Kind::Off;
		s.level = 0.0f;
	}
	fmx::SlotControls& a = c.slot[0];
	a.level = 1.0f;
	a.kind = fmx::Kind::Table;
	a.table = wavetable::builtinSet(0);
	a.tableSerial = a.table->buildSerial();
	a.position = 0.33f;
	a.removeFundamental = remove;
	if (warp) {
		a.warp[0] = { fmwarp::PhaseWarp::Fold, 0.5f, 0.0f };
	}
	fmx::Voice v;
	v.setSampleRate(48000.0);
	v.reset();
	v.setControls(c);
	v.noteOn(220.0, 7);
	std::vector<float> out(fmx::kMaxHost);
	for (int i = 0; i < 300; ++i) {
		v.renderMono(out.data(), fmx::kMaxHost);
	}
	const auto t0 = std::chrono::steady_clock::now();
	for (int i = 0; i < blocks; ++i) {
		v.renderMono(out.data(), fmx::kMaxHost);
	}
	return std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count() / (static_cast<double>(blocks) * fmx::kMaxHost);
}

} // namespace

int main() {
	wavetable::ensureBuiltins();
	warmShapeTables();
	double best[4] = { 1e9, 1e9, 1e9, 1e9 };
	for (int rep = 0; rep < 24; ++rep) {
		best[0] = std::min(best[0], run(false, false, 6000));
		best[1] = std::min(best[1], run(false, true, 6000));
		best[2] = std::min(best[2], run(true, false, 6000));
		best[3] = std::min(best[3], run(true, true, 6000));
	}
	std::printf("ns per host sample, min of 24: no warp off %.2f on %.2f | Fold 0.5 off %.2f on %.2f\n", best[0], best[1], best[2], best[3]);
	return 0;
}
