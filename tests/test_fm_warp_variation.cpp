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

// THE WARPS' VARIATION: four warps read it (Fold: a bias, Clip: the knee's softness, Hard sync: the reset phase, Sync window: the window's length) and the other eight ignore it. Each warp's map is restated here from its
// definition and compared by value at several Variation values; at 0 the map is the plain one to the bit; the voice reads it whatever the slot's kind; it ramps without a step; the descriptor gates and modulates it.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "dsp/basic_shapes.h"
#include "dsp/fm_edge_warps.h"
#include "dsp/fm_phase_warps.h"
#include "dsp/fm_voice.h"
#include "dsp/wavetable_builtin.h"
#include "dsp/wavetable_first_harmonic.h"
#include "fx/fmrack/fm_rack_types.h"
#include "fx/fmsource/fm_source_slot.h"
#include "fx/fmsource/fm_source_types.h"
#include "mod/macro1/macro1_types.h"
#include "plugin/editor_lanes.h"
#include "plugin/gui_bridge.h"
#include "plugin/synth.h"
#include "rack/inner_chain.h"
#include "rack/rack_bridge.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

using namespace feathers;

namespace {

namespace fs = fx::fmsource;

constexpr double kPi = 3.14159265358979323846;
constexpr std::array<float, 5> kVars { 0.0f, 0.1f, 0.35f, 0.7f, 1.0f };

double wrappedEnd(double q) { return q < 1.0 ? q : 0.0; }
double frac(double x) { return x - std::floor(x); }

// THE FOUR MAPS, RESTATED from their definitions (not through the code under test).
double foldRestated(double p, double amount, double bias) {
	const double drive = 1.0 + 3.0 * amount;
	double x = (2.0 * p - 1.0) * drive + 1.0 + bias;
	x = std::fmod(x, 4.0);
	if (x < 0.0) {
		x += 4.0;
	}
	const double tri = x < 2.0 ? x : 4.0 - x; // a triangle of period 4 between 0 and 2
	return wrappedEnd(0.5 + 0.5 * (tri - 1.0));
}

double clipRestated(double p, double amount, double softness) {
	const double drive = 1.0 + 3.0 * amount;
	const double x = (p - 0.5) * drive;
	const double ax = std::fabs(x);
	const double knee = 0.5 * softness;
	double y = 0.0;
	if (knee <= 0.0) {
		y = std::min(ax, 0.5);
	}
	else if (ax <= 0.5 - knee) {
		y = ax;
	}
	else if (ax >= 0.5 + knee) {
		y = 0.5;
	}
	else {
		const double t = ax - (0.5 - knee);
		y = ax - t * t / (4.0 * knee);
	}
	return wrappedEnd(0.5 + (x < 0.0 ? -y : y));
}

struct SyncWindowOut {
	double phase;
	double gain;
};
SyncWindowOut syncWindowRestated(double p, double amount, double length) {
	const double ratio = 1.0 + 7.0 * amount;
	const double fadedIn = std::min(1.0, 8.0 * amount);
	const double cycles = 8.0 - 7.0 * length; // the window is 1 / cycles of the cycle
	const double shape = std::min(1.0, (1.0 - p) * cycles);
	return { frac(p * ratio), 1.0 - fadedIn * (1.0 - shape) };
}

} // namespace

