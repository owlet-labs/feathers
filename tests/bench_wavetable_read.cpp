/*
 * Copyright © 2026 Owlet Records
 *
 * This file is part of Feathers.
 *
 * Feathers is free software: you can redistribute it and/or modify it under the terms of the GNU
 * General Public License as published by the Free Software Foundation,
 * either version 3 of the License, or (at your option) any later version.
 *
 * Feathers is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 * without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with Feathers. If not, see
 * <https://www.gnu.org/licenses/>.
 */


// THE WAVETABLE READ'S COST AND ERROR, measured before any product code exists. Not a test: run it by hand, on a quiet host.
//
// A. COST. The planned table read is modelled in a standalone slot loop that copies the voice's own inner loop (a fixed-point phase, an optional phase-modulation
//    term from one sender slot, the read, `mix += gain * a`, then the same 4x halfband decimation). The read is the plan's: the frame pair picked per inner sample by
//    floor(position * (F - 1)), two linear lerps in the call's mip, one crossfade, the position ramped across the call. It is first CALIBRATED: with a one-frame table
//    built from the saw's spectrum the model should cost what the real Basic saw costs; the ratio is printed. Then the real slot (`fmx::Voice`, one shape and three
//    shapes, with and without one PM route from a sine slot) is set against the 64-frame table. The voice takes at most `kMaxHost` (32) host samples a call, so that is the call
//    here. Rows alternate inside each round and the median over the rounds is printed with the load average at each round's start. "ns/host sample" is one voice, mono,
//    decimator included (the real voice has no cheaper way to run one slot).
// B. MIP ERROR. Linear and 4-point (Catmull-Rom) interpolation of a saw spectrum (1/k) in the planned mips, against the exact sum of harmonics at random phases.

#include "dsp/basic_shapes.h"
#include "dsp/fm_voice.h"
#include "dsp/halfband.h"
#include "dsp/wavetable.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <memory>
#include <random>
#include <vector>

