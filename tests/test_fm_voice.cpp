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

// THE FM ENGINE'S VOICE (src/dsp/fm_voice.*), asserted by VALUE: each expected figure is restated here from its definition (a Fourier series, a Bessel
// function by its own series, the 70 kHz rule written out), and a comparison of one render with another is only ever the second assertion.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "dsp/fm_voice.h"
#include "dsp/fm_edge_warps.h"
#include "dsp/fm_phase_warps.h"
#include "dsp/halfband.h"
#include "dsp/wavetable.h"
#include "platform_pin.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <vector>

namespace {

using namespace feathers;

/// THE ROUTED PATCH'S DIGEST (`the call, pinned`), measured on the code before the call was staged. Only the pinned platform asserts it.
#if FEATHERS_PINNED_PLATFORM
constexpr uint64_t kRoutedDigest = 17655712029288686723ull;
#endif

constexpr double kRate = 48000.0;
constexpr double kPi = 3.14159265358979323846;
/// 3 : 1, the semitones that give it.
const float kThird = static_cast<float>(12.0 * std::log2(3.0));

/// Bessel J_n(x) by its power series.
double bessel(int n, double x) {
	const int m = std::abs(n);
	double term = 1.0;
	for (int k = 1; k <= m; ++k) {
		term *= (x / 2.0) / k;
	}
	double sum = 0.0;
	for (int k = 0; k < 60; ++k) {
		sum += term;
		term *= -(x * x / 4.0) / ((k + 1.0) * (k + 1.0 + m));
	}
	return sum;
}

/// THE VOICE, a note of `hz`, `blocks` x 32 host samples, the first `skip` dropped.
std::vector<float> renderMono(fmx::Voice& v, int samples) {
	std::vector<float> out(static_cast<size_t>(samples));
	for (int at = 0; at < samples; at += 32) {
		v.renderMono(out.data() + at, std::min(32, samples - at));
	}
	return out;
}

/// The amplitude of the component at `hz` over `from`..`from + count`, by projection onto a sine and a cosine (a whole number of cycles by the caller).
double amplitudeAt(const std::vector<float>& x, int from, int count, double hz) {
	double c = 0.0, s = 0.0;
	for (int i = 0; i < count; ++i) {
		const double t = static_cast<double>(from + i) / kRate;
		c += static_cast<double>(x[static_cast<size_t>(from + i)]) * std::cos(2.0 * kPi * hz * t);
		s += static_cast<double>(x[static_cast<size_t>(from + i)]) * std::sin(2.0 * kPi * hz * t);
	}
	return 2.0 * std::sqrt(c * c + s * s) / count;
}

double rms(const std::vector<float>& x, int from, int count) {
	double e = 0.0;
	for (int i = 0; i < count; ++i) {
		e += static_cast<double>(x[static_cast<size_t>(from + i)]) * static_cast<double>(x[static_cast<size_t>(from + i)]);
	}
	return std::sqrt(e / count);
}

fmx::Voice makeVoice(const fmx::Controls& c, double hz = 480.0, uint32_t seed = 7) {
	fmx::Voice v;
	v.setSampleRate(kRate);
	v.setControls(c);
	v.noteOn(hz, seed);
	return v;
}

constexpr int kSkip = 960;
constexpr int kWindow = 4800; // 480 Hz: 48 whole cycles
constexpr int kTotal = kSkip + kWindow;

} // namespace

TEST_CASE("FM voice: with every routing at zero, A alone is a plain sine at the note, at its level") {
	fmx::Controls c;
	c.slot[0].level = 0.5f;
	fmx::Voice v = makeVoice(c);
	const auto x = renderMono(v, kTotal);
	CHECK(std::abs((amplitudeAt(x, kSkip, kWindow, 480.0)) - (0.5)) < 0.01);
	// A sine has nothing else: its RMS is its amplitude over root two, and no harmonic stands.
	CHECK(std::abs((rms(x, kSkip, kWindow)) - (0.5 / std::sqrt(2.0))) < 0.01);
	for (const double h : { 960.0, 1440.0, 1920.0 }) {
		CHECK(amplitudeAt(x, kSkip, kWindow, h) < 1.0e-3);
	}
}

TEST_CASE("FM voice: FM from B puts the sidebands at the Bessel amplitudes") {
	fmx::Controls c;
	c.slot[1].coarseSemitones = kThird; // B at 3 f
	c.slot[1].level = 0.0f;
	const float index = 0.3f; // cycles
	c.route[0].fm = index;
	fmx::Voice v = makeVoice(c);
	const auto x = renderMono(v, kTotal);
	const double beta = 2.0 * kPi * static_cast<double>(index);
	// f + n 3f: n = 0 at f, 1 at 4f, -1 at 2f, 2 at 7f, -2 at 5f.
	const std::array<std::pair<int, double>, 5> lines { { { 0, 480.0 }, { 1, 1920.0 }, { -1, 960.0 }, { 2, 3360.0 }, { -2, 2400.0 } } };
	for (const auto& [n, hz] : lines) {
		CHECK(std::abs((amplitudeAt(x, kSkip, kWindow, hz)) - (std::abs(bessel(n, beta)))) < 0.02);
	}
}

TEST_CASE("FM voice: AM from B gives A and the two sum and difference lines at amount / 2") {
	fmx::Controls c;
	c.slot[1].coarseSemitones = kThird;
	c.slot[1].level = 0.0f;
	c.route[0].am = 0.5f;
	fmx::Voice v = makeVoice(c);
	const auto x = renderMono(v, kTotal);
	CHECK(std::abs((amplitudeAt(x, kSkip, kWindow, 480.0)) - (1.0)) < 0.01);
	CHECK(std::abs((amplitudeAt(x, kSkip, kWindow, 960.0)) - (0.25)) < 0.02);
	CHECK(std::abs((amplitudeAt(x, kSkip, kWindow, 1920.0)) - (0.25)) < 0.02);
}

TEST_CASE("FM voice: ring modulation by B removes A and leaves the sum and difference lines at 1 / 2") {
	fmx::Controls c;
	c.slot[1].coarseSemitones = kThird;
	c.slot[1].level = 0.0f;
	c.route[0].ring = 1.0f;
	fmx::Voice v = makeVoice(c);
	const auto x = renderMono(v, kTotal);
	CHECK(amplitudeAt(x, kSkip, kWindow, 480.0) < 2.0e-3);
	CHECK(std::abs((amplitudeAt(x, kSkip, kWindow, 960.0)) - (0.5)) < 0.02);
	CHECK(std::abs((amplitudeAt(x, kSkip, kWindow, 1920.0)) - (0.5)) < 0.02);
}

TEST_CASE("FM voice: Sub is a sine an octave below, at its level") {
	fmx::Controls c;
	c.slot[0].level = 0.0f;
	c.slot[3].level = 0.8f;
	c.slot[3].octave = -1;
	fmx::Voice v = makeVoice(c);
	const auto x = renderMono(v, kTotal);
	CHECK(std::abs((amplitudeAt(x, kSkip, kWindow, 240.0)) - (0.8)) < 0.01);
	CHECK(amplitudeAt(x, kSkip, kWindow, 480.0) < 1.0e-3);
}

TEST_CASE("FM voice: Noise at its lowest colour has the level the design gives it, and a seed names the stream") {
	fmx::Controls c;
	c.slot[0].level = 0.0f;
	c.slot[2].level = 1.0f;
	c.slot[2].color = 0.0f;
	fmx::Voice v = makeVoice(c, 480.0, 11);
	const auto x = renderMono(v, 24000);
	// Uniform white has sigma 1 / sqrt 3; the one-pole's own loss is put back, then 0.6 is the level every colour shares.
	CHECK(std::abs((rms(x, 4800, 19200)) - (0.6 / std::sqrt(3.0))) < 0.015);
	fmx::Voice same = makeVoice(c, 480.0, 11);
	fmx::Voice other = makeVoice(c, 480.0, 12);
	const auto y = renderMono(same, 4800);
	const auto z = renderMono(other, 4800);
	CHECK(std::equal(y.begin(), y.end(), x.begin()));
	CHECK(!std::equal(z.begin(), z.end(), x.begin()));
}

TEST_CASE("FM voice: the indices are scaled so that FM never drives A past 70 kHz, and not at all when it need not") {
	fmx::Controls c;
	c.slot[1].coarseSemitones = kThird;
	c.route[0].fm = 0.2f;
	fmx::Voice quiet = makeVoice(c, 480.0);
	std::array<float, 32> block {};
	quiet.renderMono(block.data(), 32);
	CHECK(quiet.fmScaleForTest(0) == 1.0f);
	c.route[0].fm = 20.0f;
	fmx::Voice loud = makeVoice(c, 480.0);
	loud.renderMono(block.data(), 32);
	// f_A + 2 pi I f_B at 70 kHz: restated.
	const double fA = 480.0, fB = 1440.0;
	const double expected = (70000.0 - fA) / (2.0 * kPi * 20.0 * fB);
	CHECK(std::abs((static_cast<double>(loud.fmScaleForTest(0))) - (expected)) < 1.0e-5);
	CHECK(loud.mipForTest(0) >= 0);
	// A HIGHER NOTE CALLS FOR A POORER MIP, never a richer.
	fmx::Voice high = makeVoice(c, 4800.0);
	high.renderMono(block.data(), 32);
	CHECK(high.mipForTest(0) >= loud.mipForTest(0));
}

TEST_CASE("FM voice: a control change arrives over 32 host samples whatever the call sizes") {
	fmx::Controls c;
	c.slot[0].level = 1.0f;
	fmx::Controls next = c;
	next.slot[0].level = 0.5f;
	const auto run = [&](const std::vector<int>& sizes) {
		fmx::Voice v = makeVoice(c);
		std::vector<float> out;
		int step = 0;
		for (const int n : sizes) {
			if (step == 1) {
				v.setControls(next);
			}
			std::vector<float> part(static_cast<size_t>(n));
			v.renderMono(part.data(), n);
			out.insert(out.end(), part.begin(), part.end());
			++step;
		}
		return out;
	};
	// The change is made after the first 32 samples, in both runs; what follows is cut 32 + 32 + 32 or 8 x 12 + ... .
	const auto whole = run({ 32, 32, 32 });
	const auto cut = run({ 32, 4, 8, 20, 32 });
	REQUIRE(whole.size() == cut.size());
	CHECK(std::equal(whole.begin(), whole.end(), cut.begin()));
	// AND IT IS A RAMP over 32 host samples: the peak before is 1, long after it is 1/2, and in the middle of it the level is between.
	const auto peak = [&](int from, int count) {
		float p = 0.0f;
		for (int i = from; i < from + count; ++i) {
			p = std::max(p, std::abs(whole[static_cast<size_t>(i)]));
		}
		return p;
	};
	CHECK(std::abs((peak(0, 32)) - (1.0)) < 0.02);
	CHECK(std::abs((peak(64, 32)) - (0.5)) < 0.02);
	// AND INSIDE IT the level is the straight line from 1 to 1/2 (the filter's own delay is a few samples of a slope of 1/64 a sample, taken as two samples): the same note at a steady
	// level, times that line, restated here.
	fmx::Voice steady = makeVoice(c);
	const auto reference = renderMono(steady, 96);
	for (int i = 32; i < 64; ++i) {
		const float level = 1.0f - 0.5f * static_cast<float>(i - 32 + 1 - 2) / 32.0f;
		CHECK(std::abs(whole[static_cast<size_t>(i)] - reference[static_cast<size_t>(i)] * level) < 0.02f);
	}
}

TEST_CASE("FM voice: the ears agree at Width 0, and at Width 1/2 the right ear has no FM") {
	fmx::Controls c;
	c.slot[1].coarseSemitones = kThird;
	c.slot[1].level = 0.0f;
	c.route[0].fm = 0.3f;
	fmx::Voice v = makeVoice(c);
	std::vector<float> l(kTotal), r(kTotal);
	for (int at = 0; at < kTotal; at += 32) {
		v.renderStereo(l.data() + at, r.data() + at, std::min(32, kTotal - at));
	}
	CHECK(std::equal(l.begin(), l.end(), r.begin()));
	c.width = 0.5f;
	fmx::Voice w = makeVoice(c);
	for (int at = 0; at < kTotal; at += 32) {
		w.renderStereo(l.data() + at, r.data() + at, std::min(32, kTotal - at));
	}
	CHECK(std::abs((amplitudeAt(r, kSkip, kWindow, 480.0)) - (1.0)) < 0.01);
	CHECK(amplitudeAt(r, kSkip, kWindow, 1920.0) < 2.0e-3);
	CHECK(std::abs((amplitudeAt(l, kSkip, kWindow, 1920.0)) - (std::abs(bessel(1, 2.0 * kPi * 0.3)))) < 0.02);
	// AT WIDTH 1 THE RIGHT EAR IS THE LEFT WITH THE INDEX NEGATED: the same lines' magnitudes, the odd orders' signs turned.
	c.width = 1.0f;
	fmx::Voice o = makeVoice(c);
	for (int at = 0; at < kTotal; at += 32) {
		o.renderStereo(l.data() + at, r.data() + at, std::min(32, kTotal - at));
	}
	fmx::Controls negated = c;
	negated.width = 0.0f;
	negated.route[0].fm = -0.3f;
	fmx::Voice n = makeVoice(negated);
	const auto want = renderMono(n, kTotal);
	CHECK(std::equal(r.begin(), r.end(), want.begin()));
}

TEST_CASE("FM voice: a stereo render after mono ones continues both ears from the same history (no click when Width is turned up mid-note)") {
	fmx::Controls c;
	c.slot[0].shapes = { 0.0f, 0.0f, 1.0f, 0.0f }; // a saw: plenty for a decimator to remember
	fmx::Voice v = makeVoice(c);
	std::vector<float> mono(128), l(128), r(128);
	for (int at = 0; at < 128; at += 32) {
		v.renderMono(mono.data() + at, 32);
	}
	v.renderStereo(l.data(), r.data(), 32);
	// The ears agree from the first sample (Width is 0), and the left carries on from the mono stream as an uninterrupted voice does.
	fmx::Voice whole = makeVoice(c);
	std::vector<float> want(160);
	for (int at = 0; at < 160; at += 32) {
		whole.renderMono(want.data() + at, 32);
	}
	for (int i = 0; i < 32; ++i) {
		CAPTURE(i);
		CHECK(r[static_cast<size_t>(i)] == l[static_cast<size_t>(i)]);
		CHECK(l[static_cast<size_t>(i)] == want[static_cast<size_t>(128 + i)]);
	}
}

TEST_CASE("FM voice: a slot that stood idle and is switched on mid-note sounds the same whatever the call sizes") {
	// B, noise and sub are not rendered while they are out of the mix and reach nothing; their phase, and the noise stream's steps, go on all the same, so the sound after
	// they are switched on cannot depend on how the calls before were cut.
	fmx::Controls off;
	fmx::Controls on = off;
	on.slot[1].level = 0.5f;
	on.slot[1].coarseSemitones = 7.0f;
	on.slot[2].level = 0.4f;
	on.slot[3].level = 0.4f;
	on.route[0].fm = 0.4f;
	const auto run = [&](const std::vector<int>& sizes, int switchAfterCalls) {
		fmx::Voice v = makeVoice(off);
		std::vector<float> out;
		int call = 0;
		for (const int n : sizes) {
			if (call == switchAfterCalls) {
				v.setControls(on);
			}
			std::vector<float> part(static_cast<size_t>(n));
			v.renderMono(part.data(), n);
			out.insert(out.end(), part.begin(), part.end());
			++call;
		}
		return out;
	};
	// 96 samples idle, then the switch, then 160 more: cut two ways with the switch at the same sample (96).
	const auto whole = run({ 32, 32, 32, 32, 32, 32, 32, 32 }, 3);
	const auto cut = run({ 8, 24, 16, 16, 32, 4, 28, 32, 32, 32, 32 }, 5); // the 6th call starts at sample 96
	REQUIRE(whole.size() == cut.size());
	CHECK(std::equal(whole.begin(), whole.end(), cut.begin()));
	// AND IT IS NOT SILENT AFTER: the slots do sound (the equality is not vacuous).
	double energy = 0.0;
	for (size_t i = 160; i < whole.size(); ++i) {
		energy += static_cast<double>(whole[i]) * static_cast<double>(whole[i]);
	}
	CHECK(energy > 1.0);
}

TEST_CASE("FM voice: slots that stood idle then switched on sound as if they had been running all along") {
	// THE REFERENCE RUNS EVERY SLOT FROM THE START at a level of 1e-30 (so none is skipped and none is audible); the voice under test has them out of the mix. From the switch on
	// (and the 32 samples of its ramp, and the noise one-pole's few samples of memory) the two must agree: the idle slots' phases and the noise stream stood where they would.
	fmx::Controls idle;
	fmx::Controls running = idle;
	running.slot[1].level = 1.0e-30f;
	running.slot[2].level = 1.0e-30f;
	running.slot[3].level = 1.0e-30f;
	running.slot[1].coarseSemitones = 7.0f;
	fmx::Controls on = idle;
	on.slot[1].level = 0.5f;
	on.slot[1].coarseSemitones = 7.0f;
	on.slot[2].level = 0.4f;
	on.slot[3].level = 0.4f;
	const auto run = [&](const fmx::Controls& before) {
		fmx::Voice v = makeVoice(before);
		std::vector<float> out(96 + 192);
		for (int at = 0; at < 96; at += 32) {
			v.renderMono(out.data() + at, 32);
		}
		v.setControls(on);
		for (int at = 96; at < 96 + 192; at += 32) {
			v.renderMono(out.data() + at, 32);
		}
		return out;
	};
	// B's coarse is set on the idle voice at the switch too, so the idle voice's B must have gone on at the note's pitch ratio of the controls it had (1:1); the reference had 3:2 from
	// the start, so give both the same 3:2 before the switch.
	idle.slot[1].coarseSemitones = 7.0f;
	const auto a = run(idle);
	const auto b = run(running);
	double energy = 0.0;
	for (size_t i = 96 + 64; i < a.size(); ++i) {
		CAPTURE(i);
		CHECK(std::abs(a[i] - b[i]) < 1.0e-4f);
		energy += static_cast<double>(a[i]) * static_cast<double>(a[i]);
	}
	CHECK(energy > 1.0);
}

