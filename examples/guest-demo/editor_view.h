// SPDX-License-Identifier: MIT
//
// The editor's look and its hand, independent of any windowing system: what is drawn on a Canvas, what a press and a drag do, and what has changed since the last
// draw. Each platform's file brings a window, a Canvas of its own and the events, and nothing else. (All the opt-in uptake is in `uptake.h`, as it was.)

#pragma once

#include "canvas.h"
#include "demo.h"
#if GUEST_DEMO_OPT_IN
#include "uptake.h"
#else
#include "uptake_none.h"
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace demo {

class View {
public:
	static constexpr float kPi = 3.14159265358979323846f;
	static constexpr uint32_t kPaper = 0xF3EAD7;
	static constexpr uint32_t kInk = 0x2B2622;
	static constexpr uint32_t kRust = 0xB5532F;
	static constexpr uint32_t kSand = 0xDCCBA8;

	View(Shared& shared, const clap_host& host) : shared_(shared), host_(host), uptake_(host, shared) { uptake_.editing(); }

	/// WHETHER ANYTHING IT SHOWS MOVED since the last draw.
	[[nodiscard]] bool dirty() const { return signature() != drawn_; }

	/// THE WHOLE EDITOR on `canvas`, in logical units (kWidth x kHeight).
	void draw(Canvas& canvas) {
		drawn_ = signature();
		canvas.rect(0, 0, kWidthF, kHeightF, kPaper);
		canvas.rect(0, 0, kWidthF, 44, kRust);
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
	}

	/// A LEFT PRESS at (x, y), in logical units: on a control it begins a gesture, or is the host's pick.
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

	/// THE POINTER MOVED with the button down.
	void move(float x, float y) {
		if (const Control* c = uptake_.dragging(); c != nullptr) {
			// THE HOST'S AMOUNT, by the hand's travel: 70 pixels to the whole range, as on the host's own knobs; a slider by its own width.
			uptake_.drag(c->kind == Kind::Slider ? (x - fromX_) / c->w : (fromY_ - y) / 70.0f);
			return;
		}
		if (held_ == nullptr) {
			return;
		}
		if (held_->kind == Kind::Dial) {
			set(held_->param, from_ + (fromY_ - y) / 150.0f);
		}
		else if (held_->kind == Kind::Slider) {
			set(held_->param, (x - held_->x) / held_->w);
		}
	}

	/// THE BUTTON WENT UP: the host's drag ends, or the gesture does.
	void release() {
		if (uptake_.dragging() != nullptr) {
			uptake_.release();
		}
		else if (held_ != nullptr) {
			shared_.say({ CLAP_EVENT_PARAM_GESTURE_END, held_->param, 0.0 });
			held_ = nullptr;
			askFlush();
		}
	}

	/// WHETHER A HAND IS ON A CONTROL (a gesture or the host's drag).
	[[nodiscard]] bool engaged() const { return held_ != nullptr || uptake_.dragging() != nullptr; }

private:
	static constexpr float kWidthF = 560.0f;
	static constexpr float kHeightF = 320.0f;

	static constexpr std::array<Control, kParamCount> kControls { {
		{ kRate, Kind::Dial, 90.0f, 130.0f, 34.0f, 0.0f },
		{ kDepth, Kind::Dial, 210.0f, 130.0f, 34.0f, 0.0f },
		{ kTone, Kind::Dial, 330.0f, 130.0f, 34.0f, 0.0f },
		{ kDrive, Kind::Dial, 450.0f, 130.0f, 34.0f, 0.0f },
		{ kMix, Kind::Slider, 50.0f, 225.0f, 260.0f, 14.0f },
		{ kShape, Kind::Choice, 346.0f, 218.0f, 172.0f, 28.0f },
		{ kSpread, Kind::Switch, 50.0f, 272.0f, 44.0f, 20.0f },
	} };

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
	void askFlush() {
		if (const auto* params = static_cast<const clap_host_params*>(host_.get_extension(&host_, CLAP_EXT_PARAMS)); params != nullptr) {
			params->request_flush(&host_);
		}
	}

	Shared& shared_;
	const clap_host& host_;
	Uptake uptake_;
	uint64_t drawn_ = 0;
	const Control* held_ = nullptr;
	float from_ = 0.0f;
	float fromX_ = 0.0f;
	float fromY_ = 0.0f;
};

} // namespace demo
