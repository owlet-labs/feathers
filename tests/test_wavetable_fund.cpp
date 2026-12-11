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

// REMOVING THE FUNDAMENTAL, through the kernel: with the switch on, the first harmonic of what a table plays is at the float floor at every Position, under phase warps and routed FM, on every mip (a low pitch reads a
// 4096-point row, a high one a 64-point row), and the other harmonics are as they were. Every figure is measured here by projecting the render on the harmonics (an independent restatement), and printed.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "dsp/basic_shapes.h"
#include "dsp/fm_voice.h"
#include "dsp/wavetable.h"
#include "dsp/wavetable_builtin.h"

#include "platform_pin.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <cmath>
#include <vector>

using namespace feathers;

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kRate = 48000.0;
constexpr int kTotal = 9600;
constexpr int kSkip = 2400; // the window is 7200 samples: whole cycles at 480 Hz (72) and at 6 kHz (900)

struct Patch {
	const TableSet* set = nullptr;
	bool remove = false;
	float posFrom = 0.3f;
	float posTo = 0.3f;
	double hz = 480.0;
	bool warpAndFm = false;
};

std::vector<float> render(const Patch& p) {
	const auto controls = [&](float position) {
		fmx::Controls c;
		for (fmx::SlotControls& s : c.slot) {
			s.kind = fmx::Kind::Off;
			s.level = 0.0f;
		}
		fmx::SlotControls& a = c.slot[0];
		a.kind = fmx::Kind::Table;
		a.table = p.set;
		a.tableSerial = p.set->buildSerial();
		a.position = position;
		a.level = 1.0f;
		a.removeFundamental = p.remove;
		if (p.warpAndFm) {
			fmx::SlotControls& b = c.slot[1]; // a modulator: a sine at twice the note, not heard, routed into A as FM
			b.kind = fmx::Kind::Basic;
			b.shapes = { 1.0f, 0.0f, 0.0f, 0.0f };
			b.coarseSemitones = 12.0f;
			b.level = 0.0f;
			c.route[0].fm = 0.15f;
		}
		c.master = 1.0f;
		return c;
	};
	fmx::Voice v;
	v.setSampleRate(kRate);
	v.reset();
	v.setControls(controls(p.posFrom));
	v.noteOn(p.hz, 7);
	std::vector<float> out(kTotal);
	for (int at = 0; at < kTotal; at += fmx::kMaxHost) {
		if (p.posTo != p.posFrom) {
			v.setControls(controls(p.posFrom + (p.posTo - p.posFrom) * static_cast<float>(at) / static_cast<float>(kTotal)));
		}
		v.renderMono(out.data() + at, fmx::kMaxHost);
	}
	return out;
}

/// The amplitude of the component at `hz` over the window, by projection on a sine and a cosine.
double amplitudeAt(const std::vector<float>& x, double hz) {
	double c = 0.0, s = 0.0;
	for (int i = kSkip; i < kTotal; ++i) {
		const double t = static_cast<double>(i) / kRate;
		c += static_cast<double>(x[static_cast<size_t>(i)]) * std::cos(2.0 * kPi * hz * t);
		s += static_cast<double>(x[static_cast<size_t>(i)]) * std::sin(2.0 * kPi * hz * t);
	}
	return 2.0 * std::hypot(c, s) / (kTotal - kSkip);
}

double dbOf(double r) { return 20.0 * std::log10(std::max(r, 1.0e-12)); }

/// A SYNTHETIC TABLE of `frames` frames, each a stack of harmonics 1..12 that changes from frame to frame, built by the builder an import uses.
std::vector<float> syntheticSource(int frames) {
	std::vector<float> src(static_cast<size_t>(frames) * TableSet::kSourceLength);
	for (int f = 0; f < frames; ++f) {
		for (int i = 0; i < TableSet::kSourceLength; ++i) {
			double v = 0.0;
			for (int k = 1; k <= 12; ++k) {
				v += std::sin(2.0 * kPi * k * i / TableSet::kSourceLength + 0.7 * k * f) * (k == 1 ? 0.6 : 0.5 / k) * (1.0 + 0.3 * std::sin(0.9 * f + k));
			}
			src[static_cast<size_t>(f) * TableSet::kSourceLength + static_cast<size_t>(i)] = static_cast<float>(0.3 * v);
		}
	}
	return src;
}

