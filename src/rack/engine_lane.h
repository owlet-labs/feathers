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

#include "backplane/block_context.h"
#include "device/registry.h"
#include "rack/inner_chain.h"

#include "rack/chain_voices.h"

#include <atomic>
#include <memory>
#include <vector>

namespace feathers::rack {

class RackBridge;
class RackEngine;
struct RackPatch;

/// **A MODULATOR LANE FOR A HOST THAT IS NOT A CONTAINER DEVICE** — the standalone Chain and Note Rack plugins, whose engine and bridge the plugin owns. It is what
/// `Rack`'s and the Chain device's lane code is for a container: one `InnerChain` that holds modulators, built on the message thread, ticked on the audio thread
/// at the engine's control tick (`RackEngine::setTickHook`), read by the plugin's chain as lane sources (`Source::laneOutput`) through the engine's outer reader and
/// the bridge's gate. The plugin's Macro1..8 parameters are the engine's macros, and the one bound Macros 8 the lane preloads reads them (`bindHostMacros`).
class EngineLane {
public:
	EngineLane(RackEngine& engine, RackBridge& bridge);
	~EngineLane();
	EngineLane(const EngineLane&) = delete;
	EngineLane& operator=(const EngineLane&) = delete;

	/// Message thread: the lane, built now if it was not. Null before the engine has a catalogue.
	InnerChain* ensure();
	[[nodiscard]] InnerChain* lane() const noexcept { return lane_.get(); }
	[[nodiscard]] bool holdsDevices() const;
	/// A FRESH PLUGIN'S LANE STARTS WITH THE ONE BOUND MACROS 8. Message thread, before any state is loaded.
	void preload();
	/// The rate and the longest block, as the plugin is activated at them.
	void prepare(double sampleRate, int maxFrames);

	/// **THE PATCH CARRIES THE LANE** (message thread): `save` adds the lane's document and the `macrosInLane` member; `loadLane` applies the lane's document BEFORE the
	/// chain is loaded (its routes read the lane's devices), and `migrate` — after the chain is loaded — turns an old patch's built-in macros into the bound Macros 8.
	void save(RackPatch* patch) const;
	[[nodiscard]] bool loadLane(const RackPatch& patch);
	void migrate(const RackPatch& patch);
	/// The beat's service (message thread): the lane's own drain of routes its gate no longer admits.
	void service();

	/// Audio thread, from the engine's tick hook: adopt a newly built lane, hand the macros down, tick the lane, and hand the readers again when its structure moved.
	void tick(int frames, const backplane::BlockContext& block) noexcept;
	static void tickHook(void* self, int frames, const backplane::BlockContext& block) { static_cast<EngineLane*>(self)->tick(frames, block); }

private:
	static const float* laneCell(const void* host, backplane::Source s);
	static bool laneUpstream(const void* host, DeviceInstanceId self, backplane::Source s);
	static uint32_t laneArrival(const void*, DeviceInstanceId) { return 0u; }
	static const float* laneRun(const void* host, backplane::Source s);
	static void chainNote(void* self, const device::NoteEvent& e);
	static void chainVoices(void* self, const ChainVoices& voices);
	static bool chainPlaying(void* self, int32_t noteId, int16_t channel, int16_t key);
	static const float* laneWindow(const void* host, backplane::Source s);
	static bool laneGate(const void* host, DeviceInstanceId self, backplane::Source s);
	void hand() noexcept;

	RackEngine& engine_;
	RackBridge& bridge_;
	std::unique_ptr<InnerChain> lane_;
	std::atomic<InnerChain*> live_ { nullptr };
	InnerChain* running_ = nullptr;
	uint64_t stamp_ = 0;
	double sampleRate_ = 0.0;
	int maxFrames_ = 0;
	/// WHAT THE LANE'S NOTE ROAD HANDS ON, discarded (sized at construction for a chain that owns its voices).
	std::vector<device::NoteEvent> noteScratch_;
};

} // namespace feathers::rack
