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
#include <string>
#include <string_view>
#include <vector>

namespace feathers::rack {

class SceneOwner {
public:
	SceneOwner() = default;
	SceneOwner(const SceneOwner&) = delete;
	SceneOwner& operator=(const SceneOwner&) = delete;
	/// **THE OWNER LEAVES THE ENGINE CLEAN**: the engine polls `published_` and holds the snapshot this owner frees, so an owner that goes first (a
	/// bridge over an engine it was handed) takes both back. Message thread, with no block running, as every teardown here is.
	~SceneOwner() { unhook(); }

	/// Bind to an engine and its table. The engine then polls this owner's pointer. `life` is the token of the object that holds the table
	/// (`ContainerBodies::life`): the table is used only while it is alive, so a carrier that goes away (a local one handed to a by-value
	/// provision) leaves this owner unbound rather than pointing at freed memory. An empty token means the table outlives the owner.
	void bind(RackEngine& engine, SceneTable& table, std::weak_ptr<const char> life = {}) {
		if (engine_ != nullptr && engine_ != &engine) {
			unhook();
		}
		engine_ = &engine;
		table_ = &table;
		life_ = std::move(life);
		tracksLife_ = life_.lock() != nullptr;
		engine.setSceneSource(&published_);
	}
	/// Forget the table (its holder is going away); the published snapshot stands and the engine keeps running on it.
	void unbindTable() noexcept {
		table_ = nullptr;
		tracksLife_ = false;
	}
	[[nodiscard]] bool bound() const noexcept { return engine_ != nullptr && tableLive(); }
	/// The pool's status of a control's slot, asked at the gesture's begin, for the event log's `seat=` word and nothing else: THE HOST'S BINDING PLAYS NO
	/// PART IN WHERE AN EDIT GOES (the DAW owns and moves the base; a per-sound edit is an offset from it and tells the host nothing).
	void setStatusProbe(std::function<device::HostSlotStatus(DeviceInstanceId, size_t)> probe) { status_ = std::move(probe); }

	/// WHY A WRITE FOR THIS CONTROL, RIGHT NOW, DOES OR DOES NOT GO TO A SOUND'S OFFSET (a log's reason, and a gesture's classification). Ok: it goes to
	/// the named sound's offset. Anything else: it goes to the base, and this says why.
	enum class Why : uint8_t { Ok, NoTarget, OneSound, OutOfReach, NotDestination, SharedFlag, Recording };
	[[nodiscard]] Why whyNot(DeviceInstanceId device, std::string_view key, bool targetNamed, uint32_t liveCount) const {
		if (!targetNamed) {
			return Why::NoTarget;
		}
		if (liveCount < 2) {
			return Why::OneSound;
		}
		if (!bound()) {
			return Why::OutOfReach;
		}
		const size_t control = engine_->sceneControlOf(device, key);
		if (control == SIZE_MAX) {
			const size_t at = engine_->slotOf(device);
			return at == RackEngine::kNoSlot || !engine_->sceneReaches(at) ? Why::OutOfReach : Why::NotDestination;
		}
		const SceneFlag flag = table_->flagOf(device, key);
		return flag == SceneFlag::PerSound || (flag == SceneFlag::Default && engine_->sceneDefaultPerSound(device, control)) ? Why::Ok : Why::SharedFlag;
	}
	/// THE SEAT'S STATE AS A WORD for the log (unslotted, default, recent, pinned, anchored; none when nothing is asked).
	[[nodiscard]] const char* seatName(DeviceInstanceId device, std::string_view key) const {
		if (!bound() || !status_) {
			return "none";
		}
		const size_t control = engine_->sceneControlOf(device, key);
		if (control == SIZE_MAX) {
			return "none";
		}
		using State = device::HostSlotStatus::State;
		switch (status_(device, control).state) {
		case State::Pinned: return "pinned";
		case State::Anchored: return "anchored";
		case State::Recent: return "recent";
		case State::Default: return "default";
		case State::Unslotted: return "unslotted";
		case State::Unavailable: return "none";
		}
		return "none";
	}
	static constexpr const char* whyName(Why w) noexcept {
		switch (w) {
		case Why::Ok: return "ok";
		case Why::NoTarget: return "no-target";
		case Why::OneSound: return "one-sound";
		case Why::OutOfReach: return "out-of-reach";
		case Why::NotDestination: return "not-destination";
		case Why::SharedFlag: return "shared-flag";
		case Why::Recording: return "recording";
		}
		return "?";
	}

