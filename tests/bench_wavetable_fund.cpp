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

// THE COST OF A TABLE SLOT, with Remove Fundamental off and on, and of the Oscillator's own slot, in ns per host sample (the minimum over alternated repeats). Run it pinned to one core on a quiet host:
// `taskset -c 3 bench_wavetable_fund`. Compiled with -DBENCH_WITHOUT_SWITCH against an older voice header it measures the same loops without the switch (the off path's cost before it existed).

#include "dsp/basic_shapes.h"
#include "dsp/fm_voice.h"
#include "dsp/wavetable_builtin.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <vector>

using namespace feathers;

namespace {

double run(int kind, bool remove, bool norm, int pairsOf) {
	fmx::Controls c;
	for (fmx::SlotControls& s : c.slot) {
		s.kind = fmx::Kind::Off;
		s.level = 0.0f;
	}
	fmx::SlotControls& a = c.slot[0];
	a.level = 1.0f;
	if (kind == 0) {
		a.kind = fmx::Kind::Basic;
		a.shapes = { 0.5f, 0.0f, 0.5f, 0.0f };
	}
	else {
		a.kind = fmx::Kind::Table;
		a.table = wavetable::builtinSet(4);
		a.tableSerial = a.table->buildSerial();
		a.position = 0.37f;
#ifndef BENCH_WITHOUT_SWITCH
		a.removeFundamental = remove;
		a.frameNormalize = norm;
#else
		(void)remove;
		(void)norm;
#endif
	}
	fmx::Voice v;
	v.setSampleRate(48000.0);
	v.reset();
	v.setControls(c);
	v.noteOn(220.0, 7);
	std::vector<float> out(fmx::kMaxHost);
	for (int i = 0; i < 200; ++i) {
		v.renderMono(out.data(), fmx::kMaxHost);
	}
	const auto t0 = std::chrono::steady_clock::now();
	for (int i = 0; i < pairsOf; ++i) {
		v.renderMono(out.data(), fmx::kMaxHost);
	}
	return std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count() / (static_cast<double>(pairsOf) * fmx::kMaxHost);
}

} // namespace

int main() {
	wavetable::ensureBuiltins();
	warmShapeTables();
	constexpr int kPairs = 24, kBlocks = 6000;
	double best[5] = { 1e9, 1e9, 1e9, 1e9, 1e9 };
	for (int rep = 0; rep < kPairs; ++rep) {
		best[0] = std::min(best[0], run(0, false, false, kBlocks));
		best[1] = std::min(best[1], run(1, false, false, kBlocks));
#ifndef BENCH_WITHOUT_SWITCH
		best[2] = std::min(best[2], run(1, true, false, kBlocks));
		best[3] = std::min(best[3], run(1, false, true, kBlocks));
		best[4] = std::min(best[4], run(1, true, true, kBlocks));
#endif
	}
	std::printf("ns per host sample (4 inner samples), minimum of %d alternated repeats: Basic slot %.2f; Table slot, both switches off %.2f; remove fundamental on %.2f; frame normalize on %.2f; both on %.2f\n", kPairs, best[0], best[1], best[2], best[3], best[4]);
	return 0;
}