/// THE SAME SOURCE WITH EVERY FRAME'S FIRST HARMONIC TAKEN OUT AT BUILD (the restatement of the switch).
std::vector<float> withoutFundamental(std::vector<float> src, int frames) {
	constexpr int N = TableSet::kSourceLength;
	for (int f = 0; f < frames; ++f) {
		float* x = src.data() + static_cast<size_t>(f) * N;
		double a = 0.0, b = 0.0;
		for (int i = 0; i < N; ++i) {
			a += static_cast<double>(x[i]) * std::cos(2.0 * kPi * i / N);
			b += static_cast<double>(x[i]) * std::sin(2.0 * kPi * i / N);
		}
		a *= 2.0 / N;
		b *= 2.0 / N;
		for (int i = 0; i < N; ++i) {
			x[i] = static_cast<float>(static_cast<double>(x[i]) - a * std::cos(2.0 * kPi * i / N) - b * std::sin(2.0 * kPi * i / N));
		}
	}
	return src;
}

} // namespace

TEST_CASE("remove fundamental: harmonic 1 is at the floor and the overtones are as they were, for a built-in and an imported-like table, at a low and a high pitch; with Position moving it is the table zeroed at build") {
	wavetable::ensureBuiltins();
	warmShapeTables();
	const std::vector<float> synth = syntheticSource(5);
	const std::shared_ptr<const TableSet> imported = TableSet::build(synth.data(), 5);
	REQUIRE(imported != nullptr);
	struct Table {
		const char* name;
		const TableSet* set;
		std::shared_ptr<const TableSet> zeroed; // the same source with every frame's first harmonic taken out at build
	};
	std::vector<Table> tables;
	tables.push_back({ "built-in Pulse Width", wavetable::builtinSet(4), TableSet::build(withoutFundamental(wavetable::builtinSource(4), 64).data(), 64) });
	tables.push_back({ "built-in Shapes", wavetable::builtinSet(0), TableSet::build(withoutFundamental(wavetable::builtinSource(0), 64).data(), 64) });
	tables.push_back({ "imported-like", imported.get(), TableSet::build(withoutFundamental(synth, 5).data(), 5) });
	double worstFloorDb = -300.0, worstOvertone = 0.0, worstMoving = 0.0;
	for (const Table& t : tables) {
		for (const double hz : { 480.0, 5000.0, 6000.0 }) {
			for (const bool moving : { false, true }) {
				CAPTURE(std::string(t.name));
				CAPTURE(hz);
				CAPTURE(moving);
				Patch p;
				p.set = t.set;
				p.hz = hz;
				p.posFrom = 0.2f;
				p.posTo = moving ? 0.8f : 0.2f;
				const std::vector<float> off = render(p);
				p.remove = true;
				const std::vector<float> on = render(p);
				if (!moving) {
					// STILL: the projection on harmonic 1 is a clean measure.
					const double offOne = amplitudeAt(off, hz), onOne = amplitudeAt(on, hz);
					REQUIRE(offOne > 0.02); // non-vacuous: the table has a fundamental to remove
					worstFloorDb = std::max(worstFloorDb, dbOf(onOne / offOne));
					CHECK(dbOf(onOne / offOne) < -90.0);
					for (int h = 2; h <= 8; ++h) {
						if (hz * h > 22000.0) {
							break;
						}
						const double d = std::abs(amplitudeAt(on, hz * h) - amplitudeAt(off, hz * h));
						worstOvertone = std::max(worstOvertone, d);
						CHECK(d < 1.0e-4);
					}
				}
				else {
					// MOVING: the position's steps (one a block) spread every harmonic's change over the spectrum, so a projection at f0 reads that and not the fundamental; what is claimed is the sample-for-sample
					// equality with the same patch on the table whose fundamental was zeroed at build.
					Patch z = p;
					z.set = t.zeroed.get();
					z.remove = false;
					const std::vector<float> want = render(z);
					double d = 0.0, dOff = 0.0;
					for (int i = kSkip; i < kTotal; ++i) {
						d = std::max(d, static_cast<double>(std::abs(on[static_cast<size_t>(i)] - want[static_cast<size_t>(i)])));
						dOff = std::max(dOff, static_cast<double>(std::abs(off[static_cast<size_t>(i)] - want[static_cast<size_t>(i)])));
					}
					worstMoving = std::max(worstMoving, d);
					CHECK(d < 1.0e-6);
					CHECK(dOff > 1000.0 * d); // non-vacuous: without the switch it is a different signal
				}
			}
		}
	}
	MESSAGE("still: worst harmonic 1 with the switch on " << worstFloorDb << " dB re its level with it off, worst overtone change " << worstOvertone << "; moving: worst sample difference from the zeroed table " << worstMoving);
}

