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

// REMOVE FUNDAMENTAL, THE PLAYED-SAMPLE ESTIMATOR: through the kernel, with a warp that acts, the component at the note's pitch of what the slot plays is taken out (estimated from the played samples, a cycle or more
// behind), for every warp, at a low, a middle and a high pitch, and the overtones are as they were. Every figure is measured here by projecting the render on the harmonics (an independent restatement).

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "dsp/basic_shapes.h"
#include "dsp/fm_phase_warps.h"
#include "dsp/fm_voice.h"
#include "dsp/wavetable.h"
#include "dsp/wavetable_first_harmonic.h"
#include "dsp/wavetable_builtin.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <vector>

using namespace feathers;

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kRate = 48000.0;
constexpr int kTotal = 9600;
constexpr int kSkip = 2400; // a 7200-sample window: whole cycles at 240 Hz (36), 960 Hz (144) and 6 kHz (900)

struct Patch {
	const TableSet* set = nullptr;
	bool remove = false;
	float pos = 0.3f;
	double hz = 240.0;
	fmwarp::PhaseWarp w0 = fmwarp::PhaseWarp::None;
	float a0 = 0.0f;
	fmwarp::PhaseWarp w1 = fmwarp::PhaseWarp::None;
	float a1 = 0.0f;
	int parts = 1;
	float detuneCents = 0.0f;
	bool fm = false; // a modulator routed in as PM
	float fmIndex = 0.3f;
};

fmx::Controls controlsOf(const Patch& p, bool remove, float pos) {
	fmx::Controls c;
	for (fmx::SlotControls& s : c.slot) {
		s.kind = fmx::Kind::Off;
		s.level = 0.0f;
	}
	fmx::SlotControls& a = c.slot[0];
	a.kind = fmx::Kind::Table;
	a.table = p.set;
	a.tableSerial = p.set->buildSerial();
	a.position = pos;
	a.level = 1.0f;
	a.removeFundamental = remove;
	a.warp[0] = { p.w0, p.a0, 0.0f };
	a.warp[1] = { p.w1, p.a1, 0.0f };
	a.parts = p.parts;
	a.detuneCents = p.detuneCents;
	if (p.fm) {
		fmx::SlotControls& b = c.slot[1];
		b.kind = fmx::Kind::Basic;
		b.shapes = { 1.0f, 0.0f, 0.0f, 0.0f };
		b.coarseSemitones = 7.0f; // not a whole ratio: the sidebands are not on the harmonics
		b.level = 0.0f;
		c.route[0].fm = p.fmIndex;
	}
	c.master = 1.0f;
	return c;
}

/// THE RENDER, in calls of `call` host samples (a multiple of 4), the switch turned on at host sample `switchAt` (-1: as `remove` says all along), Position moved to `posTo` linearly over the run (< 0: still).
std::vector<float> render(const Patch& p, bool remove, int call = 32, int switchAt = -1, float posTo = -1.0f, int total = kTotal) {
	fmx::Voice v;
	v.setSampleRate(kRate);
	v.reset();
	v.setControls(controlsOf(p, switchAt >= 0 ? false : remove, p.pos));
	v.noteOn(p.hz, 7);
	std::vector<float> out(static_cast<size_t>(total));
	bool switched = false;
	for (int at = 0; at < total; at += call) {
		if (switchAt >= 0 && !switched && at >= switchAt) {
			v.setControls(controlsOf(p, true, p.pos));
			switched = true;
		}
		if (posTo >= 0.0f) {
			v.setControls(controlsOf(p, remove, p.pos + (posTo - p.pos) * static_cast<float>(at) / static_cast<float>(total)));
		}
		v.renderMono(out.data() + at, std::min(call, total - at));
	}
	return out;
}

double amplitudeAt(const std::vector<float>& x, double hz) {
	double c = 0.0, s = 0.0;
	for (int i = kSkip; i < static_cast<int>(x.size()); ++i) {
		const double t = static_cast<double>(i) / kRate;
		c += static_cast<double>(x[static_cast<size_t>(i)]) * std::cos(2.0 * kPi * hz * t);
		s += static_cast<double>(x[static_cast<size_t>(i)]) * std::sin(2.0 * kPi * hz * t);
	}
	return 2.0 * std::hypot(c, s) / static_cast<double>(static_cast<int>(x.size()) - kSkip);
}

