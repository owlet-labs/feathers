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

#pragma once

#include "plugin/ui/controls.h"

#include <visage/ui.h>

#include <algorithm>
#include <string>

namespace feathers::ui {

/// THE KEY-TRACK GHOST: where the played note puts a thing whose handle stays at the set value
/// (docs/design/device-ui.md). A faint dashed line in the note's colour from `top` to `bottom`, with no handle and no
/// hit test; `text`, when given, is written faintly beside it at `textY`, on its left when the right would leave `right`.
inline void drawKeyGhost(visage::Canvas& canvas, float x, float top, float bottom, const std::string& text = {},
                         float textY = 0.0f, float right = 0.0f) {
	constexpr float kDash = 4.0f;
	constexpr float kGap = 3.0f;
	constexpr float kTextWidth = 56.0f;
	canvas.setColor(withAlpha(kValue, 0.45f));
	for (float y = top; y < bottom; y += kDash + kGap) {
		canvas.fill(x - 0.5f, y, 1.0f, std::min(kDash, bottom - y));
	}
	if (text.empty()) {
		return;
	}
	const bool left = x + 3.0f + kTextWidth > right;
	canvas.setColor(withAlpha(kValue, 0.7f));
	canvas.text(text, font(kKnobReadoutSize), left ? visage::Font::kRight : visage::Font::kLeft,
	            left ? x - 3.0f - kTextWidth : x + 3.0f, textY, kTextWidth, 11.0f);
}

} // namespace feathers::ui
