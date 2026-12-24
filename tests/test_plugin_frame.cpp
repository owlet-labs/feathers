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

// THE FOCUS MODEL OF A HOSTED EDITOR'S FRAME (X11), read from the real X window's properties, as a window manager reads them. Under the private display
// (scripts/venue-xvfb.sh); with no display the cases say so and pass.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"
#include "sigpipe_trace.h"

#include "hosting/plugin_frame.h"

#if defined(__linux__)
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>

#include <cstdlib>

namespace {
struct Probe {
	Display* display = XOpenDisplay(nullptr);
	~Probe() {
		if (display != nullptr) {
			XCloseDisplay(display);
		}
	}
};

bool protocolsHave(Display* display, Window window, const char* name, bool* any) {
	Atom* list = nullptr;
	int count = 0;
	*any = XGetWMProtocols(display, window, &list, &count) != 0;
	bool found = false;
	const Atom wanted = XInternAtom(display, name, False);
	for (int i = 0; *any && i < count; ++i) {
		found = found || list[i] == wanted;
	}
	if (list != nullptr) {
		XFree(list);
	}
	return found;
}
} // namespace

TEST_CASE("a hosted editor's frame is a no-input window: WM_HINTS input is False and WM_TAKE_FOCUS is not offered, so a window manager never focuses it") {
	Probe x;
	if (x.display == nullptr) {
		if (std::getenv("DISPLAY") != nullptr) {
			FAIL("a display is named and does not answer");
		}
		MESSAGE("no display: run under scripts/venue-xvfb.sh");
		return;
	}
	auto frame = feathers::hosting::PluginFrame::create(0, "hint", 200, 120, 1.0);
	REQUIRE(frame != nullptr);
	const Window window = static_cast<Window>(frame->windowId());
	XSync(x.display, False);

	// THE PROPERTY, as the window manager reads it
	XWMHints* hints = XGetWMHints(x.display, window);
	REQUIRE(hints != nullptr);
	CHECK((hints->flags & InputHint) != 0);
	CHECK(hints->input == False);
	XFree(hints);

	// the "no input" model is input = False AND no WM_TAKE_FOCUS (with it, the model is "locally active": the window manager would offer the focus)
	bool any = false;
	CHECK_FALSE(protocolsHave(x.display, window, "WM_TAKE_FOCUS", &any));
	// the close request still reaches us
	CHECK(protocolsHave(x.display, window, "WM_DELETE_WINDOW", &any));

	// and it stands once the window is shown
	frame->show();
	XSync(x.display, False);
	hints = XGetWMHints(x.display, window);
	REQUIRE(hints != nullptr);
	CHECK(hints->input == False);
	XFree(hints);
}

// WHAT THIS CAN AND CANNOT SHOW: the private display has no window manager, so only a client's own XSetInputFocus can move the focus. This guards that the frame makes no such
// call; the hint above is what keeps a window manager from focusing it.
TEST_CASE("the frame does not set the X input focus itself: showing it leaves the focus where it was (no window manager here)") {
	Probe x;
	if (x.display == nullptr) {
		MESSAGE("no display: run under scripts/venue-xvfb.sh");
		return;
	}
	Window before = 0;
	int revertBefore = 0;
	XGetInputFocus(x.display, &before, &revertBefore);
	auto frame = feathers::hosting::PluginFrame::create(0, "focus", 200, 120, 1.0);
	REQUIRE(frame != nullptr);
	frame->show();
	XSync(x.display, False);
	Window after = 0;
	int revertAfter = 0;
	XGetInputFocus(x.display, &after, &revertAfter);
	CHECK(after == before);
	CHECK(after != static_cast<Window>(frame->windowId()));
	CHECK(after != static_cast<Window>(frame->contentWindow()));
}
#else
TEST_CASE("the frame's focus model is X11 only") {}
#endif