double dbOf(double r) { return 20.0 * std::log10(std::max(r, 1.0e-12)); }

struct WarpDef {
	const char* name;
	fmwarp::PhaseWarp type;
};
const std::array<WarpDef, 12> kWarps { { { "Bend", fmwarp::PhaseWarp::Bend }, { "Asym", fmwarp::PhaseWarp::Asym }, { "PulseWidth", fmwarp::PhaseWarp::PulseWidth }, { "SyncWindow", fmwarp::PhaseWarp::SyncWindow },
                                         { "Mirror", fmwarp::PhaseWarp::Mirror }, { "Filter", fmwarp::PhaseWarp::Filter }, { "Clip", fmwarp::PhaseWarp::Clip }, { "Fold", fmwarp::PhaseWarp::Fold },
                                         { "Quantize", fmwarp::PhaseWarp::Quantize }, { "PhaseDist", fmwarp::PhaseWarp::PhaseDist }, { "Sync", fmwarp::PhaseWarp::Sync }, { "Flip", fmwarp::PhaseWarp::Flip } } };

struct Table {
	std::string name;
	const TableSet* set;
	float pos;
};

} // namespace

TEST_CASE("played fundamental: with a warp that acts, harmonic 1 of the render is taken out, for every warp, two amounts and three pitches; the overtones are as they were") {
	wavetable::ensureBuiltins();
	warmShapeTables();
	std::vector<float> sine(TableSet::kSourceLength);
	for (int i = 0; i < TableSet::kSourceLength; ++i) {
		sine[static_cast<size_t>(i)] = static_cast<float>(0.8 * std::sin(2.0 * kPi * i / TableSet::kSourceLength));
	}
	const std::shared_ptr<const TableSet> sineSet = TableSet::build(sine.data(), 1);
	const std::vector<Table> tables { { "sine", sineSet.get(), 0.0f }, { "Shapes saw", wavetable::builtinSet(0), 21.0f / 63.0f }, { "Clip bright", wavetable::builtinSet(12), 40.0f / 63.0f } };
	for (const double hz : { 280.0, 700.0, 2800.0, 6200.0 }) {
		std::string line;
		double worstAll = -300.0, worstOvertone = 0.0;
		for (const WarpDef& w : kWarps) {
			double worst = -300.0;
			for (const float amount : { 0.3f, 0.7f }) {
				for (const Table& t : tables) {
					Patch p;
					p.set = t.set;
					p.pos = t.pos;
					p.hz = hz;
					p.w0 = w.type;
					p.a0 = amount;
					const std::vector<float> off = render(p, false);
					const std::vector<float> on = render(p, true);
					const double offOne = amplitudeAt(off, hz);
					if (offOne < 0.02) {
						continue; // a warp that leaves no fundamental has nothing to remove
					}
					worst = std::max(worst, dbOf(amplitudeAt(on, hz) / offOne));
					for (int h = 2; h <= 5 && hz * h < 22000.0; ++h) {
						worstOvertone = std::max(worstOvertone, std::abs(amplitudeAt(on, hz * h) - amplitudeAt(off, hz * h)));
					}
				}
			}
			worstAll = std::max(worstAll, worst);
			line += " " + std::string(w.name) + " " + std::to_string(static_cast<int>(std::lround(worst)));
		}
		MESSAGE("PLAYED " << hz << " Hz: worst harmonic 1 re the un-removed level (dB):" << line << "; worst overtone change " << worstOvertone);
		// THE BOUNDS, measured with about 10 dB of margin: the cycle is longer than 256 inner samples at the low pitches (one cycle of lag) and the sampling jitter grows as it shortens (up to eight cycles).
		const double bound = hz < 300.0 ? -85.0 : hz < 1000.0 ? -85.0 : hz < 3000.0 ? -60.0 : -65.0;
		CAPTURE(hz);
		CHECK(worstAll < bound);
		CHECK(worstOvertone < 1.0e-4);
	}
}

