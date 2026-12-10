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
 */

#include "plugin/ui/fm_wave_picture.h"

#include "dsp/fm_edge_warps.h"
#include "plugin/ui/theme.h"

#include <algorithm>
#include <cmath>

namespace feathers::ui {

namespace {
/// THE SCOPE'S GROUND (the wave display's own), so the pictures read as the same family.
constexpr uint32_t kScopeGround = 0xff030509;
constexpr float kCornerRadius = 6.0f;
} // namespace

// ---- THE WAVE PICTURE ------------------------------------------------------------------------------------------------

namespace {
constexpr float kHandleRadius = 5.0f;
constexpr float kHandleMargin = 8.0f;
constexpr const char* kHandleNames[4] = { "S", "T", "W", "Q" };
} // namespace

FmWavePicture::FmWavePicture(std::array<device::Modulatable*, 4> shapes, Notifier* notifier) : shapes_(shapes), notifier_(notifier) {
	warmShapeTables();
	drawn_ = mix();
	for (size_t i = 0; i < mods_.size(); ++i) {
		if (shapes_[i] != nullptr) {
			mods_[i] = ModHandle({ ModHandleAxis { shapes_[i], false, [this](double v) { return yOf(v); } } });
		}
	}
	onMouseDown() = [this](const visage::MouseEvent& e) { down(e); };
	onMouseDrag() = [this](const visage::MouseEvent& e) {
		if (routing_ < 0) {
			drag(e.position);
			return;
		}
		mods_[static_cast<size_t>(routing_)].dragRoute(e);
		sayAmount(*shapes_[static_cast<size_t>(routing_)]);
		redraw();
	};
	onMouseUp() = [this](const visage::MouseEvent&) {
		if (routing_ < 0) {
			release();
			return;
		}
		(void)mods_[static_cast<size_t>(routing_)].endRoute();
		routing_ = -1;
		redraw();
	};
	// LAST, after every `=` handler (it chains the ones already set): the hover reaches the card's tooltip layer.
	installTooltipHover(*this, *this);
}

int FmWavePicture::handleAt(float x, float width) noexcept {
	return width <= 0.0f ? 0 : std::clamp(static_cast<int>(x / (width * 0.25f)), 0, 3);
}

double FmWavePicture::valueAt(float y, float height) noexcept {
	const float span = std::max(height - 2.0f * kHandleMargin, 1.0f);
	return std::clamp(1.0 - static_cast<double>((y - kHandleMargin) / span), 0.0, 1.0);
}

float FmWavePicture::yOf(double value) const {
	const float span = std::max(height() - 2.0f * kHandleMargin, 1.0f);
	return kHandleMargin + span * static_cast<float>(1.0 - std::clamp(value, 0.0, 1.0));
}

visage::Point FmWavePicture::handlePosition(int handle) const {
	const double v = shapes_[static_cast<size_t>(handle)] != nullptr ? shapes_[static_cast<size_t>(handle)]->value() : 0.0;
	return { width() * (0.25f * static_cast<float>(handle) + 0.125f), yOf(v) };
}

void FmWavePicture::sayAmount(const device::Modulatable& shape) const {
	if (notifier_ != nullptr) {
		const long percent = std::lround(shape.display().amount * 100.0f);
		notifier_->say(std::string(shape.desc().name) + " amount " + (percent >= 0 ? "+" : "") + std::to_string(percent) + '%');
	}
}

void FmWavePicture::down(const visage::MouseEvent& e) {
	const int handle = handleAt(e.position.x, width());
	ModHandle& mod = mods_[static_cast<size_t>(handle)];
	// A SECONDARY PRESS ASKS ABOUT THE HANDLE'S SOURCES AND SETS NOTHING.
	if (e.shouldTriggerPopup()) {
		(void)mod.showMenu(*this);
		return;
	}
	const visage::Point p = handlePosition(handle);
	const size_t axis = mod.routeAxisFor(e.isAltDown(), e.position, p.x, p.y);
	if (axis == ModHandle::npos) {
		grab(e.position);
		return;
	}
	routing_ = handle;
	mod.beginRoute(axis, e);
	sayAmount(*shapes_[static_cast<size_t>(handle)]);
	redraw();
}

void FmWavePicture::grab(visage::Point at) {
	held_ = handleAt(at.x, width());
	if (shapes_[static_cast<size_t>(held_)] != nullptr) {
		shapes_[static_cast<size_t>(held_)]->beginGesture();
	}
	drag(at);
}

void FmWavePicture::drag(visage::Point at) {
	if (held_ < 0 || shapes_[static_cast<size_t>(held_)] == nullptr) {
		return;
	}
	device::Modulatable& shape = *shapes_[static_cast<size_t>(held_)];
	shape.setValue(valueAt(at.y, height()));
	// THE VALUE POPUP, as a knob's drag posts it: the control's name and its own reading.
	if (notifier_ != nullptr) {
		notifier_->say(std::string(shape.desc().name) + ' ' + shape.text());
	}
	(void)refresh();
	redraw();
}

void FmWavePicture::release() {
	if (held_ >= 0 && shapes_[static_cast<size_t>(held_)] != nullptr) {
		shapes_[static_cast<size_t>(held_)]->endGesture();
	}
	held_ = -1;
	redraw();
}

ShapesMix FmWavePicture::mix() const {
	const auto at = [&](size_t i) { return shapes_[i] != nullptr ? static_cast<float>(shapes_[i]->value()) : 0.0f; };
	return { at(0), at(1), at(2), at(3) };
}

std::array<float, 24> FmWavePicture::modSignature() const {
	std::array<float, 24> out {};
	for (size_t i = 0; i < mods_.size(); ++i) {
		const ModHandlePlan plan = mods_[i].plan();
		if (plan.axes.empty()) {
			continue;
		}
		const ModAxisPlan& a = plan.axes.front();
		out[i * 6 + 0] = a.halo ? a.glow : 0.0f;
		out[i * 6 + 1] = a.hasStroke ? a.strokeLo : -1.0f;
		out[i * 6 + 2] = a.hasStroke ? a.strokeHi : -1.0f;
		out[i * 6 + 3] = a.hasDot ? a.dot : -1.0f;
		out[i * 6 + 4] = a.hasDotR ? a.dotR : -1.0f;
		out[i * 6 + 5] = a.stereo ? 1.0f : 0.0f;
	}
	return out;
}

bool FmWavePicture::refresh() {
	const ShapesMix now = mix();
	const std::array<float, 24> mods = modSignature();
	if (now.sine == drawn_.sine && now.triangle == drawn_.triangle && now.saw == drawn_.saw && now.square == drawn_.square && mods == drawnMods_ && warps_ == drawnWarps_ && stackParts_ == drawnStackParts_ && stackCents_ == drawnStackCents_) {
		return false;
	}
	drawnStackParts_ = stackParts_;
	drawnStackCents_ = stackCents_;
	drawnMods_ = mods;
	drawn_ = now;
	drawnWarps_ = warps_;
	redraw();
	return true;
}

std::vector<float> FmWavePicture::samplesAt(int count, double offset) const {
	const ShapesWeights weights = normaliseShapes(mix());
	// THE RICHEST LADDER THE PICTURE CAN SHOW: its points are the only resolution, so the mip is the rule's for a fundamental of one over the points per cycle.
	const int mip = shapesMipFor(1.0, static_cast<double>(count) * 0.25);
	std::vector<float> out(static_cast<size_t>(count));
	for (int i = 0; i < count; ++i) {
		double at = 2.0 * static_cast<double>(i) / static_cast<double>(count) + offset;
		const fmwarp::Warped warped = fmedge::applyAll(warps_, at - std::floor(at));
		at = warped.phase;
		const float gain = warped.gain;
		out[static_cast<size_t>(i)] = gain * evalShapes(weights, mip, at);
	}
	return out;
}

void FmWavePicture::draw(visage::Canvas& canvas) {
	const float w = width();
	const float h = height();
	canvas.setColor(kScopeGround);
	canvas.roundedRectangle(0.0f, 0.0f, w, h, kCornerRadius);
	canvas.setColor(kLine);
	canvas.roundedRectangleBorder(0.0f, 0.0f, w, h, kCornerRadius, 1.0f);
	canvas.setColor(withAlpha(kMuted, 0.15f));
	canvas.fill(0.0f, h * 0.5f, w, 1.0f);
	const int points = std::max(2, static_cast<int>(w));
	const std::vector<float> y = samplesForTest(points);
	const float amplitude = h * 0.5f - 4.0f;
	// THE STACK'S PARTS, behind the cycle: faint copies either side of it.
	canvas.setColor(withAlpha(kAccent, 0.22f));
	for (const double offset : StackDepiction::offsets(stackParts_, stackCents_)) {
		const std::vector<float> c = samplesAt(points, offset);
		for (int i = 1; i < points; ++i) {
			canvas.segment(static_cast<float>(i - 1), h * 0.5f - amplitude * c[static_cast<size_t>(i - 1)], static_cast<float>(i), h * 0.5f - amplitude * c[static_cast<size_t>(i)], 1.0f, true);
		}
	}
	canvas.setColor(kAccent);
	for (int i = 1; i < points; ++i) {
		canvas.segment(static_cast<float>(i - 1), h * 0.5f - amplitude * y[static_cast<size_t>(i - 1)], static_cast<float>(i),
		               h * 0.5f - amplitude * y[static_cast<size_t>(i)], 1.5f, true);
	}
	// THE HANDLES: a stem from the floor of each quarter to its handle, a dot, and the shape's initial; the quarters' edges are hairlines.
	const visage::Font& face = font(kKnobLabelSize);
	for (int i = 0; i < 4; ++i) {
		const visage::Point p = handlePosition(i);
		if (i > 0) {
			canvas.setColor(withAlpha(kMuted, 0.18f));
			canvas.fill(w * 0.25f * static_cast<float>(i), 4.0f, 1.0f, h - 8.0f);
		}
		const bool held = held_ == i || routing_ == i;
		canvas.setColor(withAlpha(kAccent, held ? 0.9f : 0.45f));
		canvas.fill(p.x - 0.5f, p.y, 1.0f, h - 4.0f - p.y);
		mods_[static_cast<size_t>(i)].drawUnder(canvas, p.x, p.y, kHandleRadius); // the halo and the amount, under the handle
		canvas.setColor(withAlpha(kAccent, held ? 0.9f : 0.45f));
		canvas.circle(p.x - kHandleRadius, p.y - kHandleRadius, 2.0f * kHandleRadius);
		mods_[static_cast<size_t>(i)].drawOver(canvas, p.x, p.y, kHandleRadius); // and the modulated level's dot over it
		canvas.setColor(withAlpha(kMuted, 0.9f));
		drawTracked(canvas, kHandleNames[i], face, kKnobLabelTracking, w * (0.25f * static_cast<float>(i)) + 4.0f, 2.0f, 12.0f);
	}
}

} // namespace feathers::ui