TEST_CASE("FM voice: an Off slot is nothing: its routes, its level and its phase do not touch the sound, and it is not rendered") {
	fmx::Controls base;
	base.slot[1].coarseSemitones = kThird;
	base.slot[1].level = 0.0f;
	fmx::Controls routed = base;
	routed.route[0].fm = 0.3f;
	routed.route[0].am = 0.4f;
	routed.slot[1].kind = fmx::Kind::Off;
	routed.slot[1].level = 1.0f;
	fmx::Controls plain = base;
	plain.slot[1].kind = fmx::Kind::Off;
	fmx::Voice a = makeVoice(routed);
	fmx::Voice b = makeVoice(plain);
	const auto x = renderMono(a, 640);
	const auto y = renderMono(b, 640);
	CHECK(std::equal(x.begin(), x.end(), y.begin()));
	CHECK(!a.renderedForTest(1));
	// NOT VACUOUS: the same routes with B on change the sound, and render it.
	fmx::Controls on = routed;
	on.slot[1].kind = fmx::Kind::Basic;
	fmx::Voice c = makeVoice(on);
	const auto z = renderMono(c, 640);
	CHECK(c.renderedForTest(1));
	CHECK(!std::equal(x.begin(), x.end(), z.begin()));
}

TEST_CASE("FM voice: a chain, C modulating B and B modulating A, puts the lines at the products of two Bessel functions") {
	// A sine at f, B at 3f, C at 5f (all three sines at phase 0). A = sin(phiA + b1 sin(thetaB)), thetaB = phiB + b2 sin(phiC), so the line at f + m 3f + n 5f has amplitude |J_m(b1) J_n(m b2)|.
	fmx::Controls c;
	c.slot[1].coarseSemitones = kThird;
	c.slot[1].level = 0.0f;
	c.slot[2].kind = fmx::Kind::Basic;
	c.slot[2].shapes = { 1.0f, 0.0f, 0.0f, 0.0f };
	c.slot[2].coarseSemitones = static_cast<float>(12.0 * std::log2(5.0));
	c.slot[2].level = 0.0f;
	c.route[0].fm = 0.15f; // A from B
	c.route[3].fm = 0.05f; // B from C
	fmx::Voice v = makeVoice(c);
	const auto x = renderMono(v, kTotal);
	// THE EXPECTED LINES BY AN INDEPENDENT RESTATEMENT: the chain synthesised directly in double precision, A = sin(2 pi f t + 2 pi 0.15 sin(2 pi 3f t + 2 pi 0.05 sin(2 pi 5f t))), and
	// projected on the same frequencies.
	std::vector<float> want(static_cast<size_t>(kTotal));
	for (int i = 0; i < kTotal; ++i) {
		const double t = static_cast<double>(i) / kRate;
		const double thetaB = 2.0 * kPi * 1440.0 * t + 2.0 * kPi * 0.05 * std::sin(2.0 * kPi * 2400.0 * t);
		want[static_cast<size_t>(i)] = static_cast<float>(std::sin(2.0 * kPi * 480.0 * t + 2.0 * kPi * 0.15 * std::sin(thetaB)));
	}
	for (const double hz : { 1920.0, 4320.0, 3360.0, 960.0 }) {
		CAPTURE(hz);
		const double expected = amplitudeAt(want, kSkip, kWindow, hz);
		CHECK(expected > 0.03); // a line worth checking
		CHECK(std::abs(amplitudeAt(x, kSkip, kWindow, hz) - expected) < 0.01);
	}
	// NOT VACUOUS: with C's route off, the line at 4320 is gone.
	fmx::Controls without = c;
	without.route[3].fm = 0.0f;
	fmx::Voice w = makeVoice(without);
	const auto y = renderMono(w, kTotal);
	CHECK(amplitudeAt(y, kSkip, kWindow, 4320.0) < 0.005);
	CHECK(!w.renderedForTest(2));
	CHECK(v.renderedForTest(2));
}

TEST_CASE("FM voice: a Sub slot is a sine the octave below, and a Noise slot is noise, whichever place it holds") {
	fmx::Controls c;
	c.slot[0].level = 0.0f;
	c.slot[1].kind = fmx::Kind::Sub;
	c.slot[1].octave = -1;
	c.slot[1].level = 0.5f;
	fmx::Voice v = makeVoice(c);
	const auto x = renderMono(v, kTotal);
	CHECK(std::abs(amplitudeAt(x, kSkip, kWindow, 240.0) - 0.5) < 0.01);
	CHECK(amplitudeAt(x, kSkip, kWindow, 480.0) < 1.0e-3);
	fmx::Controls n;
	n.slot[0].level = 0.0f;
	n.slot[3].kind = fmx::Kind::Noise;
	n.slot[3].color = 0.9f;
	n.slot[3].level = 0.5f;
	fmx::Voice nv = makeVoice(n);
	const auto y = renderMono(nv, kTotal);
	CHECK(rms(y, kSkip, kWindow) > 0.05);
}

TEST_CASE("FM voice: Snap Ratios rounds a Basic slot's coarse to the nearest whole harmonic ratio, and only when it is on") {
	CHECK(std::abs(fmx::snapSemitones(0.4)) < 1.0e-12);
	CHECK(std::abs(fmx::snapSemitones(7.0) - 12.0) < 1.0e-9);                      // 2:1 is nearer than 1:1 (7 against 5 semitones away)
	CHECK(std::abs(fmx::snapSemitones(19.0) - 12.0 * std::log2(3.0)) < 1.0e-9);     // 3:1
	CHECK(std::abs(fmx::snapSemitones(-19.0) + 12.0 * std::log2(3.0)) < 1.0e-9);    // 1:3
	CHECK(std::abs(fmx::snapSemitones(15.0) - 12.0) < 1.0e-9);                     // between 2:1 (12) and 3:1 (19.02): nearer 2:1
	CHECK(std::abs(fmx::snapSemitones(16.5) - 12.0 * std::log2(3.0)) < 1.0e-9);     // and here nearer 3:1
	CHECK(std::abs(fmx::snapSemitones(-12.0) + 12.0) < 1.0e-9);
	fmx::Controls c;
	c.slot[1].coarseSemitones = 7.0f;
	c.slot[1].fineCents = 0.0f;
	fmx::Voice off = makeVoice(c);
	CHECK(std::abs(static_cast<double>(off.ratioForTest(1)) - std::exp2(7.0 / 12.0)) < 1.0e-6);
	c.snap = true;
	fmx::Voice on = makeVoice(c);
	CHECK(std::abs(static_cast<double>(on.ratioForTest(1)) - 2.0) < 1.0e-6);
	// FINE DETUNE rides on the snapped ratio.
	c.slot[1].fineCents = 50.0f;
	fmx::Voice det = makeVoice(c);
	CHECK(std::abs(static_cast<double>(det.ratioForTest(1)) - 2.0 * std::exp2(0.5 / 12.0)) < 1.0e-6);
}

TEST_CASE("FM voice: Width opposes the ears only where FM reaches, through any slot, and the mono call is the left ear") {
	// B (level 0.5) takes FM from C: A is untouched. With Width up, B's ears differ; with A alone modulated by an unmixed B, A's ears differ; with Width 0 they are identical.
	const auto stereo = [&](const fmx::Controls& c) {
		fmx::Voice v = makeVoice(c);
		std::vector<float> l(256), r(256);
		for (int at = 0; at < 256; at += 32) {
			v.renderStereo(l.data() + at, r.data() + at, 32);
		}
		return std::pair { l, r };
	};
	fmx::Controls c;
	c.slot[0].level = 0.0f;
	c.slot[1].level = 0.5f;
	c.slot[2].kind = fmx::Kind::Basic;
	c.slot[2].shapes = { 1.0f, 0.0f, 0.0f, 0.0f };
	c.slot[2].coarseSemitones = 12.0f;
	c.slot[2].level = 0.0f;
	c.route[3].fm = 0.5f; // B from C
	c.width = 1.0f;
	const auto [l, r] = stereo(c);
	CHECK(!std::equal(l.begin(), l.end(), r.begin()));
	c.width = 0.0f;
	const auto [l0, r0] = stereo(c);
	CHECK(std::equal(l0.begin(), l0.end(), r0.begin()));
	// THE CHAIN: C into B into A (B and C silent in the mix): A's ears differ through B, though no FM reaches A from a slot that itself differs by polarity alone... it does, B is the ear-dependent one.
	fmx::Controls chain;
	chain.slot[1].coarseSemitones = kThird;
	chain.slot[1].level = 0.0f;
	chain.slot[2].kind = fmx::Kind::Basic;
	chain.slot[2].shapes = { 1.0f, 0.0f, 0.0f, 0.0f };
	chain.slot[2].coarseSemitones = 12.0f;
	chain.slot[2].level = 0.0f;
	chain.route[0].am = 0.5f; // A from B: AM only (no polarity), the ears differ only because B does
	chain.route[3].fm = 0.5f; // B from C
	chain.width = 1.0f;
	const auto [cl, cr] = stereo(chain);
	CHECK(!std::equal(cl.begin(), cl.end(), cr.begin()));
	// THE MONO CALL is the left ear, bit for bit.
	fmx::Voice m = makeVoice(chain);
	std::vector<float> mono(256);
	for (int at = 0; at < 256; at += 32) {
		m.renderMono(mono.data() + at, 32);
	}
	CHECK(std::equal(mono.begin(), mono.end(), cl.begin()));
}

TEST_CASE("FM voice: a slot of any kind that stood idle and is switched on later sounds the same whatever the call sizes, and as if it had run all along") {
	// SLOT C AS A BASIC SHAPE, and D as a Noise: the idle road for the new places.
	fmx::Controls off;
	off.slot[2].kind = fmx::Kind::Basic;
	off.slot[2].shapes = { 1.0f, 0.0f, 0.0f, 0.0f };
	off.slot[2].coarseSemitones = 7.0f;
	off.slot[2].level = 0.0f;
	off.slot[3].kind = fmx::Kind::Noise;
	fmx::Controls running = off;
	running.slot[2].level = 1.0e-30f;
	running.slot[3].level = 1.0e-30f;
	fmx::Controls on = off;
	on.slot[2].level = 0.5f;
	on.slot[3].level = 0.4f;
	on.route[1].fm = 0.2f; // A from C
	const auto run = [&](const fmx::Controls& before, const std::vector<int>& sizes, int switchAfterCalls) {
		fmx::Voice v = makeVoice(before);
		std::vector<float> out;
		int call = 0;
		for (const int n : sizes) {
			if (call == switchAfterCalls) {
				v.setControls(on);
			}
			std::vector<float> part(static_cast<size_t>(n));
			v.renderMono(part.data(), n);
			out.insert(out.end(), part.begin(), part.end());
			++call;
		}
		return out;
	};
	const auto whole = run(off, { 32, 32, 32, 32, 32, 32, 32, 32 }, 3);
	const auto cut = run(off, { 8, 24, 16, 16, 32, 4, 28, 32, 32, 32, 32 }, 5);
	REQUIRE(whole.size() == cut.size());
	CHECK(std::equal(whole.begin(), whole.end(), cut.begin()));
	const auto all = run(running, { 32, 32, 32, 32, 32, 32, 32, 32 }, 3);
	double energy = 0.0;
	for (size_t i = 96 + 64; i < whole.size(); ++i) {
		CAPTURE(i);
		CHECK(std::abs(whole[i] - all[i]) < 1.0e-4f);
		energy += static_cast<double>(whole[i]) * static_cast<double>(whole[i]);
	}
	CHECK(energy > 1.0);
}

TEST_CASE("FM voice: Master scales the whole mix, a slot's level scales its own share, in the stereo call too") {
	fmx::Controls c;
	c.slot[0].level = 0.8f;
	c.slot[1].kind = fmx::Kind::Sub;
	c.slot[1].octave = -1;
	c.slot[1].level = 0.5f;
	c.master = 0.5f;
	fmx::Voice v = makeVoice(c);
	const auto x = renderMono(v, kTotal);
	CHECK(std::abs(amplitudeAt(x, kSkip, kWindow, 480.0) - 0.4) < 0.01);
	CHECK(std::abs(amplitudeAt(x, kSkip, kWindow, 240.0) - 0.25) < 0.01);
	fmx::Voice s = makeVoice(c);
	std::vector<float> l(kTotal), r(kTotal);
	for (int at = 0; at < kTotal; at += 32) {
		s.renderStereo(l.data() + at, r.data() + at, std::min(32, kTotal - at));
	}
	CHECK(std::abs(amplitudeAt(l, kSkip, kWindow, 480.0) - 0.4) < 0.01);
	CHECK(std::abs(amplitudeAt(r, kSkip, kWindow, 240.0) - 0.25) < 0.01);
}

TEST_CASE("FM voice: with nothing in the mix the output reaches exact zero after the decimators' tail, in both calls, and the sound comes back when a slot does") {
	fmx::Controls c;
	c.slot[0].level = 0.8f;
	fmx::Voice v = makeVoice(c);
	const auto sounding = renderMono(v, 2048);
	REQUIRE(*std::max_element(sounding.begin(), sounding.end()) > 0.1f);
	c.slot[0].level = 0.0f;
	v.setControls(c);
	const int kLong = fmx::kRampMaxHost + fmx::kSilentTail + 512;
	const auto quiet = renderMono(v, kLong);
	// EXACTLY ZERO from the end of the tail (the level's ramp, then the decimators' ring-out, then nothing), whatever came before.
	for (int i = fmx::kRampMaxHost + fmx::kSilentTail + 32; i < kLong; ++i) {
		REQUIRE(quiet[static_cast<size_t>(i)] == 0.0f);
	}
	// THE STEREO CALL TOO.
	std::vector<float> l(64, 1.0f), r(64, 1.0f);
	for (int at = 0; at < 64; at += 32) {
		v.renderStereo(l.data() + at, r.data() + at, 32);
	}
	CHECK(std::all_of(l.begin(), l.end(), [](float x) { return x == 0.0f; }));
	CHECK(std::all_of(r.begin(), r.end(), [](float x) { return x == 0.0f; }));
	// AND A SLOT BACK IN THE MIX SOUNDS AGAIN.
	c.slot[0].level = 0.8f;
	v.setControls(c);
	const auto back = renderMono(v, 2048);
	CHECK(*std::max_element(back.begin(), back.end()) > 0.1f);
}

TEST_CASE("FM voice: a slot kept apart comes out as a signal of its own (the lone slot's, bit for bit), the rest are the mix, and together they are the whole mix") {
	fmx::Controls c;
	c.slot[0].level = 0.7f; // A: a sine in the mix
	c.slot[1].kind = fmx::Kind::Basic;
	c.slot[1].shapes = { 0.0f, 0.0f, 1.0f, 0.0f };
	c.slot[1].coarseSemitones = 12.0f;
	c.slot[1].level = 0.5f; // B: a saw an octave up
	c.route[0].fm = 0.4f;   // B modulates A
	fmx::Voice split = makeVoice(c);
	split.setSplit(0b0010);
	std::vector<float> mix(kTotal), apart(kTotal);
	for (int at = 0; at < kTotal; at += 32) {
		std::array<float*, 4> out { nullptr, apart.data() + at, nullptr, nullptr };
		split.renderSplitMono(mix.data() + at, out.data(), 32);
	}
	// THE WHOLE MIX, unsplit: the same two slots through one decimator. The decimator is linear, so the pieces add up to it.
	fmx::Voice whole = makeVoice(c);
	const auto all = renderMono(whole, kTotal);
	for (int i = 0; i < kTotal; ++i) {
		REQUIRE(std::abs(mix[static_cast<size_t>(i)] + apart[static_cast<size_t>(i)] - all[static_cast<size_t>(i)]) < 2.0e-6f);
	}
	// THE SLOT APART IS B ALONE (B takes from nothing): the voice with B only in the mix, bit for bit.
	fmx::Controls only = c;
	only.slot[0].level = 0.0f;
	only.route[0].fm = 0.0f;
	fmx::Voice lone = makeVoice(only);
	const auto loneB = renderMono(lone, kTotal);
	CHECK(std::memcmp(apart.data(), loneB.data(), loneB.size() * sizeof(float)) == 0);
	// AND THE MIX IS A, MODULATED BY B, WITH B OUT OF IT: non-vacuous, A is not a plain sine.
	REQUIRE(*std::max_element(mix.begin(), mix.end()) > 0.1f);
	// A SLOT APART THAT FALLS SILENT is exactly zero after the tail, and its own buffer says so.
	c.slot[1].level = 0.0f;
	c.route[0].fm = 0.0f;
	split.setControls(c);
	std::vector<float> m2(kTotal), a2(kTotal);
	for (int at = 0; at < kTotal; at += 32) {
		std::array<float*, 4> out { nullptr, a2.data() + at, nullptr, nullptr };
		split.renderSplitMono(m2.data() + at, out.data(), 32);
	}
	for (int i = fmx::kRampMaxHost + fmx::kSilentTail + 64; i < kTotal; ++i) {
		REQUIRE(a2[static_cast<size_t>(i)] == 0.0f);
	}
}

TEST_CASE("FM voice: slots kept apart in the stereo call are each ear's own, with Width turning the modulation over on the right") {
	fmx::Controls c;
	c.slot[0].level = 0.7f;
	c.slot[1].kind = fmx::Kind::Basic;
	c.slot[1].coarseSemitones = 12.0f;
	c.slot[1].level = 0.5f;
	c.route[0].fm = 0.5f;
	c.width = 0.6f;
	fmx::Voice split = makeVoice(c);
	split.setSplit(0b0001); // A apart: it is the receiver, so its two ears differ
	std::vector<float> mixL(kTotal), mixR(kTotal), aL(kTotal), aR(kTotal);
	for (int at = 0; at < kTotal; at += 32) {
		std::array<float*, 4> l { aL.data() + at, nullptr, nullptr, nullptr };
		std::array<float*, 4> r { aR.data() + at, nullptr, nullptr, nullptr };
		split.renderSplitStereo(mixL.data() + at, mixR.data() + at, l.data(), r.data(), 32);
	}
	fmx::Voice whole = makeVoice(c);
	std::vector<float> wl(kTotal), wr(kTotal);
	for (int at = 0; at < kTotal; at += 32) {
		whole.renderStereo(wl.data() + at, wr.data() + at, 32);
	}
	for (int i = 0; i < kTotal; ++i) {
		const auto k = static_cast<size_t>(i);
		REQUIRE(std::abs(mixL[k] + aL[k] - wl[k]) < 2.0e-6f);
		REQUIRE(std::abs(mixR[k] + aR[k] - wr[k]) < 2.0e-6f);
	}
	// THE EARS DIFFER (non-vacuous).
	double diff = 0.0;
	for (int i = 0; i < kTotal; ++i) {
		diff = std::max(diff, static_cast<double>(std::abs(aL[static_cast<size_t>(i)] - aR[static_cast<size_t>(i)])));
	}
	CHECK(diff > 0.01);
}
//------------------------------------------------------------------------------------------------//
// THE CALL, PINNED: a four-slot routed patch, both ears with Width up, a slot split apart, a ramp, and a silent tail.        //
//------------------------------------------------------------------------------------------------//

