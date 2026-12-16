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

// THE HOST'S SIDE OF A VST3 EDITOR, in a real native window (Windows and macOS). The probe's view makes a child window / subview under the parent the host hands it, and records what it was told; the operating system is
// asked, here, what is true of the parent and the child. What this proves is the HOST'S contract: the platform's own type string and parent handle, the size and scale it was given, resizes both ways, and a view taken
// down while the frame it lives in still exists. What it cannot show is a vendor's toolkit painting, a real display's scale, or keyboard focus.
// Runs where there is a window session, and EXITS 77 (ctest: Skipped) where there is none.
#define DOCTEST_CONFIG_IMPLEMENT
#include "doctest.h"

#include "hosting/plugin_frame.h"
#include "hosting/vst3_guest.h"
#include "hosting/vst3_module.h"
#include "native_session.h"
#include "native_view.h"

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>

using namespace feathers::hosting;

namespace {

struct ViewReport {
	uint32_t created, attached, removed, frameSet, frameCleared, onSizeCalls, checkCalls, scaleCalls, timerTicks, fdEvents;
	uint64_t parent;
	int32_t typeX11, runLoopFound, w, h;
	double scale;
};

template <class F>
F hook(const char* name) {
	std::string err;
	static const auto lib = Vst3Library::load(FEATHERS_VST3_PROBE_PATH, &err);
	REQUIRE_MESSAGE(lib != nullptr, err);
	void* s = lib->symbol(name);
	REQUIRE(s != nullptr);
	return reinterpret_cast<F>(s);
}
ViewReport viewReport() {
	ViewReport r {};
	hook<void (*)(ViewReport*)>("vst3_probe_view_report")(&r);
	return r;
}
probe_native::Report native() {
	probe_native::Report r {};
	hook<void (*)(probe_native::Report*)>("vst3_probe_native_report")(&r);
	return r;
}

// THE PROBE'S MODE FOR THE CASE: 1 as a plugin does. FEATHERS_PROBE_NATIVE_BAD=2..5 runs the same cases against a probe that does it wrong (a known-bad of the test: it must go red).
struct Mode {
	Mode() {
		const char* bad = std::getenv("FEATHERS_PROBE_NATIVE_BAD");
		hook<void (*)(int)>("vst3_probe_native_mode")(bad != nullptr ? std::atoi(bad) : 1);
		hook<void (*)()>("vst3_probe_view_reset")();
	}
	~Mode() { hook<void (*)(int)>("vst3_probe_native_mode")(0); }
};

// the roads the device gives a guest: the plugin's request for a size goes to the frame, as the device's does
struct Rig {
	std::unique_ptr<PluginFrame> frame;
	std::unique_ptr<Vst3Guest> guest;
	HostRoads roads;
	explicit Rig(double scale = 1.0) {
		frame = PluginFrame::create(0, "Probe editor", 64, 64, scale);
		REQUIRE(frame != nullptr);
		roads.ctx = this;
		roads.guiRequestResize = [](void* c, uint32_t w, uint32_t h) -> bool {
			static_cast<Rig*>(c)->frame->setContentSize(w, h);
			return true;
		};
		OpenResult r = openVst3Plugin(FEATHERS_VST3_PROBE_PATH, {}, roads);
		INFO(r.error);
		REQUIRE(r.plugin != nullptr);
		guest.reset(static_cast<Vst3Guest*>(r.plugin.release()));
	}
	// what the device does (plugin.cpp openEditor): open into the frame's content window, give the frame the plugin's size, show
	bool open(double scale, uint32_t* w, uint32_t* h) {
		if (!guest->guiOpen(frame->contentWindow(), scale, w, h)) {
			return false;
		}
		frame->setContentSize(*w, *h);
		guest->guiFrameSized(*w, *h);
		frame->show();
		guest->guiShow();
		return true;
	}
	void contentIs(int w, int h) const {
		int cw = 0, ch = 0;
		REQUIRE(nativesession::contentSize(frame->contentWindow(), &cw, &ch));
		CHECK(cw == w);
		CHECK(ch == h);
	}
};

} // namespace

TEST_CASE("a VST3 editor is attached to the frame's content window as this platform's own view type, at the size and scale the host gave, and the plugin's view lives inside it") {
	Mode mode;
	Rig rig;
	uint32_t w = 0, h = 0;
	REQUIRE(rig.open(1.0, &w, &h));
	CHECK(w == 320);
	CHECK(h == 200);
	const ViewReport v = viewReport();
	CHECK(v.attached == 1);
	CHECK(v.parent == rig.frame->contentWindow()); // the content window, not the frame's own window
	CHECK(v.parent != rig.frame->windowId());
	CHECK(v.frameSet == 1);
#if !defined(__APPLE__)
	CHECK(v.scale == doctest::Approx(1.0)); // told where the plugin cannot learn it; a Cocoa editor is told nothing
#endif
	const probe_native::Report n = native();
	CHECK(n.typeOk == 1);       // kPlatformTypeHWND / kPlatformTypeNSView
	CHECK(n.made == 1);
	CHECK(n.childOfParent == 1); // the operating system says the plugin's child is under the handle it was given
	CHECK(n.childW == 320);
	CHECK(n.childH == 200);
	rig.contentIs(320, 200);
	CHECK(v.w == 320); // the host told the view the size it reported once attached
	CHECK(v.h == 200);
	CHECK(v.onSizeCalls == 2); // at attach, and again once the frame reached that size
#if defined(__APPLE__)
	CHECK(v.scaleCalls == 0);
#else
	CHECK(v.scaleCalls == 1);
#endif
	CHECK(nativesession::contentClips(rig.frame->contentWindow())); // the plugin's view cannot paint over the margin we own
}