namespace {

using namespace feathers;

constexpr double kTwoPi = 6.283185307179586;
constexpr double kTwoTo64 = 18446744073709551616.0;
inline uint64_t fixedStep(double cps) { return static_cast<uint64_t>((cps - std::floor(cps)) * kTwoTo64); }
inline double phaseOf(uint64_t p) { return static_cast<double>(p) * (1.0 / kTwoTo64); }

double load() {
	std::ifstream f("/proc/loadavg");
	double one = 0.0;
	f >> one;
	return one;
}

//--------------------------------------------------------------------------------------------------//
// THE PLANNED TABLE: mips 0-2 at 2048 samples, then halving to a floor of 64; mip m keeps 1024 >> m harmonics.
//--------------------------------------------------------------------------------------------------//

constexpr int kMips = 11;
constexpr int mipLength(int m) { return m <= 1 ? 4096 : std::max(64, 2048 >> (m - 2)); }
constexpr int mipHarmonics(int m) { return 1024 >> m; }

struct Table {
	int frames = 1;
	std::array<std::vector<float>, kMips> mip; // frame-major, each frame mipLength + 1 (guard) floats
	[[nodiscard]] const float* row(int m, int f) const { return mip[static_cast<size_t>(m)].data() + static_cast<size_t>(f) * static_cast<size_t>(mipLength(m) + 1); }
};

/// A SAW'S HARMONICS (1/k) up to `top` (clamped to the mip's), sine phase, normalised to a peak near one; frame `f` of `frames` lowpasses it so frames differ.
Table buildTable(int frames, bool sameEveryFrame) {
	std::vector<float> sine(2048);
	for (size_t i = 0; i < sine.size(); ++i) {
		sine[i] = static_cast<float>(std::sin(kTwoPi * static_cast<double>(i) / 2048.0));
	}
	Table t;
	t.frames = frames;
	for (int m = 0; m < kMips; ++m) {
		const int len = mipLength(m);
		t.mip[static_cast<size_t>(m)].assign(static_cast<size_t>(frames) * static_cast<size_t>(len + 1), 0.0f);
		for (int f = 0; f < frames; ++f) {
			const int cutoff = sameEveryFrame ? 1024 : 8 + (1016 * f) / std::max(frames - 1, 1);
			const int top = std::min(mipHarmonics(m), cutoff);
			float* row = t.mip[static_cast<size_t>(m)].data() + static_cast<size_t>(f) * static_cast<size_t>(len + 1);
			for (int i = 0; i < len; ++i) {
				double acc = 0.0;
				for (int k = 1; k <= top; ++k) {
					const size_t idx = (static_cast<size_t>(k) * static_cast<size_t>(i) % static_cast<size_t>(len)) * static_cast<size_t>(2048 / len);
					acc += static_cast<double>(sine[idx]) / static_cast<double>(k);
				}
				row[i] = static_cast<float>(acc * (2.0 / 3.141592653589793) * 0.55);
			}
			row[len] = row[0];
		}
	}
	return t;
}

inline float lerpRow(const float* row, int len, double wrapped) {
	const double u = wrapped * static_cast<double>(len);
	int idx = static_cast<int>(u);
	if (idx >= len) {
		idx = len - 1;
	}
	const float frac = static_cast<float>(u - static_cast<double>(idx));
	return row[idx] + (row[idx + 1] - row[idx]) * frac;
}

/// 4-point Catmull-Rom, indices wrapped by mask (every mip length is a power of two).
inline float hermiteRow(const float* row, int len, double wrapped) {
	const double u = wrapped * static_cast<double>(len);
	int idx = static_cast<int>(u);
	if (idx >= len) {
		idx = len - 1;
	}
	const float t = static_cast<float>(u - static_cast<double>(idx));
	const int mask = len - 1;
	const float ym = row[(idx - 1) & mask];
	const float y0 = row[idx];
	const float y1 = row[(idx + 1) & mask];
	const float y2 = row[(idx + 2) & mask];
	const float c1 = 0.5f * (y1 - ym);
	const float c2 = ym - 2.5f * y0 + 2.0f * y1 - 0.5f * y2;
	const float c3 = 0.5f * (y2 - ym) + 1.5f * (y0 - y1);
	return ((c3 * t + c2) * t + c1) * t + y0;
}

//--------------------------------------------------------------------------------------------------//
// A. COST.
//--------------------------------------------------------------------------------------------------//

constexpr int kCall = fmx::kMaxHost; // host samples a call, at most what the voice takes
constexpr int kInner = kCall * fmx::kOversample;
volatile float gSink = 0.0f;

enum class Read { Linear, Hermite };

struct Model {
	const Table* table = nullptr;
	Read read = Read::Linear;
	int mip = 0;
	double hz = 220.0;
	bool pm = false;
	uint64_t ph = 0;
	uint64_t phMod = 0;
	double position = 0.0;
	double dir = 1.0;
	Halfband4x dec;
	std::array<float, kInner> mix {}, mod {};
	std::array<float, kCall> out {};
	ShapesWeights sine {};