TEST_CASE("played fundamental: the render is the same bits whatever the call lengths, for a warp, an edge warp and a stack") {
	wavetable::ensureBuiltins();
	warmShapeTables();
	const TableSet* shapes = wavetable::builtinSet(0);
	for (const fmwarp::PhaseWarp w : { fmwarp::PhaseWarp::Fold, fmwarp::PhaseWarp::Sync, fmwarp::PhaseWarp::Flip }) {
		for (const int parts : { 1, 3 }) {
			Patch p;
			p.set = shapes;
			p.pos = 0.33f;
			p.hz = 280.0;
			p.w0 = w;
			p.a0 = 0.4f;
			p.parts = parts;
			p.detuneCents = 20.0f;
			const std::vector<float> whole = render(p, true, 32);
			for (const int call : { 4, 12, 20 }) {
				CAPTURE(static_cast<int>(w));
				CAPTURE(parts);
				CAPTURE(call);
				CHECK(render(p, true, call) == whole);
			}
			CHECK(whole != render(p, false, 32)); // non-vacuous: the switch changes the render
		}
	}
}

namespace {

/// The power in a band of frequencies (steps of 0.25 Hz) over a long render: what a stack's fan of lines carries.
double bandPower(const std::vector<float>& x, double lo, double hi) {
	double pw = 0.0;
	for (double f = lo; f <= hi; f += 0.25) {
		const double a = amplitudeAt(x, f);
		pw += a * a;
	}
	return pw;
}

std::vector<float> renderLong(const Patch& p, bool remove, int total) { return render(p, remove, 32, -1, -1.0f, total); }

} // namespace

TEST_CASE("played fundamental: a stack of three parts, 20 cents wide, has each part's own fundamental taken out (each part plays its own pass)") {
	wavetable::ensureBuiltins();
	warmShapeTables();
	Patch p;
	p.set = wavetable::builtinSet(0);
	p.pos = 21.0f / 63.0f;
	p.hz = 280.0;
	p.w0 = fmwarp::PhaseWarp::Fold;
	p.a0 = 0.4f;
	p.parts = 3;
	p.detuneCents = 20.0f;
	const int total = 4 * 48000 / 2; // two seconds: a line's width is under a hertz
	const std::vector<float> off = renderLong(p, false, total), on = renderLong(p, true, total);
	double worst = -300.0;
	for (const int k : { -1, 0, 1 }) {
		const double f = p.hz * std::pow(2.0, k * 10.0 / 1200.0); // the fan: the lowest part 10 cents below, the highest 10 above
		const double ratio = dbOf(amplitudeAt(on, f) / amplitudeAt(off, f));
		MESSAGE("stack part at " << f << " Hz: fundamental " << amplitudeAt(off, f) << " -> " << amplitudeAt(on, f) << " (" << ratio << " dB)");
		worst = std::max(worst, ratio);
	}
	CHECK(worst < -45.0);
	// THE WHOLE FAN'S BAND: the lines and the leakage between them.
	const double band = dbOf(std::sqrt(bandPower(on, p.hz * 0.994, p.hz * 1.006) / bandPower(off, p.hz * 0.994, p.hz * 1.006)));
	MESSAGE("stack: power in the fundamental's band " << band << " dB");
	CHECK(band < -45.0);
}

TEST_CASE("played fundamental: per ear: under Width with a modulator routed in, each ear's own fundamental comes out") {
	wavetable::ensureBuiltins();
	warmShapeTables();
	Patch p;
	p.set = wavetable::builtinSet(0);
	p.pos = 21.0f / 63.0f;
	p.hz = 280.0;
	p.w0 = fmwarp::PhaseWarp::Bend;
	p.a0 = 0.6f;
	p.fm = true;
	p.fmIndex = 0.4f;
	const auto stereo = [&](bool remove) {
		fmx::Controls c = controlsOf(p, remove, p.pos);
		c.width = 0.8f;
		fmx::Voice v;
		v.setSampleRate(kRate);
		v.reset();
		v.setControls(c);
		v.noteOn(p.hz, 7);
		std::vector<float> l(static_cast<size_t>(kTotal)), r(static_cast<size_t>(kTotal));
		for (int at = 0; at < kTotal; at += 32) {
			v.renderStereo(l.data() + at, r.data() + at, 32);
		}
		return std::make_pair(l, r);
	};
	const auto off = stereo(false), on = stereo(true);
	CHECK(off.first != off.second); // the ears differ: Width and the routed modulator
	const double left = dbOf(amplitudeAt(on.first, p.hz) / amplitudeAt(off.first, p.hz));
	const double right = dbOf(amplitudeAt(on.second, p.hz) / amplitudeAt(off.second, p.hz));
	MESSAGE("per ear: the note's pitch in what is played, left " << left << " dB, right " << right << " dB re un-removed");
	CHECK(left < -20.0); // the played fundamental under a modulator that is not on the harmonics is not a steady line: what the cycles' average takes off
	CHECK(right < -30.0);
}

