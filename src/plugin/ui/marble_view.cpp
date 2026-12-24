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

#include "plugin/ui/marble_view.h"

#include "plugin/ui/mod_route_menu.h"
#include "plugin/ui/theme.h"
#include "plugin/ui/value_announce.h"

#include <algorithm>
#include <cmath>

namespace feathers::ui {

namespace mbl = fx::marble;

namespace {

/// THE HEIGHT HANDLE's TRAVEL: from this far above the top ramp (the shortest fall) to the plot's top.
constexpr float kLowestDrop = 6.0f;

} // namespace

MarbleView::MarbleView(const backplane::DeviceHost& host, DeviceInstanceId device, device::Modulatable& height,
                       device::Modulatable& slope)
    : host_(host), device_(device), controls_ { &height, &slope } {
	// EACH HANDLE IS A ONE-AXIS `ModHandle` along y.
	mods_[Height] = ModHandle({ ModHandleAxis { &height, false, [this](double v) { return heightY(v); } } });
	mods_[Slope] = ModHandle({ ModHandleAxis { &slope, false, [this](double v) { return slopeY(v); } } });

	onMouseDown() = [this](const visage::MouseEvent& e) {
		const int which = handleAt(e.position);
		if (which < 0) {
			return;
		}
		if (e.repeatClickCount() >= 2) {
			(void)controlOf(which).resetToDefault();
			redraw();
			return;
		}
		ModHandle& mod = mods_[static_cast<size_t>(which)];
		if (e.shouldTriggerPopup() && mod.showMenu(*this)) {
			return;
		}
		dragging_ = which;
		gestureOpen_ = false;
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
			if (!gestureOpen_) {
				controlOf(dragging_).beginGesture();
				gestureOpen_ = true;
			}
			controlOf(dragging_).setValue(dragging_ == Height ? heightOf(e.position.y) : slopeOf(e.position.y));
		}
		redraw();
	};
	onMouseUp() = [this](const visage::MouseEvent&) {
		if (dragging_ < 0) {
			return;
		}
		if (mods_[static_cast<size_t>(dragging_)].endRoute()) {
			// the route gesture is closed
		}
		else if (gestureOpen_) {
			controlOf(dragging_).endGesture();
			announceControl(*this, controlOf(dragging_));
		}
		gestureOpen_ = false;
		dragging_ = -1;
		redraw();
	};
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
	installTooltipHover(*this, *this);
}

device::Modulatable& MarbleView::controlOf(int handle) const {
	return *controls_[static_cast<size_t>(std::clamp(handle, 0, kHandles - 1))];
}

double MarbleView::slope() const {
	return std::clamp(controlOf(Slope).value(), 0.0, 1.0);
}

//--------------------------------------------------------------------------------------------------//
// GEOMETRY.                                                                                          //
//--------------------------------------------------------------------------------------------------//

visage::Bounds MarbleView::plotBounds() const {
	const float inset = 2.0f;
	return { inset, inset, std::max(0.0f, width() - 2.0f * inset), std::max(0.0f, height() - 2.0f * inset) };
}

int MarbleView::levels() const {
	const float v = host_.fieldAt(device_, static_cast<size_t>(mbl::Param::Levels));
	return std::clamp(static_cast<int>(std::lround(v)), 1, mbl::kMaxLevels);
}

float MarbleView::leftX() const {
	return plotBounds().x() + kHandleRadius + 4.0f;
}

float MarbleView::rightX() const {
	return std::max(leftX() + 1.0f, plotBounds().right() - kHandleRadius - 4.0f);
}

float MarbleView::rampTop(int level) const {
	const visage::Bounds plot = plotBounds();
	return plot.y() + kDropShare * plot.height() + static_cast<float>(level) * rampGap();
}

float MarbleView::rampGap() const {
	const visage::Bounds plot = plotBounds();
	const float span = plot.height() * (1.0f - kDropShare) - kCupHeight;
	return std::max(1.0f, span / static_cast<float>(levels()));
}

