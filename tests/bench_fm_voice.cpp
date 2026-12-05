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

// THE FM VOICE'S OWN COST, per slot: ns per host sample for one voice (mono, 16-sample calls, as the synth makes them) in the configurations that decide where the time goes. Cases alternate round by round
// and the median is printed (a shared host swings within a run). Not a test: run it by hand, on a quiet host.

#include "dsp/fm_voice.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <string>
#include <vector>

namespace {

using namespace feathers;

struct Case {
	const char* name;
	fmx::Controls c;
};

double nsPerSample(const fmx::Controls& c, int blocks, int call = 16) {
	fmx::Voice v;
	v.setSampleRate(48000.0);
	v.setControls(c);
	v.noteOn(220.0, 7);
	std::vector<float> out(32);
	for (int i = 0; i < 200; ++i) {
		v.renderMono(out.data(), call);
	}
	float sink = 0.0f;
	const auto t0 = std::chrono::steady_clock::now();
	for (int b = 0; b < blocks; ++b) {
		v.renderMono(out.data(), call);
		sink += out[0];
	}
	const auto t1 = std::chrono::steady_clock::now();
	if (sink == 1234.5f) {
		std::printf("!");
	}
	return std::chrono::duration<double, std::nano>(t1 - t0).count() / (static_cast<double>(blocks) * static_cast<double>(call));
}

} // namespace

int main() {
	std::vector<Case> cases;
	{
		fmx::Controls c;
		cases.push_back({ "A sine alone", c });
	}
	{
		fmx::Controls c;
		c.slot[0].shapes = { 0.25f, 0.25f, 0.25f, 0.25f };
		cases.push_back({ "A all four shapes", c });
	}
	{
		fmx::Controls c;
		c.slot[1].level = 0.5f;
		cases.push_back({ "A + B in the mix", c });
	}
	{
		fmx::Controls c;
		c.slot[1].coarseSemitones = 7.0f;
		c.route[0].fm = 0.6f;
		cases.push_back({ "A saw-less, FM from B (typical)", c });
	}
	{
		fmx::Controls c;
		c.slot[2].level = 0.3f;
		cases.push_back({ "A + noise in the mix", c });
	}
	{
		fmx::Controls c;
		c.slot[3].level = 0.3f;
		cases.push_back({ "A + sub in the mix", c });
	}
	{
		fmx::Controls c;
		c.slot[0].shapes = { 1.0f, 1.0f, 1.0f, 1.0f };
		c.slot[1].shapes = { 1.0f, 1.0f, 1.0f, 1.0f };
		c.slot[1].level = 0.5f;
		c.slot[1].coarseSemitones = 7.0f;
		c.slot[2].level = 0.1f;
		c.slot[3].level = 0.3f;
		c.route[0].fm = 0.6f;
		c.route[1].fm = 0.1f;
		c.route[2].fm = 0.2f;
		c.route[0].am = 0.3f;
		c.route[0].ring = 0.3f;
		cases.push_back({ "everything on", c });
	}
	std::vector<std::vector<double>> runs(cases.size());
	for (int round = 0; round < 15; ++round) {
		for (size_t i = 0; i < cases.size(); ++i) {
			runs[i].push_back(nsPerSample(cases[i].c, 8000));
		}
	}
	for (size_t i = 0; i < cases.size(); ++i) {
		std::sort(runs[i].begin(), runs[i].end());
		std::printf("%-34s median %6.1f ns/sample  (min %.1f, max %.1f)\n", cases[i].name, runs[i][runs[i].size() / 2], runs[i].front(), runs[i].back());
	}
	return 0;
}