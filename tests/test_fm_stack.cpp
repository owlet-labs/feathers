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

// ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------
// THE MEAN OF THE PARTS AS A MODULATOR.

#include "dsp/basic_shapes.h"
#include "dsp/halfband.h"

namespace {

constexpr double kTwoTo64 = 18446744073709551616.0;
uint64_t stepOfCycles(double c) { return static_cast<uint64_t>((c - std::floor(c)) * kTwoTo64); }

/// B (a stack of saws, silent in the mix) modulates A (a sine at the note, one part or `receiverParts`) by `index` cycles: the controls.
fmx::Controls fmPair(int senderParts, float senderDetune, int receiverParts, float receiverDetune, float index) {
	fmx::Controls c;
	c.slot[0].shapes = { 1.0f, 0.0f, 0.0f, 0.0f };
	c.slot[0].level = 1.0f;
	c.slot[0].parts = receiverParts;
	c.slot[0].detuneCents = receiverDetune;
	c.slot[1].shapes = { 0.0f, 0.0f, 1.0f, 0.0f };
	c.slot[1].kind = fmx::Kind::Basic;
	c.slot[1].coarseSemitones = 12.0f; // an octave up
	c.slot[1].level = 0.0f;
	c.slot[1].parts = senderParts;
	c.slot[1].detuneCents = senderDetune;
	c.route[static_cast<size_t>(fmx::routeIndex(0, 1))].fm = index;
	return c;
}

/// THE RESTATEMENT of A's output: the sender's parts (fixed-point phases at the fan's detunes and the golden-ratio starts, the table the kernel chose for the top part, read with the library's own function) averaged,
/// A's parts (sines at their own phases) each moved by index x that mean, summed at 1/sqrt(parts), and run through the voice's own decimator.
std::vector<float> restatedReceiver(const fmx::Controls& c, double hz, int host, int senderMip, bool aligned) {
	const int bs = c.slot[1].parts, as = c.slot[0].parts;
	const double innerRate = kRate * 4.0;
	const feathers::ShapesWeights saw = feathers::normaliseShapes({ 0.0f, 0.0f, 1.0f, 0.0f });
	std::vector<uint64_t> bph(static_cast<size_t>(bs)), binc(static_cast<size_t>(bs)), aph(static_cast<size_t>(as)), ainc(static_cast<size_t>(as));
	const auto fan = [](int p, int n) { return n <= 1 ? 0.0 : static_cast<double>(p) / static_cast<double>(n - 1) - 0.5; };
	for (int p = 0; p < bs; ++p) {
		bph[static_cast<size_t>(p)] = stepOfCycles(static_cast<double>(c.slot[1].phaseTurns) + (p == 0 || aligned ? 0.0 : p * kGolden));
		binc[static_cast<size_t>(p)] = stepOfCycles(hz * std::exp2(1.0) * (c.slot[1].detuneCents == 0.0f ? 1.0 : std::exp2(fan(p, bs) * static_cast<double>(c.slot[1].detuneCents) / 1200.0)) / innerRate);
	}
	for (int p = 0; p < as; ++p) {
		aph[static_cast<size_t>(p)] = stepOfCycles(static_cast<double>(c.slot[0].phaseTurns) + (p == 0 || aligned ? 0.0 : p * kGolden));
		ainc[static_cast<size_t>(p)] = stepOfCycles(hz * (c.slot[0].detuneCents == 0.0f ? 1.0 : std::exp2(fan(p, as) * static_cast<double>(c.slot[0].detuneCents) / 1200.0)) / innerRate);
	}
	const double index = static_cast<double>(c.route[static_cast<size_t>(fmx::routeIndex(0, 1))].fm);
	std::vector<float> inner(static_cast<size_t>(host) * 4);
	for (size_t j = 0; j < inner.size(); ++j) {
		double mean = 0.0;
		for (int p = 0; p < bs; ++p) {
			bph[static_cast<size_t>(p)] += binc[static_cast<size_t>(p)];
			mean += static_cast<double>(feathers::evalShapesUnit(saw, senderMip, static_cast<double>(bph[static_cast<size_t>(p)]) * (1.0 / kTwoTo64)));
		}
		mean /= static_cast<double>(bs);
		double sum = 0.0;
		for (int p = 0; p < as; ++p) {
			aph[static_cast<size_t>(p)] += ainc[static_cast<size_t>(p)];
			sum += std::sin(2.0 * 3.14159265358979323846 * (static_cast<double>(aph[static_cast<size_t>(p)]) * (1.0 / kTwoTo64) + index * mean));
		}
		inner[j] = static_cast<float>(sum / std::sqrt(static_cast<double>(as)));
	}
	feathers::Halfband4x dec;
	std::vector<float> out(static_cast<size_t>(host));
	for (int at = 0; at < host; at += 32) {
		dec.decimate(inner.data() + static_cast<size_t>(at) * 4, out.data() + at, std::min(32, host - at));
	}
	return out;
}

int senderMipOf(const fmx::Controls& c, double hz) {
	fmx::Voice v;
	v.setSampleRate(kRate);
	v.setControls(c);
	v.noteOn(hz, 7);
	std::vector<float> o(64);
	v.renderMono(o.data(), 32);
	return v.mipForTest(1);
}

} // namespace

