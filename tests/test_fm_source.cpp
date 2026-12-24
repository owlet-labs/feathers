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

#include "dsp/fm_edge_warps.h"
#include "dsp/fm_voice.h"
#include "dsp/halfband.h"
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
	CHECK(clamped.kind == static_cast<int>(fs::Kind::Sample)); // the last kind
	CHECK(clamped.kind == static_cast<int>(fs::Kind::kCount) - 1);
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
	// THE TYPE TABLE: Off, then the three routes, each with its own full scale, named once. The table grew past them (the phase warps follow), so what is pinned is the ROUTE types: exactly three, in places 1 to 3.
	REQUIRE(fs::kWarpTypeCount >= 4);
	int routeTypes = 0;
	for (int t = 0; t < fs::kWarpTypeCount; ++t) {
		const fs::WarpRoute r = fs::kWarpTypes[t].route;
		routeTypes += (r == fs::WarpRoute::Pm || r == fs::WarpRoute::Am || r == fs::WarpRoute::Ring) ? 1 : 0;
	}
	CHECK(routeTypes == 3);
	CHECK(fs::kWarpTypes[0].route == fs::WarpRoute::None);
	CHECK(fs::kWarpTypes[1].route == fs::WarpRoute::Pm);
	CHECK(fs::kWarpTypes[2].route == fs::WarpRoute::Am);
	CHECK(fs::kWarpTypes[3].route == fs::WarpRoute::Ring);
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
// ---------------------------------------------------------------------------------------------------------------------------------------------------------------------
// A SENDER FROM OUTSIDE THE KERNEL, through the grouped voice: its host-rate signal is upsampled by the receiver and run ahead by up to three samples.
namespace {

constexpr int kExtTotal = 2048;

/// A takes FM from B at `index`; B is the caller's, C and D Off.
fmx::Controls senderPatch(float index, float phaseTurns = 0.0f) {
	fmx::Controls c;
	c.slot[0].phaseTurns = phaseTurns;
	for (size_t i = 1; i < 4; ++i) {
		c.slot[i].kind = i == 1 ? fmx::Kind::Basic : fmx::Kind::Off; // B is the caller's, but not Off: the routes from an Off slot are dropped
		c.slot[i].level = 0.0f;
	}
	c.route[0].fm = index;
	return c;
}

/// The sender's host-rate signal at host sample `k`: a sine of `hz`, `amp`.
float senderAt(long k, double hz, float amp) {
	return amp * static_cast<float>(std::sin(2.0 * 3.14159265358979323846 * hz * static_cast<double>(k) / kRate));
}

/// THE GROUPED VOICE with B from outside, host cuts of `cut`; `produce` is asked in groups, and counts what it was asked for.
std::vector<float> renderStaged(const fmx::Controls& c, int cut, double senderHz, float amp, long* asked = nullptr) {
	fs::GroupedVoice g;
	g.begin(c, kRate, 480.0, 7);
	std::vector<float> out(kExtTotal, 0.0f);
	long next = 0;
	for (int at = 0; at < kExtTotal; at += cut) {
		const int n = std::min(cut, kExtTotal - at);
		g.renderStagedAdd(out.data() + at, nullptr, n, false, 2, [&](int slot, int count, float* host) {
			CHECK(slot == 1);
			CHECK(count % 4 == 0);
			for (int k = 0; k < count; ++k) {
				host[k] = senderAt(next++, senderHz, amp);
			}
		});
	}
	if (asked != nullptr) {
		*asked = next;
	}
	return out;
}

/// THE RESTATEMENT, by another road: the whole host signal through the three interpolators of the receiver (written out here), then the kernel called in whole groups of 32.
std::vector<float> restated(const fmx::Controls& c, double senderHz, float amp) {
	std::vector<float> host(kExtTotal), up(4 * kExtTotal);
	for (int k = 0; k < kExtTotal; ++k) {
		host[static_cast<size_t>(k)] = senderAt(k, senderHz, amp);
	}
	feathers::HalfbandInterpolator2x<feathers::kHalfbandStage2Coefs> steep(feathers::kHalfbandStage2);
	feathers::HalfbandInterpolator2x<feathers::kHalfbandStage1Coefs> wideA(feathers::kHalfbandStage1), wideB(feathers::kHalfbandStage1);
	for (int k = 0; k < kExtTotal; ++k) {
		float a = 0.0f, b = 0.0f;
		steep.process(host[static_cast<size_t>(k)], a, b);
		wideA.process(a, up[static_cast<size_t>(4 * k)], up[static_cast<size_t>(4 * k + 1)]);
		wideB.process(b, up[static_cast<size_t>(4 * k + 2)], up[static_cast<size_t>(4 * k + 3)]);
	}
	fmx::Voice v;
	v.setSampleRate(kRate);
	v.reset();
	v.setControls(c);
	v.noteOn(480.0, 7);
	v.setExternalSenders(2);
	std::vector<float> out(kExtTotal, 0.0f);
	for (int at = 0; at < kExtTotal; at += 32) {
		REQUIRE(v.beginCall(out.data() + at, nullptr, 32, false, false));
		v.setExternal(1, up.data() + 4 * at);
		v.renderSlots(fmx::kSlots - 1, 0);
		v.endCall();
	}
	return out;
}

} // namespace

TEST_CASE("fm source: a sender from outside is upsampled by the receiver, ahead by up to three samples, and the result is the restated chain's, bit for bit, whatever the host cuts") {
	const fmx::Controls c = senderPatch(0.05f);
	const std::vector<float> want = restated(c, 150.0, 0.4f);
	REQUIRE(std::any_of(want.begin() + 512, want.end(), [](float v) { return std::abs(v) > 0.5f; }));
	for (const int cut : { 1, 7, 4, 100, 256 }) {
		CAPTURE(cut);
		long asked = 0;
		const std::vector<float> got = renderStaged(c, cut, 150.0, 0.4f, &asked);
		CHECK(got == want);
		// RUN AHEAD: the sender was asked for the host's samples rounded up to a group of four, never more, never fewer.
		CHECK(asked == ((static_cast<long>(kExtTotal) + 3) / 4) * 4);
	}
	// A cut that is not a multiple of four leaves the last group short: the sender is asked of up to three samples more than were heard.
	long asked = 0;
	std::vector<float> out(10, 0.0f);
	fs::GroupedVoice g;
	g.begin(c, kRate, 480.0, 7);
	g.renderStagedAdd(out.data(), nullptr, 10, false, 2, [&](int, int count, float*) { asked += count; });
	CHECK(asked == 12);
	// NON-VACUOUS: a hold in place of the upsampler is a different signal (the restated chain moves the output).
	fmx::Controls plain = c;
	plain.route[0].fm = 0.0f;
	CHECK(restated(plain, 150.0, 0.4f) != want);
}

