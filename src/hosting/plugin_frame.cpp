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

#include "hosting/plugin_frame.h"

#if defined(__linux__)

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <thread>

namespace feathers::hosting {

namespace {

constexpr int kBaseMargin = 6;
/// THE QUIET BORDER: a dark blue-grey a little off the editor's ground.
constexpr unsigned long kQuiet = 0x20232eul;
constexpr unsigned long kQuietEdge = 0x3a3f50ul;

/// THE TOP-LEVEL WINDOW THAT HOLDS `window`, the only kind a window manager keeps another window above: the first one up the tree that a manager manages (it
/// carries `WM_STATE`), and with no such mark the one just under the root. A transient hint naming a child inside the host's window is ignored, and our frame
/// then goes behind the host on its first click.
Window topLevelOf(Display* display, Window window) {
	const Atom managed = XInternAtom(display, "WM_STATE", False);
	for (;;) {
		Atom type = 0;
		int format = 0;
		unsigned long count = 0;
		unsigned long after = 0;
		unsigned char* data = nullptr;
		const int got = XGetWindowProperty(display, window, managed, 0, 0, False, AnyPropertyType, &type, &format, &count, &after, &data);
		if (data != nullptr) {
			XFree(data);
		}
		if (got == Success && type != 0) {
			return window;
		}
		Window root = 0;
		Window parent = 0;
		Window* children = nullptr;
		unsigned int n = 0;
		if (XQueryTree(display, window, &root, &parent, &children, &n) == 0) {
			return window;
		}
		if (children != nullptr) {
			XFree(children);
		}
		if (parent == 0 || parent == root) {
			return window;
		}
		window = parent;
	}
}

// **WHO ANSWERS AN X ERROR WHILE A PLAIN FRAME STANDS.** Xlib reports a failed request on ANY connection of the process through ONE process-wide handler, and its default prints and EXITS. A hosted editor's toolkit
// makes requests on connections of its own, and some fail where a window manager's help is missing (a JUCE editor asks about atoms a manager would have made: BadAtom), or where a window went a moment ahead of
// its thread (baseview: BadWindow). The editor of our own window kind sits under a visage window, and visage answers for the process then (it installs a tolerant handler when the process has none, and leaves a host's
// alone). This frame is the one without a visage window under it (the plain frame: a tool's, a test's, a platform with no window kind of ours), so it takes the same policy: when the handler is still Xlib's default,
// a tolerant one that counts and says the first few is in place for as long as a plain frame stands, and is given back after the last. A handler somebody else has installed is NEVER replaced.
//
// WHAT THIS DOES NOT PROMISE. (1) acquire and release are the calls of frame creation and destruction, which are UI-thread calls: the mutex protects the counters, not the X handler. Looking at the handler
// means putting Xlib's default in place for an instant (XSetErrorHandler(nullptr) returns what stood and installs the default; setting it back returns the default), and a visage install or restore that
// interleaves with that instant on another thread can be lost. (2) A handler installed over ours while a frame stands can later be undone by visage's restore, back to Xlib's default, under a frame still
// standing (and the reverse: ours restoring over a visage handler that was installed meanwhile is avoided only by looking at what stands). (3) XSetIOErrorHandler is not touched: a lost connection (the X
// server gone) still ends the process, which is Xlib's contract for it. (4) A test that must stay strict about X errors reads plainFrameXErrorsSeen(), because a tolerant handler hides what used to die loudly.
namespace {
std::mutex gErrorMutex;
int gFrames = 0;
bool gInstalled = false;
XErrorHandler gPrevious = nullptr;
std::atomic<uint64_t> gErrorsSeen {0};

int tolerantHandler(Display*, XErrorEvent* e) {
	const uint64_t n = ++gErrorsSeen;
	if (n <= 5) {
		std::fprintf(stderr, "feathers: an X error was ignored while a plugin frame is open (request %d.%d, error %d)\n", static_cast<int>(e->request_code), static_cast<int>(e->minor_code), static_cast<int>(e->error_code));
	}
	return 0;
}

void acquireErrorHandler() {
	const std::lock_guard<std::mutex> lock(gErrorMutex);
	if (gFrames++ != 0) {
		return;
	}
	XErrorHandler current = XSetErrorHandler(nullptr); // this installs Xlib's default and returns what stood
	XErrorHandler xlibDefault = XSetErrorHandler(current); // and this puts it back and returns the default
	gInstalled = current == xlibDefault;
	if (gInstalled) {
		gPrevious = current;
		XSetErrorHandler(&tolerantHandler);
	}
}

void releaseErrorHandler() {
	const std::lock_guard<std::mutex> lock(gErrorMutex);
	if (--gFrames != 0 || !gInstalled) {
		return;
	}
	gInstalled = false;
	XErrorHandler current = XSetErrorHandler(gPrevious);
	if (current != &tolerantHandler) {
		XSetErrorHandler(current); // somebody replaced ours since: theirs stays
	}
}
} // namespace

class FrameX11 final : public PluginFrame {
public:
	FrameX11(Display* display, uint64_t transientFor, const std::string& title, uint32_t w, uint32_t h, double scale)
	    : display_(display), margin_(std::max(1, static_cast<int>(std::ceil(kBaseMargin * scale)))), width_(w), height_(h) {
		acquireErrorHandler();
		const int screen = DefaultScreen(display_);
		frame_ = XCreateSimpleWindow(display_, RootWindow(display_, screen), 40, 40, w + 2u * margin_, h + 2u * margin_, 0, 0, kQuiet);
		content_ = XCreateSimpleWindow(display_, frame_, margin_, margin_, w, h, 0, 0, 0);
		XSelectInput(display_, frame_, ExposureMask | StructureNotifyMask | KeyPressMask);
		gc_ = XCreateGC(display_, frame_, 0, nullptr);
		deleteAtom_ = XInternAtom(display_, "WM_DELETE_WINDOW", False);
		XSetWMProtocols(display_, frame_, &deleteAtom_, 1); // WM_DELETE_WINDOW ONLY: no WM_TAKE_FOCUS, which is half of the "no input" focus model below
		// THE "NO INPUT" FOCUS MODEL (ICCCM 4.1.7): input = False and no WM_TAKE_FOCUS, so a window manager never gives this window the X focus, when it maps and
		// when it is clicked. The DAW keeps its keys (Space is the transport) while a hosted editor is open: a hosted plugin's window is a foreign client's, and
		// the focus on it takes every key the DAW would have had. A plugin that wants the focus for itself (a text field) still sets it on its own window; that
		// is the plugin's call, not the window manager's, and the hint does not stand in its way.
		XWMHints* hints = XAllocWMHints();
		if (hints != nullptr) {
			hints->flags = InputHint;
			hints->input = False;
			XSetWMHints(display_, frame_, hints);
			XFree(hints);
		}
		if (transientFor != 0) {
			XSetTransientForHint(display_, frame_, topLevelOf(display_, static_cast<Window>(transientFor)));
		}
		setTitle(title);
		XMapWindow(display_, content_); // the content is mapped inside the frame; the frame itself is shown by `show`
		XFlush(display_);
	}