TEST_CASE("stack: a sender of S equal parts modulates exactly as one part does (the mean of identical parts is the part)") {
	{
		// TWO IDENTICAL PARTS ADD EXACTLY (v + v), so their mean is the part to the bit.
		const std::vector<float> a = render(fmPair(2, 0.0f, 1, 0.0f, 0.4f), 261.6, 4096, 32, true), b = render(fmPair(1, 0.0f, 1, 0.0f, 0.4f), 261.6, 4096);
		CHECK(std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0);
		CHECK(peak(a) > 0.5);
	}
	for (int S : { 3, 4, 5, 8 }) { // more sum with float rounding: the mean is the part to a few ulps
		INFO("S ", S);
		CHECK(maxDiff(render(fmPair(S, 0.0f, 1, 0.0f, 0.4f), 261.6, 4096, 32, true), render(fmPair(1, 0.0f, 1, 0.0f, 0.4f), 261.6, 4096), 64) < 2e-6);
	}
	// NOT VACUOUS: spread-out start phases (not aligned) are another modulator.
	CHECK(maxDiff(render(fmPair(4, 0.0f, 1, 0.0f, 0.4f), 261.6, 4096, 32, false), render(fmPair(1, 0.0f, 1, 0.0f, 0.4f), 261.6, 4096), 64) > 0.02);
}

TEST_CASE("stack: with detune the receiver hears the restated mean of the sender's parts, the same index on every receiver part, and the mip is the highest part's") {
	struct Case {
		int senderParts;
		float senderDetune;
		int receiverParts;
		float receiverDetune;
	};
	for (const Case& k : { Case { 3, 30.0f, 1, 0.0f }, Case { 4, 50.0f, 1, 0.0f }, Case { 2, 25.0f, 3, 20.0f }, Case { 1, 0.0f, 4, 30.0f } }) {
		INFO("sender ", k.senderParts, "/", k.senderDetune, " receiver ", k.receiverParts, "/", k.receiverDetune);
		const fmx::Controls c = fmPair(k.senderParts, k.senderDetune, k.receiverParts, k.receiverDetune, 0.35f);
		const int mip = senderMipOf(c, 261.6);
		// the sender plays an octave above the note: its highest part is half its detune above that
		CHECK(mip == feathers::shapesMipFor(261.6 * 2.0 * std::exp2(0.5 * static_cast<double>(k.senderDetune) / 1200.0), kRate));
		CHECK(maxDiff(render(c, 261.6, 4096), restatedReceiver(c, 261.6, 4096, mip, false), 64) < 5e-4);
	}
}

// ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------
// WARPS AND TABLE EXTRAS PER PART.

#include "dsp/fm_edge_warps.h"
#include "dsp/fm_phase_warps.h"

#include <complex>