namespace {

fmx::Controls routedPatch(bool levelsUp) {
	fmx::Controls c;
	c.slot[0].kind = fmx::Kind::Basic;
	c.slot[0].shapes = { 0.0f, 0.0f, 1.0f, 0.0f }; // A: a saw
	c.slot[0].level = levelsUp ? 1.0f : 0.0f;
	c.slot[1].kind = fmx::Kind::Basic;
	c.slot[1].coarseSemitones = static_cast<float>(12.0 * std::log2(1.5));
	c.slot[1].level = levelsUp ? 0.3f : 0.0f;
	c.slot[2].kind = fmx::Kind::Basic;
	c.slot[2].shapes = { 0.0f, 1.0f, 0.0f, 0.0f }; // C: a triangle, out of the mix
	c.slot[2].coarseSemitones = static_cast<float>(12.0 * std::log2(1.25));
	c.slot[3].kind = fmx::Kind::Basic;
	c.slot[3].coarseSemitones = 12.0f;
	c.route[static_cast<size_t>(fmx::routeIndex(0, 1))].fm = 0.6f;
	c.route[static_cast<size_t>(fmx::routeIndex(0, 1))].am = 0.2f;
	c.route[static_cast<size_t>(fmx::routeIndex(1, 2))].fm = 0.4f;
	c.route[static_cast<size_t>(fmx::routeIndex(1, 2))].ring = 0.3f;
	c.route[static_cast<size_t>(fmx::routeIndex(2, 3))].fm = 0.3f;
	c.width = 0.6f;
	c.master = 0.8f;
	return c;
}

struct Rendered {
	std::vector<float> left, right;
};

/// 4096 host samples in calls of the given sizes (each a multiple of four, at most 32), cycled; slot B kept apart (the split road); the levels drop to zero at 1024, so what follows is a ramp (up to 1024 host samples) and then a silent tail.
Rendered renderRouted(const std::vector<int>& cuts) {
	constexpr int kTotal = 4096;
	fmx::Voice v = makeVoice(routedPatch(true), 220.0);
	v.setSplit(0b0010);
	Rendered out;
	out.left.assign(kTotal, 0.0f);
	out.right.assign(kTotal, 0.0f);
	std::vector<float> apartL(kTotal, 0.0f), apartR(kTotal, 0.0f);
	int at = 0;
	size_t which = 0;
	while (at < kTotal) {
		const int n = std::min(cuts[which++ % cuts.size()], kTotal - at);
		if (at == 1024) {
			v.setControls(routedPatch(false));
		}
		std::array<float*, 4> sl { nullptr, apartL.data() + at, nullptr, nullptr };
		std::array<float*, 4> sr { nullptr, apartR.data() + at, nullptr, nullptr };
		v.renderSplitStereo(out.left.data() + at, out.right.data() + at, sl.data(), sr.data(), n);
		at += n;
	}
	// THE SPLIT SLOT'S OWN SIGNAL RIDES AT THE END OF EACH EAR, so that one digest holds all three outputs.
	out.left.insert(out.left.end(), apartL.begin(), apartL.end());
	out.right.insert(out.right.end(), apartR.begin(), apartR.end());
	return out;
}

#if FEATHERS_PINNED_PLATFORM
uint64_t digestOf(const Rendered& r) {
	uint64_t h = 1469598103934665603ull; // FNV-1a over the bits
	for (const std::vector<float>* ch : { &r.left, &r.right }) {
		for (const float s : *ch) {
			uint32_t bits = 0;
			std::memcpy(&bits, &s, sizeof bits);
			for (int b = 0; b < 4; ++b) {
				h = (h ^ ((bits >> (8 * b)) & 0xffu)) * 1099511628211ull;
			}
		}
	}
	return h;
}
#endif

} // namespace

TEST_CASE("the call, pinned: a four-slot routed patch with Width, a split slot, a ramp and a silent tail renders the same bits whatever the call cuts, and exact zero at the end") {
	// EVERY CUT PATTERN SUMS TO 32, so the control change lands at the same sample in each (a change is taken at a call's start).
	const Rendered base = renderRouted({ 32 });
	const Rendered small = renderRouted({ 4 });
	const Rendered mixed = renderRouted({ 16, 8, 4, 4 });
	// A VALUE ASSERTION FIRST: it sounds, the ears differ (Width), the split slot has its own signal, and the tail is exact zero (the decimators' ring-out is cut).
	float peakL = 0.0f, peakR = 0.0f, apartPeak = 0.0f, earGap = 0.0f;
	for (int i = 0; i < 1024; ++i) {
		peakL = std::max(peakL, std::abs(base.left[static_cast<size_t>(i)]));
		peakR = std::max(peakR, std::abs(base.right[static_cast<size_t>(i)]));
		earGap = std::max(earGap, std::abs(base.left[static_cast<size_t>(i)] - base.right[static_cast<size_t>(i)]));
		apartPeak = std::max(apartPeak, std::abs(base.left[static_cast<size_t>(4096 + i)]));
	}
	CHECK(peakL > 0.1f);
	CHECK(peakR > 0.1f);
	CHECK(earGap > 0.01f);
	CHECK(apartPeak > 0.05f);
	for (int i = 1024 + 1024 + 700; i < 4096; ++i) { // the ramp ends by 2048 and the decimators' tail is cut a few hundred samples later
		REQUIRE(base.left[static_cast<size_t>(i)] == 0.0f);
		REQUIRE(base.right[static_cast<size_t>(i)] == 0.0f);
		REQUIRE(base.left[static_cast<size_t>(4096 + i)] == 0.0f);
	}
	// THEN THE CUTS, bit for bit.
	CHECK(base.left == small.left);
	CHECK(base.right == small.right);
	CHECK(base.left == mixed.left);
	CHECK(base.right == mixed.right);
#if FEATHERS_PINNED_PLATFORM
	// AND THE DIGEST TODAY'S CODE GIVES (taken before the call was split into stages): the whole output, both ears and the split slot, as bits.
	MESSAGE("routed patch digest " << digestOf(base));
	CHECK(digestOf(base) == kRoutedDigest);
#endif
}

TEST_CASE("the call in stages: slots D..C then B..A, and any other split of the order, are one pass to the bit, with a ramp running, Width up and a slot apart") {
	// A RAMP IS RUNNING (the levels change at the first call), so what is per call (the ramp's step, the phases) must advance once for the call and not once per stage.
	const auto run = [](const std::vector<std::pair<int, int>>& stages) {
		fmx::Voice v = makeVoice(routedPatch(true), 220.0);
		v.setSplit(0b0010);
		constexpr int kTotal = 1024;
		Rendered out;
		out.left.assign(kTotal, 0.0f);
		out.right.assign(kTotal, 0.0f);
		std::vector<float> apartL(kTotal, 0.0f), apartR(kTotal, 0.0f);
		for (int at = 0; at < kTotal; at += 32) {
			if (at == 128) {
				fmx::Controls c = routedPatch(true);
				c.slot[0].level = 0.4f;
				c.route[static_cast<size_t>(fmx::routeIndex(0, 1))].fm = 1.1f;
				v.setControls(c); // the ramp (up to 1024 host samples) is running from here
			}
			std::array<float*, 4> sl { nullptr, apartL.data() + at, nullptr, nullptr };
			std::array<float*, 4> sr { nullptr, apartR.data() + at, nullptr, nullptr };
			if (stages.empty()) {
				v.renderSplitStereo(out.left.data() + at, out.right.data() + at, sl.data(), sr.data(), 32);
				continue;
			}
			// THE SAME CALL AS renderSplitStereo MAKES IT, in stages: the split buffers are what that entry point installs.
			v.renderSplitStereo(nullptr, nullptr, sl.data(), sr.data(), 0); // installs the split outputs; a call of no samples renders nothing
			REQUIRE(v.beginCall(out.left.data() + at, out.right.data() + at, 32, true, true));
			for (const auto& [hi, lo] : stages) {
				v.renderSlots(hi, lo);
			}
			v.endCall();
		}
		out.left.insert(out.left.end(), apartL.begin(), apartL.end());
		out.right.insert(out.right.end(), apartR.begin(), apartR.end());
		return out;
	};
	const Rendered whole = run({});
	float peak = 0.0f;
	for (const float x : whole.left) {
		peak = std::max(peak, std::abs(x));
	}
	REQUIRE(peak > 0.1f);
	const Rendered halves = run({ { 3, 2 }, { 1, 0 } });
	CHECK(whole.left == halves.left);
	CHECK(whole.right == halves.right);
	const Rendered singles = run({ { 3, 3 }, { 2, 2 }, { 1, 1 }, { 0, 0 } });
	CHECK(whole.left == singles.left);
	CHECK(whole.right == singles.right);
	// A STAGE RANGE THAT SKIPS A SLOT IS NOT ONE PASS (non-vacuous: leaving B out changes the output), so the equalities above say something.
	const Rendered missing = run({ { 3, 2 }, { 0, 0 } });
	CHECK(whole.left != missing.left);
}

// ---------------------------------------------------------------------------------------------------------------------------------------------------------------------
// A MODULATOR FROM OUTSIDE: slot B is not rendered in the kernel and its signal (4x) is the caller's.
namespace {

constexpr double kInnerRate = 4.0 * kRate;
constexpr float kExtIndex = 0.3f;

/// A takes FM from B at `index` cycles; B is the caller's (not rendered here), C and D are Off. A is a plain sine at the note.
fmx::Controls extPatch(float index, float phaseTurns = 0.0f) {
	fmx::Controls c;
	c.slot[0].phaseTurns = phaseTurns;
	for (size_t i = 1; i < 4; ++i) {
		c.slot[i].kind = i == 1 ? fmx::Kind::Basic : fmx::Kind::Off; // B is the caller's, but not Off: the routes from an Off slot are dropped
		c.slot[i].level = 0.0f;
	}
	c.route[0].fm = index;
	return c;
}

struct ExtRun {
	std::vector<float> out;
	std::array<float, 8> slope {};   // the slope bound of the signal of B at each call (first eight)
	std::array<double, 8> deviation {};
	std::array<float, 8> scale {};
	size_t calls = 0;
};

/// The voice with B from outside: `sig` is B at 4x (one value per inner sample), the calls are cut as `cuts` says (each a multiple of four host samples, repeating).
ExtRun renderExt(const fmx::Controls& c, const std::vector<float>& sig, int hostTotal, const std::vector<int>& cuts, bool useExt = true) {
	fmx::Voice v = makeVoice(c, 480.0);
	v.setExternalSenders(useExt ? static_cast<uint8_t>(2) : static_cast<uint8_t>(0));
	ExtRun r;
	r.out.assign(static_cast<size_t>(hostTotal), 0.0f);
	size_t ci = 0;
	for (int at = 0; at < hostTotal;) {
		const int n = std::min(cuts[ci++ % cuts.size()], hostTotal - at);
		REQUIRE(v.beginCall(r.out.data() + at, nullptr, n, false, false));
		if (useExt) {
			v.setExternal(1, sig.data() + 4 * at);
		}
		v.renderSlots(fmx::kSlots - 1, 0);
		v.endCall();
		if (r.calls < r.slope.size()) {
			r.slope[r.calls] = v.externalSlopeForTest(1);
			r.deviation[r.calls] = v.deviationForTest(0);
			r.scale[r.calls] = v.fmScaleForTest(0);
		}
		++r.calls;
		at += n;
	}
	return r;
}

} // namespace

TEST_CASE("an external modulator: a constant c from outside is a phase offset of I c cycles, sample by sample after it settles, and the same in phase as a start phase of I c") {
	const float c = 0.5f;
	constexpr int kHost = kTotal + 96; // the projection window ends at kTotal
	const std::vector<float> sig(static_cast<size_t>(4 * kHost), c);
	const ExtRun with = renderExt(extPatch(kExtIndex), sig, kHost, { 32 });
	const ExtRun plain = renderExt(extPatch(0.0f), sig, kHost, { 32 }, false);
	// THE EXPECTED, RESTATED: the plain voice's own sine is sin(2 pi f (t - d)) for the filter delay d of the decimator, so with a phase offset of I c cycles each sample is that sine's value
	// at (f (t - d) + I c). We find f (t - d) from the plain output (its phase by projection onto 480 Hz over whole cycles), then restate the expectation per sample.
	const auto phaseOf = [&](const std::vector<float>& x) {
		double sc = 0.0, ss = 0.0;
		for (int i = kSkip; i < kSkip + kWindow; ++i) {
			const double t = static_cast<double>(i) / kRate;
			sc += static_cast<double>(x[static_cast<size_t>(i)]) * std::cos(2.0 * kPi * 480.0 * t);
			ss += static_cast<double>(x[static_cast<size_t>(i)]) * std::sin(2.0 * kPi * 480.0 * t);
		}
		return std::atan2(sc, ss); // x = A sin(w t + phi): ss ~ A cos(phi), sc ~ A sin(phi)
	};
	const double phi0 = phaseOf(plain.out);
	const double phi1 = phaseOf(with.out);
	double delta = phi1 - phi0;
	delta -= 2.0 * kPi * std::round(delta / (2.0 * kPi));
	CAPTURE(delta);
	CHECK(std::abs(delta - 2.0 * kPi * static_cast<double>(kExtIndex) * static_cast<double>(c)) < 0.01);
	// PER SAMPLE: the plain voice's sine, moved on by I c cycles.
	const double amp = 0.0 + rms(plain.out, kSkip, kWindow) * std::sqrt(2.0);
	double worst = 0.0;
	for (int i = kSkip; i < kHost; ++i) {
		const double t = static_cast<double>(i) / kRate;
		const double want = amp * std::sin(2.0 * kPi * 480.0 * t + phi0 + 2.0 * kPi * static_cast<double>(kExtIndex) * static_cast<double>(c));
		worst = std::max(worst, std::abs(static_cast<double>(with.out[static_cast<size_t>(i)]) - want));
	}
	CHECK(worst < 2e-3);
	// And against the kernel's own start phase (the same offset by another road).
	const ExtRun offset = renderExt(extPatch(0.0f, kExtIndex * c), sig, kHost, { 32 }, false);
	double apart = 0.0;
	for (int i = kSkip; i < kHost; ++i) {
		apart = std::max(apart, static_cast<double>(std::abs(with.out[static_cast<size_t>(i)] - offset.out[static_cast<size_t>(i)])));
	}
	CHECK(apart < 2e-5);
	// NON-VACUOUS: without the offset the output is a different signal.
	double moved = 0.0;
	for (int i = kSkip; i < kHost; ++i) {
		moved = std::max(moved, static_cast<double>(std::abs(with.out[static_cast<size_t>(i)] - plain.out[static_cast<size_t>(i)])));
	}
	CHECK(moved > 0.3);
}

TEST_CASE("an external modulator: a slot taken from outside counts as used, so the receiver is rendered, and a signal that has not arrived reads as silence") {
	constexpr int kHost = 512;
	std::vector<float> out(kHost);
	fmx::Voice v = makeVoice(extPatch(kExtIndex), 480.0);
	v.setExternalSenders(2);
	for (int at = 0; at < kHost; at += 32) {
		REQUIRE(v.beginCall(out.data() + at, nullptr, 32, false, false));
		v.renderSlots(3, 0); // no setExternal: silence
		v.endCall();
		CHECK(v.renderedForTest(0));
		CHECK(v.renderedForTest(1)); // B is used: a used slot takes from it
		CHECK_FALSE(v.renderedForTest(2));
	}
	CHECK(rms(out, 256, 256) > 0.5); // the plain sine
	// With no route from B, B is not used, whatever stands there.
	fmx::Voice w = makeVoice(extPatch(0.0f), 480.0);
	w.setExternalSenders(2);
	REQUIRE(w.beginCall(out.data(), nullptr, 32, false, false));
	w.renderSlots(3, 0);
	w.endCall();
	CHECK_FALSE(w.renderedForTest(1));
}

TEST_CASE("an external modulator: the slope bound is index x the most the signal moves per inner step x the inner rate, measured once per call, and it sets the 70 kHz scale") {
	constexpr int kHost = 256;
	const double index = static_cast<double>(kExtIndex);
	// A RAMP of 2^-10 per inner sample: every step is exactly that.
	std::vector<float> ramp(static_cast<size_t>(4 * kHost));
	for (size_t j = 0; j < ramp.size(); ++j) {
		ramp[j] = static_cast<float>(j + 1) / 1024.0f; // the first step from the voice's silence is 2^-10 too
	}
	const ExtRun r = renderExt(extPatch(kExtIndex), ramp, kHost, { 32 });
	// THE BOUND IN FORCE IS THE WINDOW BEFORE'S (32 host samples = one call here): nothing in the first window of a note, the ramp's step after.
	CHECK(r.slope[0] == 0.0f);
	CHECK(r.deviation[0] == 0.0);
	for (size_t k = 1; k < 8; ++k) {
		CHECK(r.slope[k] == doctest::Approx(1.0 / 1024.0).epsilon(1e-6));
		CHECK(r.deviation[k] == doctest::Approx(index * (1.0 / 1024.0) * kInnerRate).epsilon(1e-5));
		CHECK(r.scale[k] == 1.0f); // 56 Hz of deviation: far under the cap
	}
	// A SINE of 3 kHz at 0.5: the largest step is 2 A sin(pi f / inner rate), which a call of 128 inner samples (two periods) reaches to within cos(pi f / inner rate).
	std::vector<float> sine(static_cast<size_t>(4 * kHost));
	for (size_t j = 0; j < sine.size(); ++j) {
		sine[j] = 0.5f * static_cast<float>(std::sin(2.0 * kPi * 3000.0 * static_cast<double>(j) / kInnerRate));
	}
	const ExtRun s = renderExt(extPatch(kExtIndex), sine, kHost, { 32 });
	const double bound = 2.0 * 0.5 * std::sin(kPi * 3000.0 / kInnerRate);
	for (size_t k = 1; k < 8; ++k) {
		CHECK(s.slope[k] <= bound * 1.0001);
		CHECK(s.slope[k] >= bound * 0.995);
		CHECK(s.deviation[k] == doctest::Approx(index * static_cast<double>(s.slope[k]) * kInnerRate).epsilon(1e-6));
	}
	// A STEP OF 1 EVERY SAMPLE (a square at the inner Nyquist) at index 0.5 deviates 0.5 x 1 x 192000 = 96000 Hz: the cap scales the index to (70000 - 480) / 96000.
	std::vector<float> square(static_cast<size_t>(4 * kHost));
	for (size_t j = 0; j < square.size(); ++j) {
		square[j] = (j % 2 == 0) ? 0.5f : -0.5f;
	}
	const ExtRun q = renderExt(extPatch(0.5f), square, kHost, { 32 });
	for (size_t k = 1; k < 8; ++k) {
		CHECK(q.slope[k] == 1.0f);
		CHECK(q.deviation[k] == doctest::Approx(0.5 * 1.0 * kInnerRate).epsilon(1e-9));
		CHECK(q.scale[k] == doctest::Approx(static_cast<float>((70000.0 - 480.0) / 96000.0)).epsilon(1e-5));
	}
}

