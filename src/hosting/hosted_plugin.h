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

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

// THE SEAM BETWEEN A DEVICE AND A PLUGIN LOADED FROM OUTSIDE. The rack device that hosts a third-party plugin
// talks to this interface and to nothing of any plugin format: CLAP is its first implementation
// (`clap_guest.h`), and another format is a new class behind `openHostedPlugin`, with the device untouched.
//
// THREADS, WHICH THE CALLER MUST KEEP: `activate`, `deactivate` and destruction are made off the audio thread
// (the message thread, or a test's main thread); `processStereo` is the audio thread's and allocates nothing.

namespace feathers::hosting {

class HostedPlugin {
public:
	virtual ~HostedPlugin() = default;

	/// MAKE THE PLUGIN READY FOR AUDIO at `sampleRate`, with no call longer than `maxFrames`. Off the audio thread. A
	/// plugin already active is deactivated first. False leaves it inactive, and `processStereo` then refuses.
	virtual bool activate(double sampleRate, int maxFrames) = 0;

	/// STOP IT. Off the audio thread; harmless when not active.
	virtual void deactivate() = 0;

	/// WHAT THIS PLUGIN IS, as a saved body names it: the format ("clap"), the plugin's own id within its file, and the path
	/// of the file it was opened from.
	[[nodiscard]] virtual const std::string& format() const = 0;
	[[nodiscard]] virtual const std::string& pluginId() const = 0;
	[[nodiscard]] virtual const std::string& path() const = 0;

	/// THE PLUGIN'S OWN STATE, as opaque bytes. MESSAGE THREAD, never the audio thread (a plugin's state calls are the main
	/// thread's). `saveState` replaces `out` and answers false when the plugin cannot save (no state support counts as an empty
	/// blob and true). `loadState` answers false when the plugin refuses the bytes.
	[[nodiscard]] virtual bool saveState(std::vector<uint8_t>& out) = 0;
	[[nodiscard]] virtual bool loadState(const uint8_t* data, size_t bytes) = 0;

	/// A PARAMETER THE PLUGIN DECLARES, in its own units. MESSAGE THREAD for `paramInfo` and `paramValue`.
	struct ParamInfo {
		uint32_t id = 0;
		std::string name;
		double min = 0.0;
		double max = 1.0;
		double def = 0.0;
		bool stepped = false;
		/// THE PLUGIN ALLOWS A HOST TO MODULATE IT (CLAP's `IS_MODULATABLE`): a parameter without it takes a base and nothing else.
		bool modulatable = false;
	};
	/// THE DECLARATION OF PARAMETER `id`, false for an id the plugin does not have.
	[[nodiscard]] virtual bool paramInfo(uint32_t id, ParamInfo* out) = 0;
	/// ITS CURRENT VALUE, in its own units.
	[[nodiscard]] virtual bool paramValue(uint32_t id, double* out) = 0;

	/// SET PARAMETER `id` TO `value` (its own units) at the start of the next `processStereo`. AUDIO THREAD, no allocation: a fixed number
	/// of values wait (a second value for the same id replaces the first; one past the capacity is dropped).
	virtual void queueParamValue(uint32_t id, double value) = 0;

	/// **CAN THIS BACKEND MODULATE A PARAMETER WITHOUT MOVING ITS VALUE?** True for CLAP (`param_mod`: the value the plugin plays is its value plus an
	/// offset the host owns). A format that can only set values (VST3) answers false and the device then treats every parameter as unmodulatable: a
	/// modulation that overwrote the base would put an LFO's position into the plugin's saved state, so that path is not built.
	[[nodiscard]] virtual bool nonDestructiveMod() const = 0;
	/// SET THE OFFSET ON PARAMETER `id` to `amount` (its own units; 0 clears it) at the start of the next `processStereo`. AUDIO THREAD, no allocation, same
	/// capacity rules as `queueParamValue`. Only for a backend whose `nonDestructiveMod()` is true.
	virtual void queueParamMod(uint32_t id, double amount) = 0;
	/// TELL THE PLUGIN WHICH OF ITS PARAMETERS THE HOST DRIVES (the plugin's own window may mark them): `mapped` is a binding, `modulated` a route
	/// that is moving it; `label` names the host control. MESSAGE THREAD. A plugin without the extension ignores it.
	virtual void setParamIndication(uint32_t id, bool mapped, bool modulated, const char* label) = 0;

	/// WHAT THE PLUGIN ITSELF DID TO ITS PARAMETERS during the last `processStereo`: a value it moved (its own GUI's knob) or a gesture it began or ended.
	struct GuestEvent {
		enum class Kind : uint8_t { Value, GestureBegin, GestureEnd };
		Kind kind = Kind::Value;
		uint32_t id = 0;
		double value = 0.0;
	};
	/// MOVE THOSE EVENTS OUT, up to `capacity`, returning how many. AUDIO THREAD, right after `processStereo`; no allocation.
	[[nodiscard]] virtual size_t takeEvents(GuestEvent* out, size_t capacity) = 0;

	/// ONE STEREO BLOCK, IN PLACE. True: `left` and `right` now hold the plugin's output. False: the plugin did not
	/// produce output and BOTH BUFFERS ARE EXACTLY AS THEY ARRIVED, so a caller that ignores the answer passes the
	/// signal dry. No allocation.
	virtual bool processStereo(float* left, float* right, int frames) = 0;
};

/// THE OUTCOME OF OPENING A PLUGIN FILE: the plugin, or why not. Off the audio thread.
struct OpenResult {
	std::unique_ptr<HostedPlugin> plugin;
	std::string error;
};

/// OPEN THE PLUGIN `pluginId` FROM THE FILE AT `path` (the first plugin in it when `pluginId` is empty), whatever format the file is
/// (CLAP is the one so far); a file that does not hold that id is a failure. The plugin
/// is created and initialised but not active.
[[nodiscard]] OpenResult openHostedPlugin(const std::string& path, const std::string& pluginId = {});

} // namespace feathers::hosting
