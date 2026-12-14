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

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include <clap/clap.h> // the real host struct, so the guest header's own idea of its layout is checked against CLAP's

#include "guest/param_mod_display_draw.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>
#include <numbers>

// **THE GUEST HEADER'S ARITHMETIC AND ROADS, BY VALUE.** The rotary angles are restated from the knob's own geometry as the mock
// fixes it (270 degrees, the gap at the bottom, straight up at the middle, screen angles: zero at three o'clock, clockwise), and
// from the 135-degree start a dial elsewhere draws from, never read back from the header. The fetch is driven through CLAP's own
// `clap_host`, so the header's private copy of that struct's prefix is checked against the real one.

extern "C" {
struct optin_pmd_c_answers {
	float angle_mid;
	float from;
	float to;
	float lo;
	float hi;
	float x0;
	float x1;
	float glow_armed;
	int fetched_null;
	int read_quiet;
	int colors_fallback;
	int click_refused;
	uint32_t record_size;
	int vst3_null;
};
void optin_pmd_c_check(optin_pmd_c_answers* out);
}

namespace {

constexpr double kPi = std::numbers::pi;

// A FAKE HOST'S EXTENSION: answers the record it is given, and counts the clicks it takes.
struct FakeHost {
	optin_param_mod_display record {};
	bool assigning = false;
	int clicks = 0;
	uint64_t gen = 41;
	void* ctxSeen = nullptr;
	int manyCalls = 0;
};
int gCtxTag = 0;
FakeHost gFake;

uint64_t fakeGeneration(void* ctx) {
	gFake.ctxSeen = ctx;
	return gFake.gen;
}
bool fakeGet(void*, uint32_t id, optin_param_mod_display* out) {
	if (id != 7u) {
		return false;
	}
	const uint32_t size = out->size;
	*out = gFake.record;
	out->size = size;
	return true;
}
bool fakeGetMany(void* ctx, const uint32_t* ids, uint32_t n, optin_param_mod_display* out) {
	++gFake.manyCalls;
	for (uint32_t i = 0; i < n; ++i) {
		if (!fakeGet(ctx, ids[i], &out[i])) {
			out[i].flags = 0;
		}
	}
	return true;
}
bool fakeColors(void*, optin_param_mod_display_colors* out) {
	out->mapped = { 1, 2, 3, 0 };
	out->modulated = { 4, 5, 6, 0 };
	out->armed = { 7, 8, 9, 0 };
	return true;
}
bool fakeClick(void*, uint32_t) {
	gFake.clicks += gFake.assigning ? 1 : 0;
	return gFake.assigning;
}
int gDrags = 0;
bool fakeDrag(void*, uint32_t id, uint32_t phase, double travel) {
	++gDrags;
	return id == 7u && phase == OPTIN_PMD_DRAG_MOVE && travel == 0.25;
}
std::vector<uint32_t> gDraws;
void fakeDraws(void*, uint32_t id) { gDraws.push_back(id); }
optin_host_param_mod_display gTable { sizeof(optin_host_param_mod_display), &gCtxTag, fakeGeneration, fakeGet, fakeGetMany, fakeColors, fakeClick, fakeDrag, fakeDraws };
uint32_t gOfferedSize = sizeof(optin_host_param_mod_display);
/// What the fake host hands out, and under which numbers.
optin_host_param_mod_display* gOffered = &gTable;
bool gAnswersNewest = true;
bool gAnswersBefore = true;

const void* fakeGetExtension(const clap_host*, const char* id) {
	const bool newest = std::strcmp(id, OPTIN_EXT_PARAM_MOD_DISPLAY) == 0;
	const bool before = std::strcmp(id, OPTIN_EXT_PARAM_MOD_DISPLAY_DRAFT5) == 0 || std::strcmp(id, OPTIN_EXT_PARAM_MOD_DISPLAY_BEFORE) == 0
	                    || std::strcmp(id, OPTIN_EXT_PARAM_MOD_DISPLAY_BEFORE_THAT) == 0;
	if (!(newest && gAnswersNewest) && !(before && gAnswersBefore)) {
		return nullptr;
	}
	if (gOffered == &gTable) {
		gTable.size = gOfferedSize;
	}
	return gOffered;
}

clap_host makeHost() {
	clap_host h {};
	h.clap_version = CLAP_VERSION;
	h.name = "fake";
	h.get_extension = fakeGetExtension;
	return h;
}

} // namespace