TEST_CASE("an external modulator: the result is the same whatever the call cuts, with a sine from outside") {
	constexpr int kHost = 2048;
	std::vector<float> sig(static_cast<size_t>(4 * kHost));
	for (size_t j = 0; j < sig.size(); ++j) {
		sig[j] = 0.4f * static_cast<float>(std::sin(2.0 * kPi * 150.0 * static_cast<double>(j) / kInnerRate));
	}
	const ExtRun whole = renderExt(extPatch(0.05f), sig, kHost, { 32 });
	for (const std::vector<int>& cuts : { std::vector<int> { 4 }, std::vector<int> { 16, 8, 4, 4 }, std::vector<int> { 12, 20 } }) {
		const ExtRun cut = renderExt(extPatch(0.05f), sig, kHost, cuts);
		CHECK(cut.out == whole.out);
	}
	CHECK(rms(whole.out, 512, 512) > 0.5);
}

// ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------
// THE PHASE WARPS IN THE VOICE (dsp/fm_phase_warps.h): each case restates the slot's inner samples from the header's own functions (a sine of the warped phase times the gain) at the 4x rate, through the
// voice's own decimator, and compares the voice with it.

namespace {

namespace wp = feathers::fmwarp;
using wp::PhaseWarp;

constexpr double kTwoTo64 = 18446744073709551616.0;

/// THE FIXED-POINT PHASE the voice keeps, restated: 2^64 per cycle, the step the fractional cycles per inner sample.
uint64_t stepOf(double cyclesPerInner) { return static_cast<uint64_t>((cyclesPerInner - std::floor(cyclesPerInner)) * kTwoTo64); }

struct WarpPair {
	PhaseWarp type[2] = { PhaseWarp::None, PhaseWarp::None };
	float amount[2] = { 0.0f, 0.0f };
	float var[2] = { 0.0f, 0.0f };
};

/// THE SLOT'S OUTPUT RESTATED: `read(p)` is the value the slot reads at warped phase p; the two warps go first-then-second (`swap` reverses them), `fmAdd(j)` is the routed phase modulation added after them.
std::vector<float> restated(double noteHz, double ratio, const WarpPair& w, int samples, const std::function<float(double)>& read, bool swap = false, const std::function<double(int)>& fmAdd = {}) {
	const double innerRate = kRate * 4.0;
	const uint64_t inc = stepOf(noteHz * ratio / innerRate);
	const wp::Prepared a = wp::prepare(w.type[0], w.amount[0], w.var[0]);
	const wp::Prepared b = wp::prepare(w.type[1], w.amount[1], w.var[1]);
	std::vector<float> inner(static_cast<size_t>(samples) * 4);
	uint64_t ph = 0;
	for (size_t j = 0; j < inner.size(); ++j) {
		ph += inc;
		double p = static_cast<double>(ph) * (1.0 / kTwoTo64);
		const wp::Warped w1 = wp::apply(swap ? b : a, p);
		const wp::Warped w2 = wp::apply(swap ? a : b, w1.phase);
		p = w2.phase;
		if (fmAdd) {
			p += fmAdd(static_cast<int>(j));
		}
		inner[j] = read(p) * (w1.gain * w2.gain);
	}
	feathers::Halfband4x dec;
	std::vector<float> out(static_cast<size_t>(samples));
	for (int at = 0; at < samples; at += 32) {
		const int n = std::min(32, samples - at);
		dec.decimate(inner.data() + static_cast<size_t>(at) * 4, out.data() + at, n);
	}
	return out;
}

float sineAt(double p) { return static_cast<float>(std::sin(2.0 * kPi * p)); }

fmx::Controls sineSlot(const WarpPair& w) {
	fmx::Controls c;
	c.slot[0].level = 1.0f;
	c.slot[0].warp = { fmx::PhaseWarpSpec { w.type[0], w.amount[0], w.var[0] }, fmx::PhaseWarpSpec { w.type[1], w.amount[1], w.var[1] } };
	c.slot[1].level = 0.0f;
	return c;
}

constexpr PhaseWarp kAllWarps[] = { PhaseWarp::Bend, PhaseWarp::Asym, PhaseWarp::PulseWidth, PhaseWarp::SyncWindow, PhaseWarp::Mirror, PhaseWarp::Filter, PhaseWarp::Clip };
const char* nameOf(PhaseWarp t) {
	static const char* n[] = { "None", "Bend", "Asym", "PulseWidth", "SyncWindow", "Mirror", "Filter", "Clip" };
	return n[static_cast<int>(t)];
}

double worstDiff(const std::vector<float>& a, const std::vector<float>& b, size_t from = 0) {
	REQUIRE(a.size() == b.size());
	double d = 0.0;
	for (size_t i = from; i < a.size(); ++i) {
		d = std::max(d, std::fabs(static_cast<double>(a[i]) - static_cast<double>(b[i])));
	}
	return d;
}

} // namespace

TEST_CASE("phase warps: each of the seven types on a sine is the sine of the header's warped phase times its gain, through the voice's decimator") {
	for (PhaseWarp t : kAllWarps) {
		for (float amount : { 0.3f, 0.75f }) {
			INFO(nameOf(t), " amount ", amount);
			WarpPair w;
			w.type[0] = t;
			w.amount[0] = amount;
			fmx::Voice v = makeVoice(sineSlot(w), 220.0);
			const std::vector<float> got = renderMono(v, 2048);
			const std::vector<float> want = restated(220.0, 1.0, w, 2048, sineAt);
			CHECK(worstDiff(got, want, 64) < 2e-4); // the sine table's own interpolation is under 2e-6; the rest is the decimator's identical filter
			// NOT VACUOUS: the warped slot is not the plain sine.
			fmx::Voice plain = makeVoice(sineSlot(WarpPair {}), 220.0);
			CHECK(worstDiff(got, renderMono(plain, 2048), 64) > 0.02);
		}
	}
}

TEST_CASE("phase warps: the first slot acts on the read phase and the second on what it made; the other order is another sound, and each is its restatement") {
	WarpPair w;
	w.type[0] = PhaseWarp::Bend;
	w.amount[0] = 0.7f;
	w.type[1] = PhaseWarp::PulseWidth;
	w.amount[1] = 0.6f;
	WarpPair swapped = w;
	std::swap(swapped.type[0], swapped.type[1]);
	std::swap(swapped.amount[0], swapped.amount[1]);
	fmx::Voice v = makeVoice(sineSlot(w), 220.0), s = makeVoice(sineSlot(swapped), 220.0);
	const std::vector<float> got = renderMono(v, 2048), gotSwapped = renderMono(s, 2048);
	CHECK(worstDiff(got, restated(220.0, 1.0, w, 2048, sineAt), 64) < 2e-4);
	CHECK(worstDiff(gotSwapped, restated(220.0, 1.0, swapped, 2048, sineAt), 64) < 2e-4);
	CHECK(worstDiff(got, gotSwapped, 64) > 0.05);
	// the restatement with the order reversed is the swapped patch (so the restatement itself can tell the orders apart)
	CHECK(worstDiff(restated(220.0, 1.0, w, 2048, sineAt, true), restated(220.0, 1.0, swapped, 2048, sineAt), 0) < 1e-6);
}

TEST_CASE("phase warps: the routed phase modulation is added to the warped phase, and the slot's gain multiplies in") {
	WarpPair w;
	w.type[0] = PhaseWarp::Filter;
	w.amount[0] = 0.5f;
	fmx::Controls c = sineSlot(w);
	c.slot[1].coarseSemitones = 12.0f; // B a sine an octave up, silent in the mix, modulating A
	c.route[static_cast<size_t>(fmx::routeIndex(0, 1))].fm = 0.15f;
	fmx::Voice v = makeVoice(c, 220.0);
	const std::vector<float> got = renderMono(v, 2048);
	// B's inner signal restated: a sine at 2 x the note.
	const uint64_t incB = stepOf(440.0 / (kRate * 4.0));
	const auto fm = [&](int j) {
		const uint64_t phB = incB * static_cast<uint64_t>(j + 1);
		return 0.15 * std::sin(2.0 * kPi * static_cast<double>(phB) * (1.0 / kTwoTo64)) * static_cast<double>(v.fmScaleForTest(0));
	};
	CHECK(v.fmScaleForTest(0) == 1.0f);
	const std::vector<float> want = restated(220.0, 1.0, w, 2048, sineAt, false, fm);
	CHECK(worstDiff(got, want, 64) < 3e-4);
	// PM BEFORE THE WARP would be another sound: the warp of (phase + modulation).
	const std::vector<float> before = [&] {
		const double innerRate = kRate * 4.0;
		const uint64_t inc = stepOf(220.0 / innerRate);
		const wp::Prepared a = wp::prepare(w.type[0], w.amount[0], 0.0f);
		std::vector<float> inner(2048 * 4);
		uint64_t ph = 0;
		for (size_t j = 0; j < inner.size(); ++j) {
			ph += inc;
			const double p = static_cast<double>(ph) * (1.0 / kTwoTo64) + fm(static_cast<int>(j));
			const wp::Warped w1 = wp::apply(a, p - std::floor(p));
			inner[j] = sineAt(w1.phase) * w1.gain;
		}
		feathers::Halfband4x dec;
		std::vector<float> out(2048);
		for (int at = 0; at < 2048; at += 32) {
			dec.decimate(inner.data() + static_cast<size_t>(at) * 4, out.data() + at, 32);
		}
		return out;
	}();
	CHECK(worstDiff(got, before, 64) > 0.05);
}

TEST_CASE("phase warps: the mip is the one for the note times both warps' speed-ups, by value") {
	const double hz = 70.0;
	struct Row {
		PhaseWarp a, b;
		float amountA, amountB;
	};
	const Row rows[] = { { PhaseWarp::None, PhaseWarp::None, 0, 0 }, { PhaseWarp::Bend, PhaseWarp::None, 1.0f, 0 }, { PhaseWarp::Bend, PhaseWarp::SyncWindow, 0.8f, 0.9f }, { PhaseWarp::Mirror, PhaseWarp::Filter, 0.2f, 1.0f },
		                 { PhaseWarp::Clip, PhaseWarp::PulseWidth, 1.0f, 1.0f } };
	for (const Row& r : rows) {
		INFO(nameOf(r.a), " + ", nameOf(r.b));
		fmx::Controls c;
		c.slot[0].shapes = { 0.0f, 0.0f, 1.0f, 0.0f };
		c.slot[0].level = 1.0f;
		c.slot[0].warp = { fmx::PhaseWarpSpec { r.a, r.amountA, 0.0f }, fmx::PhaseWarpSpec { r.b, r.amountB, 0.0f } };
		fmx::Voice v = makeVoice(c, hz);
		(void)renderMono(v, 64);
		const double top = hz * wp::speedUp(r.a, r.amountA, 0.0f) * wp::speedUp(r.b, r.amountB, 0.0f);
		CHECK(v.mipForTest(0) == feathers::shapesMipFor(top, kRate));
	}
	// AND THE SPEED-UP CHANGES THE MIP (the rows above are not all the same mip).
	fmx::Controls plain;
	plain.slot[0].shapes = { 0.0f, 0.0f, 1.0f, 0.0f };
	fmx::Voice vp = makeVoice(plain, hz);
	(void)renderMono(vp, 64);
	fmx::Controls fast = plain;
	fast.slot[0].warp[0] = { PhaseWarp::Bend, 1.0f, 0.0f };
	fast.slot[0].warp[1] = { PhaseWarp::Filter, 1.0f, 0.0f };
	fmx::Voice vf = makeVoice(fast, hz);
	(void)renderMono(vf, 64);
	CHECK(vf.mipForTest(0) > vp.mipForTest(0));
}

TEST_CASE("phase warps: amount 0 is None to the bit for every type but Mirror, and None everywhere is the plain slot to the bit") {
	fmx::Controls plain;
	plain.slot[0].shapes = { 0.0f, 0.3f, 1.0f, 0.2f };
	plain.slot[0].level = 1.0f;
	fmx::Voice vp = makeVoice(plain, 330.0);
	const std::vector<float> base = renderMono(vp, 1024);
	for (PhaseWarp t : kAllWarps) {
		INFO(nameOf(t));
		fmx::Controls c = plain;
		c.slot[0].warp[0] = { t, 0.0f, 0.0f };
		fmx::Voice v = makeVoice(c, 330.0);
		const std::vector<float> got = renderMono(v, 1024);
		if (t == PhaseWarp::Mirror) {
			CHECK(worstDiff(got, base) > 0.05);
		}
		else {
			CHECK(std::memcmp(got.data(), base.data(), got.size() * sizeof(float)) == 0);
		}
	}
	fmx::Controls none = plain;
	none.slot[0].warp[0] = { PhaseWarp::None, 0.9f, 0.5f }; // an amount under a None type is nothing
	fmx::Voice vn = makeVoice(none, 330.0);
	const std::vector<float> got = renderMono(vn, 1024);
	CHECK(std::memcmp(got.data(), base.data(), got.size() * sizeof(float)) == 0);
}

TEST_CASE("phase warps: a moving amount gives the same samples for any call cut, and the amount ramps as a line") {
	std::vector<float> first;
	for (int cut : { 4, 12, 20, 32 }) {
		fmx::Controls a;
		a.slot[0].shapes = { 0.0f, 0.0f, 1.0f, 0.0f };
		a.slot[0].level = 1.0f;
		a.slot[0].warp[0] = { PhaseWarp::Bend, 0.1f, 0.0f };
		a.slot[0].warp[1] = { PhaseWarp::Filter, 0.2f, 0.0f };
		fmx::Voice v = makeVoice(a, 150.0);
		fmx::Controls b = a;
		b.slot[0].warp[0].amount = 0.9f;
		b.slot[0].warp[1].amount = 0.7f;
		std::vector<float> out(3840);
		for (int at = 0; at < 3840; at += cut) {
			if (at == 1920) {
				v.setControls(b);
			}
			v.renderMono(out.data() + at, std::min(cut, 3840 - at));
		}
		if (cut == 4) {
			first = out;
		}
		else {
			CHECK(std::memcmp(first.data(), out.data(), out.size() * sizeof(float)) == 0);
		}
	}
	// THE MOVE IS HEARD: before and after the change the slots differ.
	CHECK(worstDiff(std::vector<float>(first.begin(), first.begin() + 512), std::vector<float>(first.begin() + 3000, first.begin() + 3512)) > 0.05);
}

TEST_CASE("phase warps: a Table slot and a Sub slot take them as a sine does, and Noise ignores them") {
	WarpPair w;
	w.type[0] = PhaseWarp::Asym;
	w.amount[0] = 0.6f;
	w.type[1] = PhaseWarp::SyncWindow;
	w.amount[1] = 0.5f;
	// SUB: a sine an octave below the note.
	{
		fmx::Controls c;
		c.slot[0].kind = fmx::Kind::Sub;
		c.slot[0].octave = -1;
		c.slot[0].level = 1.0f;
		c.slot[0].warp = { fmx::PhaseWarpSpec { w.type[0], w.amount[0], 0.0f }, fmx::PhaseWarpSpec { w.type[1], w.amount[1], 0.0f } };
		fmx::Voice v = makeVoice(c, 440.0);
		CHECK(worstDiff(renderMono(v, 2048), restated(440.0, 0.5, w, 2048, sineAt), 64) < 2e-4);
	}
	// TABLE: a one-frame table of a sine (its mip-0 row is a sine to float precision).
	{
		std::vector<float> src(feathers::TableSet::kSourceLength);
		for (size_t n = 0; n < src.size(); ++n) {
			src[n] = static_cast<float>(0.5 * std::sin(2.0 * kPi * static_cast<double>(n) / static_cast<double>(src.size())));
		}
		const auto set = feathers::TableSet::build(src.data(), 1);
		fmx::Controls c;
		c.slot[0].kind = fmx::Kind::Table;
		c.slot[0].table = set.get();
		c.slot[0].tableSerial = set->buildSerial();
		c.slot[0].level = 1.0f;
		c.slot[0].warp = { fmx::PhaseWarpSpec { w.type[0], w.amount[0], 0.0f }, fmx::PhaseWarpSpec { w.type[1], w.amount[1], 0.0f } };
		fmx::Voice v = makeVoice(c, 110.0);
		const std::vector<float> want = restated(110.0, 1.0, w, 2048, [](double p) { return 0.5f * sineAt(p); });
		CHECK(worstDiff(renderMono(v, 2048), want, 64) < 3e-4);
	}
	// NOISE: the warps are not read.
	{
		fmx::Controls plain;
		plain.slot[0].kind = fmx::Kind::Noise;
		plain.slot[0].level = 1.0f;
		fmx::Controls warped = plain;
		warped.slot[0].warp = { fmx::PhaseWarpSpec { PhaseWarp::Clip, 1.0f, 0.0f }, fmx::PhaseWarpSpec { PhaseWarp::Bend, 1.0f, 0.0f } };
		fmx::Voice a = makeVoice(plain, 440.0), b = makeVoice(warped, 440.0);
		const std::vector<float> x = renderMono(a, 1024), y = renderMono(b, 1024);
		CHECK(std::memcmp(x.data(), y.data(), x.size() * sizeof(float)) == 0);
		CHECK(rms(x, 0, 1024) > 0.05);
	}
}

// ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------
// THE PART COUNT AT ONE: THE PIN EVERY LATER STEP OF THE PER-SLOT STACK MUST KEEP. A slot carries a part count; the kernel renders one part whatever it says (for now), and a count of 1 is the voice as it was before the
// field existed. Fourteen configurations are rendered, every output buffer is hashed, and the hash is pinned on the platform that pins bits, from a build that had no such field.

