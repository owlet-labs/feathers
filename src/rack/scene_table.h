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
// TWO HALVES. `SceneTable` is the message thread's: keyed by device instance id and control key, sparse, edited by the operations a UI
// needs, and CARRIED BY `ContainerBodies` beside each device's body so every road that carries a body (load, save, undo, a fragment, a
// parked engine) carries its scenes. `SceneSnapshot` is what the audio thread reads: rows keyed by instance id and key hash, built on the
// message thread and handed over through an atomic pointer the engine polls at its drain (`RackEngine::installScenes`), so no block
// allocates and a reader is never inside a block that a publish changes. THE ENGINE PLACES THE ROWS ITSELF (slot, control index) at the
// install and at every rebuild of its inputs, into storage the snapshot reserved, so a device replaced under one id is handled by
// construction: an address is not an identity under a pool that reuses slots.

#include "device/registry.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace feathers::rack {

/// **SCENES' PER-SOUND EDITING IS SWITCHED OFF IN THIS RELEASE** (not deleted: the engine term, the table and its writer are all still here). With the switch off no
/// sound is ever the edit target, so every hand edit is an ordinary base edit with the host's gesture and values; the per-sound menu entry, mark, hint, the recording
/// rule and the pinned hint are not offered or drawn; a saved `scenes` member is ignored on load and none is written; a sound's column is not copied; and the writer
/// refuses every offset, so the table stays empty and the engine term adds nothing. What makes sounds differ is the weight sources and the routes from them.
/// Message thread. A case that tests the dormant code sets it for its own length with `ScenesOnForTest`.
inline std::atomic<bool>& scenesSwitch() noexcept {
	static std::atomic<bool> on { false };
	return on;
}
[[nodiscard]] inline bool scenesOn() noexcept { return scenesSwitch().load(std::memory_order_relaxed); }

/// A TEST'S SWITCH FOR ITS OWN LENGTH (and the state it found put back).
class ScenesOnForTest {
public:
	explicit ScenesOnForTest(bool on = true) noexcept : was_(scenesSwitch().exchange(on)) {}
	~ScenesOnForTest() { scenesSwitch().store(was_); }
	ScenesOnForTest(const ScenesOnForTest&) = delete;
	ScenesOnForTest& operator=(const ScenesOnForTest&) = delete;

private:
	bool was_;
};

/// A scene is a sound: the puck's eight sound weights are the eight weights.
inline constexpr size_t kSceneCount = 8;
using SceneWeights = std::array<float, kSceneCount>;
using SceneOffsets = std::array<float, kSceneCount>;

/// FNV-1a over a control key (`device::keyHash`'s function), for a string the caller holds as a view.
[[nodiscard]] constexpr uint64_t sceneKeyHash(std::string_view key) noexcept {
	uint64_t h = 14695981039346656037ull;
	for (const char c : key) {
		h = (h ^ static_cast<unsigned char>(c)) * 1099511628211ull;
	}
	return h;
}

/// WHETHER A CONTROL IS PER SOUND, when the user has said otherwise than the default (continuous destinations: per sound; stepped, Choice and
/// switch destinations: shared). Stored only where it differs.
enum class SceneFlag : uint8_t { Default, Shared, PerSound };

/// ONE SOUND'S OFFSET FOR ONE CONTROL, named across every table of a host: `table` is the host's own index of the table (the engine lane's, a
/// lane of the FM Rack's), so a sound's whole column can be read, copied to another sound, and put back.
struct SceneCell {
	uint32_t table = 0;
	DeviceInstanceId device = kNoInstance;
	std::string key;
	float offset = 0.0f;
	friend bool operator==(const SceneCell&, const SceneCell&) = default;
};

/// **HOW FAR A CHALLENGER MUST LEAD THE INCUMBENT** for a stepped control to change sound: the weights are shares of one (they sum to 1 over the live
/// sounds), so 0.05 is a dead band of five points of the puck's travel between two sounds. A fresh pick (no incumbent, or the incumbent gone dark)
/// is the plain strongest, ties to the lower slot.
inline constexpr float kSceneStepHysteresis = 0.05f;

/// ONE ROW OF A SNAPSHOT, as the message thread builds it: which device, which control (by key hash), its offsets, and the flag the user set.
struct SceneRow {
	DeviceInstanceId device = kNoInstance;
	uint64_t keyHash = 0;
	SceneOffsets offset {};
	SceneFlag flag = SceneFlag::Default;
};

