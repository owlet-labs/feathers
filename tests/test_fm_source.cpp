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
 *
 * --- Additional terms under GNU GPL version 3 section 7 ---
 * This file requires preservation of the above copyright notice and author attribution
 * in all copies or substantial portions of this file.
 */

// FM SOURCE: the device plays one slot of the FM voice. Every case restates the expected samples with a reference `fmx::Voice` driven from the row's values (written out here, not
// read from the device), and asserts them by value: bit for bit, whatever the host's block cuts.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "dsp/fm_voice.h"
#include "fx/fmsource/fm_source_slot.h"
#include "fx/fmsource/fm_source_types.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>
#include <string>
#include <vector>

namespace {

namespace fs = feathers::fx::fmsource;
namespace fmx = feathers::fmx;

constexpr double kRate = 48000.0;
constexpr int kTotal = 4096;

/// A DEVICE INSTANCE, built through its AudioOps as the rack builds one.
struct Instance {
	void* storage = nullptr;
	Instance() {
		const feathers::device::AudioOps& ops = fs::kAudioOps;
		storage = ::operator new(ops.stateBytes, std::align_val_t(ops.stateAlign));
		ops.construct(storage);
		ops.prepare(storage, kRate, 256);
	}
	~Instance() {
		fs::kAudioOps.destruct(storage);
		::operator delete(storage, std::align_val_t(fs::kAudioOps.stateAlign));
	}
	Instance(const Instance&) = delete;
	Instance& operator=(const Instance&) = delete;
	void setRow(const fs::Settings& s) {
		const fs::Row row = fs::rowOf(s);
		fs::kAudioOps.setFields(storage, row.data(), row.size());
	}
	void note(float pitch, size_t voice = 0) {
		fs::kAudioOps.setVoice(storage, voice);
		fs::kAudioOps.reset(storage);
		feathers::device::NoteContext n;
		n.pitchSemitones = pitch;
		fs::kAudioOps.setNoteContext(storage, n);
	}
	/// `frames` samples added onto `inL`/`inR` (silence by default), in calls of `cut`.
	void render(std::vector<float>& left, std::vector<float>& right, int cut) {
		const int frames = static_cast<int>(left.size());
		for (int at = 0; at < frames; at += cut) {
			const int n = std::min(cut, frames - at);
			fs::kAudioOps.processStereo(storage, left.data() + at, right.data() + at, n);
		}
	}
};

double hzOf(float pitch) { return 440.0 * std::exp2((static_cast<double>(pitch) - 69.0) / 12.0); }

/// THE REFERENCE: the voice with slot A as the row says and the other three Off, rendered whole.
std::vector<float> reference(const fs::Settings& s, float pitch, size_t voice) {
	fmx::Controls c;
	for (fmx::SlotControls& slot : c.slot) {
		slot.kind = fmx::Kind::Off;
		slot.level = 0.0f;
	}
	fmx::SlotControls& a = c.slot[0];
	a.kind = s.kind == 1 ? fmx::Kind::Noise : s.kind == 2 ? fmx::Kind::Sub : fmx::Kind::Basic;
	a.shapes = { s.sine, s.triangle, s.saw, s.square };
	a.coarseSemitones = static_cast<float>(12 * s.pitchOct + s.pitchSemi) + s.coarse; // restated: octaves, semitones and Coarse add
	a.fineCents = s.fine;
	a.level = s.level;
	a.phaseTurns = s.phase;
	a.color = s.color;
	a.octave = -s.octave;
	c.master = 1.0f;
	c.width = 0.0f;
	fmx::Voice v;
	v.setSampleRate(kRate);
	v.reset();
	v.setControls(c);
	v.noteOn(hzOf(pitch), fs::noiseSeedFor(voice, pitch));
	std::vector<float> out(kTotal);
	for (int at = 0; at < kTotal; at += fmx::kMaxHost) {
		v.renderMono(out.data() + at, fmx::kMaxHost);
	}
	return out;
}

fs::Settings basicMix() {
	fs::Settings s;
	s.sine = 0.5f;
	s.saw = 0.7f;
	s.coarse = 7.0f;
	s.fine = 13.0f;
	s.pitchOct = 1;
	s.pitchSemi = -5;
	s.level = 0.6f;
	s.phase = 0.25f;
	return s;
}

} // namespace

