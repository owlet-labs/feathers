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

// REMOVE FUNDAMENTAL AFTER THE WARP, A MODEL: what the first harmonic of the slot's WARPED output is, how well an N-point projection over one cycle of the master phase finds it, and what that costs. Built on the real
// pieces (the real TableSet rows, `fmwarp::prepare`, `fmedge::applyAll`, the kernel's own linear read). Everything prints through MESSAGE; FEATHERS_MEASURE_OUT names a file for the full residual table. No behaviour is
// changed by this file.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "dsp/basic_shapes.h"
#include "dsp/fm_edge_warps.h"
#include "dsp/fm_phase_warps.h"
#include "dsp/fm_voice.h"
#include "dsp/wavetable.h"
#include "dsp/wavetable_builtin.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using namespace feathers;

namespace {

constexpr double kPi = 3.14159265358979323846;

double dbOf(double r) { return 20.0 * std::log10(std::max(r, 1.0e-12)); }

/// ONE SLOT'S READ for a static frame pair: the rows, their length and the crossfade weight, and the two warps as prepared.
struct Slot {
	const float* rowA = nullptr;
	const float* rowB = nullptr;
	int len = 4096;
	float tabW = 0.0f;
	std::array<fmwarp::Prepared, 2> warps {};
};

/// THE SLOT'S OUTPUT AT MASTER PHASE p over a cycle (the kernel's read: the edge warps on the master phase, the phase warps bending what that made, the table read linearly, the warps' gain).
double yAt(const Slot& s, double p) {
	const fmwarp::Warped w = fmedge::applyAll(s.warps, p);
	const float x = shapes_detail::lerpAt(s.rowA, s.len, w.phase);
	const float v = s.tabW != 0.0f ? x * (1.0f - s.tabW) + shapes_detail::lerpAt(s.rowB, s.len, w.phase) * s.tabW : x;
	return static_cast<double>(v) * static_cast<double>(w.gain);
}

struct H1 {
	double a = 0.0, b = 0.0, rms = 0.0;
};

/// The first harmonic of one cycle of y by an N-point sum at p = i / N (what the voice could compute), and the cycle's RMS.
H1 project(const Slot& s, int n) {
	H1 h;
	for (int i = 0; i < n; ++i) {
		const double p = static_cast<double>(i) / n;
		const double y = yAt(s, p);
		h.a += y * std::cos(2.0 * kPi * p);
		h.b += y * std::sin(2.0 * kPi * p);
		h.rms += y * y;
	}
	h.a *= 2.0 / n;
	h.b *= 2.0 / n;
	h.rms = std::sqrt(h.rms / n);
	return h;
}

/// THE SAME SUM WITH THE COSINE AND SINE FROM TABLES (what the voice would do), for the cost.
H1 projectTabled(const Slot& s, int n, const std::vector<double>& c, const std::vector<double>& sn) {
	H1 h;
	for (int i = 0; i < n; ++i) {
		const double y = yAt(s, static_cast<double>(i) / n);
		h.a += y * c[static_cast<size_t>(i)];
		h.b += y * sn[static_cast<size_t>(i)];
	}
	h.a *= 2.0 / n;
	h.b *= 2.0 / n;
	return h;
}

constexpr int kReference = 1 << 17; // the fine sum standing for the true integral

/// The residual of removing the N-point estimate from the true first harmonic, in dB re max(|true h1|, 0.1 rms): the floor stops a nearly absent fundamental inflating the figure.
double residualDb(const H1& ref, const H1& est) {
	const double level = std::max(std::hypot(ref.a, ref.b), 0.1 * ref.rms);
	return dbOf(std::hypot(ref.a - est.a, ref.b - est.b) / level);
}

struct Case {
	std::string name;
	const TableSet* set;
	int frame;
};

struct WarpDef {
	const char* name;
	fmwarp::PhaseWarp type;
};

const std::array<WarpDef, 12> kWarps { { { "Bend", fmwarp::PhaseWarp::Bend }, { "Asym", fmwarp::PhaseWarp::Asym }, { "PulseWidth", fmwarp::PhaseWarp::PulseWidth }, { "SyncWindow", fmwarp::PhaseWarp::SyncWindow },
                                         { "Mirror", fmwarp::PhaseWarp::Mirror }, { "Filter", fmwarp::PhaseWarp::Filter }, { "Clip", fmwarp::PhaseWarp::Clip }, { "Fold", fmwarp::PhaseWarp::Fold },
                                         { "Quantize", fmwarp::PhaseWarp::Quantize }, { "PhaseDist", fmwarp::PhaseWarp::PhaseDist }, { "Sync", fmwarp::PhaseWarp::Sync }, { "Flip", fmwarp::PhaseWarp::Flip } } };

Slot slotOf(const TableSet* set, int frame, int mip, fmwarp::PhaseWarp type, float amount) {
	Slot s;
	s.rowA = set->row(frame, mip);
	s.len = TableSet::mipLength(mip);
	s.warps[0] = fmwarp::prepare(type, amount, 0.0f);
	return s;
}

} // namespace

