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

// A PLUGIN'S VIEW MOVED INTO ANOTHER WINDOW AND HOME AGAIN (window_kind::moveChild) on Windows, read from the window system's own answers (GetParent and
// the child's rectangle against its parent), never from our account. The windows are made by the test and stay out of sight.
//
// Windows only (tests/CMakeLists.txt).

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "plugin/ui/window_kind.h"

#include <windows.h>

#include <cstdint>

namespace {

using feathers::ui::window_kind::canMoveChild;
using feathers::ui::window_kind::destroyChild;
using feathers::ui::window_kind::exists;
using feathers::ui::window_kind::makeChild;
using feathers::ui::window_kind::moveChild;
using feathers::ui::window_kind::within;

uint64_t idOf(HWND w) { return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(w)); }
HWND hwndOf(uint64_t id) { return reinterpret_cast<HWND>(static_cast<uintptr_t>(id)); }

HWND make(DWORD style, int x, int y, int width, int height, HWND parent) {
	return CreateWindowExW(0, L"STATIC", L"", style, x, y, width, height, parent, nullptr, GetModuleHandleW(nullptr), nullptr);
}

/// WHERE `w` STANDS IN `in`'s client area.
POINT placeIn(HWND w, HWND in) {
	RECT r {};
	GetWindowRect(w, &r);
	POINT p { r.left, r.top };
	ScreenToClient(in, &p);
	return p;
}

SIZE sizeOf(HWND w) {
	RECT r {};
	GetWindowRect(w, &r);
	return { r.right - r.left, r.bottom - r.top };
}

} // namespace

TEST_CASE("window kind on Windows: a plugin's view moves into another window at a place, keeps its size, and goes home") {
	feathers::ui::window_kind::setSwitch(true); // the kind is behind a switch on this platform: `canMoveChild` follows it
	HWND top = make(WS_OVERLAPPED, 0, 0, 400, 300, nullptr);
	REQUIRE(top != nullptr);
	HWND home = make(WS_CHILD | WS_VISIBLE, 0, 0, 200, 300, top);
	HWND editor = make(WS_CHILD | WS_VISIBLE, 200, 0, 200, 300, top);
	REQUIRE(home != nullptr);
	REQUIRE(editor != nullptr);
	CHECK(canMoveChild());

	const uint64_t view = makeChild(idOf(home), 10, 20, 50, 60);
	REQUIRE(view != 0);
	REQUIRE(GetParent(hwndOf(view)) == home);

	SUBCASE("it stands in the editor's window at (7, 9), as big as it was") {
		REQUIRE(moveChild(view, idOf(editor), 7, 9));
		CHECK(GetParent(hwndOf(view)) == editor);
		const POINT at = placeIn(hwndOf(view), editor);
		CHECK(at.x == 7);
		CHECK(at.y == 9);
		CHECK(sizeOf(hwndOf(view)).cx == 50);
		CHECK(sizeOf(hwndOf(view)).cy == 60);
		CHECK(within(view, idOf(editor)));
		CHECK_FALSE(within(view, idOf(home)));
	}
	SUBCASE("home again, where it is asked to stand") {
		REQUIRE(moveChild(view, idOf(editor), 7, 9));
		REQUIRE(moveChild(view, idOf(home), 11, 13));
		CHECK(GetParent(hwndOf(view)) == home);
		const POINT at = placeIn(hwndOf(view), home);
		CHECK(at.x == 11);
		CHECK(at.y == 13);
		CHECK(within(view, idOf(home)));
	}
	SUBCASE("what stands inside it goes along") {
		HWND inner = make(WS_CHILD | WS_VISIBLE, 0, 0, 20, 20, hwndOf(view));
		REQUIRE(inner != nullptr);
		REQUIRE(moveChild(view, idOf(editor), 0, 0));
		CHECK(IsChild(editor, inner) != 0);
		CHECK(GetParent(inner) == hwndOf(view));
	}
	SUBCASE("a window that is gone is refused, and the view stays where it was") {
		DestroyWindow(editor);
		CHECK_FALSE(moveChild(view, idOf(editor), 1, 1));
		CHECK(GetParent(hwndOf(view)) == home);
		CHECK_FALSE(moveChild(0, idOf(home), 1, 1));
	}
	SUBCASE("it is not moved into itself or into what it holds") {
		HWND inner = make(WS_CHILD | WS_VISIBLE, 0, 0, 20, 20, hwndOf(view));
		REQUIRE(inner != nullptr);
		CHECK_FALSE(moveChild(view, view, 0, 0));
		CHECK_FALSE(moveChild(view, idOf(inner), 0, 0));
		CHECK(GetParent(hwndOf(view)) == home);
	}
	destroyChild(view);
	CHECK_FALSE(exists(view));
	DestroyWindow(top);
}
