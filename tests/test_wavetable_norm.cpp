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

// FRAME NORMALIZE and the raw tables' peak: with the switch on the voice multiplies each table read by the frame's levelling gain (crossfaded with Position as the frames are); with it off the table is as generated. Every
// figure is restated here from the raw frames (the rule written out again, not read from the builder's stored gains) and the kernel's output is measured against it.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "dsp/basic_shapes.h"
#include "dsp/fm_voice.h"
#include "dsp/wavetable.h"
#include "dsp/wavetable_builtin.h"
#include "oscillator_wavetable.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

using namespace feathers;

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kRate = 48000.0;

double dbOf(double r) { return 20.0 * std::log10(std::max(r, 1.0e-12)); }

struct FrameLevel {
	double peak = 0.0;
	double rms = 0.0;
};

/// A frame's peak and RMS as PLAYED: its mip 0 row.
FrameLevel levelOf(const TableSet& set, int frame, int mip = 0) {
	FrameLevel l;
	const float* row = set.row(frame, mip);
	const int len = TableSet::mipLength(mip);
	double e = 0.0;
	for (int i = 0; i < len; ++i) {
		l.peak = std::max(l.peak, static_cast<double>(std::fabs(row[i])));
		e += static_cast<double>(row[i]) * static_cast<double>(row[i]);
	}
	l.rms = std::sqrt(e / len);
	return l;
}

/// THE RULE, RESTATED from the raw rows: gain = min(target / rms, ceiling / peak), the target the `percentile` over frames of (rms x ceiling / peak) (the ceiling 0.9 for an imported table, the built-ins' full scale for a built-in one); a frame under -40 dB of the loudest holds its nearest louder neighbour's gain
/// and is never boosted.
std::vector<double> restatedGains(const TableSet& set, double percentile = kFrameNormPercentile, double* targetOut = nullptr, double ceiling = 0.9) {
	const int n = set.frames();
	std::vector<FrameLevel> lv(static_cast<size_t>(n));
	double loudest = 0.0;
	for (int f = 0; f < n; ++f) {
		lv[static_cast<size_t>(f)] = levelOf(set, f);
		loudest = std::max(loudest, lv[static_cast<size_t>(f)].rms);
	}
	const auto quiet = [&](int f) { return lv[static_cast<size_t>(f)].rms < loudest * 0.01 || lv[static_cast<size_t>(f)].peak <= 0.0; };
	std::vector<double> typical;
	for (int f = 0; f < n; ++f) {
		if (!quiet(f)) {
			typical.push_back(lv[static_cast<size_t>(f)].rms * ceiling / lv[static_cast<size_t>(f)].peak);
		}
	}
	std::vector<double> gain(static_cast<size_t>(n), 1.0);
	if (typical.empty()) {
		return gain;
	}
	std::sort(typical.begin(), typical.end());
	const double rank = percentile * static_cast<double>(typical.size() - 1);
	const size_t lowRank = static_cast<size_t>(rank);
	const double target = typical[lowRank] + (typical[std::min(lowRank + 1, typical.size() - 1)] - typical[lowRank]) * (rank - static_cast<double>(lowRank));
	if (targetOut != nullptr) {
		*targetOut = target;
	}
	for (int f = 0; f < n; ++f) {
		if (!quiet(f)) {
			gain[static_cast<size_t>(f)] = std::min(target / lv[static_cast<size_t>(f)].rms, ceiling / lv[static_cast<size_t>(f)].peak);
		}
	}
	for (int f = 0; f < n; ++f) {
		if (quiet(f)) {
			for (int d = 1; d < n; ++d) {
				const int lo = f - d, hi = f + d;
				if ((lo >= 0 && !quiet(lo)) || (hi < n && !quiet(hi))) {
					gain[static_cast<size_t>(f)] = std::min(1.0, gain[static_cast<size_t>((lo >= 0 && !quiet(lo)) ? lo : hi)]);
					break;
				}
			}
		}
	}
	return gain;
}