TEST_CASE("fm source: with no sender from outside, the staged call is the plain one, bit for bit") {
	fmx::Controls c = senderPatch(0.0f);
	c.slot[1].kind = fmx::Kind::Basic;
	c.slot[1].coarseSemitones = static_cast<float>(12.0 * std::log2(3.0));
	c.route[0].fm = 0.4f;
	for (const int cut : { 1, 7, 64 }) {
		fs::GroupedVoice a, b;
		a.begin(c, kRate, 480.0, 7);
		b.begin(c, kRate, 480.0, 7);
		std::vector<float> x(kExtTotal, 0.0f), y(kExtTotal, 0.0f);
		for (int at = 0; at < kExtTotal; at += cut) {
			const int n = std::min(cut, kExtTotal - at);
			a.renderAdd(x.data() + at, nullptr, n, false);
			b.renderStagedAdd(y.data() + at, nullptr, n, false, 0, [&](int, int, float*) { FAIL("no sender"); });
		}
		CHECK(x == y);
		CHECK(std::any_of(x.begin() + 512, x.end(), [](float v) { return std::abs(v) > 0.3f; }));
	}
}

TEST_CASE("fm source: a constant from outside is a phase offset of I c cycles once the upsampler has settled") {
	const float index = 0.3f, level = 0.5f;
	const fmx::Controls c = senderPatch(index);
	fs::GroupedVoice g;
	g.begin(c, kRate, 480.0, 7);
	std::vector<float> got(kExtTotal, 0.0f);
	g.renderStagedAdd(got.data(), nullptr, kExtTotal, false, 2, [&](int, int count, float* host) { std::fill_n(host, count, level); });
	// The same voice with the offset as its start phase.
	fs::GroupedVoice h;
	h.begin(senderPatch(0.0f, index * level), kRate, 480.0, 7);
	std::vector<float> want(kExtTotal, 0.0f);
	h.renderAdd(want.data(), nullptr, kExtTotal, false);
	double worst = 0.0;
	for (int i = 1024; i < kExtTotal; ++i) {
		worst = std::max(worst, static_cast<double>(std::abs(got[static_cast<size_t>(i)] - want[static_cast<size_t>(i)])));
	}
	CHECK(worst < 2e-5);
	// NON-VACUOUS: no offset is a different signal.
	fs::GroupedVoice z;
	z.begin(senderPatch(0.0f), kRate, 480.0, 7);
	std::vector<float> none(kExtTotal, 0.0f);
	z.renderAdd(none.data(), nullptr, kExtTotal, false);
	double moved = 0.0;
	for (int i = 1024; i < kExtTotal; ++i) {
		moved = std::max(moved, static_cast<double>(std::abs(got[static_cast<size_t>(i)] - none[static_cast<size_t>(i)])));
	}
	CHECK(moved > 0.3);
}

TEST_CASE("fm source: the grouped voice reports the slope bound of the sender it was given") {
	const fmx::Controls c = senderPatch(0.3f);
	fs::GroupedVoice g;
	g.begin(c, kRate, 480.0, 7);
	std::vector<float> out(64, 0.0f);
	// A square at the host's Nyquist is not what comes out of the upsampler, so the value asserted is restated by the same chain: the largest step of the upsampled signal over the last group.
	std::vector<float> host(64);
	for (int k = 0; k < 64; ++k) {
		host[static_cast<size_t>(k)] = (k % 2 == 0) ? 0.25f : -0.25f;
	}
	int at = 0;
	g.renderStagedAdd(out.data(), nullptr, 64, false, 2, [&](int, int count, float* h) {
		std::copy_n(host.begin() + at, count, h);
		at += count;
	});
	feathers::HalfbandInterpolator2x<feathers::kHalfbandStage2Coefs> steep(feathers::kHalfbandStage2);
	feathers::HalfbandInterpolator2x<feathers::kHalfbandStage1Coefs> wideA(feathers::kHalfbandStage1), wideB(feathers::kHalfbandStage1);
	std::vector<float> up(4 * 64);
	for (int k = 0; k < 64; ++k) {
		float a = 0.0f, b = 0.0f;
		steep.process(host[static_cast<size_t>(k)], a, b);
		wideA.process(a, up[static_cast<size_t>(4 * k)], up[static_cast<size_t>(4 * k + 1)]);
		wideB.process(b, up[static_cast<size_t>(4 * k + 2)], up[static_cast<size_t>(4 * k + 3)]);
	}
	// The last call was samples 32..63, the second window: the bound in force is the FIRST window's largest step (from silence), whole.
	float worst = 0.0f;
	for (size_t j = 0; j < 4 * 32; ++j) {
		worst = std::max(worst, std::abs(up[j] - (j == 0 ? 0.0f : up[j - 1])));
	}
	CHECK(g.externalSlopeForTest(1) == worst);
	CHECK(worst > 0.01f);
	CHECK(g.deviationForTest(0) == doctest::Approx(static_cast<double>(0.3f) * static_cast<double>(worst) * 192000.0).epsilon(1e-9));
}

TEST_CASE("fm source: a sender whose slope grows across the 70 kHz threshold sounds the same bit for bit whatever the host cuts, because the slope bound is the voice's own window's") {
	// A 12 kHz sender whose amplitude ramps 0 to 1 over the run, at index 2: its deviation passes 70 kHz about halfway, so the index scale and the mip both change mid-run.
	const fmx::Controls c = senderPatch(2.0f);
	const auto run = [&](int cut, float* firstScale, float* lastScale) {
		fs::GroupedVoice g;
		g.begin(c, kRate, 480.0, 7);
		std::vector<float> out(kExtTotal, 0.0f);
		long next = 0;
		for (int at = 0; at < kExtTotal; at += cut) {
			const int n = std::min(cut, kExtTotal - at);
			g.renderStagedAdd(out.data() + at, nullptr, n, false, 2, [&](int, int count, float* host) {
				for (int k = 0; k < count; ++k, ++next) {
					host[k] = senderAt(next, 12000.0, static_cast<float>(next) / static_cast<float>(kExtTotal));
				}
			});
			if (at == 256 && firstScale != nullptr) {
				*firstScale = g.fmScaleForTest(0);
			}
		}
		*lastScale = g.fmScaleForTest(0);
		return out;
	};
	float early = 0.0f, late = 0.0f, ignore = 0.0f;
	const std::vector<float> want = run(256, &early, &late);
	// THE THRESHOLD IS CROSSED: the scale was 1 early and is well under 1 at the end (so the cases below compare a run where the bound mattered).
	CHECK(early == 1.0f);
	CHECK(late < 0.8f);
	for (const int cut : { 1, 7, 100, 4 }) {
		CAPTURE(cut);
		float l = 0.0f;
		CHECK(run(cut, nullptr, &l) == want);
		CHECK(l == late);
	}
	(void)ignore;
}


