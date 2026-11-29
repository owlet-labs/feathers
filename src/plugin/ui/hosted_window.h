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

#include "hosting/plugin_frame.h"

#include "plugin/ui/expanded_overlay.h"

// **THE WINDOW A HOSTED PLUGIN'S EDITOR SITS IN, AS OUR OWN DETACHED KIND** (`window_kind.h`): the head every expanded panel of ours wears (`ExpandedPanel`:
// the device's name, its enable square, its "..." menu and the ✕, dragged by the head), and under it the plugin's own window in a native child. The margin
// round the child is where the assign glow is drawn. Its head asks the device through the host it was made with, so it lives no longer than that editor.

namespace feathers::ui {

/// What the head asks: the host and the device it stands for, and the opener of that device's slot menu (empty: no "..." mark).
struct PluginWindowHead {
	backplane::DeviceHost* host = nullptr;
	const device::Descriptor* descriptor = nullptr;
	DeviceInstanceId device = kNoInstance;
	std::string name;
	std::function<void(const SlotMenuOrigin&)> openMenu;
};

/// The maker `fx::plugin::openEditor` is given, or an empty one where this platform has no such window (the device then keeps its plain frame).
[[nodiscard]] hosting::PluginFrameMaker pluginWindowMaker(PluginWindowHead head);

/// Windows already closed but not yet freed (one may have been closed from inside its own event dispatch): freed here, outside any dispatch.
void releaseRetiredPluginWindows();

/// TEST ONLY — what a frame made by `pluginWindowMaker` shows: its head, and the window's own width as the head covers it, both in native pixels.
struct PluginWindowFacts {
	ExpandedPanel* panel = nullptr;
	int headWidth = 0;
	int windowWidth = 0;
};
[[nodiscard]] PluginWindowFacts pluginWindowFacts(const hosting::PluginFrame* frame);

} // namespace feathers::ui