std::vector<float> render(const TableSet* set, bool normalize, float position, double hz, float posTo = -1.0f, int total = 9600, bool removeFund = false) {
	const auto controls = [&](float pos) {
		fmx::Controls c;
		for (fmx::SlotControls& s : c.slot) {
			s.kind = fmx::Kind::Off;
			s.level = 0.0f;
		}
		fmx::SlotControls& a = c.slot[0];
		a.kind = fmx::Kind::Table;
		a.table = set;
		a.tableSerial = set->buildSerial();
		a.position = pos;
		a.level = 1.0f;
		a.frameNormalize = normalize;
		a.removeFundamental = removeFund;
		c.master = 1.0f;
		return c;
	};
	fmx::Voice v;
	v.setSampleRate(kRate);
	v.reset();
	v.setControls(controls(position));
	v.noteOn(hz, 7);
	std::vector<float> out(static_cast<size_t>(total));
	for (int at = 0; at < total; at += fmx::kMaxHost) {
		if (posTo >= 0.0f) {
			v.setControls(controls(position + (posTo - position) * static_cast<float>(at) / static_cast<float>(total)));
		}
		v.renderMono(out.data() + at, fmx::kMaxHost);
	}
	return out;
}

double rmsOf(const std::vector<float>& x, int from = 2400) {
	double e = 0.0;
	for (size_t i = static_cast<size_t>(from); i < x.size(); ++i) {
		e += static_cast<double>(x[i]) * static_cast<double>(x[i]);
	}
	return std::sqrt(e / static_cast<double>(x.size() - static_cast<size_t>(from)));
}

} // namespace

TEST_CASE("frame normalize: every raw built-in table peaks at full scale as played, on every frame, and the rule's result is what the builder stored") {
	wavetable::ensureBuiltins();
	double worstLower = 0.0, worstLowerRaw = 0.0;
	int worstTable = -1, worstMip = -1;
	for (int t = 0; t < wavetable::kBuiltinCount; ++t) {
		const TableSet* set = wavetable::builtinSet(t);
		REQUIRE(set != nullptr);
		const double full = 1.0; // full scale, restated: not read from the constant that sets it
		const std::vector<double> want = restatedGains(*set, kFrameNormPercentile, nullptr, full);
		double rawPeak = 0.0, pkOn = 0.0, rmsMin = 1e9, rmsMax = 0.0, jump = 0.0, rawMin = 1e9, rawMax = 0.0;
		int capped = 0;
		std::vector<double> lev(64);
		for (int f = 0; f < 64; ++f) {
			const FrameLevel l = levelOf(*set, f);
			rawPeak = std::max(rawPeak, l.peak);
			const double g = static_cast<double>(set->frameGain(f));
			CAPTURE(t);
			CAPTURE(f);
			CHECK(g == doctest::Approx(want[static_cast<size_t>(f)]).epsilon(1e-5)); // the builder's gain is the rule's
			pkOn = std::max(pkOn, l.peak * g);
			lev[static_cast<size_t>(f)] = l.rms * g;
			rmsMin = std::min(rmsMin, l.rms * g);
			rmsMax = std::max(rmsMax, l.rms * g);
			rawMin = std::min(rawMin, l.rms);
			rawMax = std::max(rawMax, l.rms);
			capped += l.peak * g > full - 1e-6 ? 1 : 0;
			for (int m = 1; m < TableSet::kMips; ++m) {
				const double pk = levelOf(*set, f, m).peak;
				worstLowerRaw = std::max(worstLowerRaw, pk);
				if (pk * g > worstLower) {
					worstLower = pk * g;
					worstTable = t;
					worstMip = m;
				}
			}
		}
		for (int f = 0; f + 1 < 64; ++f) {
			jump = std::max(jump, std::abs(dbOf(lev[static_cast<size_t>(f + 1)] / std::max(lev[static_cast<size_t>(f)], 1e-9))));
		}
		CAPTURE(t);
		CHECK(rawPeak <= full + 1.0e-6);         // the raw table: no sample above full scale as played
		CHECK(rawPeak >= full - 1.0e-6);         // and the loudest sits at it
		CHECK(pkOn <= full + 1.0e-6);            // levelled: no frame above the ceiling
		MESSAGE("TABLE " << t << " " << std::string(wavetable::kBuiltinNames[t]) << ": raw rms spread " << dbOf(rawMax / rawMin) << " dB; levelled spread " << dbOf(rmsMax / rmsMin) << " dB, rms " << dbOf(rmsMin) << ".." << dbOf(rmsMax)
		                 << " dBFS, max adjacent jump " << jump << " dB, frames at the peak ceiling " << capped);
	}
	MESSAGE("worst peak at a lower mip: " << worstLowerRaw << " as generated, " << worstLower << " after the frame gain (table " << worstTable << ", mip " << worstMip << ")");
	// MEASURED: a mip with fewer harmonics rings at an edge (Gibbs), so a lower mip of a sharp table peaks above its mip 0 whether or not the frame is levelled; the gain is measured on the mip 0 row, which is the one
	// a low note plays and the one the ceiling is stated for. Pinned at what was measured, so a growth is seen.
	// (At full scale: 1.40 raw, Clip at mip 9; 1.25 levelled. Nothing in the voice clamps a table slot, so the float chain carries it.)
	CHECK(worstLowerRaw < 1.41);
	CHECK(worstLower < 1.30);
}