/// A ROW AS THE ENGINE PLACED IT: the slot it found the device in and the control it found the key at, sorted by (slot, control).
struct ScenePlaced {
	uint32_t slot = 0;
	uint32_t control = 0;
	SceneOffsets offset {};
	/// A STEPPED CONTROL takes the offset of the strongest live sound, not the blend (`RackEngine::sceneTerm`).
	bool stepped = false;
};

/// WHAT THE AUDIO THREAD READS. `rows` is immutable once published; `placed` is the one engine's own working storage, reserved to
/// `rows.size()` here so the engine fills it without allocating. A snapshot is therefore handed to ONE engine.
struct SceneSnapshot {
	/// A MONOTONIC STAMP, from one counter, set where the snapshot is made: an engine tells "the one I hold" from "the one published" by it,
	/// never by address (a freed snapshot's address comes back).
	uint64_t serial = 0;
	std::vector<SceneRow> rows;
	mutable std::vector<ScenePlaced> placed;
	/// How many rows the engine's last placement could not take (no such device or key here, a control a route cannot reach, a device the
	/// weights do not reach). Written by the engine at a placement.
	mutable std::atomic<uint32_t> refused { 0 };
};

/// THE MESSAGE THREAD'S TABLE. Every method is for the main thread; none is called from a block.
class SceneTable {
public:
	struct Entry {
		DeviceInstanceId device = kNoInstance;
		std::string key;
		SceneOffsets offset {};
		SceneFlag flag = SceneFlag::Default;
		/// WHETHER THIS ENTRY SAYS ANYTHING: an offset off zero, or a flag off its default. An entry that does not is not written.
		[[nodiscard]] bool carries() const noexcept {
			return flag != SceneFlag::Default || std::any_of(offset.begin(), offset.end(), [](float f) { return f != 0.0f; });
		}
		friend bool operator==(const Entry&, const Entry&) = default;
	};