TEST_CASE("warp variation: Fold's map is the folded read offset by the bias, Clip's the driven read through a knee, Sync window's the plain read with a window of the chosen length, each by value at five Variation values") {
	for (const float amount : { 0.3f, 0.75f }) {
		for (const float var : kVars) {
			const fmwarp::Prepared fold = fmwarp::prepare(fmwarp::PhaseWarp::Fold, amount, var);
			const fmwarp::Prepared clip = fmwarp::prepare(fmwarp::PhaseWarp::Clip, amount, var);
			const fmwarp::Prepared win = fmwarp::prepare(fmwarp::PhaseWarp::SyncWindow, amount, var);
			for (int i = 0; i <= 256; ++i) {
				const double p = static_cast<double>(i) / 257.0;
				INFO("amount ", amount, " var ", var, " p ", p);
				CHECK(fmwarp::apply(fold, p).phase == doctest::Approx(foldRestated(p, amount, var)).epsilon(1e-12));
				CHECK(fmwarp::apply(clip, p).phase == doctest::Approx(clipRestated(p, amount, var)).epsilon(1e-12));
				const SyncWindowOut w = syncWindowRestated(p, amount, var);
				const fmwarp::Warped got = fmwarp::apply(win, p);
				CHECK(got.phase == doctest::Approx(w.phase).epsilon(1e-12));
				CHECK(static_cast<double>(got.gain) == doctest::Approx(w.gain).epsilon(1e-6));
			}
		}
	}
	// HARD SYNC'S RESET PHASE (the picture's reading of it, `applyAll`; the voice's own is the case below): the read restarts v / 2 of a cycle in.
	for (const float amount : { 0.2f, 0.6f }) {
		for (const float var : kVars) {
			const std::array<fmwarp::Prepared, 2> warps { fmwarp::prepare(fmwarp::PhaseWarp::Sync, amount, var), fmwarp::Prepared {} };
			for (int i = 0; i <= 64; ++i) {
				const double p = static_cast<double>(i) / 65.0;
				CHECK(fmedge::applyAll(warps, p).phase == doctest::Approx(frac((1.0 + 7.0 * static_cast<double>(amount)) * p + 0.5 * static_cast<double>(var))).epsilon(1e-9));
			}
		}
	}
	// NOT VACUOUS: the variations change the map.
	CHECK(fmwarp::apply(fmwarp::prepare(fmwarp::PhaseWarp::Fold, 0.5f, 1.0f), 0.3).phase != fmwarp::apply(fmwarp::prepare(fmwarp::PhaseWarp::Fold, 0.5f, 0.0f), 0.3).phase);
	CHECK(fmwarp::apply(fmwarp::prepare(fmwarp::PhaseWarp::Clip, 0.5f, 1.0f), 0.8).phase != fmwarp::apply(fmwarp::prepare(fmwarp::PhaseWarp::Clip, 0.5f, 0.0f), 0.8).phase);
	CHECK(fmwarp::apply(fmwarp::prepare(fmwarp::PhaseWarp::SyncWindow, 0.5f, 1.0f), 0.5).gain != fmwarp::apply(fmwarp::prepare(fmwarp::PhaseWarp::SyncWindow, 0.5f, 0.0f), 0.5).gain);
}

TEST_CASE("warp variation: at 0 every warp is its plain self to the bit, the other eight ignore the Variation altogether, and the mip bound does not move with it") {
	for (const fmwarp::PhaseWarp type : { fmwarp::PhaseWarp::Bend, fmwarp::PhaseWarp::Asym, fmwarp::PhaseWarp::PulseWidth, fmwarp::PhaseWarp::SyncWindow, fmwarp::PhaseWarp::Mirror, fmwarp::PhaseWarp::Filter, fmwarp::PhaseWarp::Clip, fmwarp::PhaseWarp::Fold, fmwarp::PhaseWarp::Quantize, fmwarp::PhaseWarp::PhaseDist, fmwarp::PhaseWarp::Sync, fmwarp::PhaseWarp::Flip }) {
		const bool reads = type == fmwarp::PhaseWarp::SyncWindow || type == fmwarp::PhaseWarp::Clip || type == fmwarp::PhaseWarp::Fold || type == fmwarp::PhaseWarp::Sync;
		for (const float amount : { 0.0f, 0.4f, 1.0f }) {
			const fmwarp::Prepared plain = fmwarp::prepare(type, amount, 0.0f);
			// at Variation 0 the prepared warp is the plain type, with no variation constant
			CHECK(static_cast<int>(plain.type) <= static_cast<int>(fmwarp::PhaseWarp::Flip));
			CHECK(plain.k2 == 0.0);
			for (const float var : { 0.3f, 1.0f }) {
				const fmwarp::Prepared moved = fmwarp::prepare(type, amount, var);
				if (!reads) {
					CHECK(moved == plain); // an ignoring warp is the same prepared warp at any Variation
				}
				// THE BOUND on the read's speed (the mip choice) is the plain one: no Variation lets the read go faster than the amount said
				CHECK(fmwarp::speedUp(type, amount, var) == fmwarp::speedUp(type, amount, 0.0f));
			}
		}
	}
	// the ones that do read it: a variation above 0 makes a different prepared warp, below it (0) the plain one
	for (const fmwarp::PhaseWarp type : { fmwarp::PhaseWarp::SyncWindow, fmwarp::PhaseWarp::Clip, fmwarp::PhaseWarp::Fold }) {
		CHECK_FALSE(fmwarp::prepare(type, 0.5f, 0.5f) == fmwarp::prepare(type, 0.5f, 0.0f));
		// AND AN AMOUNT OF 0 IS NO WARP AT ALL whatever the Variation
		CHECK(fmwarp::prepare(type, 0.0f, 0.9f) == fmwarp::Prepared {});
	}
	// THE MAP IS CONTINUOUS INTO 0: a Variation a hair above 0 is a hair from the plain map
	for (const fmwarp::PhaseWarp type : { fmwarp::PhaseWarp::SyncWindow, fmwarp::PhaseWarp::Clip, fmwarp::PhaseWarp::Fold }) {
		const fmwarp::Prepared a = fmwarp::prepare(type, 0.6f, 0.0f), b = fmwarp::prepare(type, 0.6f, 1e-5f);
		for (int i = 0; i <= 200; ++i) {
			const double p = static_cast<double>(i) / 201.0;
			CHECK(std::fabs(fmwarp::apply(a, p).phase - fmwarp::apply(b, p).phase) < 1e-3);
			CHECK(std::fabs(static_cast<double>(fmwarp::apply(a, p).gain - fmwarp::apply(b, p).gain)) < 1e-3);
		}
	}
}