TEST_CASE("remove fundamental: with no warp that acts, under routed FM, the render is that of the same patch on a table whose fundamental was zeroed at build (with a warp, the fundamental of what is played is taken out: test_wavetable_played)") {
	wavetable::ensureBuiltins();
	warmShapeTables();
	const std::vector<float> synth = syntheticSource(4);
	const std::shared_ptr<const TableSet> full = TableSet::build(synth.data(), 4);
	const std::vector<float> zeroed = withoutFundamental(synth, 4);
	const std::shared_ptr<const TableSet> without = TableSet::build(zeroed.data(), 4);
	REQUIRE(full != nullptr);
	REQUIRE(without != nullptr);
	double worst = 0.0, level = 0.0;
	for (const double hz : { 480.0, 5000.0, 6000.0 }) {
		for (const bool moving : { false, true }) {
			Patch p;
			p.hz = hz;
			p.warpAndFm = true;
			p.posFrom = 0.25f;
			p.posTo = moving ? 0.75f : 0.25f;
			p.set = full.get();
			p.remove = true;
			const std::vector<float> on = render(p);
			p.set = without.get();
			p.remove = false;
			const std::vector<float> want = render(p);
			p.set = full.get();
			const std::vector<float> plain = render(p); // non-vacuous: the switch is not a no-op
			double d = 0.0, dPlain = 0.0;
			for (int i = kSkip; i < kTotal; ++i) {
				const size_t k = static_cast<size_t>(i);
				d = std::max(d, static_cast<double>(std::abs(on[k] - want[k])));
				dPlain = std::max(dPlain, static_cast<double>(std::abs(plain[k] - want[k])));
				level = std::max(level, static_cast<double>(std::abs(want[k])));
			}
			worst = std::max(worst, d);
			CAPTURE(hz);
			CAPTURE(moving);
			CHECK(d < 2.0e-4);
			CHECK(dPlain > 100.0 * d);
		}
	}
	MESSAGE("worst sample difference from the table zeroed at build " << worst << " (peak level " << level << ")");
}

