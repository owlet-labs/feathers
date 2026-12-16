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

#include <string>
#include <vector>

namespace feathers::hosting {

/// ONE PLUGIN A FILE OFFERS, as its factory describes it.
struct PluginInfo {
	std::string id;
	std::string name;
	std::string vendor;
	std::string version;
	std::vector<std::string> features;
	std::string path; ///< the file it came from
	/// THE FORMAT OF THE FILE IT CAME FROM ("clap", "vst3"), as a saved body names it. Worked out from the file's extension each time an entry is made or read back (never stored in the cache),
	/// so a cache written before a second format was hostable is still read, and its entries are CLAP.
	std::string format = "clap";
	/// WHETHER THE DEVICE CAN HOST IT: an audio effect, or an instrument (which is only OFFERED where the site has a note road: `offered(true)`). A note effect, or anything else,
	/// is listed but unsupported. Worked out from `features` each time an entry is made or read back, never trusted from the cache, so a cache written before instruments were
	/// hostable offers them without a rescan.
	bool supported = false;
	std::string note; ///< why not, when not
	/// AN INSTRUMENT THAT IS NOT ALSO AN AUDIO EFFECT: it needs notes, and makes its sound from them.
	[[nodiscard]] bool needsNotes() const;
};

} // namespace feathers::hosting