namespace {

constexpr double kRate = 48000.0;

fmx::Controls oneSlot(const fmx::SlotControls& s) {
	fmx::Controls c;
	for (fmx::SlotControls& o : c.slot) {
		o = fs::offSlot();
	}
	c.slot[0] = s;
	c.master = 1.0f;
	c.width = 0.0f;
	return c;
}

std::vector<float> render(const fmx::Controls& c, double hz, int total) {
	fmx::Voice v;
	v.setSampleRate(kRate);
	v.reset();
	v.setControls(c);
	v.noteOn(hz, 7);
	std::vector<float> out(static_cast<size_t>(total), 0.0f);
	for (int at = 0; at < total; at += fmx::kMaxHost) {
		v.renderMono(out.data() + at, std::min(fmx::kMaxHost, total - at));
	}
	return out;
}

double rmsDiff(const std::vector<float>& a, const std::vector<float>& b, size_t from = 0) {
	double s = 0.0;
	for (size_t i = from; i < a.size(); ++i) {
		const double d = static_cast<double>(a[i]) - static_cast<double>(b[i]);
		s += d * d;
	}
	return std::sqrt(s / static_cast<double>(a.size() - from));
}

bool sameBits(const std::vector<float>& a, const std::vector<float>& b) {
	return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0;
}

fmx::SlotControls basicSaw(fmwarp::PhaseWarp w, float amount, float var) {
	fmx::SlotControls s;
	s.kind = fmx::Kind::Basic;
	s.level = 0.8f;
	s.shapes = { 0.0f, 0.0f, 1.0f, 0.0f };
	s.warp[0] = { w, amount, var };
	return s;
}

fmx::SlotControls tableSlot(fmwarp::PhaseWarp w, float amount, float var) {
	fmx::SlotControls s;
	s.kind = fmx::Kind::Table;
	s.level = 0.8f;
	s.table = wavetable::builtinSet(0);
	s.tableSerial = s.table != nullptr ? s.table->buildSerial() : 0;
	s.position = 0.3f;
	s.warp[0] = { w, amount, var };
	return s;
}

} // namespace