	/// **THE GESTURE'S LATCH**: where a hand's writes for one control go, decided at the gesture's BEGIN and held to its END, so a drag that crosses a
	/// selection move, a solo or a stack change writes every step to the same place. A one-shot write (a wheel step, a typed value) has
	/// no gesture and decides once, itself. Message thread.
	/// `Offset`: the sound's offset. `Base`: the base, written as the hand's value. `RecordBase`: the base, written so that the SELECTED SOUND shows the hand's value
	/// (base = clamp(value - that sound's offset)), the host recording it.
	enum class Mode : uint8_t { Base, Offset, RecordBase };
	/// Where one finished gesture's log line goes (the plugin's event log), set by whoever owns the instance's log. Main thread.
	void setGestureSink(std::function<void(const std::string&)> sink) { sink_ = std::move(sink); }
	void sayGesture(const std::string& line) const {
		if (sink_) {
			sink_(line);
		}
	}
	struct Latch {
		bool on = false;
		DeviceInstanceId device = kNoInstance;
		std::string key;
		Mode mode = Mode::Base;
		Why why = Why::NoTarget;
		uint32_t sound = 0;
		uint32_t held = 0; ///< sounds held in the stack
		bool recording = false; ///< the host's transport was recording at the gesture's begin
		bool pinned = false;    ///< the last recorded write left the base at its range's end: the sound sits at its limit and the offset is untouched
		double limit = 0.0;     ///< what the sound shows while pinned, in the control's units
		double weight = 0.0;    ///< the edited sound's share of the blend at the begin
		uint32_t winner = 0;    ///< the sound with the most weight at the begin
		uint32_t writes = 0;
		char seat[12] = "none"; ///< the control's host slot, for the log
	};
	void beginLatch(Latch latch) {
		// A LATCH OPENED OVER ONE STILL OPEN (a gesture whose end never came, or a second control taken before the first was let go) is said, with what the old one did.
		if (latch_.on) {
			sayGesture("scene-latch-nested old_device=" + std::to_string(latch_.device) + " old_control=" + latch_.key + " old_writes=" + std::to_string(latch_.writes)
			           + " new_device=" + std::to_string(latch.device) + " new_control=" + latch.key);
		}
		latch.on = true;
		latch_ = std::move(latch);
	}
	[[nodiscard]] Latch* latchFor(DeviceInstanceId device, std::string_view key) noexcept {
		return latch_.on && latch_.device == device && latch_.key == key ? &latch_ : nullptr;
	}
	[[nodiscard]] Latch endLatch() {
		Latch out = std::move(latch_);
		latch_ = Latch {};
		return out;
	}

	/// THE WRITES, each refused for a control the engine would not take, each republishing at once. Message thread.
	/// WHAT THE WRITER WOULD DO, asked without writing (the UI's affordances use these): `capable` is a control a flag may be set on (a modulation
	/// destination the weights reach); `perSound` is a control an offset write is taken for now.
	[[nodiscard]] bool capable(DeviceInstanceId device, std::string_view key) const {
		if (!scenesOn() || !bound()) {
			return false;
		}
		const size_t control = engine_->sceneControlOf(device, key);
		return control != SIZE_MAX;
	}
	[[nodiscard]] bool perSound(DeviceInstanceId device, std::string_view key) const {
		if (!capable(device, key)) {
			return false;
		}
		const SceneFlag flag = table_->flagOf(device, key);
		return flag == SceneFlag::PerSound || (flag == SceneFlag::Default && engine_->sceneDefaultPerSound(device, engine_->sceneControlOf(device, key)));
	}
	[[nodiscard]] const SceneTable* table() const noexcept { return tableLive() ? table_ : nullptr; }
	/// An offset is taken for a control that is per sound: continuous or a stepped number by default, a switch or a Choice only once opted in
	/// (`setFlag(..., PerSound)`). Otherwise the edit belongs to the base and nothing is written here.
	bool setOffset(DeviceInstanceId device, std::string_view key, size_t scene, float offset) {
		return perSound(device, key) && table_->setOffset(device, key, scene, offset) && republish();
	}
	bool setFromHand(DeviceInstanceId device, std::string_view key, size_t scene, double hand, double base, double span) {
		return perSound(device, key) && table_->setFromHand(device, key, scene, hand, base, span) && republish();
	}
	/// A flag may be set on any capable control: `PerSound` opts a switch or a Choice in, `Shared` opts anything out.
	bool setFlag(DeviceInstanceId device, std::string_view key, SceneFlag flag) {
		return capable(device, key) && table_->setFlag(device, key, flag) && republish();
	}
	bool clear(DeviceInstanceId device, std::string_view key) { return tableLive() && table_->clear(device, key) && republish(); }

	/// THE MESSAGE THREAD'S BEAT: publish when the table moved by any road (a load, an undo, a clone's column), and free what is safe to free.
	void service() {
		if (!tableLive()) {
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
	bool republish() {
		if (!tableLive()) {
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
	[[nodiscard]] bool tableLive() const noexcept { return table_ != nullptr && (!tracksLife_ || !life_.expired()); }
	void unhook() noexcept {
		if (engine_ != nullptr) {
			engine_->detachScenes(&published_);
			engine_ = nullptr;
		}
	}
	void collect() {
		if (current_ != nullptr && engine_ != nullptr && engine_->installedSceneSerial() == current_->serial) {
			retired_.clear();
		}
	}

	RackEngine* engine_ = nullptr;
	SceneTable* table_ = nullptr;
	std::weak_ptr<const char> life_;
	bool tracksLife_ = false;
	std::atomic<const SceneSnapshot*> published_ { nullptr };
	std::function<device::HostSlotStatus(DeviceInstanceId, size_t)> status_;
	Latch latch_;
	std::function<void(const std::string&)> sink_;
	std::unique_ptr<SceneSnapshot> current_;
	std::vector<std::unique_ptr<SceneSnapshot>> retired_;
	uint64_t publishedRevision_ = ~uint64_t { 0 };
};

} // namespace feathers::rack