TEST_CASE("guest geometry: a value's angle is the knob's 270-degree sweep, the same point as a dial that starts at 135 degrees") {
	// THE KNOB'S NUMBERS: straight up (-pi/2) at the middle, 135 degrees either side of it at the ends.
	CHECK(optin_pmd_angle(0.0f) == doctest::Approx(-0.5 * kPi - 0.75 * kPi).epsilon(1e-6));
	CHECK(optin_pmd_angle(0.5f) == doctest::Approx(-0.5 * kPi).epsilon(1e-6));
	CHECK(optin_pmd_angle(1.0f) == doctest::Approx(-0.5 * kPi + 0.75 * kPi).epsilon(1e-6));
	// CLAMPED: past either end is the end.
	CHECK(optin_pmd_angle(-1.0f) == optin_pmd_angle(0.0f));
	CHECK(optin_pmd_angle(2.0f) == optin_pmd_angle(1.0f));
	// A DIAL WHOSE START IS 135 DEGREES (+3pi/4) AND WHOSE SWEEP IS 270 DRAWS THE SAME POINT, one turn on.
	for (const float v : { 0.0f, 0.1f, 1.0f / 3.0f, 0.5f, 0.9f, 1.0f }) {
		CAPTURE(v);
		const double dial = 0.75 * kPi + static_cast<double>(v) * 1.5 * kPi;
		CHECK(static_cast<double>(optin_pmd_angle(v)) + 2.0 * kPi == doctest::Approx(dial).epsilon(1e-6));
	}
}

TEST_CASE("guest geometry: an arc runs between its two values' angles in either order, and a linear span along its track") {
	float from = 0.0f;
	float to = 0.0f;
	optin_pmd_arc(0.25f, 0.75f, &from, &to);
	// A QUARTER OF THE WAY IS A QUARTER OF 270 DEGREES PAST THE START (-5pi/4 + 3pi/8), THREE QUARTERS IS 202.5 DEGREES PAST IT.
	CHECK(from == doctest::Approx(-7.0 * kPi / 8.0).epsilon(1e-6));
	CHECK(to == doctest::Approx(-kPi / 8.0).epsilon(1e-6));
	float from2 = 0.0f;
	float to2 = 0.0f;
	optin_pmd_arc(0.75f, 0.25f, &from2, &to2);
	CHECK(from2 == from);
	CHECK(to2 == to);
	float x0 = 0.0f;
	float x1 = 0.0f;
	optin_pmd_track_span(0.75f, 0.25f, 200.0f, &x0, &x1);
	CHECK(x0 == 50.0f);
	CHECK(x1 == 150.0f);
	optin_pmd_track_span(-0.5f, 1.5f, 80.0f, &x0, &x1);
	CHECK(x0 == 0.0f);
	CHECK(x1 == 80.0f);
}

namespace {
optin_param_mod_display reachOf(double lo, double hi, double loNorm, double hiNorm) {
	optin_param_mod_display d {};
	d.size = sizeof(d);
	d.reach_lo = lo;
	d.reach_hi = hi;
	d.reach_lo_norm = loNorm;
	d.reach_hi_norm = hiNorm;
	return d;
}
/// A GAIN DIAL DRAWN LINEARLY IN dB OVER -60..+60 whose parameter is a linear gain: the helper's own example.
float gainToDbDial(void*, double gain) { return static_cast<float>((20.0 * std::log10(gain) + 60.0) / 120.0); }
} // namespace

TEST_CASE("guest geometry: the reach on a normalised dial is base plus each normalised offset, clamped, and nothing without a reach") {
	float lo = -1.0f;
	float hi = -1.0f;
	// BASE AT A HALF, -0.25 .. +0.125 OF THE RANGE: a quarter to five eighths.
	optin_param_mod_display d = reachOf(-0.5, 0.25, -0.25, 0.125);
	CHECK(optin_pmd_reach_span(0.5f, &d, &lo, &hi));
	CHECK(lo == doctest::Approx(0.25));
	CHECK(hi == doctest::Approx(0.625));
	// PAST THE RANGE: clamped to its ends.
	d = reachOf(-3.0, 3.0, -1.5, 1.5);
	CHECK(optin_pmd_reach_span(0.5f, &d, &lo, &hi));
	CHECK(lo == 0.0f);
	CHECK(hi == 1.0f);
	// THE UNIT VALUES ARE NOT READ: a record whose only reach is in units draws nothing on a normalised dial.
	d = reachOf(1.0, 2.0, 0.0, 0.0);
	CHECK_FALSE(optin_pmd_reach_span(0.5f, &d, &lo, &hi));
	CHECK(lo == doctest::Approx(0.5));
	CHECK(hi == doctest::Approx(0.5));
	// AT THE TOP REACHING UP: clamps to nothing.
	d = reachOf(0.0, 1.0, 0.0, 0.5);
	CHECK_FALSE(optin_pmd_reach_span(1.0f, &d, &lo, &hi));
	CHECK(lo == 1.0f);
	// NO RECORD: nothing.
	CHECK_FALSE(optin_pmd_reach_span(0.3f, nullptr, &lo, &hi));
}