TEST_CASE("fm source: each kind adds exactly the voice's slot, bit for bit, however the host cuts its blocks") {
	const std::array<fs::Settings, 3> kinds = [] {
		std::array<fs::Settings, 3> k;
		k[0] = basicMix();
		k[1].kind = 1;
		k[1].color = 0.4f;
		k[1].level = 0.8f;
		k[2].kind = 2;
		k[2].octave = 2;
		k[2].level = 0.9f;
		return k;
	}();
	for (const fs::Settings& s : kinds) {
		const std::vector<float> want = reference(s, 57.0f, 3);
		REQUIRE(std::any_of(want.begin(), want.end(), [](float v) { return v != 0.0f; }));
		for (const int cut : { 1, 3, 4, 7, 64, 100, 4096 }) {
			CAPTURE(s.kind);
			CAPTURE(cut);
			Instance d;
			d.setRow(s);
			d.note(57.0f, 3);
			std::vector<float> left(kTotal, 0.0f), right(kTotal, 0.0f);
			d.render(left, right, cut);
			{
				const auto m = std::mismatch(left.begin(), left.end(), want.begin());
				const long at = m.first == left.end() ? -1 : static_cast<long>(m.first - left.begin());
				CAPTURE(at);
				CAPTURE(at < 0 ? 0.0f : left[static_cast<size_t>(at)]);
				CAPTURE(at < 0 ? 0.0f : want[static_cast<size_t>(at)]);
				CHECK(at < 0);
			}
			CHECK(std::memcmp(left.data(), want.data(), want.size() * sizeof(float)) == 0);
			// BOTH EARS ALIKE.
			CHECK(std::memcmp(right.data(), want.data(), want.size() * sizeof(float)) == 0);
		}
	}
}

TEST_CASE("fm source: it ADDS to what passes, and switched off leaves the buffer as it found it") {
	const fs::Settings s = basicMix();
	const std::vector<float> want = reference(s, 64.0f, 0);
	Instance d;
	d.setRow(s);
	d.note(64.0f);
	std::vector<float> left(kTotal, 0.25f), right(kTotal, -0.5f);
	d.render(left, right, 64);
	for (int i = 0; i < kTotal; ++i) {
		CAPTURE(i);
		CAPTURE(want[static_cast<size_t>(i)]);
		const float expectLeft = 0.25f + want[static_cast<size_t>(i)];
		REQUIRE(left[static_cast<size_t>(i)] == expectLeft);
		REQUIRE(right[static_cast<size_t>(i)] == -0.5f + want[static_cast<size_t>(i)]);
	}
	fs::Settings off = s;
	off.enabled = false;
	Instance e;
	e.setRow(off);
	e.note(64.0f);
	std::vector<float> l2(kTotal, 0.125f), r2(kTotal, 0.125f);
	e.render(l2, r2, 64);
	CHECK(std::all_of(l2.begin(), l2.end(), [](float v) { return v == 0.125f; }));
	CHECK(std::all_of(r2.begin(), r2.end(), [](float v) { return v == 0.125f; }));
}

TEST_CASE("fm source: the mono road is the left ear, and a new note starts from its own phase") {
	const fs::Settings s = basicMix();
	Instance stereo;
	stereo.setRow(s);
	stereo.note(60.0f);
	std::vector<float> l(kTotal, 0.0f), r(kTotal, 0.0f);
	stereo.render(l, r, 64);
	Instance mono;
	mono.setRow(s);
	mono.note(60.0f);
	std::vector<float> m(kTotal, 0.0f);
	for (int at = 0; at < kTotal; at += 64) {
		fs::kAudioOps.processMono(mono.storage, m.data() + at, 64);
	}
	CHECK(std::memcmp(l.data(), m.data(), m.size() * sizeof(float)) == 0);
	// A SECOND NOTE ON THE SAME INSTANCE (a reset) plays the first note's samples again.
	stereo.note(60.0f);
	std::vector<float> l2(kTotal, 0.0f), r2(kTotal, 0.0f);
	stereo.render(l2, r2, 100);
	CHECK(std::memcmp(l.data(), l2.data(), l.size() * sizeof(float)) == 0);
}

