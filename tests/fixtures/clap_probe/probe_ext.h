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


// THE SECOND PARAMETER: a stepped "Mode", 0..3, default 0, that changes no sound (its state is what a test reads).
inline constexpr clap_id kModeParamId = 8;
inline constexpr double kModeMin = 0.0;
inline constexpr double kModeMax = 3.0;
inline constexpr double kModeDefault = 0.0;

/// THE FIRST OF THE FURTHER PARAMETERS (probe.cpp, off unless a case asks for them).
inline constexpr clap_id kExtraParamId = 1000;

inline constexpr uint32_t kMaxLoggedEvents = 64;

// THE PROBE'S EDITOR (X11, Linux): a window of one known colour, 320 x 200 at scale 1 (scaled with the scale it is given), whose click anywhere makes the plugin
// touch its stepped Mode (a gesture, a value, the gesture's end).
inline constexpr uint32_t kGuiWidth = 320;
inline constexpr uint32_t kGuiHeight = 200;
inline constexpr uint32_t kGuiColor = 0x30A050;

/// ONE EVENT THE PLUGIN WAS HANDED, as it arrived: its CLAP type, the sample time within the call, the parameter and the value.
struct LoggedEvent {
	uint16_t type = 0;
	uint32_t time = 0;
	clap_id paramId = 0;
	double value = 0.0;
};
inline constexpr const char* kExtensionId = "feathers.test.probe/1";

inline constexpr uint32_t kMaxLoggedCalls = 256;