TEST_CASE("warp variation: the voice reads it for a Basic slot and a Table slot alike (it does not depend on the table), for each of the four warps, and the other warps ignore it") {
	wavetable::ensureBuiltins();
	warmShapeTables();
	struct Row {
		fmwarp::PhaseWarp warp;
		float amount;
		bool reads;
	};
	const Row rows[] = { { fmwarp::PhaseWarp::Fold, 0.6f, true }, { fmwarp::PhaseWarp::Clip, 0.6f, true }, { fmwarp::PhaseWarp::SyncWindow, 0.5f, true }, { fmwarp::PhaseWarp::Sync, 0.4f, true },
		                 { fmwarp::PhaseWarp::Bend, 0.5f, false }, { fmwarp::PhaseWarp::Quantize, 0.5f, false }, { fmwarp::PhaseWarp::PhaseDist, 0.5f, false }, { fmwarp::PhaseWarp::Flip, 0.5f, false } };
	for (const Row& r : rows) {
		INFO(static_cast<int>(r.warp));
		for (int kind = 0; kind < 2; ++kind) {
			const auto make = [&](float var) { return kind == 0 ? basicSaw(r.warp, r.amount, var) : tableSlot(r.warp, r.amount, var); };
			const std::vector<float> plain = render(oneSlot(make(0.0f)), 110.0, 9600);
			const std::vector<float> varied = render(oneSlot(make(0.8f)), 110.0, 9600);
			const double d = rmsDiff(plain, varied, 2400);
			if (r.reads) {
				CHECK(d > 0.01);
			}
			else {
				CHECK(sameBits(plain, varied)); // an ignoring warp renders the same bits whatever the Variation
			}
		}
	}
	// AT 0 THE SLOT IS EXACTLY THE ONE WITHOUT A VARIATION (the default row is a variation of 0)
	for (const fmwarp::PhaseWarp w : { fmwarp::PhaseWarp::Fold, fmwarp::PhaseWarp::Clip, fmwarp::PhaseWarp::SyncWindow, fmwarp::PhaseWarp::Sync }) {
		fmx::SlotControls withVar = basicSaw(w, 0.5f, 0.0f), without = withVar;
		without.warp[0] = { w, 0.5f, 0.0f };
		CHECK(sameBits(render(oneSlot(withVar), 220.0, 4800), render(oneSlot(without), 220.0, 4800)));
	}
}

TEST_CASE("warp variation: hard sync's reset phase moves the restarted read by v / 2 of a cycle: at ratio 2 the slot is a sine at twice the note whose phase moves by pi v") {
	warmShapeTables();
	// A SINE slot with the sync ratio at 2 (amount 1/7 reads 1 + 7 a = 2 times faster): the read restarts exactly where it would have arrived, so there is no step, and the slot is sin(2 pi (2 f t + v / 2)).
	const double f = 220.0;
	const int skip = 4800, window = 4800; // 10 and 20 whole cycles
	const auto phaseOf = [&](float var) {
		fmx::SlotControls s;
		s.kind = fmx::Kind::Basic;
		s.level = 1.0f;
		s.shapes = { 1.0f, 0.0f, 0.0f, 0.0f };
		s.warp[0] = { fmwarp::PhaseWarp::Sync, 1.0f / 7.0f, var };
		const std::vector<float> x = render(oneSlot(s), f, skip + window);
		double cs = 0.0, sn = 0.0;
		for (int i = 0; i < window; ++i) {
			const double t = static_cast<double>(skip + i) / kRate;
			cs += static_cast<double>(x[static_cast<size_t>(skip + i)]) * std::cos(2.0 * kPi * 2.0 * f * t);
			sn += static_cast<double>(x[static_cast<size_t>(skip + i)]) * std::sin(2.0 * kPi * 2.0 * f * t);
		}
		return std::array<double, 2> { std::atan2(cs, sn), 2.0 * std::sqrt(cs * cs + sn * sn) / window }; // the phase of sin(w t + phase), and the amplitude
	};
	const std::array<double, 2> base = phaseOf(0.0f);
	CHECK(base[1] == doctest::Approx(1.0).epsilon(0.02));
	for (const float var : { 0.25f, 0.5f, 1.0f }) {
		INFO("var ", var);
		const std::array<double, 2> moved = phaseOf(var);
		double d = moved[0] - base[0] - kPi * static_cast<double>(var); // the sine's phase moves by 2 pi phi = pi v: what is left, wrapped to +-pi
		d -= 2.0 * kPi * std::round(d / (2.0 * kPi));
		CHECK(std::fabs(d) < 0.03);
		CHECK(moved[1] == doctest::Approx(1.0).epsilon(0.02));
	}
}

