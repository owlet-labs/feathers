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
#include "plugin/editor_prefs.h"

#include <filesystem>
#include <string>
#include <vector>

// **THE USER'S PLUGIN FOLDERS, IN THE EDITOR'S PREFERENCES** — one `plugin.folders` entry, the folders one per line (the preference store escapes the line breaks), UTF-8. They
// are per-user, never part of a patch or a preset, and survive a restart; the hosting layer scans them exactly like the standard folders (`PluginDirectory::setUserFolders`).

namespace feathers::ui {

inline constexpr const char* kPluginFoldersKey = "plugin.folders";

[[nodiscard]] inline std::vector<std::filesystem::path> pluginFoldersIn(const EditorPrefs& prefs) {
	std::vector<std::filesystem::path> out;
	const std::string text = prefs.text(kPluginFoldersKey);
	size_t at = 0;
	while (at <= text.size()) {
		size_t end = text.find('\n', at);
		if (end == std::string::npos) {
			end = text.size();
		}
		if (end > at) {
			const std::string line = text.substr(at, end - at);
			out.emplace_back(std::u8string(reinterpret_cast<const char8_t*>(line.data()), line.size()));
		}
		at = end + 1;
	}
	return out;
}

inline void storePluginFolders(EditorPrefs& prefs, const std::vector<std::filesystem::path>& folders) {
	std::string text;
	for (const std::filesystem::path& f : folders) {
		const std::u8string utf8 = f.u8string();
		text += std::string(reinterpret_cast<const char*>(utf8.data()), utf8.size());
		text += '\n';
	}
	prefs.setText(kPluginFoldersKey, text);
}

/// HAND THE STORED FOLDERS TO THE PROCESS'S DIRECTORY, before its first scan.
inline void applyPluginFolders(const EditorPrefs& prefs) { hosting::pluginDirectory().setUserFolders(pluginFoldersIn(prefs)); }

} // namespace feathers::ui