TEST_CASE("frame normalize: through the kernel, on is the gain times off at a frame's own position, and off is the table as generated, bit for bit") {
	wavetable::ensureBuiltins();
	warmShapeTables();
	double worst = 0.0;
	for (int t = 0; t < wavetable::kBuiltinCount; ++t) {
		const TableSet* set = wavetable::builtinSet(t);
		for (const int f : { 0, 17, 32, 47, 63 }) {
			CAPTURE(t);
			CAPTURE(f);
			const float pos = static_cast<float>(f) / 63.0f;
			const std::vector<float> off = render(set, false, pos, 480.0);
			const std::vector<float> on = render(set, true, pos, 480.0);
			const double g = static_cast<double>(set->frameGain(f));
			double d = 0.0;
			for (size_t i = 2400; i < off.size(); ++i) {
				d = std::max(d, static_cast<double>(std::abs(on[i] - static_cast<float>(g) * off[i])));
			}
			worst = std::max(worst, d);
			CHECK(d < 2.0e-6);
			CHECK(rmsOf(off) > 0.0);
		}
		// OFF IS ITS OWN PATH: the same patch with the switch left as a default control reads the same bits.
		fmx::Controls c;
		for (fmx::SlotControls& s : c.slot) {
			s.kind = fmx::Kind::Off;
			s.level = 0.0f;
		}
		c.slot[0].kind = fmx::Kind::Table;
		c.slot[0].table = set;
		c.slot[0].tableSerial = set->buildSerial();
		c.slot[0].position = 0.4f;
		c.slot[0].level = 1.0f;
		fmx::Voice v;
		v.setSampleRate(kRate);
		v.reset();
		v.setControls(c);
		v.noteOn(480.0, 7);
		std::vector<float> plain(9600);
		for (int at = 0; at < 9600; at += fmx::kMaxHost) {
			v.renderMono(plain.data() + at, fmx::kMaxHost);
		}
		CHECK(plain == render(set, false, 0.4f, 480.0));
	}
	MESSAGE("worst sample difference between on and gain x off: " << worst);
}

TEST_CASE("frame normalize: with Position moving, the crossfaded gain is the crossfade of frames scaled by their gains, which is a table built from the scaled frames") {
	warmShapeTables();
	constexpr int N = TableSet::kSourceLength;
	constexpr int frames = 5;
	std::vector<float> src(static_cast<size_t>(frames) * N);
	for (int f = 0; f < frames; ++f) {
		for (int i = 0; i < N; ++i) {
			double v = 0.0;
			for (int k = 1; k <= 10; ++k) {
				v += std::sin(2.0 * kPi * k * i / N + 0.5 * k * f) / (k + 0.5 * f);
			}
			src[static_cast<size_t>(f) * N + static_cast<size_t>(i)] = static_cast<float>(v * (f % 2 == 0 ? 0.03 : 0.15)); // quiet and loud frames alternate (a peak well under 1, so the build scales nothing)
		}
	}
	const std::shared_ptr<const TableSet> raw = TableSet::build(src.data(), frames);
	REQUIRE(raw != nullptr);
	const std::vector<double> gain = restatedGains(*raw);
	REQUIRE(std::abs(gain[0] - gain[1]) > 0.5); // non-vacuous: the gains differ a lot between neighbours
	std::vector<float> scaled = src;
	for (int f = 0; f < frames; ++f) {
		for (int i = 0; i < N; ++i) {
			scaled[static_cast<size_t>(f) * N + static_cast<size_t>(i)] *= static_cast<float>(gain[static_cast<size_t>(f)]);
		}
	}
	const std::shared_ptr<const TableSet> pre = TableSet::build(scaled.data(), frames);
	REQUIRE(pre != nullptr);
	CHECK(pre->scale() == 1.0f); // the scaled frames needed no scale-down: their peaks are at most 0.9
	double worst = 0.0;
	for (const double hz : { 480.0, 5000.0 }) {
		const std::vector<float> on = render(raw.get(), true, 0.05f, hz, 0.95f);
		const std::vector<float> want = render(pre.get(), false, 0.05f, hz, 0.95f);
		const std::vector<float> off = render(raw.get(), false, 0.05f, hz, 0.95f);
		double d = 0.0, dOff = 0.0;
		for (size_t i = 2400; i < on.size(); ++i) {
			d = std::max(d, static_cast<double>(std::abs(on[i] - want[i])));
			dOff = std::max(dOff, static_cast<double>(std::abs(off[i] - want[i])));
		}
		worst = std::max(worst, d);
		CAPTURE(hz);
		CHECK(d < 5.0e-6);
		CHECK(dOff > 1000.0 * d); // non-vacuous
	}
	MESSAGE("worst sample difference from the table built from scaled frames: " << worst);
}

