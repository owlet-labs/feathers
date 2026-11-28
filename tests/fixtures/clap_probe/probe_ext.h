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

#include <clap/clap.h>

#include <cstdint>
#include <functional>
#include <thread>

// THE CLAP PROBE'S OWN DECLARATION — what a test may assume about it without asking the code that hosts it. The probe is a stereo
// gain plugin whose contract is these constants; a hosted device is checked against them, never against what the host computed.
//
// ITS TEST-ONLY EXTENSION, `feathers.test.probe`, reports what the plugin saw: how many times each call was made, on which
// thread, and how many frames each `process` call carried. The report is filled by the plugin's own calls, so a host that
// skips or moves one cannot hide it.

namespace feathers::test::probe {

#ifndef FEATHERS_PROBE_PLUGIN_ID
#define FEATHERS_PROBE_PLUGIN_ID "test.feathers.probe"
#endif
inline constexpr const char* kPluginId = FEATHERS_PROBE_PLUGIN_ID;

// THE GAIN PARAMETER: id, range and default.
inline constexpr clap_id kGainParamId = 7;
inline constexpr double kGainMin = 0.0;
inline constexpr double kGainMax = 2.0;
inline constexpr double kGainDefault = 0.5;

inline constexpr const char* kExtensionId = "feathers.test.probe/1";

inline constexpr uint32_t kMaxLoggedCalls = 256;

struct Report {
	uint32_t init = 0;
	uint32_t activate = 0;
	uint32_t deactivate = 0;
	uint32_t startProcessing = 0;
	uint32_t stopProcessing = 0;
	uint32_t destroy = 0;
	/// `process` calls the plugin ANSWERED, and those it REFUSED (not active, or not started).
	uint32_t process = 0;
	uint32_t processRefused = 0;
	/// The thread of the last `activate`, `deactivate`, `start_processing` and `stop_processing` (see `thisThread`).
	uint64_t activateThread = 0;
	uint64_t deactivateThread = 0;
	uint64_t startProcessingThread = 0;
	uint64_t stopProcessingThread = 0;
	/// What the last `activate` was told.
	double sampleRate = 0.0;
	uint32_t minFrames = 0;
	uint32_t maxFrames = 0;
	/// THE PLUGIN'S STATE: a counter the test sets (`Extension::setCounter`), what `state.save` writes and `state.load` restores, with how often each was
	/// called and on which thread (the last call's).
	uint32_t counter = 0;
	uint32_t stateSaves = 0;
	uint32_t stateLoads = 0;
	uint64_t stateSaveThread = 0;
	uint64_t stateLoadThread = 0;
	/// WHAT THE LAST BLOCK'S `process` WAS HANDED: how many input ports, the transport's tempo (-1 with no transport), and (when there was a second
	/// input port) its channel count and peak.
	uint32_t lastInputPorts = 0;
	double lastTempo = -1.0;
	uint32_t sidechainChannels = 0;
	float sidechainPeak = -1.0f;
	/// The first `kMaxLoggedCalls` answered `process` calls: frames carried, and the thread each ran on.
	uint32_t logged = 0;
	uint32_t frames[kMaxLoggedCalls] = {};
	uint64_t processThread[kMaxLoggedCalls] = {};
};

/// A THREAD'S NUMBER, the same for the plugin and for the test that asks which thread it was.
inline uint64_t thisThread() { return static_cast<uint64_t>(std::hash<std::thread::id> {}(std::this_thread::get_id())); }

struct Extension {
	void (*report)(const clap_plugin* plugin, Report* out);
	/// SET THE COUNTER THE PLUGIN SAVES AS ITS STATE.
	void (*setCounter)(const clap_plugin* plugin, uint32_t value);
};

} // namespace feathers::test::probe