	void block() {
		const double innerHz = 1.0 / (48000.0 * fmx::kOversample);
		const uint64_t inc = fixedStep(hz * innerHz);
		const uint64_t incMod = fixedStep(hz * innerHz * 2.0);
		const int F = table->frames;
		const int len = mipLength(mip);
		// THE POSITION RAMPS ACROSS THE CALL (back and forth over the table, so every frame pair is visited).
		const double p0 = position;
		position += dir * 0.013;
		if (position > 1.0 || position < 0.0) {
			dir = -dir;
			position = std::clamp(position, 0.0, 1.0);
		}
		const double dp = (position - p0) / static_cast<double>(kInner);
		if (pm) {
			for (int j = 0; j < kInner; ++j) {
				phMod += incMod;
				mod[static_cast<size_t>(j)] = evalShapesUnit(sine, 0, phaseOf(phMod));
			}
		}
		std::fill(mix.begin(), mix.end(), 0.0f);
		for (int j = 0; j < kInner; ++j) {
			ph += inc;
			double p = phaseOf(ph);
			if (pm) {
				p += static_cast<double>(0.6f * mod[static_cast<size_t>(j)]);
			}
			const double wrapped = p - std::floor(p);
			const double fpos = (p0 + dp * static_cast<double>(j)) * static_cast<double>(F - 1);
			int i0 = static_cast<int>(fpos);
			const float t = static_cast<float>(fpos - static_cast<double>(i0));
			const int i1 = std::min(i0 + 1, F - 1);
			i0 = std::min(i0, F - 1);
			float a0;
			float a1;
			if (read == Read::Linear) {
				a0 = lerpRow(table->row(mip, i0), len, wrapped);
				a1 = lerpRow(table->row(mip, i1), len, wrapped);
			}
			else {
				a0 = hermiteRow(table->row(mip, i0), len, wrapped);
				a1 = hermiteRow(table->row(mip, i1), len, wrapped);
			}
			mix[static_cast<size_t>(j)] += 1.0f * (a0 + (a1 - a0) * t);
		}
		dec.decimate(mix.data(), out.data(), kCall);
		gSink = gSink + out[0];
	}
};

struct Real {
	fmx::Voice v;
	std::array<float, kCall> out {};
	Real(bool threeShapes, bool pm, double hz) {
		fmx::Controls c;
		c.slot[0].shapes = threeShapes ? ShapesMix { 0.0f, 1.0f, 1.0f, 1.0f } : ShapesMix { 0.0f, 0.0f, 1.0f, 0.0f };
		if (pm) {
			c.slot[1].coarseSemitones = 12.0f;
			c.route[0].fm = 0.6f;
		}
		v.setSampleRate(48000.0);
		v.setControls(c);
		v.noteOn(hz, 7);
		for (int i = 0; i < 200; ++i) {
			v.renderMono(out.data(), kCall);
		}
	}
	void block() {
		v.renderMono(out.data(), kCall);
		gSink = gSink + out[0];
	}
};

/// THE REAL TABLE SLOT: `fmx::Kind::Table` over a built `TableSet` of `frames` noise frames, Position 0.5 (the crossfade path; one frame has no pair), optionally with the same PM route as Real.
struct RealTable {
	std::shared_ptr<const TableSet> set;
	fmx::Voice v;
	std::array<float, kCall> out {};
	RealTable(int frames, bool pm, double hz) {
		std::vector<float> src(static_cast<size_t>(frames) * TableSet::kSourceLength);
		uint32_t s = 12345u;
		for (float& x : src) {
			s = s * 1664525u + 1013904223u;
			x = static_cast<float>(static_cast<double>(s >> 8) / 16777216.0 - 0.5);
		}
		set = TableSet::build(src.data(), frames);
		fmx::Controls c;
		c.slot[0].kind = fmx::Kind::Table;
		c.slot[0].table = set.get();
		c.slot[0].position = 0.5f;
		if (pm) {
			c.slot[1].coarseSemitones = 12.0f;
			c.route[0].fm = 0.6f;
		}
		v.setSampleRate(48000.0);
		v.setControls(c);
		v.noteOn(hz, 7);
		for (int i = 0; i < 200; ++i) {
			v.renderMono(out.data(), kCall);
		}
	}
	void block() {
		v.renderMono(out.data(), kCall);
		gSink = gSink + out[0];
	}
};

template <typename F> double timeIt(F&& f, int blocks) {
	for (int i = 0; i < 100; ++i) {
		f();
	}
	const auto t0 = std::chrono::steady_clock::now();
	for (int b = 0; b < blocks; ++b) {
		f();
	}
	const double ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count();
	return ns / (static_cast<double>(blocks) * static_cast<double>(kCall));
}

double median(std::vector<double> v) {
	std::sort(v.begin(), v.end());
	return v[v.size() / 2];
}

void costs() {
	warmShapeTables();
	const Table one = buildTable(1, true);
	const Table many = buildTable(64, false);
	const double pitches[] = { 55.0, 220.0, 1760.0 };
	constexpr int kRounds = 9;
	constexpr int kBlocks = 6000;
	// ROW KINDS, per pitch and PM: 0 real saw, 1 real three shapes, 2 model calibration (one frame, linear), 3 model 64 frames linear, 4 model 64 frames Hermite.
	struct Cell {
		std::vector<double> ns;
	};
	Cell cells[3][2][7];
	double loadLo = 1e9;
	double loadHi = 0.0;
	for (int round = 0; round < kRounds; ++round) {
		const double l0 = load();
		loadLo = std::min(loadLo, l0);
		loadHi = std::max(loadHi, l0);
		for (size_t pi = 0; pi < 3; ++pi) {
			for (int pm = 0; pm < 2; ++pm) {
				Real r1(false, pm != 0, pitches[pi]);
				Real r3(true, pm != 0, pitches[pi]);
				const int mip = std::clamp(r1.v.mipForTest(0), 0, kMips - 1);
				RealTable rt64(64, pm != 0, pitches[pi]);
				RealTable rt1(1, pm != 0, pitches[pi]);
				Model cal;
				cal.table = &one;
				cal.mip = mip;
				cal.hz = pitches[pi];
				cal.pm = pm != 0;
				Model lin = cal;
				lin.table = &many;
				Model her = lin;
				her.read = Read::Hermite;
				// ROTATE THE ORDER each round, so no row always runs first.
				for (int k = 0; k < 7; ++k) {
					const int row = (k + round) % 7;
					double ns = 0.0;
					switch (row) {
					case 0: ns = timeIt([&] { r1.block(); }, kBlocks); break;
					case 1: ns = timeIt([&] { r3.block(); }, kBlocks); break;
					case 2: ns = timeIt([&] { cal.block(); }, kBlocks); break;
					case 3: ns = timeIt([&] { lin.block(); }, kBlocks); break;
					case 5: ns = timeIt([&] { rt64.block(); }, kBlocks); break;
					case 6: ns = timeIt([&] { rt1.block(); }, kBlocks); break;
					default: ns = timeIt([&] { her.block(); }, kBlocks); break;
					}
					cells[pi][pm][row].ns.push_back(ns);
				}
			}
		}
		const double l1 = load();
		loadLo = std::min(loadLo, l1);
		loadHi = std::max(loadHi, l1);
	}
	std::printf("A. COST: ns per host sample, one voice mono, decimator included, call %d host samples, median of %d rounds, load %.2f..%.2f\n", kCall, kRounds, loadLo, loadHi);
	std::printf("%-8s %-4s %10s %10s | %10s %10s %10s | %9s %9s %9s %9s\n", "pitch", "PM", "realSaw", "real3", "modelCal1", "table64", "table64H", "cal/real", "tab/saw", "tab/real3", "herm/lin");
	std::printf("   REAL Table slot (fmx::Kind::Table, Position 0.5): rT64 and rT1 are ns per host sample, rT64/saw and rT1/saw against the real Basic saw, rT64/model against the model row\n");
	for (size_t pi = 0; pi < 3; ++pi) {
		for (int pm = 0; pm < 2; ++pm) {
			double m[7];
			for (int k = 0; k < 7; ++k) {
				m[k] = median(cells[pi][pm][k].ns);
			}
			std::printf("%-8.0f %-4s %10.1f %10.1f | %10.1f %10.1f %10.1f | %9.2f %9.2f %9.2f %9.2f\n", pitches[pi], pm != 0 ? "yes" : "no", m[0], m[1], m[2], m[3], m[4], m[2] / m[0], m[3] / m[0], m[3] / m[1], m[4] / m[3]);
			std::printf("   rT64 %8.1f  rT1 %8.1f  rT64/saw %5.2f  rT1/saw %5.2f  rT64/model %5.2f\n", m[5], m[6], m[5] / m[0], m[6] / m[0], m[5] / m[3]);
		}
	}
}

//--------------------------------------------------------------------------------------------------//
// B. MIP ERROR.
//--------------------------------------------------------------------------------------------------//

void errors() {
	struct Mip {
		int len;
		int harmonics;
	};
	const Mip mips[] = { { 2048, 1024 }, { 2048, 512 }, { 2048, 256 }, { 1024, 128 }, { 4096, 1024 } };
	std::vector<float> sine(4096);
	for (size_t i = 0; i < sine.size(); ++i) {
		sine[i] = static_cast<float>(std::sin(kTwoPi * static_cast<double>(i) / 4096.0));
	}
	std::mt19937_64 rng(12345);
	std::uniform_real_distribution<double> uni(0.0, 1.0);
	constexpr int kPhases = 20000;
	std::printf("\nB. MIP ERROR: a saw (harmonics 1/k) in the planned mip, error against the exact sum at %d random phases; dB re the saw's own RMS (RMS error) and re its peak (worst)\n", kPhases);
	std::printf("%-26s %12s %12s | %12s %12s\n", "mip (points, harmonics)", "lin RMS dB", "lin worst dB", "herm RMS dB", "herm worst dB");
	for (const Mip& mip : mips) {
		std::vector<float> row(static_cast<size_t>(mip.len) + 1, 0.0f);
		const auto exact = [&](double phi) {
			double acc = 0.0;
			for (int k = 1; k <= mip.harmonics; ++k) {
				acc += std::sin(kTwoPi * static_cast<double>(k) * phi) / static_cast<double>(k);
			}
			return acc;
		};
		for (int i = 0; i < mip.len; ++i) {
			double acc = 0.0;
			for (int k = 1; k <= mip.harmonics; ++k) {
				const size_t idx = (static_cast<size_t>(k) * static_cast<size_t>(i) % static_cast<size_t>(mip.len)) * static_cast<size_t>(4096 / mip.len);
				acc += static_cast<double>(sine[idx]) / static_cast<double>(k);
			}
			row[static_cast<size_t>(i)] = static_cast<float>(acc);
		}
		row[static_cast<size_t>(mip.len)] = row[0];
		double sigSq = 0.0;
		double peak = 0.0;
		double eLinSq = 0.0;
		double eHerSq = 0.0;
		double eLinMax = 0.0;
		double eHerMax = 0.0;
		for (int s = 0; s < kPhases; ++s) {
			const double phi = uni(rng);
			const double x = exact(phi);
			sigSq += x * x;
			peak = std::max(peak, std::fabs(x));
			const double el = static_cast<double>(lerpRow(row.data(), mip.len, phi)) - x;
			const double eh = static_cast<double>(hermiteRow(row.data(), mip.len, phi)) - x;
			eLinSq += el * el;
			eHerSq += eh * eh;
			eLinMax = std::max(eLinMax, std::fabs(el));
			eHerMax = std::max(eHerMax, std::fabs(eh));
		}
		const double rms = std::sqrt(sigSq / kPhases);
		const auto db = [](double v) { return 20.0 * std::log10(std::max(v, 1.0e-12)); };
		char name[64];
		std::snprintf(name, sizeof(name), "%d points, %d harmonics", mip.len, mip.harmonics);
		std::printf("%-26s %12.1f %12.1f | %12.1f %12.1f\n", name, db(std::sqrt(eLinSq / kPhases) / rms), db(eLinMax / peak), db(std::sqrt(eHerSq / kPhases) / rms), db(eHerMax / peak));
	}
}

} // namespace
/// C. THE PHASE WARPS' COST: a Basic saw at 220 Hz with one warp of each type at amount 0.5 against the same slot with none, ns per host sample (one voice, mono, decimator included), the rows rotated each round.
void warpCosts() {
	static const char* kNames[] = { "None", "Bend", "Asym", "PulseWidth", "SyncWindow", "Mirror", "Filter", "Clip", "Sync", "Flip" };
	constexpr int kRounds = 9;
	constexpr int kBlocks = 6000;
	std::vector<double> ns[10];
	double loadLo = 1e9, loadHi = 0.0;
	for (int round = 0; round < kRounds; ++round) {
		loadLo = std::min(loadLo, load());
		for (int k = 0; k < 10; ++k) {
			const int t = (k + round) % 10;
			fmx::Controls c;
			c.slot[0].shapes = { 0.0f, 0.0f, 1.0f, 0.0f };
			c.slot[0].level = 1.0f;
			c.slot[0].warp[0] = { t < 8 ? static_cast<fmwarp::PhaseWarp>(t) : t == 8 ? fmedge::kSync : fmedge::kFlip, 0.5f, 0.0f };
			fmx::Voice v;
			v.setSampleRate(48000.0);
			v.setControls(c);
			v.noteOn(220.0, 7);
			std::array<float, kCall> out {};
			for (int i = 0; i < 200; ++i) {
				v.renderMono(out.data(), kCall);
			}
			ns[t].push_back(timeIt([&] { v.renderMono(out.data(), kCall); gSink = gSink + out[0]; }, kBlocks));
		}
		loadHi = std::max(loadHi, load());
	}
	std::printf("\nC. PHASE WARP COST: Basic saw 220 Hz, one warp at amount 0.5, ns per host sample, median of %d rounds, load %.2f..%.2f\n", kRounds, loadLo, loadHi);
	const double none = median(ns[0]);
	for (int t = 0; t < 10; ++t) {
		std::printf("%-12s %8.1f ns  x%.2f\n", kNames[t], median(ns[t]), median(ns[t]) / none);
	}
}


