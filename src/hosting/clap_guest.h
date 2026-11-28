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

#include "hosting/hosted_plugin.h"
#include "hosting/module.h"

#include <clap/clap.h>

#include <atomic>
#include <vector>

// A CLAP PLUGIN HOSTED IN THIS PROCESS — the first `HostedPlugin`. It opens the module, walks `clap_entry` to the
// plugin factory, creates the FIRST plugin in it, and drives the lifecycle in the order the CLAP spec gives:
//
//     open:        dlopen, entry.init, factory, create_plugin, plugin.init          (main thread)
//     activate:    plugin.activate(rate, 1, maxFrames)                              (main thread)
//     processing:  start_processing on the first block after an activate, then
//                  plugin.process per block                                         (audio thread)
//     teardown:    stop_processing, deactivate, destroy, entry.deinit, dlclose      (main thread)
//
// THE HOST IT OFFERS IS THE MINIMUM: no extensions, and the three requests (restart, process, callback) are only
// recorded (`requested*`) until a later milestone gives them somewhere to go. The only events in are parameter-modulation offsets (`setParamModulation`); none are read out.
// No parameters, no GUI; its state (the `state` extension) is saved and loaded as opaque bytes on the main thread.

namespace feathers::hosting {

class ClapGuest final : public HostedPlugin {
public:
	~ClapGuest() override;
	ClapGuest(const ClapGuest&) = delete;
	ClapGuest& operator=(const ClapGuest&) = delete;

	/// OPEN THE FIRST PLUGIN OF THE .clap AT `path`; null with `error` set on any step's failure (each names its step).
	/// `pluginId` picks the plugin in the factory; empty is the first.
	[[nodiscard]] static std::unique_ptr<ClapGuest> open(const std::string& path, const std::string& pluginId, std::string& error);

	bool activate(double sampleRate, int maxFrames) override;
	void deactivate() override;
	bool processStereo(float* left, float* right, int frames) override;
	[[nodiscard]] const std::string& format() const override { return format_; }
	[[nodiscard]] const std::string& pluginId() const override { return id_; }
	[[nodiscard]] const std::string& path() const override { return path_; }
	[[nodiscard]] bool saveState(std::vector<uint8_t>& out) override;
	[[nodiscard]] bool loadState(const uint8_t* data, size_t bytes) override;

	/// THE PLUGIN ITSELF, for a caller that knows an extension this class does not (a test's probe, a later milestone).
	[[nodiscard]] const clap_plugin* raw() const noexcept { return plugin_; }
	[[nodiscard]] bool isActive() const noexcept { return active_; }

	/// SET A PARAMETER'S MODULATION OFFSET (CLAP_EVENT_PARAM_MOD, in the parameter's own units), from any thread. It is delivered once, at
	/// the start of the next block, and stands until set again; the plugin adds it to the parameter's value without moving it. At most
	/// `kMaxModulated` parameters at once; returns false for one more.
	static constexpr size_t kMaxModulated = 16;
	bool setParamModulation(clap_id param, double amount) noexcept;

	/// THE HOST'S TEMPO in beats per minute, from any thread: with a positive value every block carries a transport that has only a tempo
	/// (stopped, no timeline). Zero (the default) sends no transport. A tempo-synced plugin needs it to know how long a beat is.
	void setTempo(double bpm) noexcept { tempo_.store(bpm); }

	/// THE BLOCK IN FLIGHT'S EVENTS, for the `clap_input_events` the plugin is handed (audio thread).
	[[nodiscard]] uint32_t pendingEventCount() const noexcept { return pendingCount_; }
	[[nodiscard]] const clap_event_header* pendingEvent(uint32_t i) const noexcept { return i < pendingCount_ ? &pending_[i].header : nullptr; }

	/// WHAT THE PLUGIN ASKED OF ITS HOST, recorded and not yet acted on.
	[[nodiscard]] bool requestedRestart() const noexcept { return restartRequested_.load(); }
	[[nodiscard]] bool requestedCallback() const noexcept { return callbackRequested_.load(); }

private:
	ClapGuest() = default;
	void teardown() noexcept;

	std::string format_ = "clap";
	std::string id_;
	std::string path_;
	Module module_;
	const clap_plugin_entry* entry_ = nullptr;
	bool entryInited_ = false;
	const clap_plugin* plugin_ = nullptr;
	clap_host host_ {};
	bool active_ = false;
	bool processing_ = false;
	int maxFrames_ = 0;
	/// THE PLUGIN'S OUTPUT, sized at `activate`: a plugin may not read and write one buffer, and a refused block must leave the caller's untouched.
	std::vector<float> outL_;
	std::vector<float> outR_;
	struct ModSlot {
		std::atomic<clap_id> id { CLAP_INVALID_ID };
		std::atomic<double> amount { 0.0 };
		std::atomic<bool> dirty { false };
	};
	ModSlot mods_[kMaxModulated];
	/// THE EVENTS OF THE BLOCK IN FLIGHT, filled by `processStereo` (audio thread) and read through `clap_input_events`.
	clap_event_param_mod pending_[kMaxModulated] {};
	uint32_t pendingCount_ = 0;
	std::atomic<double> tempo_ { 0.0 };
	clap_event_transport transport_ {};
	/// THE INPUT PORTS handed to `process`: [0] is the caller's stereo signal, the rest silence (`activate` builds them).
	std::vector<clap_audio_buffer> inBuffers_ = std::vector<clap_audio_buffer>(1);
	std::vector<std::vector<float>> silence_;
	std::vector<float*> silencePtrs_;
	std::atomic<bool> restartRequested_ { false };
	std::atomic<bool> callbackRequested_ { false };
};

} // namespace feathers::hosting