namespace {

#if FEATHERS_PINNED_PLATFORM
uint64_t fnvOf(const std::vector<float>& x, uint64_t h) {
	for (float v : x) {
		uint32_t b;
		std::memcpy(&b, &v, 4);
		for (int i = 0; i < 4; ++i) {
			h = (h ^ ((b >> (8 * i)) & 0xFFu)) * 1099511628211ull;
		}
	}
	return h;
}
#endif

std::vector<float> monoOf(fmx::Voice& v, int host) {
	std::vector<float> out(static_cast<size_t>(host));
	for (int at = 0; at < host; at += 32) {
		v.renderMono(out.data() + at, std::min(32, host - at));
	}
	return out;
}

/// THE FOURTEEN CONFIGURATIONS (`parts` set on every slot that is on): returns each one's output, mono, both ears or the slots kept apart, so that every road of the kernel is in the hash.
std::vector<std::vector<float>> pinnedRenders(int parts) {
	std::vector<std::vector<float>> all;
	const auto withParts = [&](fmx::Controls c) {
		for (fmx::SlotControls& s : c.slot) {
			s.parts = parts;
		}
		return c;
	};
	const auto basic = [](const ShapesMix& shapes) {
		fmx::Controls c;
		c.slot[0].shapes = shapes;
		c.slot[0].level = 1.0f;
		return c;
	};
	std::vector<fmx::Controls> mono;
	mono.push_back(basic({ 1.0f, 0.0f, 0.0f, 0.0f }));                                  // 0 a sine
	mono.push_back(basic({ 0.0f, 0.0f, 1.0f, 0.0f }));                                  // 1 a saw
	mono.push_back(basic({ 0.2f, 0.5f, 0.7f, 0.3f }));                                  // 2 the three shapes and a sine
	{
		fmx::Controls c = basic({ 0.0f, 0.0f, 1.0f, 0.0f });
		c.slot[0].coarseSemitones = 7.3f;
		c.slot[0].fineCents = -12.0f;
		c.slot[0].phaseTurns = 0.3f;
		mono.push_back(c);                                                              // 3 a pitch offset and a start phase
	}
	{
		fmx::Controls c;
		c.slot[0].kind = fmx::Kind::Sub;
		c.slot[0].octave = -2;
		c.slot[0].level = 0.8f;
		mono.push_back(c);                                                              // 4 a sub
	}
	{
		fmx::Controls c;
		c.slot[0].kind = fmx::Kind::Noise;
		c.slot[0].level = 0.7f;
		c.slot[0].color = 0.4f;
		mono.push_back(c);                                                              // 5 noise
	}
	{
		fmx::Controls c = basic({ 0.0f, 0.0f, 1.0f, 0.0f });
		c.slot[0].warp[0] = { fmwarp::PhaseWarp::Bend, 0.6f, 0.0f };
		c.slot[0].warp[1] = { fmwarp::PhaseWarp::Clip, 0.3f, 0.0f };
		mono.push_back(c);                                                              // 6 two phase warps
	}
	{
		fmx::Controls c = basic({ 0.0f, 0.0f, 1.0f, 0.0f });
		c.slot[0].warp[0] = { fmedge::kSync, 0.4f, 0.0f };
		mono.push_back(c);                                                              // 7 a hard sync (the edge instantiation)
	}
	{
		fmx::Controls c = basic({ 1.0f, 0.0f, 0.0f, 0.0f });
		c.slot[1].coarseSemitones = 12.0f;
		c.slot[1].level = 0.5f;
		c.route[static_cast<size_t>(fmx::routeIndex(0, 1))].fm = 0.4f;
		c.route[static_cast<size_t>(fmx::routeIndex(0, 1))].am = 0.3f;
		mono.push_back(c);                                                              // 8 FM and AM from B into A
	}
	{
		fmx::Controls c = basic({ 0.0f, 1.0f, 0.0f, 0.0f });
		c.slot[1].coarseSemitones = 19.0f;
		c.slot[1].level = 0.4f;
		c.slot[2].kind = fmx::Kind::Sub;
		c.slot[2].level = 0.3f;
		c.route[static_cast<size_t>(fmx::routeIndex(0, 1))].ring = 0.6f;
		c.route[static_cast<size_t>(fmx::routeIndex(1, 2))].fm = 0.2f;
		mono.push_back(c);                                                              // 9 ring and a chain of FM through three slots
	}
	for (const fmx::Controls& c : mono) {
		fmx::Voice v = makeVoice(withParts(c), 261.6, 11);
		all.push_back(monoOf(v, 2048));
	}
	{
		// 10 A TABLE: three frames of noise at Position 0.3, with its levelling and the fundamental taken out.
		std::vector<float> src(static_cast<size_t>(3) * TableSet::kSourceLength);
		uint32_t z = 12345u;
		for (float& x : src) {
			z = z * 1664525u + 1013904223u;
			x = static_cast<float>(static_cast<double>(z >> 8) / 16777216.0 - 0.5);
		}
		const auto set = TableSet::build(src.data(), 3);
		fmx::Controls c;
		c.slot[0].kind = fmx::Kind::Table;
		c.slot[0].table = set.get();
		c.slot[0].tableSerial = set->buildSerial();
		c.slot[0].position = 0.3f;
		c.slot[0].level = 1.0f;
		c.slot[0].frameNormalize = true;
		c.slot[0].removeFundamental = true;
		fmx::Voice v = makeVoice(withParts(c), 130.8, 3);
		all.push_back(monoOf(v, 2048));
	}
	{
		// 11 A CHANGE UNDER A RAMP: the controls move half way through, the ramp as long as it was since the last change.
		fmx::Controls c = basic({ 0.0f, 0.0f, 1.0f, 0.0f });
		fmx::Voice v = makeVoice(withParts(c), 220.0, 5);
		std::vector<float> out(2048);
		for (int at = 0; at < 2048; at += 32) {
			if (at == 1024) {
				fmx::Controls d = c;
				d.slot[0].shapes = { 0.0f, 1.0f, 0.0f, 0.0f };
				d.slot[0].coarseSemitones = 5.0f;
				d.slot[0].warp[0] = { fmwarp::PhaseWarp::Asym, 0.5f, 0.0f };
				v.setControls(withParts(d));
			}
			v.renderMono(out.data() + at, 32);
		}
		all.push_back(out);
	}
	{
		// 12 BOTH EARS: Width up and an FM into A, so the two ears are rendered apart.
		fmx::Controls c = basic({ 0.0f, 0.0f, 1.0f, 0.0f });
		c.slot[1].coarseSemitones = 12.0f;
		c.slot[1].level = 0.3f;
		c.route[static_cast<size_t>(fmx::routeIndex(0, 1))].fm = 0.5f;
		c.width = 0.7f;
		fmx::Voice v = makeVoice(withParts(c), 330.0, 9);
		std::vector<float> l(2048), r(2048);
		for (int at = 0; at < 2048; at += 32) {
			v.renderStereo(l.data() + at, r.data() + at, 32);
		}
		all.push_back(l);
		all.push_back(r);
	}
	{
		// 13 SLOTS KEPT APART: A and C out on their own, B in the mix.
		fmx::Controls c = basic({ 0.0f, 0.0f, 1.0f, 0.0f });
		c.slot[1].level = 0.5f;
		c.slot[1].coarseSemitones = 7.0f;
		c.slot[2].shapes = { 0.0f, 1.0f, 0.0f, 0.0f };
		c.slot[2].coarseSemitones = -12.0f;
		c.slot[2].level = 0.6f;
		fmx::Voice v = makeVoice(withParts(c), 196.0, 2);
		v.setSplit(0b0101);
		std::vector<float> mix(1024), a(1024), cc(1024), z(1024);
		for (int at = 0; at < 1024; at += 32) {
			float* outs[fmx::kSlots] = { a.data() + at, nullptr, cc.data() + at, nullptr };
			v.renderSplitMono(mix.data() + at, outs, 32);
		}
		all.push_back(mix);
		all.push_back(a);
		all.push_back(cc);
	}
	return all;
}

} // namespace

TEST_CASE("part count: a count of 1 sounds in every configuration (the pin is not on silence)") {
	const auto base = pinnedRenders(1);
	REQUIRE(base.size() == 17); // fourteen configurations, seventeen buffers
	for (size_t i = 0; i < base.size(); ++i) {
		INFO("configuration ", i);
		CHECK(rms(base[i], 0, static_cast<int>(base[i].size())) > 0.0f);
	}
}

#if FEATHERS_PINNED_PLATFORM
TEST_CASE("part count: the fourteen configurations at a count of 1 hash to what the voice made before the field existed") {
	uint64_t h = 1469598103934665603ull;
	for (const std::vector<float>& x : pinnedRenders(1)) {
		h = fnvOf(x, h);
	}
	CHECK(h == 11536111983515085547ull);
}
#endif

// THE FM VOICE'S FORCED-INLINE COPIES OF THE TABLE READS (`dsp/fm_voice_reads.h`) AGAINST THE ORIGINALS in `basic_shapes.h`: bit for bit on a grid, so the copies cannot drift.
#include "dsp/fm_voice_reads.h"

TEST_CASE("the voice's inline table reads equal basic_shapes.h's, bit for bit, over a grid of weights, mips and phases") {
	warmShapeTables();
	const float weightSets[][4] = { { 1, 0, 0, 0 }, { 0, 1, 0, 0 }, { 0, 0, 1, 0 }, { 0, 0, 0, 1 }, { 0.2f, 0.5f, 0.7f, 0.3f }, { 0, 0.4f, 0.6f, 0 }, { 0.3f, 0, 0, 0.9f } };
	size_t compared = 0;
	for (const auto& ws : weightSets) {
		const ShapesWeights w = normaliseShapes({ ws[0], ws[1], ws[2], ws[3] });
		for (int mip = -1; mip <= kShapesMipCount; ++mip) {
			for (int i = 0; i < 400; ++i) {
				// phases across [-1.3, 2.3], with the cycle's own corners
				double p = -1.3 + 3.6 * static_cast<double>(i) / 399.0;
				if (i == 0) {
					p = 0.0;
				}
				if (i == 1) {
					p = 1.0;
				}
				if (i == 2) {
					p = std::nextafter(1.0, 0.0);
				}
				const double unit = p - std::floor(p); // the unit read takes a phase already in [0, 1] (a fixed-point phase is)
				const float a = evalShapes(w, mip, p), b = fmx::readInl(w, mip, p);
				const float c = evalShapesUnit(w, mip, unit), d = fmx::readUnitInl(w, mip, unit);
				CHECK(std::memcmp(&a, &b, sizeof a) == 0);
				CHECK(std::memcmp(&c, &d, sizeof c) == 0);
				++compared;
			}
		}
	}
	CHECK(compared == 7u * 13u * 400u); // seven weight sets, mips -1 to 11 (the out-of-range ones clamp), 400 phases
	// the lerp too, over a row and its guard
	const float* row = shapeTable(Shape::Saw, 3);
	const int len = shapesMipLength(3);
	for (int i = 0; i < 1000; ++i) {
		const double x = static_cast<double>(i) / 999.0;
		const float a = shapes_detail::lerpAt(row, len, x), b = fmx::lerpInl(row, len, x);
		CHECK(std::memcmp(&a, &b, sizeof a) == 0);
	}
}

//------------------------------------------------------------------------------------------------//
// A SLOT'S EARS WITH LEVELS OF THEIR OWN (`SlotControls::levelRight`).                                //
//------------------------------------------------------------------------------------------------//

namespace {

struct Ears {
	std::vector<float> left, right;
};

/// A STEREO RENDER of `total` host samples cut as `cuts` says (repeated), from a note's start.
Ears renderEars(const fmx::Controls& c, int total, const std::vector<int>& cuts = { 32 }, double hz = 440.0) {
	fmx::Voice v = makeVoice(c, hz);
	Ears e;
	e.left.assign(static_cast<size_t>(total), 0.0f);
	e.right.assign(static_cast<size_t>(total), 0.0f);
	int at = 0;
	for (size_t k = 0; at < total; ++k) {
		const int n = std::min(cuts[k % cuts.size()], total - at);
		v.renderStereo(e.left.data() + at, e.right.data() + at, n);
		at += n;
	}
	return e;
}

std::vector<float> renderOne(const fmx::Controls& c, int total, double hz = 440.0) {
	fmx::Voice v = makeVoice(c, hz);
	return renderMono(v, total);
}

fmx::Controls aloneAt(float level, float levelRight = -1.0f) {
	fmx::Controls c;
	c.slot[0].level = level;
	c.slot[0].levelRight = levelRight;
	c.slot[0].shapes = { 0.6f, 0.0f, 0.4f, 0.0f }; // a sine and a saw, so the signal is not one line
	return c;
}

double maxAbsDiff(const std::vector<float>& a, const std::vector<float>& b) {
	double d = 0.0;
	for (size_t i = 0; i < a.size() && i < b.size(); ++i) {
		d = std::max(d, static_cast<double>(std::abs(a[i] - b[i])));
	}
	return d;
}

double peakOfVec(const std::vector<float>& x) {
	double p = 0.0;
	for (const float f : x) {
		p = std::max(p, static_cast<double>(std::abs(f)));
	}
	return p;
}

} // namespace

TEST_CASE("slot ears: a slot with a level for each ear is, in each ear, the render at that level (two mono renders), the left and the right apart") {
	const Ears e = renderEars(aloneAt(0.8f, 0.3f), 4096);
	const std::vector<float> wantL = renderOne(aloneAt(0.8f), 4096);
	const std::vector<float> wantR = renderOne(aloneAt(0.3f), 4096);
	CHECK(e.left == wantL);
	CHECK(e.right == wantR);
	CHECK(peakOfVec(e.left) > 0.5); // not vacuous: the ears are at different levels
	CHECK(peakOfVec(e.left) > 2.0 * peakOfVec(e.right));
}

TEST_CASE("slot ears: equal levels are today's render to the bit, whether the right level is unset or set to the left's, in a stereo call that is Width-wide or not") {
	for (const float width : { 0.0f, 0.6f }) {
		CAPTURE(width);
		fmx::Controls plain = aloneAt(0.7f);
		fmx::Controls same = aloneAt(0.7f, 0.7f);
		plain.width = same.width = width;
		plain.slot[1].level = same.slot[1].level = 0.4f; // B in the mix, FM into A, so Width has something to do
		plain.route[0].fm = same.route[0].fm = 0.3f;
		const Ears a = renderEars(plain, 4096);
		const Ears b = renderEars(same, 4096);
		CHECK(std::memcmp(a.left.data(), b.left.data(), a.left.size() * sizeof(float)) == 0);
		CHECK(std::memcmp(a.right.data(), b.right.data(), a.right.size() * sizeof(float)) == 0);
	}
}

TEST_CASE("slot ears: a stacked slot's parts keep their pans, and the ear levels multiply them: each ear is the level-1 render of the ear times that ear's level") {
	const auto stacked = [](float level, float levelRight) {
		fmx::Controls c = aloneAt(level, levelRight);
		c.slot[0].parts = 3;
		c.slot[0].detuneCents = 40.0f;
		c.slot[0].spread = 0.8f;
		return c;
	};
	const Ears unit = renderEars(stacked(1.0f, -1.0f), 4096);
	const Ears e = renderEars(stacked(0.9f, 0.4f), 4096);
	REQUIRE(maxAbsDiff(unit.left, unit.right) > 0.05); // the spread makes two different ears
	double dl = 0.0, dr = 0.0;
	for (size_t i = 0; i < e.left.size(); ++i) {
		dl = std::max(dl, static_cast<double>(std::abs(e.left[i] - 0.9f * unit.left[i])));
		dr = std::max(dr, static_cast<double>(std::abs(e.right[i] - 0.4f * unit.right[i])));
	}
	MESSAGE("stack: max|L - 0.9 L1| " << dl << ", max|R - 0.4 R1| " << dr);
	CHECK(dl <= 2.0e-6);
	CHECK(dr <= 2.0e-6);
}

TEST_CASE("slot ears: a receiver is unchanged by its sender's ear levels (the modulator is taken before the level), under Width and with the receiver kept apart") {
	const auto patch = [](float levelB, float levelBRight) {
		fmx::Controls c;
		c.slot[0].level = 0.8f;
		c.slot[1].kind = fmx::Kind::Basic;
		c.slot[1].coarseSemitones = 12.0f;
		c.slot[1].level = levelB;
		c.slot[1].levelRight = levelBRight;
		c.route[0].fm = 0.4f;
		c.width = 0.6f;
		return c;
	};
	const auto run = [](const fmx::Controls& c, std::vector<float>& aL, std::vector<float>& aR, std::vector<float>& mixL, std::vector<float>& mixR) {
		fmx::Voice v = makeVoice(c);
		v.setSplit(0b0001); // A, the receiver, apart
		aL.assign(4096, 0.0f);
		aR.assign(4096, 0.0f);
		mixL.assign(4096, 0.0f);
		mixR.assign(4096, 0.0f);
		for (int at = 0; at < 4096; at += 32) {
			std::array<float*, 4> l { aL.data() + at, nullptr, nullptr, nullptr };
			std::array<float*, 4> r { aR.data() + at, nullptr, nullptr, nullptr };
			v.renderSplitStereo(mixL.data() + at, mixR.data() + at, l.data(), r.data(), 32);
		}
	};
	std::vector<float> aL0, aR0, mL0, mR0, aL1, aR1, mL1, mR1, aL2, aR2, mL2, mR2;
	run(patch(0.5f, -1.0f), aL0, aR0, mL0, mR0);
	run(patch(0.5f, 0.1f), aL1, aR1, mL1, mR1);
	run(patch(0.2f, -1.0f), aL2, aR2, mL2, mR2); // a different level at both ears
	CHECK(aL0 == aL1); // the receiver's own two ears, bit for bit
	CHECK(aR0 == aR1);
	CHECK(aL0 == aL2); // and by its level at both ears: the modulator is the slot's signal before any level
	CHECK(aR0 == aR2);
	CHECK(maxAbsDiff(mL0, mL2) > 0.05); // not vacuous: the mix did move
	CHECK(mL0 == mL1); // B's left ear is at the same level
	CHECK(maxAbsDiff(mR0, mR1) > 0.1); // B's right ear is at its own: the mix's right ear moved (not vacuous)
	REQUIRE(maxAbsDiff(aL0, aR0) > 0.01); // Width made the receiver's ears differ
}

