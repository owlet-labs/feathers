/*
 * Copyright © 2026 Owlet Records
 *
 * This file is part of Feathers.
 *
 * Feathers is free software: you can redistribute it and/or modify it under the terms of the GNU
 * General Public License as published by the Free Software Foundation, either version 3 of the
 * License, or (at your option) any later version.
 *
 * Feathers is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without
 * even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with Feathers. If not,
 * see <https://www.gnu.org/licenses/>.
 */

// A PLUGIN'S VIEW MOVED INTO ANOTHER VIEW AND HOME AGAIN (window_kind::moveChild) on macOS: an NSView of ours becomes a subview of another, size kept,
// what it holds with it. The views are made by the test and never shown (no window, so the backing scale is 1 and a point is a pixel).
//
// macOS only (tests/CMakeLists.txt).

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "plugin/ui/window_kind.h"

#import <AppKit/AppKit.h>

#include <cstdint>

namespace {

using feathers::ui::window_kind::canMoveChild;
using feathers::ui::window_kind::destroyChild;
using feathers::ui::window_kind::makeChild;
using feathers::ui::window_kind::moveChild;
using feathers::ui::window_kind::within;

uint64_t idOf(NSView* v) { return static_cast<uint64_t>(reinterpret_cast<uintptr_t>((__bridge void*)v)); }
NSView* viewOf(uint64_t id) { return (__bridge NSView*)reinterpret_cast<void*>(static_cast<uintptr_t>(id)); }

} // namespace

TEST_CASE("window kind on macOS: a plugin's view moves into another view at a place, keeps its size, and goes home") {
	feathers::ui::window_kind::setSwitch(true); // the kind is behind a switch on this platform: `canMoveChild` follows it
	NSView* home = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 200, 300)];
	NSView* editor = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 200, 300)];
	CHECK(canMoveChild());

	const uint64_t view = makeChild(idOf(home), 10, 20, 50, 60);
	REQUIRE(view != 0);
	REQUIRE((viewOf(view).superview == home));

	SUBCASE("it stands in the editor's view at (7, 9) from the top, as big as it was") {
		REQUIRE(moveChild(view, idOf(editor), 7, 9));
		CHECK((viewOf(view).superview == editor));
		const NSRect f = viewOf(view).frame;
		CHECK(f.size.width == 50);
		CHECK(f.size.height == 60);
		CHECK(f.origin.x == 7);
		CHECK(f.origin.y == 300 - (9 + 60)); // the view is not flipped: its y runs up from the bottom
		CHECK(within(view, idOf(editor)));
		CHECK_FALSE(within(view, idOf(home)));
	}
	SUBCASE("home again, where it is asked to stand") {
		REQUIRE(moveChild(view, idOf(editor), 7, 9));
		REQUIRE(moveChild(view, idOf(home), 11, 13));
		CHECK((viewOf(view).superview == home));
		CHECK(viewOf(view).frame.origin.x == 11);
		CHECK(viewOf(view).frame.origin.y == 300 - (13 + 60));
	}
	SUBCASE("what stands inside it goes along") {
		NSView* inner = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 20, 20)];
		[viewOf(view) addSubview:inner];
		REQUIRE(moveChild(view, idOf(editor), 0, 0));
		CHECK([inner isDescendantOf:editor]);
		CHECK((inner.superview == viewOf(view)));
	}
	SUBCASE("it is not moved into itself or into what it holds, and nothing is moved from or to nothing") {
		NSView* inner = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 20, 20)];
		[viewOf(view) addSubview:inner];
		CHECK_FALSE(moveChild(view, view, 0, 0));
		CHECK_FALSE(moveChild(view, idOf(inner), 0, 0));
		CHECK_FALSE(moveChild(view, 0, 0, 0));
		CHECK_FALSE(moveChild(0, idOf(home), 0, 0));
		CHECK((viewOf(view).superview == home));
	}
	destroyChild(view);
}