TEST_CASE("remove fundamental after the warp, model (1)(2): the residual first harmonic of an N-point projection, per warp, amount, N; worst over three tables and two mips") {
	wavetable::ensureBuiltins();
	std::vector<float> sine(TableSet::kSourceLength);
	for (int i = 0; i < TableSet::kSourceLength; ++i) {
		sine[static_cast<size_t>(i)] = static_cast<float>(0.8 * std::sin(2.0 * kPi * i / TableSet::kSourceLength));
	}
	const std::shared_ptr<const TableSet> sineSet = TableSet::build(sine.data(), 1);
	const std::vector<Case> cases { { "sine", sineSet.get(), 0 }, { "Shapes saw (frame 21)", wavetable::builtinSet(0), 21 }, { "Clip bright (frame 40)", wavetable::builtinSet(12), 40 } };
	const std::array<int, 6> ns { 32, 64, 128, 256, 512, 1024 };
	const char* outPath = std::getenv("FEATHERS_MEASURE_OUT");
	std::FILE* out = outPath != nullptr ? std::fopen(outPath, "w") : nullptr;
	if (out != nullptr) {
		std::fprintf(out, "warp,amount,table,mip,N,residual_db\n");
	}
	for (const WarpDef& w : kWarps) {
		for (const float amount : { 0.25f, 0.5f, 1.0f }) {
			std::array<double, 6> worst {};
			worst.fill(-300.0);
			std::array<std::string, 6> where;
			for (const Case& c : cases) {
				for (const int mip : { 0, 7 }) {
					const Slot s = slotOf(c.set, c.frame, mip, w.type, amount);
					const H1 ref = project(s, kReference);
					for (size_t k = 0; k < ns.size(); ++k) {
						const double r = residualDb(ref, project(s, ns[k]));
						if (out != nullptr) {
							std::fprintf(out, "%s,%.2f,%s,%d,%d,%.2f\n", w.name, static_cast<double>(amount), c.name.c_str(), mip, ns[k], r);
						}
						if (r > worst[k]) {
							worst[k] = r;
							where[k] = c.name + " mip " + std::to_string(mip);
						}
					}
				}
			}
			MESSAGE("RES " << std::string(w.name) << " " << amount << ": N32 " << worst[0] << " N64 " << worst[1] << " N128 " << worst[2] << " N256 " << worst[3] << " N512 " << worst[4] << " N1024 " << worst[5] << " dB (worst at N256: " << where[3] << ")");
		}
	}
	if (out != nullptr) {
		std::fclose(out);
	}
}

