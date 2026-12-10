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

// THE FM VOICE'S COST ON A CI RUNNER, REPORT ONLY: ns per frame for one voice (stereo render, 16-sample calls, under the kernel's 32-sample bound) in six configurations, the minimum of 21 repeats with the case
// order rotated at each repeat, and a markdown table on stdout whose ratios are taken within this run. It asserts nothing and always exits 0; it stops by itself when its own 45 s budget runs out and says so.
// Portable by construction: std::chrono::steady_clock only, no counters, no pinning, nothing platform-specific.

#include "dsp/basic_shapes.h"
#include "dsp/fm_voice.h"
#include "dsp/wavetable_builtin.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <string>
#include <vector>

using namespace feathers;

namespace {

constexpr int kCall = 16;       // host samples per call
constexpr int kBlocks = 12000;  // calls per timed run
constexpr int kWarmBlocks = 600;
constexpr int kRepeats = 21;
constexpr double kBudgetSeconds = 45.0;

struct Case {
	std::string name;
	fmx::Controls controls;
};

volatile float gSink = 0.0f; // keeps the renders observable

fmx::Controls baseControls() {
	fmx::Controls c;
	c.slot[0].level = 0.8f;
	c.master = 1.0f;
	return c;
}

void makeTable(fmx::SlotControls& s) {
	s.kind = fmx::Kind::Table;
	s.table = wavetable::builtinSet(0);
	s.tableSerial = s.table != nullptr ? s.table->buildSerial() : 0;
	s.position = 0.3f;
}

std::vector<Case> makeCases() {
	std::vector<Case> cases;
	{
		Case c { "plain Basic slot", baseControls() };
		cases.push_back(c);
	}
	{
		Case c { "Table slot", baseControls() };
		makeTable(c.controls.slot[0]);
		cases.push_back(c);
	}
	{
		Case c { "Table + Fold warp", baseControls() };
		makeTable(c.controls.slot[0]);
		c.controls.slot[0].warp[0] = { fmwarp::PhaseWarp::Fold, 0.5f, 0.0f };
		cases.push_back(c);
	}
	{
		Case c { "Table + Fold + hard sync", baseControls() };
		makeTable(c.controls.slot[0]);
		c.controls.slot[0].warp[0] = { fmwarp::PhaseWarp::Fold, 0.5f, 0.0f };
		c.controls.slot[0].warp[1] = { fmwarp::PhaseWarp::Sync, 0.4f, 0.0f };
		cases.push_back(c);
	}
	{
		Case c { "stack of 3 with Spread", baseControls() };
		c.controls.slot[0].parts = 3;
		c.controls.slot[0].detuneCents = 20.0f;
		c.controls.slot[0].spread = 0.7f;
		cases.push_back(c);
	}
	{
		Case c { "Table, ear-apart Position", baseControls() };
		makeTable(c.controls.slot[0]);
		c.controls.slot[0].right.position = 0.7f;
		cases.push_back(c);
	}
	return cases;
}

/// ONE TIMED RUN: ns per frame.
double timeCase(const fmx::Controls& controls) {
	fmx::Voice v;
	v.setSampleRate(48000.0);
	v.setControls(controls);
	v.noteOn(220.0, 7);
	std::vector<float> left(static_cast<size_t>(kCall));
	std::vector<float> right(static_cast<size_t>(kCall));
	for (int i = 0; i < kWarmBlocks; ++i) {
		v.renderStereo(left.data(), right.data(), kCall);
	}
	float sink = 0.0f;
	const std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
	for (int b = 0; b < kBlocks; ++b) {
		v.renderStereo(left.data(), right.data(), kCall);
		sink += left[0] + right[1];
	}
	const std::chrono::steady_clock::time_point t1 = std::chrono::steady_clock::now();
	gSink = gSink + sink;
	const double ns = std::chrono::duration<double, std::nano>(t1 - t0).count();
	return ns / (static_cast<double>(kBlocks) * static_cast<double>(kCall));
}

const char* compilerName() {
#if defined(__clang__)
	return "clang " __clang_version__;
#elif defined(_MSC_VER)
	return "MSVC";
#elif defined(__GNUC__)
	return "gcc " __VERSION__;
#else
	return "unknown compiler";
#endif
}

const char* architectureName() {
#if defined(__x86_64__) || defined(_M_X64)
	return "x86_64";
#elif defined(__aarch64__) || defined(_M_ARM64)
	return "arm64";
#else
	return "other";
#endif
}

const char* buildTypeName() {
#if defined(NDEBUG)
	return "Release (NDEBUG)";
#else
	return "Debug (no NDEBUG)";
#endif
}

} // namespace

int main() {
	wavetable::ensureBuiltins();
	warmShapeTables();
	const std::vector<Case> cases = makeCases();
	const size_t n = cases.size();
	std::vector<double> best(n, 1e300);
	std::vector<bool> seen(n, false);
	const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
	int repeats = 0;
	bool partial = false;
	for (int rep = 0; rep < kRepeats; ++rep) {
		for (size_t k = 0; k < n; ++k) {
			const size_t i = (k + static_cast<size_t>(rep)) % n; // the order rotates every repeat
			const double ns = timeCase(cases[i].controls);
			if (ns < best[i]) {
				best[i] = ns;
			}
			seen[i] = true;
		}
		++repeats;
		if (std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() > kBudgetSeconds) {
			partial = rep + 1 < kRepeats;
			break;
		}
	}
	std::printf("FM voice timing: %s, %s, %s; stereo render, %d-sample calls, minimum of %d repeats%s\n\n", compilerName(), architectureName(), buildTypeName(), kCall, repeats, partial ? " (PARTIAL: the 45 s budget ran out)" : "");
	std::printf("| case | ns/frame (min) | ratio to plain |\n|---|---|---|\n");
	for (size_t i = 0; i < n; ++i) {
		if (!seen[i]) {
			std::printf("| %s | not run | |\n", cases[i].name.c_str());
			continue;
		}
		const double ratio = seen[0] && best[0] > 0.0 ? best[i] / best[0] : 0.0;
		std::printf("| %s | %.1f | %.2f |\n", cases[i].name.c_str(), best[i], ratio);
	}
	if (gSink == 1234.5f) {
		std::printf("\n");
	}
	return 0;
}