TEST_CASE("played fundamental: under routed PM the definition is literal: the component exactly at the note's pitch goes, and the sidebands stay") {
	wavetable::ensureBuiltins();
	warmShapeTables();
	Patch p;
	p.set = wavetable::builtinSet(0);
	p.pos = 21.0f / 63.0f;
	p.hz = 280.0;
	p.w0 = fmwarp::PhaseWarp::Bend;
	p.a0 = 0.5f;
	p.fm = true;
	p.fmIndex = 0.5f;
	const std::vector<float> off = render(p, false), on = render(p, true);
	const double line = dbOf(amplitudeAt(on, p.hz) / amplitudeAt(off, p.hz));
	// the sidebands: the modulator sits at 7 semitones above the note; its lines beside the note's own
	const double fm = p.hz * std::pow(2.0, 7.0 / 12.0);
	double sideChange = 0.0;
	for (const double f : { p.hz + fm, p.hz + 2.0 * fm, std::abs(p.hz - fm), 2.0 * p.hz + fm }) {
		sideChange = std::max(sideChange, std::abs(amplitudeAt(on, f) - amplitudeAt(off, f)));
	}
	MESSAGE("PM: the line at the note's pitch " << line << " dB re un-removed; the largest change at four sidebands " << sideChange << " (the un-removed line is " << amplitudeAt(off, p.hz) << ")");
	CHECK(amplitudeAt(off, p.hz) > 0.05); // there is a fundamental line to remove
	CHECK(line < -28.0);       // the line at the note's pitch (the part of it that is steady)
	CHECK(sideChange < 3.0e-3); // the sidebands beside it are left as they were (a thirtieth of a percent of the line, here)
}

TEST_CASE("played fundamental: Position moving under a fixed warp, and the switch turned on mid-note") {
	wavetable::ensureBuiltins();
	warmShapeTables();
	Patch p;
	p.set = wavetable::builtinSet(0);
	p.pos = 0.2f;
	p.hz = 280.0;
	p.w0 = fmwarp::PhaseWarp::Fold;
	p.a0 = 0.3f;
	const std::vector<float> off = render(p, false, 32, -1, 0.8f), on = render(p, true, 32, -1, 0.8f);
	const double moving = dbOf(amplitudeAt(on, p.hz) / amplitudeAt(off, p.hz));
	MESSAGE("Position 0.2 to 0.8 over 0.2 s under Fold 0.3: the note's pitch " << moving << " dB re un-removed");
	CHECK(moving < -30.0);
	// THE SWITCH TURNED ON AT HOST SAMPLE 4800: the seed carries the first cycles, then the played estimate; against the same patch with it on all along.
	const std::vector<float> steady = render(p, true), toggled = render(p, true, 32, 4800);
	const std::vector<float> unremoved = render(p, false);
	double first = 0.0, later = 0.0, level = 0.0;
	const int cycle = static_cast<int>(kRate / p.hz);
	for (int i = 4800; i < kTotal; ++i) {
		const double d = std::abs(toggled[static_cast<size_t>(i)] - steady[static_cast<size_t>(i)]);
		(i < 4800 + 3 * cycle ? first : later) = std::max(i < 4800 + 3 * cycle ? first : later, d);
		level = std::max(level, static_cast<double>(std::abs(unremoved[static_cast<size_t>(i)])));
	}
	MESSAGE("switch on mid-note: the largest difference from the steady removal in the first three cycles " << first << ", afterwards " << later << " (the signal's peak " << level << ")");
	CHECK(first < 0.25 * level);
	CHECK(later < 1.0e-3 * level);
}