/// D. THE COST OF ONE SLOT EVALUATION, for the per-slot stack's budget: a voice with k = 1..4 slots all sounding in the mix (no routes, one decimator for the mix), ns per host sample, the least over the rounds; one extra slot
/// is the slope, and what is left at k = 0 is the call and the decimator. THE REAL LOOP RUN k TIMES OVER (the slots), not a model of parts: a part will differ by sharing its slot's decimator and routes, and cost a
/// little less than a slot.
void budgetCosts() {
	static const char* kNames[] = { "Basic saw", "Basic 3 shapes", "Table 64 frames, Position 0.5", "Basic saw + Bend warp" };
	constexpr int kRounds = 15;
	constexpr int kBlocks = 6000;
	std::vector<float> frames(static_cast<size_t>(64) * TableSet::kSourceLength);
	uint32_t z = 777u;
	for (float& x : frames) {
		z = z * 1664525u + 1013904223u;
		x = static_cast<float>(static_cast<double>(z >> 8) / 16777216.0 - 0.5);
	}
	const auto set = TableSet::build(frames.data(), 64);
	double best[4][5];
	for (auto& row : best) {
		for (double& v : row) {
			v = 1e30;
		}
	}
	double loadLo = 1e9, loadHi = 0.0;
	for (int round = 0; round < kRounds; ++round) {
		loadLo = std::min(loadLo, load());
		for (int cfg = 0; cfg < 4; ++cfg) {
			for (int k = 1; k <= 4; ++k) {
				fmx::Controls c;
				for (int s = 0; s < 4; ++s) {
					fmx::SlotControls& slot = c.slot[static_cast<size_t>(s)];
					slot = fmx::SlotControls {};
					if (s >= k) {
						slot.kind = fmx::Kind::Off;
						continue;
					}
					slot.kind = fmx::Kind::Basic;
					slot.level = 0.3f;
					slot.coarseSemitones = 3.0f * static_cast<float>(s);
					if (cfg == 0 || cfg == 3) {
						slot.shapes = { 0.0f, 0.0f, 1.0f, 0.0f };
					}
					else if (cfg == 1) {
						slot.shapes = { 0.0f, 1.0f, 1.0f, 1.0f };
					}
					else {
						slot.kind = fmx::Kind::Table;
						slot.table = set.get();
						slot.tableSerial = set->buildSerial();
						slot.position = 0.5f;
					}
					if (cfg == 3) {
						slot.warp[0] = { fmwarp::PhaseWarp::Bend, 0.5f, 0.0f };
					}
				}
				fmx::Voice v;
				v.setSampleRate(48000.0);
				v.setControls(c);
				v.noteOn(220.0, 7);
				std::array<float, kCall> out {};
				for (int i = 0; i < 200; ++i) {
					v.renderMono(out.data(), kCall);
				}
				best[cfg][k] = std::min(best[cfg][k], timeIt([&] { v.renderMono(out.data(), kCall); gSink = gSink + out[0]; }, kBlocks));
			}
		}
		loadHi = std::max(loadHi, load());
	}
	std::printf("\nD. SLOT EVALUATION COST: k slots sounding in one voice's mix, ns per host sample, least of %d rounds, load %.2f..%.2f\n", kRounds, loadLo, loadHi);
	std::printf("%-30s %8s %8s %8s %8s | %10s %10s\n", "configuration", "k=1", "k=2", "k=3", "k=4", "per slot", "fixed");
	for (int cfg = 0; cfg < 4; ++cfg) {
		const double e = (best[cfg][4] - best[cfg][1]) / 3.0;
		std::printf("%-30s %8.1f %8.1f %8.1f %8.1f | %10.1f %10.1f\n", kNames[cfg], best[cfg][1], best[cfg][2], best[cfg][3], best[cfg][4], e, best[cfg][1] - e);
	}
}