namespace {

void fftInPlace(std::vector<std::complex<double>>& a) {
	const size_t n = a.size();
	for (size_t i = 1, j = 0; i < n; ++i) {
		size_t bit = n >> 1;
		for (; j & bit; bit >>= 1) {
			j ^= bit;
		}
		j ^= bit;
		if (i < j) {
			std::swap(a[i], a[j]);
		}
	}
	for (size_t len = 2; len <= n; len <<= 1) {
		const double ang = -2.0 * 3.14159265358979323846 / static_cast<double>(len);
		const std::complex<double> wl(std::cos(ang), std::sin(ang));
		for (size_t i = 0; i < n; i += len) {
			std::complex<double> w(1.0, 0.0);
			for (size_t k = 0; k < len / 2; ++k) {
				const std::complex<double> u = a[i + k], t = a[i + k + len / 2] * w;
				a[i + k] = u + t;
				a[i + k + len / 2] = u - t;
				w *= wl;
			}
		}
	}
}

/// THE ALIASED SHARE OF ENERGY in dB (bin-centred fundamental of `bins` whole cycles in 65536, a rectangular window, every non-harmonic bin up to Nyquist over the total): as in the aliasing measure.
double aliasDbOf(const std::vector<float>& x, long bins) {
	constexpr size_t kN = 65536, kSkip = 4096;
	std::vector<std::complex<double>> a(kN);
	for (size_t i = 0; i < kN; ++i) {
		a[i] = static_cast<double>(x[kSkip + i]);
	}
	fftInPlace(a);
	std::vector<bool> harmonic(kN / 2, false);
	for (long k = 1; k * bins < static_cast<long>(kN / 2); ++k) {
		for (long b = k * bins - 1; b <= k * bins + 1; ++b) {
			harmonic[static_cast<size_t>(b)] = true;
		}
	}
	double total = 0.0, alias = 0.0;
	for (size_t b = 1; b < kN / 2; ++b) {
		const double p = std::norm(a[b]);
		total += p;
		alias += harmonic[b] ? 0.0 : p;
	}
	return 10.0 * std::log10(alias / total);
}

fmx::Controls warped(fmwarp::PhaseWarp a, float amountA, fmwarp::PhaseWarp b, float amountB, int parts, float detune) {
	fmx::Controls c = stackOf(fmx::Kind::Basic, parts, detune);
	c.slot[0].warp[0] = { a, amountA, 0.0f };
	c.slot[0].warp[1] = { b, amountB, 0.0f };
	return c;
}

} // namespace

TEST_CASE("stack: a stacked slot with warps is the sum of single-part renders of the same warps, phase warps and edge warps alike") {
	namespace fe = feathers::fmedge;
	struct Case {
		const char* name;
		fmx::Controls c;
	};
	const Case cases[] = {
		{ "bend", warped(fmwarp::PhaseWarp::Bend, 0.6f, fmwarp::PhaseWarp::None, 0.0f, 3, 25.0f) },
		{ "pulse width + clip", warped(fmwarp::PhaseWarp::PulseWidth, 0.5f, fmwarp::PhaseWarp::Clip, 0.4f, 4, 20.0f) },
		{ "hard sync", warped(fe::kSync, 0.4f, fmwarp::PhaseWarp::None, 0.0f, 3, 25.0f) },
		{ "flip", warped(fe::kFlip, 0.6f, fmwarp::PhaseWarp::None, 0.0f, 3, 25.0f) },
		{ "sync + sync window", warped(fe::kSync, 0.3f, fmwarp::PhaseWarp::SyncWindow, 0.5f, 2, 30.0f) },
	};
	for (const Case& k : cases) {
		INFO(k.name);
		const double diff = maxDiff(render(k.c, 261.6, 4096), restated(k.c, 261.6, 4096), 64);
		std::printf("WARPED PARTS %-20s worst difference against the sum of single parts: %.2e\n", k.name, diff);
		// The restated parts differ from the stack's only by float rounding of the start phase and the pitch, which a warp's steeper read (a sync reads at up to 3.8x) and the edge residual's slope terms enlarge.
		CHECK(diff < 5e-4);
	}
}

TEST_CASE("stack: with warps, the result does not depend on the call cut, a part's edge crossing a call boundary included") {
	namespace fe = feathers::fmedge;
	for (fmwarp::PhaseWarp kind : { fe::kSync, fe::kFlip }) {
		const fmx::Controls c = warped(kind, 0.35f, fmwarp::PhaseWarp::Bend, 0.3f, 3, 40.0f);
		const std::vector<float> whole = render(c, 313.0, 6000, 32);
		for (int cut : { 4, 12, 20 }) {
			CHECK(std::memcmp(whole.data(), render(c, 313.0, 6000, cut).data(), whole.size() * sizeof(float)) == 0);
		}
	}
}

TEST_CASE("stack: the band-limited step on three parts aliases no more than on one (hard sync 0.25 on a saw)") {
	namespace fe = feathers::fmedge;
	// Bin-centred pitches 220.5 and 879.6 Hz; parts at the one pitch (detune 0, start phases spread), so the fundamental's harmonics are the only ones.
	for (long bins : { 301L, 1201L }) {
		const double hz = static_cast<double>(bins) * kRate / 65536.0;
		const double one = aliasDbOf(render(warped(fe::kSync, 0.25f, fmwarp::PhaseWarp::None, 0.0f, 1, 0.0f), hz, 4096 + 65536), bins);
		const double three = aliasDbOf(render(warped(fe::kSync, 0.25f, fmwarp::PhaseWarp::None, 0.0f, 3, 0.0f), hz, 4096 + 65536), bins);
		std::printf("WARPED PARTS aliasing, hard sync 0.25 at %.1f Hz: one part %.1f dB, three parts %.1f dB\n", hz, one, three);
		// The sum of three parts at the same pitch has their aliasing added in power (+4.8 dB at most) and the signal's power the same (1/sqrt(3) each): a margin of 5 dB is the sum's own arithmetic.
		CHECK(three < one + 5.0);
	}
}