TEST_CASE("remove fundamental after the warp, model (3): coefficients found at both ends of a call and ramped linearly, against the true first harmonic along it") {
	wavetable::ensureBuiltins();
	const TableSet* shapes = wavetable::builtinSet(0);
	const int n = 256;
	// A WARP AMOUNT MOVING across a call (at most 32 host samples): the chord between the two ends' coefficients, against the truth at a quarter, a half and three quarters.
	for (const WarpDef& w : kWarps) {
		double worst = -300.0;
		for (const auto& [from, to] : { std::pair<float, float> { 0.25f, 0.5f }, std::pair<float, float> { 0.5f, 1.0f }, std::pair<float, float> { 0.0f, 1.0f } }) {
			const H1 c0 = project(slotOf(shapes, 21, 0, w.type, from), n), c1 = project(slotOf(shapes, 21, 0, w.type, to), n);
			for (const double t : { 0.25, 0.5, 0.75 }) {
				const float amount = static_cast<float>(from + (to - from) * t);
				const H1 truth = project(slotOf(shapes, 21, 0, w.type, amount), kReference);
				H1 chord;
				chord.a = c0.a + (c1.a - c0.a) * t;
				chord.b = c0.b + (c1.b - c0.b) * t;
				chord.rms = truth.rms;
				worst = std::max(worst, residualDb(truth, chord));
			}
		}
		MESSAGE("RAMP " << std::string(w.name) << ": worst chord residual over amount ramps 0.25-0.5, 0.5-1, 0-1 (Shapes saw): " << worst << " dB");
	}
	// POSITION MOVING: the output is linear in the frame weight, so the chord of the two frames' coefficients is exact (the same sum, scaled).
	Slot a = slotOf(shapes, 10, 0, fmwarp::PhaseWarp::Fold, 0.5f), b = a;
	b.rowA = shapes->row(11, 0);
	double worstPos = -300.0;
	for (const float w : { 0.25f, 0.5f, 0.75f }) {
		Slot mix = a;
		mix.rowB = b.rowA;
		mix.tabW = w;
		const H1 ca = project(a, n), cb = project(b, n), truth = project(mix, kReference);
		H1 chord;
		chord.a = ca.a + (cb.a - ca.a) * w;
		chord.b = ca.b + (cb.b - ca.b) * w;
		chord.rms = truth.rms;
		worstPos = std::max(worstPos, residualDb(truth, chord));
	}
	MESSAGE("RAMP Position between two frames under Fold 0.5: worst chord residual " << worstPos << " dB (the projection's own error at N 256 included)");
}

