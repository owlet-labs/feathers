// SPDX-License-Identifier: MIT
//
// LEVEL 1 (the host's modulation display) is stable (v1). Levels 2 and 3 (outputs, declaration, control events) are alpha drafts: they may change without notice, and a plugin
// built against an earlier draft gets no fallback. Do not ship a plugin against levels 2 and 3 yet.
//
// EVERYTHING THE PLUGIN ADDS TO ADOPT LEVELS 1 TO 3 of the opt-in family: the host's modulation drawn on our controls, its assign click, our own
// modulation outputs, and our declaration of both. Left out (GUEST_DEMO_OPT_IN=0), the plugin is a plain CLAP plugin.

#pragma once

#include "canvas.h"
#include "demo.h"

#include "guest/control_events.h"
#include "guest/declaration.h"
#include "guest/declared_display.h"
#include "guest/mod_outputs.h"
#include "guest/param_mod_display_draw.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>

namespace demo {

class Uptake {
public:
	Uptake(const clap_host& host, Shared& shared) : display_(optin_param_mod_display_from_clap(&host)), declared_(optin_declared_display_from_clap(&host)), shared_(shared) {
		outputs_ = { sizeof(optin_plugin_mod_outputs), this, &Uptake::count, &Uptake::info, &Uptake::values };
		declaration_ = { sizeof(optin_plugin_declaration), this, &Uptake::controls, &Uptake::control, &Uptake::choice, &Uptake::count,
			             &Uptake::source, &Uptake::values, &Uptake::none, &Uptake::retired };
	}

	/// THE EDITOR IS MADE: it draws every control from the host's base where there is one, and says so, so that the host goes on being heard over our
	/// own hand.
	void editing() const {
		for (size_t i = 0; i < kParamCount; ++i) {
			if (isParam(i)) {
				(void)optin_pmd_draws_from_base(display_, idOf(kParams[i].key));
			}
		}
	}

	// ---- LEVEL 1: the host's modulation on our controls --------------------------------------------------------------------

	/// The BASE where the host moves the value itself (it then says so), else the control's own position. Under our own hand too: the values the host sends
	/// meanwhile are what sounds, not where the control stands (what we send out is what the hand sets, never one of those).
	[[nodiscard]] float shown(const Control& c, float own) const {
		const optin_param_mod_display d = read(c.param);
		const ParamSpec& p = kParams[c.param];
		return (d.value_flags & OPTIN_PARAM_MOD_DISPLAY_HAS_BASE) != 0u ? static_cast<float>((d.base - p.min) / (p.max - p.min)) : own;
	}

	/// The glow while the host is assigning, under the control.
	void drawUnder(Canvas& canvas, const Control& c, float) const {
		const float glow = optin_pmd_glow(read(c.param).flags);
		if (glow <= 0.0f) {
			return;
		}
		const uint32_t colour = blend(colours().armed, kPaper, glow);
		if (c.kind == Kind::Dial) {
			canvas.disc(c.x, c.y, c.w + 11.0f, colour);
			canvas.disc(c.x, c.y, c.w + 5.0f, kPaper);
		}
		else {
			canvas.frame(c.x - 5.0f, c.y - 5.0f, c.w + 10.0f, c.h + 10.0f, 4.0f, colour);
		}
	}

