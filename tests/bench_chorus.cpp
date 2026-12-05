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


// THE CHORUS BENCHMARK — what one device costs per sample, stereo, at 48 kHz in 256-sample blocks, with the sweep running (Drift, Depth 0.8, Feedback 0.3,
// Mono safe on, the wet's tone on: every branch taken). NOT A TEST: it asserts nothing and ctest never runs it (bench_phaser's posture).
//
// THE ROWS: the bus device in each mode, and Poly at 1, 8 and 16 sounding notes, which is that many instances each running its own chorus over its own copy of
// the block (the host's fan-out cost is the instances plus a few multiplies a note for the shares). The rows ALTERNATE inside each repetition and the repetitions
// rotate the order, because this is a shared host whose load swings (memory: benchmarking on a shared host): take the medians, and re-run rather than quote a
// number from another day. The load average is printed at the start and the end. "ns/sample" is per STEREO sample frame.

#include "fx/chorus/chorus_types.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <memory>
#include <new>
#include <string>
#include <vector>

namespace {

namespace ch = feathers::fx::chorus;

volatile float g_sink = 0.0f;

double load() {
	std::ifstream f("/proc/loadavg");
	double one = 0.0;
	f >> one;
	return one;
}

struct Row {
	const char* name;
	ch::Mode mode;
	int voices;
	int instances;
};

/// ns per stereo sample frame for `row`, over about three seconds of audio per instance count.
double nsPerSample(const Row& row) {
	constexpr int kBlock = 256;
	constexpr int kBlocks = 48000 * 3 / kBlock;
	const auto& ops = ch::kAudioOps;
	ch::Settings s;
	s.mode = row.mode;
	s.voices = row.voices;
	s.shape = ch::Shape::Drift;
	s.depth = 0.8f;
	s.feedback = 0.3f;
	s.monoSafeOn = true;
	s.hpLog2 = 7.0f;
	s.lpLog2 = 13.0f;
	s.poly = row.instances > 1;
	const ch::Row fields = ch::rowOf(s);
	std::vector<std::unique_ptr<std::byte[]>> storage;
	for (int i = 0; i < row.instances; ++i) {
		storage.push_back(std::make_unique<std::byte[]>(ops.stateBytes + ops.stateAlign));
		void* p = storage.back().get();
		std::size_t space = ops.stateBytes + ops.stateAlign;
		p = std::align(ops.stateAlign, ops.stateBytes, p, space);
		ops.construct(p);
		ops.prepare(p, 48000.0, kBlock);
		ops.setFields(p, fields.data(), fields.size());
		feathers::device::NoteContext note;
		note.pitchSemitones = static_cast<float>(48 + 3 * i);
		note.gate = true;
		ops.setNoteContext(p, note);
	}
	const auto at = [&](int i) {
		void* p = storage[static_cast<size_t>(i)].get();
		std::size_t space = ops.stateBytes + ops.stateAlign;
		return std::align(ops.stateAlign, ops.stateBytes, p, space);
	};
	std::vector<float> l(kBlock);
	std::vector<float> r(kBlock);
	const auto fill = [&](int block) {
		for (int i = 0; i < kBlock; ++i) {
			const float x = std::sin(0.031f * static_cast<float>(block * kBlock + i)) * 0.5f;
			l[static_cast<size_t>(i)] = x;
			r[static_cast<size_t>(i)] = 0.8f * x;
		}
	};
	for (int b = 0; b < 40; ++b) {
		for (int i = 0; i < row.instances; ++i) {
			fill(b);
			ops.processStereo(at(i), l.data(), r.data(), kBlock);
		}
	}
	const auto t0 = std::chrono::steady_clock::now();
	for (int b = 0; b < kBlocks; ++b) {
		for (int i = 0; i < row.instances; ++i) {
			fill(b);
			ops.processStereo(at(i), l.data(), r.data(), kBlock);
			g_sink = g_sink + l[0];
		}
	}
	const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
	for (int i = 0; i < row.instances; ++i) {
		ops.destruct(at(i));
	}
	return seconds * 1.0e9 / (static_cast<double>(kBlocks) * kBlock);
}

} // namespace

int main() {
	const std::array<Row, 7> rows { {
	    { "bus Chorus (2 taps)", ch::Mode::Chorus, 0, 1 },
	    { "bus Ensemble (6 taps)", ch::Mode::Ensemble, 4, 1 },
	    { "bus Wide", ch::Mode::Wide, 0, 1 },
	    { "Poly Chorus x1", ch::Mode::Chorus, 0, 1 },
	    { "Poly Chorus x8 notes", ch::Mode::Chorus, 0, 8 },
	    { "Poly Chorus x16 notes", ch::Mode::Chorus, 0, 16 },
	    { "Poly Ensemble x16 notes", ch::Mode::Ensemble, 4, 16 },
	} };
	constexpr int kReps = 6;
	std::printf("load at start: %.2f\n", load());
	std::vector<std::vector<double>> samples(rows.size());
	for (int rep = 0; rep < kReps; ++rep) {
		for (size_t k = 0; k < rows.size(); ++k) {
			const size_t i = (k + static_cast<size_t>(rep)) % rows.size();
			samples[i].push_back(nsPerSample(rows[i]));
		}
	}
	for (size_t i = 0; i < rows.size(); ++i) {
		std::sort(samples[i].begin(), samples[i].end());
		const double median = samples[i][samples[i].size() / 2];
		std::printf("%-26s median %8.1f ns/sample   best %8.1f   (%5.2f%% of a core at 48 kHz)\n", rows[i].name, median, samples[i].front(),
		            median * 48000.0 * 1.0e-7);
	}
	std::printf("load at end:   %.2f\n", load());
	return 0;
}