TEST_CASE("an editor opened at a scale is told it before it attaches, and sizes its child by it") {
	Mode mode;
	Rig rig(2.0);
	uint32_t w = 0, h = 0;
	REQUIRE(rig.open(2.0, &w, &h));
	const ViewReport v = viewReport();
	const probe_native::Report n = native();
#if defined(__APPLE__)
	// A COCOA EDITOR IS SIZED IN POINTS AND THE SYSTEM SCALES IT: at the host's scale 2.0 the plugin is NOT told a scale, so it stays at its own size, and its view fills the container exactly
	CHECK(v.scaleCalls == 0);
	CHECK(w == 320);
	CHECK(h == 200);
	CHECK(n.childW == 320);
	CHECK(n.childH == 200);
	rig.contentIs(320, 200); // the child's frame is the container's bounds
	// a scale that moves later has nothing to tell it: refused, and the plugin stays as it is
	CHECK_FALSE(rig.guest->guiRescale(1.0, &w, &h));
	CHECK(viewReport().scaleCalls == 0);
	CHECK(native().childW == 320);
	rig.contentIs(320, 200);
#else
	CHECK(w == 640);
	CHECK(h == 400);
	CHECK(v.scaleCalls >= 1); // Windows: the plugin cannot learn the scale itself and is told it
	CHECK(v.scale == doctest::Approx(2.0));
	CHECK(n.childW == 640); // the plugin's own units, as it says them: never the frame's pixels handed back
	CHECK(n.childH == 400);
	rig.contentIs(640, 400);
	// the host's scale moves: the plugin is told, and the frame follows the size it reports
	REQUIRE(rig.guest->guiRescale(1.0, &w, &h));
	rig.frame->setContentSize(w, h);
	CHECK(w == 320);
	CHECK(h == 200);
	CHECK(native().childW == 320);
	rig.contentIs(320, 200);
#endif
}

TEST_CASE("an editor is resized both ways: by the plugin through the frame's request, and by the host through the size constraint") {
	Mode mode;
	Rig rig;
	uint32_t w = 0, h = 0;
	REQUIRE(rig.open(1.0, &w, &h));
	CHECK(rig.guest->guiCanResize());
	const uint32_t before = viewReport().onSizeCalls;
	CHECK(hook<int (*)(int, int)>("vst3_probe_view_resize")(400, 260) == 0); // kResultTrue: the host took it
	rig.contentIs(400, 260);
	CHECK(native().childW == 400);
	CHECK(native().childH == 260);
	CHECK(viewReport().onSizeCalls == before + 1);
	// the host asks for more than the plugin takes: it is held to the plugin's own limit (800 x 600), and the child follows
	w = 900;
	h = 700;
	REQUIRE(rig.guest->guiSetSize(&w, &h));
	CHECK(w == 800);
	CHECK(h == 600);
	rig.frame->setContentSize(w, h);
	CHECK(native().childW == 800);
	CHECK(native().childH == 600);
	rig.contentIs(800, 600);
	CHECK(viewReport().checkCalls >= 1);
}

TEST_CASE("closing the editor takes the plugin's view down while the frame's window still exists, and clears the frame it was given") {
	Mode mode;
	Rig rig;
	uint32_t w = 0, h = 0;
	REQUIRE(rig.open(1.0, &w, &h));
	rig.guest->guiClose();
	CHECK_FALSE(rig.guest->guiOpen());
	const ViewReport v = viewReport();
	CHECK(v.removed == 1);
	CHECK(v.frameCleared == 1);
	const probe_native::Report n = native();
	CHECK(n.removedCalled == 1);
	CHECK(n.parentAliveAtRemoved == 1); // removed() ran while the frame's content window was still there
	CHECK(n.childAlive == 0);            // and the child is gone
	CHECK(nativesession::contentAlive(rig.frame->contentWindow())); // the frame outlives its plugin's view
	rig.frame.reset();
}

TEST_CASE("a guest destroyed with its editor open takes the view down first, while the frame is still there") {
	Mode mode;
	Rig rig;
	uint32_t w = 0, h = 0;
	REQUIRE(rig.open(1.0, &w, &h));
	rig.guest.reset();
	const probe_native::Report n = native();
	CHECK(viewReport().removed == 1);
	CHECK(n.parentAliveAtRemoved == 1);
	CHECK(n.childAlive == 0);
	CHECK(nativesession::contentAlive(rig.frame->contentWindow()));
	rig.frame.reset();
}

TEST_CASE("an editor reopens after it was closed, in a new frame, as a new view under the new parent") {
	Mode mode;
	Rig rig;
	uint32_t w = 0, h = 0;
	REQUIRE(rig.open(1.0, &w, &h));
	const uint64_t first = rig.frame->contentWindow();
	rig.guest->guiClose();
	rig.frame = PluginFrame::create(0, "Probe editor", 64, 64, 1.0);
	REQUIRE(rig.frame != nullptr);
	REQUIRE(rig.open(1.0, &w, &h));
	const ViewReport v = viewReport();
	CHECK(v.attached == 2);
	CHECK(v.removed == 1);
	CHECK(v.parent == rig.frame->contentWindow());
	CHECK(v.parent != first);
	const probe_native::Report n = native();
	CHECK(n.childOfParent == 1);
	CHECK(n.childW == 320);
	rig.contentIs(320, 200);
}

int main(int argc, char** argv) {
	if (!nativesession::available()) {
		std::printf("SKIPPED: no window session on this runner (a window could not be made), so no editor was attached\n");
		return 77;
	}
	doctest::Context ctx(argc, argv);
	return ctx.run();
}
