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

#include <visage_graphics/canvas.h>

#include <algorithm>

// THE SCROLL OF A LIST WITH A FIXED FOOTPRINT: how far it is down, how far it can go, and the slim bar that says so. Shared by the lists that scroll rows
// (the rack's list view, the knob list). The position is EDITOR STATE, never saved: a view of a view.

namespace feathers::ui {

struct ScrollColumn {
	static constexpr float kBarWidth = 4.0f;
	static constexpr float kMinimumThumb = 12.0f;

	float offset = 0.0f;

	[[nodiscard]] static float maxOffset(float content, float view) { return std::max(0.0f, content - view); }
	/// Move to `to`, held to what the content allows; true when it moved.
	bool set(float to, float content, float view) {
		const float next = std::clamp(to, 0.0f, maxOffset(content, view));
		if (next == offset) {
			return false;
		}
		offset = next;
		return true;
	}
	void clamp(float content, float view) { offset = std::clamp(offset, 0.0f, maxOffset(content, view)); }

	[[nodiscard]] static float thumbLength(float content, float view) { return content <= 0.0f ? view : std::min(view, std::max(kMinimumThumb, view * view / content)); }
	[[nodiscard]] float thumbTop(float content, float view) const {
		const float room = maxOffset(content, view);
		return room <= 0.0f ? 0.0f : (view - thumbLength(content, view)) * (offset / room);
	}
	/// The offset that puts the thumb's top at `top` (a drag of the bar).
	[[nodiscard]] static float offsetForThumbTop(float top, float content, float view) {
		const float track = view - thumbLength(content, view);
		return track <= 0.0f ? 0.0f : top / track * maxOffset(content, view);
	}
	/// The bar, in the strip `kBarWidth` wide whose left edge is `x`: only while there is something to scroll to.
	void drawBar(visage::Canvas& canvas, float x, float content, float view, uint32_t colour) const {
		if (maxOffset(content, view) <= 0.0f) {
			return;
		}
		canvas.setColor(colour);
		canvas.fill(x + 1.0f, thumbTop(content, view), kBarWidth - 2.0f, thumbLength(content, view));
	}
};

} // namespace feathers::ui