	SceneTable() = default;
	// A table copied or assigned takes the other's revision: the same content has the same stamp, and a different one a fresh one.
	SceneTable(const SceneTable&) = default;
	SceneTable& operator=(const SceneTable&) = default;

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
		touch();
		return true;
	}

	/// (2) SET SCENE `scene` FROM THE PRESENT BLEND: for every entry, `offset[scene] = sum_j weights[j] * offset[j]`, taken from the offsets as
	/// they stand before the write.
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
		touch();
		return true;
	}

	/// (3) COPY scene `from` to scene `to`, for every entry. A SOUND'S CLONE is this: the new sound starts as a copy of its source's column.
	bool copyScene(size_t from, size_t to) {
		if (from >= kSceneCount || to >= kSceneCount) {
			return false;
		}
		for (Entry& e : entries_) {
			e.offset[to] = e.offset[from];
		}
		touch();
		return true;
	}

	/// One sound's whole column to zero (a deleted sound's).
	void clearScene(size_t scene) {
		if (scene >= kSceneCount) {
			return;
		}
		for (Entry& e : entries_) {
			e.offset[scene] = 0.0f;
		}
		touch();
	}

	/// **THE COLUMNS FOLLOW THEIR SOUNDS** (`rekeyLikes`' rule): a column of a sound in `movedTo` goes to where that sound now stands, a column of
	/// `drop` (a deleted sound's) is zeroed, and every other column stays. Destinations are written after every source is lifted.
	void remapScenes(const std::array<std::optional<size_t>, kSceneCount>& movedTo, std::optional<size_t> drop) {
		for (Entry& e : entries_) {
			const SceneOffsets was = e.offset;
			for (size_t k = 0; k < kSceneCount; ++k) {
				if (movedTo[k].has_value() || (drop.has_value() && *drop == k)) {
					e.offset[k] = 0.0f;
				}
			}
			for (size_t k = 0; k < kSceneCount; ++k) {
				if (movedTo[k].has_value() && *movedTo[k] < kSceneCount) {
					e.offset[*movedTo[k]] = was[k];
				}
			}
		}
		touch();
	}

	/// One sound's column as it stands, entry by entry in table order, and a way to put one back (for an undo).
	[[nodiscard]] std::vector<float> columnOf(size_t scene) const {
		std::vector<float> out;
		out.reserve(entries_.size());
		for (const Entry& e : entries_) {
			out.push_back(scene < kSceneCount ? e.offset[scene] : 0.0f);
		}
		return out;
	}

	/// THE FLAG. `Shared` on a control drops its offsets (an opt-out stores no offset for it in any scene); `PerSound` or `Default` leave them.
	bool setFlag(DeviceInstanceId device, std::string_view key, SceneFlag flag) {
		Entry& e = entryFor(device, key);
		e.flag = flag;
		if (flag == SceneFlag::Shared) {
			e.offset = {};
		}
		touch();
		return true;
	}
	[[nodiscard]] SceneFlag flagOf(DeviceInstanceId device, std::string_view key) const {
		const Entry* e = find(device, key);
		return e != nullptr ? e->flag : SceneFlag::Default;
	}

	/// Drop a control's entry (every scene), or every entry of a device. Returns whether anything went.
	bool clear(DeviceInstanceId device, std::string_view key) {
		const auto it = std::find_if(entries_.begin(), entries_.end(), [&](const Entry& e) { return e.device == device && e.key == key; });
		if (it == entries_.end()) {
			return false;
		}
		entries_.erase(it);
		touch();
		return true;
	}
	bool clearDevice(DeviceInstanceId device) {
		const size_t before = entries_.size();
		entries_.erase(std::remove_if(entries_.begin(), entries_.end(), [&](const Entry& e) { return e.device == device; }), entries_.end());
		if (entries_.size() == before) {
			return false;
		}
		touch();
		return true;
	}
	void clear() {
		if (!entries_.empty()) {
			entries_.clear();
			touch();
		}
	}

	/// WHAT A DEVICE SAYS, to save or to carry: its entries that carry something, without the id. And the same put under another id (a load, a
	/// duplicate, an engine parked and brought back), replacing whatever that id held.
	[[nodiscard]] std::vector<Entry> entriesOf(DeviceInstanceId device) const {
		std::vector<Entry> out;
		for (const Entry& e : entries_) {
			if (e.device == device && e.carries()) {
				out.push_back(e);
			}
		}
		return out;
	}
	void replaceDevice(DeviceInstanceId device, const std::vector<Entry>& entries) {
		const bool had = std::any_of(entries_.begin(), entries_.end(), [&](const Entry& e) { return e.device == device; });
		if (!had && entries.empty()) {
			return;
		}
		entries_.erase(std::remove_if(entries_.begin(), entries_.end(), [&](const Entry& e) { return e.device == device; }), entries_.end());
		for (const Entry& e : entries) {
			if (e.carries()) {
				entries_.push_back(e);
				entries_.back().device = device;
			}
		}
		touch();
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
	[[nodiscard]] bool empty() const noexcept { return entries_.empty(); }
	[[nodiscard]] const std::vector<Entry>& entries() const noexcept { return entries_; }

	/// **A STAMP THAT MOVES WITH EVERY CHANGE**, from one process-wide counter, so two tables never share a stamp unless one is a copy of the
	/// other. A fresh, empty table is 0. The owner republishes a snapshot when it differs from what it last published.
	[[nodiscard]] uint64_t revision() const noexcept { return revision_; }

	/// THE AUDIO THREAD'S VIEW: a row per entry that is not opted out (`Shared`), keyed by id and key hash, with room reserved for the
	/// engine to place them in. Message thread.
	[[nodiscard]] std::unique_ptr<SceneSnapshot> snapshot() const {
		auto out = std::make_unique<SceneSnapshot>();
		static std::atomic<uint64_t> serials { 0 };
		out->serial = serials.fetch_add(1, std::memory_order_relaxed) + 1;
		out->rows.reserve(entries_.size());
		for (const Entry& e : entries_) {
			if (e.flag == SceneFlag::Shared) {
				continue;
			}
			out->rows.push_back(SceneRow { e.device, sceneKeyHash(e.key), e.offset, e.flag });
		}
		out->placed.reserve(out->rows.size());
		return out;
	}

private:
	void touch() noexcept {
		static std::atomic<uint64_t> counter { 0 };
		revision_ = counter.fetch_add(1, std::memory_order_relaxed) + 1;
	}
	[[nodiscard]] const Entry* find(DeviceInstanceId device, std::string_view key) const {
		const auto it = std::find_if(entries_.begin(), entries_.end(), [&](const Entry& e) { return e.device == device && e.key == key; });
		return it == entries_.end() ? nullptr : &*it;
	}
	Entry& entryFor(DeviceInstanceId device, std::string_view key) {
		const auto it = std::find_if(entries_.begin(), entries_.end(), [&](const Entry& e) { return e.device == device && e.key == key; });
		if (it != entries_.end()) {
			return *it;
		}
		entries_.push_back(Entry { device, std::string(key), {}, SceneFlag::Default });
		return entries_.back();
	}

	std::vector<Entry> entries_;
	uint64_t revision_ = 0;
};

} // namespace feathers::rack
