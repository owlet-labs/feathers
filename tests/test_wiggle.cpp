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
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "fx/plugin/wiggle.h"

using feathers::fx::plugin::WiggleTracker;
using Kind = WiggleTracker::Kind;

namespace {
constexpr uint64_t kA = 11, kB = 22;
WiggleTracker::Assign armed(uint64_t s, bool paused = false) { return { s, paused }; }
// the hand takes parameter 7 from 0.2 up to 0.7 with gestures
void gestureWiggle(WiggleTracker& t, bool end) {
	t.hand(7, Kind::Begin, 0.2, true, 0.2);
	t.hand(7, Kind::Value, 0.4, true, 0.2);
	t.hand(7, Kind::Value, 0.7, true, 0.2);
	if (end) {
		t.hand(7, Kind::End, 0.7, true, 0.2);
	}
}
} // namespace

TEST_CASE("a wiggle with gestures is one commit of the signed displacement on leaving assign, and the knob goes back after the gesture ends") {
	WiggleTracker t;
	CHECK(t.beat(armed(kA)).empty());
	gestureWiggle(t, true);
	CHECK(t.beat(armed(kA)).empty()); // still assigning: nothing yet
	CHECK(t.takeBacks().empty());
	const auto c = t.beat(armed(0)); // assign left
	REQUIRE(c.size() == 1);
	CHECK(c[0].id == 7);
	CHECK(c[0].source == kA);
	CHECK(c[0].depth == doctest::Approx(0.5).epsilon(1e-9));
	CHECK(c[0].base == doctest::Approx(0.2).epsilon(1e-9));
	t.committed(7, true);
	const auto b = t.takeBacks();
	REQUIRE(b.size() == 1);
	CHECK(b[0].id == 7);
	CHECK(b[0].value == doctest::Approx(0.2).epsilon(1e-9));
	CHECK(t.pending() == 0);
}

TEST_CASE("a wiggle down is signed") {
	WiggleTracker t;
	(void)t.beat(armed(kA));
	t.hand(3, Kind::Begin, 0.8, true, 0.8);
	t.hand(3, Kind::Value, 0.3, true, 0.8);
	t.hand(3, Kind::End, 0.3, true, 0.8);
	const auto c = t.beat(armed(0));
	REQUIRE(c.size() == 1);
	CHECK(c[0].depth == doctest::Approx(-0.5).epsilon(1e-9));
}

TEST_CASE("the hand still down at the exit commits at once and the put-back waits for the gesture's end") {
	WiggleTracker t;
	(void)t.beat(armed(kA));
	gestureWiggle(t, false);
	const auto c = t.beat(armed(0));
	REQUIRE(c.size() == 1);
	t.committed(7, true);
	CHECK(t.takeBacks().empty()); // the hand is on the knob
	t.hand(7, Kind::Value, 0.9, true, 0.2); // it moves on while we wait: no new base, no new commit
	CHECK(t.takeBacks().empty());
	t.hand(7, Kind::End, 0.9, true, 0.2);
	const auto b = t.takeBacks();
	REQUIRE(b.size() == 1);
	CHECK(b[0].value == doctest::Approx(0.2).epsilon(1e-9));
}

TEST_CASE("a displacement under one percent is no wiggle: no commit, no put-back") {
	WiggleTracker t;
	(void)t.beat(armed(kA));
	t.hand(7, Kind::Begin, 0.500, true, 0.5);
	t.hand(7, Kind::Value, 0.505, true, 0.5);
	t.hand(7, Kind::End, 0.505, true, 0.5);
	CHECK(t.beat(armed(0)).empty());
	CHECK(t.takeBacks().empty());
	CHECK(t.pending() == 0);
}

TEST_CASE("a source switch finalises the old source's wiggles to it, and later ones belong to the new") {
	WiggleTracker t;
	(void)t.beat(armed(kA));
	gestureWiggle(t, true);
	const auto c1 = t.beat(armed(kB));
	REQUIRE(c1.size() == 1);
	CHECK(c1[0].source == kA);
	t.committed(7, true);
	CHECK(t.takeBacks().size() == 1);
	t.hand(9, Kind::Begin, 0.1, true, 0.1);
	t.hand(9, Kind::Value, 0.6, true, 0.1);
	t.hand(9, Kind::End, 0.6, true, 0.1);
	const auto c2 = t.beat(armed(0));
	REQUIRE(c2.size() == 1);
	CHECK(c2[0].id == 9);
	CHECK(c2[0].source == kB);
	CHECK(c2[0].depth == doctest::Approx(0.5).epsilon(1e-9));
}

TEST_CASE("a value that comes just before its gesture's beginning keeps the base it began from") {
	WiggleTracker t;
	t.prime(7, 0.2);
	(void)t.beat(armed(kA));
	t.hand(7, Kind::Value, 0.7, true, 0.2); // a flush sends the plugin's value ahead of its gesture
	t.hand(7, Kind::Begin, 0.0, true, 0.2);
	t.hand(7, Kind::Value, 0.7, true, 0.2);
	t.hand(7, Kind::End, 0.0, true, 0.2);
	const auto c = t.beat(armed(0));
	REQUIRE(c.size() == 1);
	CHECK(c[0].base == doctest::Approx(0.2).epsilon(1e-9));
	CHECK(c[0].depth == doctest::Approx(0.5).epsilon(1e-9));
}

