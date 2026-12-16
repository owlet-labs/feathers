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

#include <cstddef>
#include <string>
#include <vector>

// **WHAT THE SCAN HELPER SAYS ON STDOUT, AND HOW THE HOST BELIEVES IT** — the one format both sides use. A helper opens ONE plugin file, reads its factory's descriptors and prints them; the host
// reads that text from a process it cannot trust (a plugin ran inside it), so it is strict and bounded, and anything outside it is a bad file:
//
//   FEATHERS-SCAN 1\n
//   P <len>:<id> <len>:<name> <len>:<vendor> <len>:<version> <len>:<features>\n     (once per plugin; features are one string, comma separated)
//   END <count>\n                                                                         (the number of P lines)
//
// or, when the file could not be read as a plugin file:  FEATHERS-SCAN 1\n  ERR <len>:<reason>\n
//
// EVERY STRING CARRIES ITS LENGTH and is exactly that long, at most `kMaxString` bytes (`kMaxFeatures` for the features string), with no control characters; a count is at most `kMaxPlugins`; the whole
// output is at most `kMaxOutput` bytes. Text, not a binary struct, so a reader of it can be written in a page and a flaw cannot be a length it trusted.

namespace feathers::hosting::scanproto {

inline constexpr size_t kMaxString = 256;
inline constexpr size_t kMaxFeatures = 1024;
inline constexpr size_t kMaxPlugins = 256;
inline constexpr size_t kMaxOutput = 256 * 1024;
inline constexpr int kExitOk = 0;
/// THE FILE IS NOT A PLUGIN FILE (it would not load, has no clap_entry, no factory): benign, never blocklisted. Any other exit is a bad file.
inline constexpr int kExitNotAPlugin = 3;

/// THE TEXT A HELPER PRINTS for these plugins. Strings are cleaned (control characters become spaces) and truncated to their limits, so a plugin with an odd name still lists.
[[nodiscard]] std::string encodeOk(const std::vector<PluginInfo>& plugins);
[[nodiscard]] std::string encodeNotAPlugin(const std::string& reason);

struct Parsed {
	bool ok = false;           ///< well formed
	bool notAPlugin = false;   ///< the helper said ERR (well formed)
	std::string message;       ///< ERR's reason, or why the text was rejected
	std::vector<PluginInfo> plugins;
};
/// PARSE WHAT A HELPER PRINTED. Never throws, never reads past `text`; any deviation is `ok == false` with the reason.
[[nodiscard]] Parsed parse(const std::string& text);

} // namespace feathers::hosting::scanproto