TEST_CASE("fm source: the harmonic ratio is a pitch offset of 12 log2(num / den) semitones, summed in double: 1 over 1 adds exactly nothing, 2 over 1 is the octave, 3 over 2 and 2 over 3 are the exact fifth up and down, and a row carries it") {
	fs::Settings plain;
	const fmx::SlotControls base = fs::slotControlsOf(plain);
	fs::Settings s = plain;
	s.ratioNum = 7;
	s.ratioDen = 7;
	CHECK(fs::slotControlsOf(s).coarseSemitones == base.coarseSemitones); // equal numbers add exactly 0, to the bit
	s.ratioNum = 2;
	s.ratioDen = 1;
	fs::Settings octave = plain;
	octave.pitchSemi = 12;
	CHECK(fs::slotControlsOf(s).coarseSemitones == fs::slotControlsOf(octave).coarseSemitones);
	// THE FREQUENCY RATIO THE VOICE FORMS FROM THE OFFSET (exp2(offset / 12), as fm_voice.cpp does): num / den to a part in 1e7 (the offset is stored as a float).
	for (const auto& [n, d] : std::array<std::pair<int, int>, 5> { { { 3, 2 }, { 2, 3 }, { 32, 1 }, { 1, 32 }, { 31, 17 } } }) {
		CAPTURE(n);
		CAPTURE(d);
		s.ratioNum = n;
		s.ratioDen = d;
		const double heard = std::exp2(static_cast<double>(fs::slotControlsOf(s).coarseSemitones) / 12.0);
		CHECK(std::abs(heard / (static_cast<double>(n) / d) - 1.0) < 2.0e-7);
	}
	// IT ADDS TO THE OTHER OFFSETS, and fine stays its own cents.
	s.ratioNum = 3;
	s.ratioDen = 2;
	s.pitchOct = 1;
	s.coarse = 3.0f;
	s.fine = 10.0f;
	const fmx::SlotControls c = fs::slotControlsOf(s);
	CHECK(std::abs(static_cast<double>(c.coarseSemitones) - (12.0 + 3.0 + 12.0 * std::log2(1.5))) < 1.0e-5);
	CHECK(c.fineCents == 10.0f);
	// THE ROW: stored by key, restored clamped into 1..32, and absent fields read as 1.
	const fs::Row row = fs::rowOf(s);
	const fs::Settings back = fs::stateOf(row, row.size());
	CHECK(back.ratioNum == 3);
	CHECK(back.ratioDen == 2);
	fs::Row wild = row;
	wild[static_cast<size_t>(fs::Param::RatioNum)] = 99.0f;
	wild[static_cast<size_t>(fs::Param::RatioDen)] = -4.0f;
	const fs::Settings clamped = fs::stateOf(wild, wild.size());
	CHECK(clamped.ratioNum == 32);
	CHECK(clamped.ratioDen == 1);
	const fs::Settings old = fs::stateOf(row, static_cast<size_t>(fs::Param::RatioNum)); // a row written before the ratio existed
	CHECK(old.ratioNum == 1);
	CHECK(old.ratioDen == 1);
}


TEST_CASE("fm source: the oscillator's own stack reaches the voice as its parts, detune cents and spread; the default is one part, and a row carries it clamped (old rows read the defaults)") {
	fs::Settings plain;
	const fmx::SlotControls base = fs::slotControlsOf(plain);
	CHECK(base.parts == 1);
	CHECK(base.spread == 0.0f);
	fs::Settings s = plain;
	s.stackCount = 5;
	s.stackDetune = 23.5f;
	s.stackSpread = 0.4f;
	const fmx::SlotControls c = fs::slotControlsOf(s);
	CHECK(c.parts == 5);
	CHECK(c.detuneCents == 23.5f);
	CHECK(c.spread == 0.4f);
	CHECK(c.coarseSemitones == base.coarseSemitones); // the stack leaves the slot's own pitch alone
	const fs::Row row = fs::rowOf(s);
	const fs::Settings back = fs::stateOf(row, row.size());
	CHECK(back.stackCount == 5);
	CHECK(back.stackDetune == 23.5f);
	CHECK(back.stackSpread == 0.4f);
	fs::Row wild = row;
	wild[static_cast<size_t>(fs::Param::StackCount)] = 99.0f;
	wild[static_cast<size_t>(fs::Param::StackDetune)] = 500.0f;
	wild[static_cast<size_t>(fs::Param::StackSpread)] = -3.0f;
	const fs::Settings clamped = fs::stateOf(wild, wild.size());
	CHECK(clamped.stackCount == 8);
	CHECK(clamped.stackDetune == 50.0f);
	CHECK(clamped.stackSpread == 0.0f);
	const fs::Settings old = fs::stateOf(row, static_cast<size_t>(fs::Param::StackCount)); // a row written before the stack existed
	CHECK(old.stackCount == 1);
	CHECK(old.stackDetune == 10.0f);
	CHECK(old.stackSpread == 0.0f);
}

