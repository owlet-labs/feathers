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

#include "hosting/plugin_directory.h"

#include <cstdlib>

// THE EDITORS' ONE LINE ABOUT PLUGIN HOSTING, written once for both: the preference (`hostPlugins`, default `hostingDefault()`: on in a diagnostic build, off otherwise) is handed to the hosting layer, and — unless a test or a
// user's environment says not to (`FEATHERS_NO_PLUGIN_SCAN`) — a scan is started on a thread of its own, once per process, so the add menus have something to offer.
// No plugin file is opened on the caller's thread.

namespace feathers::hosting {

/// THE PREFERENCE'S KEY in the editor's preferences (`editor.conf`). Its default is `hostingDefault()`.
inline constexpr const char* kHostPluginsKey = "hostPlugins";

/// THE INITIAL STATE, at editor start (before any scan): ON starts the first scan, once per process; OFF scans nothing and opens no plugin file.
inline void applyHostingPreference(bool enabled) {
	setHostingEnabled(enabled);
	static const bool started = [enabled] {
		if (enabled && std::getenv("FEATHERS_NO_PLUGIN_SCAN") == nullptr) {
			pluginDirectory().scanInBackground();
		}
		return true;
	}();
	(void)started;
}

/// THE SETTINGS SWITCH: ON starts a scan now (the first, or a fresh one); OFF stops offering at once. A plugin already loaded in a device keeps running until that device is
/// removed or the patch is reloaded (hosting is not undone under a running chain).
inline void switchHosting(bool on) {
	setHostingEnabled(on);
	if (on && std::getenv("FEATHERS_NO_PLUGIN_SCAN") == nullptr) {
		pluginDirectory().scanInBackground();
	}
}

} // namespace feathers::hosting