	/// The reach of the modulation and the mark of a mapping, over the control standing at `at`.
	void drawOver(Canvas& canvas, const Control& c, float at) const {
		const optin_param_mod_display d = read(c.param);
		float lo = 0.0f;
		float hi = 0.0f;
		const bool reach = optin_pmd_reach_span(at, &d, &lo, &hi);
		const bool live = (d.value_flags & OPTIN_PARAM_MOD_DISPLAY_HAS_LIVE_OFFSET) != 0u;
		const ParamSpec& p = kParams[c.param];
		const float now = live ? optin_pmd_clamp01_(at + static_cast<float>(d.live_offset / (p.max - p.min))) : at;
		const optin_param_mod_display_colors host = colours();
		// A STEREO MODULATION is two marks, the left ear's outside the reach and the right's inside it, in the host's two colours.
		const bool ears = (d.flags & OPTIN_PARAM_MOD_DISPLAY_STEREO) != 0u;
		if (c.kind == Kind::Dial) {
			const auto mark = [&](double position, float radius, optin_rgb8 colour) {
				const float a = optin_pmd_angle(optin_pmd_clamp01_(static_cast<float>(position)));
				canvas.disc(c.x + radius * std::cos(a), c.y + radius * std::sin(a), 3.5f, rgb(colour));
			};
			if (reach) {
				float from = 0.0f;
				float to = 0.0f;
				optin_pmd_arc(lo, hi, &from, &to);
				canvas.arc(c.x, c.y, c.w + 7.0f, from, to, 4.0f, rgb(host.modulated));
			}
			if (ears) {
				mark(at + d.offset_left / (p.max - p.min), c.w + 11.0f, host.left);
				mark(at + d.offset_right / (p.max - p.min), c.w + 3.0f, host.right);
			}
			else if (live) {
				mark(now, c.w + 7.0f, host.modulated);
			}
		}
		else {
			if (reach) {
				float x0 = 0.0f;
				float x1 = 0.0f;
				optin_pmd_track_span(lo, hi, c.w, &x0, &x1);
				canvas.rect(c.x + x0, c.y + c.h + 3.0f, std::max(2.0f, x1 - x0), 4.0f, rgb(host.modulated));
			}
			if (live) {
				// Under a choice the dot stands under the cell it sounds as.
				const float along = c.kind == Kind::Choice ? static_cast<float>((now * (p.max - p.min) + 0.5) / (p.max - p.min + 1.0)) : now;
				canvas.disc(c.x + along * c.w, c.y + c.h + 5.0f, 3.5f, rgb(host.modulated));
			}
		}
		if ((d.flags & OPTIN_PARAM_MOD_DISPLAY_MAPPED) != 0u) {
			const float mx = c.kind == Kind::Dial ? c.x + c.w - 2.0f : c.x + c.w - 4.0f;
			const float my = c.kind == Kind::Dial ? c.y - c.w + 2.0f : c.y - 6.0f;
			canvas.disc(mx, my, 4.0f, rgb(host.mapped));
		}
	}

	/// A press while the host is assigning is the host's drag: it sets how much the armed source moves the control, and no value moves. A host without
	/// that road takes the press as its pick.
	[[nodiscard]] bool takePress(const Control& c) {
		if (assignDrag(c.param, OPTIN_PMD_DRAG_BEGIN, 0.0)) {
			dragging_ = &c;
			return true;
		}
		return takeClick(c);
	}
	/// The control the host's drag is on, or null.
	[[nodiscard]] const Control* dragging() const { return dragging_; }
	/// The whole drag so far as a share of the control's range, up positive; its end.
	void drag(double travel) const { (void)assignDrag(dragging_->param, OPTIN_PMD_DRAG_MOVE, travel); }
	void release() {
		(void)assignDrag(dragging_->param, OPTIN_PMD_DRAG_END, 0.0);
		dragging_ = nullptr;
	}
	[[nodiscard]] bool takeClick(const Control& c) const {
		const char* key = kParams[c.param].key;
		return isParam(c.param) ? optin_pmd_assign_click(display_, idOf(key)) : optin_declared_assign_click(declared_, key);
	}

	/// Moves when the host's generation does, or (the live values never move it) when a value we draw from it does.
	[[nodiscard]] uint64_t drawn() const {
		uint64_t h = optin_pmd_generation(display_);
		for (size_t i = 0; display_ != nullptr && i < kParamCount; ++i) {
			const optin_param_mod_display d = read(i);
			h = h * 1099511628211ull + static_cast<uint64_t>(std::llround((d.base + 3.0 * d.live_offset + 5.0 * d.offset_left + 7.0 * d.offset_right) * 4096.0));
		}
		return h;
	}

	// ---- LEVEL 2: our modulation outputs, sixteen phases of the oscillator, each ear's ----------------------------------------