TEST_CASE("guest geometry: a dial in its own display mapping puts base plus each unit offset through the mapping") {
	float lo = -1.0f;
	float hi = -1.0f;
	// GAIN 1 (0 dB, the dial's middle) reaching -0.9 .. +9 in gain: 0.1 is -20 dB, 10 is +20 dB, so a third to two thirds of the dial.
	const optin_param_mod_display d = reachOf(-0.9, 9.0, -0.1, 0.5);
	CHECK(optin_pmd_reach_span_mapped(1.0, &d, gainToDbDial, nullptr, &lo, &hi));
	CHECK(lo == doctest::Approx(40.0 / 120.0));
	CHECK(hi == doctest::Approx(80.0 / 120.0));
	// THE NORMALISED REACH WOULD HAVE PUT IT ELSEWHERE: the same record on a normalised dial at the same base position.
	float nlo = 0.0f;
	float nhi = 0.0f;
	CHECK(optin_pmd_reach_span(0.5f, &d, &nlo, &nhi));
	CHECK(nlo != doctest::Approx(lo));
	// NOTHING MODULATES IT: false, both ends at the base's position.
	const optin_param_mod_display none = reachOf(0.0, 0.0, 0.0, 0.0);
	CHECK_FALSE(optin_pmd_reach_span_mapped(1.0, &none, gainToDbDial, nullptr, &lo, &hi));
	CHECK(lo == doctest::Approx(0.5));
}

TEST_CASE("guest geometry: the glow is off unless assigning, full where a click would bind, partial on every bound parameter") {
	CHECK(optin_pmd_glow(0u) == 0.0f);
	CHECK(optin_pmd_glow(OPTIN_PARAM_MOD_DISPLAY_MAPPED | OPTIN_PARAM_MOD_DISPLAY_MODULATED) == 0.0f);
	CHECK(optin_pmd_glow(OPTIN_PARAM_MOD_DISPLAY_ASSIGNABLE) == 0.0f); // not assigning: a stale bit draws nothing
	CHECK(optin_pmd_glow(OPTIN_PARAM_MOD_DISPLAY_ASSIGNING | OPTIN_PARAM_MOD_DISPLAY_ASSIGNABLE) == 1.0f);
	CHECK(optin_pmd_glow(OPTIN_PARAM_MOD_DISPLAY_ASSIGNING | OPTIN_PARAM_MOD_DISPLAY_MAPPED) == OPTIN_PMD_GLOW_BOUND);
	CHECK(optin_pmd_glow(OPTIN_PARAM_MOD_DISPLAY_ASSIGNING | OPTIN_PARAM_MOD_DISPLAY_MAPPED | OPTIN_PARAM_MOD_DISPLAY_MODULATED)
	      == OPTIN_PMD_GLOW_BOUND);
	CHECK(OPTIN_PMD_GLOW_BOUND > 0.0f);
	CHECK(OPTIN_PMD_GLOW_BOUND < 1.0f);
}

