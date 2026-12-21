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

// SCENES, THE TABLE (engine stage). A scene stores, for a control, an OFFSET FROM ITS BASE in the control's route span
// (`device::routeSpanOf`), one per scene. The engine adds `sum_k weight_k * offset_k * span` as one more offset term, beside the
// host's modulation, so the blend is `clamp(base + that)` and a control with no entry, or with offset 0 in every scene, resolves to its
// base to the bit. A stored offset is never rewritten when the base moves: the base is a live trim under every scene.
//
// TWO HALVES. `SceneTable` is the message thread's: keyed by device instance id and control key, sparse, edited by the three
// operations a UI needs. `SceneSnapshot` is what the audio thread reads: the table resolved against one engine's slots into a flat sorted
// array, built on the message thread and handed over at a drain (`RackEngine::installScenes`), so no block allocates and a reader is never
// inside a block that a publish changes. The snapshot names each row's slot AND the build that stood there (`Slot::built`), because an
// address is not an identity under a pool that reuses slots.

#include "device/registry.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace feathers::rack {

/// A scene is a sound: the puck's eight sound weights are the eight weights.
inline constexpr size_t kSceneCount = 8;
using SceneWeights = std::array<float, kSceneCount>;
using SceneOffsets = std::array<float, kSceneCount>;

/// ONE CONTROL'S ROW IN A SNAPSHOT, as the audio thread reads it.
struct SceneRow {
	uint32_t slot = 0;
	uint32_t control = 0;
	uint64_t built = 0; ///< `Slot::built` when the row was resolved: a slot reused since is not this row's
	SceneOffsets offset {};
};

/// WHAT THE AUDIO THREAD READS: rows sorted by (slot, control). Immutable once handed to an engine.
struct SceneSnapshot {
	std::vector<SceneRow> rows;
	/// Entries the table held that this engine could not take: no such device or key here, or a control a route cannot reach.
	size_t refused = 0;
};

/// THE MESSAGE THREAD'S TABLE. Every method is for the main thread; none is called from a block.
class SceneTable {
public:
	struct Entry {
		DeviceInstanceId device = kNoInstance;
		std::string key;
		SceneOffsets offset {};
	};

	/// (1) EDIT, with scene `scene` as the target: its offset is the hand's value less the base, in span units. The base is not touched.
	/// `span` is the control's `device::routeSpanOf`. Refused for a zero span or a scene out of range.
	bool setFromHand(DeviceInstanceId device, std::string_view key, size_t scene, double hand, double base, double span) {
		if (scene >= kSceneCount || !(span > 0.0) || !std::isfinite(hand) || !std::isfinite(base)) {
			return false;
		}
		return setOffset(device, key, scene, static_cast<float>((hand - base) / span));
	}

	/// Set one scene's offset (span units) directly.
	bool setOffset(DeviceInstanceId device, std::string_view key, size_t scene, float offset) {
		if (scene >= kSceneCount || !std::isfinite(offset)) {
			return false;
		}
		entryFor(device, key).offset[scene] = offset;
		return true;
	}

	/// (2) SET SCENE `scene` FROM THE PRESENT BLEND: for every entry, `offset[scene] = sum_j weights[j] * offset[j]`, taken from the offsets as
	/// they stand before the write. It freezes what the puck is playing into one scene; an entry that never held an offset contributes 0.
	bool setFromBlend(size_t scene, const SceneWeights& weights) {
		if (scene >= kSceneCount) {
			return false;
		}
		for (Entry& e : entries_) {
			double sum = 0.0;
			for (size_t j = 0; j < kSceneCount; ++j) {
				sum += static_cast<double>(weights[j]) * static_cast<double>(e.offset[j]);
			}
			e.offset[scene] = static_cast<float>(sum);
		}
		return true;
	}

	/// (3) COPY scene `from` to scene `to`, for every entry.
	bool copyScene(size_t from, size_t to) {
		if (from >= kSceneCount || to >= kSceneCount) {
			return false;
		}
		for (Entry& e : entries_) {
			e.offset[to] = e.offset[from];
		}
		return true;
	}

