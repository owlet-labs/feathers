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
// THE KEYBOARD IN A WINDOW OF OUR OWN KIND: handed back from a plugin's window when the pointer leaves, left with the plugin while a window of its own is
// under the pointer or somebody holds the pointer, and taken by a text field of ours only while it types. X11 only; its own file, for Xlib's macros.

#include "devices/devices_common.h"

#include "plugin/ui/keyboard_claim.h"
#include "plugin/ui/window_kind.h"

#if defined(__linux__)

#include "x_turn.h"

#include <cstdlib>

#include <X11/Xlib.h>
#include <X11/Xutil.h>

namespace {

/// A HOST'S WINDOW AND A PLUGIN'S, over our window kind: connections of their own, as separate clients have.
struct KeyboardVenue {
	const feathers::test::XTurn turn; // first in, last out: every case here moves the focus or the pointer
	Display* host = XOpenDisplay(nullptr);
	Display* plugin = XOpenDisplay(nullptr);
	visage::ApplicationWindow shell;
	Window ours = 0;
	Window child = 0;
	Window hostWindow = 0;
	Window inside = 0;
	KeyboardVenue() {
		REQUIRE(host != nullptr);
		REQUIRE(plugin != nullptr);
		hostWindow = XCreateSimpleWindow(host, DefaultRootWindow(host), 600, 400, 100, 100, 0, 0, 0);
		XMapWindow(host, hostWindow);
		XSync(host, 0);
		ours = ui::window_kind::show(shell, 300, 200, 0);
		ui::window_kind::raise(ours);
		ui::window_kind::moveTo(ours, 0, 0);
		child = ui::window_kind::makeChild(ours, 10, 30, 280, 160);
		inside = XCreateSimpleWindow(plugin, child, 0, 0, 280, 160, 0, 0, 0);
		XMapWindow(plugin, inside);
		XSync(plugin, 0);
		XSetInputFocus(host, hostWindow, RevertToParent, CurrentTime);
		XSync(host, 0);
		point(50, 60);
		beat(); // the owner of the keyboard is seen
		XSetInputFocus(plugin, inside, RevertToParent, CurrentTime); // the plugin takes it
		XSync(plugin, 0);
	}
	~KeyboardVenue() {
		ui::window_kind::destroyChild(child);
		XCloseDisplay(plugin);
		XCloseDisplay(host);
	}
	void point(int x, int y) {
		XWarpPointer(host, 0, DefaultRootWindow(host), 0, 0, 0, 0, x, y);
		XSync(host, 0);
	}
	void beat() { ui::window_kind::handKeyboardBack(ours, child); }
	Window focus() {
		Window at = 0;
		int revert = 0;
		XGetInputFocus(host, &at, &revert);
		return at;
	}
	/// A window of `client`'s at (400, 50), as a popup or a second window is.
	Window popup(Display* client, bool overrideRedirect, Window transientFor) {
		XSetWindowAttributes attributes {};
		attributes.override_redirect = overrideRedirect ? 1 : 0;
		const Window w = XCreateWindow(client, DefaultRootWindow(client), 400, 50, 80, 80, 0, CopyFromParent, InputOutput, CopyFromParent, CWOverrideRedirect, &attributes);
		if (transientFor != 0) {
			XSetTransientForHint(client, w, transientFor);
		}
		XMapRaised(client, w);
		XSync(client, 0);
		return w;
	}
};

} // namespace

TEST_CASE("the keyboard a plugin's window took goes back to its owner when the pointer leaves") {
	if (std::getenv("DISPLAY") == nullptr) {
		return;
	}
	KeyboardVenue v;
	v.beat();
	CHECK(v.focus() == v.inside); // the pointer is on the window: the plugin keeps it
	v.point(500, 500);
	v.beat();
	CHECK(v.focus() == v.hostWindow);
}

TEST_CASE("the keyboard stays with the plugin while the pointer is on a window of its own or somebody holds the pointer") {
	if (std::getenv("DISPLAY") == nullptr) {
		return;
	}
	KeyboardVenue v;
	// AN OVERRIDE-REDIRECT POPUP OF THE PLUGIN'S OWN CLIENT under the pointer.
	const Window menu = v.popup(v.plugin, true, 0);
	v.point(420, 70);
	v.beat();
	CHECK(v.focus() == v.inside);
	XDestroyWindow(v.plugin, menu);
	// A SECOND WINDOW OF ITS OWN, transient for the child it was given.
	const Window second = v.popup(v.plugin, false, static_cast<Window>(v.child));
	v.beat();
	CHECK(v.focus() == v.inside);
	XDestroyWindow(v.plugin, second);
	// ANOTHER CLIENT'S POPUP IS NOT THE PLUGIN'S.
	const Window theirs = v.popup(v.host, true, 0);
	v.beat();
	CHECK(v.focus() == v.hostWindow);
	XDestroyWindow(v.host, theirs);
	// THE POINTER GRABBED (the plugin's own menu grabbing it, wherever it is).
	XSetInputFocus(v.plugin, v.inside, RevertToParent, CurrentTime);
	XSync(v.plugin, 0);
	v.point(500, 500);
	REQUIRE(XGrabPointer(v.plugin, v.inside, 0, ButtonReleaseMask, GrabModeAsync, GrabModeAsync, 0, 0, CurrentTime) == GrabSuccess);
	XSync(v.plugin, 0);
	v.beat();
	CHECK(v.focus() == v.inside);
	XUngrabPointer(v.plugin, CurrentTime);
	XSync(v.plugin, 0);
	v.beat();
	CHECK(v.focus() == v.hostWindow);
}

TEST_CASE("a text field in a window of our kind takes the keyboard while it types and gives it back") {
	if (std::getenv("DISPLAY") == nullptr) {
		return;
	}
	const feathers::test::XTurn turn;
	Display* host = XOpenDisplay(nullptr);
	REQUIRE(host != nullptr);
	const Window hostWindow = XCreateSimpleWindow(host, DefaultRootWindow(host), 600, 400, 100, 100, 0, 0, 0);
	XMapWindow(host, hostWindow);
	XSetInputFocus(host, hostWindow, RevertToParent, CurrentTime);
	XSync(host, 0);
	visage::ApplicationWindow shell;
	visage::Frame field;
	shell.addChild(&field);
	const uint64_t ours = ui::window_kind::show(shell, 300, 200, 0);
	REQUIRE(ours != 0);
	ui::window_kind::raise(ours);
	const auto focus = [&] {
		Window at = 0;
		int revert = 0;
		XGetInputFocus(host, &at, &revert);
		return static_cast<uint64_t>(at);
	};
	CHECK(focus() == static_cast<uint64_t>(hostWindow)); // at rest the host keeps its keys
	{
		const ui::KeyboardClaim typing(field);
		XSync(host, 0);
		CHECK(focus() == ours);
	}
	ui::pollKeyboardClaims();
	XSync(host, 0);
	CHECK(focus() == static_cast<uint64_t>(hostWindow));
	shell.removeChild(&field);
	XDestroyWindow(host, hostWindow);
	XCloseDisplay(host);
}

#endif