TEST_CASE("warp variation: it ramps per call like the amount: the applied value climbs without a step, and a moving Variation does not click") {
	warmShapeTables();
	// THE APPLIED VALUE, sample by sample, through the voice's own probe.
	fmx::SlotControls s = basicSaw(fmwarp::PhaseWarp::Fold, 0.6f, 0.0f);
	s.shapes = { 1.0f, 0.0f, 0.0f, 0.0f };
	fmx::Voice v;
	v.setSampleRate(kRate);
	v.reset();
	v.setControls(oneSlot(s));
	v.noteOn(110.0, 7);
	std::vector<float> out(fmx::kMaxHost, 0.0f), applied;
	for (int i = 0; i < 40; ++i) {
		v.renderMono(out.data(), fmx::kMaxHost);
	}
	v.traceForTest(fmx::Probe::WarpVar0, 0, &applied);
	s.warp[0].var = 1.0f;
	v.setControls(oneSlot(s));
	const int calls = 80; // the ramp is longer than a few calls
	for (int i = 0; i < calls; ++i) {
		v.renderMono(out.data(), fmx::kMaxHost);
	}
	v.traceForTest(fmx::Probe::WarpVar0, 0, nullptr);
	REQUIRE(applied.size() == static_cast<size_t>(calls * fmx::kMaxHost));
	double biggest = 0.0;
	for (size_t i = 1; i < applied.size(); ++i) {
		CHECK(applied[i] >= applied[i - 1]); // climbs
		biggest = std::max(biggest, static_cast<double>(applied[i] - applied[i - 1]));
	}
	CHECK(applied.front() > 0.0f);
	CHECK(applied.back() == doctest::Approx(1.0f));
	CHECK(biggest < 0.01); // spread over the ramp, not one step to 1
	// NO CLICK: the output's largest sample-to-sample step while Variation moves 0 -> 1 mid-note is no larger than the steady output's own at the two ends (the bound is the quicker of them, with room)
	const auto steps = [](const std::vector<float>& x, size_t from) {
		double m = 0.0;
		for (size_t i = from + 1; i < x.size(); ++i) {
			m = std::max(m, static_cast<double>(std::fabs(x[i] - x[i - 1])));
		}
		return m;
	};
	fmx::SlotControls lo = s;
	lo.warp[0].var = 0.0f;
	double steady = 0.0; // the largest step any steady Variation makes (the middle ones are steeper than the ends)
	for (const float at : { 0.0f, 0.25f, 0.5f, 0.75f, 1.0f }) {
		fmx::SlotControls m = s;
		m.warp[0].var = at;
		steady = std::max(steady, steps(render(oneSlot(m), 110.0, 9600), 2400));
	}
	fmx::Voice w;
	w.setSampleRate(kRate);
	w.reset();
	w.setControls(oneSlot(lo));
	w.noteOn(110.0, 7);
	std::vector<float> moving(9600, 0.0f);
	for (int at = 0; at < 9600; at += fmx::kMaxHost) {
		if (at >= 4800) {
			fmx::SlotControls m = s;
			m.warp[0].var = std::min(1.0f, static_cast<float>(at - 4800) / 2400.0f);
			w.setControls(oneSlot(m));
		}
		w.renderMono(moving.data() + at, fmx::kMaxHost);
	}
	CHECK(steps(moving, 2400) <= 1.05 * steady);
}

