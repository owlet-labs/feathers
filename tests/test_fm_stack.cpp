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

// THE PER-SLOT STACK IN THE VOICE (parts of one slot: a count, a detune fan, a spread), asserted by value against independent restatements: separate single-part voices, summed.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "dsp/fm_voice.h"
#include "dsp/wavetable.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace {

using namespace feathers;

constexpr double kRate = 48000.0;
constexpr double kGolden = 0.6180339887498949;

std::vector<float> render(const fmx::Controls& c, double hz, int host, int cut = 32, bool aligned = false) {
	fmx::Voice v;
	v.setSampleRate(kRate);
	v.setControls(c);
	v.setPartsAlignedForTest(aligned);
	v.noteOn(hz, 7);
	std::vector<float> out(static_cast<size_t>(host));
	for (int at = 0; at < host; at += cut) {
		v.renderMono(out.data() + at, std::min(cut, host - at));
	}
	return out;
}

/// ONE SLOT, kind and shape as the case needs; `parts`, `detune` as given.
fmx::Controls stackOf(fmx::Kind kind, int parts, float detuneCents, const TableSet* table = nullptr) {
	fmx::Controls c;
	fmx::SlotControls& s = c.slot[0];
	s.kind = kind;
	s.shapes = { 0.0f, 0.0f, 1.0f, 0.0f };
	s.level = 1.0f;
	s.phaseTurns = 0.125f;
	s.octave = -1;
	s.parts = parts;
	s.detuneCents = detuneCents;
	if (table != nullptr) {
		s.table = table;
		s.tableSerial = table->buildSerial();
		s.position = 0.4f;
	}
	c.slot[1].level = 0.0f;
	return c;
}

/// THE RESTATEMENT: S separate single-part voices, part p at the fan's detune (a pitch offset in semitones) and at the golden-ratio start phase, summed and scaled 1/sqrt(S).
std::vector<float> restated(const fmx::Controls& c, double hz, int host) {
	const int S = c.slot[0].parts;
	std::vector<double> sum(static_cast<size_t>(host), 0.0);
	for (int p = 0; p < S; ++p) {
		fmx::Controls one = c;
		one.slot[0].parts = 1;
		const double fan = S <= 1 ? 0.0 : static_cast<double>(p) / static_cast<double>(S - 1) - 0.5;
		one.slot[0].coarseSemitones += static_cast<float>(fan * static_cast<double>(c.slot[0].detuneCents) / 100.0);
		one.slot[0].phaseTurns = static_cast<float>(static_cast<double>(c.slot[0].phaseTurns) + (p == 0 ? 0.0 : static_cast<double>(p) * kGolden));
		one.slot[0].detuneCents = 0.0f;
		if (c.slot[0].kind == fmx::Kind::Sub) {
			// A Sub is a sine an octave below (octave -1 here): the same as a Basic sine with its pitch in Coarse.
			one.slot[0].kind = fmx::Kind::Basic;
			one.slot[0].shapes = { 1.0f, 0.0f, 0.0f, 0.0f };
			one.slot[0].coarseSemitones += 12.0f * static_cast<float>(c.slot[0].octave);
		}
		const std::vector<float> y = render(one, hz, host);
		for (size_t i = 0; i < y.size(); ++i) {
			sum[i] += static_cast<double>(y[i]);
		}
	}
	std::vector<float> out(static_cast<size_t>(host));
	for (size_t i = 0; i < out.size(); ++i) {
		out[i] = static_cast<float>(sum[i] / std::sqrt(static_cast<double>(S)));
	}
	return out;
}

double maxDiff(const std::vector<float>& a, const std::vector<float>& b, size_t from = 0) {
	REQUIRE(a.size() == b.size());
	double d = 0.0;
	for (size_t i = from; i < a.size(); ++i) {
		d = std::max(d, std::fabs(static_cast<double>(a[i]) - static_cast<double>(b[i])));
	}
	return d;
}

double peak(const std::vector<float>& x) {
	double p = 0.0;
	for (float v : x) {
		p = std::max(p, std::fabs(static_cast<double>(v)));
	}
	return p;
}

} // namespace

