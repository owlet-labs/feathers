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

// SCENES, THE LOG ROAD: where a finished gesture's event-log line goes from a control that lives inside the FM Rack. The rack's lane bridges are made inside the
// hosted device, which knows the plugin only through the gate it was handed, and the gate carries the plugin's bridge as the opaque `soundHost` (the thing that
// answers which sound an edit goes to). The plugin's bridge registers its log under that same pointer here, and a lane bridge looks the line's destination up by
// the `soundHost` its gate gave it. Registered at the bridge's construction side and removed at its destruction, so a lookup of a gone bridge finds nothing and
// a new bridge at a reused address registers afresh. Message thread only (as the event log is).

#include <algorithm>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace feathers::rack {

using SceneLogSink = std::function<void(const std::string&)>;

namespace detail {
inline std::vector<std::pair<const void*, SceneLogSink>>& sceneLogTable() {
	static std::vector<std::pair<const void*, SceneLogSink>> table;
	return table;
}
} // namespace detail

/// Register (or, with an empty sink, remove) the log for the host `host` (the pointer its gate carries as `soundHost`).
inline void setSceneLog(const void* host, SceneLogSink sink) {
	auto& table = detail::sceneLogTable();
	table.erase(std::remove_if(table.begin(), table.end(), [&](const auto& e) { return e.first == host; }), table.end());
	if (host != nullptr && sink) {
		table.emplace_back(host, std::move(sink));
	}
}

/// Say `line` to the log registered for `host`; nothing when there is none.
inline void sayScene(const void* host, const std::string& line) {
	for (const auto& e : detail::sceneLogTable()) {
		if (e.first == host) {
			e.second(line);
			return;
		}
	}
}

} // namespace feathers::rack