	/// THE HOST'S CONTROL EVENTS (`control_events.h`): ask for their space at init, and whether the host takes our hand on a control; then each base and
	/// offset arrives by the control's index, which is the parameter's. True for an event that was one of them.
	void start(const clap_host& host) {
		const auto* declaring = static_cast<const optin_host_declaration*>(host.get_extension(&host, OPTIN_EXT_DECLARATION_HOST));
		edits_ = declaring != nullptr && declaring->size >= offsetof(optin_host_declaration, flags) + sizeof(declaring->flags)
		         && (declaring->flags & OPTIN_DECLARATION_HOST_EDITS) != 0u;
		const auto* registry = static_cast<const clap_host_event_registry*>(host.get_extension(&host, CLAP_EXT_EVENT_REGISTRY));
		if (registry == nullptr || !registry->query(&host, OPTIN_CONTROL_EVENT_SPACE, &space_)) {
			space_ = UINT16_MAX;
		}
	}
	[[nodiscard]] bool take(const clap_event_header& h) {
		if (space_ == UINT16_MAX || h.space_id != space_) {
			return false;
		}
		// AN EVENT IS HELD TO THE FIELDS WE READ: a later host's may be longer.
		if (h.type == OPTIN_EVENT_CONTROL_VALUE && h.size >= offsetof(optin_event_control_value, value) + sizeof(double)) {
			const auto& e = reinterpret_cast<const optin_event_control_value&>(h);
			if (e.control < kParamCount) {
				shared_.value[e.control].store(std::clamp(e.value, kParams[e.control].min, kParams[e.control].max), std::memory_order_relaxed);
			}
		}
		else if (h.type == OPTIN_EVENT_CONTROL_MOD && h.size >= offsetof(optin_event_control_mod, right) + sizeof(double)) {
			const auto& e = reinterpret_cast<const optin_event_control_mod&>(h);
			if (e.control < kParamCount) {
				shared_.offset[e.control].store(e.left, std::memory_order_relaxed);
				shared_.offsetRight[e.control].store(e.right, std::memory_order_relaxed);
			}
		}
		return true;
	}

	/// OUR HAND ON A CONTROL THAT IS NO PARAMETER, told to the host by the control's key: its gesture and each value. False where the host keeps none of it.
	[[nodiscard]] bool say(const Gesture& g, const clap_output_events& out) const {
		if (!edits_ || space_ == UINT16_MAX) {
			return false;
		}
		const auto push = [&](auto& e, uint16_t type) {
			e.header = { sizeof(e), 0, space_, type, 0 };
			std::snprintf(e.key, sizeof(e.key), "%s", kParams[g.param].key);
			(void)out.try_push(&out, reinterpret_cast<const clap_event_header*>(&e));
		};
		if (g.type == CLAP_EVENT_PARAM_VALUE) {
			optin_event_control_set e {};
			e.value = g.value;
			push(e, OPTIN_EVENT_CONTROL_SET);
		}
		else {
			optin_event_control_gesture e {};
			push(e, g.type == CLAP_EVENT_PARAM_GESTURE_BEGIN ? OPTIN_EVENT_CONTROL_GESTURE_BEGIN : OPTIN_EVENT_CONTROL_GESTURE_END);
		}
		return true;
	}

	[[nodiscard]] const void* pluginExtension(const char* id) const {
		if (std::strcmp(id, OPTIN_EXT_DECLARATION) == 0) {
			return &declaration_;
		}
		return std::strcmp(id, OPTIN_EXT_MOD_OUTPUTS) == 0 ? &outputs_ : nullptr;
	}

private:
	static constexpr uint32_t kTaps = 16;
	static constexpr uint32_t kPaper = 0xF3EAD7;

	static uint32_t count(void*) { return kTaps; }
	static bool info(void*, uint32_t index, optin_mod_output_info* out) {
		// A HOST'S RECORD IS HELD TO THE FIELDS WE WRITE, never to this header's whole struct: an older host's is shorter once a field is added.
		if (index >= kTaps || out == nullptr || out->size < offsetof(optin_mod_output_info, name) + sizeof(out->name)) {
			return false;
		}
		out->size = std::min<uint32_t>(out->size, sizeof(optin_mod_output_info));
		out->id = index + 1;
		out->flags = OPTIN_MOD_OUTPUTS_STEREO;
		out->color = optin_pmd_rgb8(0xB5532Fu);
		std::snprintf(out->name, sizeof(out->name), "Phase %u/16", index);
		return true;
	}
	static uint32_t values(void* ctx, float* out, uint32_t capacity) {
		const Shared& s = static_cast<Uptake*>(ctx)->shared_;
		const double phase = s.phase.load(std::memory_order_relaxed);
		const int shape = static_cast<int>(s.value[kShape].load(std::memory_order_relaxed) + 0.5);
		const double ahead = s.ahead.load(std::memory_order_relaxed);
		const uint32_t n = std::min(capacity / 2, kTaps);
		for (uint32_t i = 0; i < n; ++i) {
			// LEFT THEN RIGHT: the right ear's phase is its own while the spread is on or a stereo modulation parts the rates.
			const double at = phase + i / static_cast<double>(kTaps);
			out[2 * i] = wave(at, shape);
			out[2 * i + 1] = wave(at + ahead, shape);
		}
		return 2 * n;
	}