TEST_CASE("fm source: the Hard sync and Flip rows reach the voice as the edge kinds, and the picture's reading of them is their definition: sync restarts a read 1 + 7a times faster, flip inverts the sign from 1 - a, amount 0 is nothing") {
	const auto rowOf = [](const char* name) {
		for (int i = 0; i < fs::kWarpTypeCount; ++i) {
			if (std::string(fs::kWarpTypes[i].name) == name) {
				return i;
			}
		}
		return -1;
	};
	const int sync = rowOf("Hard sync"), flip = rowOf("Flip");
	REQUIRE(sync > 0);
	REQUIRE(flip > 0);
	CHECK(fs::kWarpTypes[sync].route == fs::WarpRoute::Phase);
	CHECK(fs::kWarpTypes[flip].route == fs::WarpRoute::Phase);
	// THE ROWS ARE THE KERNEL'S EDGE KINDS (fm_edge_warps.h), through a row's slot controls.
	fs::Settings s;
	s.warp[0] = { sync, 0.5f, 0, 0.0f };
	s.warp[1] = { flip, 0.25f, 0, 0.0f };
	const fmx::SlotControls c = fs::slotControlsOf(s);
	CHECK(c.warp[0].type == feathers::fmedge::kSync);
	CHECK(c.warp[1].type == feathers::fmedge::kFlip);
	CHECK(feathers::fmedge::isEdge(c.warp[0].type));
	CHECK(!feathers::fmedge::isEdge(feathers::fmwarp::PhaseWarp::Bend));
	// AMOUNT 0 IS NO WARP, to the bit.
	for (const int row : { sync, flip }) {
		fs::Settings none;
		none.warp[0] = { row, 0.0f, 0, 0.0f };
		CHECK(feathers::fmwarp::prepare(fs::phaseWarpOf(none.warp[0]), 0.0f, 0.0f) == feathers::fmwarp::Prepared {});
	}
	// THE PICTURE'S READING, restated: sync at a = 0.5 reads frac(4.5 p); flip at a = 0.25 turns the sign over from 0.75 and does not move the read.
	const auto syncAt = feathers::fmwarp::prepare(feathers::fmwarp::PhaseWarp::Sync, 0.5f, 0.0f);
	const auto flipAt = feathers::fmwarp::prepare(feathers::fmwarp::PhaseWarp::Flip, 0.25f, 0.0f);
	for (const double p : { 0.0, 0.1, 0.3, 0.5, 0.77, 0.999 }) {
		CAPTURE(p);
		// (apply is the identity for an edge: the voice does the edge itself, so a double application cannot happen; `applyAll` is the picture's reading.)
		CHECK(feathers::fmwarp::apply(syncAt, p).phase == p);
		CHECK(feathers::fmwarp::apply(flipAt, p).gain == 1.0f);
		const auto a = feathers::fmedge::applyAll({ syncAt, feathers::fmwarp::Prepared {} }, p);
		CHECK(std::abs(a.phase - (4.5 * p - std::floor(4.5 * p))) < 1.0e-12);
		CHECK(a.gain == 1.0f);
		const auto b = feathers::fmedge::applyAll({ flipAt, feathers::fmwarp::Prepared {} }, p);
		CHECK(b.phase == p);
		CHECK(b.gain == (p >= 0.75 ? -1.0f : 1.0f));
	}
}

TEST_CASE("fm source: in the rack a shaping warp bends the oscillator's own read: a Bend and a Flip render as the restated definition says, and amount 0 is the plain sine") {
	// THE RESTATEMENT, apart from the kernel: Bend with amount a reads the sine at 0.5 + 0.5 sign(x) |x| / (|x| + (1 - |x|) g) with x = 2p - 1 and g = 2^(3a); Flip turns the sign over for the last a of the cycle.
	const auto bend = [](double p, double a) {
		const double g = std::exp2(3.0 * a), x = 2.0 * p - 1.0, ax = std::abs(x);
		const double y = ax / (ax + (1.0 - ax) * g);
		return 0.5 + 0.5 * std::copysign(y, x);
	};
	const auto warpIndex = [](const char* name) {
		for (int i = 0; i < fs::kWarpTypeCount; ++i) {
			if (std::string(fs::kWarpTypes[i].name) == name) {
				return i;
			}
		}
		return -1;
	};
	const int bendRow = warpIndex("Bend"), flipRow = warpIndex("Flip");
	REQUIRE(bendRow > 0);
	REQUIRE(flipRow > 0);
	constexpr float kPitch = 45.0f; // 110 Hz: a cycle is 436 samples, so the voice's own band limiting touches only the kinks
	const double hz = hzOf(kPitch);
	const auto render = [&](const fs::Settings& s) {
		Instance inst;
		inst.setRow(s);
		inst.note(kPitch);
		std::vector<float> left(kTotal, 0.0f), right(kTotal, 0.0f);
		inst.render(left, right, 256);
		return left;
	};
	// THE ERROR OF A RENDER AGAINST `expect(p)` (the read's value at the note's phase p), the best of a few samples of delay (the voice's band-limiting filter), over the steady part.
	const auto error = [&](const std::vector<float>& got, const auto& expect, int& bestDelay, double edge = -1.0) {
		double best = 1.0e9;
		for (int delay = 0; delay < 8; ++delay) {
			double sum = 0.0;
			int n = 0;
			for (int i = 512; i < kTotal - 8; ++i) {
				const double p = std::fmod(static_cast<double>(i - delay) * hz / kRate, 1.0);
				if (edge >= 0.0 && std::abs(p - edge) < 0.012) {
					continue; // a jump of the read itself (the sign turning over) is band-limited by the voice: its few samples are not the question
				}
				const double d = static_cast<double>(got[static_cast<size_t>(i)]) - expect(p);
				sum += d * d;
				++n;
			}
			const double rms = std::sqrt(sum / n);
			if (rms < best) {
				best = rms;
				bestDelay = delay;
			}
		}
		return best;
	};
	fs::Settings plain;
	plain.level = 1.0f;
	int delay = 0;
	const std::vector<float> sine = render(plain);
	const auto sineOf = [](double p) { return std::sin(2.0 * 3.14159265358979323846 * p); };
	const double plainError = error(sine, sineOf, delay);
	CHECK(plainError < 0.01);
	// A BEND AT 0.5, in slot 1.
	fs::Settings bent = plain;
	bent.warp[0] = { bendRow, 0.5f, 0, 0.0f };
	const std::vector<float> bentOut = render(bent);
	const auto bentOf = [&](double p) { return sineOf(bend(p, 0.5)); };
	const double bentError = error(bentOut, bentOf, delay);
	INFO("bend error " << bentError << " plain " << plainError);
	CHECK(bentError < 0.05);
	// NOT VACUOUS: the bent render is far from the plain sine, and the plain restatement is far from the bent render.
	CHECK(error(bentOut, sineOf, delay) > 0.2);
	// AMOUNT 0 IS THE PLAIN SINE, to the bit.
	fs::Settings zero = plain;
	zero.warp[0] = { bendRow, 0.0f, 0, 0.0f };
	CHECK(render(zero) == sine);
	// A FLIP AT 0.25: the sine, its sign turned over for p >= 0.75.
	fs::Settings flipped = plain;
	flipped.warp[0] = { flipRow, 0.25f, 0, 0.0f };
	const std::vector<float> flipOut = render(flipped);
	const auto flipOf = [&](double p) { return sineOf(p) * (p >= 0.75 ? -1.0 : 1.0); };
	const double flipError = error(flipOut, flipOf, delay, 0.75);
	INFO("flip error " << flipError);
	CHECK(flipError < 0.05);
	CHECK(error(flipOut, sineOf, delay) > 0.2);
}