	/// Drop a control's entry (every scene), or every entry of a device. Returns whether anything went.
	bool clear(DeviceInstanceId device, std::string_view key) {
		const auto it = std::find_if(entries_.begin(), entries_.end(), [&](const Entry& e) { return e.device == device && e.key == key; });
		if (it == entries_.end()) {
			return false;
		}
		entries_.erase(it);
		return true;
	}
	bool clearDevice(DeviceInstanceId device) {
		const size_t before = entries_.size();
		entries_.erase(std::remove_if(entries_.begin(), entries_.end(), [&](const Entry& e) { return e.device == device; }), entries_.end());
		return entries_.size() != before;
	}

	/// What the table holds for a control, by value; 0 for no entry.
	[[nodiscard]] float offsetOf(DeviceInstanceId device, std::string_view key, size_t scene) const {
		if (scene >= kSceneCount) {
			return 0.0f;
		}
		const Entry* e = find(device, key);
		return e != nullptr ? e->offset[scene] : 0.0f;
	}
	[[nodiscard]] bool has(DeviceInstanceId device, std::string_view key) const { return find(device, key) != nullptr; }
	[[nodiscard]] size_t size() const noexcept { return entries_.size(); }
	[[nodiscard]] const std::vector<Entry>& entries() const noexcept { return entries_; }

	/// RESOLVE AGAINST ONE ENGINE (`Engine` is a `RackEngine`; a template so this header stays free of the engine's): each entry's device to
	/// its slot, its key to the control index, and keep the continuous, route-reachable ones. Message thread.
	template <class Engine>
	[[nodiscard]] std::unique_ptr<SceneSnapshot> snapshotFor(const Engine& engine) const {
		auto out = std::make_unique<SceneSnapshot>();
		out->rows.reserve(entries_.size());
		for (const Entry& e : entries_) {
			const size_t slot = engine.slotOf(e.device);
			const device::Descriptor* desc = slot == Engine::kNoSlot ? nullptr : engine.descriptorAt(slot);
			if (desc == nullptr || !engine.sceneReaches(slot)) {
				++out->refused;
				continue;
			}
			size_t control = desc->params.size();
			for (size_t i = 0; i < desc->params.size(); ++i) {
				if (desc->params[i].key != nullptr && e.key == desc->params[i].key) {
					control = i;
					break;
				}
			}
			// WHAT A SCENE MAY HOLD IS WHAT A ROUTE MAY REACH, continuous only in this stage: a stepped or Choice control has no blend.
			if (control >= desc->params.size() || !desc->params[control].modulatable || desc->params[control].stepped) {
				++out->refused;
				continue;
			}
			SceneRow row;
			row.slot = static_cast<uint32_t>(slot);
			row.control = static_cast<uint32_t>(control);
			row.built = engine.builtAt(slot);
			row.offset = e.offset;
			out->rows.push_back(row);
		}
		std::sort(out->rows.begin(), out->rows.end(), [](const SceneRow& a, const SceneRow& b) {
			return a.slot != b.slot ? a.slot < b.slot : a.control < b.control;
		});
		return out;
	}

private:
	[[nodiscard]] const Entry* find(DeviceInstanceId device, std::string_view key) const {
		const auto it = std::find_if(entries_.begin(), entries_.end(), [&](const Entry& e) { return e.device == device && e.key == key; });
		return it == entries_.end() ? nullptr : &*it;
	}
	Entry& entryFor(DeviceInstanceId device, std::string_view key) {
		const auto it = std::find_if(entries_.begin(), entries_.end(), [&](const Entry& e) { return e.device == device && e.key == key; });
		if (it != entries_.end()) {
			return *it;
		}
		entries_.push_back(Entry { device, std::string(key), {} });
		return entries_.back();
	}

	std::vector<Entry> entries_;
};

} // namespace feathers::rack