TEST_CASE("slot ears: a slot kept apart for a lane's devices comes out at each ear's level, in its own two signals") {
	const auto run = [](const fmx::Controls& c, std::vector<float>& sL, std::vector<float>& sR, std::vector<float>& mixL, std::vector<float>& mixR) {
		fmx::Voice v = makeVoice(c);
		v.setSplit(0b0001);
		sL.assign(4096, 0.0f);
		sR.assign(4096, 0.0f);
		mixL.assign(4096, 0.0f);
		mixR.assign(4096, 0.0f);
		for (int at = 0; at < 4096; at += 32) {
			std::array<float*, 4> l { sL.data() + at, nullptr, nullptr, nullptr };
			std::array<float*, 4> r { sR.data() + at, nullptr, nullptr, nullptr };
			v.renderSplitStereo(mixL.data() + at, mixR.data() + at, l.data(), r.data(), 32);
		}
	};
	std::vector<float> sL, sR, mL, mR, hL, hR, hmL, hmR, qL, qR, qmL, qmR;
	run(aloneAt(0.8f, 0.3f), sL, sR, mL, mR);
	run(aloneAt(0.8f), hL, hR, hmL, hmR); // the left level in both ears
	run(aloneAt(0.3f), qL, qR, qmL, qmR); // the right level in both ears
	CHECK(sL == hL);
	CHECK(sR == qR);
	CHECK(peakOfVec(sL) > 2.0 * peakOfVec(sR)); // not vacuous
	CHECK(peakOfVec(mL) == 0.0); // the slot is out of the mix
	CHECK(peakOfVec(mR) == 0.0);
}

TEST_CASE("slot ears: levels moved mid-note ramp with no step, and the right ear is the mono render whose level ramps the same way; the render is the same whatever the call sizes") {
	const auto run = [](const std::vector<int>& cuts) {
		fmx::Voice v = makeVoice(aloneAt(1.0f, 1.0f), 440.0);
		Ears e;
		e.left.assign(8192, 0.0f);
		e.right.assign(8192, 0.0f);
		int at = 0;
		for (size_t k = 0; at < 8192; ++k) {
			if (at == 4096) {
				v.setControls(aloneAt(0.9f, 0.2f));
			}
			const int n = std::min({ cuts[k % cuts.size()], 8192 - at, at < 4096 ? 4096 - at : 8192 });
			v.renderStereo(e.left.data() + at, e.right.data() + at, n);
			at += n;
		}
		return e;
	};
	const Ears whole = run({ 32 });
	const Ears cut = run({ 4, 28, 12, 20, 8 });
	CHECK(whole.left == cut.left);
	CHECK(whole.right == cut.right);
	// THE RIGHT EAR IS THE MONO RENDER with its level ramping from 1 to 0.2 at the same moment.
	fmx::Voice m = makeVoice(aloneAt(1.0f), 440.0);
	std::vector<float> mono(8192);
	for (int at = 0; at < 8192; at += 32) {
		if (at == 4096) {
			m.setControls(aloneAt(0.2f));
		}
		m.renderMono(mono.data() + at, 32);
	}
	CHECK(whole.right == mono);
	// NO STEP: the largest step of the ramp is the steady wave's own, plus the ramp's slope (at most 0.8 over 32 samples at the shortest ramp).
	double steady = 0.0, ramp = 0.0;
	for (int i = 1; i < 4096; ++i) {
		steady = std::max(steady, static_cast<double>(std::abs(whole.right[static_cast<size_t>(i)] - whole.right[static_cast<size_t>(i - 1)])));
	}
	for (int i = 4097; i < 6200; ++i) {
		ramp = std::max(ramp, static_cast<double>(std::abs(whole.right[static_cast<size_t>(i)] - whole.right[static_cast<size_t>(i - 1)])));
	}
	MESSAGE("steady max step " << steady << ", ramp max step " << ramp);
	CHECK(ramp <= steady * 1.01 + 0.8 / 32.0 * 1.2);
}

TEST_CASE("slot ears: a mono call keeps the left level") {
	const std::vector<float> got = renderOne(aloneAt(0.8f, 0.3f), 4096);
	const std::vector<float> want = renderOne(aloneAt(0.8f), 4096);
	CHECK(got == want);
}

//------------------------------------------------------------------------------------------------//
// A SLOT'S EARS WITH SHAPE WEIGHTS, POSITION AND WARP AMOUNTS OF THEIR OWN (`SlotControls::right`).      //
//------------------------------------------------------------------------------------------------//

namespace {

/// THE VALUES THAT MAKE A SLOT RENDER TWICE: the shape mix (Basic), the position (Table) and the two warp amounts.
struct EarVals {
	ShapesMix shapes { 0.5f, 0.0f, 0.5f, 0.0f };
	float position = 0.3f;
	std::array<float, 2> amount { 0.0f, 0.0f };
};

struct EarPatch {
	fmx::Kind kind = fmx::Kind::Basic;
	std::array<fmwarp::PhaseWarp, 2> warp { fmwarp::PhaseWarp::None, fmwarp::PhaseWarp::None };
	int parts = 1;
	float spread = 0.0f;
	bool extras = false; // a Table with the first harmonic removed and the frames levelled
	const TableSet* table = nullptr;
};

/// THE SLOT with `v` as its own values (the left's, and the right's where it has none); `rightVals`, when given, as the right ear's own.
fmx::Controls earControls(const EarPatch& p, const EarVals& v, const EarVals* rightVals = nullptr) {
	fmx::Controls c;
	fmx::SlotControls& s = c.slot[0];
	s.kind = p.kind;
	s.level = 1.0f;
	s.shapes = v.shapes;
	s.position = v.position;
	s.warp[0] = { p.warp[0], v.amount[0], 0.0f };
	s.warp[1] = { p.warp[1], v.amount[1], 0.0f };
	s.parts = p.parts;
	s.detuneCents = p.parts > 1 ? 30.0f : 0.0f;
	s.spread = p.spread;
	if (p.table != nullptr) {
		s.table = p.table;
		s.tableSerial = p.table->buildSerial();
		s.removeFundamental = p.extras;
		s.frameNormalize = p.extras;
	}
	if (rightVals != nullptr) {
		s.right.shapesSet = true;
		s.right.shapes = rightVals->shapes;
		s.right.position = rightVals->position;
		s.right.warpAmount = rightVals->amount;
	}
	c.slot[1].level = 0.0f;
	return c;
}

std::shared_ptr<const TableSet> noiseTable(uint32_t seed) {
	std::vector<float> src(static_cast<size_t>(3) * TableSet::kSourceLength);
	uint32_t z = seed;
	for (size_t i = 0; i < src.size(); ++i) {
		z = z * 1664525u + 1013904223u;
		src[i] = static_cast<float>(0.3 * (static_cast<double>(z >> 8) / 16777216.0 - 0.5) + 0.4 * std::sin(2.0 * kPi * static_cast<double>(i % TableSet::kSourceLength) / static_cast<double>(TableSet::kSourceLength)));
	}
	return TableSet::build(src.data(), 3);
}

/// L OF THE LEFT-VALUES RENDER AND R OF THE RIGHT-VALUES RENDER (each a stereo render of a slot that has those values in both ears): what the two ears of the ear-apart slot must be.
void checkEarsAgainstTwoRenders(const char* what, const EarPatch& p, const EarVals& left, const EarVals& right, double hz, int total = 6144) {
	INFO(what);
	const Ears apart = renderEars(earControls(p, left, &right), total, { 32 }, hz);
	const Ears wantL = renderEars(earControls(p, left), total, { 32 }, hz);
	const Ears wantR = renderEars(earControls(p, right), total, { 32 }, hz);
	const double peak = peakOfVec(wantL.left);
	REQUIRE(peak > 0.05);
	const double dl = maxAbsDiff(apart.left, wantL.left);
	const double dr = maxAbsDiff(apart.right, wantR.right);
	std::printf("EAR-APART %-34s max|L - left render| %.2e, max|R - right render| %.2e (peak %.3f), ears differ by %.3f\n", what, dl, dr, peak, maxAbsDiff(apart.left, apart.right));
	CHECK(dl <= 1.0e-6 * peak);
	CHECK(dr <= 1.0e-6 * peak);
	// NOT VACUOUS: the two renders are not each other, and the ear-apart slot's ears are not one signal.
	CHECK(maxAbsDiff(wantL.left, wantR.right) > 0.02 * peak);
	CHECK(maxAbsDiff(apart.left, apart.right) > 0.02 * peak);
}

} // namespace

TEST_CASE("ear-apart slot: shape weights, position and warp amounts each give the right ear the render at its own values and the left the render at the left's, for a plain slot, a stack with Spread, hard sync, and a Table with both switches") {
	const auto table = noiseTable(777u);
	EarVals a, b;
	b.shapes = { 0.2f, 0.5f, 0.0f, 0.3f };
	b.position = 0.8f;
	b.amount = { 0.7f, 0.0f };
	a.amount = { 0.2f, 0.0f };
	{ // THE SHAPE MIX alone, a plain Basic slot
		EarVals l = a, r = a;
		r.shapes = b.shapes;
		checkEarsAgainstTwoRenders("shape mix, plain", EarPatch {}, l, r, 220.0);
	}
	{ // THE SHAPE MIX of a stack with Spread (S = 3)
		EarPatch p;
		p.parts = 3;
		p.spread = 0.8f;
		EarVals r = a;
		r.shapes = b.shapes;
		checkEarsAgainstTwoRenders("shape mix, stack of 3 + Spread", p, a, r, 220.0);
	}
	{ // A PHASE WARP's AMOUNT (Bend), plain
		EarPatch p;
		p.warp = { fmwarp::PhaseWarp::Bend, fmwarp::PhaseWarp::None };
		checkEarsAgainstTwoRenders("warp amount (bend), plain", p, a, b, 220.0);
	}
	{ // HARD SYNC's AMOUNT: the edge state is each ear's own, across many calls
		EarPatch p;
		p.warp = { fmedge::kSync, fmwarp::PhaseWarp::None };
		EarVals l = a, r = a;
		l.shapes = r.shapes = { 0.0f, 0.0f, 1.0f, 0.0f };
		l.amount = { 0.2f, 0.0f };
		r.amount = { 0.65f, 0.0f };
		checkEarsAgainstTwoRenders("hard sync, plain", p, l, r, 220.0);
		p.parts = 3;
		p.spread = 0.6f;
		checkEarsAgainstTwoRenders("hard sync, stack of 3 + Spread", p, l, r, 220.0);
	}
	{ // A SECOND WARP in slot two, one ear off
		EarPatch p;
		p.warp = { fmwarp::PhaseWarp::Bend, fmwarp::PhaseWarp::Clip };
		EarVals l = a, r = a;
		l.amount = { 0.4f, 0.1f };
		r.amount = { 0.4f, 0.8f };
		checkEarsAgainstTwoRenders("second warp amount", p, l, r, 220.0);
	}
	{ // A TABLE's POSITION, then with both switches (the first harmonic removed, the frames levelled), plain and stacked
		EarPatch p;
		p.kind = fmx::Kind::Table;
		p.table = table.get();
		EarVals l = a, r = a;
		l.position = 0.2f;
		r.position = 0.85f;
		checkEarsAgainstTwoRenders("table position", p, l, r, 130.8);
		p.extras = true;
		checkEarsAgainstTwoRenders("table position, both switches", p, l, r, 130.8);
		p.parts = 3;
		p.spread = 0.7f;
		checkEarsAgainstTwoRenders("table position, switches, stack + Spread", p, l, r, 130.8);
	}
	{ // A TABLE'S WARP AMOUNT with the switches, the position the same in both ears
		EarPatch p;
		p.kind = fmx::Kind::Table;
		p.table = table.get();
		p.extras = true;
		p.warp = { fmedge::kSync, fmwarp::PhaseWarp::None };
		EarVals l = a, r = a;
		l.amount = { 0.15f, 0.0f };
		r.amount = { 0.6f, 0.0f };
		checkEarsAgainstTwoRenders("table, switches, sync amount", p, l, r, 130.8);
	}
}

TEST_CASE("ear-apart slot: a receiver takes its modulator from the sender's ear, L from the left sender and R from the right sender, at Width 0") {
	const auto patch = [](const ShapesMix& senderShapes, const ShapesMix* rightShapes) {
		fmx::Controls c;
		c.slot[0].level = 0.8f;
		c.slot[1].kind = fmx::Kind::Basic;
		c.slot[1].coarseSemitones = 12.0f;
		c.slot[1].level = 0.0f;
		c.slot[1].shapes = senderShapes;
		if (rightShapes != nullptr) {
			c.slot[1].right.shapesSet = true;
			c.slot[1].right.shapes = *rightShapes;
		}
		c.route[0].fm = 0.45f;
		c.width = 0.0f; // Width is not what makes it stereo
		return c;
	};
	const ShapesMix left { 1.0f, 0.0f, 0.0f, 0.0f };
	const ShapesMix right { 0.0f, 0.0f, 1.0f, 0.0f };
	const Ears apart = renderEars(patch(left, &right), 4096, { 32 }, 330.0);
	const Ears wantL = renderEars(patch(left, nullptr), 4096, { 32 }, 330.0);
	const Ears wantR = renderEars(patch(right, nullptr), 4096, { 32 }, 330.0);
	const double peak = peakOfVec(wantL.left);
	REQUIRE(peak > 0.1);
	std::printf("EAR-APART receiver: max|L - receiver of left sender| %.2e, max|R - receiver of right sender| %.2e, ears differ by %.3f\n", maxAbsDiff(apart.left, wantL.left), maxAbsDiff(apart.right, wantR.right), maxAbsDiff(apart.left, apart.right));
	CHECK(maxAbsDiff(apart.left, wantL.left) <= 1.0e-6 * peak);
	CHECK(maxAbsDiff(apart.right, wantR.right) <= 1.0e-6 * peak);
	CHECK(maxAbsDiff(apart.left, apart.right) > 0.05 * peak); // not vacuous: the receiver's ears differ, with no Width in the patch
}

TEST_CASE("ear-apart slot: equal right values are today's render to the bit, mono and stereo, and a mono call keeps the left values") {
	const auto table = noiseTable(31u);
	for (const bool tab : { false, true }) {
		EarPatch p;
		p.warp = { fmedge::kSync, fmwarp::PhaseWarp::Bend };
		p.parts = 3;
		p.spread = 0.5f;
		if (tab) {
			p.kind = fmx::Kind::Table;
			p.table = table.get();
			p.extras = true;
		}
		EarVals v;
		v.amount = { 0.3f, 0.4f };
		const fmx::Controls plain = earControls(p, v);
		const fmx::Controls same = earControls(p, v, &v); // the right values set, and equal to the left's
		const Ears a = renderEars(plain, 4096, { 32 }, 200.0);
		const Ears b = renderEars(same, 4096, { 32 }, 200.0);
		CHECK(std::memcmp(a.left.data(), b.left.data(), a.left.size() * sizeof(float)) == 0);
		CHECK(std::memcmp(a.right.data(), b.right.data(), a.right.size() * sizeof(float)) == 0);
		EarVals other = v;
		other.shapes = { 0.0f, 1.0f, 0.0f, 0.0f };
		other.position = 0.9f;
		other.amount = { 0.8f, 0.1f };
		CHECK(renderOne(earControls(p, v, &other), 4096, 200.0) == renderOne(plain, 4096, 200.0)); // a mono call keeps the left values
	}
}

TEST_CASE("ear-apart slot: a right-ear value moved mid-note ramps with no step, is the mono render ramping the same way, and leaves the left ear alone; the render is the same whatever the call sizes") {
	const auto run = [](const std::vector<int>& cuts) {
		EarPatch p;
		p.warp = { fmwarp::PhaseWarp::Bend, fmwarp::PhaseWarp::None };
		EarVals v;
		v.amount = { 0.3f, 0.0f };
		fmx::Voice voice = makeVoice(earControls(p, v, &v), 220.0);
		Ears e;
		e.left.assign(8192, 0.0f);
		e.right.assign(8192, 0.0f);
		int at = 0;
		for (size_t k = 0; at < 8192; ++k) {
			if (at == 4096) {
				EarVals moved = v;
				moved.shapes = { 0.0f, 0.0f, 1.0f, 0.0f };
				moved.amount = { 0.9f, 0.0f };
				voice.setControls(earControls(p, v, &moved));
			}
			const int n = std::min({ cuts[k % cuts.size()], 8192 - at, at < 4096 ? 4096 - at : 8192 });
			voice.renderStereo(e.left.data() + at, e.right.data() + at, n);
			at += n;
		}
		return e;
	};
	const Ears whole = run({ 32 });
	const Ears cut = run({ 4, 28, 12, 20, 8 });
	CHECK(whole.left == cut.left);
	CHECK(whole.right == cut.right);
	// THE RIGHT EAR IS THE MONO RENDER whose own values move the same way, the left the render that never moved.
	EarPatch p;
	p.warp = { fmwarp::PhaseWarp::Bend, fmwarp::PhaseWarp::None };
	EarVals v;
	v.amount = { 0.3f, 0.0f };
	EarVals moved = v;
	moved.shapes = { 0.0f, 0.0f, 1.0f, 0.0f };
	moved.amount = { 0.9f, 0.0f };
	fmx::Voice m = makeVoice(earControls(p, v), 220.0);
	std::vector<float> mono(8192);
	for (int at = 0; at < 8192; at += 32) {
		if (at == 4096) {
			m.setControls(earControls(p, moved));
		}
		m.renderMono(mono.data() + at, 32);
	}
	CHECK(whole.right == mono);
	const std::vector<float> still = renderOne(earControls(p, v), 8192, 220.0);
	CHECK(whole.left == still);
	double steady = 0.0, ramp = 0.0;
	for (int i = 1; i < 4096; ++i) {
		steady = std::max(steady, static_cast<double>(std::abs(whole.right[static_cast<size_t>(i)] - whole.right[static_cast<size_t>(i - 1)])));
	}
	for (int i = 4097; i < 6200; ++i) {
		ramp = std::max(ramp, static_cast<double>(std::abs(whole.right[static_cast<size_t>(i)] - whole.right[static_cast<size_t>(i - 1)])));
	}
	double after = 0.0;
	for (int i = 7200; i < 8192; ++i) {
		after = std::max(after, static_cast<double>(std::abs(whole.right[static_cast<size_t>(i)] - whole.right[static_cast<size_t>(i - 1)])));
	}
	MESSAGE("max step before " << steady << ", during the ramp " << ramp << ", after " << after);
	CHECK(ramp <= 1.05 * std::max(steady, after)); // the wave the ramp crosses is between the two, and so are its steps
}

