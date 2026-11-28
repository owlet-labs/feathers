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

#pragma once

#include <visage/ui.h>

#include <algorithm>
#include <functional>

// THE RACK WINDOW'S RAILS VIEWPORT: THE FRAME THE CHAINS' COLUMNS STAND IN, AND THE SCROLL BAR UNDER THEM.
//
// A rack in Strips view stands every chain's column side by side, and a few chains make a row wider than the window (three bands next to the
// two control panes, or eight parallel chains). Nothing used to move the row, so the last column was cut at the window's edge with no way to
// reach it. The viewport clips the row to the room after the panes; the window's wheel moves it (a sideways wheel, or the vertical wheel when nothing
// under it took the event) and the bar under it shows how much there is and drags it. The scroll position is EDITOR STATE, never saved.
//
// The viewport is only a clip: the window lays its rails out inside it (`ParallelRackExpanded::layOut`) and tells it how far the
// row runs, so one place knows the arithmetic.

namespace feathers::ui {

class RailsViewport final : public visage::Frame {
public:
	RailsViewport() { setIgnoresMouseEvents(true, true); } // a clip only: a press on its empty part is the window's (the (+) slot)

	static constexpr float kNotch = 48.0f;
};

class RailsScrollBar final : public visage::Frame {
public:
	static constexpr float kHeight = 10.0f;
	static constexpr float kMinimumThumb = 24.0f;

	/// The row's total length, the visible length and the offset, in logical pixels.
	void setRange(float content, float visible, float offset) {
		content_ = content;
		visible_ = visible;
		offset_ = offset;
		redraw();
	}
	/// Called with the offset a press or drag asks for (the window clamps and lays out).
	std::function<void(float offset)> onScrollTo;

	[[nodiscard]] float maxOffset() const { return std::max(0.0f, content_ - visible_); }
	[[nodiscard]] float thumbLength() const {
		const float track = static_cast<float>(width());
		return content_ <= 0.0f ? track : std::clamp(track * visible_ / content_, std::min(kMinimumThumb, track), track);
	}
	[[nodiscard]] float thumbStart() const {
		const float room = static_cast<float>(width()) - thumbLength();
		return maxOffset() <= 0.0f ? 0.0f : room * std::clamp(offset_ / maxOffset(), 0.0f, 1.0f);
	}

	void draw(visage::Canvas& canvas) override;
	void mouseDown(const visage::MouseEvent& e) override;
	void mouseDrag(const visage::MouseEvent& e) override;

private:
	void scrollToThumbCentre(float x);
	float content_ = 0.0f;
	float visible_ = 0.0f;
	float offset_ = 0.0f;
	float grab_ = 0.0f; ///< where in the thumb the press landed
};

} // namespace feathers::ui