	// ---- LEVEL 3: our controls and sources in the host's terms ------------------------------------------------------------------

	static uint32_t controls(void*) { return kParamCount; }
	static bool control(void*, uint32_t index, optin_control_info* out) {
		if (index >= kParamCount || out == nullptr || out->size < offsetof(optin_control_info, tooltip) + sizeof(out->tooltip)) {
			return false;
		}
		const ParamSpec& p = kParams[index];
		out->size = std::min<uint32_t>(out->size, sizeof(optin_control_info));
		out->kind = index == kShape ? OPTIN_CONTROL_CHOICE : (index == kSpread ? OPTIN_CONTROL_SWITCH : OPTIN_CONTROL_NUMBER);
		out->flags = OPTIN_CONTROL_MODULATABLE | (p.stepped ? OPTIN_CONTROL_STEPPED : 0u) | (index == kRate ? OPTIN_CONTROL_STEREO : 0u);
		out->unit = index == kRate ? OPTIN_UNIT_HERTZ : (out->kind == OPTIN_CONTROL_NUMBER ? OPTIN_UNIT_PERCENT : OPTIN_UNIT_NUMBER);
		out->min = p.min;
		out->max = p.max;
		out->def = p.def;
		out->choices = index == kShape ? 4u : 0u;
		out->gate = OPTIN_NONE;
		out->gate_mask = 0;
		out->param_id = isParam(index) ? idOf(p.key) : OPTIN_NONE;
		std::snprintf(out->key, sizeof(out->key), "%s", p.key);
		std::snprintf(out->name, sizeof(out->name), "%s", p.name);
		out->tooltip[0] = 0;
		return true;
	}
	static bool choice(void*, uint32_t index, uint32_t n, char* out, uint32_t capacity) {
		static constexpr const char* kShapes[] = { "Sine", "Triangle", "Square", "Saw" };
		return index == kShape && n < 4 && std::snprintf(out, capacity, "%s", kShapes[n]) > 0;
	}
	static bool source(void*, uint32_t index, optin_source_info* out) {
		if (index >= kTaps || out == nullptr || out->size < offsetof(optin_source_info, name) + sizeof(out->name)) {
			return false;
		}
		out->size = std::min<uint32_t>(out->size, sizeof(optin_source_info));
		out->flags = OPTIN_SOURCE_STEREO;
		std::snprintf(out->key, sizeof(out->key), "phase_%u", index);
		std::snprintf(out->name, sizeof(out->name), "Phase %u/16", index);
		return true;
	}
	static uint32_t none(void*) { return 0; }
	static bool retired(void*, uint32_t, char*, uint32_t) { return false; }

	static uint32_t rgb(optin_rgb8 c) { return (uint32_t { c.red } << 16) | (uint32_t { c.green } << 8) | c.blue; }
	static uint32_t blend(optin_rgb8 c, uint32_t under, float amount) {
		const auto mix = [&](uint32_t over, uint32_t base) { return static_cast<uint32_t>(base + (static_cast<float>(over) - base) * amount); };
		return (mix(c.red, (under >> 16) & 0xFF) << 16) | (mix(c.green, (under >> 8) & 0xFF) << 8) | mix(c.blue, under & 0xFF);
	}
	[[nodiscard]] optin_param_mod_display_colors colours() const {
		optin_param_mod_display_colors c {};
		(void)optin_pmd_colors(display_, &c);
		return c;
	}
	[[nodiscard]] optin_param_mod_display read(size_t param) const {
		optin_param_mod_display d {};
		const char* key = kParams[param].key;
		(void)(isParam(param) ? optin_pmd_read(display_, idOf(key), &d) : optin_declared_read(declared_, key, &d));
		return d;
	}
	[[nodiscard]] bool assignDrag(size_t param, uint32_t phase, double travel) const {
		const char* key = kParams[param].key;
		return isParam(param) ? optin_pmd_assign_drag(display_, idOf(key), phase, travel) : optin_declared_assign_drag(declared_, key, phase, travel);
	}

	const optin_host_param_mod_display* display_;
	const optin_host_declared_display* declared_;
	Shared& shared_;
	uint16_t space_ = UINT16_MAX;
	bool edits_ = false;
	const Control* dragging_ = nullptr;
	optin_plugin_mod_outputs outputs_ {};
	optin_plugin_declaration declaration_ {};
};

} // namespace demo
