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
// a new bridge at a reused address registers afresh. A sink is never copied into a lane bridge: it holds the host pointer and asks here at each line. A mutex guards the table (a sink must not call back into it).

#include <algorithm>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace feathers::rack {

using SceneLogSink = std::function<void(const std::string&)>;

namespace detail {
struct SceneLogRegistry {
	std::mutex lock; ///< several instances can live in one process, and a host may use more than one main thread
	std::vector<std::pair<const void*, SceneLogSink>> table;
	std::vector<std::pair<const void*, std::function<bool()>>> recording; ///< see `setSceneRecording`
	std::vector<std::pair<const void*, std::function<bool(uint32_t, double*, uint32_t*)>>> weights; ///< see `setSceneWeights`
};
inline SceneLogRegistry& sceneLogRegistry() {
	static SceneLogRegistry registry;
	return registry;
}
} // namespace detail

/// Register (or, with an empty sink, remove) the log for the host `host` (the pointer its gate carries as `soundHost`).
inline void setSceneLog(const void* host, SceneLogSink sink) {
	detail::SceneLogRegistry& registry = detail::sceneLogRegistry();
	const std::lock_guard<std::mutex> guard(registry.lock);
	auto& table = registry.table;
	table.erase(std::remove_if(table.begin(), table.end(), [&](const auto& e) { return e.first == host; }), table.end());
	if (host != nullptr && sink) {
		table.emplace_back(host, std::move(sink));
	}
}

/// **WHETHER THE HOST'S TRANSPORT IS RECORDING, ASKED OF THE PLUGIN THAT OWNS THE LANE** (register, or with an empty probe remove, under the same `soundHost`
/// pointer): a hand's gesture is latched to the base while it is set, so the DAW records it, and to the selected sound's offset when it is not. Looked up at
/// each use, like the log, and for the same reason (an address is not an identity). The probe reads one atomic.
inline void setSceneRecording(const void* host, std::function<bool()> probe) {
	detail::SceneLogRegistry& registry = detail::sceneLogRegistry();
	const std::lock_guard<std::mutex> guard(registry.lock);
	auto& table = registry.recording;
	table.erase(std::remove_if(table.begin(), table.end(), [&](const auto& e) { return e.first == host; }), table.end());
	if (host != nullptr && probe) {
		table.emplace_back(host, std::move(probe));
	}
}

/// Whether the host registered under `host` says it is recording; false for none.
[[nodiscard]] inline bool sceneRecording(const void* host) {
	detail::SceneLogRegistry& registry = detail::sceneLogRegistry();
	const std::lock_guard<std::mutex> guard(registry.lock);
	for (const auto& e : registry.recording) {
		if (e.first == host) {
			return e.second();
		}
	}
	return false;
}

/// **THE PUCK'S SHARE OF A SOUND AND WHICH SOUND WINS, ASKED OF THE PLUGIN THAT OWNS THE LANE** (same registration, same lookup-at-use rule): `sound`'s weight and
/// the sound with the largest weight, for the event log. Read on the main thread from the weights the audio thread published; nothing is allocated.
inline void setSceneWeights(const void* host, std::function<bool(uint32_t, double*, uint32_t*)> probe) {
	detail::SceneLogRegistry& registry = detail::sceneLogRegistry();
	const std::lock_guard<std::mutex> guard(registry.lock);
	auto& table = registry.weights;
	table.erase(std::remove_if(table.begin(), table.end(), [&](const auto& e) { return e.first == host; }), table.end());
	if (host != nullptr && probe) {
		table.emplace_back(host, std::move(probe));
	}
}

/// `sound`'s weight and the winner under the host registered as `host`; false (and nothing written) when none is registered.
[[nodiscard]] inline bool sceneWeightsOf(const void* host, uint32_t sound, double* weight, uint32_t* winner) {
	detail::SceneLogRegistry& registry = detail::sceneLogRegistry();
	const std::lock_guard<std::mutex> guard(registry.lock);
	for (const auto& e : registry.weights) {
		if (e.first == host) {
			return e.second(sound, weight, winner);
		}
	}
	return false;
}

/// Say `line` to the log registered for `host`; nothing when there is none.
inline void sayScene(const void* host, const std::string& line) {
	// LOOKED UP WHEN THE LINE IS WRITTEN and called under the lock, so an instance that unregisters cannot be called after it has: its removal waits for
	// a line in flight, and nothing keeps a copy of its sink.
	detail::SceneLogRegistry& registry = detail::sceneLogRegistry();
	const std::lock_guard<std::mutex> guard(registry.lock);
	for (const auto& e : registry.table) {
		if (e.first == host) {
			e.second(line);
			return;
		}
	}
}

} // namespace feathers::rack
