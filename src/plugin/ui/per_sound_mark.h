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

// SCENES, THE PER-SOUND MARK ON A FACE: a small dot in a face's top-left corner while an edit of its control goes to a sound's own value. One rule for
// every face that drives a control (the Knob draws its own at the ring's radius): the mark follows `DeviceControl::editsSound`, which the host answers,
// so a control the scenes' writer refuses (out of reach, bound to a DAW slot, the Plugin device, shared by flag or by default) is never marked.

#include "plugin/ui/device_control.h"
#include "plugin/ui/theme.h"

#include "visage_graphics/canvas.h"

namespace feathers::ui {

/// WHETHER AN EDIT OF `control` GOES TO A SOUND NOW (false for any control that is not a device's).
[[nodiscard]] inline bool controlEditsSound(const device::Modulatable& control) {
	const auto* device = dynamic_cast<const DeviceControl*>(&control);
	return device != nullptr && device->editsSound();
}

/// THE DOT, in the face's own coordinates: the top-left corner, in the modulation colour, a footnote and not a thing to look at.
inline void drawPerSoundDot(visage::Canvas& canvas) {
	canvas.setColor(kModulation);
	canvas.circle(2.0f, 2.0f, 4.0f);
}

} // namespace feathers::ui