TEST_CASE("stack: a slot of S parts is the sum of S single-part voices at the fan's detunes and the golden-ratio start phases, scaled 1/sqrt(S)") {
	for (int S : { 2, 3, 8 }) {
		for (float detune : { 0.0f, 25.0f }) {
			INFO("S ", S, " detune ", detune);
			const fmx::Controls c = stackOf(fmx::Kind::Basic, S, detune);
			fmx::Voice probe;
			probe.setSampleRate(kRate);
			probe.setControls(c);
			probe.noteOn(261.6, 7);
			CHECK(probe.partsForTest(0) == S);
			const std::vector<float> got = render(c, 261.6, 4096), want = restated(c, 261.6, 4096);
			CHECK(maxDiff(got, want, 64) < 3e-4); // the restatement rounds the start phase and the pitch to float: at most about 1e-4 against the table slope
			CHECK(peak(got) > 0.2); // sounding
			// NOT VACUOUS: one part is a different sound (the start phases and the detune make the stack).
			fmx::Controls one = c;
			one.slot[0].parts = 1;
			CHECK(maxDiff(got, render(one, 261.6, 4096), 64) > 0.05);
		}
	}
	// SUB AND TABLE TAKE PARTS TOO.
	{
		const fmx::Controls c = stackOf(fmx::Kind::Sub, 3, 25.0f);
		CHECK(maxDiff(render(c, 261.6, 4096), restated(c, 261.6, 4096), 64) < 3e-4);
	}
	{
		std::vector<float> src(static_cast<size_t>(3) * TableSet::kSourceLength);
		uint32_t z = 99u;
		for (float& x : src) {
			z = z * 1664525u + 1013904223u;
			x = static_cast<float>(static_cast<double>(z >> 8) / 16777216.0 - 0.5);
		}
		const auto set = TableSet::build(src.data(), 3);
		const fmx::Controls c = stackOf(fmx::Kind::Table, 4, 25.0f, set.get());
		CHECK(maxDiff(render(c, 130.8, 4096), restated(c, 130.8, 4096), 64) < 3e-4);
	}
	// NOISE PLAYS ONE PART: uncorrelated copies of noise are one noise.
	{
		fmx::Controls c;
		c.slot[0].kind = fmx::Kind::Noise;
		c.slot[0].level = 1.0f;
		c.slot[0].parts = 5;
		fmx::Voice v;
		v.setSampleRate(kRate);
		v.setControls(c);
		v.noteOn(220.0, 7);
		CHECK(v.partsForTest(0) == 1);
	}
}

TEST_CASE("stack: the result does not depend on the call cut") {
	const fmx::Controls c = stackOf(fmx::Kind::Basic, 5, 18.0f);
	const std::vector<float> whole = render(c, 233.0, 4096, 32);
	for (int cut : { 4, 12, 20 }) {
		CHECK(std::memcmp(whole.data(), render(c, 233.0, 4096, cut).data(), whole.size() * sizeof(float)) == 0);
	}
}

TEST_CASE("stack: moving the detune under a note is smooth: no step beyond the largest step of the steady sound") {
	fmx::Controls c = stackOf(fmx::Kind::Basic, 4, 0.0f);
	c.slot[0].shapes = { 1.0f, 0.0f, 0.0f, 0.0f }; // a sine, so every part is smooth
	fmx::Voice v;
	v.setSampleRate(kRate);
	v.setControls(c);
	v.noteOn(300.0, 7);
	std::vector<float> out(8192);
	for (int at = 0; at < 8192; at += 32) {
		if (at == 4096) {
			c.slot[0].detuneCents = 50.0f;
			v.setControls(c);
		}
		v.renderMono(out.data() + at, 32);
	}
	double steady = 0.0, moving = 0.0;
	for (size_t i = 2049; i < 4096; ++i) {
		steady = std::max(steady, std::fabs(static_cast<double>(out[i]) - static_cast<double>(out[i - 1])));
	}
	for (size_t i = 4097; i < 6200; ++i) {
		moving = std::max(moving, std::fabs(static_cast<double>(out[i]) - static_cast<double>(out[i - 1])));
	}
	CHECK(moving < steady * 1.15 + 1e-3);
	// AND THE DETUNE IS HEARD: after the ramp the sound is not what it was.
	CHECK(std::fabs(static_cast<double>(peak(std::vector<float>(out.begin() + 7000, out.end()))) - peak(std::vector<float>(out.begin() + 3000, out.begin() + 4096))) > 0.0);
}