TEST_CASE("remove fundamental after the warp, model (4)(5): routed PM, subtracted at the master phase or at the modulated phase; and one coefficient shared by parts at different mips") {
	wavetable::ensureBuiltins();
	const TableSet* shapes = wavetable::builtinSet(0);
	// (4) A TABLE CARRIER under sinusoidal PM (index beta, in cycles) with no warp: the picture is the table with its fundamental taken out, modulated; the subtraction at the modulated phase gives exactly that.
	// The subtraction at the master phase leaves the carrier's own modulated fundamental in. Both are measured against the ideal (the row less its first harmonic, read at the modulated phase).
	const int mip = 0, len = TableSet::mipLength(mip), frame = 21;
	const float* row = shapes->row(frame, mip);
	const H1 h = project(slotOf(shapes, frame, mip, fmwarp::PhaseWarp::None, 0.0f), kReference);
	const auto z = [&](double p) { return static_cast<double>(shapes_detail::lerpAt(row, len, p - std::floor(p))) - (h.a * std::cos(2.0 * kPi * p) + h.b * std::sin(2.0 * kPi * p)); };
	for (const double beta : { 0.1, 0.25, 1.0 }) {
		double eA = 0.0, eB = 0.0, level = 0.0;
		const int steps = 200000;
		for (int i = 0; i < steps; ++i) {
			const double p = std::fmod(0.00731 * i, 1.0); // the master phase, running at an incommensurate rate
			const double m = beta * std::sin(2.0 * kPi * 0.0371 * i);
			const double read = static_cast<double>(shapes_detail::lerpAt(row, len, (p + m) - std::floor(p + m)));
			const double ideal = z(p + m);
			const double outA = read - (h.a * std::cos(2.0 * kPi * p) + h.b * std::sin(2.0 * kPi * p));      // at the master phase
			const double outB = read - (h.a * std::cos(2.0 * kPi * (p + m)) + h.b * std::sin(2.0 * kPi * (p + m))); // at the modulated phase
			eA += (outA - ideal) * (outA - ideal);
			eB += (outB - ideal) * (outB - ideal);
			level += ideal * ideal;
		}
		MESSAGE("PM beta " << beta << " cycles, Shapes saw, no warp: error vs the zeroed table read at the modulated phase: subtract at the master phase " << dbOf(std::sqrt(eA / level)) << " dB, at the modulated phase "
		                   << dbOf(std::sqrt(eB / level)) << " dB re its level");
	}
	// (5) PARTS AT DIFFERENT MIPS share the coefficient of one mip: how wrong is mip 0's for the part reading mip m (no warp, and under Bend 0.5)?
	for (const fmwarp::PhaseWarp type : { fmwarp::PhaseWarp::None, fmwarp::PhaseWarp::Bend, fmwarp::PhaseWarp::Fold }) {
		std::string line;
		const H1 base = project(slotOf(shapes, 21, 0, type, 0.5f), 256);
		for (const int m : { 1, 3, 5, 7, 10 }) {
			const H1 other = project(slotOf(shapes, 21, m, type, 0.5f), 256);
			line += " mip" + std::to_string(m) + " " + std::to_string(dbOf(std::hypot(base.a - other.a, base.b - other.b) / std::max(std::hypot(base.a, base.b), 0.1 * base.rms)));
		}
		MESSAGE("PARTS Shapes saw, warp type " << static_cast<int>(type) << " 0.5: mip-0 coefficient used for a part at mip m, error dB re the fundamental:" << line);
	}
}

TEST_CASE("remove fundamental after the warp, model (6): the cost of one projection and of the per-sample subtraction, against a Table slot") {
	wavetable::ensureBuiltins();
	warmShapeTables();
	const TableSet* shapes = wavetable::builtinSet(0);
	volatile double sink = 0.0;
	for (const fmwarp::PhaseWarp type : { fmwarp::PhaseWarp::Bend, fmwarp::PhaseWarp::Fold, fmwarp::PhaseWarp::Sync }) {
		for (const int n : { 64, 128, 256 }) {
			const Slot s = slotOf(shapes, 21, 0, type, 0.5f);
			std::vector<double> ct(static_cast<size_t>(n)), st(static_cast<size_t>(n));
			for (int i = 0; i < n; ++i) {
				ct[static_cast<size_t>(i)] = std::cos(2.0 * kPi * i / n);
				st[static_cast<size_t>(i)] = std::sin(2.0 * kPi * i / n);
			}
			double best = 1e18;
			for (int rep = 0; rep < 9; ++rep) {
				const auto t0 = std::chrono::steady_clock::now();
				for (int k = 0; k < 2000; ++k) {
					sink = sink + projectTabled(s, n, ct, st).a;
				}
				best = std::min(best, std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count() / 2000.0);
			}
			MESSAGE("COST projection (cosine and sine from tables), warp " << static_cast<int>(type) << ", N " << n << ": " << best << " ns per recompute");
		}
	}
	// A TABLE SLOT in the voice, per 32-host-sample call, for the comparison.
	fmx::Controls c;
	for (fmx::SlotControls& sc : c.slot) {
		sc.kind = fmx::Kind::Off;
		sc.level = 0.0f;
	}
	c.slot[0].kind = fmx::Kind::Table;
	c.slot[0].table = shapes;
	c.slot[0].tableSerial = shapes->buildSerial();
	c.slot[0].position = 0.33f;
	c.slot[0].level = 1.0f;
	c.slot[0].warp[0] = { fmwarp::PhaseWarp::Fold, 0.5f, 0.0f };
	fmx::Voice v;
	v.setSampleRate(48000.0);
	v.reset();
	v.setControls(c);
	v.noteOn(220.0, 7);
	std::vector<float> o(fmx::kMaxHost);
	for (int i = 0; i < 300; ++i) {
		v.renderMono(o.data(), fmx::kMaxHost);
	}
	double slot = 1e18;
	for (int rep = 0; rep < 9; ++rep) {
		const auto t0 = std::chrono::steady_clock::now();
		for (int k = 0; k < 4000; ++k) {
			v.renderMono(o.data(), fmx::kMaxHost);
		}
		slot = std::min(slot, std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count() / 4000.0);
	}
	MESSAGE("COST a Table slot under Fold, one 32-host-sample call: " << slot << " ns (" << slot / 32.0 << " ns per host sample)");
	CHECK(sink >= -1e30);
}

