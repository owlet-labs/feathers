/*
 * Copyright © 2026 Owlet Records
 *
 * This file is part of Feathers.
 *
 * Feathers is free software: you can redistribute it and/or modify it under the terms of the GNU
 * General Public License as published by the Free Software Foundation, either version 3 of the
 * License, or (at your option) any later version.
 *
 * Feathers is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even
 * the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU General
 * Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with Feathers. If not, see
 * <https://www.gnu.org/licenses/>.
 */

#include "plugin/ui/fader_pill.h"

#include "dsp/field_override.h"
#include "plugin/ui/per_sound_mark.h"

#include "plugin/ui/mod_route_menu.h"
#include "plugin/ui/mod_state.h"
#include "plugin/ui/theme.h"

#include <algorithm>
#include <cmath>

namespace feathers::ui {

namespace {
constexpr float kRadius = 4.0f;
constexpr float kRailInset = 5.0f;
constexpr float kBendStrip = 3.0f;  ///< the lit line under a span bent DOWN
constexpr float kRailRoom = 4.0f;   ///< the caption sits above the rail, not through it
constexpr float kTraitInset = 6.0f;
constexpr float kBentArrow = 7.0f;  ///< the "this trait is bent" arrow beside its name
constexpr float kBandHeight = 17.0f; ///< a stacked pill's caption band
constexpr float kThinTrack = 4.0f;   ///< the least track left under it
} // namespace

FaderPill::FaderPill(device::Modulatable& amount, device::Modulatable& power, std::string caption)
    : FaderPill(amount, std::move(caption)) {
	power_ = &power;
}

FaderPill::FaderPill(device::Modulatable& amount, std::string caption) : amount_(amount), caption_(std::move(caption)) {
	// THE HOVER IS TRACKED, AND NO LONGER CHANGES THE CURSOR — the side-to-side arrow cursor was
	// dropped. What says "fader" before it is touched is the kept amount's dim fill and the rail.
	onMouseEnter() = [this](const visage::MouseEvent&) { setHover(true); };
	onMouseMove() = [this](const visage::MouseEvent&) { setHover(true); };
	onMouseExit() = [this](const visage::MouseEvent&) { setHover(false); };

	onMouseDown() = [this](const visage::MouseEvent& e) {
		const bool onGlyph = powerGlyphShown() && powerGlyph().contains(e.position);
		device::Modulatable& control = onGlyph ? *power_ : amount_;
		// THE INBOUND-ROUTE MENU FIRST — a right-click is a different gesture, never a quiet drag. On the
		// symbol it lists the POWER's routes, anywhere else the amount's.
		if (e.shouldTriggerPopup() && showRouteMenu(*this, control)) {
			return;
		}
		target_ = onGlyph ? Target::Power : Target::Amount;
		dragged_ = false;
		startX_ = e.position.x;
		startY_ = e.position.y;
		fine_ = e.isShiftDown();
		routing_ = mappable(control, e.isAltDown());
		if (routing_) {
			// DOUBLE-CLICK UNROUTES in mapping mode — the knob's and the box's split: the thing under the
			// hand is the amount, and a reset of the value would answer a gesture nobody made.
			if (e.repeatClickCount() >= 2) {
				control.setAmount(0.0f);
				routing_ = false;
				target_ = Target::None;
				redraw();
				return;
			}
			control.beginAmountGesture();
			const float before = control.display().amount;
			// A PRESS ON AN UNROUTED DESTINATION SEEDS AN AMOUNT, so the reach is under the hand from the
			// first frame — the knob's rule.
			anchorAmount_ = before != 0.0f ? before : kRouteSeedAmount;
			control.setAmount(anchorAmount_);
			redraw();
			return;
		}
		// **A DOUBLE-CLICK ON AN AMOUNT-ONLY PILL RESETS IT** (horizontal faders without a toggle did not
		// reset on double-click) — the knob's and the vertical fader's rule (`resetToDefault`, one undo
		// step). A pill WITH a power keeps its own convention: every click toggles the power, so a double-click is two toggles,
		// and resetting the amount underneath would answer a gesture aimed at the switch.
		if (power_ == nullptr && e.repeatClickCount() >= 2) {
			target_ = Target::None;
			if (amount_.resetToDefault()) {
				say(caption_ + " " + amount_.text());
				redraw();
			}
			return;
		}
		startValue_ = amount_.value();
	};

	onMouseDrag() = [this](const visage::MouseEvent& e) {
		if (target_ == Target::None) {
			return;
		}
		// SHIFT CHANGING MID-DRAG RE-ANCHORS, as the knob's does (`kFineAdjust`): the drag restarts from where the value
		// is now, so the modifier never makes it jump.
		if (e.isShiftDown() != fine_) {
			fine_ = e.isShiftDown();
			startX_ = e.position.x;
			startY_ = e.position.y;
			if (routing_) {
				anchorAmount_ = (target_ == Target::Power ? *power_ : amount_).display().amount;
			}
			else if (dragged_) {
				startValue_ = amount_.value();
			}
		}
		const float scale = fine_ ? kFineAdjust : 1.0f;
		const float dx = e.position.x - startX_;
		if (routing_) {
			// **RIGHT OR UP, EITHER ONE.** The power symbol routed only on a SIDEWAYS drag — the
			// pill's own axis — where every knob and box routes on an upward one. A route drag takes both,
			// so a hand that knows either gesture finds it works.
			const float travel = dx + (startY_ - e.position.y);
			device::Modulatable& control = target_ == Target::Power ? *power_ : amount_;
			control.setAmount(std::clamp(anchorAmount_ + travel / kRouteDragRange * scale, -device::kMaxAmount,
			                             device::kMaxAmount));
			redraw();
			return;
		}
		if (!dragged_ && std::fabs(dx) <= kSlop) {
			return; // a hand is never perfectly still — inside the slop a press is still a click
		}
		if (!dragged_) {
			dragged_ = true;
			amount_.beginGesture();
		}
		const device::ParamDesc& d = amount_.desc();
		const double span = d.max - d.min;
		const double raw = startValue_ + static_cast<double>(dx / kSpan * scale) * span;
		// WHOLE STEPS (a Tune in semitones), unless Shift asks for the fine gearing.
		amount_.setValue(std::clamp(wholeSteps_ && !fine_ ? std::round(raw) : raw, d.min, d.max));
		redraw();
	};

	onMouseUp() = [this](const visage::MouseEvent&) {
		if (target_ == Target::None) {
			return;
		}
		const Target was = target_;
		target_ = Target::None;
		if (routing_) {
			routing_ = false;
			(was == Target::Power ? *power_ : amount_).endAmountGesture();
			redraw();
			return;
		}
		if (dragged_) {
			amount_.endGesture();
			const auto percent = static_cast<int>(std::lround(shownAt(amount_.normalized()) * 100.0f));
			say(caption_ + " " + std::to_string(percent) + "%");
			redraw();
			return;
		}
		if (power_ == nullptr) {
			return; // AMOUNT ONLY: a click is nothing (the section's chip is the switch)
		}
		// A CLICK IS THE POWER, and the amount stays where it was.
		const bool wasOn = power_->value() >= 0.5;
		power_->beginGesture();
		power_->setValue(wasOn ? power_->desc().min : power_->desc().max);
		power_->endGesture();
		say(caption_ + (wasOn ? " off" : " on"));
		redraw();
	};
	// LAST, after every `=` above — see `installTooltipHover`.
	installTooltipHover(*this, *this);
}

const char* FaderPill::tooltipAt(visage::Point local) const {
	// THE PRESS'S OWN SPLIT: over the power symbol the thing under the hand is the power, everywhere else
	// the amount — so the tooltip describes what a press there would reach.
	const bool onGlyph = powerGlyphShown() && powerGlyph().contains(local);
	return tooltipOf(onGlyph ? power_ : &amount_);
}

std::optional<LabelFace> FaderPill::labelFaceAt(visage::Point local) const {
	if (caption_.empty() || (powerGlyphShown() && powerGlyph().contains(local))) {
		return std::nullopt;
	}
	// `draw`'s rooms: the whole pill centred, or its left half beside a readout (less the inset).
	const auto w = static_cast<float>(width());
	const float room = readout_.empty() ? w : w * 0.5f - 7.0f;
	const char* name = amount_.desc().name;
	return LabelFace { .label = caption_,
		               .full = name != nullptr ? name : caption_,
		               .cut = textWidth(caption_, font(kKnobLabelSize)) > room };
}

void FaderPill::setTerrain(std::optional<float> terrain) {
	if (terrain == terrain_) {
		return;
	}
	terrain_ = terrain;
	redraw();
}

float FaderPill::shownAt(double normalized) const {
	const auto n = static_cast<float>(std::clamp(normalized, 0.0, 1.0));
	return terrain_ ? fieldWithOverride(*terrain_, n) : n;
}

void FaderPill::setActive(bool active) {
	if (active == active_) {
		return;
	}
	active_ = active;
	redraw();
}

void FaderPill::setHover(bool over) {
	if (over == hovering_) {
		return;
	}
	hovering_ = over;
}

bool FaderPill::powered() const {
	// WHERE MODULATION HAS PUT IT, not the base — a gate routed to the power turns the pill on and off
	// in front of you, and a pill that showed the base would say Off while the sound was on.
	return power_ == nullptr || power_->normalizedModulated() >= 0.5;
}

bool FaderPill::powerRingShown() const {
	// ROUTED, AND NOT ARMED — armed, the symbol says it instead.
	if (power_ == nullptr) {
		return false;
	}
	const device::ModDisplay p = power_->display();
	if (!p.isDestination || p.armed) {
		return false;
	}
	const device::Modulatable::Span span = power_->amountSpan();
	return span.hi > span.lo || p.amount != 0.0f || p.routedElsewhere; // a route whose reach clamps is a route

}

bool FaderPill::powerGlyphShown() const {
	if (power_ == nullptr) {
		return false;
	}
	const device::ModDisplay p = power_->display();
	return p.isDestination && p.armed;
}

float FaderPill::captionBand() const {
	return stacked_ ? std::max(0.0f, std::min(kBandHeight, static_cast<float>(height()) - kThinTrack)) : 0.0f;
}

visage::Bounds FaderPill::powerGlyph() const {
	const float band = stacked_ ? captionBand() : static_cast<float>(height());
	const float d = std::max(band - (stacked_ ? 2.0f : 4.0f), 6.0f);
	return { width() - d - 2.0f, (band - d) * 0.5f, d, d };
}

bool FaderPill::mappable(const device::Modulatable& control, bool altDown) {
	// ALT EDITS THE VALUE UNDERNEATH; otherwise ONE answer, asked of the control — `ValueBox::mappable`'s
	// note is why it is one: armed AND this source may actually reach here.
	return !altDown && control.display().routable;
}

void FaderPill::refreshWatch() {
	ModState* state = routingStateOf(amount_);
	if (state == watched_) {
		return;
	}
	watched_ = state;
	watch_ = state != nullptr ? state->watch(this) : Watch {};
}

bool FaderPill::captionFits() const {
	const float around = terrain_ ? kTraitInset + 4.0f + kBentArrow : 2.0f; // a trait's inset and its arrow
	return textWidth(caption_, font(kKnobLabelSize)) <= static_cast<float>(width()) - around;
}

void FaderPill::draw(visage::Canvas& canvas) {
	drawFace(canvas);
	if (controlEditsSound(amount_) || (power_ != nullptr && controlEditsSound(*power_))) {
		drawPerSoundDot(canvas);
	}
}

void FaderPill::drawFace(visage::Canvas& canvas) {
	refreshWatch();
	const float w = width();
	const float h = height();
	const device::ModDisplay mod = amount_.display();
	const bool lit = mod.isDestination && mod.armed;
	const bool on = powered();
	const double base = std::clamp(amount_.normalized(), 0.0, 1.0);

	canvas.setColor(withAlpha(kSurfaceRaised, 0.9f));
	canvas.roundedRectangle(0.0f, 0.0f, w, h, kRadius);

	const float shown = shownAt(base);
	// THE FADER'S PART OF THE FACE: all of it, or what lies under a stacked pill's caption band.
	const float top = captionBand();
	const float track = h - top;
	const float textH = stacked_ ? top : h;
	const float textRailH = stacked_ ? top : h - kRailRoom;
	if (stacked_) {
		canvas.setColor(withAlpha(kVoid, 0.45f));
		canvas.roundedRectangle(0.0f, top, w, track, std::min(kRadius, track * 0.5f));
	}

	// THE AMOUNT — `kValue`, the knob's own value colour, never `kAccent`: the mini slider's face is
	// the same colour as a normal knob's displacement, to prevent confusion under mod glow. Full
	// while powered, dim while off — the amount is KEPT while off, and the pill says so.
	// A TRAIT FILLS ONLY WHAT THE TERRAIN AND THE RESULT SHARE, and dimmer: the span between them is the bend's, in its own colour.
	const float filled = terrain_ ? std::min(shown, std::clamp(*terrain_, 0.0f, 1.0f)) : shown;
	if (filled > 0.0f) {
		const float alpha = on ? (active_ ? (terrain_ ? 0.45f : 0.85f) : 0.3f) : 0.22f;
		canvas.setColor(withAlpha(kValue, alpha));
		canvas.roundedRectangle(0.0f, top, std::max(filled * w, 2.0f * kRadius), track, std::min(kRadius, track * 0.5f));
	}

	// THE REACH — how far a full-strength source would carry the amount, the box's full-height bar in
	// the modulation colour: brighter while that source is armed.
	if (mod.isDestination) {
		const device::Modulatable::Span span = amount_.amountSpan();
		if (span.hi > span.lo) {
			canvas.setColor(withAlpha(kModulation, lit ? 0.34f : 0.20f));
			canvas.rectangle(shownAt(span.lo) * w, top, (shownAt(span.hi) - shownAt(span.lo)) * w, track);
		}
		else if (mod.routedElsewhere || mod.amount != 0.0f) { // a route whose reach clamps is a route
			canvas.setColor(withAlpha(kModulation, 0.5f));
			canvas.circle(2.0f, top + 2.0f, 3.0f);
		}
	}

	const float railLeft = kRailInset;
	const float railRight = w - kRailInset;
	if (terrain_) {
		// THE TERRAIN'S OWN VALUE (the mark) AND THE BEND from it to the result: UP is lit solid above the mark, DOWN is a faint span below
		// it (what was taken away) over a lit line.
		const float mark = std::clamp(*terrain_, 0.0f, 1.0f) * w;
		const float result = shown * w;
		const float bright = active_ ? 1.0f : 0.4f;
		if (result > mark + 0.5f) {
			canvas.setColor(withAlpha(kAccent, 0.9f * bright));
			canvas.rectangle(mark, top, result - mark, track);
		}
		else if (result < mark - 0.5f) {
			canvas.setColor(withAlpha(kAccent, 0.3f * bright));
			canvas.rectangle(result, top, mark - result, track);
			canvas.setColor(withAlpha(kAccent, bright));
			canvas.rectangle(result, h - kBendStrip, mark - result, kBendStrip);
		}
		canvas.setColor(withAlpha(kInk, 0.9f * bright));
		canvas.rectangle(std::clamp(mark - 1.0f, 0.0f, w - 2.0f), top, 2.0f, track);
	}
	else if (!stacked_) {
		// THE RAIL — what makes it read as a fader before it is touched, with the field's own (50%) ticked.
		//
		// **NO HANDLE.** There was one, standing at the amount: exactly at the fill's edge, so it rode the
		// meniscus as a second mark and read as a glitch — a small tick following the meniscus.
		// The fill's edge IS the amount, and a kept amount draws dim
		// while off, so a handle said nothing the fill did not.
		const float railY = h - 3.5f;
		canvas.setColor(withAlpha(base > 0.0 ? kVoid : kLine, active_ ? 0.45f : 0.2f));
		canvas.segment(railLeft, railY, railRight, railY, 1.0f, true);
		const float mid = (railLeft + railRight) * 0.5f;
		canvas.segment(mid, railY - 2.0f, mid, railY + 2.0f, 1.0f, true); // the field's own, 50%
	}

	// THE MODULATED AMOUNT, LIVE — where modulation has put it this frame, in the modulation colour, so
	// a moving amount is seen moving (the knob's live dot, as a pill has room for it).
	if (mod.isDestination) {
		const double live = std::clamp(amount_.normalizedModulated(), 0.0, 1.0);
		if (std::fabs(live - base) > 1e-4) {
			const float x = railLeft + (railRight - railLeft) * shownAt(live);
			canvas.setColor(withAlpha(kVoid, 0.8f)); // the keyline, as the knob's dot wears
			canvas.roundedRectangle(x - 2.0f, top + 1.0f, 4.0f, std::max(0.0f, track - 2.0f), 1.5f);
			canvas.setColor(kModulatedDot);
			canvas.roundedRectangle(x - 1.0f, top + 2.0f, 2.0f, std::max(0.0f, track - 4.0f), 1.0f);
		}
	}

	// THE BORDER IS THE MAPPING SIGNAL — the modulation colour while an armed source could route here.
	// A GREYED PILL'S SIGNAL IS DIMMER (QK, by design): plainly lit, plainly not the live pill beside it.
	if (lit) {
		drawBoxOutline(canvas, 0.0f, 0.0f, w, h, kRadius, boxOutlineOf(false, true, true), active_ ? 1.0f : 0.5f);
	}
	else {
		canvas.setColor(withAlpha(kLine, active_ ? 0.6f : 0.3f));
		canvas.roundedRectangleBorder(0.0f, 0.0f, w, h, kRadius, 1.0f);
	}

	canvas.setColor(!active_ ? kDisabled : (on ? kInk : kMuted));
	if (terrain_) {
		canvas.text(caption_, font(kKnobLabelSize), visage::Font::kLeft, kTraitInset, 0.0f, w - kTraitInset, textH);
		// BENT SHOWS EVEN WHERE THE SPAN IS A SLIVER (a terrain already near an end): an arrow beside the name, the way it is bent.
		if (std::fabs(base - 0.5) > 1e-3) {
			const float x = kTraitInset + textWidth(caption_, font(kKnobLabelSize)) + 4.0f;
			const float tip = base > 0.5 ? -3.0f : 3.0f;
			canvas.setColor(active_ ? kInk : kDisabled);
			canvas.triangle(x, textH * 0.5f - tip, x + kBentArrow, textH * 0.5f - tip, x + kBentArrow * 0.5f, textH * 0.5f + tip);
		}
	}
	else if (readout_.empty()) {
		canvas.text(caption_, font(kKnobLabelSize), visage::Font::kCenter, 0.0f, 0.0f, w, textRailH);
	}
	else {
		// CAPTION LEFT, READOUT RIGHT — clear of the power ring, which sits at the right end when it shows.
		constexpr float kTextInset = 7.0f;
		const float right = powerRingShown() ? std::max(textH - (stacked_ ? 5.0f : 10.0f), 5.0f) + 6.0f : 0.0f;
		canvas.text(caption_, font(kKnobLabelSize), visage::Font::kLeft, kTextInset, 0.0f, w * 0.5f, textRailH);
		canvas.text(readout_, font(kKnobLabelSize), visage::Font::kRight, w * 0.35f, 0.0f,
		            std::max(0.0f, w * 0.65f - kTextInset - right), textRailH);
	}

	// **THE POWER'S MODULATION, SHOWN** — the power ('active') had no modulated-amount display.
	// The amount has its reach bar and its live mark; the power had nothing outside the
	// armed symbol. Its REACH is how far a full-strength route carries the switch (`amountSpan`, 0..1);
	// its LIVE state is `powered()`, which already follows modulation.
	const device::ModDisplay powerMod = power_ != nullptr ? power_->display() : device::ModDisplay {};
	const device::Modulatable::Span powerSpan =
	    powerMod.isDestination && power_ != nullptr ? power_->amountSpan() : device::Modulatable::Span {};
	const float powerReach = std::clamp(powerSpan.hi - powerSpan.lo, 0.0f, 1.0f);

	if (powerRingShown()) {
		// NOT ARMED: a small ring at the right end says "this switch is modulated", and its centre fills
		// while modulation has it ON — so a gate on the power is seen opening and closing.
		const float d = std::max(textH - (stacked_ ? 5.0f : 10.0f), 5.0f);
		const float x = w - d - 4.0f;
		const float y = (textH - d) * 0.5f;
		canvas.setColor(withAlpha(kModulation, 0.9f));
		canvas.ring(x, y, d, 1.0f);
		if (on) {
			canvas.circle(x + d * 0.25f, y + d * 0.25f, d * 0.5f);
		}
	}

	// THE POWER SYMBOL, ONLY IN MOD-ASSIGN MODE AND ONLY WHERE THE POWER IS A DESTINATION.
	if (powerGlyphShown()) {
		const device::ModDisplay p = powerMod;
		const visage::Bounds g = powerGlyph();
		const float r = g.width() * 0.5f;
		const float cx = g.x() + r;
		const float cy = g.y() + r;
		canvas.setColor(withAlpha(kSurface, 0.95f));
		canvas.circle(g.x(), g.y(), g.width());
		// ITS FILL IS THE ARMED SOURCE'S REACH on the switch — deeper the further a full-strength route
		// carries it — so the symbol shows the modulated amount as the face's bar does for the amount.
		if (powerReach > 0.0f) {
			canvas.setColor(withAlpha(kModulation, 0.2f + 0.5f * powerReach));
			canvas.circle(g.x(), g.y(), g.width());
		}
		canvas.setColor(p.routable ? kModulation : kMuted);
		canvas.ring(g.x() + 2.0f, g.y() + 2.0f, g.width() - 4.0f, 1.2f);
		canvas.setColor(withAlpha(kSurface, 0.95f));
		canvas.rectangle(cx - 1.5f, g.y() + 1.0f, 3.0f, r * 0.6f); // the gap in the ring at the top
		canvas.setColor(p.routable ? kModulation : kMuted);
		canvas.segment(cx, g.y() + 2.5f, cx, cy, 1.2f, true); // the stroke through it
	}
}

} // namespace feathers::ui

namespace feathers::ui {

ControlFace::ModLook FaderPill::modLookFor(const device::Modulatable& c) const {
	if (&c == &amount_) {
		const device::ModDisplay mod = amount_.display();
		if (!mod.isDestination) {
			return {};
		}
		const device::Modulatable::Span span = amount_.amountSpan();
		// THE BORDER (`draw`'s `lit`) and, not armed, the reach bar or the routed-elsewhere dot.
		return { true, mod.isDestination && mod.armed, !mod.armed && (span.hi > span.lo || mod.amount != 0.0f || mod.routedElsewhere), controlEditsSound(amount_) };
	}
	if (power_ != nullptr && &c == power_) {
		if (!power_->display().isDestination) {
			return {};
		}
		return { true, powerGlyphShown(), powerRingShown(), controlEditsSound(*power_) };
	}
	return {};
}

} // namespace feathers::ui
