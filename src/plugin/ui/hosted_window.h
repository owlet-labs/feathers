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

#include <functional>
#include <memory>
#include <vector>

// **THE WINDOW A HOSTED PLUGIN'S EDITOR SITS IN, AS OUR OWN DETACHED KIND** (`window_kind.h`): the head every expanded panel of ours wears (`ExpandedPanel`:
// the device's name, its enable square, its "..." menu and the ✕, dragged by the head), and under it the plugin's own window in a native child. The margin
// round the child is where the assign glow is drawn. Its head asks the device through the host it was made with, so it lives no longer than that editor.

namespace visage {
class ApplicationWindow;
}

namespace feathers::ui {

/// The head's "..." as whoever is alive answers it. HELD BY THE CARD that opens it and gone with that card, so a window that outlives the column its card
/// sat in (a rack's panel closed over an open plugin) has no menu rather than one that calls into freed things.
using PluginWindowMenu = std::function<void(const SlotMenuOrigin&)>;

/// What the head asks: the host and the device it stands for, and the opener of that device's slot menu (empty or gone: no "..." mark).
struct PluginWindowHead {
	backplane::DeviceHost* host = nullptr;
	const device::Descriptor* descriptor = nullptr;
	DeviceInstanceId device = kNoInstance;
	std::string name;
	std::weak_ptr<PluginWindowMenu> openMenu;
	/// The device's instance colour, which the window's outline and title bar wear as its card does (0: none).
	uint32_t tint = 0;
	/// The chain the device is in: with its id, which device a docked panel is about.
	DeviceNest nest {};
};

/// The maker `fx::plugin::openEditor` is given, or an empty one where this platform has no such window (the device then keeps its plain frame).
[[nodiscard]] hosting::PluginFrameMaker pluginWindowMaker(PluginWindowHead head);

/// **THE EDITOR WAS HIDDEN OR DESTROYED, AND LATER SHOWN OR MADE AGAIN** (it is the same editor object throughout): the windows opened above its window
/// `owner` are put away with their plugins' editors still open, and brought back where they stood. MESSAGE THREAD.
void hidePluginWindows(uint64_t owner);
/// A CARD SHOWING `device` OF `host` OFFERS ITS MENU: the device's window takes it when the one it had is gone. MESSAGE THREAD, every beat.
void offerPluginWindowMenu(const backplane::DeviceHost* host, DeviceInstanceId device, const std::shared_ptr<PluginWindowMenu>& menu);
void showPluginWindows(uint64_t owner);
/// The native windows opened above the editor's window.
[[nodiscard]] std::vector<uint64_t> pluginWindowIds(const visage::ApplicationWindow* editor);
/// The same by the editor's window itself (null, or not yet made: nothing).
void hidePluginWindows(const visage::ApplicationWindow* editor);
void showPluginWindows(const visage::ApplicationWindow* editor);

/// **THE EDITOR'S BEAT FOR THE WINDOWS ABOVE IT** (`plugin_dock.h`): where the platform can move a plugin's view, their heads offer to be docked, and one that
/// asked is taken into `overlay` as a panel, sending out whichever was docked there (one at a time). MESSAGE THREAD, outside any window's dispatch.
void dockPluginWindows(const visage::ApplicationWindow* editor, ExpandedOverlay& overlay);
/// The same by the editor's native window.
void dockPluginWindows(uint64_t editor, ExpandedOverlay& overlay);

/// A window closed from inside its own event dispatch (its menu removed the device) is kept until this frees it, outside any dispatch.
void releaseRetiredPluginWindows();

/// TEST ONLY — what a frame made by `pluginWindowMaker` shows: its head, and the window's own width as the head covers it, both in native pixels.
struct PluginWindowFacts {
	ExpandedPanel* panel = nullptr;
	int headWidth = 0;
	int windowWidth = 0;
	/// The docked panel's id in the layer that holds it (0: not docked), and the native window the plugin's view stands in now when that is an editor's.
	uint64_t dockedPanel = 0;
	uint64_t standsIn = 0;
	/// A popped-out window folded to its head, and the native window's height (native pixels).
	bool folded = false;
	int windowHeight = 0;
};
[[nodiscard]] PluginWindowFacts pluginWindowFacts(const hosting::PluginFrame* frame);

} // namespace feathers::ui