// THE SAMPLE KIND'S FILE, SAVED AS A POINTER: the body round-trips into a fresh instance, and an Oscillator with no sample saves the table's
// body alone (byte for byte what it saved before the Sample kind existed: nothing, with no table either).
#include "fx/wavetable/wavetable_user.h"
#include "fx/sampler/sample_file.h"
#include "sampler_fixture.h"

namespace {

std::vector<uint8_t> bodyOf(const void* storage) {
	std::vector<uint8_t> out;
	feathers::device::ByteSink sink { &out, [](void* ctx, const uint8_t* data, size_t bytes) {
		                                 auto* v = static_cast<std::vector<uint8_t>*>(ctx);
		                                 v->insert(v->end(), data, data + bytes);
	                                 } };
	REQUIRE(fs::kBodyOps.saveState(storage, sink));
	return out;
}

} // namespace

TEST_CASE("fm source: a sample loaded into an Oscillator is saved as a pointer and is back in a fresh instance, adopted and read; with no sample the body is the table's alone") {
	Instance a;
	CHECK(bodyOf(a.storage).empty()); // no table, no sample: no body, as before
	const std::string path = feathers::test::fixtureSamplePath();
	const fs::SampleLoad took = fs::loadSample(a.storage, path);
	REQUIRE_MESSAGE(took.ok, took.reason);
	CHECK(fs::hasSample(a.storage));
	CHECK(fs::sampleName(a.storage) == feathers::fx::sampler::displayName(path));
	const std::vector<uint8_t> body = bodyOf(a.storage);
	REQUIRE(body.size() > 12);
	Instance b;
	REQUIRE(fs::kBodyOps.loadState(b.storage, body.data(), body.size()));
	CHECK(fs::hasSample(b.storage));
	CHECK(fs::sampleName(b.storage) == fs::sampleName(a.storage));
	CHECK(fs::sampleUnavailableReason(b.storage).empty());
	CHECK(bodyOf(b.storage) == body); // the same pointer saved again
	// THE AUDIO THREAD'S VIEW: nothing until the drain adopts it, then the file's frames and rate.
	uint64_t serial = 1;
	CHECK_FALSE(fs::adoptedSample(b.storage, &serial).usable());
	CHECK(serial == 0);
	fs::adoptSample(b.storage);
	const feathers::fmx::SampleView v = fs::adoptedSample(b.storage, &serial);
	REQUIRE(v.usable());
	CHECK(serial != 0);
	CHECK(v.frames == static_cast<double>(feathers::test::kFixtureSampleFrames));
	CHECK(v.rate == 48000.0);
	CHECK(v.channels == 2);
	// A CLEARED SAMPLE SAVES THE TABLE'S BODY ALONE again: empty here.
	fs::clearSample(b.storage);
	CHECK(bodyOf(b.storage).empty());
	// A BODY SAVED BEFORE THE SAMPLE KIND (a bare table's) still loads, with no sample.
	Instance c;
	REQUIRE(fs::kBodyOps.loadState(c.storage, nullptr, 0));
	CHECK_FALSE(fs::hasSample(c.storage));
	// TRUNCATED BYTES WITH THE HEADER ARE REFUSED.
	Instance d;
	CHECK_FALSE(fs::kBodyOps.loadState(d.storage, body.data(), 10));
}

TEST_CASE("fm source: a Sample row reaches the voice as a Sample slot with the row's stack in Keyed and Fixed and one part in Raw, with no phase warp, its pitch a Basic slot's, its file and span from the Oscillator's own storage") {
	Instance a;
	REQUIRE(fs::loadSample(a.storage, feathers::test::fixtureSamplePath()).ok);
	fs::adoptSample(a.storage);
	fs::Settings s;
	s.kind = static_cast<int>(fs::Kind::Sample);
	s.coarse = 5.0f;
	s.stackCount = 4;
	s.stackDetune = 20.0f;
	s.stackSpread = 0.6f;
	s.warp[0].type = 4; // Bend: a phase warp, which a Sample does not take
	s.warp[0].amount = 0.7f;
	s.sampleRoot = 57;
	s.sampleStart = 0.25f;
	s.sampleEnd = 0.75f;
	s.sampleLoopMode = 1; // Forward
	const feathers::fmx::SlotControls c = fs::slotControlsOfOscillator(s, a.storage);
	CHECK(c.kind == feathers::fmx::Kind::Sample);
	// THE STACK: Keyed (the style the row holds) and Fixed carry the row's count, detune and spread; Raw plays one part with none, at the same stored stack.
	CHECK(c.parts == 4);
	CHECK(c.detuneCents == 20.0f);
	CHECK(c.spread == doctest::Approx(0.6f));
	fs::Settings fixed = s;
	fixed.samplePlayStyle = 1;
	const feathers::fmx::SlotControls cf = fs::slotControlsOfOscillator(fixed, a.storage);
	CHECK(cf.parts == 4);
	CHECK(cf.detuneCents == 20.0f);
	CHECK(cf.spread == doctest::Approx(0.6f));
	fs::Settings raw = s;
	raw.samplePlayStyle = 2;
	const feathers::fmx::SlotControls cr = fs::slotControlsOfOscillator(raw, a.storage);
	CHECK(cr.parts == 1);
	CHECK(cr.detuneCents == 0.0f);
	CHECK(cr.spread == 0.0f);
	CHECK(c.warp[0].type == feathers::fmwarp::PhaseWarp::None);
	CHECK(c.coarseSemitones == doctest::Approx(5.0f)); // the pitch as a Basic slot's
	fs::Settings basic = s;
	basic.kind = static_cast<int>(fs::Kind::Basic);
	CHECK(c.coarseSemitones == fs::slotControlsOf(basic).coarseSemitones);
	CHECK(c.sampleRootKey == 57.0f);
	CHECK(c.sampleLoopMode == feathers::fmx::SampleLoop::Forward);
	REQUIRE(c.sample.usable());
	const double frames = static_cast<double>(feathers::test::kFixtureSampleFrames);
	CHECK(c.sampleStart == doctest::Approx(0.25 * frames));
	CHECK(c.sampleEnd == doctest::Approx(0.75 * frames));
	CHECK(c.sampleSerial != 0);
	// WITHOUT THE STORAGE (an Oscillator outside an FM lane): a Sample slot with no audio, silent.
	CHECK_FALSE(fs::slotControlsOf(s).sample.usable());
}

