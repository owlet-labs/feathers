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

// WHAT AN EFFECT-ONLY CHAIN COSTS IN feathers-chain.clap, PER FRAME (`ChainEffectRig`: Smooth Shaper, Filter, Delay, Reverb,
// a chord played into them). One process, single-threaded: `reps` timed runs of `blocks` host blocks after a warm-up, and
// the fastest run's ns per frame printed with the median. `--hash` prints the FNV-1a of the rig's first 60 blocks instead,
// the pin `test_chain_plugin` asserts. Built from a file that needs nothing newer than the chain plugin itself, so the same
// source times two trees.

#include "chain_effect_rig.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

int main(int argc, char** argv) {
	using feathers::test::ChainEffectRig;
	if (argc > 1 && std::strcmp(argv[1], "--hash") == 0) {
		ChainEffectRig rig;
		std::vector<float> got;
		for (int b = 0; b < 60; ++b) {
			rig.process();
			got.insert(got.end(), rig.l.begin(), rig.l.end());
			got.insert(got.end(), rig.r.begin(), rig.r.end());
		}
		std::printf("hash %llu\n", static_cast<unsigned long long>(feathers::test::fnvOfSamples(got)));
		return 0;
	}
	const int reps = std::max(1, argc > 1 ? std::atoi(argv[1]) : 5);
	const int blocks = std::max(1, argc > 2 ? std::atoi(argv[2]) : 256);
	ChainEffectRig rig;
	for (int b = 0; b < 64; ++b) {
		rig.process();
	}
	std::vector<double> ns;
	for (int r = 0; r < reps; ++r) {
		const auto t0 = std::chrono::steady_clock::now();
		for (int b = 0; b < blocks; ++b) {
			rig.process();
		}
		const auto t1 = std::chrono::steady_clock::now();
		ns.push_back(std::chrono::duration<double, std::nano>(t1 - t0).count() / (static_cast<double>(blocks) * ChainEffectRig::kFrames));
	}
	std::sort(ns.begin(), ns.end());
	std::printf("ns_per_frame min %.2f median %.2f\n", ns.front(), ns[ns.size() / 2]);
	return 0;
}