TEST_CASE("stack: removing the fundamental on a stacked Table leaves each part's first harmonic at the floor") {
	std::vector<float> src(static_cast<size_t>(3) * TableSet::kSourceLength);
	uint32_t z = 4321u;
	for (size_t i = 0; i < src.size(); ++i) {
		z = z * 1664525u + 1013904223u;
		// noise at a tenth, and a strong fundamental in every frame
		src[i] = static_cast<float>(0.1 * (static_cast<double>(z >> 8) / 16777216.0 - 0.5) + 0.4 * std::sin(2.0 * 3.14159265358979323846 * static_cast<double>(i % TableSet::kSourceLength) / static_cast<double>(TableSet::kSourceLength)));
	}
	const auto set = TableSet::build(src.data(), 3);
	const double hz = 301.0 * kRate / 65536.0; // bin-centred: whole cycles in the window
	fmx::Controls c = stackOf(fmx::Kind::Table, 3, 0.0f, set.get());
	fmx::Controls plain = c;
	c.slot[0].removeFundamental = true;
	const std::vector<float> with = render(c, hz, 4096 + 65536), without = render(plain, hz, 4096 + 65536);
	const auto line = [&](const std::vector<float>& x) {
		std::complex<double> s(0.0, 0.0);
		for (size_t i = 0; i < 65536; ++i) {
			const double ph = -2.0 * 3.14159265358979323846 * static_cast<double>((301ull * i) % 65536) / 65536.0;
			s += static_cast<double>(x[4096 + i]) * std::complex<double>(std::cos(ph), std::sin(ph));
		}
		return 2.0 * std::abs(s) / 65536.0;
	};
	const double kept = line(without), left = line(with);
	std::printf("WARPED PARTS remove fundamental, three parts at one pitch: first harmonic %.5f -> %.2e (%.0f dB)\n", kept, left, 20.0 * std::log10(left / kept));
	CHECK(kept > 0.05);
	CHECK(left < kept * 1e-3); // 60 dB under what it was, a floor of float rounding
	// AND WITH THE PARTS DETUNED, each part's own is taken: the stack equals the sum of single removed parts.
	fmx::Controls detuned = c;
	detuned.slot[0].detuneCents = 30.0f;
	CHECK(maxDiff(render(detuned, 130.8, 4096), restated(detuned, 130.8, 4096), 64) < 3e-4);
}

// ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------
// THE EARS AND THE ROADS.

namespace {

/// THE SAME KERNEL, JOINT AND SPLIT: slot A kept apart (its own output and its own decimator), the mix of the rest; the two added are the joint render (the decimator is linear).
struct SplitRender {
	std::vector<float> mixL, mixR, slotL, slotR;
};

SplitRender renderSplitStereoOf(const fmx::Controls& c, double hz, int host) {
	fmx::Voice v;
	v.setSampleRate(kRate);
	v.setControls(c);
	v.noteOn(hz, 7);
	v.setSplit(0b0001);
	SplitRender s { std::vector<float>(static_cast<size_t>(host)), std::vector<float>(static_cast<size_t>(host)), std::vector<float>(static_cast<size_t>(host)), std::vector<float>(static_cast<size_t>(host)) };
	for (int at = 0; at < host; at += 32) {
		float* sl[fmx::kSlots] = { s.slotL.data() + at, nullptr, nullptr, nullptr };
		float* sr[fmx::kSlots] = { s.slotR.data() + at, nullptr, nullptr, nullptr };
		v.renderSplitStereo(s.mixL.data() + at, s.mixR.data() + at, sl, sr, std::min(32, host - at));
	}
	return s;
}

double besselJ(int n, double x) {
	double term = 1.0;
	for (int k = 1; k <= n; ++k) {
		term *= (x / 2.0) / k;
	}
	double sum = 0.0;
	for (int k = 0; k < 60; ++k) {
		sum += term;
		term *= -(x * x / 4.0) / ((k + 1.0) * (k + 1.0 + n));
	}
	return sum;
}

} // namespace