TEST_CASE("frame normalize: an imported-like table with a quiet and a loud frame is evened by the switch and left alone without it, and a nearly silent frame is not boosted") {
	warmShapeTables();
	constexpr int N = TableSet::kSourceLength;
	std::vector<float> src(3 * static_cast<size_t>(N));
	const double amp[3] = { 0.04, 0.5, 0.0003 }; // quiet, loud, and 64 dB under the loud one
	for (int f = 0; f < 3; ++f) {
		for (int i = 0; i < N; ++i) {
			double v = 0.0;
			for (int k = 1; k <= 8; ++k) {
				v += std::sin(2.0 * kPi * k * i / N) / k;
			}
			src[static_cast<size_t>(f) * N + static_cast<size_t>(i)] = static_cast<float>(v * amp[f]);
		}
	}
	const std::shared_ptr<const TableSet> set = TableSet::build(src.data(), 3);
	REQUIRE(set != nullptr);
	const auto level = [&](bool on, float pos) { return rmsOf(render(set.get(), on, pos, 480.0)); };
	const double offQuiet = level(false, 0.0f), offLoud = level(false, 0.5f), offSilent = level(false, 1.0f);
	const double onQuiet = level(true, 0.0f), onLoud = level(true, 0.5f), onSilent = level(true, 1.0f);
	MESSAGE("rms off: quiet " << offQuiet << " loud " << offLoud << " near-silent " << offSilent << "; on: " << onQuiet << " " << onLoud << " " << onSilent);
	CHECK(offLoud / offQuiet > 10.0); // left alone: 12.5 times apart
	CHECK(onLoud / onQuiet == doctest::Approx(1.0).epsilon(0.02)); // evened
	CHECK(onSilent == doctest::Approx(offSilent).epsilon(1e-4));   // the nearly silent frame is not boosted (its gain is held at one)
	CHECK(set->frameGain(2) <= 1.0f);
	CHECK(set->frameGain(0) > 5.0f); // the quiet frame was boosted
}

TEST_CASE("frame normalize: the device has it on by default, and the slot it makes says so") {
	namespace wt = feathers::tests::wtd; // the Oscillator at kind Wavetable
	CHECK(wt::Settings {}.frameNorm);
	CHECK(wt::kParamDescs[static_cast<size_t>(wt::Param::FrameNorm)].def == 1.0);
	CHECK(wt::stateOf(wt::Row {}, 0).frameNorm); // a row that does not carry it reads as on
	wavetable::ensureBuiltins();
	CHECK(wt::slotControlsOf(wt::Settings {}, nullptr).frameNormalize);
	wt::Settings off;
	off.frameNorm = false;
	CHECK_FALSE(wt::slotControlsOf(off, nullptr).frameNormalize);
	CHECK(wt::stateOf(wt::rowOf(off), wt::Row {}.size()).frameNorm == false);
}