TEST_CASE("fm source: the sample's length, its serial and the peaks of any span of it come from its own frames: whole, its largest peak is the file's; a half is no louder; none with no sample") {
	Instance a;
	CHECK(fs::sampleSeconds(a.storage) == 0.0);
	CHECK(fs::sampleSerial(a.storage) == 0u);
	CHECK(fs::samplePeaksSpan(a.storage, 0.0, 1.0, 64) == std::vector<float>(64, 0.0f)); // no sample: columns of nothing
	REQUIRE(fs::loadSample(a.storage, feathers::test::fixtureSamplePath()).ok);
	fs::adoptSample(a.storage);
	uint64_t serial = 0;
	const feathers::fmx::SampleView v = fs::adoptedSample(a.storage, &serial);
	REQUIRE(v.usable());
	CHECK(fs::sampleSeconds(a.storage) == doctest::Approx(v.frames / v.rate));
	CHECK(fs::sampleSerial(a.storage) == serial);
	CHECK(serial != 0u);
	const std::vector<float> whole = fs::samplePeaksSpan(a.storage, 0.0, 1.0, 256);
	REQUIRE(whole.size() == 256);
	const std::vector<float> buckets = fs::samplePeaks(a.storage);
	CHECK(*std::max_element(whole.begin(), whole.end()) == doctest::Approx(*std::max_element(buckets.begin(), buckets.end())));
	const std::vector<float> half = fs::samplePeaksSpan(a.storage, 0.0, 0.5, 256);
	CHECK(*std::max_element(half.begin(), half.end()) <= *std::max_element(whole.begin(), whole.end()) + 1.0e-6f);
	CHECK(*std::max_element(half.begin(), half.end()) > 0.0f); // not vacuous: the first half sounds
}

TEST_CASE("fm source: an Offset slides Start and End together by its shift, kept where the region lies inside the file: it never shortens the region; an End at or before Start is the file's end") {
	Instance a;
	REQUIRE(fs::loadSample(a.storage, feathers::test::fixtureSamplePath()).ok);
	fs::adoptSample(a.storage);
	const auto region = [&](float start, float end, float offset) {
		fs::Settings s;
		s.kind = static_cast<int>(fs::Kind::Sample);
		s.sampleStart = start;
		s.sampleEnd = end;
		s.sampleOffset = offset;
		const feathers::fmx::SlotControls c = fs::slotControlsOfOscillator(s, a.storage);
		const double frames = c.sample.frames;
		return std::pair { c.sampleStart / frames, c.sampleEnd / frames };
	};
	// NO OFFSET IS THE REGION AS IT WAS, bit for bit.
	CHECK(region(0.2f, 0.8f, 0.0f).first == doctest::Approx(0.2));
	CHECK(region(0.2f, 0.8f, 0.0f).second == doctest::Approx(0.8));
	// IN THE FILE: both ends move by the offset.
	CHECK(region(0.2f, 0.8f, 0.1f).first == doctest::Approx(0.3));
	CHECK(region(0.2f, 0.8f, 0.1f).second == doctest::Approx(0.9));
	CHECK(region(0.2f, 0.8f, -0.15f).first == doctest::Approx(0.05));
	// AT THE FILE'S ENDS THE SHIFT STOPS, the length kept: End reaches 1.0 and no further (Offset 0.5 asks for 0.5, 0.2 is all there is), Start reaches 0.
	CHECK(region(0.2f, 0.8f, 0.5f).first == doctest::Approx(0.4));
	CHECK(region(0.2f, 0.8f, 0.5f).second == doctest::Approx(1.0));
	CHECK(region(0.2f, 0.8f, -0.5f).first == doctest::Approx(0.0));
	CHECK(region(0.2f, 0.8f, -0.5f).second == doctest::Approx(0.6));
	// AN END AT OR BEFORE START IS THE FILE'S END: the region 0.5 .. 1.0 can only slide down, and does so with its end made explicit.
	CHECK(region(0.5f, 0.0f, 0.3f).first == doctest::Approx(0.5));
	CHECK(region(0.5f, 0.0f, -0.3f).first == doctest::Approx(0.2));
	CHECK(region(0.5f, 0.0f, -0.3f).second == doctest::Approx(0.7));
	// THE SHIFT FUNCTION, by its own restatement.
	CHECK(fs::sampleOffsetShift(0.2, 0.8, 0.5) == doctest::Approx(0.2));
	CHECK(fs::sampleOffsetShift(0.2, 0.8, -0.5) == doctest::Approx(-0.2));
	CHECK(fs::sampleOffsetShift(0.2, 0.8, 0.05) == doctest::Approx(0.05));
}

// THE SAMPLE KIND AND THE WARP SLOTS: a route reaches a Sample as it reaches a Basic slot; a phase warp stored on a Sample is inert and kept.
namespace {

fs::Settings withWarp(fs::Settings s, int type, float amount, int input) {
	s.warp[0] = { type, amount, input, 0.0f };
	return s;
}

double rowRms(const std::vector<float>& x) {
	double e = 0.0;
	for (float v : x) {
		e += static_cast<double>(v) * static_cast<double>(v);
	}
	return x.empty() ? 0.0 : std::sqrt(e / static_cast<double>(x.size()));
}

constexpr int kBendType = 4; // fm_warp.h's table: Off, PM, AM, RM, Bend, ...
constexpr int kPmType = 1;

/// A GROUPED VOICE RENDER of the slot a row makes (slot A, the rest Off), mono, 1024 samples in cuts of 37.
std::vector<float> renderRow(const fs::Settings& s) {
	fmx::Controls c;
	for (fmx::SlotControls& x : c.slot) {
		x = fs::offSlot();
	}
	c.slot[0] = fs::slotControlsOf(s);
	fs::GroupedVoice g;
	g.begin(c, kRate, 220.0, 5);
	std::vector<float> l(1024, 0.0f), r(1024, 0.0f);
	for (int at = 0; at < 1024; at += 37) {
		g.renderAdd(l.data() + at, r.data() + at, std::min(37, 1024 - at), false);
	}
	return l;
}

} // namespace