TEST_CASE("guest roads: the extension is fetched through CLAP's own host struct, read, and clicked; a host without it reads quiet") {
	clap_host host = makeHost();
	gOfferedSize = sizeof(optin_host_param_mod_display);
	const optin_host_param_mod_display* ext = optin_param_mod_display_from_clap(&host);
	REQUIRE(ext == &gTable);
	CHECK(optin_pmd_generation(ext) == 41u);
	CHECK(gFake.ctxSeen == &gCtxTag); // the table's own context is what each call is handed
	gFake.record = {};
	gFake.record.flags = OPTIN_PARAM_MOD_DISPLAY_MAPPED | OPTIN_PARAM_MOD_DISPLAY_MODULATED;
	gFake.record.reach_lo = -0.25;
	gFake.record.reach_hi = 0.5;
	gFake.record.host_control = 3;
	optin_param_mod_display d;
	REQUIRE(optin_pmd_read(ext, 7u, &d));
	CHECK(d.size == sizeof(optin_param_mod_display));
	CHECK(d.flags == (OPTIN_PARAM_MOD_DISPLAY_MAPPED | OPTIN_PARAM_MOD_DISPLAY_MODULATED));
	CHECK(d.reach_lo == -0.25);
	CHECK(d.reach_hi == 0.5);
	CHECK(d.host_control == 3);
	// A PARAMETER THE HOST WILL NOT ANSWER: false, and the record quiet, not half-written.
	CHECK_FALSE(optin_pmd_read(ext, 8u, &d));
	CHECK(d.flags == 0u);
	CHECK(d.host_control == -1);
	CHECK(d.reach_hi == 0.0);
	CHECK(d.value_flags == 0u);

	// MANY AT ONCE: one call to the host for both, the unknown one quiet.
	const uint32_t ids[2] = { 7u, 8u };
	optin_param_mod_display two[2];
	gFake.manyCalls = 0;
	REQUIRE(optin_pmd_read_many(ext, ids, 2, two));
	CHECK(gFake.manyCalls == 1);
	CHECK(two[0].reach_hi == 0.5);
	CHECK(two[0].host_control == 3);
	CHECK(two[1].flags == 0u);

	optin_param_mod_display_colors c;
	CHECK(optin_pmd_colors(ext, &c));
	CHECK(c.mapped.red == 1);
	CHECK(c.armed.blue == 9);

	gFake.clicks = 0;
	gFake.assigning = false;
	CHECK_FALSE(optin_pmd_assign_click(ext, 7u));
	gFake.assigning = true;
	CHECK(optin_pmd_assign_click(ext, 7u));
	CHECK(gFake.clicks == 1);

	// A HOST WHOSE TABLE ENDS BEFORE THE LAST CALL EVERY HOST OF THIS DRAFT HAS (the click) is treated as no extension.
	gOfferedSize = static_cast<uint32_t>(offsetof(optin_host_param_mod_display, assign_click));
	CHECK(optin_param_mod_display_from_clap(&host) == nullptr);
	gOfferedSize = sizeof(optin_host_param_mod_display);

	// A HOST WITHOUT IT AT ALL: null, a quiet read, the fallback colours, a refused click, generation 0.
	clap_host bare = makeHost();
	bare.get_extension = [](const clap_host*, const char*) -> const void* { return nullptr; };
	const optin_host_param_mod_display* none = optin_param_mod_display_from_clap(&bare);
	CHECK(none == nullptr);
	CHECK_FALSE(optin_pmd_read(none, 7u, &d));
	CHECK_FALSE(optin_pmd_read_many(none, ids, 2, two));
	CHECK(two[0].host_control == -1);
	CHECK(d.flags == 0u);
	CHECK(optin_pmd_generation(none) == 0u);
	CHECK_FALSE(optin_pmd_colors(none, &c));
	CHECK(c.mapped.red == 0x2A);
	CHECK(c.mapped.green == 0xB7);
	CHECK(c.mapped.blue == 0xA8);
	CHECK(c.modulated.red == 0x92);
	CHECK(c.modulated.green == 0xA4);
	CHECK(c.modulated.blue == 0xF2);
	CHECK_FALSE(optin_pmd_assign_click(none, 7u));
}