TEST_CASE("fm source: octaves, semitones, Coarse and Fine add: the pitch heard is the note times 2^((12 oct + semi + coarse + fine/100) / 12), and each new control alone moves it by its own amount") {
	// A SINE, measured by its zero crossings (first to last, interpolated): the frequency, independent of the voice kernel's own arithmetic.
	const auto heard = [](int oct, int semi, float coarse, float fine) {
		fs::Settings s;
		s.pitchOct = oct;
		s.pitchSemi = semi;
		s.coarse = coarse;
		s.fine = fine;
		Instance inst;
		inst.setRow(s);
		inst.note(57.0f); // 220 Hz
		const int total = 24000; // a long window: the lowest case (55 Hz) still has many cycles
		std::vector<float> l(static_cast<size_t>(total), 0.0f), r(static_cast<size_t>(total), 0.0f);
		inst.render(l, r, 256);
		double first = -1.0;
		double last = -1.0;
		int count = 0;
		for (int i = 600; i + 1 < total; ++i) {
			if (l[static_cast<size_t>(i)] < 0.0f && l[static_cast<size_t>(i + 1)] >= 0.0f) {
				const double at = i + static_cast<double>(-l[static_cast<size_t>(i)]) / static_cast<double>(l[static_cast<size_t>(i + 1)] - l[static_cast<size_t>(i)]);
				if (count++ == 0) {
					first = at;
				}
				last = at;
			}
		}
		REQUIRE(count > 6);
		return static_cast<double>(count - 1) / (last - first) * kRate;
	};
	const double base = heard(0, 0, 0.0f, 0.0f);
	CHECK(base == doctest::Approx(220.0).epsilon(0.01));
	struct Case { int oct; int semi; float coarse; float fine; };
	for (const Case c : { Case { 1, 0, 0.0f, 0.0f }, Case { 0, 7, 0.0f, 0.0f }, Case { -2, 0, 0.0f, 0.0f }, Case { 0, -12, 0.0f, 0.0f }, Case { 1, 7, 0.5f, 50.0f }, Case { 2, -5, 3.0f, -20.0f } }) {
		const double semitones = 12.0 * c.oct + c.semi + c.coarse + c.fine / 100.0;
		CAPTURE(c.oct);
		CAPTURE(c.semi);
		CAPTURE(c.coarse);
		CAPTURE(c.fine);
		CHECK(heard(c.oct, c.semi, c.coarse, c.fine) == doctest::Approx(220.0 * std::exp2(semitones / 12.0)).epsilon(0.01));
	}
	// THE RANGE: the new controls are whole numbers, appended at the table's end, and each is a modulation destination.
	const auto& oct = fs::kParamDescs[static_cast<size_t>(fs::Param::PitchOct)];
	const auto& semi = fs::kParamDescs[static_cast<size_t>(fs::Param::PitchSemi)];
	CHECK(oct.stepped);
	CHECK(semi.stepped);
	CHECK(oct.modulatable);
	CHECK(semi.modulatable);
	CHECK(oct.min == -4.0);
	CHECK(oct.max == 4.0);
	CHECK(semi.min == -12.0);
	CHECK(semi.max == 12.0);
	CHECK(static_cast<size_t>(fs::Param::PitchSemi) + 1 == static_cast<size_t>(fs::Param::Warp1Type));
}

TEST_CASE("fm source: the row decodes to the descriptor's defaults, round-trips, and clamps what is out of range") {
	const fs::Settings defaults = fs::stateOf(fs::Row {}, 0);
	CHECK(defaults == fs::Settings {});
	for (size_t i = 0; i < fs::kParamDescs[0].min + std::size(fs::kParamDescs); ++i) {
		const fs::Row row = fs::rowOf(fs::Settings {});
		CHECK(row[i] == doctest::Approx(static_cast<float>(fs::kParamDescs[i].def)));
	}
	const fs::Settings s = basicMix();
	CHECK(fs::stateOf(fs::rowOf(s), fs::rowOf(s).size()) == s);
	fs::Row wild = fs::rowOf(s);
	wild[static_cast<size_t>(fs::Param::Level)] = 9.0f;
	wild[static_cast<size_t>(fs::Param::Coarse)] = -1000.0f;
	wild[static_cast<size_t>(fs::Param::Kind)] = 7.0f;
	wild[static_cast<size_t>(fs::Param::Fine)] = std::nanf("");
	const fs::Settings clamped = fs::stateOf(wild, wild.size());
	CHECK(clamped.level == 1.0f);
	CHECK(clamped.coarse == -48.0f);
	CHECK(clamped.kind == 2);
	CHECK(clamped.fine == 0.0f);
}

TEST_CASE("fm source: at Level 0 nothing is added, and the output reaches exact zero soon after the level's ramp") {
	const fs::Settings s = basicMix();
	Instance d;
	d.setRow(s);
	d.note(60.0f);
	std::vector<float> l(2048, 0.0f), r(2048, 0.0f);
	d.render(l, r, 256);
	fs::Settings quiet = s;
	quiet.level = 0.0f;
	d.setRow(quiet);
	std::vector<float> l2(65536, 0.0f), r2(65536, 0.0f);
	d.render(l2, r2, 256);
	int last = -1;
	for (int i = 0; i < 65536; ++i) {
		if (l2[static_cast<size_t>(i)] != 0.0f) {
			last = i;
		}
	}
	CAPTURE(last);
	CHECK(last < feathers::fmx::kRampMaxHost + 512); // the ramp (the longest, after a rest) and the decimator's tail
}