TEST_CASE("remove fundamental: a frame holding only the first harmonic becomes silent, and is exactly the overtone crossfade where it meets a frame that has them") {
	warmShapeTables();
	constexpr int N = TableSet::kSourceLength;
	std::vector<float> src(2 * static_cast<size_t>(N));
	for (int i = 0; i < N; ++i) {
		const double th = 2.0 * kPi * i / N;
		src[static_cast<size_t>(i)] = static_cast<float>(0.8 * std::sin(th));                               // a sine
		src[static_cast<size_t>(N + i)] = static_cast<float>(0.8 * std::sin(th) + 0.4 * std::sin(2.0 * th)); // the sine and a second harmonic
	}
	const std::shared_ptr<const TableSet> set = TableSet::build(src.data(), 2);
	REQUIRE(set != nullptr);
	for (const double hz : { 480.0, 5000.0, 6000.0 }) {
		CAPTURE(hz);
		Patch p;
		p.set = set.get();
		p.hz = hz;
		p.remove = true;
		p.posFrom = p.posTo = 0.0f;
		const std::vector<float> silent = render(p);
		double peak = 0.0;
		for (int i = kSkip; i < kTotal; ++i) {
			peak = std::max(peak, static_cast<double>(std::abs(silent[static_cast<size_t>(i)])));
		}
		MESSAGE("a pure-sine frame, switch on, " << hz << " Hz: peak " << peak << " (" << dbOf(peak / 0.8) << " dB re the sine)");
		CHECK(peak < 1.0e-5); // near silence: the float floor of the subtraction, not an exact zero
		p.posFrom = p.posTo = 1.0f;
		const std::vector<float> second = render(p);
		CHECK(std::abs(amplitudeAt(second, hz * 2) - 0.4 * set->scale()) < 2.5e-3); // the table is scaled as a whole (its peak was above 1); the 64-point mip's linear read passes harmonic 2 at 0.997, which is the rest
		CHECK(amplitudeAt(second, hz) < 1.0e-5);
		p.posFrom = p.posTo = 0.5f;
		const std::vector<float> mid = render(p);
		CHECK(std::abs(amplitudeAt(mid, hz * 2) - 0.2 * set->scale()) < 2.5e-3); // the overtone crossfades as the frames do
		CHECK(amplitudeAt(mid, hz) < 1.0e-5);
	}
}

#if FEATHERS_PINNED_PLATFORM
namespace {
constexpr uint64_t kNoWarpDigest = 18190132046042265645ull; // a slot with no acting warp keeps the per-mip method to the bit; first taken before the played-sample estimator existed, re-taken when the built-ins went to full scale (the value check below ties it to the old bits at 0.9)
}

TEST_CASE("remove fundamental: a slot with no warp that acts renders the same bits it rendered before the estimator existed (pinned)") {
	wavetable::ensureBuiltins();
	warmShapeTables();
	uint64_t h = 1469598103934665603ull;
	for (const int t : { 0, 4, 12 }) {
		for (const double hz : { 480.0, 5000.0 }) {
			for (const bool moving : { false, true }) {
				Patch p;
				p.set = wavetable::builtinSet(t);
				p.hz = hz;
				p.remove = true;
				p.posFrom = 0.2f;
				p.posTo = moving ? 0.7f : 0.2f;
				for (const float v : render(p)) {
					uint32_t b;
					std::memcpy(&b, &v, 4);
					for (int i = 0; i < 4; ++i) {
						h = (h ^ ((b >> (8 * i)) & 0xFFu)) * 1099511628211ull;
					}
				}
			}
		}
	}
	MESSAGE("no-warp remove fundamental digest " << h);
	CHECK(h == kNoWarpDigest);
	// THE VALUE BESIDE THE PIN: the built-ins are one scale, and the digest moved when that went from 0.9 to full scale. The same table built at 0.9 renders the same signal at 0.9 of the level (the method is linear in the table), so the pinned bits are the method's as before, scaled.
	for (const int t : { 0, 4, 12 }) {
		std::vector<float> src = wavetable::builtinSource(t);
		for (float& v : src) {
			v *= 0.9f / wavetable::kBuiltinPeak;
		}
		const std::shared_ptr<const TableSet> old = TableSet::build(src.data(), wavetable::kBuiltinFrames, 0.9f);
		REQUIRE(old != nullptr);
		for (const double hz : { 480.0, 5000.0 }) {
			Patch p;
			p.set = wavetable::builtinSet(t);
			p.hz = hz;
			p.remove = true;
			p.posFrom = 0.2f;
			p.posTo = 0.7f;
			const std::vector<float> now = render(p);
			p.set = old.get();
			const std::vector<float> then = render(p);
			REQUIRE(now.size() == then.size());
			double worst = 0.0, peak = 0.0;
			for (size_t i = 0; i < now.size(); ++i) {
				worst = std::max(worst, std::fabs(static_cast<double>(now[i]) * 0.9 - static_cast<double>(then[i])));
				peak = std::max(peak, std::fabs(static_cast<double>(now[i])));
			}
			INFO("table ", t, " at ", hz, " Hz");
			CHECK(peak > 0.05); // not vacuous: something was rendered
			CHECK(worst < 2.0e-4);
		}
	}
}
#endif