float MarbleView::tiltOf(double s) const {
	return rampGap() * (kMinTilt + (kMaxTilt - kMinTilt) * static_cast<float>(std::clamp(s, 0.0, 1.0)));
}

std::array<float, fx::marble::kObstacles> MarbleView::obstacleAmounts() const {
	// THE ENGINE's LAW (`kindAmountsOf`), so the picture draws what is heard: the chosen kind, or under Twist all of them.
	const auto field = [&](mbl::Param p) { return host_.fieldAt(device_, static_cast<size_t>(p)); };
	return mbl::obstacleAmountsOf(static_cast<int>(std::lround(field(mbl::Param::ObstacleKind))),
	                              field(mbl::Param::ObstacleAmount), field(mbl::Param::ObstacleTwist));
}

double MarbleView::slopeAt(int level) const {
	const auto field = [&](mbl::Param p) { return host_.fieldAt(device_, static_cast<size_t>(p)); };
	const float amount = obstacleAmounts()[static_cast<size_t>(mbl::ObstacleKind::RampVar)];
	if (!(amount > 0.0f)) {
		return slope();
	}
	return mbl::rampSlopeOf(level, static_cast<float>(slope()), field(mbl::Param::ObstacleRampVar), amount);
}

std::vector<MarbleView::Span> MarbleView::spansOf(int level) const {
	const float amount = obstacleAmounts()[static_cast<size_t>(mbl::ObstacleKind::Gaps)];
	if (!(amount > 0.0f)) {
		return { Span {} };
	}
	const mbl::Gaps g = mbl::gapsOf(level, host_.fieldAt(device_, static_cast<size_t>(mbl::Param::ObstacleGaps)), amount);
	// THE GAPS ARE ALONG THE RAMP (the engine's x); the picture's spans are across it, so an odd ramp's are mirrored.
	std::vector<Span> holes;
	for (int j = 0; j < g.count; ++j) {
		const double a = mbl::acrossOf(level, g.gap[static_cast<size_t>(j)].from);
		const double b = mbl::acrossOf(level, g.gap[static_cast<size_t>(j)].to);
		holes.push_back({ std::min(a, b), std::max(a, b) });
	}
	std::sort(holes.begin(), holes.end(), [](const Span& x, const Span& y) { return x.from < y.from; });
	std::vector<Span> out;
	double at = 0.0;
	for (const Span& h : holes) {
		if (h.from > at) {
			out.push_back({ at, h.from });
		}
		at = std::max(at, h.to);
	}
	if (at < 1.0) {
		out.push_back({ at, 1.0 });
	}
	return out;
}

float MarbleView::bumperHeight() const {
	const float amount = obstacleAmounts()[static_cast<size_t>(mbl::ObstacleKind::Bumpers)];
	if (!(amount > 0.0f)) {
		return 0.0f;
	}
	const mbl::Bumper b = mbl::bumperOf(host_.fieldAt(device_, static_cast<size_t>(mbl::Param::ObstacleBumpers)), amount);
	return b.reach > 0.0 ? std::max(3.0f, static_cast<float>(b.reach) * 0.8f * rampGap()) : 0.0f;
}

visage::Point MarbleView::onRamp(int level, double across) const {
	const double a = std::clamp(across, 0.0, 1.0);
	// AN EVEN RAMP'S TOP END IS ON THE LEFT, an odd one's on the right: each runs downhill the way a marble rolls it.
	const double down = level % 2 == 0 ? a : 1.0 - a;
	return { leftX() + static_cast<float>(a) * (rightX() - leftX()), rampTop(level) + static_cast<float>(down) * tiltOf(slopeAt(level)) };
}

visage::Point MarbleView::marbleAt(int level, double along, double h) const {
	const visage::Point base = onRamp(level, mbl::acrossOf(level, along));
	// THE FALL IT IS IN, in pixels: onto the top ramp from the Height handle; onto a lower one from the low end above.
	float fall = 0.0f;
	if (level == 0) {
		fall = handleShown(Height) ? base.y - heightY(controlOf(Height).value()) : 0.7f * kDropShare * plotBounds().height();
	}
	else {
		fall = base.y - (rampTop(level - 1) + tiltOf(slopeAt(level - 1)));
	}
	fall = std::max(0.0f, fall - kMarbleRadius);
	return { base.x, base.y - kMarbleRadius - static_cast<float>(std::clamp(h, 0.0, 1.0)) * fall };
}

