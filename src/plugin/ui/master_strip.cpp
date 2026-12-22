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

#include "plugin/ui/master_strip.h"

#include "plugin/ui/theme.h"

namespace feathers::ui {

void MasterStrip::draw(visage::Canvas& canvas) {
	canvas.setColor(withAlpha(kLine, 0.8f));
	canvas.segment(0.0f, 0.5f, width(), 0.5f, 1.0f, true);
	canvas.setColor(kMuted);
	canvas.text("OUTPUT", font(kKnobLabelSize), visage::Font::kLeft, kPad, 0.0f, 80.0f, height());
}

} // namespace feathers::ui