namespace {

/// THE SYNTH'S OWN STACK LAW, restated from plugin/synth.cpp (`fanPosition`, `aimStackPans` and `stackPanGains`): fan = part / (count - 1) - 1/2; pan = sign x 2 x fan x Spread, the sign alternating (minus when the
/// part's distance from the fan's edge is odd); the ear gains a balance law, the near ear at 1 and the far one at 1 - |pan|.
void synthLaw(int part, int count, double spread, double& left, double& right) {
	const double fan = count <= 1 ? 0.0 : static_cast<double>(part) / static_cast<double>(count - 1) - 0.5;
	const int fromEdge = std::min(part, count - 1 - part);
	const double sign = (fromEdge & 1) != 0 ? -1.0 : 1.0;
	const double pan = sign * 2.0 * fan * spread;
	left = std::min(1.0, 1.0 - pan);
	right = std::min(1.0, 1.0 + pan);
}

struct Stereo {
	std::vector<float> left, right;
};

Stereo renderStereo(const fmx::Controls& c, double hz, int host) {
	fmx::Voice v;
	v.setSampleRate(kRate);
	v.setControls(c);
	v.noteOn(hz, 7);
	Stereo s { std::vector<float>(static_cast<size_t>(host)), std::vector<float>(static_cast<size_t>(host)) };
	for (int at = 0; at < host; at += 32) {
		v.renderStereo(s.left.data() + at, s.right.data() + at, std::min(32, host - at));
	}
	return s;
}

/// THE RESTATEMENT with pans: the same single-part voices, each part into the left by its gain and into the right by its own.
Stereo restatedStereo(const fmx::Controls& c, double hz, int host, bool fold = false) {
	const int S = c.slot[0].parts;
	std::vector<double> l(static_cast<size_t>(host), 0.0), r(static_cast<size_t>(host), 0.0);
	for (int p = 0; p < S; ++p) {
		fmx::Controls one = c;
		one.slot[0].parts = 1;
		const double fan = S <= 1 ? 0.0 : static_cast<double>(p) / static_cast<double>(S - 1) - 0.5;
		one.slot[0].coarseSemitones += static_cast<float>(fan * static_cast<double>(c.slot[0].detuneCents) / 100.0);
		one.slot[0].phaseTurns = static_cast<float>(static_cast<double>(c.slot[0].phaseTurns) + (p == 0 ? 0.0 : static_cast<double>(p) * kGolden));
		one.slot[0].detuneCents = 0.0f;
		one.slot[0].spread = 0.0f;
		const std::vector<float> y = render(one, hz, host);
		double gl, gr;
		synthLaw(p, S, static_cast<double>(c.slot[0].spread), gl, gr);
		for (size_t i = 0; i < y.size(); ++i) {
			l[i] += static_cast<double>(y[i]) * (fold ? 0.5 * (gl + gr) : gl);
			r[i] += static_cast<double>(y[i]) * (fold ? 0.5 * (gl + gr) : gr);
		}
	}
	Stereo s { std::vector<float>(static_cast<size_t>(host)), std::vector<float>(static_cast<size_t>(host)) };
	for (size_t i = 0; i < s.left.size(); ++i) {
		s.left[i] = static_cast<float>(l[i] / std::sqrt(static_cast<double>(S)));
		s.right[i] = static_cast<float>(r[i] / std::sqrt(static_cast<double>(S)));
	}
	return s;
}

} // namespace

TEST_CASE("stack: Spread pans the parts as the synth's own stack does: left and right are the parts' sums at the law's ear gains") {
	for (int S : { 2, 3, 4, 5 }) {
		for (float spread : { 0.5f, 1.0f }) {
			INFO("S ", S, " spread ", spread);
			fmx::Controls c = stackOf(fmx::Kind::Basic, S, 20.0f);
			c.slot[0].spread = spread;
			const Stereo got = renderStereo(c, 261.6, 4096), want = restatedStereo(c, 261.6, 4096);
			CHECK(maxDiff(got.left, want.left, 64) < 3e-4);
			CHECK(maxDiff(got.right, want.right, 64) < 3e-4);
			CHECK(maxDiff(got.left, got.right, 64) > 0.02); // the ears differ (the check above is not on a pan that is not there)
		}
	}
	// THE LAW ITSELF, against the synth's: a stack of 3 at full spread: parts at fan -1/2, 0, +1/2 with pans (sign, 0, sign) = (+1, 0, +1)... part 0 and 2 are both at the edge (distance 0, even): pans +2 x -1/2 = -1 and +1.
	double l0, r0, l1, r1, l2, r2;
	synthLaw(0, 3, 1.0, l0, r0);
	synthLaw(1, 3, 1.0, l1, r1);
	synthLaw(2, 3, 1.0, l2, r2);
	CHECK(l0 == 1.0);
	CHECK(r0 == 0.0);
	CHECK(l1 == 1.0);
	CHECK(r1 == 1.0);
	CHECK(l2 == 0.0);
	CHECK(r2 == 1.0);
}

TEST_CASE("stack: Spread 0 is the unpanned stack to the bit, in stereo and in mono; a mono call folds the ears by their mean") {
	const fmx::Controls plain = stackOf(fmx::Kind::Basic, 4, 20.0f);
	const std::vector<float> mono = render(plain, 261.6, 4096);
	const Stereo two = renderStereo(plain, 261.6, 4096);
	CHECK(std::memcmp(mono.data(), two.left.data(), mono.size() * sizeof(float)) == 0);
	CHECK(std::memcmp(mono.data(), two.right.data(), mono.size() * sizeof(float)) == 0);
	// THE MONO FOLD: a mono call hears each part at the mean of its two ear gains (1 - |pan| / 2), so a mono render is the restatement with that gain, and the same signal as (left + right) / 2 of the stereo render.
	fmx::Controls spread = plain;
	spread.slot[0].spread = 0.8f;
	const std::vector<float> folded = render(spread, 261.6, 4096);
	const Stereo want = restatedStereo(spread, 261.6, 4096, true);
	CHECK(maxDiff(folded, want.left, 64) < 3e-4);
	const Stereo ears = renderStereo(spread, 261.6, 4096);
	std::vector<float> meanOfEars(folded.size());
	for (size_t i = 0; i < meanOfEars.size(); ++i) {
		meanOfEars[i] = 0.5f * (ears.left[i] + ears.right[i]);
	}
	CHECK(maxDiff(folded, meanOfEars, 64) < 3e-4);
	CHECK(maxDiff(folded, mono, 64) > 0.01); // the fold is not the unpanned stack
}