float MarbleView::heightY(double heightLog2) const {
	const visage::Bounds plot = plotBounds();
	const double t = std::clamp((heightLog2 - mbl::kHeightLog2Min) / (mbl::kHeightLog2Max - mbl::kHeightLog2Min), 0.0, 1.0);
	const float low = rampTop(0) - kLowestDrop;
	const float high = plot.y() + kHandleRadius + 2.0f;
	return low + static_cast<float>(t) * (high - low);
}

double MarbleView::heightOf(float y) const {
	const visage::Bounds plot = plotBounds();
	const float low = rampTop(0) - kLowestDrop;
	const float high = plot.y() + kHandleRadius + 2.0f;
	const double t = std::clamp(static_cast<double>((y - low) / std::min(-1.0f, high - low)), 0.0, 1.0);
	return mbl::kHeightLog2Min + t * (mbl::kHeightLog2Max - mbl::kHeightLog2Min);
}

float MarbleView::slopeY(double s) const {
	return rampTop(0) + tiltOf(s);
}

double MarbleView::slopeOf(float y) const {
	const float span = std::max(1.0f, rampGap() * (kMaxTilt - kMinTilt));
	return std::clamp(static_cast<double>((y - rampTop(0) - rampGap() * kMinTilt) / span), 0.0, 1.0);
}

visage::Point MarbleView::handleCentre(int which) const {
	if (which == Height) {
		return { onRamp(0, mbl::kLandAt).x, heightY(controlOf(Height).value()) };
	}
	return { rightX(), slopeY(slope()) };
}

bool MarbleView::handleShown(int which) const {
	if (which != Height) {
		return true;
	}
	const device::ParamDesc& d = mbl::kParamDescs[static_cast<size_t>(mbl::Param::Height)];
	return device::relevantFor(d, host_.fieldAt(device_, static_cast<size_t>(d.gateControl)));
}

int MarbleView::handleAt(visage::Point p) const {
	std::array<visage::Point, kHandles> centres {};
	for (int h = 0; h < kHandles; ++h) {
		// A HANDLE NOT DRAWN TAKES NO PRESS: parked far outside, where `nearest` never reaches it.
		centres[static_cast<size_t>(h)] = handleShown(h) ? handleCentre(h) : visage::Point { -1.0e6f, -1.0e6f };
	}
	const size_t at = ModHandle::nearest(centres, p, kHandleRadius);
	return at == ModHandle::npos ? -1 : static_cast<int>(at);
}

std::string MarbleView::labelOf(int handle, bool withValue) const {
	const char* name = handle == Height ? "Height" : "Slope";
	if (!withValue) {
		return name;
	}
	return std::string(name) + " " + controlOf(handle).text();
}

void MarbleView::refreshWatch() {
	ModState* state = routingStateOf(*controls_[0]);
	if (state == watched_) {
		return;
	}
	watched_ = state;
	watch_ = state != nullptr ? state->watch(this) : Watch {};
}

void MarbleView::offeredControls(std::vector<Offered>& out) const {
	for (int h = 0; h < kHandles; ++h) {
		if (handleShown(h)) {
			out.push_back({ controls_[static_cast<size_t>(h)], Road::Gesture });
		}
	}
}

const char* MarbleView::tooltipAt(visage::Point local) const {
	const int which = handleAt(local);
	if (which == Height) {
		return "Height: how far each marble falls onto a ramp. Higher waits longer before it lands, and bounces longer";
	}
	if (which == Slope) {
		return "Slope: how steep the ramps are. Lower is steeper, so a marble rolls to the next drop sooner";
	}
	return "The run: every hit drops a marble made of itself. Each landing replays it, each bounce quicker and quieter, "
	       "then it rolls off to the ramp below. Drag the drop point for the fall, the ramp's end for the slope";
}