TEST_CASE("fm source: warp slots become the voice's routes: PM, AM and RM from a LATER oscillator fill the cell the old knobs filled, to the bit; two warps on one cell add; a source at or before the receiver does nothing") {
	const auto cell = [](const fmx::Controls& c, int to, int from) -> const fmx::Route& { return c.route[static_cast<size_t>(fmx::routeIndex(to, from))]; };
	// THE TYPE TABLE: Off, then the three routes, each with its own full scale, named once.
	REQUIRE(fs::kWarpTypeCount == 4);
	CHECK(std::string(fs::kWarpTypes[1].name) == "PM");
	CHECK(fs::kWarpTypes[1].fullScale == 4.0f);
	CHECK(fs::kWarpTypes[2].fullScale == 1.0f);
	CHECK(fs::kWarpTypes[3].fullScale == 1.0f);
	// DEFAULTS: no warps, input Normal, and every descriptor is where the row says.
	const fs::Settings defaults = fs::stateOf(fs::Row {}, 0);
	for (const fs::Warp& w : defaults.warp) {
		CHECK(w.type == 0);
		CHECK(w.amount == 0.0f);
		CHECK(w.in == fs::kWarpSourceNormal);
		CHECK(w.var == 0.0f);
	}
	for (size_t w = 0; w < fs::kWarpSlots; ++w) {
		const size_t at = static_cast<size_t>(fs::Param::Warp1Type) + 4 * w;
		CHECK(fs::kParamDescs[at].stepped);
		CHECK(!fs::kParamDescs[at].modulatable);
		CHECK(!fs::kParamDescs[at + 1].stepped);
		CHECK(fs::kParamDescs[at + 1].modulatable);
		CHECK(fs::kParamDescs[at + 2].stepped);
		CHECK(!fs::kParamDescs[at + 2].modulatable);
	}
	// A ROW ROUND-TRIPS.
	fs::Settings s;
	const int laneB = fs::kWarpSourceLaneA + 1, laneC = fs::kWarpSourceLaneA + 2, laneD = fs::kWarpSourceLaneA + 3;
	s.warp[0] = { 1, 0.15f, laneC };
	s.warp[1] = { 3, 0.5f, laneD };
	CHECK(fs::stateOf(fs::rowOf(s), fs::rowOf(s).size()) == s);
	// A: PM from C at amount 0.15 (index 0.6 cycles, to the bit as 0.6f), RM from D at 0.5.
	fmx::Controls c;
	fs::addWarpRoutes(c, 0, s);
	CHECK(cell(c, 0, 2).fm == 0.6f);
	CHECK(cell(c, 0, 3).ring == 0.5f);
	CHECK(cell(c, 0, 1) == fmx::Route {});
	// B takes C and D too, but this row's sources (C, D) are LATER than B: it fills B's cells.
	fmx::Controls cb;
	fs::addWarpRoutes(cb, 1, s);
	CHECK(cell(cb, 1, 2).fm == 0.6f);
	CHECK(cell(cb, 1, 3).ring == 0.5f);
	// A SOURCE AT OR BEFORE THE RECEIVER DOES NOTHING: C listening to C, D listening to anything, and C listening to B.
	fmx::Controls cc;
	fs::addWarpRoutes(cc, 2, s);
	CHECK(cell(cc, 2, 3).ring == 0.5f);
	for (int i = 0; i < fmx::kRoutes; ++i) {
		CHECK(cc.route[static_cast<size_t>(i)].fm == 0.0f);
	}
	fmx::Controls cd;
	fs::addWarpRoutes(cd, 3, s);
	for (const fmx::Route& r : cd.route) {
		CHECK(r == fmx::Route {});
	}
	// TWO WARPS ON ONE CELL ADD (PM from B twice: 0.25 + 0.25 of 4 cycles = 2).
	fs::Settings twice;
	twice.warp[0] = { 1, 0.25f, laneB };
	twice.warp[1] = { 1, 0.25f, fs::kWarpSourceNormal }; // Normal from A is B: the same cell
	fmx::Controls ct;
	fs::addWarpRoutes(ct, 0, twice);
	CHECK(cell(ct, 0, 1).fm == 2.0f);
	// OFF IS NOTHING, however much amount it holds.
	fs::Settings off;
	off.warp[0] = { 0, 1.0f, laneB };
	// NORMAL IS THE NEXT LANE, NONE IS NOTHING, AND D HAS NO NORMAL.
	for (int lane = 0; lane < 4; ++lane) {
		CHECK(fs::warpSourceLane({ 1, 1.0f, fs::kWarpSourceNormal }, static_cast<size_t>(lane)) == (lane < 3 ? lane + 1 : -1));
		CHECK(fs::warpSourceLane({ 1, 1.0f, fs::kWarpSourceNone }, static_cast<size_t>(lane)) == -1);
	}
	fmx::Controls co;
	fs::addWarpRoutes(co, 0, off);
	CHECK(cell(co, 0, 1) == fmx::Route {});
}