	~FrameX11() override {
		// THE PLUGIN'S WINDOW IS GONE BEFORE THIS (the owner closes the editor first), and so is nothing of ours referenced after it.
		// A plugin whose gui.destroy only ASKS its window thread to close (baseview, under nih-plug) returns while its child window of ours still exists and is
		// still being drawn into: destroying the frame now destroys that child under the thread, which then fails with BadDrawable and can take the process down.
		// So the frame waits, bounded, until nothing is left inside the content window.
		waitForChildrenGone();
		XFreeGC(display_, gc_);
		XDestroyWindow(display_, frame_);
		XFlush(display_);
		XCloseDisplay(display_);
		releaseErrorHandler();
	}

	/// Until the content window has no child (the plugin has destroyed its own window), at most about two seconds.
	void waitForChildrenGone() {
		for (int i = 0; i < 400; ++i) {
			XSync(display_, False);
			Window root = 0, parent = 0;
			Window* children = nullptr;
			unsigned int n = 0;
			if (XQueryTree(display_, content_, &root, &parent, &children, &n) == 0) {
				return;
			}
			if (children != nullptr) {
				XFree(children);
			}
			if (n == 0) {
				return;
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
		}
	}

	uint64_t contentWindow() const override { return static_cast<uint64_t>(content_); }
	uint64_t windowId() const override { return static_cast<uint64_t>(frame_); }
	Rect contentRect() const override { return { margin_, margin_, static_cast<int>(width_), static_cast<int>(height_) }; }
	int margin() const override { return margin_; }

	void setContentSize(uint32_t w, uint32_t h) override {
		width_ = w;
		height_ = h;
		XResizeWindow(display_, content_, w, h);
		XResizeWindow(display_, frame_, w + 2u * margin_, h + 2u * margin_);
		XFlush(display_);
	}

	void show() override {
		XMapRaised(display_, frame_);
		XFlush(display_);
		draw();
	}
	void hide() override {
		XUnmapWindow(display_, frame_);
		XFlush(display_);
	}
	void setTitle(const std::string& title) override {
		XStoreName(display_, frame_, title.c_str());
		const Atom name = XInternAtom(display_, "_NET_WM_NAME", False);
		const Atom utf8 = XInternAtom(display_, "UTF8_STRING", False);
		XChangeProperty(display_, frame_, name, utf8, 8, PropModeReplace, reinterpret_cast<const unsigned char*>(title.c_str()),
		                static_cast<int>(title.size()));
		XFlush(display_);
	}

	void setGlow(bool on, uint32_t rgb) override {
		glow_ = on;
		glowRgb_ = rgb & 0xFFFFFFu;
		draw();
	}
	bool glow() const override { return glow_; }

	int fd() const override { return ConnectionNumber(display_); }

	void pump() override {
		while (XPending(display_) > 0) {
			XEvent e;
			XNextEvent(display_, &e);
			switch (e.type) {
			case Expose:
				if (e.xexpose.window == frame_ && e.xexpose.count == 0) {
					draw();
				}
				break;
			case ClientMessage:
				if (static_cast<Atom>(e.xclient.data.l[0]) == deleteAtom_ && callbacks_.closeRequested != nullptr) {
					callbacks_.closeRequested(callbacks_.ctx);
				}
				break;
			case KeyPress:
				if (XLookupKeysym(&e.xkey, 0) == XK_Escape && callbacks_.escape != nullptr) {
					callbacks_.escape(callbacks_.ctx);
				}
				break;
			default: break;
			}
		}
	}

	bool pixelAt(int x, int y, uint32_t* rgb) const override {
		XSync(display_, False);
		XImage* image = XGetImage(display_, frame_, x, y, 1, 1, AllPlanes, ZPixmap);
		if (image == nullptr) {
			return false;
		}
		*rgb = static_cast<uint32_t>(XGetPixel(image, 0, 0)) & 0xFFFFFFu;
		XDestroyImage(image);
		return true;
	}

private:
	/// THE MARGIN, IN FOUR STRIPS (the content window covers the rest): the glow fills it while armed, the quiet border otherwise, and a one-pixel edge
	/// against the editor so it reads as a frame either way.
	void draw() {
		const int w = static_cast<int>(width_) + 2 * margin_;
		const int h = static_cast<int>(height_) + 2 * margin_;
		const unsigned long fill = glow_ ? static_cast<unsigned long>(glowRgb_) : kQuiet;
		XSetForeground(display_, gc_, fill);
		XFillRectangle(display_, frame_, gc_, 0, 0, static_cast<unsigned>(w), static_cast<unsigned>(margin_));
		XFillRectangle(display_, frame_, gc_, 0, h - margin_, static_cast<unsigned>(w), static_cast<unsigned>(margin_));
		XFillRectangle(display_, frame_, gc_, 0, margin_, static_cast<unsigned>(margin_), static_cast<unsigned>(h - 2 * margin_));
		XFillRectangle(display_, frame_, gc_, w - margin_, margin_, static_cast<unsigned>(margin_), static_cast<unsigned>(h - 2 * margin_));
		XSetForeground(display_, gc_, glow_ ? fill : kQuietEdge);
		XDrawRectangle(display_, frame_, gc_, 0, 0, static_cast<unsigned>(w - 1), static_cast<unsigned>(h - 1));
		XFlush(display_);
	}

	Display* display_ = nullptr;
	Window frame_ = 0;
	Window content_ = 0;
	GC gc_ = nullptr;
	Atom deleteAtom_ = 0;
	int margin_ = 0;
	uint32_t width_ = 0;
	uint32_t height_ = 0;
	bool glow_ = false;
	uint32_t glowRgb_ = 0;
};

} // namespace

uint64_t plainFrameXErrorsSeen() noexcept { return gErrorsSeen.load(); }

std::unique_ptr<PluginFrame> PluginFrame::create(uint64_t transientFor, const std::string& title, uint32_t contentWidth, uint32_t contentHeight,
                                                 double scale) {
	Display* display = XOpenDisplay(nullptr);
	if (display == nullptr || contentWidth == 0 || contentHeight == 0) {
		if (display != nullptr) {
			XCloseDisplay(display);
		}
		return nullptr;
	}
	return std::make_unique<FrameX11>(display, transientFor, title, contentWidth, contentHeight, scale);
}

} // namespace feathers::hosting

#elif !defined(_WIN32) && !defined(__APPLE__)

namespace feathers::hosting {

// NO FRAME ON THIS PLATFORM: the device then offers no editor. (Windows: plugin_frame_win32.cpp. macOS: plugin_frame_cocoa.mm.)
std::unique_ptr<PluginFrame> PluginFrame::create(uint64_t, const std::string&, uint32_t, uint32_t, double) { return nullptr; }

} // namespace feathers::hosting

#endif
