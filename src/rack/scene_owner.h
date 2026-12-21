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

// SCENES, THE OWNER: the message thread's half of one engine's scenes. It holds the engine's table (the one the bridge's `ContainerBodies`
// carries), publishes a snapshot of it through an atomic pointer the engine polls at the head of each block, and frees a replaced snapshot
// only once the engine has installed its successor, so no block reads freed memory and nothing is freed on the audio thread. It is also the
// writer: a write the engine would not take (a device the weights do not reach, the hosted Plugin, a control no route can reach) is refused
// here, so the table never holds an entry the engine cannot honour.

#include "rack/rack_engine.h"
#include "rack/scene_table.h"

#include <atomic>
#include <functional>
#include <memory>
#include <string_view>
#include <vector>

namespace feathers::rack {

class SceneOwner {
public:
	/// Bind to an engine and its table, once, before blocks run. The engine then polls this owner's pointer.
	void bind(RackEngine& engine, SceneTable& table) noexcept {
		engine_ = &engine;
		table_ = &table;
		engine.setSceneSource(&published_);
	}
	[[nodiscard]] bool bound() const noexcept { return engine_ != nullptr; }
	/// Whether a DAW (host) slot drives control `control` of `device`: such a control is always shared and takes no entry.
	void setBoundProbe(std::function<bool(DeviceInstanceId, size_t)> probe) { bound_ = std::move(probe); }

	/// THE WRITES, each refused for a control the engine would not take, each republishing at once. Message thread.
	bool setOffset(DeviceInstanceId device, std::string_view key, size_t scene, float offset) {
		return accepted(device, key) && table_->setOffset(device, key, scene, offset) && republish();
	}
	bool setFromHand(DeviceInstanceId device, std::string_view key, size_t scene, double hand, double base, double span) {
		return accepted(device, key) && table_->setFromHand(device, key, scene, hand, base, span) && republish();
	}
	bool setFlag(DeviceInstanceId device, std::string_view key, SceneFlag flag) {
		return accepted(device, key) && table_->setFlag(device, key, flag) && republish();
	}
	bool clear(DeviceInstanceId device, std::string_view key) { return table_ != nullptr && table_->clear(device, key) && republish(); }

	/// THE MESSAGE THREAD'S BEAT: publish when the table moved by any road (a load, an undo, a clone's column), and free what is safe to free.
	void service() {
		if (table_ == nullptr) {
			return;
		}
		if (table_->revision() != publishedRevision_) {
			(void)republish();
		}
		collect();
	}

	/// Snapshots held back (waiting for the engine to install a successor), for a case to count.
	[[nodiscard]] size_t retiredCount() const noexcept { return retired_.size(); }
	[[nodiscard]] const SceneSnapshot* current() const noexcept { return current_.get(); }

private:
	bool accepted(DeviceInstanceId device, std::string_view key) const {
		if (table_ == nullptr || engine_ == nullptr) {
			return false;
		}
		const size_t control = engine_->sceneControlOf(device, key);
		// A CONTROL A HOST SLOT DRIVES IS SHARED: the host's automation moves the base for every sound, so a per-sound offset on it has no hand.
		return control != SIZE_MAX && !(bound_ && bound_(device, control));
	}
	bool republish() {
		if (table_ == nullptr) {
			return false;
		}
		publishedRevision_ = table_->revision();
		if (table_->empty() && current_ == nullptr) {
			return true; // nothing was ever published and nothing is held: the engine keeps running with no scenes at all
		}
		if (current_ != nullptr) {
			retired_.push_back(std::move(current_));
		}
		current_ = table_->snapshot();
		published_.store(current_.get(), std::memory_order_release);
		collect();
		return true;
	}
	/// Free the retired snapshots once the engine holds the published one: a block that started before had finished before the block that
	/// installed it began, so nothing reads a retired snapshot after that. An engine that never runs keeps them (bounded by the edits made).
	void collect() {
		if (current_ != nullptr && engine_ != nullptr && engine_->installedSceneSerial() == current_->serial) {
			retired_.clear();
		}
	}

	RackEngine* engine_ = nullptr;
	SceneTable* table_ = nullptr;
	std::atomic<const SceneSnapshot*> published_ { nullptr };
	std::function<bool(DeviceInstanceId, size_t)> bound_;
	std::unique_ptr<SceneSnapshot> current_;
	std::vector<std::unique_ptr<SceneSnapshot>> retired_;
	uint64_t publishedRevision_ = ~uint64_t { 0 };
};

} // namespace feathers::rack