//--------------------------------------------------------------------------------------------------//
// THE READINGS AND THE DRAWING.                                                                      //
//--------------------------------------------------------------------------------------------------//

bool MarbleView::refresh() {
	refreshWatch(); // a state installed after the card or window bound one is found here
	const size_t count = host_.readingCountAt(device_);
	if (count < static_cast<size_t>(mbl::Reading::kCount)) {
		const bool had = model_.live;
		model_ = {};
		lastClackSeq_ = -1;
		return had;
	}
	const auto reading = [&](size_t i) {
		const float v = host_.readingAt(device_, i);
		return std::isfinite(v) ? v : 0.0f;
	};
	const Model was = model_;
	model_.live = true;
	bool any = false;
	for (size_t i = 0; i < static_cast<size_t>(mbl::kSlots); ++i) {
		const size_t at = static_cast<size_t>(mbl::Reading::Slots) + 3 * i;
		Marble& m = model_.marbles[i];
		m.level = static_cast<int>(std::lround(reading(at + mbl::kSlotLevel)));
		m.along = std::clamp(reading(at + mbl::kSlotAlong), 0.0f, 1.0f);
		m.height = std::clamp(reading(at + mbl::kSlotHeight), 0.0f, 1.0f);
		const Marble& w = was.marbles[i];
		any = any || m.level != w.level || m.along != w.along || m.height != w.height;
	}
	const int clackSeq = static_cast<int>(std::lround(reading(static_cast<size_t>(mbl::Reading::ClackSeq))));
	const bool flashing = model_.clackAge < kClackLife;
	if (lastClackSeq_ >= 0 && clackSeq != lastClackSeq_) {
		model_.clackAge = 0;
	}
	else if (model_.clackAge < kClackLife) {
		++model_.clackAge;
	}
	lastClackSeq_ = clackSeq;
	return any || flashing || model_.clackAge < kClackLife || !was.live;
}