// THE GENERAL LOOP, PINNED FOR OFF, BASIC AND TABLE SLOTS: every configuration below is given no lean loop (a route, a warp, ears apart or a stack),
// so each renders through the general per-slot loop that a new slot kind joins. Hashed bit for bit on the pinned platform, from the voice before
// any such kind existed; a kind added there must leave these sounds alone.
namespace {

std::shared_ptr<const TableSet> generalPinTable() {
	std::vector<float> src(static_cast<size_t>(3) * TableSet::kSourceLength);
	uint32_t z = 777u;
	for (float& x : src) {
		z = z * 1664525u + 1013904223u;
		x = static_cast<float>(static_cast<double>(z >> 8) / 16777216.0 - 0.5);
	}
	return TableSet::build(src.data(), 3);
}

/// OFF EVERYWHERE, then the slots a configuration names.
fmx::Controls allOff() {
	fmx::Controls c;
	for (fmx::SlotControls& s : c.slot) {
		s.kind = fmx::Kind::Off;
		s.level = 0.0f;
	}
	return c;
}

std::vector<std::vector<float>> generalLoopRenders() {
	const std::shared_ptr<const TableSet> set = generalPinTable();
	const auto table = [&](fmx::SlotControls& s, float position) {
		s.kind = fmx::Kind::Table;
		s.table = set.get();
		s.tableSerial = set->buildSerial();
		s.position = position;
	};
	const auto basicSlot = [](fmx::SlotControls& s, const ShapesMix& shapes, float coarse, float level) {
		s.kind = fmx::Kind::Basic;
		s.shapes = shapes;
		s.coarseSemitones = coarse;
		s.level = level;
	};
	const auto stereo = [](fmx::Voice& v, int host, std::vector<std::vector<float>>* into) {
		std::vector<float> l(static_cast<size_t>(host)), r(static_cast<size_t>(host));
		for (int at = 0; at < host; at += 32) {
			v.renderStereo(l.data() + at, r.data() + at, std::min(32, host - at));
		}
		into->push_back(std::move(l));
		into->push_back(std::move(r));
	};
	std::vector<std::vector<float>> all;
	{
		// 0 BASIC CARRIER, BASIC MODULATOR: B a sine an octave up into A's saw by FM; C and D Off.
		fmx::Controls c = allOff();
		basicSlot(c.slot[0], { 0.0f, 0.0f, 1.0f, 0.0f }, 0.0f, 1.0f);
		basicSlot(c.slot[1], { 1.0f, 0.0f, 0.0f, 0.0f }, 12.0f, 0.5f);
		c.route[static_cast<size_t>(fmx::routeIndex(0, 1))].fm = 0.6f;
		fmx::Voice v = makeVoice(c, 220.0, 4);
		all.push_back(monoOf(v, 2048));
	}
	{
		// 1 TABLE CARRIER, BASIC MODULATOR by FM and AM, the table at Position 0.6 with its levelling and the fundamental out.
		fmx::Controls c = allOff();
		table(c.slot[0], 0.6f);
		c.slot[0].level = 1.0f;
		c.slot[0].frameNormalize = true;
		c.slot[0].removeFundamental = true;
		basicSlot(c.slot[1], { 0.0f, 1.0f, 0.0f, 0.0f }, 7.0f, 0.4f);
		c.route[static_cast<size_t>(fmx::routeIndex(0, 1))].fm = 0.3f;
		c.route[static_cast<size_t>(fmx::routeIndex(0, 1))].am = 0.2f;
		fmx::Voice v = makeVoice(c, 164.8, 6);
		all.push_back(monoOf(v, 2048));
	}
	{
		// 2 TABLE MODULATOR INTO A BASIC CARRIER with a phase warp, both ears at Width 0.5.
		fmx::Controls c = allOff();
		basicSlot(c.slot[0], { 1.0f, 0.0f, 0.0f, 0.0f }, 0.0f, 0.9f);
		c.slot[0].warp[0] = { fmwarp::PhaseWarp::Bend, 0.5f, 0.0f };
		table(c.slot[2], 0.25f);
		c.slot[2].level = 0.3f;
		c.slot[2].coarseSemitones = 5.0f;
		c.route[static_cast<size_t>(fmx::routeIndex(0, 2))].fm = 0.45f;
		c.width = 0.5f;
		fmx::Voice v = makeVoice(c, 293.7, 8);
		stereo(v, 2048, &all);
	}
	{
		// 3 A TABLE WITH ITS EARS APART (the right at its own Position) and an Off slot between it and a ring from D.
		fmx::Controls c = allOff();
		table(c.slot[0], 0.8f);
		c.slot[0].level = 0.8f;
		c.slot[0].right.position = 0.1f;
		basicSlot(c.slot[3], { 0.0f, 0.0f, 0.0f, 1.0f }, -5.0f, 0.2f);
		c.route[static_cast<size_t>(fmx::routeIndex(0, 3))].ring = 0.5f;
		c.route[static_cast<size_t>(fmx::routeIndex(0, 1))].fm = 0.9f; // from an Off slot: nothing
		fmx::Voice v = makeVoice(c, 110.0, 12);
		stereo(v, 2048, &all);
	}
	{
		// 4 A STACKED BASIC CARRIER (three parts, detuned and spread) with FM from a Table, both ears.
		fmx::Controls c = allOff();
		basicSlot(c.slot[0], { 0.2f, 0.3f, 0.5f, 0.0f }, 0.0f, 1.0f);
		c.slot[0].parts = 3;
		c.slot[0].detuneCents = 25.0f;
		c.slot[0].spread = 0.6f;
		table(c.slot[1], 0.4f);
		c.slot[1].level = 0.0f; // a modulator only
		c.route[static_cast<size_t>(fmx::routeIndex(0, 1))].fm = 0.35f;
		fmx::Voice v = makeVoice(c, 196.0, 3);
		stereo(v, 2048, &all);
	}
	{
		// 5 SLOTS KEPT APART, through the general loop: A Basic modulated by C (Table), B Off, C also in the mix and kept apart.
		fmx::Controls c = allOff();
		basicSlot(c.slot[0], { 0.0f, 0.0f, 1.0f, 0.0f }, 0.0f, 0.7f);
		table(c.slot[2], 0.5f);
		c.slot[2].level = 0.5f;
		c.slot[2].coarseSemitones = -12.0f;
		c.route[static_cast<size_t>(fmx::routeIndex(0, 2))].fm = 0.25f;
		fmx::Voice v = makeVoice(c, 246.9, 5);
		v.setSplit(0b0100);
		std::vector<float> mix(1024), cc(1024);
		for (int at = 0; at < 1024; at += 32) {
			float* outs[fmx::kSlots] = { nullptr, nullptr, cc.data() + at, nullptr };
			v.renderSplitMono(mix.data() + at, outs, 32);
		}
		all.push_back(mix);
		all.push_back(cc);
	}
	{
		// 6 A CHANGE UNDER A RAMP in the general loop: the table's Position and the FM index move half way through.
		fmx::Controls c = allOff();
		table(c.slot[0], 0.1f);
		c.slot[0].level = 1.0f;
		basicSlot(c.slot[1], { 1.0f, 0.0f, 0.0f, 0.0f }, 19.0f, 0.2f);
		c.route[static_cast<size_t>(fmx::routeIndex(0, 1))].fm = 0.2f;
		fmx::Voice v = makeVoice(c, 130.8, 9);
		std::vector<float> out(2048);
		for (int at = 0; at < 2048; at += 32) {
			if (at == 1024) {
				fmx::Controls d = c;
				d.slot[0].position = 0.9f;
				d.route[static_cast<size_t>(fmx::routeIndex(0, 1))].fm = 0.7f;
				v.setControls(d);
			}
			v.renderMono(out.data() + at, 32);
		}
		all.push_back(out);
	}
	return all;
}

} // namespace

TEST_CASE("the general loop, pinned: Off, Basic and Table slot sets sound (the pin is not on silence)") {
	const auto renders = generalLoopRenders();
	REQUIRE(renders.size() == 11); // seven configurations, eleven buffers
	for (size_t i = 0; i < renders.size(); ++i) {
		INFO("buffer ", i);
		CHECK(rms(renders[i], 0, static_cast<int>(renders[i].size())) > 0.0f);
	}
}

#if FEATHERS_PINNED_PLATFORM
TEST_CASE("the general loop, pinned: Off, Basic and Table slot sets through the general per-slot loop hash to what the voice made before a sample kind existed") {
	uint64_t h = 1469598103934665603ull;
	for (const std::vector<float>& x : generalLoopRenders()) {
		h = fnvOf(x, h);
	}
	CHECK(h == 10697625241948288415ull);
}
#endif

// THE SECOND PIN: five more roads of the kernel, each hashed bit for bit on the pinned platform from the voice as it is before a new slot kind joins it,
// and each paired with a value its road must hold everywhere (the hash alone could pin a wrong sound; the value cannot).
#include "fx/fmsource/fm_source_slot.h"

namespace {

fmx::Controls pin2Off() {
	fmx::Controls c;
	for (fmx::SlotControls& s : c.slot) {
		s.kind = fmx::Kind::Off;
		s.level = 0.0f;
	}
	return c;
}

void pin2Basic(fmx::SlotControls& s, const ShapesMix& shapes, float coarse, float level) {
	s.kind = fmx::Kind::Basic;
	s.shapes = shapes;
	s.coarseSemitones = coarse;
	s.level = level;
}

std::vector<float> cutMono(fmx::Voice& v, int host, int cut) {
	std::vector<float> out(static_cast<size_t>(host));
	for (int at = 0; at < host; at += cut) {
		v.renderMono(out.data() + at, std::min(cut, host - at));
	}
	return out;
}

/// (a) RENDER-ADD ONTO A BUFFER THAT ALREADY HOLDS SOUND, in odd cuts (the grouped voice's samples rendered ahead), both ears; and the same voice onto silence.
struct AddRoad {
	std::vector<float> pre, l, r, zl, zr;
};
AddRoad addRoad() {
	fmx::Controls c = pin2Off();
	pin2Basic(c.slot[0], { 0.0f, 0.3f, 0.7f, 0.0f }, 0.0f, 0.8f);
	pin2Basic(c.slot[1], { 1.0f, 0.0f, 0.0f, 0.0f }, 12.0f, 0.2f);
	c.route[static_cast<size_t>(fmx::routeIndex(0, 1))].fm = 0.4f;
	c.width = 0.4f;
	AddRoad a;
	a.pre.resize(2048);
	for (size_t i = 0; i < a.pre.size(); ++i) {
		a.pre[i] = 0.001f * static_cast<float>(i % 700) - 0.3f;
	}
	a.l = a.pre;
	a.r = a.pre;
	a.zl.assign(2048, 0.0f);
	a.zr.assign(2048, 0.0f);
	fx::fmsource::GroupedVoice g, z;
	g.begin(c, kRate, 233.0, 4);
	z.begin(c, kRate, 233.0, 4);
	for (int at = 0; at < 2048; at += 37) {
		const int n = std::min(37, 2048 - at);
		g.renderAdd(a.l.data() + at, a.r.data() + at, n, true);
		z.renderAdd(a.zl.data() + at, a.zr.data() + at, n, true);
	}
	return a;
}

/// (b) OFF SLOTS SWITCHED ON MID-NOTE: B to a Table modulating A, C to a Basic sine in the mix, at host sample 1024.
std::vector<float> switchOnRoad(std::vector<float>* aloneFirst) {
	std::vector<float> src(static_cast<size_t>(3) * TableSet::kSourceLength);
	uint32_t z = 4242u;
	for (float& x : src) {
		z = z * 1664525u + 1013904223u;
		x = static_cast<float>(static_cast<double>(z >> 8) / 16777216.0 - 0.5);
	}
	static const auto set = TableSet::build(src.data(), 3);
	fmx::Controls c = pin2Off();
	pin2Basic(c.slot[0], { 0.0f, 0.0f, 1.0f, 0.0f }, 0.0f, 0.8f);
	fmx::Voice v = makeVoice(c, 196.0, 3);
	fmx::Voice alone = makeVoice(c, 196.0, 3);
	*aloneFirst = cutMono(alone, 1024, 32);
	std::vector<float> out(2048);
	for (int at = 0; at < 2048; at += 32) {
		if (at == 1024) {
			fmx::Controls d = c;
			d.slot[1].kind = fmx::Kind::Table;
			d.slot[1].table = set.get();
			d.slot[1].tableSerial = set->buildSerial();
			d.slot[1].position = 0.4f;
			d.slot[1].level = 0.5f;
			d.slot[1].coarseSemitones = 7.0f;
			d.route[static_cast<size_t>(fmx::routeIndex(0, 1))].fm = 0.3f;
			pin2Basic(d.slot[2], { 1.0f, 0.0f, 0.0f, 0.0f }, -12.0f, 0.4f);
			v.setControls(d);
		}
		v.renderMono(out.data() + at, 32);
	}
	return out;
}

/// (c) A NOISE CARRIER TAKING AM AND RING FROM A SUB (and an FM that a Noise cannot take), and a SUB MODULATING A BASIC SLOT; `noiseFm` the FM index into the Noise.
std::vector<float> noiseSubRoad(float noiseFm, float subFm = 0.6f) {
	fmx::Controls c = pin2Off();
	c.slot[0].kind = fmx::Kind::Noise;
	c.slot[0].level = 0.6f;
	c.slot[0].color = 0.5f;
	c.slot[1].kind = fmx::Kind::Sub;
	c.slot[1].octave = -1;
	c.slot[1].level = 0.3f;
	pin2Basic(c.slot[2], { 1.0f, 0.0f, 0.0f, 0.0f }, 0.0f, 0.5f);
	c.slot[3].kind = fmx::Kind::Sub;
	c.slot[3].octave = 0;
	c.slot[3].level = 0.0f;
	c.route[static_cast<size_t>(fmx::routeIndex(0, 1))] = { noiseFm, 0.4f, 0.3f };
	c.route[static_cast<size_t>(fmx::routeIndex(2, 3))].fm = subFm;
	fmx::Voice v = makeVoice(c, 174.6, 21);
	return cutMono(v, 2048, 32);
}

/// (d) A TABLE WITH THE VARIATIONS: Fold biased and Clip softened, then hard sync with its reset phase and a long Sync window; `cut` the call size.
std::vector<float> variationRoad(int cut) {
	const std::shared_ptr<const TableSet> set = generalPinTable();
	std::vector<float> all;
	for (int which = 0; which < 2; ++which) {
		fmx::Controls c = pin2Off();
		c.slot[0].kind = fmx::Kind::Table;
		c.slot[0].table = set.get();
		c.slot[0].tableSerial = set->buildSerial();
		c.slot[0].position = 0.55f;
		c.slot[0].level = 0.9f;
		if (which == 0) {
			c.slot[0].warp[0] = { fmwarp::PhaseWarp::Fold, 0.6f, 0.3f };
			c.slot[0].warp[1] = { fmwarp::PhaseWarp::Clip, 0.5f, 0.4f };
		}
		else {
			c.slot[0].warp[0] = { fmedge::kSync, 0.5f, 0.2f };
			c.slot[0].warp[1] = { fmwarp::PhaseWarp::SyncWindow, 0.4f, 0.5f };
		}
		fmx::Voice v = makeVoice(c, 155.6, 6);
		const std::vector<float> out = cutMono(v, 2048, cut);
		all.insert(all.end(), out.begin(), out.end());
	}
	return all;
}

/// (e) A FOUR-SLOT CHAIN, D INTO C INTO B INTO A by FM, Width up, both ears; `cut` the call size.
std::vector<float> chainRoad(int cut) {
	fmx::Controls c = pin2Off();
	pin2Basic(c.slot[0], { 1.0f, 0.0f, 0.0f, 0.0f }, 0.0f, 1.0f);
	pin2Basic(c.slot[1], { 1.0f, 0.0f, 0.0f, 0.0f }, 7.0f, 0.0f);
	pin2Basic(c.slot[2], { 0.0f, 1.0f, 0.0f, 0.0f }, 12.0f, 0.0f);
	pin2Basic(c.slot[3], { 1.0f, 0.0f, 0.0f, 0.0f }, -5.0f, 0.0f);
	c.route[static_cast<size_t>(fmx::routeIndex(0, 1))].fm = 0.5f;
	c.route[static_cast<size_t>(fmx::routeIndex(1, 2))].fm = 0.4f;
	c.route[static_cast<size_t>(fmx::routeIndex(2, 3))].fm = 0.3f;
	c.width = 0.3f;
	fmx::Voice v = makeVoice(c, 261.6, 2);
	std::vector<float> l(2048), r(2048);
	for (int at = 0; at < 2048; at += cut) {
		const int n = std::min(cut, 2048 - at);
		v.renderStereo(l.data() + at, r.data() + at, n);
	}
	l.insert(l.end(), r.begin(), r.end());
	return l;
}

float worstPin2(const std::vector<float>& a, const std::vector<float>& b) {
	float w = 0.0f;
	for (size_t i = 0; i < a.size() && i < b.size(); ++i) {
		w = std::max(w, std::fabs(a[i] - b[i]));
	}
	return w;
}

#if FEATHERS_PINNED_PLATFORM
uint64_t pin2Hash(const std::vector<float>& x) { return fnvOf(x, 1469598103934665603ull); }
#endif

} // namespace

TEST_CASE("the second pin, (a) render-add: a grouped voice added onto a buffer that already sounds is that buffer plus its render onto silence, sample for sample, in odd cuts and both ears") {
	const AddRoad a = addRoad();
	for (size_t i = 0; i < a.pre.size(); ++i) {
		CAPTURE(i);
		REQUIRE(a.l[i] == a.pre[i] + a.zl[i]);
		REQUIRE(a.r[i] == a.pre[i] + a.zr[i]);
	}
	CHECK(rms(a.zl, 0, 2048) > 0.1);
	CHECK(worstPin2(a.zl, a.zr) > 0.0f); // Width up: the ears differ
#if FEATHERS_PINNED_PLATFORM
	CHECK(fnvOf(a.r, pin2Hash(a.l)) == 3671702473778936818ull);
#endif
}

TEST_CASE("the second pin, (b) Off slots switched on mid-note: until the switch the voice is the carrier alone to the bit, and after it the new slots are heard") {
	std::vector<float> alone;
	const std::vector<float> out = switchOnRoad(&alone);
	for (size_t i = 0; i < alone.size(); ++i) {
		CAPTURE(i);
		REQUIRE(out[i] == alone[i]);
	}
	fmx::Controls c = pin2Off();
	pin2Basic(c.slot[0], { 0.0f, 0.0f, 1.0f, 0.0f }, 0.0f, 0.8f);
	fmx::Voice v = makeVoice(c, 196.0, 3);
	const std::vector<float> carrierOnly = cutMono(v, 2048, 32);
	float late = 0.0f;
	for (size_t i = 1200; i < 2048; ++i) {
		late = std::max(late, std::fabs(out[i] - carrierOnly[i]));
	}
	CHECK(late > 0.05f);
#if FEATHERS_PINNED_PLATFORM
	CHECK(pin2Hash(out) == 2374417364418928424ull);
#endif
}

