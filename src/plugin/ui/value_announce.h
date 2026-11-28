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

#include "device/modulatable.h"

#include <string_view>
#include <visage/ui.h>

namespace feathers::ui {

/// **SAY WHAT A CONTROL NOW READS, TO THE NOTIFIER OF THE EDITOR `frame` IS IN** — the lower-left line. The shared post point for a widget
/// that was not handed a sink: the editor's `SurfaceLayers` holds its notifier and this finds it through the frame tree, so a card, a
/// window, a nested chain or a list row needs no wiring of its own. A frame in no editor says nothing. Message thread.
void announceFrom(const visage::Frame& frame, std::string_view line);

/// **THE SAME FOR A CONTROL A PLOT OR HANDLE JUST WROTE**: "<its name> <its text>", the line a knob says. For a picture that writes a control as a
/// side road (`ControlFace::Road::Gesture`), called where its gesture ends.
void announceControl(const visage::Frame& frame, const device::Modulatable& control);

} // namespace feathers::ui
