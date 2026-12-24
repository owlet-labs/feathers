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

#include "plugin/ui/pond_view.h"

#include "plugin/ui/mod_route_menu.h"
#include "plugin/ui/plot_grid.h"
#include "plugin/ui/theme.h"
#include "plugin/ui/value_announce.h"

#include <algorithm>
#include <cmath>

namespace feathers::ui {

namespace pnd = fx::pond;

namespace {

constexpr double kSqrt2 = 1.4142135623730951;

/// THE DISC'S MAP UNDONE: a point (x, y) on the unit disc back to the square's (-1..1)^2 — the inverse of the
/// elliptical grid map `pond::discPoint` applies.
pnd::Point squareOfDisc(double x, double y) {
	const double r = std::hypot(x, y);
	if (r > 1.0) {
		x /= r;
		y /= r;
	}
	const double x2 = x * x;
	const double y2 = y * y;
	const auto half = [](double a) { return 0.5 * std::sqrt(std::max(0.0, a)); };
	const double sx = half(2.0 + x2 - y2 + 2.0 * kSqrt2 * x) - half(2.0 + x2 - y2 - 2.0 * kSqrt2 * x);
	const double sy = half(2.0 - x2 + y2 + 2.0 * kSqrt2 * y) - half(2.0 - x2 + y2 - 2.0 * kSqrt2 * y);
	return { std::clamp(0.5 * (sx + 1.0), 0.0, 1.0), std::clamp(0.5 * (sy + 1.0), 0.0, 1.0) };
}

} // namespace

PondView::PondView(const backplane::DeviceHost& host, DeviceInstanceId device, device::Modulatable& stoneX,
                   device::Modulatable& stoneY, device::Modulatable& leftX, device::Modulatable& leftY,
                   device::Modulatable& rightX, device::Modulatable& rightY)
    : host_(host), device_(device), controls_ { &stoneX, &stoneY, &leftX, &leftY, &rightX, &rightY } {
	// EVERY HANDLE IS A TWO-AXIS `ModHandle`: X along the view's x, Y along its y — each read at the handle's other
	// coordinate, so on a Round pond the stroke lands where the mapped point does.
	for (int h = 0; h < kHandles; ++h) {
		mods_[static_cast<size_t>(h)] = ModHandle({
		    ModHandleAxis { &xOf(h), true, [this, h](double v) { return screenOf(v, yOf(h).value()).x; } },
		    ModHandleAxis { &yOf(h), false, [this, h](double v) { return screenOf(xOf(h).value(), v).y; } },
		});
	}

	onMouseDown() = [this](const visage::MouseEvent& e) {
		const int which = handleAt(e.position);
		if (which < 0) {
			return;
		}
		if (e.repeatClickCount() >= 2) {
			(void)xOf(which).resetToDefault();
			(void)yOf(which).resetToDefault();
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
				xOf(dragging_).beginGesture();
				yOf(dragging_).beginGesture();
				gestureOpen_ = true;
			}
			const pnd::Point to = unitOf(e.position);
			xOf(dragging_).setValue(to.u);
			yOf(dragging_).setValue(to.v);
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
			xOf(dragging_).endGesture();
			yOf(dragging_).endGesture();
			announceControl(*this, xOf(dragging_));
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

device::Modulatable& PondView::xOf(int handle) const {
	return *controls_[static_cast<size_t>(2 * std::clamp(handle, 0, kHandles - 1))];
}

device::Modulatable& PondView::yOf(int handle) const {
	return *controls_[static_cast<size_t>(2 * std::clamp(handle, 0, kHandles - 1) + 1)];
}

pnd::Shore PondView::shore() const {
	return std::lround(host_.fieldAt(device_, static_cast<size_t>(pnd::Param::Shore))) == static_cast<long>(pnd::Shore::Round)
	           ? pnd::Shore::Round
	           : pnd::Shore::Square;
}

double PondView::aspect() const {
	return shore() == pnd::Shore::Round ? 1.0 : pnd::aspectOf(host_.fieldAt(device_, static_cast<size_t>(pnd::Param::Length)));
}

//--------------------------------------------------------------------------------------------------//
// GEOMETRY.                                                                                          //
//--------------------------------------------------------------------------------------------------//

visage::Bounds PondView::plotBounds() const {
	const float inset = 2.0f;
	return { inset, inset, std::max(0.0f, width() - 2.0f * inset), std::max(0.0f, height() - 2.0f * inset) };
}

visage::Bounds PondView::pondBounds() const {
	// THE POND AT ITS OWN ASPECT, as large as the plot allows, centred, a handle's reach in from the plot's edge.
	const visage::Bounds plot = plotBounds();
	const float margin = kHandleRadius + 2.0f;
	const float w = std::max(1.0f, plot.width() - 2.0f * margin);
	const float h = std::max(1.0f, plot.height() - 2.0f * margin);
	const float a = static_cast<float>(aspect());
	float pw = w;
	float ph = w / a;
	if (ph > h) {
		ph = h;
		pw = h * a;
	}
	return { plot.x() + 0.5f * (plot.width() - pw), plot.y() + 0.5f * (plot.height() - ph), pw, ph };
}

visage::Point PondView::screenOf(double u, double v) const {
	const visage::Bounds pond = pondBounds();
	if (shore() == pnd::Shore::Round) {
		const double x = 2.0 * std::clamp(u, 0.0, 1.0) - 1.0;
		const double y = 2.0 * std::clamp(v, 0.0, 1.0) - 1.0;
		const double dx = x * std::sqrt(std::max(0.0, 1.0 - 0.5 * y * y));
		const double dy = y * std::sqrt(std::max(0.0, 1.0 - 0.5 * x * x));
		const float r = 0.5f * pond.width();
		return { pond.x() + r + static_cast<float>(dx) * r, pond.y() + r - static_cast<float>(dy) * r };
	}
	return { pond.x() + static_cast<float>(std::clamp(u, 0.0, 1.0)) * pond.width(),
		     pond.bottom() - static_cast<float>(std::clamp(v, 0.0, 1.0)) * pond.height() };
}

pnd::Point PondView::unitOf(visage::Point p) const {
	const visage::Bounds pond = pondBounds();
	if (shore() == pnd::Shore::Round) {
		const float r = std::max(1.0f, 0.5f * pond.width());
		return squareOfDisc((p.x - (pond.x() + r)) / r, ((pond.y() + r) - p.y) / r);
	}
	return { std::clamp(static_cast<double>((p.x - pond.x()) / std::max(1.0f, pond.width())), 0.0, 1.0),
		     std::clamp(static_cast<double>((pond.bottom() - p.y) / std::max(1.0f, pond.height())), 0.0, 1.0) };
}

visage::Point PondView::handleCentre(int which) const {
	return screenOf(xOf(which).value(), yOf(which).value());
}

int PondView::handleAt(visage::Point p) const {
	std::array<visage::Point, kHandles> centres {};
	for (int h = 0; h < kHandles; ++h) {
		centres[static_cast<size_t>(h)] = handleCentre(h);
	}
	const size_t at = ModHandle::nearest(centres, p, kHandleRadius);
	return at == ModHandle::npos ? -1 : static_cast<int>(at);
}

std::string PondView::labelOf(int handle, bool withValue) const {
	const char* name = handle == Stone ? "Stone" : (handle == Left ? "Left" : "Right");
	if (!withValue) {
		return name;
	}
	return std::string(name) + " " + xOf(handle).text() + " · " + yOf(handle).text();
}

void PondView::refreshWatch() {
	ModState* state = routingStateOf(*controls_[0]);
	if (state == watched_) {
		return;
	}
	watched_ = state;
	watch_ = state != nullptr ? state->watch(this) : Watch {};
}

void PondView::offeredControls(std::vector<Offered>& out) const {
	for (device::Modulatable* c : controls_) {
		out.push_back({ c, Road::Gesture });
	}
}

const char* PondView::tooltipAt(visage::Point local) const {
	const int which = handleAt(local);
	if (which == Stone) {
		return "The stone: where the sound lands. In the middle it rings deep and round, near the shore thin and busy";
	}
	if (which >= 0) {
		return "A float: where this ear listens. Drag the two apart for width";
	}
	return "The pond: the ripples are the sound's own modes. Drag the stone to change where the sound lands, and the "
	       "two floats to change what each ear hears";
}

//--------------------------------------------------------------------------------------------------//
// THE READINGS, THE WATER AND THE DRAWING.                                                           //
//--------------------------------------------------------------------------------------------------//

void PondView::rebuildBasis() {
	const visage::Bounds pond = pondBounds();
	const BasisKey key { static_cast<int>(shore()), host_.fieldAt(device_, static_cast<size_t>(pnd::Param::Length)),
		                 std::max(1, static_cast<int>(pond.width() / kCellPixels)),
		                 std::max(1, static_cast<int>(pond.height() / kCellPixels)) };
	if (key == basisKey_ && !basis_.empty()) {
		return;
	}
	basisKey_ = key;
	const size_t cells = static_cast<size_t>(key.cols) * static_cast<size_t>(key.rows);
	basis_.assign(cells * static_cast<size_t>(pnd::kModes), 0.0f);
	inside_.assign(cells, 0);
	const pnd::Shore s = shore();
	for (int row = 0; row < key.rows; ++row) {
		for (int col = 0; col < key.cols; ++col) {
			const size_t cell = static_cast<size_t>(row) * static_cast<size_t>(key.cols) + static_cast<size_t>(col);
			// THE CELL'S CENTRE ON SCREEN, then back to the pond's unit square (for a Round pond, through the disc map).
			const visage::Point at { pond.x() + (static_cast<float>(col) + 0.5f) * pond.width() / static_cast<float>(key.cols),
				                     pond.y() + (static_cast<float>(row) + 0.5f) * pond.height() / static_cast<float>(key.rows) };
			if (s == pnd::Shore::Round) {
				const float r = 0.5f * pond.width();
				if (std::hypot(at.x - (pond.x() + r), at.y - (pond.y() + r)) > r) {
					continue;
				}
			}
			inside_[cell] = 1;
			const pnd::Point uv = unitOf(at);
			for (int m = 0; m < pnd::kModes; ++m) {
				basis_[static_cast<size_t>(m) * cells + cell] = static_cast<float>(pnd::shapeOf(s, m, uv.u, uv.v));
			}
		}
	}
}

bool PondView::refresh() {
	const size_t count = host_.readingCountAt(device_);
	if (count < static_cast<size_t>(pnd::Reading::kCount)) {
		const bool had = model_.live;
		model_ = {};
		lastHitSeq_ = -1;
		return had;
	}
	const auto reading = [&](pnd::Reading r) { return host_.readingAt(device_, static_cast<size_t>(r)); };
	model_.live = true;
	bool any = false;
	// EACH MODE'S VISUAL PHASE TURNS at the lowest's rate times the root of its pitch ratio — the dispersion the ear
	// hears, slowed to something an eye can follow.
	const double p = pnd::dispersionOf(host_.fieldAt(device_, static_cast<size_t>(pnd::Param::Surface)));
	const pnd::Shore s = shore();
	const double a = aspect();
	for (int m = 0; m < pnd::kModes; ++m) {
		const size_t i = static_cast<size_t>(m);
		const float amp = host_.readingAt(device_, static_cast<size_t>(pnd::Reading::Modes) + i);
		model_.amplitude[i] = std::isfinite(amp) ? amp : 0.0f;
		any = any || model_.amplitude[i] > 0.0f;
		const double rate = kTurnsPerRefresh * std::sqrt(std::pow(pnd::kRatioOf(s, m, a), p));
		model_.phase[i] = static_cast<float>(std::fmod(static_cast<double>(model_.phase[i]) + rate, 1.0));
	}
	model_.landing = { reading(pnd::Reading::StoneU), reading(pnd::Reading::StoneV) };
	model_.leftAt = { reading(pnd::Reading::LeftU), reading(pnd::Reading::LeftV) };
	model_.rightAt = { reading(pnd::Reading::RightU), reading(pnd::Reading::RightV) };
	const int hitSeq = static_cast<int>(std::lround(reading(pnd::Reading::HitSeq)));
	const bool ringing = model_.ringAge < kRingLife;
	if (lastHitSeq_ >= 0 && hitSeq != lastHitSeq_) {
		model_.ringAge = 0;
	}
	else if (model_.ringAge < kRingLife) {
		++model_.ringAge;
	}
	lastHitSeq_ = hitSeq;
	return any || ringing || model_.ringAge < kRingLife;
}

void PondView::draw(visage::Canvas& canvas) {
	refreshWatch(); // a state installed after the card or window bound one is found here
	const visage::Bounds plot = plotBounds();
	if (plot.width() <= 0.0f || plot.height() <= 0.0f) {
		return;
	}
	canvas.setColor(kSurfaceRaised);
	canvas.roundedRectangle(plot.x(), plot.y(), plot.width(), plot.height(), 2.0f);
	const visage::Bounds pond = pondBounds();
	const bool round = shore() == pnd::Shore::Round;

	// THE WATER: the height at every cell, crests in the value colour and troughs in the line colour, scaled to the
	// display's running peak (it falls slowly, so a dying ring fades rather than staying at full contrast).
	rebuildBasis();
	const size_t cells = static_cast<size_t>(basisKey_.cols) * static_cast<size_t>(basisKey_.rows);
	std::vector<float> height(cells, 0.0f);
	for (int m = 0; m < pnd::kModes; ++m) {
		const size_t i = static_cast<size_t>(m);
		const float c = model_.amplitude[i] * std::cos(2.0f * static_cast<float>(pnd::kPi) * model_.phase[i]);
		if (c == 0.0f) {
			continue;
		}
		const float* b = basis_.data() + i * cells;
		for (size_t k = 0; k < cells; ++k) {
			height[k] += c * b[k];
		}
	}
	float peak = 0.0f;
	for (const float h : height) {
		peak = std::max(peak, std::fabs(h));
	}
	scale_ = std::max({ 1.0e-6f, peak, scale_ * 0.97f });
	const float cw = pond.width() / static_cast<float>(std::max(1, basisKey_.cols));
	const float ch = pond.height() / static_cast<float>(std::max(1, basisKey_.rows));
	for (int row = 0; row < basisKey_.rows; ++row) {
		for (int col = 0; col < basisKey_.cols; ++col) {
			const size_t cell = static_cast<size_t>(row) * static_cast<size_t>(basisKey_.cols) + static_cast<size_t>(col);
			if (inside_[cell] == 0) {
				continue;
			}
			const float t = height[cell] / scale_;
			if (std::fabs(t) < 0.04f) {
				continue;
			}
			canvas.setColor(t > 0.0f ? withAlpha(kValue, 0.65f * t) : withAlpha(kLine, -0.55f * t));
			canvas.rectangle(pond.x() + static_cast<float>(col) * cw, pond.y() + static_cast<float>(row) * ch, cw + 0.25f, ch + 0.25f);
		}
	}

	// THE SHORE.
	canvas.setColor(withAlpha(kLine, 0.8f));
	if (round) {
		canvas.ring(pond.x(), pond.y(), pond.width(), 1.0f);
	}
	else {
		canvas.roundedRectangleBorder(pond.x(), pond.y(), pond.width(), pond.height(), 2.0f, 1.0f);
	}

	// A HIT'S RING, spreading from where the stone landed; and the landing itself, when a throw moved it off the handle.
	const visage::Point landing = screenOf(model_.landing.u, model_.landing.v);
	if (model_.live && model_.ringAge < kRingLife) {
		const float life = static_cast<float>(model_.ringAge) / static_cast<float>(kRingLife);
		const float r = kHandleRadius + life * 0.3f * std::min(pond.width(), pond.height());
		canvas.setColor(withAlpha(kAccent, 0.6f * (1.0f - life)));
		canvas.ring(landing.x - r, landing.y - r, 2.0f * r, 1.0f);
	}
	const visage::Point stone = handleCentre(Stone);
	if (model_.live && std::hypot(landing.x - stone.x, landing.y - stone.y) > 1.0f) {
		canvas.setColor(withAlpha(kAccent, 0.7f));
		canvas.ring(landing.x - 3.0f, landing.y - 3.0f, 6.0f, 1.0f);
	}

	// WHERE THE FLOATS HAVE DRIFTED (Bob): a small dot, tied to its handle by a faint line.
	for (const int h : { static_cast<int>(Left), static_cast<int>(Right) }) {
		const pnd::Point at = h == Left ? model_.leftAt : model_.rightAt;
		const visage::Point home = handleCentre(h);
		const visage::Point drift = screenOf(at.u, at.v);
		if (model_.live && std::hypot(drift.x - home.x, drift.y - home.y) > 1.0f) {
			canvas.setColor(withAlpha(kValue, 0.35f));
			canvas.segment(home.x, home.y, drift.x, drift.y, 1.0f, true);
			canvas.setColor(withAlpha(kValue, 0.8f));
			canvas.circle(drift.x - 2.0f, drift.y - 2.0f, 4.0f);
		}
	}

	// THE HANDLES, last: modulation under and over each, as every plot handle draws it. The stone in the accent, the
	// floats in the value colour, each float a ring with its ear's letter so the two are told apart at a glance.
	const visage::Font letter = font(kKnobLabelSize);
	for (int h = 0; h < kHandles; ++h) {
		const visage::Point at = handleCentre(h);
		const ModHandle& mod = mods_[static_cast<size_t>(h)];
		mod.drawUnder(canvas, at.x, at.y, kHandleRadius);
		if (h == Stone) {
			canvas.setColor(kAccent);
			canvas.circle(at.x - kHandleRadius, at.y - kHandleRadius, 2.0f * kHandleRadius);
		}
		else {
			canvas.setColor(kSurfaceRaised);
			canvas.circle(at.x - kHandleRadius, at.y - kHandleRadius, 2.0f * kHandleRadius);
			canvas.setColor(kValue);
			canvas.ring(at.x - kHandleRadius, at.y - kHandleRadius, 2.0f * kHandleRadius, 1.5f);
			canvas.text(h == Left ? "L" : "R", letter, visage::Font::kCenter, at.x - kHandleRadius, at.y - kHandleRadius,
			            2.0f * kHandleRadius, 2.0f * kHandleRadius);
		}
		mod.drawOver(canvas, at.x, at.y, kHandleRadius);
	}

	// THE LABELS, while the picture is hovered or a handle is in the hand: the names, the active one with its values.
	if (hovering_ || dragging_ >= 0) {
		const visage::Font label = font(kKnobLabelSize);
		constexpr float kW = 96.0f;
		constexpr float kH = 11.0f;
		const int active = dragging_ >= 0 ? dragging_ : hovered_;
		for (int h = 0; h < kHandles; ++h) {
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
