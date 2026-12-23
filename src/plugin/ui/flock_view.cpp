/*
 * Copyright © 2026 Owlet Records
 *
 * This file is part of Feathers.
 *
 * Feathers is free software: you can redistribute it and/or modify it under the
 * terms of the GNU General Public License as published by the Free Software Foundation,
 * either version 3 of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 * without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with this program.
 * If not, see <https://www.gnu.org/licenses/>.
 *
 * --- Additional terms under GNU GPL version 3 section 7 ---
 * This file requires preservation of the above copyright notice and author attribution
 * in all copies or substantial portions of this file.
 */

#include "plugin/ui/flock_view.h"

#include "plugin/ui/mod_route_menu.h"
#include "plugin/ui/plot_grid.h"
#include "plugin/ui/theme.h"
#include "plugin/ui/value_announce.h"

#include <algorithm>
#include <cmath>

namespace feathers::ui {

namespace mur = fx::murmuration;

namespace {

/// A HANDLE AT ITS CONTROL'S ZERO SITS THIS FAR FROM HOME, so the three are never stacked on the centre where none
/// could be told from the others; the travel runs on from there to the plot's edge. The value is still the place:
/// the map is a line, just not one through the centre.
constexpr float kNearest = 12.0f;
constexpr float kDiagonal = 0.70710678f; ///< the Reaction handle sits on the circle's upper-right, at 45°

} // namespace

FlockView::FlockView(const backplane::DeviceHost& host, DeviceInstanceId device, device::Modulatable& wingspan,
                     device::Modulatable& altitude, device::Modulatable& reaction)
    : host_(host), device_(device), wingspan_(wingspan), altitude_(altitude), reaction_(reaction) {
	// EVERY HANDLE IS A `ModHandle`, its axis the coordinate the handle moves along. A MIRRORED PAIR IS TWO: the left
	// and bottom handles move away from home as the value grows, so their maps run the other way. One map shared by a
	// pair put the far handle's stroke on the near side and ran its amount drag backwards.
	const auto across = [this](float side) {
		return [this, side](double v) {
			return plotBounds().x() + 0.5f * plotBounds().width() +
			       side * (kNearest + (halfWidth() - kNearest) * static_cast<float>(v));
		};
	};
	const auto upward = [this](float side) {
		return [this, side](double v) {
			return plotBounds().y() + 0.5f * plotBounds().height() -
			       side * (kNearest + (halfHeight() - kNearest) * static_cast<float>(v));
		};
	};
	mods_[WingspanRight] = ModHandle({ ModHandleAxis { &wingspan_, true, across(1.0f) } });
	mods_[WingspanLeft] = ModHandle({ ModHandleAxis { &wingspan_, true, across(-1.0f) } });
	mods_[AltitudeTop] = ModHandle({ ModHandleAxis { &altitude_, false, upward(1.0f) } });
	mods_[AltitudeBottom] = ModHandle({ ModHandleAxis { &altitude_, false, upward(-1.0f) } });
	mods_[ReactionRim] = ModHandle({ ModHandleAxis { &reaction_, true, [this](double v) {
		                               return plotBounds().x() + 0.5f * plotBounds().width() +
		                                      (kNearest + (reactionReach() - kNearest) * static_cast<float>(v)) * kDiagonal;
	                               } } });

	onMouseDown() = [this](const visage::MouseEvent& e) {
		const int which = handleAt(e.position);
		if (which < 0) {
			return;
		}
		device::Modulatable& c = controlOf(which);
		if (e.repeatClickCount() >= 2) {
			(void)c.resetToDefault();
			redraw();
			return;
		}
		ModHandle& mod = mods_[static_cast<size_t>(which)];
		// A RIGHT-CLICK ON A ROUTED HANDLE OPENS THE SOURCES MENU, as a knob's does.
		if (e.shouldTriggerPopup() && mod.showMenu(*this)) {
			return;
		}
		dragging_ = which;
		gestureOpen_ = false;
		// ARMED, A PRESS ROUTES (one undo entry, vertical travel is the amount); else it is a value drag.
		const visage::Point at = handleCentre(which);
		if (const size_t axis = mod.routeAxisFor(e.isAltDown(), e.position, at.x, at.y); axis != ModHandle::npos) {
			mod.beginRoute(axis, e);
		}
		redraw();
	};
	onMouseDrag() = [this](const visage::MouseEvent& e) {
		if (dragging_ < 0) {
			return;
		}
		ModHandle& mod = mods_[static_cast<size_t>(dragging_)];
		if (mod.routing()) {
			mod.dragRoute(e);
		}
		else {
			device::Modulatable& c = controlOf(dragging_);
			if (!gestureOpen_) {
				c.beginGesture();
				gestureOpen_ = true;
			}
			c.setValue(valueAt(dragging_, e.position));
		}
		redraw();
	};
	onMouseUp() = [this](const visage::MouseEvent&) {
		if (dragging_ < 0) {
			return;
		}
		device::Modulatable& c = controlOf(dragging_);
		if (mods_[static_cast<size_t>(dragging_)].endRoute()) {
			// the route gesture is closed
		}
		else if (gestureOpen_) {
			c.endGesture();
			announceControl(*this, c);
		}
		gestureOpen_ = false;
		dragging_ = -1;
		redraw();
	};
	// THE HOVER: over the picture the handles say their names, and the one under the pointer its value.
	const auto hover = [this](const visage::MouseEvent& e) {
		const int under = handleAt(e.position);
		if (!hovering_ || under != hovered_) {
			hovering_ = true;
			hovered_ = under;
			redraw();
		}
	};
	onMouseEnter() = hover;
	onMouseMove() = hover;
	onMouseExit() = [this](const visage::MouseEvent&) {
		hovering_ = false;
		hovered_ = -1;
		redraw();
	};
	// AFTER THE HANDLERS: the hover hook wraps the press road (a later assignment would drop it).
	installTooltipHover(*this, *this);
}

//--------------------------------------------------------------------------------------------------//
// GEOMETRY.                                                                                          //
//--------------------------------------------------------------------------------------------------//

visage::Bounds FlockView::plotBounds() const {
	const float inset = 2.0f;
	return { inset, inset, std::max(0.0f, width() - 2.0f * inset), std::max(0.0f, height() - 2.0f * inset) };
}

float FlockView::halfWidth() const {
	return std::max(kNearest + 1.0f, 0.5f * plotBounds().width() - kHandleRadius - 2.0f);
}

float FlockView::halfHeight() const {
	return std::max(kNearest + 1.0f, 0.5f * plotBounds().height() - kHandleRadius - 2.0f);
}

float FlockView::reactionReach() const {
	return std::max(kNearest + 1.0f, std::min(halfWidth(), halfHeight()));
}

visage::Point FlockView::handleCentre(int which) const {
	const visage::Bounds plot = plotBounds();
	const float cx = plot.x() + 0.5f * plot.width();
	const float cy = plot.y() + 0.5f * plot.height();
	switch (which) {
	case WingspanRight:
	case WingspanLeft: {
		const float off = kNearest + (halfWidth() - kNearest) * static_cast<float>(wingspan_.value());
		return { which == WingspanRight ? cx + off : cx - off, cy };
	}
	case AltitudeTop:
	case AltitudeBottom: {
		const float off = kNearest + (halfHeight() - kNearest) * static_cast<float>(altitude_.value());
		return { cx, which == AltitudeTop ? cy - off : cy + off };
	}
	case ReactionRim:
	default: {
		const float r = kNearest + (reactionReach() - kNearest) * static_cast<float>(reaction_.value());
		return { cx + r * kDiagonal, cy - r * kDiagonal };
	}
	}
}

int FlockView::handleAt(visage::Point p) const {
	std::array<visage::Point, kHandles> centres {};
	for (int h = 0; h < kHandles; ++h) {
		centres[static_cast<size_t>(h)] = handleCentre(h);
	}
	if (!altitudeLive_) {
		// HIDDEN HANDLES CANNOT BE GRABBED: put them where no press can reach.
		centres[AltitudeTop] = { -1.0e6f, -1.0e6f };
		centres[AltitudeBottom] = { -1.0e6f, -1.0e6f };
	}
	const size_t at = ModHandle::nearest(centres, p, kHandleRadius);
	return at == ModHandle::npos ? -1 : static_cast<int>(at);
}

device::Modulatable& FlockView::controlOf(int handle) const {
	switch (handle) {
	case WingspanRight:
	case WingspanLeft: return wingspan_;
	case AltitudeTop:
	case AltitudeBottom: return altitude_;
	default: return reaction_;
	}
}

size_t FlockView::modOf(int handle) const {
	switch (handle) {
	case WingspanRight:
	case WingspanLeft: return 0;
	case AltitudeTop:
	case AltitudeBottom: return 1;
	default: return 2;
	}
}

double FlockView::valueAt(int handle, visage::Point p) const {
	const visage::Bounds plot = plotBounds();
	const float cx = plot.x() + 0.5f * plot.width();
	const float cy = plot.y() + 0.5f * plot.height();
	// THE HANDLE GOES TO THE HAND: either of a mirrored pair sets the same distance from home.
	double v = 0.0;
	switch (handle) {
	case WingspanRight:
	case WingspanLeft: v = (std::fabs(p.x - cx) - kNearest) / (halfWidth() - kNearest); break;
	case AltitudeTop:
	case AltitudeBottom: v = (std::fabs(p.y - cy) - kNearest) / (halfHeight() - kNearest); break;
	default: v = (std::hypot(p.x - cx, p.y - cy) - kNearest) / (reactionReach() - kNearest); break;
	}
	return std::clamp(v, 0.0, 1.0);
}

FlockView::Dot FlockView::dotOf(float across, float height, float depth) noexcept {
	// ACROSS IS PAN — through the engine's own reach curve, so a bird is drawn where it is heard — UP IS PITCH, and depth
	// is DISTANCE from the centre — the same |z| the engine delays by — so a bird far back in time is far away.
	return { 0.5f * (mur::panReach(across) + 1.0f), 0.5f * (std::clamp(height, -1.0f, 1.0f) + 1.0f),
		     std::fabs(std::clamp(depth, -1.0f, 1.0f)) };
}

std::string FlockView::labelOf(int handle, bool withValue) const {
	const size_t m = modOf(handle);
	const char* name = m == 0 ? "Wingspan" : (m == 1 ? "Altitude" : "Reaction");
	return withValue ? std::string(name) + " " + controlOf(handle).text() : std::string(name);
}

bool FlockView::isActive(int handle) const {
	const int ref = dragging_ >= 0 ? dragging_ : hovered_;
	return ref >= 0 && modOf(ref) == modOf(handle);
}

void FlockView::setAltitudeLive(bool live) {
	if (live != altitudeLive_) {
		altitudeLive_ = live;
		redraw();
	}
}

void FlockView::offeredControls(std::vector<Offered>& out) const {
	out.push_back({ &wingspan_, Road::Gesture });
	if (altitudeLive_) {
		out.push_back({ &altitude_, Road::Gesture });
	}
	out.push_back({ &reaction_, Road::Gesture });
}

const char* FlockView::tooltipAt(visage::Point local) const {
	const int which = handleAt(local);
	if (which >= 0) {
		return tooltipOf(&controlOf(which));
	}
	return "The flock: each bird is a dot — across is pan, up is pitch, smaller and dimmer is further back in time. "
	       "A hit throws them about as far as the circle; drag the handles to set Wingspan, Altitude and Reaction";
}

//--------------------------------------------------------------------------------------------------//
// THE READINGS AND THE DRAWING.                                                                      //
//--------------------------------------------------------------------------------------------------//

void FlockView::refreshWatch() {
	ModState* state = routingStateOf(wingspan_);
	if (state == watched_) {
		return;
	}
	watched_ = state;
	watch_ = state != nullptr ? state->watch(this) : Watch {};
}

bool FlockView::refresh() {
	refreshWatch(); // a state installed after the card or window bound one is found here
	const size_t count = host_.readingCountAt(device_);
	if (count < static_cast<size_t>(mur::Reading::kCount)) {
		// NOTHING PUBLISHED (the device is not running): no flock to draw, rather than a frozen one.
		const bool had = model_.birds != 0 || model_.flash != 0.0f;
		model_ = {};
		lastHitSeq_ = -1;
		return had;
	}
	const Model before = model_;
	const int birds = std::clamp(static_cast<int>(std::lround(host_.readingAt(device_, static_cast<size_t>(mur::Reading::Birds)))),
	                             0, mur::kMaxBirds);
	const int hitSeq = static_cast<int>(std::lround(host_.readingAt(device_, static_cast<size_t>(mur::Reading::HitSeq))));
	if (birds != model_.birds) {
		model_.filled = 0; // a new flock: no trails from birds that were never these
	}
	model_.birds = birds;
	for (int k = 0; k < birds; ++k) {
		auto& trail = model_.trails[static_cast<size_t>(k)];
		for (size_t age = kTrail - 1; age > 0; --age) {
			trail[age] = trail[age - 1];
		}
		trail[0] = dotOf(host_.readingAt(device_, mur::birdReading(static_cast<size_t>(k), 0)),
		                 host_.readingAt(device_, mur::birdReading(static_cast<size_t>(k), 1)),
		                 host_.readingAt(device_, mur::birdReading(static_cast<size_t>(k), 2)));
		trail[0].level = std::clamp(host_.readingAt(device_, mur::levelReading(static_cast<size_t>(k))), 0.0f, 1.0f);
	}
	model_.filled = std::min(kTrail, model_.filled + 1);
	model_.flash *= kFlashDecay;
	if (model_.flash < 0.02f) {
		model_.flash = 0.0f;
	}
	if (lastHitSeq_ >= 0 && hitSeq != lastHitSeq_) {
		model_.flash = 1.0f;
	}
	lastHitSeq_ = hitSeq;

	bool moved = before.birds != model_.birds || before.flash != model_.flash;
	for (int k = 0; k < birds && !moved; ++k) {
		const Dot& a = before.trails[static_cast<size_t>(k)][0];
		const Dot& b = model_.trails[static_cast<size_t>(k)][0];
		moved = a.x != b.x || a.y != b.y || a.depth != b.depth || a.level != b.level;
	}
	return moved;
}

void FlockView::draw(visage::Canvas& canvas) {
	refreshWatch();
	const visage::Bounds plot = plotBounds();
	if (plot.width() <= 0.0f || plot.height() <= 0.0f) {
		return;
	}
	const float cx = plot.x() + 0.5f * plot.width();
	const float cy = plot.y() + 0.5f * plot.height();
	canvas.setColor(kSurfaceRaised);
	canvas.roundedRectangle(plot.x(), plot.y(), plot.width(), plot.height(), 2.0f);
	// THE FLASH: the whole sky lights for a moment when the predator strikes.
	if (model_.flash > 0.0f) {
		canvas.setColor(withAlpha(kAccent, 0.18f * model_.flash));
		canvas.roundedRectangle(plot.x(), plot.y(), plot.width(), plot.height(), 2.0f);
	}
	// HOME: faint cross-hairs at the centre, where a gathered flock plays the input as it is.
	canvas.setColor(withAlpha(kLine, plot::kFineAlpha));
	canvas.segment(plot.x() + 1.0f, cy, plot.right() - 1.0f, cy, plot::kLineWidth, true);
	canvas.segment(cx, plot.y() + 1.0f, cx, plot.bottom() - 1.0f, plot::kLineWidth, true);

	// THE SPACE THE HANDLES SET: Wingspan's verticals, Altitude's horizontals (Grains only), Reaction's circle.
	canvas.setColor(withAlpha(kLine, 0.55f));
	for (const int h : { WingspanLeft, WingspanRight }) {
		const float x = handleCentre(h).x;
		canvas.segment(x, plot.y() + 1.0f, x, plot.bottom() - 1.0f, 1.0f, true);
	}
	if (altitudeLive_) {
		for (const int h : { AltitudeTop, AltitudeBottom }) {
			const float y = handleCentre(h).y;
			canvas.segment(plot.x() + 1.0f, y, plot.right() - 1.0f, y, 1.0f, true);
		}
	}
	const visage::Point rim = handleCentre(ReactionRim);
	const float r = std::hypot(rim.x - cx, rim.y - cy);
	canvas.setColor(withAlpha(kAccent, 0.45f));
	canvas.ring(cx - r, cy - r, 2.0f * r, 1.0f);

	// THE BIRDS, each with its trail; nearer in depth is larger and brighter. INK, not the handles' colours.
	const auto px = [&](const Dot& d) { return plot.x() + d.x * plot.width(); };
	const auto py = [&](const Dot& d) { return plot.bottom() - d.y * plot.height(); };
	for (int k = 0; k < model_.birds; ++k) {
		const auto& trail = model_.trails[static_cast<size_t>(k)];
		for (size_t age = 1; age < model_.filled; ++age) {
			const float fade = 0.35f * (1.0f - static_cast<float>(age) / static_cast<float>(kTrail));
			canvas.setColor(withAlpha(kInk, fade * (1.0f - 0.6f * trail[age].depth)));
			canvas.segment(px(trail[age - 1]), py(trail[age - 1]), px(trail[age]), py(trail[age]), 1.0f, true);
		}
		// EACH BIRD PULSES WITH ITS OWN MOTION: a quieter bird is a smaller, fainter dot.
		const Dot& d = trail[0];
		const float diameter = (6.0f - 3.5f * d.depth) * (0.55f + 0.45f * d.level);
		canvas.setColor(withAlpha(kInk, (0.85f - 0.55f * d.depth) * (0.35f + 0.65f * d.level)));
		canvas.circle(px(d) - 0.5f * diameter, py(d) - 0.5f * diameter, diameter);
	}

	// THE HANDLES, last: modulation under and over each, as every plot handle draws it.
	for (int h = 0; h < kHandles; ++h) {
		if (!altitudeLive_ && (h == AltitudeTop || h == AltitudeBottom)) {
			continue;
		}
		const visage::Point at = handleCentre(h);
		const ModHandle& mod = mods_[static_cast<size_t>(h)];
		mod.drawUnder(canvas, at.x, at.y, kHandleRadius);
		canvas.setColor(h == ReactionRim ? kAccent : kValue);
		canvas.circle(at.x - kHandleRadius, at.y - kHandleRadius, 2.0f * kHandleRadius);
		mod.drawOver(canvas, at.x, at.y, kHandleRadius);
	}

	// THE LABELS, while the picture is hovered or a handle is in the hand: each handle's name beside it (the mirrored
	// left and bottom ones stay quiet, their partners speak for the pair), the active one in ink with its value.
	if (hovering_ || dragging_ >= 0) {
		const visage::Font label = font(kKnobLabelSize);
		constexpr float kW = 90.0f;
		constexpr float kH = 11.0f;
		for (const int h : { static_cast<int>(WingspanRight), static_cast<int>(AltitudeTop), static_cast<int>(ReactionRim) }) {
			if (h == AltitudeTop && !altitudeLive_) {
				continue;
			}
			const visage::Point at = handleCentre(h);
			const bool active = isActive(h);
			// Beside the handle and inside the plot: left of the right edge's handle and under it, right of the others.
			float x = h == WingspanRight ? at.x - kHandleRadius - 4.0f - kW : at.x + kHandleRadius + 4.0f;
			float y = h == WingspanRight ? at.y + kHandleRadius + 2.0f : at.y - 0.5f * kH;
			x = std::clamp(x, plot.x() + 2.0f, std::max(plot.x() + 2.0f, plot.right() - kW - 2.0f));
			y = std::clamp(y, plot.y() + 2.0f, std::max(plot.y() + 2.0f, plot.bottom() - kH - 2.0f));
			canvas.setColor(active ? kInk : withAlpha(kMuted, 0.9f));
			canvas.text(labelOf(h, active), label, h == WingspanRight ? visage::Font::kRight : visage::Font::kLeft, x, y, kW, kH);
		}
	}
}

} // namespace feathers::ui