TEST_CASE("stack: a stacked receiver under Width: left and right are the sum of single-part receivers' ears (a dependent slot is 2 x S passes)") {
	for (int S : { 2, 4 }) {
		INFO("S ", S);
		fmx::Controls c = fmPair(1, 0.0f, S, 20.0f, 0.5f);
		c.width = 0.7f;
		const Stereo got = renderStereo(c, 261.6, 4096);
		std::vector<double> l(4096, 0.0), r(4096, 0.0);
		for (int p = 0; p < S; ++p) {
			fmx::Controls one = c;
			one.slot[0].parts = 1;
			one.slot[0].detuneCents = 0.0f;
			const double fan = static_cast<double>(p) / static_cast<double>(S - 1) - 0.5;
			one.slot[0].coarseSemitones = static_cast<float>(fan * 20.0 / 100.0);
			one.slot[0].phaseTurns = static_cast<float>(p == 0 ? 0.0 : static_cast<double>(p) * kGolden);
			const Stereo y = renderStereo(one, 261.6, 4096);
			for (size_t i = 0; i < 4096; ++i) {
				l[i] += static_cast<double>(y.left[i]) / std::sqrt(static_cast<double>(S));
				r[i] += static_cast<double>(y.right[i]) / std::sqrt(static_cast<double>(S));
			}
		}
		double dl = 0.0, dr = 0.0;
		for (size_t i = 64; i < 4096; ++i) {
			dl = std::max(dl, std::fabs(static_cast<double>(got.left[i]) - l[i]));
			dr = std::max(dr, std::fabs(static_cast<double>(got.right[i]) - r[i]));
		}
		CHECK(dl < 3e-4);
		CHECK(dr < 3e-4);
		CHECK(maxDiff(got.left, got.right, 64) > 0.05); // the ears differ (Width inverts the FM on the right)
	}
}

TEST_CASE("stack: a slot kept apart, joint and split, is the same sound (mono and stereo with Spread)") {
	fmx::Controls c = fmPair(1, 0.0f, 4, 20.0f, 0.4f);
	c.slot[0].spread = 0.7f;
	c.slot[0].level = 0.8f;
	c.slot[1].level = 0.3f; // B in the mix too
	const Stereo joint = renderStereo(c, 261.6, 4096);
	const SplitRender split = renderSplitStereoOf(c, 261.6, 4096);
	double dl = 0.0, dr = 0.0;
	for (size_t i = 64; i < 4096; ++i) {
		dl = std::max(dl, std::fabs(static_cast<double>(joint.left[i]) - static_cast<double>(split.mixL[i]) - static_cast<double>(split.slotL[i])));
		dr = std::max(dr, std::fabs(static_cast<double>(joint.right[i]) - static_cast<double>(split.mixR[i]) - static_cast<double>(split.slotR[i])));
	}
	CHECK(dl < 2e-6);
	CHECK(dr < 2e-6);
	CHECK(maxDiff(split.slotL, split.slotR, 64) > 0.02); // the apart slot carries the pans
}

TEST_CASE("stack: a stacked sender's modulation index is the same whatever its count (the mean, on the road the stacked senders take)") {
	// A sine sender, equal parts (aligned), an octave above the note, modulating a sine receiver by 0.35 cycles: the receiver's line at three times the note is the sum of two sidebands (f + 2f and the mirror of f - 4f), J1 - J2 of 2 pi x 0.35, for one part and for eight.
	const long bins = 301;
	const double hz = static_cast<double>(bins) * kRate / 65536.0;
	const double beta = 2.0 * 3.14159265358979323846 * 0.35;
	double lines[2] = {};
	int k = 0;
	for (int S : { 1, 8 }) {
		fmx::Controls c = fmPair(S, 0.0f, 1, 0.0f, 0.35f);
		c.slot[0].phaseTurns = 0.0f;
		c.slot[1].shapes = { 1.0f, 0.0f, 0.0f, 0.0f };
		c.slot[1].phaseTurns = 0.0f;
		const std::vector<float> x = render(c, hz, 4096 + 65536, 32, true);
		std::complex<double> s(0.0, 0.0);
		for (size_t i = 0; i < 65536; ++i) {
			const double ph = -2.0 * 3.14159265358979323846 * static_cast<double>((3ull * static_cast<unsigned long long>(bins) * i) % 65536ull) / 65536.0;
			s += static_cast<double>(x[4096 + i]) * std::complex<double>(std::cos(ph), std::sin(ph));
		}
		lines[k++] = 2.0 * std::abs(s) / 65536.0;
	}
	std::printf("STACK index: line at 3 f0 for one part %.5f, eight parts %.5f, J1 - J2 = %.5f\n", lines[0], lines[1], std::fabs(besselJ(1, beta) - besselJ(2, beta)));
	CHECK(lines[0] == doctest::Approx(std::fabs(besselJ(1, beta) - besselJ(2, beta))).epsilon(0.02));
	CHECK(lines[1] == doctest::Approx(lines[0]).epsilon(1e-4)); // not x 8, not x sqrt(8)
}