TEST_CASE("played fundamental: a warp Amount moving (an LFO of 5 Hz, a quarter of the knob either way): the fundamental is followed a few cycles late, and what that leaves is pinned") {
	wavetable::ensureBuiltins();
	warmShapeTables();
	const TableSet* shapes = wavetable::builtinSet(0);
	const int total = 48000;
	std::vector<std::string> lines;
	std::array<double, 3> worstAt { -300.0, -300.0, -300.0 };
	for (const WarpDef& w : kWarps) {
		std::string line = std::string(w.name) + ":";
		size_t hi = 0;
		for (const double hz : { 110.0, 280.0, 1000.0 }) {
			const auto run = [&](bool remove) {
				Patch p;
				p.set = shapes;
				p.pos = 21.0f / 63.0f;
				p.hz = hz;
				p.w0 = w.type;
				fmx::Voice v;
				v.setSampleRate(kRate);
				v.reset();
				p.a0 = 0.5f;
				v.setControls(controlsOf(p, remove, p.pos));
				v.noteOn(hz, 7);
				std::vector<float> out(static_cast<size_t>(total));
				for (int at = 0; at < total; at += 32) {
					p.a0 = 0.5f + 0.25f * static_cast<float>(std::sin(2.0 * kPi * 5.0 * at / kRate));
					v.setControls(controlsOf(p, remove, p.pos));
					v.renderMono(out.data() + at, 32);
				}
				return out;
			};
			const std::vector<float> off = run(false), on = run(true);
			const double ratio = dbOf(std::sqrt(bandPower(on, hz - 12.0, hz + 12.0) / bandPower(off, hz - 12.0, hz + 12.0)));
			line += " " + std::to_string(static_cast<int>(std::lround(ratio)));
			worstAt[hi] = std::max(worstAt[hi], ratio);
			++hi;
		}
		lines.push_back(line);
	}
	// THE LEAK, PINNED (measured: -11, -15 and -19 dB at the worst warp, Flip, with 6 dB of margin): a regression in how the estimate follows a moving amount shows here.
	CHECK(worstAt[0] < -5.0);
	CHECK(worstAt[1] < -9.0);
	CHECK(worstAt[2] < -13.0);
	for (const std::string& l : lines) {
		MESSAGE("LEAK Amount LFO 5 Hz +-0.25 around 0.5, Shapes saw, band power on/off at 110 / 280 / 1000 Hz (dB): " << l);
	}
}

TEST_CASE("played fundamental: the picture function gives the warped cycle's first harmonic, the size of the fundamental the voice plays and removes") {
	wavetable::ensureBuiltins();
	warmShapeTables();
	wavetable::FirstHarmonicScratch scratch;
	const TableSet* shapes = wavetable::builtinSet(0);
	const TableSet* clip = wavetable::builtinSet(12);
	double worst = 0.0;
	for (const TableSet* set : { shapes, clip }) {
		const float pos = 0.4f;
		for (const WarpDef& w : kWarps) {
			for (const float amount : { 0.3f, 0.6f }) {
				// the voice's render at 280 Hz without the switch: the amplitude of the component at the note's pitch is what the function must find (the 4x decimation passes 280 Hz untouched)
				Patch p;
				p.set = set;
				p.pos = pos;
				p.hz = 280.0;
				p.w0 = w.type;
				p.a0 = amount;
				const double played = amplitudeAt(render(p, false), 280.0);
				const wavetable::FirstHarmonic h = wavetable::firstHarmonicOfCycle(*set, pos, 0, { wavetable::CycleWarp { w.type, amount, 0.0f }, wavetable::CycleWarp {} }, false, scratch);
				const double got = std::hypot(static_cast<double>(h.a), static_cast<double>(h.b));
				if (played < 0.05) {
					continue; // a warp that leaves almost no fundamental: nothing to compare
				}
				CAPTURE(std::string(w.name));
				CAPTURE(amount);
				worst = std::max(worst, std::abs(got - played) / played);
				CHECK(std::abs(got - played) < 0.03 * played);
			}
		}
	}
	MESSAGE("picture function: the worst relative difference from the fundamental the voice plays " << worst);
	// THE FRAME GAINS: with the levelling on the pair is the gain's multiple
	const wavetable::FirstHarmonic raw = wavetable::firstHarmonicOfCycle(*shapes, 0.0f, 0, {}, false, scratch), lev = wavetable::firstHarmonicOfCycle(*shapes, 0.0f, 0, {}, true, scratch);
	CHECK(lev.a == doctest::Approx(raw.a * shapes->frameGain(0)).epsilon(1e-5));
	CHECK(lev.b == doctest::Approx(raw.b * shapes->frameGain(0)).epsilon(1e-5));
}