TEST_CASE("frame normalize with remove fundamental: the fundamental comes out first and the gain is the one measured from the whole frame") {
	warmShapeTables();
	constexpr int N = TableSet::kSourceLength;
	constexpr int frames = 4;
	std::vector<float> src(static_cast<size_t>(frames) * N);
	for (int f = 0; f < frames; ++f) {
		for (int i = 0; i < N; ++i) {
			double v = 0.0;
			for (int k = 1; k <= 10; ++k) {
				v += std::sin(2.0 * kPi * k * i / N + 0.4 * k * f) / (k + 0.3 * f);
			}
			src[static_cast<size_t>(f) * N + static_cast<size_t>(i)] = static_cast<float>(v * (f % 2 == 0 ? 0.03 : 0.12));
		}
	}
	const std::shared_ptr<const TableSet> raw = TableSet::build(src.data(), frames);
	REQUIRE(raw != nullptr);
	const std::vector<double> gain = restatedGains(*raw); // measured from the FULL frames
	std::vector<float> zeroedAndScaled = src;
	for (int f = 0; f < frames; ++f) {
		float* x = zeroedAndScaled.data() + static_cast<size_t>(f) * N;
		double a = 0.0, b = 0.0;
		for (int i = 0; i < N; ++i) {
			a += static_cast<double>(x[i]) * std::cos(2.0 * kPi * i / N);
			b += static_cast<double>(x[i]) * std::sin(2.0 * kPi * i / N);
		}
		a *= 2.0 / N;
		b *= 2.0 / N;
		for (int i = 0; i < N; ++i) {
			const double y = static_cast<double>(x[i]) - a * std::cos(2.0 * kPi * i / N) - b * std::sin(2.0 * kPi * i / N);
			x[i] = static_cast<float>(y * gain[static_cast<size_t>(f)]);
		}
	}
	const std::shared_ptr<const TableSet> want = TableSet::build(zeroedAndScaled.data(), frames);
	REQUIRE(want != nullptr);
	REQUIRE(want->scale() == 1.0f);
	double worst = 0.0;
	for (const double hz : { 480.0, 5000.0 }) {
		const std::vector<float> on = render(raw.get(), true, 0.1f, hz, 0.9f, 9600, true);
		const std::vector<float> ref = render(want.get(), false, 0.1f, hz, 0.9f);
		double d = 0.0;
		for (size_t i = 2400; i < on.size(); ++i) {
			d = std::max(d, static_cast<double>(std::abs(on[i] - ref[i])));
		}
		worst = std::max(worst, d);
		CAPTURE(hz);
		CHECK(d < 5.0e-6);
	}
	MESSAGE("worst sample difference from the table with its fundamental zeroed and its frames scaled by the whole-frame gains: " << worst);
}

TEST_CASE("frame normalize: the numbers for the 10th and the 25th percentile of the target, per table, and the Shapes saw frame against a 0.9-peak saw (printed, for choosing)") {
	wavetable::ensureBuiltins();
	for (const double pct : { 0.10, 0.25, 0.50 }) {
		for (int t = 0; t < wavetable::kBuiltinCount; ++t) {
			const TableSet* set = wavetable::builtinSet(t);
			double target = 0.0;
			const std::vector<double> g = restatedGains(*set, pct, &target, 1.0);
			double lo = 1e9, hi = 0.0, jump = 0.0, prev = 0.0;
			int capped = 0;
			for (int f = 0; f < 64; ++f) {
				const FrameLevel l = levelOf(*set, f);
				const double v = l.rms * g[static_cast<size_t>(f)];
				lo = std::min(lo, v);
				hi = std::max(hi, v);
				capped += l.peak * g[static_cast<size_t>(f)] > 1.0 - 1.0e-6 ? 1 : 0;
				if (f > 0) {
					jump = std::max(jump, std::abs(dbOf(v / std::max(prev, 1e-9))));
				}
				prev = v;
			}
			MESSAGE("P" << static_cast<int>(pct * 100.0) << " " << std::string(wavetable::kBuiltinNames[t]) << ": target " << dbOf(target) << " dBFS, levelled spread " << dbOf(hi / lo) << " dB, frames at the cap " << capped << ", max jump " << jump << " dB");
		}
		const TableSet* shapes = wavetable::builtinSet(0);
		int saw = 0;
		for (int f = 0; f < 64; ++f) {
			const FrameLevel a = levelOf(*shapes, f), b = levelOf(*shapes, saw);
			saw = std::abs(a.rms / a.peak - 1.0 / std::sqrt(3.0)) < std::abs(b.rms / b.peak - 1.0 / std::sqrt(3.0)) ? f : saw;
		}
		double target = 0.0;
		const std::vector<double> g = restatedGains(*shapes, pct, &target, 1.0);
		MESSAGE("P" << static_cast<int>(pct * 100.0) << " Shapes saw frame " << saw << " (rms/peak " << levelOf(*shapes, saw).rms / levelOf(*shapes, saw).peak << "): " << dbOf(levelOf(*shapes, saw).rms * g[static_cast<size_t>(saw)]) << " dBFS against a 0.9-peak saw's -5.7");
	}
}
