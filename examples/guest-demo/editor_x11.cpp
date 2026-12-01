// SPDX-License-Identifier: MIT
//
// The editor on X11: plain Xlib drawing into a back buffer, redrawn when something it shows moved.

#include "editor.h"

#include "canvas.h"
#if GUEST_DEMO_OPT_IN
#include "uptake.h"
#else
#include "uptake_none.h"
#endif

#include <X11/Xlib.h>

#include <poll.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <thread>

namespace demo {
namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr uint32_t kPaper = 0xF3EAD7;
constexpr uint32_t kInk = 0x2B2622;
constexpr uint32_t kRust = 0xB5532F;
constexpr uint32_t kSand = 0xDCCBA8;

constexpr std::array<Control, kParamCount> kControls { {
	{ kRate, Kind::Dial, 90.0f, 130.0f, 34.0f, 0.0f },
	{ kDepth, Kind::Dial, 210.0f, 130.0f, 34.0f, 0.0f },
	{ kTone, Kind::Dial, 330.0f, 130.0f, 34.0f, 0.0f },
	{ kDrive, Kind::Dial, 450.0f, 130.0f, 34.0f, 0.0f },
	{ kMix, Kind::Slider, 50.0f, 225.0f, 260.0f, 14.0f },
	{ kShape, Kind::Choice, 346.0f, 218.0f, 172.0f, 28.0f },
	{ kSpread, Kind::Switch, 50.0f, 272.0f, 44.0f, 20.0f },
} };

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
	X11Editor(Shared& shared, const clap_host& host, Display* display, ::Window parent, float scale)
	    : shared_(shared), host_(host), uptake_(host, shared), d_(display), scale_(scale) {
		const auto w = static_cast<unsigned>(std::lround(kWidth * scale));
		const auto h = static_cast<unsigned>(std::lround(kHeight * scale));
		window_ = XCreateSimpleWindow(d_, parent, 0, 0, w, h, 0, 0, kPaper);
		buffer_ = XCreatePixmap(d_, window_, w, h, static_cast<unsigned>(DefaultDepth(d_, DefaultScreen(d_))));
		gc_ = XCreateGC(d_, window_, 0, nullptr);
		XSelectInput(d_, window_, ExposureMask | ButtonPressMask | ButtonReleaseMask | ButtonMotionMask);
		XMapWindow(d_, window_);
		w_ = w;
		h_ = h;
		uptake_.editing();
		draw();
		XSync(d_, False); // the host looks for the window as soon as this returns
		thread_ = std::thread([this] { run(); }); // from here the connection is the editor thread's alone, until it is joined
	}
	~X11Editor() override {
		running_.store(false);
		thread_.join();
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
				press(e.xbutton.x / scale_, e.xbutton.y / scale_);
			}
			else if (e.type == MotionNotify && (held_ != nullptr || uptake_.dragging() != nullptr)) {
				drag(e.xmotion.x / scale_, e.xmotion.y / scale_);
			}
			else if (e.type == ButtonRelease && uptake_.dragging() != nullptr) {
				uptake_.release();
			}
			else if (e.type == ButtonRelease && held_ != nullptr) {
				shared_.say({ CLAP_EVENT_PARAM_GESTURE_END, held_->param, 0.0 });
				held_ = nullptr;
				askFlush();
			}
		}
		if (signature() != drawn_) {
			draw();
		}
		else if (exposed) {
			show();
		}
		XFlush(d_);
	}

	[[nodiscard]] float own(size_t param) const {
		const ParamSpec& p = kParams[param];
		return static_cast<float>((shared_.value[param].load(std::memory_order_relaxed) - p.min) / (p.max - p.min));
	}
	[[nodiscard]] uint64_t signature() const {
		uint64_t h = uptake_.drawn();
		for (size_t i = 0; i < kParamCount; ++i) {
			h = h * 1099511628211ull + static_cast<uint64_t>(std::llround(own(i) * 4096.0f));
		}
		return h * 1099511628211ull + static_cast<uint64_t>(shared_.phase.load(std::memory_order_relaxed) * 64.0);
	}
	void show() { XCopyArea(d_, buffer_, window_, gc_, 0, 0, w_, h_, 0, 0); }
	void draw() {
		drawn_ = signature();
		X11Canvas canvas(d_, buffer_, gc_, scale_);
		canvas.rect(0, 0, kWidth, kHeight, kPaper);
		canvas.rect(0, 0, kWidth, 44, kRust);
		canvas.text(20, 27, "S L A P S T I C K    tremolo", kPaper);
		for (const Control& c : kControls) {
			const float at = std::clamp(uptake_.shown(c, own(c.param)), 0.0f, 1.0f);
			uptake_.drawUnder(canvas, c, at);
			control(canvas, c, at);
			uptake_.drawOver(canvas, c, at);
		}
		// THE SIXTEEN PHASES of the oscillator, as bars.
		const double phase = shared_.phase.load(std::memory_order_relaxed);
		const int shape = static_cast<int>(shared_.value[kShape].load(std::memory_order_relaxed) + 0.5);
		for (int i = 0; i < 16; ++i) {
			const float v = wave(phase + i / 16.0, shape);
			canvas.rect(346.0f + 11.0f * static_cast<float>(i), 296.0f - 28.0f * v, 7.0f, 2.0f + 28.0f * v, kInk);
		}
		show();
	}
	void control(Canvas& canvas, const Control& c, float at) const {
		const ParamSpec& p = kParams[c.param];
		if (c.kind == Kind::Dial) {
			const float angle = kPi * (0.75f + 1.5f * at);
			canvas.disc(c.x, c.y, c.w, kInk);
			canvas.disc(c.x, c.y, c.w - 4.0f, kSand);
			canvas.line(c.x, c.y, c.x + (c.w - 6.0f) * std::cos(angle), c.y + (c.w - 6.0f) * std::sin(angle), 4.0f, kRust);
			canvas.text(c.x - 14.0f, c.y + c.w + 24.0f, p.name, kInk);
		}
		else if (c.kind == Kind::Slider) {
			canvas.rect(c.x, c.y + c.h * 0.5f - 2.0f, c.w, 4.0f, kInk);
			canvas.rect(c.x + at * (c.w - 10.0f), c.y, 10.0f, c.h, kRust);
			canvas.text(c.x, c.y - 10.0f, p.name, kInk);
		}
		else if (c.kind == Kind::Choice) {
			static constexpr const char* kShapes[] = { "SIN", "TRI", "SQR", "SAW" };
			const int chosen = static_cast<int>(at * 3.0f + 0.5f);
			for (int i = 0; i < 4; ++i) {
				const float x = c.x + c.w / 4.0f * static_cast<float>(i);
				canvas.rect(x + 1.0f, c.y, c.w / 4.0f - 2.0f, c.h, i == chosen ? kInk : kSand);
				canvas.text(x + 12.0f, c.y + 18.0f, kShapes[i], i == chosen ? kPaper : kInk);
			}
			canvas.text(c.x, c.y - 10.0f, p.name, kInk);
		}
		else {
			canvas.rect(c.x, c.y, c.w, c.h, at > 0.5f ? kRust : kSand);
			canvas.rect(c.x + (at > 0.5f ? c.w - 18.0f : 2.0f), c.y + 2.0f, 16.0f, c.h - 4.0f, kInk);
			canvas.text(c.x + c.w + 12.0f, c.y + 15.0f, p.name, kInk);
		}
	}
	[[nodiscard]] static bool hit(const Control& c, float x, float y) {
		if (c.kind == Kind::Dial) {
			return (x - c.x) * (x - c.x) + (y - c.y) * (y - c.y) <= c.w * c.w;
		}
		return x >= c.x && x <= c.x + c.w && y >= c.y && y <= c.y + c.h;
	}
	void set(size_t param, double normal) {
		const ParamSpec& p = kParams[param];
		double v = p.min + std::clamp(normal, 0.0, 1.0) * (p.max - p.min);
		v = p.stepped ? std::round(v) : v;
		shared_.value[param].store(v, std::memory_order_relaxed);
		shared_.say({ CLAP_EVENT_PARAM_VALUE, param, v });
		askFlush();
	}
	void press(float x, float y) {
		for (const Control& c : kControls) {
			if (!hit(c, x, y)) {
				continue;
			}
			if (uptake_.takePress(c)) {
				fromX_ = x;
				fromY_ = y;
				return; // the host's press: no edit starts
			}
			held_ = &c;
			from_ = std::clamp(uptake_.shown(c, own(c.param)), 0.0f, 1.0f);
			fromY_ = y;
			shared_.say({ CLAP_EVENT_PARAM_GESTURE_BEGIN, c.param, 0.0 });
			if (c.kind == Kind::Slider) {
				set(c.param, (x - c.x) / c.w);
			}
			else if (c.kind == Kind::Choice) {
				set(c.param, std::floor((x - c.x) / (c.w / 4.0f)) / 3.0);
			}
			else if (c.kind == Kind::Switch) {
				set(c.param, from_ > 0.5f ? 0.0 : 1.0);
			}
			askFlush();
			return;
		}
	}
	void drag(float x, float y) {
		if (const Control* c = uptake_.dragging(); c != nullptr) {
			// THE HOST'S AMOUNT, by the hand's travel: 70 pixels to the whole range, as on the host's own knobs; a slider by its own width.
			uptake_.drag(c->kind == Kind::Slider ? (x - fromX_) / c->w : (fromY_ - y) / 70.0f);
			return;
		}
		if (held_->kind == Kind::Dial) {
			set(held_->param, from_ + (fromY_ - y) / 150.0f);
		}
		else if (held_->kind == Kind::Slider) {
			set(held_->param, (x - held_->x) / held_->w);
		}
	}
	void askFlush() {
		if (const auto* params = static_cast<const clap_host_params*>(host_.get_extension(&host_, CLAP_EXT_PARAMS)); params != nullptr) {
			params->request_flush(&host_);
		}
	}

	Shared& shared_;
	const clap_host& host_;
	Uptake uptake_;
	Display* d_;
	float scale_;
	::Window window_ = 0;
	Pixmap buffer_ = 0;
	GC gc_ = nullptr;
	unsigned w_ = 0;
	unsigned h_ = 0;
	uint64_t drawn_ = 0;
	const Control* held_ = nullptr;
	float from_ = 0.0f;
	float fromX_ = 0.0f;
	float fromY_ = 0.0f;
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
