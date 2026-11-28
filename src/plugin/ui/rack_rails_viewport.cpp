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

#include "plugin/ui/rack_rails_viewport.h"

#include "plugin/ui/theme.h"

namespace feathers::ui {

void RailsScrollBar::draw(visage::Canvas& canvas) {
	const float h = static_cast<float>(height());
	const float w = static_cast<float>(width());
	canvas.setColor(withAlpha(kLine, 0.35f));
	canvas.roundedRectangle(0.0f, h * 0.5f - 2.0f, w, 4.0f, 2.0f);
	canvas.setColor(withAlpha(kMuted, 0.8f));
	canvas.roundedRectangle(thumbStart(), h * 0.5f - 3.0f, thumbLength(), 6.0f, 3.0f);
}

void RailsScrollBar::scrollToThumbCentre(float x) {
	const float room = static_cast<float>(width()) - thumbLength();
	if (room <= 0.0f || !onScrollTo) {
		return;
	}
	const float start = std::clamp(x - grab_, 0.0f, room);
	onScrollTo(maxOffset() * start / room);
}

void RailsScrollBar::mouseDown(const visage::MouseEvent& e) {
	const float start = thumbStart();
	const bool onThumb = e.position.x >= start && e.position.x <= start + thumbLength();
	grab_ = onThumb ? e.position.x - start : thumbLength() * 0.5f; // a press on the track centres the thumb there
	scrollToThumbCentre(e.position.x);
}

void RailsScrollBar::mouseDrag(const visage::MouseEvent& e) { scrollToThumbCentre(e.position.x); }

} // namespace feathers::ui