// THE SHAPE THE LEVEL IS MEANT TO KEEP: every entry sits where a plugin built against this header expects it, so a host with a longer table and a plugin
// with a shorter one (and the reverse) read the same bytes. These offsets are restated by hand, never taken from the header being tested.
// THESE OFFSETS ARE THE FROZEN v1 LAYOUT. A plugin built against v1 reads the table and the record at exactly these places, for as long as v1 is answered (the 0.x line and
// one major version after), so an edit to any number below is a break of the contract, not a test to update: a change of meaning takes the id `.v2`, and fields only
// ever appear at the end.
TEST_CASE("size prefix: the level 1 table and record keep their places, and a host's longer table answers a plugin built against this one the same") {
	static_assert(sizeof(void*) != 8 || offsetof(optin_host_param_mod_display, ctx) == 8, "ctx");
	static_assert(sizeof(void*) != 8 || offsetof(optin_host_param_mod_display, generation) == 16, "generation");
	static_assert(sizeof(void*) != 8 || offsetof(optin_host_param_mod_display, get) == 24, "get");
	static_assert(sizeof(void*) != 8 || offsetof(optin_host_param_mod_display, get_many) == 32, "get_many");
	static_assert(sizeof(void*) != 8 || offsetof(optin_host_param_mod_display, get_colors) == 40, "get_colors");
	static_assert(sizeof(void*) != 8 || offsetof(optin_host_param_mod_display, assign_click) == 48, "assign_click");
	static_assert(sizeof(void*) != 8 || offsetof(optin_host_param_mod_display, assign_drag) == 56, "assign_drag");
	static_assert(sizeof(void*) != 8 || offsetof(optin_host_param_mod_display, draws_from_base) == 64, "draws_from_base");
	static_assert(sizeof(void*) != 8 || sizeof(optin_host_param_mod_display) == 72, "the table ends at draws_from_base");
	static_assert(offsetof(optin_param_mod_display, host_control) == 40, "host_control keeps its bytes");
	// A LONGER TABLE: this one, then entries a later header would add, with a size that says so.
	struct Longer {
		optin_host_param_mod_display table;
		void* later[3];
	};
	static Longer longer {};
	longer.table = gTable;
	longer.later[0] = longer.later[1] = longer.later[2] = reinterpret_cast<void*>(0x1);
	longer.table.size = static_cast<uint32_t>(sizeof(Longer));
	optin_host_param_mod_display* const before = gOffered;
	gOffered = &longer.table;
	clap_host host = makeHost();
	const optin_host_param_mod_display* ext = optin_param_mod_display_from_clap(&host);
	REQUIRE(ext == &longer.table);
	CHECK(optin_pmd_generation(ext) == 41u);
	gFake.record = {};
	gFake.record.flags = OPTIN_PARAM_MOD_DISPLAY_MAPPED;
	gFake.record.reach_lo = -0.25;
	gFake.record.reach_hi = 0.5;
	optin_param_mod_display d;
	REQUIRE(optin_pmd_read(ext, 7u, &d));
	CHECK(d.flags == OPTIN_PARAM_MOD_DISPLAY_MAPPED);
	CHECK(d.reach_lo == -0.25);
	CHECK(d.reach_hi == 0.5);
	optin_param_mod_display_colors c;
	CHECK(optin_pmd_colors(ext, &c));
	gFake.assigning = true;
	CHECK(optin_pmd_assign_click(ext, 7u));
	gDrags = 0;
	CHECK(optin_pmd_assign_drag(ext, 7u, OPTIN_PMD_DRAG_MOVE, 0.25));
	CHECK(gDrags == 1);
	CHECK(optin_pmd_draws_from_base(ext, 7u));
	gOffered = before;
}
TEST_CASE("guest roads: a host whose table ends before the drag entry keeps its whole display and its click for this newer header and takes no drag") {
	clap_host host = makeHost();
	// THE TABLE AS IT STOOD BEFORE THE ENTRY WAS ADDED: the size, the context and five calls.
	constexpr uint32_t kBefore = sizeof(uint32_t) * 2 + sizeof(void*) * 6;
	static_assert(sizeof(void*) != 8 || kBefore == 56, "the older table's size, restated");
	for (const uint32_t size : { kBefore, kBefore + static_cast<uint32_t>(sizeof(void*)) - 1u }) { // and one that holds part of an entry
		CAPTURE(size);
		gOfferedSize = size;
		const optin_host_param_mod_display* ext = optin_param_mod_display_from_clap(&host);
		REQUIRE(ext == &gTable);
		CHECK(optin_pmd_generation(ext) == 41u);
		gFake.record = {};
		gFake.record.flags = OPTIN_PARAM_MOD_DISPLAY_MAPPED;
		gFake.record.reach_hi = 0.5;
		optin_param_mod_display d;
		REQUIRE(optin_pmd_read(ext, 7u, &d));
		CHECK(d.flags == OPTIN_PARAM_MOD_DISPLAY_MAPPED);
		CHECK(d.reach_hi == 0.5);
		const uint32_t ids[1] = { 7u };
		optin_param_mod_display one[1];
		REQUIRE(optin_pmd_read_many(ext, ids, 1, one));
		CHECK(one[0].reach_hi == 0.5);
		optin_param_mod_display_colors c;
		CHECK(optin_pmd_colors(ext, &c));
		CHECK(c.armed.blue == 9);
		gFake.assigning = true;
		CHECK(optin_pmd_assign_click(ext, 7u));
		gDrags = 0;
		CHECK_FALSE(optin_pmd_assign_drag(ext, 7u, OPTIN_PMD_DRAG_MOVE, 0.25));
		CHECK(gDrags == 0); // what lies past the host's size is never called
	}
	gOfferedSize = sizeof(optin_host_param_mod_display);
	const optin_host_param_mod_display* ext = optin_param_mod_display_from_clap(&host);
	REQUIRE(ext != nullptr);
	gDrags = 0;
	CHECK(optin_pmd_assign_drag(ext, 7u, OPTIN_PMD_DRAG_MOVE, 0.25));
	CHECK(gDrags == 1);
}

