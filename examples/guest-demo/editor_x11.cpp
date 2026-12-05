// SPDX-License-Identifier: MIT
//
// The editor on X11: plain Xlib drawing into a back buffer, redrawn when something it shows moved.

#include "editor.h"

#include "canvas.h"
#include "editor_view.h"

#include <X11/Xlib.h>

#include <poll.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <thread>

namespace demo {
namespace {

constexpr float kPi = 3.14159265358979323846f;

class X11Canvas final : public Canvas {
public:
	X11Canvas(Display* display, Drawable target, GC gc, float scale) : d_(display), t_(target), gc_(gc), s_(scale) {}
	void rect(float x, float y, float w, float h, uint32_t rgb) override {
		use(rgb, 1.0f);
		XFillRectangle(d_, t_, gc_, px(x), px(y), span(w), span(h));
	}
	void frame(float x, float y, float w, float h, float thickness, uint32_t rgb) override {
		use(rgb, thickness);
		XDrawRectangle(d_, t_, gc_, px(x), px(y), span(w), span(h));
	}
	void disc(float cx, float cy, float radius, uint32_t rgb) override {
		use(rgb, 1.0f);
		XFillArc(d_, t_, gc_, px(cx - radius), px(cy - radius), span(2.0f * radius), span(2.0f * radius), 0, 360 * 64);
	}
	void arc(float cx, float cy, float radius, float from, float to, float thickness, uint32_t rgb) override {
		use(rgb, thickness);
		const auto degrees = [](float radians) { return static_cast<int>(std::lround(radians * 180.0f / kPi * 64.0f)); };
		XDrawArc(d_, t_, gc_, px(cx - radius), px(cy - radius), span(2.0f * radius), span(2.0f * radius), -degrees(from), -degrees(to - from));
	}
	void line(float x0, float y0, float x1, float y1, float thickness, uint32_t rgb) override {
		use(rgb, thickness);
		XDrawLine(d_, t_, gc_, px(x0), px(y0), px(x1), px(y1));
	}
	void text(float x, float y, const std::string& words, uint32_t rgb) override {
		use(rgb, 1.0f);
		XDrawString(d_, t_, gc_, px(x), px(y), words.c_str(), static_cast<int>(words.size()));
	}

private:
	[[nodiscard]] int px(float v) const { return static_cast<int>(std::lround(v * s_)); }
	[[nodiscard]] unsigned span(float v) const { return static_cast<unsigned>(std::max(1, px(v))); }
	void use(uint32_t rgb, float thickness) {
		XSetForeground(d_, gc_, rgb); // a 24-bit true-colour visual: the pixel is the colour
		XSetLineAttributes(d_, gc_, static_cast<unsigned>(std::max(1, px(thickness))), LineSolid, CapButt, JoinMiter);
	}
	Display* d_;
	Drawable t_;
	GC gc_;
	float s_;
};

class X11Editor final : public Editor {
public:
	X11Editor(Shared& shared, const clap_host& host, Display* display, ::Window parent, float scale) : shared_(shared), host_(host), d_(display), scale_(scale) {
		const auto w = static_cast<unsigned>(std::lround(kWidth * scale));
		const auto h = static_cast<unsigned>(std::lround(kHeight * scale));
		window_ = XCreateSimpleWindow(d_, parent, 0, 0, w, h, 0, 0, View::kPaper);
		buffer_ = XCreatePixmap(d_, window_, w, h, static_cast<unsigned>(DefaultDepth(d_, DefaultScreen(d_))));
		gc_ = XCreateGC(d_, window_, 0, nullptr);
		XSelectInput(d_, window_, ExposureMask | ButtonPressMask | ButtonReleaseMask | ButtonMotionMask);
		XMapWindow(d_, window_);
		w_ = w;
		h_ = h;
		view_ = std::make_unique<View>(shared_, host_);
		draw();
		XSync(d_, False); // the host looks for the window as soon as this returns
		thread_ = std::thread([this] { run(); }); // from here the connection is the editor thread's alone, until it is joined
	}
	~X11Editor() override {
		running_.store(false);
		thread_.join();
		view_.reset();
		XFreeGC(d_, gc_);
		XFreePixmap(d_, buffer_);
		XDestroyWindow(d_, window_);
		XCloseDisplay(d_);
	}

private:
	void run() {
		while (running_.load()) {
			tick();
			pollfd waiting { ConnectionNumber(d_), POLLIN, 0 };
			(void)poll(&waiting, 1, 15);
		}
	}
	/// What the window was sent, then a redraw if anything it shows moved.
	void tick() {
		bool exposed = false;
		while (XPending(d_) > 0) {
			XEvent e {};
			XNextEvent(d_, &e);
			if (e.type == Expose) {
				exposed = true;
			}
			else if (e.type == ButtonPress && e.xbutton.button == Button1) {
				view_->press(static_cast<float>(e.xbutton.x) / scale_, static_cast<float>(e.xbutton.y) / scale_);
			}
			else if (e.type == MotionNotify && view_->engaged()) {
				view_->move(static_cast<float>(e.xmotion.x) / scale_, static_cast<float>(e.xmotion.y) / scale_);
			}
			else if (e.type == ButtonRelease) {
				view_->release();
			}
		}
		if (view_->dirty()) {
			draw();
		}
		else if (exposed) {
			show();
		}
		XFlush(d_);
	}
	void show() { XCopyArea(d_, buffer_, window_, gc_, 0, 0, w_, h_, 0, 0); }
	void draw() {
		X11Canvas canvas(d_, buffer_, gc_, scale_);
		view_->draw(canvas);
		show();
	}

	Shared& shared_;
	const clap_host& host_;
	Display* d_;
	float scale_;
	::Window window_ = 0;
	Pixmap buffer_ = 0;
	GC gc_ = nullptr;
	unsigned w_ = 0;
	unsigned h_ = 0;
	std::unique_ptr<View> view_;
	std::atomic<bool> running_ { true };
	std::thread thread_;
};

} // namespace

std::unique_ptr<Editor> Editor::open(Shared& shared, const clap_host& host, uint64_t parent, double scale) {
	Display* display = XOpenDisplay(nullptr);
	if (display == nullptr || parent == 0) {
		if (display != nullptr) {
			XCloseDisplay(display);
		}
		return nullptr;
	}
	return std::make_unique<X11Editor>(shared, host, display, static_cast<::Window>(parent), scale > 0.0 ? static_cast<float>(scale) : 1.0f);
}

} // namespace demo