TEST_CASE("Escape is an ordinary end of assigning: the wiggle becomes a route and the knob goes back") {
	WiggleTracker t;
	(void)t.beat(armed(kA));
	gestureWiggle(t, true);
	const auto c = t.beat(armed(0)); // Escape moves the host's cancel count and takes the source: the tracker sees only the source go
	REQUIRE(c.size() == 1);
	CHECK(c[0].source == kA);
	CHECK(c[0].depth == doctest::Approx(0.5).epsilon(1e-9));
	t.committed(c[0].id, true);
	const auto b = t.takeBacks();
	REQUIRE(b.size() == 1);
	CHECK(b[0].value == doctest::Approx(0.2).epsilon(1e-9));
	CHECK(t.pending() == 0);
}

TEST_CASE("a held Alt pauses assign: nothing is recorded and nothing finalised") {
	WiggleTracker t;
	(void)t.beat(armed(kA));
	t.hand(7, Kind::Begin, 0.2, true, 0.2);
	t.hand(7, Kind::Value, 0.7, true, 0.2);
	CHECK(t.beat(armed(0, true)).empty()); // paused: the source reads none, which is not an exit
	CHECK(t.pending() == 1);
	// a hand during the pause is not recorded
	t.hand(8, Kind::Begin, 0.1, true, 0.1);
	t.hand(8, Kind::Value, 0.9, true, 0.1);
	CHECK(t.beat(armed(kA)).empty());
	CHECK_FALSE(t.watching(8));
	const auto c = t.beat(armed(0));
	REQUIRE(c.size() == 1);
	CHECK(c[0].id == 7);
}

TEST_CASE("a plugin that sends no gestures: a change the device did not send is the hand's, and the put-back waits for the value to hold still") {
	WiggleTracker t;
	(void)t.beat(armed(kA));
	t.hand(5, Kind::Value, 0.5, true, 0.2); // 0.2 -> 0.5, no gesture
	t.hand(5, Kind::Value, 0.6, true, 0.2);
	const auto c = t.beat(armed(0));
	REQUIRE(c.size() == 1);
	CHECK(c[0].depth == doctest::Approx(0.4).epsilon(1e-9));
	t.committed(5, true);
	CHECK(t.takeBacks().empty()); // not still yet
	t.hand(5, Kind::Value, 0.65, true, 0.2); // it moves on: the put-back waits
	(void)t.beat(armed(0));
	CHECK(t.takeBacks().empty());
	(void)t.beat(armed(0));
	const auto b = t.takeBacks();
	REQUIRE(b.size() == 1);
	CHECK(b[0].value == doctest::Approx(0.2).epsilon(1e-9));
}

TEST_CASE("a value the device itself sent is not the hand's, within the echo filter") {
	WiggleTracker t;
	(void)t.beat(armed(kA));
	t.sent(5, 0.50);
	t.hand(5, Kind::Value, 0.502, true, 0.2); // the plugin said back what was sent
	CHECK(t.pending() == 0);
	t.hand(5, Kind::Value, 0.60, true, 0.2); // a real move, over the filter
	CHECK(t.pending() == 1);
}

TEST_CASE("a parameter that is not eligible (automated, pinned, stepped) is never watched") {
	WiggleTracker t;
	(void)t.beat(armed(kA));
	t.hand(7, Kind::Begin, 0.2, false, 0.2);
	t.hand(7, Kind::Value, 0.8, false, 0.2);
	t.hand(5, Kind::Value, 0.8, false, 0.2);
	CHECK(t.pending() == 0);
	CHECK(t.beat(armed(0)).empty());
}

TEST_CASE("more than eight gestureless parameters in one beat is a preset load, not a wiggle") {
	WiggleTracker t;
	(void)t.beat(armed(kA));
	for (uint32_t id = 100; id < 109; ++id) {
		t.hand(id, Kind::Value, 0.9, true, 0.1);
	}
	CHECK(t.beat(armed(kA)).empty());
	CHECK(t.pending() == 0);
	// eight is still a wiggle (an XY pad's two among them)
	for (uint32_t id = 200; id < 208; ++id) {
		t.hand(id, Kind::Value, 0.9, true, 0.1);
	}
	CHECK(t.beat(armed(kA)).empty());
	CHECK(t.pending() == 8);
}

TEST_CASE("a refused route leaves the knob where the hand left it") {
	WiggleTracker t;
	(void)t.beat(armed(kA));
	gestureWiggle(t, true);
	const auto c = t.beat(armed(0));
	REQUIRE(c.size() == 1);
	t.committed(7, false); // the bank was full, or the host refused
	CHECK(t.takeBacks().empty());
	CHECK(t.pending() == 0);
}

TEST_CASE("nothing is recorded with no source armed") {
	WiggleTracker t;
	gestureWiggle(t, true);
	CHECK(t.pending() == 0);
	CHECK(t.beat(armed(0)).empty());
}