TEST_CASE("remove fundamental after the warp, model (9): the other way: estimate the first harmonic from the samples the slot actually plays, one cycle behind, and remove it the cycle after") {
	wavetable::ensureBuiltins();
	std::vector<float> sine(TableSet::kSourceLength);
	for (int i = 0; i < TableSet::kSourceLength; ++i) {
		sine[static_cast<size_t>(i)] = static_cast<float>(0.8 * std::sin(2.0 * kPi * i / TableSet::kSourceLength));
	}
	const std::shared_ptr<const TableSet> sineSet = TableSet::build(sine.data(), 1);
	const std::vector<Case> cases { { "sine", sineSet.get(), 0 }, { "Shapes saw (frame 21)", wavetable::builtinSet(0), 21 }, { "Clip bright (frame 40)", wavetable::builtinSet(12), 40 } };
	// THE SLOT'S SAMPLES at the inner rate: master phase p_k = frac(k / M + 0.123), M inner samples a cycle (not a whole number, as a real pitch is not). Each cycle's own sums give (a, b); the cycle after subtracts them.
	for (const auto& [m, lag] : { std::pair<double, int> { 872.7, 1 }, { 192.3, 1 }, { 192.3, 2 }, { 31.7, 1 }, { 31.7, 4 }, { 31.7, 8 } }) {
		std::string line;
		for (const WarpDef& w : kWarps) {
			double worst = -300.0;
			for (const float amount : { 0.25f, 0.5f, 1.0f }) {
				for (const Case& c : cases) {
					for (const int mip : { 0, 7 }) {
						const Slot s = slotOf(c.set, c.frame, mip, w.type, amount);
						const int cycles = 60;
						const int total = static_cast<int>(cycles * m);
						std::vector<double> y(static_cast<size_t>(total)), ph(static_cast<size_t>(total));
						std::vector<int> cyc(static_cast<size_t>(total));
						for (int k = 0; k < total; ++k) {
							const double x = static_cast<double>(k) / m + 0.123;
							cyc[static_cast<size_t>(k)] = static_cast<int>(std::floor(x));
							ph[static_cast<size_t>(k)] = x - std::floor(x);
							y[static_cast<size_t>(k)] = yAt(s, ph[static_cast<size_t>(k)]);
						}
						std::vector<double> ca(static_cast<size_t>(cycles + 2)), cb(static_cast<size_t>(cycles + 2)), cn(static_cast<size_t>(cycles + 2));
						for (int k = 0; k < total; ++k) {
							const size_t i = static_cast<size_t>(cyc[static_cast<size_t>(k)]);
							ca[i] += y[static_cast<size_t>(k)] * std::cos(2.0 * kPi * ph[static_cast<size_t>(k)]);
							cb[i] += y[static_cast<size_t>(k)] * std::sin(2.0 * kPi * ph[static_cast<size_t>(k)]);
							cn[i] += 1.0;
						}
						// THE ESTIMATE FOR A CYCLE is the sums of the `lag` cycles before it, over all their samples (more cycles: less jitter from the sampling, a longer lag).
						std::vector<double> ea(ca.size()), eb(ca.size());
						for (size_t i = static_cast<size_t>(lag); i < ca.size(); ++i) {
							double sa = 0.0, sb = 0.0, sn2 = 0.0;
							for (int j = 1; j <= lag; ++j) {
								sa += ca[i - static_cast<size_t>(j)];
								sb += cb[i - static_cast<size_t>(j)];
								sn2 += cn[i - static_cast<size_t>(j)];
							}
							ea[i] = sn2 > 0.0 ? 2.0 * sa / sn2 : 0.0;
							eb[i] = sn2 > 0.0 ? 2.0 * sb / sn2 : 0.0;
						}
						// THE REMAINDER over cycles 20..50: what is left at the fundamental after the previous cycle's estimate is taken off, summed the way the estimate was, over whole cycles.
						double ra = 0.0, rb = 0.0, ya = 0.0, yb = 0.0, e2 = 0.0, nn = 0.0;
						for (int k = 0; k < total; ++k) {
							const int cy = cyc[static_cast<size_t>(k)];
							if (cy < 20 || cy >= 50) {
								continue;
							}
							const double p = ph[static_cast<size_t>(k)];
							const double z = y[static_cast<size_t>(k)] - (ea[static_cast<size_t>(cy)] * std::cos(2.0 * kPi * p) + eb[static_cast<size_t>(cy)] * std::sin(2.0 * kPi * p));
							ra += z * std::cos(2.0 * kPi * p);
							rb += z * std::sin(2.0 * kPi * p);
							ya += y[static_cast<size_t>(k)] * std::cos(2.0 * kPi * p);
							yb += y[static_cast<size_t>(k)] * std::sin(2.0 * kPi * p);
							e2 += y[static_cast<size_t>(k)] * y[static_cast<size_t>(k)];
							nn += 1.0;
						}
						const double level = std::max(std::hypot(ya, yb) * 2.0 / nn, 0.1 * std::sqrt(e2 / nn));
						worst = std::max(worst, dbOf(std::hypot(ra, rb) * 2.0 / nn / level));
					}
				}
			}
			line += " " + std::string(w.name) + " " + std::to_string(static_cast<int>(std::lround(worst)));
		}
		MESSAGE("ESTIMATE from the last " << lag << " cycle(s) of the played samples, M = " << m << " inner samples a cycle (worst over amounts, tables, mips; dB re the played fundamental):" << line);
	}
}

