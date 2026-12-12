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

#include "rack/engine_lane.h"

#include "composite/composite_types.h"
#include "mod/macros8/macros8_types.h"
#include "rack/rack_axes.h"
#include "rack/rack_bridge.h"
#include "rack/rack_engine.h"
#include "rack/rack_state.h"

#include <string>
#include <vector>

namespace feathers::rack {

namespace {
device::ByteSink vecSink(std::vector<uint8_t>* out) {
	return device::ByteSink { out, [](void* ctx, const uint8_t* data, size_t bytes) {
		                         auto* v = static_cast<std::vector<uint8_t>*>(ctx);
		                         v->insert(v->end(), data, data + bytes);
	                         } };
}
} // namespace

EngineLane::EngineLane(RackEngine& engine, RackBridge& bridge) : engine_(engine), bridge_(bridge) {
	engine_.setTickHook(&EngineLane::tickHook, this);
}

EngineLane::~EngineLane() {
	engine_.setChainLaneHook(RackEngine::ChainLaneHook {});
	engine_.setTickHook(nullptr, nullptr);
	engine_.setOuterSources(device::OuterSources {});
}

InnerChain* EngineLane::ensure() {
	if (lane_ != nullptr) {
		return lane_.get();
	}
	auto lane = std::make_unique<InnerChain>(kRackAxes, &bridge_.fragmentIds()); // the plugin's own id counter: a lane device's id is never a chain device's
	// THE CHAIN'S VOICES ARE THE LANE'S (`RackEngine::enableChainVoices`): a Poly modulator in it runs once per voice. None otherwise.
	lane->setVoices(engine_.chainVoicesEnabled() ? engine_.voiceCount() : 0);
	// AND IT TELLS ITS LANE THEIR NOTES (`RackEngine::ChainLaneHook`): the lane's per-note modulators hear every note the voices hear,
	// and each voice reads its own note's value of them. Installed here, with the lane, before any block can run it.
	if (engine_.chainVoicesEnabled()) {
		noteScratch_.assign(RackEngine::kMaxNotes, device::NoteEvent {});
		RackEngine::ChainLaneHook hook;
		hook.context = this;
		hook.note = &EngineLane::chainNote;
		hook.voices = &EngineLane::chainVoices;
		hook.playing = &EngineLane::chainPlaying;
		engine_.setChainLaneHook(hook);
	}
	lane->setIsLane(true);
	lane->adopt(engine_.catalogue());
	if (sampleRate_ > 0.0) {
		lane->prepare(sampleRate_, maxFrames_);
	}
	if (lane->bridge() == nullptr) {
		return nullptr;
	}
	lane_ = std::move(lane);
	// THE PLUGIN'S CHAIN ADMITS THE LANE'S SOURCES from now: its gate answers by the lane's own devices.
	device::OuterGate gate;
	gate.host = this;
	gate.upstream = &EngineLane::laneGate;
	bridge_.setOuterGate(gate);
	live_.store(lane_.get(), std::memory_order_release);
	return lane_.get();
}

bool EngineLane::holdsDevices() const {
	return lane_ != nullptr && lane_->bridge() != nullptr && lane_->bridge()->chainLength() > 0;
}

void EngineLane::preload() {
	InnerChain* lane = ensure();
	RackBridge* bridge = lane != nullptr ? lane->bridge() : nullptr;
	if (bridge == nullptr || bridge->chainLength() > 0) {
		return;
	}
	const DeviceInstanceId id = bridge->addDevice(mod::macros8::kTraits.tag);
	if (id != kNoInstance) {
		bridge->setField(id, mod::macros8::kBoundField, 1.0f);
	}
}

void EngineLane::prepare(double sampleRate, int maxFrames) {
	sampleRate_ = sampleRate;
	maxFrames_ = maxFrames;
	if (lane_ != nullptr) {
		lane_->prepare(sampleRate, maxFrames);
		// NO BLOCK CAN RUN YET, so this thread takes the drain's part (as the plugin does for its own chain at activate): what the lane was built with is adopted now.
		if (lane_->bridge() != nullptr) {
			lane_->bridge()->drain();
			lane_->bridge()->publish(lane_->engine());
		}
	}
}

void EngineLane::save(RackPatch* patch) const {
	patch->macrosInLane = true; // the macros are the lane's Macros 8 (or none, if the hand deleted it)
	if (holdsDevices()) {
		(void)lane_->saveState(vecSink(&patch->lane));
	}
}

bool EngineLane::loadLane(const RackPatch& patch) {
	if (!patch.lane.empty()) {
		InnerChain* lane = ensure();
		const LaneLoadScope scope; // the lane is not a level
		return lane != nullptr && lane->canLoad(patch.lane.data(), patch.lane.size()) && lane->applyState(patch.lane.data(), patch.lane.size());
	}
	if (holdsDevices()) {
		return lane_->applyState(nullptr, 0);
	}
	return true;
}

void EngineLane::migrate(const RackPatch& patch) {
	if (patch.macrosInLane || !patch.present) {
		return;
	}
	InnerChain* lane = ensure();
	RackBridge* lb = lane != nullptr ? lane->bridge() : nullptr;
	if (lb == nullptr) {
		return;
	}
	const DeviceInstanceId first = lb->chainLength() > 0 ? lb->deviceAtPosition(0) : kNoInstance;
	const DeviceInstanceId macros = first != kNoInstance ? lb->addDeviceBefore(first, mod::macros8::kTraits.tag) : lb->addDevice(mod::macros8::kTraits.tag);
	if (macros == kNoInstance) {
		return;
	}
	lb->setField(macros, mod::macros8::kBoundField, 1.0f);
	for (size_t n = 0; n < mod::macros8::kMacroCount; ++n) {
		lb->setField(macros, mod::macros::bipolarField(mod::macros8::kMacroCount, n), bridge_.macroBipolar(n) ? 1.0f : 0.0f);
		lb->setField(macros, mod::macros::typeField(mod::macros8::kMacroCount, n), static_cast<float>(bridge_.macroType(n)));
		if (const std::string name = bridge_.macroName(n); !name.empty()) {
			lb->setOutputLabel(macros, n, name);
		}
	}
	rewriteBuiltInMacroRoutes(*lb, macros, false);
	rewriteBuiltInMacroRoutes(bridge_, macros, true);
}

void EngineLane::service() {
	if (lane_ != nullptr) {
		(void)lane_->service();
	}
}

const float* EngineLane::laneCell(const void* host, backplane::Source s) {
	const auto& l = *static_cast<const EngineLane*>(host);
	if (s.isLane() && !s.isOuter() && l.running_ != nullptr) {
		return l.running_->engine().sourceCell(backplane::Source::output(s.device, s.laneOutputIndex()));
	}
	return nullptr;
}

bool EngineLane::laneUpstream(const void* host, DeviceInstanceId, backplane::Source s) {
	return laneCell(host, s) != nullptr; // the lane runs before the chain
}

const float* EngineLane::laneWindow(const void* host, backplane::Source s) {
	const auto& l = *static_cast<const EngineLane*>(host);
	if (s.isLane() && !s.isOuter() && l.running_ != nullptr) {
		return l.running_->engine().outputWindowOf(s.device, s.laneOutputIndex());
	}
	return nullptr;
}

bool EngineLane::laneGate(const void* host, DeviceInstanceId, backplane::Source s) {
	const auto& l = *static_cast<const EngineLane*>(host);
	return s.isLane() && !s.isOuter() && l.lane_ != nullptr && l.lane_->bridge() != nullptr && l.lane_->bridge()->descriptorOf(s.device) != nullptr;
}

const float* EngineLane::laneRun(const void* host, backplane::Source s) {
	// THE LANE'S PER-VOICE RUN: a modulator of the lane with a per-voice output publishes one value per chain voice, by the note the
	// voice holds. Null for a lane with no voices, so a chain without its own voices reads the collapsed cell, as it always did.
	const auto& l = *static_cast<const EngineLane*>(host);
	if (s.isLane() && !s.isOuter() && l.running_ != nullptr) {
		return l.running_->engine().sourcePerVoiceRun(backplane::Source::output(s.device, s.laneOutputIndex()));
	}
	return nullptr;
}

void EngineLane::chainNote(void* self, const device::NoteEvent& e) {
	auto& l = *static_cast<EngineLane*>(self);
	if (l.running_ != nullptr && !l.noteScratch_.empty()) {
		// THROUGH THE LANE'S NOTE ROAD, so its per-note modulators start and release their notes; what leaves is not played.
		(void)l.running_->engine().processNotesNow(&e, 1, l.noteScratch_.data(), l.noteScratch_.size());
	}
}

void EngineLane::chainVoices(void* self, const ChainVoices& voices) {
	auto& l = *static_cast<EngineLane*>(self);
	if (l.running_ != nullptr) {
		l.running_->engine().syncChainVoiceNotes(voices);
	}
}

bool EngineLane::chainPlaying(void* self, int32_t noteId, int16_t channel, int16_t key) {
	const auto& l = *static_cast<const EngineLane*>(self);
	return l.running_ != nullptr && l.running_->engine().anyNotePlaying(noteId, channel, key);
}

void EngineLane::hand() noexcept {
	device::OuterSources outer;
	outer.host = this;
	outer.cell = &EngineLane::laneCell;
	outer.upstream = &EngineLane::laneUpstream;
	outer.arrival = &EngineLane::laneArrival;
	outer.perVoice = &EngineLane::laneRun;
	outer.window = &EngineLane::laneWindow;
	engine_.setOuterSources(outer);
}

void EngineLane::tick(int frames, const backplane::BlockContext& block) noexcept {
	InnerChain* live = live_.load(std::memory_order_acquire);
	if (live != running_) {
		running_ = live;
		stamp_ = ~uint64_t { 0 };
	}
	if (running_ == nullptr) {
		return;
	}
	// THE PLUGIN'S MACROS ARE THE LANE'S (the bound Macros 8 reads them), and the transport is the plugin's.
	for (size_t n = 0; n < composite::kMacroCount; ++n) {
		running_->engine().setMacro(n, engine_.macro(n));
	}
	running_->setTransportClock(block.clock);
	running_->tickModulatorsOnly(frames);
	if (frames > 0) {
		running_->engine().writePerVoiceOutputs(); // after the tick, as the Synth writes its strip's: nothing at all without voices
	}
	const uint64_t stamp = running_->bridge() != nullptr ? running_->bridge()->structureStamp() : 0;
	if (stamp != stamp_) {
		stamp_ = stamp;
		hand();
	}
}

} // namespace feathers::rack
