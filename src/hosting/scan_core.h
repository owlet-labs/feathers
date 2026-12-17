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

#include "hosting/plugin_info.h"

#include <string>
#include <vector>

namespace feathers::hosting {

/// **READ ONE PLUGIN FILE'S FACTORY**: open it, `clap_entry.init`, the descriptors, `deinit`; a plugin is never created. The one reading, used by the helper process (the shipped road) and by the in-process
/// scanner (the explicit developer fallback). It runs plugin code: that is why the shipped road runs it in a process of its own. `notAPlugin` is set when the file is not a CLAP file at all.
[[nodiscard]] bool readDescriptors(const std::string& path, std::vector<PluginInfo>* out, std::string* error, bool* notAPlugin);

} // namespace feathers::hosting