TEST_CASE("remove fundamental after the warp, model (10): a warp amount moving under the cycle-behind estimate: what one cycle of lag leaves, for an LFO of 5 Hz across a quarter of the knob") {
	wavetable::ensureBuiltins();
	const TableSet* shapes = wavetable::builtinSet(0);
	for (const double hz : { 55.0, 220.0, 1000.0 }) {
		std::string line;
		for (const WarpDef& w : kWarps) {
			// the amount moves by at most 2 pi f0lfo x depth x one cycle's time between a cycle and the one after it (0.25 = half of a swing of 0.5)
			const double step = 2.0 * kPi * 5.0 * 0.25 / hz;
			double worst = -300.0;
			for (const float amount : { 0.3f, 0.5f, 0.75f }) {
				const H1 a = project(slotOf(shapes, 21, 0, w.type, amount), 4096);
				const H1 b = project(slotOf(shapes, 21, 0, w.type, static_cast<float>(std::min(1.0, amount + step))), 4096);
				const double level = std::max(std::hypot(b.a, b.b), 0.1 * b.rms);
				worst = std::max(worst, dbOf(std::hypot(b.a - a.a, b.b - a.b) / level));
			}
			line += " " + std::string(w.name) + " " + std::to_string(static_cast<int>(std::lround(worst)));
		}
		MESSAGE("LAG " << hz << " Hz note, amount LFO 5 Hz depth 0.25 (Shapes saw): fundamental left by one cycle of lag, dB re it:" << line);
	}
}