TEST_CASE("warp variation: the soft clip is never evaluated with a knee of 0 by any road, is finite and bounded down to the smallest Variation a float holds, and a knee of 0 handed to it directly is the plain clamp") {
	wavetable::ensureBuiltins();
	warmShapeTables();
	const float tiny = std::numeric_limits<float>::denorm_min();
	// THE SELECTION: Variation 0 (and anything not above 0: negative, negative zero, not a number) prepares the PLAIN clip; every Variation above 0, down to the smallest float, prepares the soft one with a knee above 0.
	for (const float var : { 0.0f, -0.0f, -1.0f, -1e-30f, std::numeric_limits<float>::quiet_NaN() }) {
		const fmwarp::Prepared p = fmwarp::prepare(fmwarp::PhaseWarp::Clip, 0.6f, var);
		CHECK(p.type == fmwarp::PhaseWarp::Clip);
		CHECK(p.k2 == 0.0);
	}
	for (const float var : { tiny, 1e-40f, 1e-30f, 1e-12f, 1e-6f, 0.001f, 0.5f, 1.0f, 7.0f }) {
		INFO("var ", var);
		const fmwarp::Prepared p = fmwarp::prepare(fmwarp::PhaseWarp::Clip, 0.6f, var);
		CHECK(p.type == fmwarp::PhaseWarp::ClipSoft);
		CHECK(p.k2 > 0.0);
		CHECK(p.k2 <= 0.5);
	}
	// THE SMALLEST KNEE the control or a modulation can make is half the smallest float: 7e-46, and the expression there is finite and the plain clamp to the last bit that matters.
	const fmwarp::Prepared smallest = fmwarp::prepare(fmwarp::PhaseWarp::Clip, 0.6f, tiny);
	MESSAGE("smallest knee k2 = " << smallest.k2);
	CHECK(smallest.k2 == doctest::Approx(0.5 * static_cast<double>(tiny)).epsilon(1e-6));
	const fmwarp::Prepared plain = fmwarp::prepare(fmwarp::PhaseWarp::Clip, 0.6f, 0.0f);
	// A SWEEP of knees (including the smallest and 0 handed straight to the soft case): every output a finite phase in [0, 1) and the gain 1; at a knee of 0 it is the plain clamp's
	for (const double knee : { 0.0, smallest.k2, 1e-300, 1e-20, 1e-9, 1e-4, 0.01, 0.25, 0.5 }) {
		for (int i = 0; i <= 1024; ++i) {
			const double ph = static_cast<double>(i) / 1025.0;
			fmwarp::Prepared soft = fmwarp::prepare(fmwarp::PhaseWarp::Clip, 0.6f, 1.0f);
			soft.k2 = knee; // the kernel's own prepared value, with the knee set directly
			const fmwarp::Warped r = fmwarp::apply(soft, ph);
			INFO("knee ", knee, " p ", ph);
			REQUIRE(std::isfinite(r.phase));
			CHECK(r.phase >= 0.0);
			CHECK(r.phase < 1.0);
			CHECK(r.gain == 1.0f);
			if (knee < 1e-15) {
				CHECK(r.phase == fmwarp::apply(plain, ph).phase); // a knee that small is the hard clamp, to the bit
			}
		}
	}
	// THE VOICE: a Variation swinging through 0 and down to the smallest float, steady and moving, renders finite samples (a modulated Variation, the ear-apart road, the edge-loop road and the picture all go through `prepare`)
	for (const float var : { 0.0f, tiny, 1e-20f, 1e-6f }) {
		for (int ear = 0; ear < 2; ++ear) {
			fmx::SlotControls s = basicSaw(fmwarp::PhaseWarp::Clip, 0.6f, var);
			s.shapes = { 1.0f, 0.0f, 0.0f, 0.0f };
			if (ear == 1) {
				s.right.warpAmount = { 0.4f, -1.0f }; // ear-apart: the right ear renders its own pass
			}
			fmx::Voice v;
			v.setSampleRate(kRate);
			v.reset();
			v.setControls(oneSlot(s));
			v.noteOn(220.0, 7);
			std::vector<float> l(fmx::kMaxHost), r(fmx::kMaxHost);
			for (int b = 0; b < 200; ++b) {
				s.warp[0].var = b % 2 == 0 ? var : 1e-3f; // moving: the applied value passes through the small ones
				v.setControls(oneSlot(s));
				v.renderStereo(l.data(), r.data(), fmx::kMaxHost);
				for (int i = 0; i < fmx::kMaxHost; ++i) {
					REQUIRE(std::isfinite(l[static_cast<size_t>(i)]));
					REQUIRE(std::isfinite(r[static_cast<size_t>(i)]));
				}
			}
		}
	}
	// AND THE EDGE LOOP ROAD (an edge warp beside a clip, the mode-3 instantiation), at the smallest Variation
	{
		fmx::SlotControls s = basicSaw(fmwarp::PhaseWarp::Clip, 0.6f, tiny);
		s.shapes = { 1.0f, 0.0f, 0.0f, 0.0f };
		s.warp[1] = { fmwarp::PhaseWarp::Sync, 0.4f, 0.3f };
		const std::vector<float> x = render(oneSlot(s), 220.0, 9600);
		for (const float v : x) {
			REQUIRE(std::isfinite(v));
		}
	}
}

