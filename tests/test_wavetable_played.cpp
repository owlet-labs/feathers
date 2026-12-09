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
		const double bound = hz < 300.0 ? -85.0 : hz < 1000.0 ? -65.0 : hz < 3000.0 ? -55.0 : -65.0;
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