TEST_CASE("the second pin, (c) a Noise carrier modulated by a Sub, and a Sub into a Basic slot: an FM into the Noise is nothing, to the bit") {
	const std::vector<float> withFm = noiseSubRoad(0.7f);
	const std::vector<float> withoutFm = noiseSubRoad(0.0f);
	CHECK(withFm == withoutFm);
	CHECK(rms(withFm, 0, 2048) > 0.1);
	// AND THE SUB INTO THE BASIC SLOT IS HEARD: the same road with that FM at 0 is another sound.
	CHECK(worstPin2(withFm, noiseSubRoad(0.7f, 0.0f)) > 0.05f);
#if FEATHERS_PINNED_PLATFORM
	CHECK(pin2Hash(withFm) == 17279470160721098557ull);
#endif
}

TEST_CASE("the second pin, (d) a Table with warp Variations (Fold biased, Clip softened, hard sync's reset phase, a long Sync window) is the same whatever the call cuts") {
	const std::vector<float> a = variationRoad(32);
	const std::vector<float> b = variationRoad(8); // a call is cut to a multiple of four (the raw voice's `beginCall` renders whole groups of four and refuses fewer); the grouped voice in (a) takes any cut
	CHECK(a == b);
	CAPTURE(rms(a, 0, 2048));
	CAPTURE(rms(a, 2048, 2048));
	CHECK(rms(a, 0, 2048) > 0.05);
	CHECK(rms(a, 2048, 2048) > 0.01); // the synced read of a noise table at Position 0.55 is quiet, and not silent
#if FEATHERS_PINNED_PLATFORM
	CHECK(pin2Hash(a) == 8753969093048112212ull);
#endif
}

TEST_CASE("the second pin, (e) a four-slot chain A from B from C from D, Width up, is the same whatever the call cuts") {
	const std::vector<float> a = chainRoad(32);
	const std::vector<float> b = chainRoad(8); // a call is cut to a multiple of four (the raw voice's `beginCall` renders whole groups of four and refuses fewer); the grouped voice in (a) takes any cut
	CHECK(a == b);
	CHECK(rms(a, 0, 2048) > 0.3);
#if FEATHERS_PINNED_PLATFORM
	CHECK(pin2Hash(a) == 1636419862558640051ull);
#endif
}

// THE SAMPLE KIND: one cycle of the slot's phase is one period at its root key. A sine file whose period is that period is,
// read so, the Basic sine slot: the cases restate the read in closed form (the file's own contract) and compare by value.
namespace {

/// A SINE (channel 0) AND A COSINE (channel 1) FILE in closed form: `period` frames a cycle, `frames` long, silent outside.
struct ClosedFormFile {
	double period = 0.0;
	double frames = 0.0;
	double phase = 0.0; ///< channel 1's lead, in cycles
	static float read(const void* data, int channel, double frame, double) noexcept {
		const auto* f = static_cast<const ClosedFormFile*>(data);
		if (!(frame >= 0.0) || frame >= f->frames) {
			return 0.0f;
		}
		const double c = frame / f->period + (channel == 1 ? f->phase : 0.0);
		return static_cast<float>(std::sin(2.0 * kPi * c));
	}
};

fmx::SampleView viewOf(const ClosedFormFile& f, int channels = 1) {
	fmx::SampleView v;
	v.data = &f;
	v.read = &ClosedFormFile::read;
	v.frames = f.frames;
	v.rate = kRate;
	v.channels = channels;
	return v;
}

constexpr double kA4 = 440.0;
constexpr float kA4Key = 69.0f;

fmx::Controls allOffSlots() {
	fmx::Controls c;
	for (fmx::SlotControls& s : c.slot) {
		s.kind = fmx::Kind::Off;
		s.level = 0.0f;
	}
	return c;
}

void asSineSample(fmx::SlotControls& s, const ClosedFormFile& f, uint64_t serial, int channels = 1) {
	s.kind = fmx::Kind::Sample;
	s.sample = viewOf(f, channels);
	s.sampleSerial = serial;
	s.sampleRootKey = kA4Key;
	s.level = 1.0f;
}

void asBasicSine(fmx::SlotControls& s) {
	s.kind = fmx::Kind::Basic;
	s.shapes = { 1.0f, 0.0f, 0.0f, 0.0f };
	s.level = 1.0f;
}

float worstOf(const std::vector<float>& a, const std::vector<float>& b) {
	float w = 0.0f;
	for (size_t i = 0; i < a.size(); ++i) {
		w = std::max(w, std::fabs(a[i] - b[i]));
	}
	return w;
}

} // namespace

TEST_CASE("sample slot: a sine file at its root key, the note on the root, is the Basic sine slot sample for sample") {
	const ClosedFormFile file { kRate / kA4, 4.0 * kRate };
	fmx::Controls basic = allOffSlots();
	asBasicSine(basic.slot[0]);
	fmx::Controls sample = allOffSlots();
	asSineSample(sample.slot[0], file, 1);
	fmx::Voice vb = makeVoice(basic, kA4, 7);
	fmx::Voice vs = makeVoice(sample, kA4, 7);
	const std::vector<float> b = monoOf(vb, 4096);
	const std::vector<float> s = monoOf(vs, 4096);
	CAPTURE(worstOf(b, s));
	CHECK(worstOf(b, s) < 2.0e-3f);
	CHECK(rms(s, 1024, 3072) > 0.5); // not vacuous: it sounds
	// AND THE READ, BY VALUE: 4096 host samples at 440 Hz are 4096 x 440 / 48000 cycles, each a period of the file.
	CHECK(vs.samplePosForTest(0) == doctest::Approx(4096.0 * kA4 / kRate * file.period).epsilon(1e-9));
}

TEST_CASE("sample slot: as a carrier, a routed phase modulation of c cycles moves the read by c periods, as it moves a Basic slot by c cycles") {
	const ClosedFormFile file { kRate / kA4, 4.0 * kRate };
	const auto withModulator = [](fmx::Controls c) {
		asBasicSine(c.slot[1]);
		c.slot[1].coarseSemitones = 7.0f;
		c.slot[1].level = 0.0f; // a modulator only
		c.route[static_cast<size_t>(fmx::routeIndex(0, 1))].fm = 0.8f;
		return c;
	};
	fmx::Controls basic = allOffSlots();
	asBasicSine(basic.slot[0]);
	fmx::Controls sample = allOffSlots();
	asSineSample(sample.slot[0], file, 2);
	sample.slot[0].sampleStart = 100.0 * file.period; // whole periods in, so a modulation that reads back from the start still reads the file
	fmx::Voice vb = makeVoice(withModulator(basic), kA4, 3);
	fmx::Voice vs = makeVoice(withModulator(sample), kA4, 3);
	const std::vector<float> b = monoOf(vb, 4096);
	const std::vector<float> s = monoOf(vs, 4096);
	CAPTURE(worstOf(b, s));
	CHECK(worstOf(b, s) < 3.0e-3f);
	// NOT VACUOUS: the modulation moved the sound (the unmodulated sample is another signal).
	fmx::Voice plain = makeVoice(sample, kA4, 3);
	CHECK(worstOf(monoOf(plain, 4096), s) > 0.2f);
}

TEST_CASE("sample slot: as a modulator, a sine file at its root drives a Basic carrier as the Basic sine modulator does") {
	const ClosedFormFile file { kRate / kA4, 4.0 * kRate };
	const auto withCarrier = [](fmx::Controls c) {
		asBasicSine(c.slot[0]);
		c.slot[1].level = 0.0f;
		c.route[static_cast<size_t>(fmx::routeIndex(0, 1))].fm = 0.6f;
		return c;
	};
	fmx::Controls basic = allOffSlots();
	asBasicSine(basic.slot[1]);
	fmx::Controls sample = allOffSlots();
	asSineSample(sample.slot[1], file, 3);
	fmx::Voice vb = makeVoice(withCarrier(basic), kA4, 5);
	fmx::Voice vs = makeVoice(withCarrier(sample), kA4, 5);
	const std::vector<float> b = monoOf(vb, 4096);
	const std::vector<float> s = monoOf(vs, 4096);
	CAPTURE(worstOf(b, s));
	CHECK(worstOf(b, s) < 3.0e-3f);
	CHECK(rms(s, 1024, 3072) > 0.3);
}

TEST_CASE("sample slot: its pitch is a Basic slot's: Coarse and Fine give it the same ratio, and its read moves by that ratio") {
	const ClosedFormFile file { kRate / kA4, 8.0 * kRate };
	fmx::Controls basic = allOffSlots();
	asBasicSine(basic.slot[0]);
	basic.slot[0].coarseSemitones = 7.0f;
	basic.slot[0].fineCents = 23.0f;
	fmx::Controls sample = allOffSlots();
	asSineSample(sample.slot[0], file, 4);
	sample.slot[0].coarseSemitones = 7.0f;
	sample.slot[0].fineCents = 23.0f;
	fmx::Voice vb = makeVoice(basic, kA4, 7);
	fmx::Voice vs = makeVoice(sample, kA4, 7);
	CHECK(vs.ratioForTest(0) == vb.ratioForTest(0));
	const double ratio = std::exp2((7.0 + 23.0 / 100.0) / 12.0);
	CHECK(static_cast<double>(vs.ratioForTest(0)) == doctest::Approx(ratio).epsilon(1e-6));
	const std::vector<float> b = monoOf(vb, 2048);
	const std::vector<float> s = monoOf(vs, 2048);
	CHECK(worstOf(b, s) < 3.0e-3f);
	CHECK(vs.samplePosForTest(0) == doctest::Approx(2048.0 * kA4 * static_cast<double>(vs.ratioForTest(0)) / kRate * file.period).epsilon(1e-6));
}

TEST_CASE("sample slot: a one-shot is silent past its end while its read goes on with its phase, and Loop plays the span again; a note starts it at its start") {
	const ClosedFormFile file { kRate / kA4, 4.0 * kRate }; // a long file of which End lets 600 frames play (about 5.5 periods): past End there is still audio to (wrongly) read
	fmx::Controls once = allOffSlots();
	asSineSample(once.slot[0], file, 5);
	once.slot[0].sampleEnd = 600.0;
	fmx::Voice v = makeVoice(once, kA4, 7);
	const std::vector<float> out = monoOf(v, 4096);
	CHECK(rms(out, 0, 400) > 0.3); // it sounds while the file lasts
	// PAST THE END (600 frames at the file's speed): the slot reads nothing, and what is left is the decimators' ringing out (the slot is still in the mix, so they still run: below -180 dB here).
	for (size_t i = 2048; i < out.size(); ++i) {
		CAPTURE(i);
		REQUIRE(std::fabs(out[i]) < 1.0e-9f);
	}
	// THE READ WENT ON: where the phase is, in periods, every one of them.
	CHECK(v.samplePosForTest(0) == doctest::Approx(4096.0 * kA4 / kRate * file.period).epsilon(1e-9));
	// AND WHAT THE SLOT ITSELF MAKES PAST THE END IS EXACTLY NOTHING (its peak, before the decimators).
	(void)v.takeSlotPeak(0);
	(void)monoOf(v, 512);
	CHECK(v.takeSlotPeak(0) == 0.0f);
	// LOOP: the span again and again.
	fmx::Controls looped = once;
	looped.slot[0].sampleLoopMode = fmx::SampleLoop::Forward;
	fmx::Voice vl = makeVoice(looped, kA4, 7);
	const std::vector<float> l = monoOf(vl, 4096);
	CHECK(rms(l, 2048, 2048) > 0.3);
	// A NOTE STARTS IT AT ITS START.
	v.noteOn(kA4, 7);
	CHECK(v.samplePosForTest(0) == 0.0);
	const std::vector<float> again = monoOf(v, 512);
	CHECK(rms(again, 0, 400) > 0.3);
}

TEST_CASE("sample slot: a one-shot modulator past its end leaves its carrier as the carrier alone, in phase") {
	const ClosedFormFile file { kRate / kA4, 4.0 * kRate };
	fmx::Controls c = allOffSlots();
	asBasicSine(c.slot[0]);
	asSineSample(c.slot[1], file, 6);
	c.slot[1].sampleEnd = 600.0; // 600 frames play; the file goes on past End
	c.slot[1].level = 0.0f;
	c.route[static_cast<size_t>(fmx::routeIndex(0, 1))].fm = 0.6f;
	fmx::Controls alone = allOffSlots();
	asBasicSine(alone.slot[0]);
	fmx::Voice v = makeVoice(c, kA4, 9);
	fmx::Voice a = makeVoice(alone, kA4, 9);
	const std::vector<float> withMod = monoOf(v, 4096);
	const std::vector<float> plain = monoOf(a, 4096);
	CHECK(worstOf(std::vector<float>(withMod.begin(), withMod.begin() + 256), std::vector<float>(plain.begin(), plain.begin() + 256)) > 0.05f); // modulated while the file lasts
	float late = 0.0f;
	for (size_t i = 1024; i < withMod.size(); ++i) {
		late = std::max(late, std::fabs(withMod[i] - plain[i]));
	}
	CAPTURE(late);
	CHECK(late < 1.0e-6f);
}

TEST_CASE("sample slot: a stereo file plays its second channel in the right ear (the slot's ears apart), the left as the mono call") {
	ClosedFormFile file { kRate / kA4, 4.0 * kRate };
	file.phase = 0.25; // channel 1 a cosine
	fmx::Controls stereo = allOffSlots();
	asSineSample(stereo.slot[0], file, 7, 2);
	fmx::Voice v = makeVoice(stereo, kA4, 7);
	std::vector<float> l(2048), r(2048);
	for (int at = 0; at < 2048; at += 32) {
		v.renderStereo(l.data() + at, r.data() + at, 32);
	}
	// EACH EAR AGAINST A MONO RENDER OF THAT CHANNEL ALONE: the sine left, the cosine right (a file whose channel 0 is the cosine).
	fmx::Controls mono = allOffSlots();
	asSineSample(mono.slot[0], file, 8, 1);
	fmx::Voice vl = makeVoice(mono, kA4, 7);
	ClosedFormFile shifted = file;
	shifted.phase = 0.0;
	const double lead = 0.25 * shifted.period;
	struct Lead {
		const ClosedFormFile* f;
		double by;
		static float read(const void* d, int, double frame, double step) noexcept {
			const auto* x = static_cast<const Lead*>(d);
			return frame >= 0.0 && frame < x->f->frames ? ClosedFormFile::read(x->f, 0, frame + x->by, step) : 0.0f;
		}
	} cosine { &shifted, lead };
	fmx::Controls monoR = allOffSlots();
	asSineSample(monoR.slot[0], file, 9, 1);
	monoR.slot[0].sample.data = &cosine;
	monoR.slot[0].sample.read = &Lead::read;
	fmx::Voice vr = makeVoice(monoR, kA4, 7);
	CHECK(worstOf(l, monoOf(vl, 2048)) < 1.0e-6f);
	CHECK(worstOf(r, monoOf(vr, 2048)) < 1.0e-6f);
	CHECK(worstOf(l, r) > 0.5f); // not vacuous: the ears differ
}

TEST_CASE("sample slot: a Sample slot that stands idle (out of the mix, reaching nothing) moves its read with its phase, steady or ramping, and sounds in place when it is brought in") {
	const ClosedFormFile file { kRate / kA4, 8.0 * kRate };
	fmx::Controls idle = allOffSlots();
	asBasicSine(idle.slot[0]);
	asSineSample(idle.slot[1], file, 10);
	idle.slot[1].level = 0.0f; // not in the mix, and no route: not rendered
	fmx::Voice v = makeVoice(idle, kA4, 7);
	(void)monoOf(v, 1024);
	CHECK_FALSE(v.renderedForTest(1));
	CHECK(v.samplePosForTest(1) == doctest::Approx(1024.0 * kA4 / kRate * file.period).epsilon(1e-9));
	// A RAMP (Coarse moved): the idle slot steps host sample by host sample, and its read with it.
	fmx::Controls moved = idle;
	moved.slot[1].coarseSemitones = 12.0f;
	v.setControls(moved);
	(void)monoOf(v, 1024);
	CHECK_FALSE(v.renderedForTest(1));
	const double after = v.samplePosForTest(1);
	CHECK(after > 1024.0 * kA4 / kRate * file.period * 1.5); // past 1.5 x: the octave up took hold over the ramp
	CHECK(after < 1024.0 * kA4 / kRate * file.period * 3.0);
	// THE SAME STEPS AS A SLOT THAT SOUNDED ALL ALONG (the same controls, the slot in the mix): the read is where the idle one's is.
	fmx::Controls sounding = idle;
	sounding.slot[1].level = 1.0f;
	fmx::Voice all = makeVoice(sounding, kA4, 7);
	(void)monoOf(all, 1024);
	CHECK(all.renderedForTest(1));
	fmx::Controls soundingMoved = sounding;
	soundingMoved.slot[1].coarseSemitones = 12.0f;
	all.setControls(soundingMoved);
	(void)monoOf(all, 1024);
	CHECK(v.samplePosForTest(1) == doctest::Approx(all.samplePosForTest(1)).epsilon(1e-9));
}

TEST_CASE("sample slot: as a carrier, AM and ring modulation from a later slot act on a Sample's read as on a Basic slot's, by value") {
	const ClosedFormFile file { kRate / kA4, 4.0 * kRate };
	for (const bool ring : { false, true }) {
		CAPTURE(ring);
		const auto withModulator = [&](fmx::Controls c) {
			asBasicSine(c.slot[1]);
			c.slot[1].coarseSemitones = 5.0f;
			c.slot[1].level = 0.0f;
			fmx::Route& r = c.route[static_cast<size_t>(fmx::routeIndex(0, 1))];
			(ring ? r.ring : r.am) = 0.7f;
			return c;
		};
		fmx::Controls basic = allOffSlots();
		asBasicSine(basic.slot[0]);
		fmx::Controls sample = allOffSlots();
		asSineSample(sample.slot[0], file, ring ? 12u : 11u);
		fmx::Voice vb = makeVoice(withModulator(basic), kA4, 3);
		fmx::Voice vs = makeVoice(withModulator(sample), kA4, 3);
		const std::vector<float> b = monoOf(vb, 4096);
		const std::vector<float> s = monoOf(vs, 4096);
		CAPTURE(worstOf(b, s));
		CHECK(worstOf(b, s) < 2.0e-3f);
		fmx::Voice plain = makeVoice(sample, kA4, 3);
		CHECK(worstOf(monoOf(plain, 4096), s) > 0.2f); // not vacuous: the modulation is heard
	}
}