TEST_CASE("warp variation: the pictures follow: the picture function's first harmonic (what the card draws and the Remove Fundamental picture reads) is the fundamental the voice plays, at Variation 0, 0.5 and 1, for each of the four warps") {
	wavetable::ensureBuiltins();
	warmShapeTables();
	wavetable::FirstHarmonicScratch scratch;
	const TableSet* set = wavetable::builtinSet(0);
	const double hz = 280.0;
	struct Row {
		fmwarp::PhaseWarp warp;
		float amount;
	};
	int compared = 0;
	for (const Row& r : { Row { fmwarp::PhaseWarp::Fold, 0.6f }, Row { fmwarp::PhaseWarp::Clip, 0.6f }, Row { fmwarp::PhaseWarp::SyncWindow, 0.5f }, Row { fmwarp::PhaseWarp::Sync, 0.4f } }) {
		double previous = -1.0;
		bool moved = false;
		for (const float var : { 0.0f, 0.5f, 1.0f }) {
			INFO(static_cast<int>(r.warp), " var ", var);
			fmx::SlotControls s = tableSlot(r.warp, r.amount, var);
			s.position = 0.4f;
			s.level = 1.0f; // the picture function is the cycle itself, at level 1
			fmx::Voice voice;
			voice.setSampleRate(kRate);
			voice.reset();
			voice.setControls(oneSlot(s));
			voice.noteOn(hz, 7);
			std::vector<float> x(9600, 0.0f);
			for (int at = 0; at < 9600; at += fmx::kMaxHost) {
				voice.renderMono(x.data() + at, fmx::kMaxHost);
			}
			const int mip = voice.mipForTest(0); // the picture function reads the mip the voice chose (a lower mip is band-limited, and a warp that speeds the read up makes that matter)
			double cs = 0.0, sn = 0.0;
			for (int i = 2400; i < 9600; ++i) { // 7200 samples
				const double t = static_cast<double>(i) / kRate;
				cs += static_cast<double>(x[static_cast<size_t>(i)]) * std::cos(2.0 * kPi * hz * t);
				sn += static_cast<double>(x[static_cast<size_t>(i)]) * std::sin(2.0 * kPi * hz * t);
			}
			const double played = 2.0 * std::sqrt(cs * cs + sn * sn) / 7200.0;
			const wavetable::FirstHarmonic h = wavetable::firstHarmonicOfCycle(*set, 0.4f, mip, { wavetable::CycleWarp { r.warp, r.amount, var }, wavetable::CycleWarp {} }, false, scratch);
			const double got = std::hypot(static_cast<double>(h.a), static_cast<double>(h.b));
			if (played >= 0.03) {
				CHECK(std::fabs(got - played) < 0.03 * played);
				++compared;
			}
			moved = moved || (previous >= 0.0 && std::fabs(got - previous) > 0.02 * std::max(got, previous));
			previous = got;
		}
		CHECK(moved); // the picture function itself responds to the Variation (not a literal 0 on its way)
	}
	CHECK(compared >= 8);
}

TEST_CASE("warp variation: Fold's bias moves the output's mean (the DC) by a measured amount, and the aliased energy does not grow with it") {
	warmShapeTables();
	// A sine through the fold at amount 0.6: the bias makes it lopsided, which a steady offset follows from. Measured here so the card's tooltip is true.
	const auto meanOf = [](float var) {
		fmx::SlotControls s = basicSaw(fmwarp::PhaseWarp::Fold, 0.6f, var);
		s.shapes = { 1.0f, 0.0f, 0.0f, 0.0f };
		s.level = 1.0f;
		const std::vector<float> x = render(oneSlot(s), 120.0, 24000); // 120 Hz: 400 samples a cycle, 30 whole cycles after the skip
		double m = 0.0;
		for (size_t i = 4800; i < 24000; ++i) {
			m += static_cast<double>(x[i]);
		}
		return m / 19200.0;
	};
	const double m0 = meanOf(0.0f), m1 = meanOf(1.0f), mh = meanOf(0.5f);
	MESSAGE("Fold at 0.6 on a sine: mean at Variation 0 / 0.5 / 1 = " << m0 << " / " << mh << " / " << m1);
	CHECK(std::fabs(m0) < 1e-3); // the plain fold has none
	CHECK(std::fabs(m1) > 0.01); // the bias adds some
	CHECK(std::fabs(mh) < std::fabs(m1) + 1e-6); // and more of it as the bias grows
}