TEST_CASE("guest roads: a host whose records end before the ears reads no stereo and quiet offsets to this newer header and keeps its own fallback ear colours") {
	clap_host host = makeHost();
	// AN OLDER HOST WRITES ITS OWN, SHORTER, STRUCTS: the record ends after the live offset, the colours after the armed one.
	static constexpr uint32_t kRecord = 4 * 2 + 8 * 4 + 4 * 2 + 8 * 2;
	static constexpr uint32_t kColours = 4 + 4 * 3;
	static_assert(offsetof(optin_param_mod_display, offset_left) == kRecord, "the older record's size, restated");
	static_assert(offsetof(optin_param_mod_display_colors, left) == kColours, "the older colours' size, restated");
	optin_host_param_mod_display older = gTable;
	older.size = sizeof(older);
	older.get = [](void*, uint32_t, optin_param_mod_display* out) {
		out->size = kRecord;
		out->flags = OPTIN_PARAM_MOD_DISPLAY_MAPPED;
		out->reach_hi = 0.5;
		return true;
	};
	older.get_colors = [](void*, optin_param_mod_display_colors* out) {
		out->size = kColours;
		out->armed = { 7, 8, 9, 0 };
		return true;
	};
	gOffered = &older;
	const optin_host_param_mod_display* ext = optin_param_mod_display_from_clap(&host);
	gOffered = &gTable;
	REQUIRE(ext != nullptr);
	optin_param_mod_display d;
	std::memset(&d, 0x5A, sizeof(d));
	REQUIRE(optin_pmd_read(ext, 7u, &d));
	CHECK(d.size == kRecord);
	CHECK(d.reach_hi == 0.5);
	CHECK((d.flags & OPTIN_PARAM_MOD_DISPLAY_STEREO) == 0u);
	CHECK(d.offset_left == 0.0);
	CHECK(d.offset_right == 0.0);
	optin_param_mod_display_colors c;
	std::memset(&c, 0x5A, sizeof(c));
	REQUIRE(optin_pmd_colors(ext, &c));
	CHECK(c.armed.blue == 9);
	CHECK(c.left.red == 0x3F);
	CHECK(c.left.green == 0xD0);
	CHECK(c.left.blue == 0xFF);
	CHECK(c.right.red == 0xFF);
	CHECK(c.right.green == 0x5F);
	CHECK(c.right.blue == 0xD2);
}

TEST_CASE("guest roads: the helper takes the newest number and the one before from a host with no newer and says it draws from the base only where the host has that entry") {
	clap_host host = makeHost();
	gOfferedSize = sizeof(optin_host_param_mod_display);
	// A HOST WITH BOTH NUMBERS, one with only the new, one with only the old: each answered. With neither: nothing.
	for (const auto& [newest, before] : { std::pair { true, true }, { true, false }, { false, true }, { false, false } }) {
		CAPTURE(newest);
		CAPTURE(before);
		gAnswersNewest = newest;
		gAnswersBefore = before;
		CHECK((optin_param_mod_display_from_clap(&host) != nullptr) == (newest || before));
	}
	// BOTH ANSWERED WITH DIFFERENT TABLES: the newest is the one taken.
	gAnswersNewest = true;
	gAnswersBefore = true;
	host.get_extension = [](const clap_host*, const char* id) -> const void* {
		static optin_host_param_mod_display four = gTable;
		static optin_host_param_mod_display three = gTable;
		four.ctx = &four;
		three.ctx = &three;
		return std::strcmp(id, OPTIN_EXT_PARAM_MOD_DISPLAY) == 0 ? &four : &three;
	};
	const optin_host_param_mod_display* taken = optin_param_mod_display_from_clap(&host);
	REQUIRE(taken != nullptr);
	CHECK(optin_pmd_generation(taken) == 41u);
	CHECK(gFake.ctxSeen == taken);
	// THE ENTRY: called where the host's table holds all of it, never past its size, and the display is whole either way.
	clap_host plain = makeHost();
	const optin_host_param_mod_display* ext = optin_param_mod_display_from_clap(&plain);
	REQUIRE(ext != nullptr);
	gDraws.clear();
	CHECK(optin_pmd_draws_from_base(ext, 7u));
	CHECK(gDraws == std::vector<uint32_t> { 7u });
	gOfferedSize = static_cast<uint32_t>(offsetof(optin_host_param_mod_display, draws_from_base) + sizeof(void*) - 1);
	ext = optin_param_mod_display_from_clap(&plain);
	REQUIRE(ext != nullptr);
	gDraws.clear();
	CHECK_FALSE(optin_pmd_draws_from_base(ext, 7u));
	CHECK(gDraws.empty());
	CHECK_FALSE(optin_pmd_draws_from_base(nullptr, 7u));
	gOfferedSize = sizeof(optin_host_param_mod_display);
}

TEST_CASE("guest header: compiled as C it gives the same answers") {
	optin_pmd_c_answers a {};
	optin_pmd_c_check(&a);
	CHECK(a.angle_mid == optin_pmd_angle(0.5f));
	CHECK(a.from == doctest::Approx(-7.0 * kPi / 8.0).epsilon(1e-6));
	CHECK(a.to == doctest::Approx(-kPi / 8.0).epsilon(1e-6));
	CHECK(a.lo == doctest::Approx(0.25));
	CHECK(a.hi == doctest::Approx(0.625));
	CHECK(a.x0 == 50.0f);
	CHECK(a.x1 == 150.0f);
	CHECK(a.glow_armed == 1.0f);
	CHECK(a.fetched_null == 1);
	CHECK(a.read_quiet == 1);
	CHECK(a.colors_fallback == 1);
	CHECK(a.click_refused == 1);
	CHECK(a.vst3_null == 1);
	CHECK(a.record_size == sizeof(optin_param_mod_display));
}


