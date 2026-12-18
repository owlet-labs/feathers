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
#include "plugin/ui/window_kind.h"

#include <visage_app/application_window.h>
#include <visage_windowing/windowing.h>

#include <atomic>
#include <string>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <vector>

#if defined(__linux__)
// (after visage: Xlib's macros collide with its names)
#include <X11/Xatom.h>
#include <X11/cursorfont.h>
#include <dlfcn.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#endif

namespace feathers::ui::window_kind {

void applyScale(visage::ApplicationWindow& window, float scale, int width, int height) {
	visage::Window* native = window.window();
	if (native == nullptr || !(scale > 0.0f) || width <= 0 || height <= 0) {
		return;
	}
	if (native->drawScale() != scale) {
#if defined(__APPLE__)
		native->setContentScale(scale / native->dpiScale()); // the window's own scale is the display's backing scale: the editor's rides on top
#else
		native->setDpiScale(scale);
#endif
		native->handleResized(width, height + 1); // the top frame reads the scale only when laid out at other bounds
	}
	native->handleResized(width, height);
}

#if !defined(__APPLE__)
float drawScaleFor(uint64_t, float editorScale, uint64_t) {
	return editorScale;
}

double screenUnitsPerLogical(uint64_t, float editorScale) {
	return editorScale;
}
#endif

float scaleOf(const visage::ApplicationWindow& window) {
	return window.window() != nullptr ? window.window()->drawScale() : 0.0f;
}

namespace {
std::atomic<bool> gSwitch { false };
std::atomic<bool> gSwitchableForTest { false };
} // namespace

bool switchable() noexcept {
#if defined(_WIN32) || defined(__APPLE__)
	return true;
#else
	return gSwitchableForTest.load(std::memory_order_relaxed);
#endif
}

void setSwitch(bool on) noexcept { gSwitch.store(on, std::memory_order_relaxed); }

void setSwitchableForTest(bool on) noexcept { gSwitchableForTest.store(on, std::memory_order_relaxed); }

bool switchedOn() noexcept {
	if (!switchable()) {
		return true;
	}
	if (const char* e = std::getenv("FEATHERS_PLUGIN_WINDOW"); e != nullptr && (e[0] == '0' || e[0] == '1') && e[1] == '\0') {
		return e[0] == '1';
	}
	return gSwitch.load(std::memory_order_relaxed);
}

#if defined(__linux__)

namespace {

/// OUR OWN CONNECTION, for properties, moving and child windows; visage keeps its own for drawing.
::Display* display() {
	static ::Display* d = XOpenDisplay(nullptr);
	return d;
}

::Atom atom(const char* name) { return XInternAtom(display(), name, False); }

bool hasProperty(::Window w, ::Atom property) {
	::Atom type = 0;
	int format = 0;
	unsigned long n = 0;
	unsigned long after = 0;
	unsigned char* data = nullptr;
	const int result = XGetWindowProperty(display(), w, property, 0, 0, False, AnyPropertyType, &type, &format, &n, &after, &data);
	if (data != nullptr) {
		XFree(data);
	}
	return result == Success && type != 0;
}

/// The client top-level that holds `w`: the first window up the tree the window manager manages (WM_STATE), else the root's child.
::Window topLevelOf(::Window w) {
	while (w != 0) {
		if (hasProperty(w, atom("WM_STATE"))) {
			return w;
		}
		::Window root = 0;
		::Window parent = 0;
		::Window* children = nullptr;
		unsigned count = 0;
		if (XQueryTree(display(), w, &root, &parent, &children, &count) == 0) {
			return 0;
		}
		if (children != nullptr) {
			XFree(children);
		}
		if (parent == 0 || parent == root) {
			return w;
		}
		w = parent;
	}
	return 0;
}

bool isShown(::Window w) {
	XWindowAttributes attributes {};
	return XGetWindowAttributes(display(), w, &attributes) != 0 && attributes.map_state == IsViewable;
}

} // namespace

bool available() noexcept { return switchedOn() && display() != nullptr; }

bool systemDrag(uint64_t) { return false; }
double pixelsPerPluginUnit(uint64_t) noexcept { return 1.0; }
void keepHostLoop(uint64_t) {}

uint64_t topLevel(uint64_t window) { return display() != nullptr && window != 0 ? static_cast<uint64_t>(topLevelOf(static_cast<::Window>(window))) : 0; }

bool viewable(uint64_t window) { return display() != nullptr && window != 0 && isShown(static_cast<::Window>(window)); }

uint64_t show(visage::ApplicationWindow& window, int width, int height, uint64_t transientFor) {
	if (display() == nullptr || width <= 0 || height <= 0) {
		return 0;
	}
	// visage creates and maps in one call, so the window is first made one the window manager ignores (a popup: override-redirect), then handed to it with our
	// hints in place before it sees it.
	window.setWindowDecoration(visage::Window::Decoration::Popup);
	window.show(visage::Dimension::nativePixels(width), visage::Dimension::nativePixels(height));
	if (window.window() == nullptr) {
		return 0;
	}
	const auto w = static_cast<::Window>(reinterpret_cast<uintptr_t>(window.window()->nativeHandle()));
	::Display* d = display();
	XSync(d, False);
	XUnmapWindow(d, w);
	XSetWindowAttributes attributes {};
	attributes.override_redirect = False;
	XChangeWindowAttributes(d, w, CWOverrideRedirect, &attributes);
	XWMHints hints {};
	hints.flags = InputHint;
	hints.input = False;
	XSetWMHints(d, w, &hints);
	::Atom closeOnly = atom("WM_DELETE_WINDOW"); // and no WM_TAKE_FOCUS: the "no input" model
	XSetWMProtocols(d, w, &closeOnly, 1);
	const long motif[5] = { 2, 0, 0, 0, 0 }; // no decorations
	XChangeProperty(d, w, atom("_MOTIF_WM_HINTS"), atom("_MOTIF_WM_HINTS"), 32, PropModeReplace, reinterpret_cast<const unsigned char*>(motif), 5);
	const ::Atom type = atom("_NET_WM_WINDOW_TYPE_UTILITY");
	XChangeProperty(d, w, atom("_NET_WM_WINDOW_TYPE"), XA_ATOM, 32, PropModeReplace, reinterpret_cast<const unsigned char*>(&type), 1);
	const long userTime = 0; // do not take focus on mapping
	XChangeProperty(d, w, atom("_NET_WM_USER_TIME"), XA_CARDINAL, 32, PropModeReplace, reinterpret_cast<const unsigned char*>(&userTime), 1);
	if (const ::Window top = transientFor != 0 ? topLevelOf(static_cast<::Window>(transientFor)) : 0; top != 0) {
		XSetTransientForHint(d, w, top);
	}
	XSync(d, False);
	return w; // out of sight until `raise`: the caller puts it where it belongs, at its size, first
}

void resize(visage::ApplicationWindow& window, int width, int height) {
	window.setWindowDimensions(visage::Dimension::nativePixels(width), visage::Dimension::nativePixels(height));
	if (window.window() != nullptr && display() != nullptr) {
		XResizeWindow(display(), static_cast<::Window>(reinterpret_cast<uintptr_t>(window.window()->nativeHandle())), static_cast<unsigned>(width),
		              static_cast<unsigned>(height));
		XSync(display(), False);
	}
}

bool position(uint64_t window, int* x, int* y) {
	::Window child = 0;
	return display() != nullptr && window != 0
	       && XTranslateCoordinates(display(), static_cast<::Window>(window), DefaultRootWindow(display()), 0, 0, x, y, &child) != 0;
}

void moveTo(uint64_t window, int x, int y) {
	if (display() != nullptr && window != 0) {
		XMoveWindow(display(), static_cast<::Window>(window), x, y);
		XFlush(display());
	}
}

bool pointer(int* x, int* y) {
	::Window root = 0;
	::Window child = 0;
	int wx = 0;
	int wy = 0;
	unsigned mask = 0;
	return display() != nullptr && XQueryPointer(display(), DefaultRootWindow(display()), &root, &child, x, y, &wx, &wy, &mask) != 0;
}

void raise(uint64_t window) {
	if (display() != nullptr && window != 0) {
		XMapRaised(display(), static_cast<::Window>(window));
		XSync(display(), False);
	}
}

void hide(uint64_t window) {
	if (display() != nullptr && window != 0) {
		XUnmapWindow(display(), static_cast<::Window>(window));
		XSync(display(), False);
	}
}

void setTransient(uint64_t window, uint64_t transientFor) {
	if (display() == nullptr || window == 0 || transientFor == 0) {
		return;
	}
	if (const ::Window top = topLevelOf(static_cast<::Window>(transientFor)); top != 0) {
		XSetTransientForHint(display(), static_cast<::Window>(window), top);
		XFlush(display());
	}
}

uint64_t makeChild(uint64_t window, int x, int y, int width, int height) {
	if (display() == nullptr || window == 0 || width <= 0 || height <= 0) {
		return 0;
	}
	const ::Window child = XCreateSimpleWindow(display(), static_cast<::Window>(window), x, y, static_cast<unsigned>(width), static_cast<unsigned>(height), 0, 0, 0);
	XMapWindow(display(), child);
	XSync(display(), False);
	return child;
}

void placeChild(uint64_t child, int x, int y, int width, int height) {
	if (display() != nullptr && child != 0 && width > 0 && height > 0) {
		XMoveResizeWindow(display(), static_cast<::Window>(child), x, y, static_cast<unsigned>(width), static_cast<unsigned>(height));
		XRaiseWindow(display(), static_cast<::Window>(child));
		XSync(display(), False);
	}
}

void setChildShown(uint64_t child, bool shown) {
	if (display() != nullptr && child != 0) {
		(void)(shown ? XMapWindow(display(), static_cast<::Window>(child)) : XUnmapWindow(display(), static_cast<::Window>(child)));
		XSync(display(), False);
	}
}

void destroyChild(uint64_t child) {
	if (display() != nullptr && child != 0) {
		XDestroyWindow(display(), static_cast<::Window>(child));
		XSync(display(), False);
	}
}

namespace {

/// A REQUEST ON A WINDOW THAT MAY HAVE GONE: its refusal is counted rather than left to the process's handler, which ends the process.
class Refusals {
public:
	Refusals() {
		XSync(display(), False);
		count() = 0;
		before() = XSetErrorHandler(&Refusals::handle);
	}
	~Refusals() { XSetErrorHandler(before()); }
	Refusals(const Refusals&) = delete;
	Refusals& operator=(const Refusals&) = delete;
	[[nodiscard]] bool none() const {
		XSync(display(), False);
		return count() == 0;
	}

private:
	static int& count() {
		static int n = 0;
		return n;
	}
	static XErrorHandler& before() {
		static XErrorHandler h = nullptr;
		return h;
	}
	static int handle(::Display* d, XErrorEvent* error) {
		if (d == display()) {
			++count();
			return 0;
		}
		return before() != nullptr ? before()(d, error) : 0;
	}
};

} // namespace

bool exists(uint64_t window) {
	if (display() == nullptr || window == 0) {
		return false;
	}
	const Refusals refusals;
	XWindowAttributes a {};
	return XGetWindowAttributes(display(), static_cast<::Window>(window), &a) != 0 && refusals.none();
}

bool canMoveChild() noexcept { return available(); }

bool moveChild(uint64_t child, uint64_t parent, int x, int y) {
	if (display() == nullptr || child == 0 || parent == 0) {
		return false;
	}
	const Refusals refusals;
	XReparentWindow(display(), static_cast<::Window>(child), static_cast<::Window>(parent), x, y);
	return refusals.none();
}

namespace {

bool isWithin(::Window w, ::Window ancestor) {
	while (w != 0 && w != PointerRoot) {
		if (w == ancestor) {
			return true;
		}
		::Window root = 0;
		::Window parent = 0;
		::Window* children = nullptr;
		unsigned count = 0;
		if (XQueryTree(display(), w, &root, &parent, &children, &count) == 0) {
			return false;
		}
		if (children != nullptr) {
			XFree(children);
		}
		if (parent == root) {
			return false;
		}
		w = parent;
	}
	return false;
}

/// The first window the plugin put in the child it was given, or 0.
::Window pluginWindowIn(::Window child) {
	::Window root = 0;
	::Window parent = 0;
	::Window* children = nullptr;
	unsigned count = 0;
	::Window found = 0;
	if (child != 0 && XQueryTree(display(), child, &root, &parent, &children, &count) != 0 && children != nullptr) {
		found = count > 0 ? children[0] : 0;
		XFree(children);
	}
	return found;
}

/// THE SHAPE OF THE POINTER NOW, as the server shows it: asked of XFixes, which is opened by name when first wanted and not linked (the plugin's NEEDED list stays as it is, and a
/// machine with no libXfixes, or a server with no XFIXES, answers Unknown, which the caller treats as the rule it had before).
enum class CursorKind { Unknown, Text, Other };

struct FixesImage { // XFixesCursorImage of Xfixes.h, which the build does not need to have
	short x, y;
	unsigned short width, height, xhot, yhot;
	unsigned long serial;
	unsigned long* pixels;
	Atom atom;
	const char* name;
};

FixesImage* fixesImage(::Display* d) {
	using Get = FixesImage* (*)(::Display*);
	static Get get = [] {
		void* lib = dlopen("libXfixes.so.3", RTLD_LAZY | RTLD_LOCAL);
		return lib != nullptr ? reinterpret_cast<Get>(dlsym(lib, "XFixesGetCursorImage")) : nullptr;
	}();
	return get != nullptr ? get(d) : nullptr;
}

bool sameGlyph(const FixesImage& a, const std::vector<unsigned long>& pixels, unsigned w, unsigned h) {
	return a.width == w && a.height == h && std::memcmp(a.pixels, pixels.data(), pixels.size() * sizeof(unsigned long)) == 0;
}

/// IS THE CURSOR OVER THE POINTER A TEXT CURSOR? By its name where the server's theme gives one ("xterm", "text", "ibeam"), else by its pixels against the server's own XC_xterm, which is
/// what JUCE's IBeamCursor maps to (juce_XWindowSystem_linux.cpp: XCreateFontCursor(XC_xterm)); the reference is shown by a pointer grab of ours, once, and read back.
CursorKind cursorKind(::Display* d, ::Window w) {
	FixesImage* now = fixesImage(d);
	if (now == nullptr) {
		return CursorKind::Unknown;
	}
	CursorKind kind = CursorKind::Unknown;
	if (now->name != nullptr && now->name[0] != '\0') {
		std::string name = now->name;
		for (char& c : name) {
			c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
		}
		kind = (name == "xterm" || name == "text" || name == "ibeam" || name == "i-beam") ? CursorKind::Text : CursorKind::Other;
	}
	else {
		static bool made = false;
		static unsigned refW = 0;
		static unsigned refH = 0;
		static std::vector<unsigned long> ref;
		if (!made) {
			Cursor ibeam = XCreateFontCursor(d, XC_xterm);
			if (XGrabPointer(d, w, False, 0, GrabModeAsync, GrabModeAsync, 0, ibeam, CurrentTime) == GrabSuccess) {
				XSync(d, False);
				if (FixesImage* shown = fixesImage(d); shown != nullptr) {
					refW = shown->width;
					refH = shown->height;
					ref.assign(shown->pixels, shown->pixels + static_cast<size_t>(refW) * refH);
					made = true;
					XFree(shown);
				}
				XUngrabPointer(d, CurrentTime);
			}
			XFreeCursor(d, ibeam);
		}
		if (made) {
			kind = sameGlyph(*now, ref, refW, refH) ? CursorKind::Text : CursorKind::Other;
		}
	}
	XFree(now);
	return kind;
}

/// TWO WINDOWS OF ONE X CLIENT share their ids' high bits (the server hands each client a range).
bool oneClient(::Window a, ::Window b) {
	constexpr unsigned long kOwnBits = 0x001FFFFFul; // the server's per-client id mask
	return a != 0 && b != 0 && (a & ~kOwnBits) == (b & ~kOwnBits);
}

} // namespace

bool within(uint64_t window, uint64_t ancestor) {
	// `None` and `PointerRoot`, which a focus query may answer, are inside nothing.
	return display() != nullptr && window > PointerRoot && ancestor != 0 && isWithin(static_cast<::Window>(window), static_cast<::Window>(ancestor));
}

void handKeyboardBack(uint64_t window, uint64_t child) {
	::Display* d = display();
	if (d == nullptr || window == 0) {
		return;
	}
	static ::Window before = 0; // who had the keyboard before something in a window of ours did
	const auto w = static_cast<::Window>(window);
	::Window focus = 0;
	int revert = 0;
	XGetInputFocus(d, &focus, &revert);
	// A DRAG IN THE PLUGIN'S WINDOW, seen by polling: the press's place, and whether the pointer has gone further from it than a click wanders. Kept while the plugin holds the keyboard.
	static bool down = false;
	static bool dragged = false;
	static int downX = 0;
	static int downY = 0;
	constexpr int kDragPixels = 4;
	// THE DECISION AFTER A RELEASE waits a moment: a double-click on a knob puts a value editor under the pointer a beat after the press, and its cursor with it.
	static bool pending = false;
	static bool wasDrag = false;
	static std::chrono::steady_clock::time_point releasedAt;
	constexpr auto kSettle = std::chrono::milliseconds(120);
	if (!isWithin(focus, w)) {
		before = focus;
		down = false;
		dragged = false;
		pending = false;
		return;
	}
	::Window root = 0;
	::Window under = 0;
	int rx = 0;
	int ry = 0;
	int x = 0;
	int y = 0;
	unsigned mask = 0;
	XWindowAttributes a {};
	if (XQueryPointer(d, w, &root, &under, &rx, &ry, &x, &y, &mask) == 0 || XGetWindowAttributes(d, w, &a) == 0) {
		return;
	}
	const bool out = x < 0 || y < 0 || x >= a.width || y >= a.height;
	const bool buttons = (mask & (Button1Mask | Button2Mask | Button3Mask)) != 0;
	if (buttons) {
		pending = false;
		if (!down) {
			down = true;
			dragged = false;
			downX = rx;
			downY = ry;
		}
		else if (std::abs(rx - downX) > kDragPixels || std::abs(ry - downY) > kDragPixels) {
			dragged = true;
		}
	}
	else if (down) {
		// THE BUTTON IS UP: a click or a drag is over, and whether the plugin still wants the keyboard is told by the pointer it shows once things settle.
		wasDrag = dragged;
		down = false;
		dragged = false;
		pending = true;
		releasedAt = std::chrono::steady_clock::now();
	}
	bool handBack = out;
	if (pending && !buttons && !out && std::chrono::steady_clock::now() - releasedAt >= kSettle) {
		// A TEXT CURSOR over the pointer: a field is being typed in, and keeps the keyboard until the pointer leaves or a later click lands on something that is not text. Where the
		// pointer cannot be read, a drag hands back and a click does not, as before.
		pending = false;
		const CursorKind kind = cursorKind(d, w);
		handBack = kind == CursorKind::Other || (kind == CursorKind::Unknown && wasDrag);
	}
	if (out) {
		pending = false;
	}
	if (buttons || !handBack || before == 0 || before == PointerRoot) {
		return;
	}
	// A WINDOW OF THE PLUGIN'S UNDER THE POINTER: the top-level there, by the root's own children.
	::Window top = 0;
	if (XQueryPointer(d, DefaultRootWindow(d), &root, &top, &rx, &ry, &x, &y, &mask) != 0 && top != 0) {
		::Window owner = 0;
		if (XGetTransientForHint(d, top, &owner) != 0 && (owner == w || owner == static_cast<::Window>(child))) {
			return;
		}
		XWindowAttributes there {};
		if (XGetWindowAttributes(d, top, &there) != 0 && there.override_redirect != False && oneClient(top, pluginWindowIn(static_cast<::Window>(child)))) {
			return;
		}
	}
	// SOMEBODY HOLDS THE POINTER (a menu of the plugin's open, a drag under way): asking for it ourselves says so, and gives it straight back.
	if (XGrabPointer(d, w, False, 0, GrabModeAsync, GrabModeAsync, 0, 0, CurrentTime) != GrabSuccess) {
		return;
	}
	XUngrabPointer(d, CurrentTime);
	XSetInputFocus(d, before, RevertToParent, CurrentTime);
	XSync(d, False);
}

bool pixelAt(uint64_t window, int x, int y, uint32_t* rgb) {
	if (display() == nullptr || window == 0) {
		return false;
	}
	XSync(display(), False);
	XImage* image = XGetImage(display(), static_cast<::Window>(window), x, y, 1, 1, AllPlanes, ZPixmap);
	if (image == nullptr) {
		return false;
	}
	*rgb = static_cast<uint32_t>(XGetPixel(image, 0, 0)) & 0xFFFFFFu;
	XDestroyImage(image);
	return true;
}

bool facts(uint64_t window, Facts* out) {
	XWindowAttributes a {};
	if (display() == nullptr || window == 0 || XGetWindowAttributes(display(), static_cast<::Window>(window), &a) == 0) {
		return false;
	}
	out->mapped = a.map_state != IsUnmapped;
	out->width = a.width;
	out->height = a.height;
	if (XWMHints* hints = XGetWMHints(display(), static_cast<::Window>(window)); hints != nullptr) {
		out->takesInput = (hints->flags & InputHint) == 0 || hints->input != False;
		XFree(hints);
	}
	::Window top = 0;
	out->transientFor = XGetTransientForHint(display(), static_cast<::Window>(window), &top) != 0 ? top : 0;
	return true;
}

#elif !defined(_WIN32) && !defined(__APPLE__)

bool available() noexcept { return false; }
bool systemDrag(uint64_t) { return false; }
double pixelsPerPluginUnit(uint64_t) noexcept { return 1.0; }
void keepHostLoop(uint64_t) {}
uint64_t show(visage::ApplicationWindow&, int, int, uint64_t) { return 0; }
void resize(visage::ApplicationWindow&, int, int) {}
bool position(uint64_t, int*, int*) { return false; }
bool pointer(int*, int*) { return false; }
void moveTo(uint64_t, int, int) {}
void raise(uint64_t) {}
void hide(uint64_t) {}
void setTransient(uint64_t, uint64_t) {}
void handKeyboardBack(uint64_t, uint64_t) {}
uint64_t topLevel(uint64_t) { return 0; }
bool viewable(uint64_t) { return false; }
bool within(uint64_t, uint64_t) { return false; }
uint64_t makeChild(uint64_t, int, int, int, int) { return 0; }
void placeChild(uint64_t, int, int, int, int) {}
void setChildShown(uint64_t, bool) {}
void destroyChild(uint64_t) {}
bool exists(uint64_t) { return false; }
bool canMoveChild() noexcept { return false; }
bool moveChild(uint64_t, uint64_t, int, int) { return false; }
bool pixelAt(uint64_t, int, int, uint32_t*) { return false; }
bool facts(uint64_t, Facts*) { return false; }

#endif

} // namespace feathers::ui::window_kind