/// WHAT THE HOST LAST TOLD THE PLUGIN ABOUT ONE PARAMETER through the param-indication extension.
struct Indication {
	bool seen = false;
	bool mapped = false;
	uint32_t automation = 0; ///< the CLAP automation state (0 none, 2 playing)
	uint8_t red = 0;
	uint8_t green = 0;
	uint8_t blue = 0;
	char label[16] = {};
};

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
	/// EVERY PARAMETER EVENT HANDED TO THE PLUGIN (in `process` or `params.flush`), the first `kMaxLoggedEvents` of them, and how many value events there were in all.
	uint32_t eventCount = 0;
	uint32_t valueEvents = 0;
	/// THE MAIN-THREAD ROADS: `on_main_thread` calls (and the thread of the last), what `thread-check` answered in `activate`, in `process` and in
	/// `on_main_thread` (as the plugin asked the host), and the timer and descriptor callbacks that reached it.
	uint32_t onMainThreadCalls = 0;
	uint64_t onMainThreadThread = 0;
	bool activateIsMain = false;
	bool processIsAudio = false;
	bool processIsMain = false;
	bool mainCallIsMain = false;
	bool mainCallIsAudio = false;
	uint32_t timerFires = 0;
	/// `params.flush` calls, the thread of the last, and whether the host called that thread its audio thread.
	uint32_t flushes = 0;
	uint64_t flushThread = 0;
	bool flushIsAudio = false;
	uint32_t lastTimerId = 0;
	uint64_t timerThread = 0;
	uint32_t fdFires = 0;
	int lastFd = -1;
	uint32_t lastFdFlags = 0;
	uint64_t fdThread = 0;
	/// THE EDITOR: how often it was created and destroyed, whether it is shown, the parent window it was given, its size and scale, and the clicks it took.
	uint32_t guiCreates = 0;
	uint32_t guiDestroys = 0;
	bool guiShown = false;
	uint64_t guiParent = 0;
	uint32_t guiWidth = 0;
	uint32_t guiHeight = 0;
	double guiScale = 0.0;
	uint32_t guiClicks = 0;
	/// `param_mod` EVENTS HANDED TO THE PLUGIN (also in `events`, with `type` CLAP_EVENT_PARAM_MOD and the amount as `value`), and the offset it now holds on each parameter.
	uint32_t modEvents = 0;
	double gainMod = 0.0;
	double modeMod = 0.0;
	/// THE PARAM-INDICATION CALLS RECEIVED: [0] the gain, [1] the mode.
	Indication indication[2] = {};
	LoggedEvent events[kMaxLoggedEvents] = {};
	/// THE PARAMETERS' CURRENT VALUES, in the plugin's own units.
	double gain = kGainDefault;
	double mode = kModeDefault;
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
	/// THE TRANSPORT HANDED TO THE LAST BLOCK (a null transport reads as not seen), by value; the sidechain input and auxiliary output the host gave the last block.
	bool transportSeen = false;
	uint32_t transportFlags = 0;
	double transportTempo = 0.0;
	double transportBeats = 0.0;
	double transportSeconds = 0.0;
	uint32_t sigNum = 0;
	uint32_t sigDen = 0;
	double barStartBeats = 0.0;
	uint32_t barNumber = 0;
	bool sidechainValid = false;
	uint32_t auxOutputChannels = 0;
	bool auxValid = false;
	/// THE LATENCY THE PLUGIN REPORTS (settable through the extension), and how often its host was told it changed.
	uint32_t latency = 0;
	uint32_t latencyChanges = 0;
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
	/// HAVE THE PLUGIN DO WHAT ITS OWN GUI WOULD: move parameter `id` to `value` (its own units), or begin/end a gesture on it. The events go out in the next `process` (time 0), and a moved value is the plugin's own too.
	void (*emitValue)(const clap_plugin* plugin, clap_id id, double value);
	void (*emitGesture)(const clap_plugin* plugin, clap_id id, bool begin);
	/// THE PLUGIN ASKS ITS HOST FOR A MAIN-THREAD CALLBACK from inside its next `process` (the audio thread).
	void (*askCallbackInProcess)(const clap_plugin* plugin);
	/// THE PLUGIN SAYS ITS STATE CHANGED (`state.mark_dirty`), now.
	void (*markDirty)(const clap_plugin* plugin);
	/// THE PLUGIN REGISTERS A TIMER AND A DESCRIPTOR with its host: the timer id it was given (0 when refused), whether the descriptor was taken.
	uint32_t (*registerTimer)(const clap_plugin* plugin, uint32_t periodMs);
	bool (*registerFd)(const clap_plugin* plugin, int fd);
	/// THE NATIVE WINDOW OF THE PLUGIN'S EDITOR (0 when none), for a test that clicks in it.
	uint64_t (*guiWindow)(const clap_plugin* plugin);
	/// THE PLUGIN ASKS ITS HOST TO RESIZE ITS EDITOR, as its own GUI would.
	bool (*guiRequestResize)(const clap_plugin* plugin, uint32_t width, uint32_t height);
	/// HOW OFTEN IN THIS PROCESS AN EDITOR WAS DESTROYED OUT OF ORDER (after the plugin was deactivated, or left standing when the plugin was destroyed): the order check.
	uint32_t (*guiOrderViolations)();
	/// HOW MANY EDITORS HAVE BEEN DESTROYED IN THIS PROCESS, whichever instance owned them: what is left to read once a device is gone.
	uint32_t (*guiDestroyedTotal)();
	/// SET THE LATENCY THE PLUGIN REPORTS, and tell its host it changed (`latency.changed`, from the main thread).
	void (*setLatency)(const clap_plugin* plugin, uint32_t samples);
	void (*changeLatency)(const clap_plugin* plugin);
	/// SET THE TAIL THE PLUGIN REPORTS (CLAP's tail extension, 0xFFFFFFFF for infinite); `present` false takes the extension away (the plugin then has none).
	void (*setTail)(const clap_plugin* plugin, uint32_t samples, bool present);
	/// RENAME THE GAIN PARAMETER and tell the host the parameters changed (`params.rescan`, from the main thread).
	void (*renameGain)(const clap_plugin* plugin, const char* name);
	/// WHAT A HAND IN THE PLUGIN'S WINDOW DOES, as a framework with its own GUI thread does it: a gesture's beginning, the parameter's value and the gesture's end wait to
	/// go out, and the plugin asks its host to flush them (`params.request_flush`).
	void (*touchFromGui)(const clap_plugin* plugin, clap_id id);
	/// WHILE ON, every `process` asks the host to process (`request_process`).
	void (*askProcessEveryBlock)(const clap_plugin* plugin, bool on);
	/// THE FIRST PARAMETER IS GIVEN ANOTHER MEANING, as a plugin with reused slots does: its id (another than the gain's: the gain is gone), name, range, value and
	/// CLAP flags; then `params.rescan` (info, values and text), from the main thread.
	void (*reuseGain)(const clap_plugin* plugin, clap_id id, const char* name, double min, double max, double value, uint32_t flags);
	/// FROM NOW ON every value the plugin is given comes back out of it, rounded to `quantum` when that is above 0 (below 0: no echo).
	void (*echo)(const clap_plugin* plugin, double quantum);
};

} // namespace feathers::test::probe