// **THE VST3 BINDING (DRAFT), BY VALUE AND AS A REAL C++ OBJECT.** The interface a VST3 host answers is a C++ class (a vtable, `this` first), and the header describes it in plain C: so the host here is a real
// class with virtual methods in the declared order, and the plugin's side is the header's C calls through it. The interface identifier is derived again from the id string by a SHA-256 of this file's own.
#include "guest/param_mod_display_vst3.h"

namespace {

struct Sha256 {
	uint32_t h[8] = { 0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au, 0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u };
	static uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
	void block(const uint8_t* p) {
		static const uint32_t k[64] = {
			0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
			0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
			0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
			0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2 };
		uint32_t w[64];
		for (int i = 0; i < 16; ++i) {
			w[i] = static_cast<uint32_t>(p[4 * i]) << 24 | static_cast<uint32_t>(p[4 * i + 1]) << 16 | static_cast<uint32_t>(p[4 * i + 2]) << 8 | p[4 * i + 3];
		}
		for (int i = 16; i < 64; ++i) {
			const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
			const uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
			w[i] = w[i - 16] + s0 + w[i - 7] + s1;
		}
		uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
		for (int i = 0; i < 64; ++i) {
			const uint32_t t1 = hh + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) + k[i] + w[i];
			const uint32_t t2 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
			hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
		}
		h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
	}
	static std::array<uint8_t, 32> of(const std::string& text) {
		Sha256 s;
		std::vector<uint8_t> m(text.begin(), text.end());
		const uint64_t bits = static_cast<uint64_t>(m.size()) * 8u;
		m.push_back(0x80);
		while (m.size() % 64 != 56) {
			m.push_back(0);
		}
		for (int i = 7; i >= 0; --i) {
			m.push_back(static_cast<uint8_t>(bits >> (8 * i)));
		}
		for (size_t at = 0; at < m.size(); at += 64) {
			s.block(&m[at]);
		}
		std::array<uint8_t, 32> out {};
		for (int i = 0; i < 8; ++i) {
			for (int j = 0; j < 4; ++j) {
				out[static_cast<size_t>(4 * i + j)] = static_cast<uint8_t>(s.h[i] >> (24 - 8 * j));
			}
		}
		return out;
	}
};

// A VST3 HOST'S CONTEXT AND THE INTERFACE IT ANSWERS, as the C++ classes the ABI is about (the SDK's FUnknown is these three virtuals).
struct RealUnknown {
	virtual int32_t queryInterface(const void* iid, void** obj) = 0;
	virtual uint32_t addRef() = 0;
	virtual uint32_t release() = 0;
};
struct RealSource : RealUnknown {
	virtual const optin_host_param_mod_display* getTable() = 0;
};
struct FakeVst3Host;
struct FakeSource final : RealSource {
	FakeVst3Host* host;
	explicit FakeSource(FakeVst3Host* h) : host(h) {}
	int32_t queryInterface(const void*, void** obj) override { *obj = nullptr; return -1; }
	uint32_t addRef() override;
	uint32_t release() override;
	const optin_host_param_mod_display* getTable() override;
};
struct FakeVst3Host final : RealUnknown {
	FakeSource source { this };
	optin_host_param_mod_display table {};
	bool answers = true;      // whether the context knows the interface
	bool hasTable = true;     // whether getTable gives one
	int refs = 0;
	std::array<uint8_t, 16> asked {};
	int queries = 0;
	int32_t queryInterface(const void* iid, void** obj) override {
		++queries;
		std::memcpy(asked.data(), iid, 16);
		static const uint8_t mine[16] = OPTIN_VST3_PARAM_MOD_DISPLAY_IID_BYTES;
		if (answers && std::memcmp(iid, mine, 16) == 0) {
			source.addRef(); // what a successful queryInterface does
			*obj = static_cast<RealSource*>(&source);
			return 0;
		}
		*obj = nullptr;
		return -1;
	}
	uint32_t addRef() override { return 1; }
	uint32_t release() override { return 1; }
};
uint32_t FakeSource::addRef() { return static_cast<uint32_t>(++host->refs); }
uint32_t FakeSource::release() { return static_cast<uint32_t>(--host->refs); }
const optin_host_param_mod_display* FakeSource::getTable() { return host->hasTable ? &host->table : nullptr; }

FakeVst3Host makeVst3Host() {
	FakeVst3Host h;
	h.table = gTable;
	h.table.size = static_cast<uint32_t>(sizeof(optin_host_param_mod_display));
	return h;
}

} // namespace