TEST_CASE("fm source: with no storage the Oscillator overload is the table-only call, for every kind, so a slot without its instance reads as it always did") {
	for (int kind = 0; kind < static_cast<int>(fs::Kind::kCount); ++kind) {
		CAPTURE(kind);
		fs::Settings s = withWarp(fs::Settings {}, kBendType, 0.4f, fs::kWarpSourceNormal);
		s.kind = kind;
		s.coarse = 3.0f;
		CHECK(fs::slotControlsOfOscillator(s, nullptr) == fs::slotControlsOf(s, nullptr));
	}
}

TEST_CASE("fm source: a phase warp stored on a Sample oscillator is inert to the voice and to the routes, and it is kept in the row") {
	fs::Settings s = withWarp(fs::Settings {}, kBendType, 0.8f, fs::kWarpSourceNormal);
	s.kind = static_cast<int>(fs::Kind::Sample);
	const fmx::SlotControls c = fs::slotControlsOf(s);
	CHECK(c.warp[0].type == feathers::fmwarp::PhaseWarp::None);
	CHECK(c.warp[1].type == feathers::fmwarp::PhaseWarp::None);
	for (size_t lane = 0; lane < 4; ++lane) {
		CAPTURE(lane);
		fmx::Controls routes;
		fs::addWarpRoutes(routes, lane, s);
		CHECK(routes.route == fmx::Controls {}.route); // no route made of it
	}
	// KEPT: the row says Bend still, at its amount.
	const fs::Settings back = fs::stateOf(fs::rowOf(s), fs::rowOf(s).size());
	CHECK(back.warp[0].type == kBendType);
	CHECK(back.warp[0].amount == doctest::Approx(0.8f));
}

TEST_CASE("fm source: Basic with Bend, then Sample, then Basic again renders bit for bit as Basic with Bend did") {
	fs::Settings basic = withWarp(fs::Settings {}, kBendType, 0.6f, fs::kWarpSourceNormal);
	basic.saw = 0.7f;
	const std::vector<float> before = renderRow(basic);
	fs::Row row = fs::rowOf(basic);
	row[static_cast<size_t>(fs::Param::Kind)] = static_cast<float>(fs::Kind::Sample);
	const fs::Settings asSample = fs::stateOf(row, row.size());
	CHECK(fs::slotControlsOf(asSample).warp[0].type == feathers::fmwarp::PhaseWarp::None); // inert while a Sample
	fs::Row again = fs::rowOf(asSample);
	again[static_cast<size_t>(fs::Param::Kind)] = static_cast<float>(fs::Kind::Basic);
	const fs::Settings backToBasic = fs::stateOf(again, again.size());
	CHECK(backToBasic == basic);
	CHECK(fs::slotControlsOf(backToBasic).warp[0].type == feathers::fmwarp::PhaseWarp::Bend); // the Bend is back
	CHECK(renderRow(backToBasic) == before);
	CHECK(rowRms(before) > 0.1); // not vacuous
}

TEST_CASE("fm source: a PM warp on a Sample oscillator makes the route a Basic oscillator's PM makes, at the same amount from the same lane, and the same pitch") {
	for (size_t lane = 0; lane < 3; ++lane) {
		CAPTURE(lane);
		fs::Settings basic = withWarp(fs::Settings {}, kPmType, 0.35f, fs::kWarpSourceNormal);
		basic.coarse = 4.0f;
		fs::Settings sample = basic;
		sample.kind = static_cast<int>(fs::Kind::Sample);
		fmx::Controls rb, rs;
		fs::addWarpRoutes(rb, lane, basic);
		fs::addWarpRoutes(rs, lane, sample);
		CHECK(rs.route == rb.route);
		const fmx::Route& made = rs.route[static_cast<size_t>(fmx::routeIndex(static_cast<int>(lane), static_cast<int>(lane) + 1))];
		CHECK(made.fm == doctest::Approx(0.35f * fs::kWarpTypes[kPmType].fullScale)); // the type's full scale at the amount
		CHECK(fs::slotControlsOf(sample).coarseSemitones == fs::slotControlsOf(basic).coarseSemitones);
	}
	// AND IN THE VOICE THE ROUTE MOVES A SAMPLE'S READ BY c PERIODS AS IT MOVES A BASIC SLOT BY c CYCLES: test_fm_voice's "sample slot: as a carrier, ..." (same inc, the same offset times the frames a cycle is).
}

TEST_CASE("fm source: an AM or an RM warp on a Sample oscillator makes the route a Basic oscillator's makes, at the same amount from the same lane") {
	for (const int type : { 2, 3 }) { // AM, RM
		for (size_t lane = 0; lane < 3; ++lane) {
			CAPTURE(type);
			CAPTURE(lane);
			fs::Settings basic = withWarp(fs::Settings {}, type, 0.45f, fs::kWarpSourceNormal);
			fs::Settings sample = basic;
			sample.kind = static_cast<int>(fs::Kind::Sample);
			fmx::Controls rb, rs;
			fs::addWarpRoutes(rb, lane, basic);
			fs::addWarpRoutes(rs, lane, sample);
			CHECK(rs.route == rb.route);
			const fmx::Route& made = rs.route[static_cast<size_t>(fmx::routeIndex(static_cast<int>(lane), static_cast<int>(lane) + 1))];
			CHECK((type == 2 ? made.am : made.ring) == doctest::Approx(0.45f * fs::kWarpTypes[type].fullScale));
		}
	}
	// IN THE VOICE: test_fm_voice's "sample slot: as a carrier, AM and ring modulation ..." compares the Sample's render with the Basic's by value.
}

#include "platform_pin.h"

namespace {
#if FEATHERS_PINNED_PLATFORM
/// A RENDER'S BITS, FNV-1a over its floats' bytes. (Only the pinned platform compares a hash, so only it defines one.)
uint64_t hashOf(const std::vector<float>& x) {
	uint64_t h = 1469598103934665603ull;
	for (const float f : x) {
		uint32_t u = 0;
		std::memcpy(&u, &f, sizeof u);
		for (int b = 0; b < 4; ++b) {
			h ^= static_cast<uint8_t>(u >> (8 * b));
			h *= 1099511628211ull;
		}
	}
	return h;
}
#endif
/// THE OSCILLATOR'S SAMPLE SLOT FROM A ROW, as a lane's holder builds it, rendered alone: `blocks` calls of 32 at A4.
std::vector<float> renderSampleRow(const fs::Row& row, const void* storage, int blocks) {
	feathers::fmx::Controls c;
	for (feathers::fmx::SlotControls& s : c.slot) {
		s.kind = feathers::fmx::Kind::Off;
		s.level = 0.0f;
	}
	c.slot[0] = fs::slotControlsOfOscillator(fs::stateOf(row, row.size()), storage);
	feathers::fmx::Voice v;
	v.setSampleRate(48000.0);
	v.setControls(c);
	v.noteOn(440.0, 7);
	std::vector<float> out(static_cast<size_t>(32 * blocks));
	for (int b = 0; b < blocks; ++b) {
		v.renderMono(out.data() + 32 * b, 32);
	}
	return out;
}
} // namespace

