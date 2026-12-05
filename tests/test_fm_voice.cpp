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

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace {

using namespace feathers;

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
	c.a.level = 0.5f;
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
	c.b.coarseSemitones = kThird; // B at 3 f
	c.b.level = 0.0f;
	const float index = 0.3f; // cycles
	c.fmFromB = index;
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
	c.b.coarseSemitones = kThird;
	c.b.level = 0.0f;
	c.amFromB = 0.5f;
	fmx::Voice v = makeVoice(c);
	const auto x = renderMono(v, kTotal);
	CHECK(std::abs((amplitudeAt(x, kSkip, kWindow, 480.0)) - (1.0)) < 0.01);
	CHECK(std::abs((amplitudeAt(x, kSkip, kWindow, 960.0)) - (0.25)) < 0.02);
	CHECK(std::abs((amplitudeAt(x, kSkip, kWindow, 1920.0)) - (0.25)) < 0.02);
}

TEST_CASE("FM voice: ring modulation by B removes A and leaves the sum and difference lines at 1 / 2") {
	fmx::Controls c;
	c.b.coarseSemitones = kThird;
	c.b.level = 0.0f;
	c.ringFromB = 1.0f;
	fmx::Voice v = makeVoice(c);
	const auto x = renderMono(v, kTotal);
	CHECK(amplitudeAt(x, kSkip, kWindow, 480.0) < 2.0e-3);
	CHECK(std::abs((amplitudeAt(x, kSkip, kWindow, 960.0)) - (0.5)) < 0.02);
	CHECK(std::abs((amplitudeAt(x, kSkip, kWindow, 1920.0)) - (0.5)) < 0.02);
}

TEST_CASE("FM voice: Sub is a sine an octave below, at its level") {
	fmx::Controls c;
	c.a.level = 0.0f;
	c.subLevel = 0.8f;
	c.subOctave = -1;
	fmx::Voice v = makeVoice(c);
	const auto x = renderMono(v, kTotal);
	CHECK(std::abs((amplitudeAt(x, kSkip, kWindow, 240.0)) - (0.8)) < 0.01);
	CHECK(amplitudeAt(x, kSkip, kWindow, 480.0) < 1.0e-3);
}

TEST_CASE("FM voice: Noise at its lowest colour has the level the design gives it, and a seed names the stream") {
	fmx::Controls c;
	c.a.level = 0.0f;
	c.noiseLevel = 1.0f;
	c.noiseColor = 0.0f;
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
	c.b.coarseSemitones = kThird;
	c.fmFromB = 0.2f;
	fmx::Voice quiet = makeVoice(c, 480.0);
	std::array<float, 32> block {};
	quiet.renderMono(block.data(), 32);
	CHECK(quiet.fmScaleForTest() == 1.0f);
	c.fmFromB = 20.0f;
	fmx::Voice loud = makeVoice(c, 480.0);
	loud.renderMono(block.data(), 32);
	// f_A + 2 pi I f_B at 70 kHz: restated.
	const double fA = 480.0, fB = 1440.0;
	const double expected = (70000.0 - fA) / (2.0 * kPi * 20.0 * fB);
	CHECK(std::abs((static_cast<double>(loud.fmScaleForTest())) - (expected)) < 1.0e-5);
	CHECK(loud.mipForTest() >= 0);
	// A HIGHER NOTE CALLS FOR A POORER MIP, never a richer.
	fmx::Voice high = makeVoice(c, 4800.0);
	high.renderMono(block.data(), 32);
	CHECK(high.mipForTest() >= loud.mipForTest());
}

TEST_CASE("FM voice: a control change arrives over 32 host samples whatever the call sizes") {
	fmx::Controls c;
	c.a.level = 1.0f;
	fmx::Controls next = c;
	next.a.level = 0.5f;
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
	c.b.coarseSemitones = kThird;
	c.b.level = 0.0f;
	c.fmFromB = 0.3f;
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
	negated.fmFromB = -0.3f;
	fmx::Voice n = makeVoice(negated);
	const auto want = renderMono(n, kTotal);
	CHECK(std::equal(r.begin(), r.end(), want.begin()));
}

TEST_CASE("FM voice: a stereo render after mono ones continues both ears from the same history (no click when Width is turned up mid-note)") {
	fmx::Controls c;
	c.a.shapes = { 0.0f, 0.0f, 1.0f, 0.0f }; // a saw: plenty for a decimator to remember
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
	on.b.level = 0.5f;
	on.b.coarseSemitones = 7.0f;
	on.noiseLevel = 0.4f;
	on.subLevel = 0.4f;
	on.fmFromB = 0.4f;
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
	running.b.level = 1.0e-30f;
	running.noiseLevel = 1.0e-30f;
	running.subLevel = 1.0e-30f;
	running.b.coarseSemitones = 7.0f;
	fmx::Controls on = idle;
	on.b.level = 0.5f;
	on.b.coarseSemitones = 7.0f;
	on.noiseLevel = 0.4f;
	on.subLevel = 0.4f;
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
	idle.b.coarseSemitones = 7.0f;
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