TEST_CASE("vst3 binding: the interface identifier is the first 16 bytes of the SHA-256 of the binding's id, distinct from the CLAP id's") {
	const std::array<uint8_t, 32> hash = Sha256::of(OPTIN_VST3_PARAM_MOD_DISPLAY_ID);
	const uint8_t bytes[16] = OPTIN_VST3_PARAM_MOD_DISPLAY_IID_BYTES;
	CHECK(std::memcmp(hash.data(), bytes, 16) == 0);
	// the hash itself, against a published vector: SHA-256("abc")
	const std::array<uint8_t, 32> abc = Sha256::of("abc");
	CHECK(abc[0] == 0xba);
	CHECK(abc[1] == 0x78);
	CHECK(abc[31] == 0xad);
	const std::array<uint8_t, 32> clap = Sha256::of("com.owletrecords.opt-in.param-mod-display.v1");
	CHECK(std::memcmp(clap.data(), bytes, 16) != 0);
	CHECK(std::string(OPTIN_VST3_PARAM_MOD_DISPLAY_ID).find("vst3") != std::string::npos);
}

TEST_CASE("vst3 binding: a real C++ context answers the interface, the plugin reads the host's table through it, and the reference is given back") {
	FakeVst3Host host = makeVst3Host();
	gFake.record = {};
	gFake.record.flags = OPTIN_PARAM_MOD_DISPLAY_MAPPED;
	gFake.record.reach_hi = 0.5;
	gFake.record.host_control = 4;
	optin_pmd_vst3_ref ref {};
	const optin_host_param_mod_display* table = optin_param_mod_display_from_vst3(static_cast<RealUnknown*>(&host), &ref);
	REQUIRE(table == &host.table);
	CHECK(host.queries == 1);
	const uint8_t mine[16] = OPTIN_VST3_PARAM_MOD_DISPLAY_IID_BYTES;
	CHECK(std::memcmp(host.asked.data(), mine, 16) == 0); // asked with exactly the raw bytes
	CHECK(host.refs == 1);                                // held while the table is used
	optin_param_mod_display d;
	REQUIRE(optin_pmd_read(table, 7u, &d));
	CHECK(d.host_control == 4);
	CHECK(d.reach_hi == 0.5);
	optin_pmd_vst3_release(&ref);
	CHECK(host.refs == 0);
	CHECK(ref.source == nullptr);
	optin_pmd_vst3_release(&ref); // idempotent
	CHECK(host.refs == 0);
}

TEST_CASE("vst3 binding: no context, a context that does not know the interface, no table, or a table short of the click are no extension, and no reference is left held") {
	optin_pmd_vst3_ref ref {};
	CHECK(optin_param_mod_display_from_vst3(nullptr, &ref) == nullptr);
	CHECK(ref.source == nullptr);
	FakeVst3Host host = makeVst3Host();
	CHECK(optin_param_mod_display_from_vst3(static_cast<RealUnknown*>(&host), nullptr) == nullptr);
	host.answers = false;
	CHECK(optin_param_mod_display_from_vst3(static_cast<RealUnknown*>(&host), &ref) == nullptr);
	CHECK(ref.source == nullptr);
	CHECK(host.refs == 0);
	host.answers = true;
	host.hasTable = false;
	CHECK(optin_param_mod_display_from_vst3(static_cast<RealUnknown*>(&host), &ref) == nullptr);
	CHECK(ref.source == nullptr);
	CHECK(host.refs == 0); // asked, answered, found empty, and given back
	host.hasTable = true;
	host.table.size = static_cast<uint32_t>(offsetof(optin_host_param_mod_display, assign_click));
	CHECK(optin_param_mod_display_from_vst3(static_cast<RealUnknown*>(&host), &ref) == nullptr);
	CHECK(host.refs == 0);
	CHECK(host.queries == 3);
}

TEST_CASE("vst3 binding: the vtable the header declares is laid out as the C++ interface it describes") {
	static_assert(sizeof(void*) != 8 || sizeof(optin_vst3_unknown_vtbl) == 24, "FUnknown has three entries");
	static_assert(sizeof(void*) != 8 || sizeof(optin_vst3_table_source_vtbl) == 32, "IOptInTable is those three and getTable");
	static_assert(sizeof(void*) != 8 || offsetof(optin_vst3_table_source_vtbl, get_table) == 24, "getTable follows FUnknown");
	// the real class's own vtable, read through the header's struct: slot order and the `this` first argument are what a C++ object does
	FakeVst3Host host = makeVst3Host();
	optin_vst3_table_source* as_c = reinterpret_cast<optin_vst3_table_source*>(static_cast<RealSource*>(&host.source));
	CHECK(as_c->vtbl->add_ref(as_c) == 1u);
	CHECK(as_c->vtbl->get_table(as_c) == &host.table);
	CHECK(as_c->vtbl->release(as_c) == 0u);
}
