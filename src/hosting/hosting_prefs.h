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

// THE EDITORS' ONE LINE ABOUT PLUGIN HOSTING, written once for both: the preference (`hostPlugins`, default ON) is handed to the hosting layer, and — unless a test or a
// user's environment says not to (`FEATHERS_NO_PLUGIN_SCAN`) — a scan is started on a thread of its own, once per process, so the add menus have something to offer.
// No plugin file is opened on the caller's thread.

namespace feathers::hosting {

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

} // namespace feathers::hosting