/// E. THE COST OF A PART, from the real part loop: one slot of S parts in a voice's mix, ns per host sample, the least over the rounds (mono; and in stereo with Spread), against the same slot at one part.
void partCosts() {
	constexpr int kRounds = 15;
	constexpr int kBlocks = 6000;
	std::vector<float> frames(static_cast<size_t>(64) * TableSet::kSourceLength);
	uint32_t z = 777u;
	for (float& x : frames) {
		z = z * 1664525u + 1013904223u;
		x = static_cast<float>(static_cast<double>(z >> 8) / 16777216.0 - 0.5);
	}
	const auto set = TableSet::build(frames.data(), 64);
	static const char* kNames[] = { "Basic saw", "Basic saw, stereo Spread 0.6", "Table 64 frames", "Table, stereo Spread 0.6", "Basic saw + Bend 0.5", "Basic saw + hard sync 0.5" };
	const int counts[] = { 1, 2, 4, 8 };
	double best[6][4];
	for (auto& row : best) {
		for (double& v : row) {
			v = 1e30;
		}
	}
	double loadLo = 1e9, loadHi = 0.0;
	for (int round = 0; round < kRounds; ++round) {
		loadLo = std::min(loadLo, load());
		for (int cfg = 0; cfg < 6; ++cfg) {
			for (int ci = 0; ci < 4; ++ci) {
				fmx::Controls c;
				for (size_t s = 1; s < 4; ++s) {
					c.slot[s] = fmx::SlotControls {};
				}
				fmx::SlotControls& slot = c.slot[0];
				slot = fmx::SlotControls {};
				slot.level = 0.5f;
				slot.parts = counts[ci];
				slot.detuneCents = 20.0f;
				if (cfg < 2 || cfg >= 4) {
					slot.kind = fmx::Kind::Basic;
					slot.shapes = { 0.0f, 0.0f, 1.0f, 0.0f };
				}
				else {
					slot.kind = fmx::Kind::Table;
					slot.table = set.get();
					slot.tableSerial = set->buildSerial();
					slot.position = 0.5f;
				}
				if (cfg == 4) {
					slot.warp[0] = { fmwarp::PhaseWarp::Bend, 0.5f, 0.0f };
				}
				if (cfg == 5) {
					slot.warp[0] = { fmedge::kSync, 0.5f, 0.0f };
				}
				const bool stereo = cfg == 1 || cfg == 3;
				if (stereo) {
					slot.spread = 0.6f;
				}
				fmx::Voice v;
				v.setSampleRate(48000.0);
				v.setControls(c);
				v.noteOn(220.0, 7);
				std::array<float, kCall> l {}, r {};
				for (int i = 0; i < 200; ++i) {
					v.renderStereo(l.data(), r.data(), kCall);
				}
				best[cfg][ci] = std::min(best[cfg][ci], timeIt(
				                                            [&] {
					                                            if (stereo) {
						                                            v.renderStereo(l.data(), r.data(), kCall);
					                                            }
					                                            else {
						                                            v.renderMono(l.data(), kCall);
					                                            }
					                                            gSink = gSink + l[0];
				                                            },
				                                            kBlocks));
			}
		}
		loadHi = std::max(loadHi, load());
	}
	std::printf("\nE. PART COST: one slot of S parts, ns per host sample, least of %d rounds, load %.2f..%.2f\n", kRounds, loadLo, loadHi);
	std::printf("%-32s %8s %8s %8s %8s | %12s %12s\n", "configuration", "S=1", "S=2", "S=4", "S=8", "per part 1-2", "per part 2-8");
	for (int cfg = 0; cfg < 6; ++cfg) {
		std::printf("%-32s %8.1f %8.1f %8.1f %8.1f | %12.1f %12.1f\n", kNames[cfg], best[cfg][0], best[cfg][1], best[cfg][2], best[cfg][3], best[cfg][1] - best[cfg][0], (best[cfg][3] - best[cfg][1]) / 6.0);
	}
}

int main() {
	errors();
	costs();
	warpCosts();
	budgetCosts();
	partCosts();
	return 0;
}
