/*
 * Copyright © 2026 Owlet Records
 *
 * This file is part of Feathers.
 *
 * Feathers is free software: you can redistribute it and/or modify it under the terms of the GNU
 * General Public License as published by the Free Software Foundation, either version 3 of the
 * License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even
 * the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with Feathers. If not, see
 * <https://www.gnu.org/licenses/>.
 */

#pragma once

#include "plugin/ui/theme.h"

#include <visage/ui.h>

namespace feathers::ui {

/// A window's group heading: the name over a rule, `kSectionHeadingHeight` tall.
inline constexpr float kSectionHeadingHeight = 18.0f;

inline void drawSectionHeading(visage::Canvas& canvas, const char* title, float x, float y, float width) {
	canvas.setColor(kMuted);
	canvas.text(title, font(kKnobLabelSize), visage::Font::kLeft, x, y, width, kSectionHeadingHeight - 4.0f);
	canvas.setColor(withAlpha(kLine, 0.8f));
	canvas.segment(x, y + kSectionHeadingHeight - 2.0f, x + width, y + kSectionHeadingHeight - 2.0f, 1.0f, true);
}

} // namespace feathers::ui