TEST_CASE("fm source: Loop on with its points at their defaults (the whole of Start..End, Forward) sounds as the Loop switch did, to the bit on the pinned platform") {
	Instance a;
	REQUIRE(fs::loadSample(a.storage, feathers::test::fixtureSamplePath()).ok);
	fs::adoptSample(a.storage);
	fs::Settings s;
	s.kind = static_cast<int>(fs::Kind::Sample);
	s.sampleStart = 0.1f;
	s.sampleEnd = 0.8f;
	fs::Row row = fs::rowOf(s);
	row[static_cast<size_t>(fs::Param::SampleLoop)] = 1.0f; // the switch's On, which the choice reads as Forward
	const std::vector<float> out = renderSampleRow(row, a.storage, 256);
	double e = 0.0;
	for (size_t i = 4096; i < out.size(); ++i) {
		e += static_cast<double>(out[i]) * static_cast<double>(out[i]);
	}
	CHECK(e > 10.0); // not vacuous: it loops on long past the 2100 frames it would play once
#if FEATHERS_PINNED_PLATFORM
	CHECK(hashOf(out) == 8282425777711331751ull); // measured on the Loop switch, before it grew into a choice
#endif
}

TEST_CASE("fm source alone: an imported table is silent outside an FM lane, exactly, and is never adopted there") {
	Instance a;
	std::vector<float> frame(2048);
	for (size_t i = 0; i < frame.size(); ++i) {
		frame[i] = static_cast<float>(std::sin(2.0 * 3.14159265358979323846 * static_cast<double>(i) / 2048.0));
	}
	REQUIRE(feathers::fx::wavetable::importFrames(a.storage, frame.data(), 1, "probe").ok);
	REQUIRE(feathers::fx::wavetable::hasImported(a.storage));
	fs::Settings s;
	s.kind = static_cast<int>(fs::Kind::Wavetable);
	s.table = fs::kImportedTable;
	s.level = 1.0f;
	a.setRow(s);
	a.note(60.0f);
	std::vector<float> l(4096, 0.0f), r(4096, 0.0f);
	a.render(l, r, 256);
	CHECK(std::all_of(l.begin(), l.end(), [](float v) { return v == 0.0f; }));
	CHECK(std::all_of(r.begin(), r.end(), [](float v) { return v == 0.0f; }));
	CHECK(feathers::fx::wavetable::adoptedTable(a.storage) == nullptr); // posted, never taken outside a holder
}

TEST_CASE("fm source alone: a sample swapped under a sounding note is taken at the next block, the old one freed only after it (run under ASan), and a clear goes the same way") {
	const std::string pathA = feathers::test::fixtureSamplePath();
	const std::filesystem::path pathB = std::filesystem::temp_directory_path() / ("feathers-fm-swap-b-" + std::to_string(static_cast<int>(::getpid())) + ".wav");
	std::filesystem::copy_file(pathA, pathB, std::filesystem::copy_options::overwrite_existing);
	Instance a;
	REQUIRE(fs::loadSample(a.storage, pathA).ok);
	fs::Settings s;
	s.kind = static_cast<int>(fs::Kind::Sample);
	s.level = 1.0f;
	s.sampleLoopMode = 1; // Forward: the read never runs off, so every block reads the sample
	a.setRow(s);
	a.note(60.0f);
	std::vector<float> l(256, 0.0f), r(256, 0.0f);
	const auto block = [&] {
		std::fill(l.begin(), l.end(), 0.0f);
		std::fill(r.begin(), r.end(), 0.0f);
		a.render(l, r, 256);
		return std::any_of(l.begin(), l.end(), [](float v) { return v != 0.0f; });
	};
	CHECK(block());
	uint64_t serialA = 0;
	(void)fs::adoptedSample(a.storage, &serialA);
	REQUIRE(serialA != 0);
	// B POSTED BETWEEN BLOCKS (the message thread's road): A is still the running one until the next block takes B; the message thread's beat (`service`) then frees A.
	REQUIRE(fs::loadSample(a.storage, pathB.string()).ok);
	uint64_t serial = 0;
	(void)fs::adoptedSample(a.storage, &serial);
	CHECK(serial == serialA); // not taken yet
	CHECK(block());           // the swap block: B adopted at its start, A parked
	(void)fs::adoptedSample(a.storage, &serial);
	CHECK(serial != serialA);
	fs::kAudioOps.service(a.storage); // A freed: any read of it after here is a use after free (ASan)
	for (int i = 0; i < 4; ++i) {
		CHECK(block());
	}
	// A CLEAR, the same road: posted empty, taken at the next block (silence), the replaced sample freed by the next beat.
	fs::clearSample(a.storage);
	(void)block();
	fs::kAudioOps.service(a.storage);
	bool quiet = true;
	for (int i = 0; i < 8; ++i) {
		quiet = !block();
	}
	CHECK(quiet); // the decimators' tail rung out: no sample, exact zero
	std::error_code ec;
	std::filesystem::remove(pathB, ec);
}

TEST_CASE("fm source alone: a Basic or Noise oscillator sounds for ever and says it holds sound; only a quiet Sample kind lets go") {
	for (const fs::Kind kind : { fs::Kind::Basic, fs::Kind::Noise }) {
		CAPTURE(static_cast<int>(kind));
		Instance a;
		fs::Settings s;
		s.kind = static_cast<int>(kind);
		s.level = 0.8f;
		a.setRow(s);
		a.note(60.0f);
		std::vector<float> l(8192, 0.0f), r(8192, 0.0f);
		a.render(l, r, 256);
		CHECK(std::any_of(l.end() - 256, l.end(), [](float v) { return v != 0.0f; }));
		CHECK(fs::kAudioOps.holdsTail(a.storage)); // enabled and level above 0: awake
	}
}