void MarbleView::draw(visage::Canvas& canvas) {
	const visage::Bounds plot = plotBounds();
	if (plot.width() <= 0.0f || plot.height() <= 0.0f) {
		return;
	}
	canvas.setColor(kSurfaceRaised);
	canvas.roundedRectangle(plot.x(), plot.y(), plot.width(), plot.height(), 2.0f);
	const int n = levels();

	// THE RAMPS, top to bottom, and the drop between each one's low end and the next one's start.
	canvas.setColor(withAlpha(kLine, 0.9f));
	for (int level = 0; level < n; ++level) {
		// IN PIECES where Gaps opens holes in it.
		for (const Span& span : spansOf(level)) {
			const visage::Point a = onRamp(level, span.from);
			const visage::Point b = onRamp(level, span.to);
			canvas.segment(a.x, a.y, b.x, b.y, 1.5f, true);
		}
	}
	// THE BUMPERS: a post at each ramp's low end, as tall as its first throw is far.
	if (const float post = bumperHeight(); post > 0.0f) {
		canvas.setColor(withAlpha(kAccent, 0.8f));
		for (int level = 0; level < n; ++level) {
			const visage::Point end = onRamp(level, level % 2 == 0 ? 1.0 : 0.0);
			canvas.segment(end.x, end.y, end.x, end.y - post, 2.0f, true);
		}
		canvas.setColor(withAlpha(kLine, 0.9f));
	}
	// THE CUP, under the last ramp's low end.
	canvas.setColor(withAlpha(kLine, 0.8f));
	const visage::Point lastLow = onRamp(n - 1, (n - 1) % 2 == 0 ? 1.0 : 0.0);
	const float cupW = 16.0f;
	const float cupX = std::clamp(lastLow.x - 0.5f * cupW, plot.x() + 1.0f, plot.right() - cupW - 1.0f);
	const float cupTop = plot.bottom() - kCupHeight + 2.0f;
	canvas.setColor(withAlpha(kLine, 0.8f));
	canvas.segment(cupX, cupTop, cupX + 2.0f, plot.bottom() - 2.0f, 1.0f, true);
	canvas.segment(cupX + 2.0f, plot.bottom() - 2.0f, cupX + cupW - 2.0f, plot.bottom() - 2.0f, 1.0f, true);
	canvas.segment(cupX + cupW - 2.0f, plot.bottom() - 2.0f, cupX + cupW, cupTop, 1.0f, true);

	// A CLACK: the plot's edge flashes amber, fading.
	if (model_.live && model_.clackAge < kClackLife) {
		const float life = static_cast<float>(model_.clackAge) / static_cast<float>(kClackLife);
		canvas.setColor(withAlpha(kAccent, 0.7f * (1.0f - life)));
		canvas.roundedRectangleBorder(plot.x(), plot.y(), plot.width(), plot.height(), 2.0f, 1.0f);
	}

	// THE MARBLES, where the engine has them; those in the cup sit in a row in it.
	if (model_.live) {
		int inCup = 0;
		for (const Marble& m : model_.marbles) {
			if (m.level < 0) {
				continue;
			}
			visage::Point at {};
			if (m.level >= mbl::kMaxLevels) {
				at = { cupX + 4.0f + static_cast<float>(inCup % 3) * 4.0f, plot.bottom() - 2.0f - kMarbleRadius };
				++inCup;
			}
			else if (m.level < n) {
				at = marbleAt(m.level, m.along, m.height);
			}
			else {
				continue; // a marble still on a ramp Levels has just taken away: it drops to the cup at that ramp's end
			}
			canvas.setColor(kValue);
			canvas.circle(at.x - kMarbleRadius, at.y - kMarbleRadius, 2.0f * kMarbleRadius);
		}
	}

	// THE HANDLES, last: modulation under and over each, as every plot handle draws it.
	for (int h = 0; h < kHandles; ++h) {
		if (!handleShown(h)) {
			continue;
		}
		const visage::Point at = handleCentre(h);
		const ModHandle& mod = mods_[static_cast<size_t>(h)];
		mod.drawUnder(canvas, at.x, at.y, kHandleRadius);
		canvas.setColor(h == Height ? kAccent : kSurfaceRaised);
		canvas.circle(at.x - kHandleRadius, at.y - kHandleRadius, 2.0f * kHandleRadius);
		if (h == Slope) {
			canvas.setColor(kAccent);
			canvas.ring(at.x - kHandleRadius, at.y - kHandleRadius, 2.0f * kHandleRadius, 1.5f);
		}
		mod.drawOver(canvas, at.x, at.y, kHandleRadius);
	}

	// THE LABELS, while the picture is hovered or a handle is in the hand: the names, the active one with its value.
	if (hovering_ || dragging_ >= 0) {
		const visage::Font label = font(kKnobLabelSize);
		constexpr float kW = 90.0f;
		constexpr float kH = 11.0f;
		const int active = dragging_ >= 0 ? dragging_ : hovered_;
		for (int h = 0; h < kHandles; ++h) {
			if (!handleShown(h)) {
				continue;
			}
			const visage::Point at = handleCentre(h);
			const bool isActive = h == active;
			float x = at.x + kHandleRadius + 4.0f;
			const float y = std::clamp(at.y - 0.5f * kH, plot.y() + 2.0f, std::max(plot.y() + 2.0f, plot.bottom() - kH - 2.0f));
			bool rightAligned = false;
			if (x + kW > plot.right() - 2.0f) {
				x = at.x - kHandleRadius - 4.0f - kW;
				rightAligned = true;
			}
			x = std::clamp(x, plot.x() + 2.0f, std::max(plot.x() + 2.0f, plot.right() - kW - 2.0f));
			canvas.setColor(isActive ? kInk : withAlpha(kMuted, 0.9f));
			canvas.text(labelOf(h, isActive), label, rightAligned ? visage::Font::kRight : visage::Font::kLeft, x, y, kW, kH);
		}
	}
}

} // namespace feathers::ui