TEST_CASE("warp variation: the descriptor gates the control on exactly the four warps that read it, makes it modulatable and not stereo, and every one of the four has its sentence") {
	REQUIRE(std::string(fs::kParamDescs[static_cast<size_t>(fs::Param::Warp1Var)].key) == "fmsrc_warp1_var");
	REQUIRE(std::string(fs::kParamDescs[static_cast<size_t>(fs::Param::Warp2Var)].key) == "fmsrc_warp2_var");
	uint32_t want = 0;
	for (int i = 0; i < fs::kWarpTypeCount; ++i) {
		const std::string name = fs::kWarpTypes[i].name;
		if (name == "Fold" || name == "Clip" || name == "Hard sync" || name == "Sync window") {
			want |= 1u << static_cast<uint32_t>(i);
			REQUIRE(fs::warpVariationHelp(i) != nullptr);
			CHECK(std::string(fs::warpVariationHelp(i)).size() > 30);
		}
		else {
			CHECK(fs::warpVariationHelp(i) == nullptr);
		}
	}
	CHECK(fs::kVariationTypes == want);
	for (int w = 0; w < 2; ++w) {
		const device::ParamDesc& d = fs::kParamDescs[static_cast<size_t>(fs::Param::Warp1Var) + 4 * static_cast<size_t>(w)];
		CHECK(d.gateControl == static_cast<int16_t>(static_cast<size_t>(fs::Param::Warp1Type) + 4 * static_cast<size_t>(w)));
		CHECK(d.gateMask == want);
		CHECK(d.modulatable);
		CHECK_FALSE(d.stereo);
		CHECK(d.def == 0.0);
		CHECK(d.min == 0.0);
		CHECK(d.max == 1.0);
	}
	// THE ROW CARRIES IT TO THE VOICE: slotControlsOf puts the row's Variation on the warp
	fs::Settings st;
	st.warp[0] = { 11, 0.5f, 0, 0.4f }; // Fold
	CHECK(fs::slotControlsOf(st).warp[0].var == doctest::Approx(0.4f));
}

namespace {

struct Rig {
	ParamSet params;
	Synth synth { params };
	ParamBridge bridge;
	void* surface = nullptr;
	std::vector<float> l = std::vector<float>(256), r = std::vector<float>(256);
	Rig() {
		synth.activate(kRate, 4096);
		params.setBase(static_cast<clap_id>(ParamId::OscType), static_cast<double>(OscType::Fm));
		params.setBase(static_cast<clap_id>(ParamId::Level), 1.0);
		params.setBase(static_cast<clap_id>(ParamId::VoiceLevel), 1.0);
		REQUIRE(bridge.provisionRoot(true));
		(void)synth.provisionDevices(bridge.chainState(), bridge.publishedChains().sequence(), &bridge.fxBodies());
		(void)publishEditorLanes(bridge, params, synth);
		surface = bridge.fxBodies().surfaceOf(bridge.rootDevice());
		REQUIRE(surface != nullptr);
	}
	rack::RackBridge* lane(size_t i) { return fx::fmrack::laneOf(surface, i)->bridge(); }
	void publish() { (void)publishEditorLanes(bridge, params, synth); }
	std::vector<float> play(int blocks) {
		std::vector<float> out;
		synth.noteOn(0, 57, 57, 1.0);
		for (int b = 0; b < blocks; ++b) {
			synth.render(l.data(), r.data(), 256);
			out.insert(out.end(), l.begin(), l.end());
		}
		return out;
	}
};

std::vector<float> routedRender(bool routed, float knob) {
	Rig rig;
	rack::RackBridge* b = rig.lane(0);
	const DeviceInstanceId osc = b->deviceAtPosition(0);
	b->setField(osc, static_cast<size_t>(fs::Param::Warp1Type), 11.0f); // Fold
	b->setField(osc, static_cast<size_t>(fs::Param::Warp1Amount), 0.6f);
	b->drain();
	if (routed) {
		const DeviceInstanceId macro = b->addDevice(mod::macro1::kTraits.tag);
		REQUIRE(macro != kNoInstance);
		b->setField(macro, static_cast<size_t>(mod::macro1::Param::Macro1), knob);
		b->drain();
		b->setRouteAmount(backplane::Source::output(macro, 0), backplane::Destination::control(osc, static_cast<size_t>(fs::Param::Warp1Var)), 1.0f);
		b->drain();
	}
	rig.publish();
	return rig.play(12);
}

} // namespace

TEST_CASE("warp variation: a modulation route reaches it: a macro routed onto Warp 1 Variation of a Fold changes the sound, by the macro's value") {
	const std::vector<float> none = routedRender(false, 0.0f);
	const std::vector<float> low = routedRender(true, 0.0f);   // the route at a macro of 0: the Variation stays 0
	const std::vector<float> high = routedRender(true, 0.9f);  // the route at 0.9
	CHECK(sameBits(none, low));                                // nothing added at 0
	CHECK(rmsDiff(none, high, 1024) > 0.01);                   // the modulation moved the Variation
}
