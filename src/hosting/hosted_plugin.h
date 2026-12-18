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

#include "guest/mod_outputs.h"
#include "guest/param_mod_display.h"

#include <array>
#include <cstddef>
#include "hosting/declared.h"

#include <cstdint>
#include <limits>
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

/// **THE HOST'S TRANSPORT AT THE START OF A BLOCK**, in the host's own terms, which a format turns into its own (CLAP's `clap_event_transport`). A value the host
/// does not have is absent: tempo 0, a signature of 0/0, a position of NaN. Passed on every `processStereo` — a plugin must never read a transport nobody wrote.
struct HostTransport {
	double tempoBpm = 0.0;
	uint32_t signatureNumerator = 0;
	uint32_t signatureDenominator = 0;
	double songBeats = std::numeric_limits<double>::quiet_NaN();
	double songSeconds = std::numeric_limits<double>::quiet_NaN();
	bool playing = false;
	bool recording = false;
	bool looping = false;
};

/// **WHAT THE DEVICE LENDS A HOSTED PLUGIN SO ITS REQUESTS TO ITS HOST HAVE SOMEWHERE TO GO** — the format-neutral form of the services a host gives a plugin
/// (CLAP's `request_callback`, `request_restart`, `state.mark_dirty`, `timer-support`, `posix-fd-support`). Every entry is optional, and none is called
/// before the plugin asked. `ctx` is passed back.
struct HostRoads {
	void* ctx = nullptr;
	/// ASK FOR ONE `onMainThread()` SOON. THREAD-SAFE: a plugin asks from its audio thread.
	void (*requestMainThread)(void* ctx) = nullptr;
	/// ASK THE HOST TO DEACTIVATE AND RE-ACTIVATE. THREAD-SAFE.
	void (*requestRestart)(void* ctx) = nullptr;
	/// THE PLUGIN HAS SOMETHING TO SAY OR DO AND WANTS TO BE PROCESSED (CLAP's `request_process`, and `params.request_flush`: what its own window did to a parameter comes
	/// out of a process or a flush). Never asked for from inside its own `processStereo`, whose block is already running. THREAD-SAFE.
	void (*requestProcess)(void* ctx) = nullptr;
	/// THE PLUGIN'S STATE CHANGED. MESSAGE THREAD (from `onMainThread`).
	void (*markDirty)(void* ctx) = nullptr;
	/// A PERIODIC CALL: returns the timer id the plugin is given (never 0), 0 when none can be had. Fires as `onTimer(id)`. MESSAGE THREAD.
	uint32_t (*registerTimer)(void* ctx, uint32_t periodMs) = nullptr;
	void (*unregisterTimer)(void* ctx, uint32_t timerId) = nullptr;
	/// WATCH A DESCRIPTOR (`flags`: 1 readable, 2 writable, 4 error). Fires as `onFd(fd, flags)`. MESSAGE THREAD.
	bool (*registerFd)(void* ctx, int fd, uint32_t flags) = nullptr;
	void (*unregisterFd)(void* ctx, int fd) = nullptr;
	/// THE PLUGIN'S OWN WINDOW (CLAP's `gui` host extension): all MESSAGE THREAD. `guiResize` answers whether the host took the new size.
	bool (*guiRequestResize)(void* ctx, uint32_t width, uint32_t height) = nullptr;
	void (*guiRequestShow)(void* ctx) = nullptr;
	void (*guiRequestHide)(void* ctx) = nullptr;
	/// THE PLUGIN CLOSED ITS WINDOW (or lost it); `wasDestroyed` says it is already gone.
	void (*guiClosed)(void* ctx, bool wasDestroyed) = nullptr;
	/// **HOW THE HOST MODULATES EACH PARAMETER, FOR THE PLUGIN'S OWN EDITOR** (the draft param-mod-display extension, `guest/param_mod_display.h`). THREAD-SAFE, all
	/// four: a plugin's editor may run on a thread of its own. A format offers the extension only when all five are given. `get` and `colors` fill the host's
	/// whole struct (the format copies what the plugin's `size` allows); `assignClick` answers whether the click was taken as the user's pick.
	uint64_t (*modDisplayGeneration)(void* ctx) = nullptr;
	bool (*modDisplayGet)(void* ctx, uint32_t paramId, optin_param_mod_display* out) = nullptr;
	/// MANY RECORDS FROM ONE SNAPSHOT (the host's whole structs, `n` of them).
	bool (*modDisplayGetMany)(void* ctx, const uint32_t* paramIds, size_t n, optin_param_mod_display* out) = nullptr;
	bool (*modDisplayColors)(void* ctx, optin_param_mod_display_colors* out) = nullptr;
	bool (*modDisplayAssignClick)(void* ctx, uint32_t paramId) = nullptr;
	/// A drag on a parameter while assigning (the extension's `assign_drag`): whether the host takes it. May be null: then none is.
	bool (*modDisplayAssignDrag)(void* ctx, uint32_t paramId, uint32_t phase, double travel) = nullptr;
	/// The plugin's editor draws this parameter's control from the base our records give (the extension's `draws_from_base`). THREAD-SAFE; may be null.
	void (*modDisplayDrawsFromBase)(void* ctx, uint32_t paramId) = nullptr;
	/// `get`, `assignClick` and `assignDrag` for a control the plugin DECLARES, by its key. THREAD-SAFE; each may be null.
	bool (*modDisplayGetControl)(void* ctx, const char* key, optin_param_mod_display* out) = nullptr;
	bool (*modDisplayAssignClickControl)(void* ctx, const char* key) = nullptr;
	bool (*modDisplayAssignDragControl)(void* ctx, const char* key, uint32_t phase, double travel) = nullptr;
	/// THE DEVICE KEEPS WHAT THE PLUGIN'S EDITOR DOES TO A DECLARED CONTROL (`GuestEvent`'s control kinds): only then is the plugin told it does.
	bool takesControlEdits = false;
	/// **THE PLUGIN'S MODULATION OUTPUTS CHANGED** (the draft mod-outputs extension's host side): read them again. MESSAGE THREAD.
	void (*modOutputsChanged)(void* ctx) = nullptr;
};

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
	/// THE NAME THE PLUGIN GIVES ITSELF, for a card's header.
	[[nodiscard]] virtual const std::string& displayName() const = 0;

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
		/// The host may automate it; the plugin keeps it out of sight; only the plugin writes it.
		bool automatable = false;
		bool hidden = false;
		bool readOnly = false;
	};
	/// EVERY PARAMETER THE PLUGIN DECLARES, in its own order. MESSAGE THREAD.
	[[nodiscard]] virtual std::vector<ParamInfo> params() = 0;
	/// THE PLUGIN'S OWN WORDS FOR `value` OF PARAMETER `id`, false when it gives none. MESSAGE THREAD.
	[[nodiscard]] virtual bool valueText(uint32_t id, double value, std::string* out) = 0;
	/// THE DECLARATION OF PARAMETER `id`, false for an id the plugin does not have.
	[[nodiscard]] virtual bool paramInfo(uint32_t id, ParamInfo* out) = 0;
	/// ITS CURRENT VALUE, in its own units.
	[[nodiscard]] virtual bool paramValue(uint32_t id, double* out) = 0;
	/// THE CURRENT VALUES OF A RUN OF PARAMETERS: `ok[i]` says whether `ids[i]` gave one, in `out[i]`. What `paramValue` answers for each, from one lookup of the
	/// plugin's parameter extension where an implementation can spare the rest. MESSAGE THREAD.
	virtual void paramValues(const uint32_t* ids, size_t count, double* out, uint8_t* ok) {
		for (size_t i = 0; i < count; ++i) {
			ok[i] = paramValue(ids[i], &out[i]) ? 1u : 0u;
		}
	}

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

	/// WHAT THE PLUGIN ITSELF DID during the last `processStereo`: to its parameters (`id`), a value it moved (its own GUI's knob) or a gesture it began or
	/// ended; and the same to a control it declares, named by `key` (the control kinds).
	struct GuestEvent {
		enum class Kind : uint8_t { Value, GestureBegin, GestureEnd, ControlValue, ControlBegin, ControlEnd };
		static constexpr size_t kKeyBytes = 64;
		Kind kind = Kind::Value;
		uint32_t id = 0;
		double value = 0.0;
		std::array<char, kKeyBytes> key {};
	};
	/// The most events one block hands on.
	static constexpr size_t kMaxGuestEvents = 64;
	/// MOVE THOSE EVENTS OUT, up to `capacity`, returning how many. AUDIO THREAD, right after `processStereo`; no allocation.
	[[nodiscard]] virtual size_t takeEvents(GuestEvent* out, size_t capacity) = 0;

	/// **THE PLUGIN'S OWN EDITOR** (all MESSAGE THREAD). `guiKind` says what it offers: nothing, a window that can be placed inside one of ours, or only a window of its own.
	enum class GuiKind : uint8_t { None, Embedded, FloatingOnly };
	[[nodiscard]] virtual GuiKind guiKind() = 0;
	/// CREATE THE EDITOR, put it inside the native window `parent` (an X11 window id, an NSView or an HWND, as the platform's frame gave it) at `scale`, and answer its
	/// size in pixels. False leaves no editor. Not shown yet.
	[[nodiscard]] virtual bool guiOpen(uint64_t parent, double scale, uint32_t* width, uint32_t* height) = 0;
	/// CREATE A FLOATING EDITOR (its own window), transient for `transientFor` (0: none).
	[[nodiscard]] virtual bool guiOpenFloating(uint64_t transientFor, double scale) = 0;
	[[nodiscard]] virtual bool guiOpen() const = 0;
	/// The size the editor can take nearest to the one asked (`adjust_size`), and whether it can be resized at all.
	[[nodiscard]] virtual bool guiCanResize() = 0;
	[[nodiscard]] virtual bool guiSetSize(uint32_t* width, uint32_t* height) = 0;
	/// THE HOST'S SCALE CHANGED WITH THE EDITOR OPEN: told to the plugin; true with its size when it took the scale and says how large it now is.
	[[nodiscard]] virtual bool guiRescale(double scale, uint32_t* width, uint32_t* height) = 0;
	/// THE HOST'S WINDOW HAS REACHED THE SIZE THE EDITOR SAID (the frame was made before the editor, at a placeholder size, and is set to the editor's own size after it is attached): a format whose editor must be told
	/// the size of the window it lives in says it now. A no-op for an editor that needs no telling. MESSAGE THREAD, with the editor open.
	virtual void guiFrameSized(uint32_t width, uint32_t height) {
		(void)width;
		(void)height;
	}
	virtual void guiShow() = 0;
	virtual void guiHide() = 0;
	/// DESTROY THE EDITOR. Always before the plugin is deactivated or destroyed, and the plugin's window is never touched after.
	virtual void guiClose() = 0;

	/// **THE HOST'S MESSAGE-THREAD BEAT FOR THIS PLUGIN**: runs what the plugin asked for from any thread (its `on_main_thread` once per request, a state change
	/// passed on as `HostRoads::markDirty`). MESSAGE THREAD.
	virtual void onMainThread() = 0;
	/// A TIMER THE PLUGIN REGISTERED THROUGH `HostRoads::registerTimer` FIRED / A DESCRIPTOR IT WATCHES IS READY. MESSAGE THREAD.
	virtual void onTimer(uint32_t timerId) = 0;
	virtual void onFd(int fd, uint32_t flags) = 0;

	/// **THE PLUGIN'S MODULATION OUTPUTS** (the draft mod-outputs extension, `guest/mod_outputs.h`), for a plugin that publishes them; none for one that does
	/// not. `modOutputCount` and `modOutputInfo` are MESSAGE THREAD; `modOutputValues` is AUDIO THREAD, right after `processStereo`, no allocation: the values
	/// as they stand at the end of that call, in index order (two for a stereo output), returning how many were written.
	struct ModOutputInfo {
		uint32_t id = 0;
		std::string name;
		bool bipolar = false;
		bool stereo = false;
		uint32_t rgb = 0;
	};
	[[nodiscard]] virtual size_t modOutputCount() { return 0; }
	[[nodiscard]] virtual bool modOutputInfo(size_t index, ModOutputInfo* out) {
		(void)index;
		(void)out;
		return false;
	}
	[[nodiscard]] virtual size_t modOutputValues(float* out, size_t capacity) {
		(void)out;
		(void)capacity;
		return 0;
	}

	/// **NOTES FOR A GUEST THAT TAKES THEM** (an instrument, or an effect with a note port). One event, in the host's terms: a note's start or end, a choke, or a note
	/// expression, at `offset` samples into the next `processStereo`. `port` and `channel` are the host's; -1 in `noteId`, `port`, `channel` or `key` of an end or a
	/// choke is CLAP's wildcard (any).
	struct HostNote {
		enum class Kind : uint8_t { On, Off, Choke, Expression, Midi };
		Kind kind = Kind::On;
		uint32_t offset = 0;
		int32_t noteId = -1;
		int16_t port = 0;
		int16_t channel = 0;
		int16_t key = 60;
		double velocity = 1.0;
		int32_t expressionId = -1;
		double value = 0.0;
		/// `Kind::Midi`: a raw channel message (a CC, a bend, a pressure, a program change), the three bytes as the host had them; `channel` and `port` are its MIDI channel and port, `key` and `noteId` are -1.
		uint8_t midiStatus = 0, midiData1 = 0, midiData2 = 0;
	};
	/// WHETHER THE PLUGIN WANTS THE HOST'S CONTROLLERS (`HostNote::Kind::Midi`) ALONG WITH ITS NOTES: false by default, so a guest that does not read them is never handed one. Known after `activate`, like `takesNotes`.
	[[nodiscard]] virtual bool takesControllers() const noexcept { return false; }
	/// WHETHER THE PLUGIN DECLARED A NOTE INPUT IT CAN READ (a CLAP-dialect note port), known after `activate`; false before it, for a plugin with none, and after `deactivate`.
	[[nodiscard]] virtual bool takesNotes() const noexcept { return false; }
	/// WHETHER THE PLUGIN DECLARES ITSELF AN INSTRUMENT (the CLAP feature, without audio-effect): known once the plugin exists.
	[[nodiscard]] virtual bool isInstrumentClass() const noexcept { return false; }
	/// WHETHER THE PLUGIN DECLARED AN AUDIO INPUT. An instrument usually does not: its block is handed no input then, as the plugin said.
	[[nodiscard]] virtual bool hasAudioInput() const noexcept { return true; }
	/// QUEUE ONE NOTE for the next `processStereo`, in the order given and at offsets that do not go back (one that does is placed at the previous event's). AUDIO THREAD, no
	/// allocation: a fixed number wait, and a start or an expression is dropped (counted) before an end is; an end is dropped only when the list is entirely full. False when the
	/// event was not taken (no note port, not active, or no room).
	virtual bool queueNote(const HostNote& note) noexcept {
		(void)note;
		return false;
	}
	/// HOW MANY NOTES THE HOST HAS STARTED AND NOT ENDED, as tracked from what was queued (a start with velocity 0 is an end). AUDIO THREAD.
	[[nodiscard]] virtual uint32_t heldNotes() const noexcept { return 0; }
	/// WHETHER A SUSTAIN OR SOSTENUTO PEDAL IS DOWN on any channel, as the host has told the plugin (a note it ended may still sound under one). AUDIO THREAD.
	[[nodiscard]] virtual bool pedalsHeld() const noexcept { return false; }
	/// THE SAME COUNT AS THE CARD MAY READ IT, from the message thread: published by the audio thread when the list changes (a relaxed atomic), so it can trail by a block.
	[[nodiscard]] virtual uint32_t heldNotesShown() const noexcept { return 0; }
	/// **END EVERY NOTE HELD**: forget what waits, and queue an end for each held note at the start of the next `processStereo`. AUDIO THREAD, no allocation. For a device
	/// switched off, reset, or about to be removed.
	virtual void releaseNotes() noexcept {}
	/// HOW MANY NOTE EVENTS WERE DROPPED FOR WANT OF ROOM since `activate`. AUDIO THREAD.
	[[nodiscard]] virtual uint32_t notesDropped() const noexcept { return 0; }
	/// **HOW MANY CONTROLLERS (`HostNote::Kind::Midi`) AND NOTE EXPRESSIONS WERE NOT DELIVERED FOR WANT OF A FORM** the plugin's note port reads, since `activate`. Those dropped for
	/// want of ROOM are `notesDropped`. AUDIO THREAD.
	[[nodiscard]] virtual uint32_t controllersDropped() const noexcept { return 0; }

	/// THE TRANSPORT FOR THE NEXT `processStereo` (and every one after, until it is set again). AUDIO THREAD, no allocation.
	virtual void setTransport(const HostTransport& transport) = 0;
	/// THE LATENCY THE PLUGIN REPORTS, in samples (CLAP's `latency.get`). MESSAGE THREAD; read after `activate`, which is the only moment it may change.
	[[nodiscard]] virtual uint32_t latencySamples() = 0;
	/// **HOW LONG THE PLUGIN KEEPS SOUNDING AFTER ITS INPUT STOPS**, in samples (CLAP's `tail.get`), when it says: false for a plugin with no tail extension, which is then
	/// judged by its output alone. `kTailInfinite` (CLAP's 0xFFFFFFFF) is a plugin that never finishes. AUDIO THREAD, no allocation.
	[[nodiscard]] virtual bool tailSamples(uint32_t* out) = 0;
	static constexpr uint32_t kTailInfinite = 0xFFFFFFFFu;
	/// **WHETHER THE PLUGIN SAID ITS PARAMETER DECLARATIONS CHANGED** since this was last asked (CLAP's `params.rescan`): true once per change. MESSAGE THREAD.
	/// Asked on the audio thread too (with null), which sends no value while it is true. `values` is set when the plugin said values moved.
	[[nodiscard]] virtual bool paramsRescanPending(bool* values) const noexcept = 0;
	/// THE PLUGIN'S DECLARATION (the opt-in's level 3), read afresh: false for a plugin without one, or, with the reason, one whose table cannot be read.
	/// MESSAGE THREAD.
	[[nodiscard]] virtual bool declaration(Declaration* out, std::string* why, std::vector<uint32_t>* at = nullptr) = 0;
	/// THE DECLARED SOURCES' VALUES, in the order the declaration lists them (two for a stereo one), returning how many were written: none for a plugin
	/// that hands none. AUDIO THREAD, right after `processStereo`, no allocation.
	[[nodiscard]] virtual size_t declaredSourceValues(float* out, size_t capacity) {
		(void)out;
		(void)capacity;
		return 0;
	}
	/// A DECLARED CONTROL'S BASE, or what modulation adds to it (left and right), by its index in the declaration, ahead of the next `processStereo` or flush.
	/// AUDIO THREAD, no allocation. False when it could not be queued (full, or the plugin never asked for these events): try again.
	virtual bool queueControlValue(uint32_t control, double value) = 0;
	virtual bool queueControlMod(uint32_t control, double left, double right) = 0;
	/// The change has been read and acted on. MESSAGE THREAD.
	virtual void paramsRescanHandled() = 0;

	/// ONE STEREO BLOCK, IN PLACE. True: `left` and `right` now hold the plugin's output. False: the plugin did not
	/// produce output and BOTH BUFFERS ARE EXACTLY AS THEY ARRIVED, so a caller that ignores the answer passes the
	/// signal dry. No allocation.
	virtual bool processStereo(float* left, float* right, int frames) = 0;
	/// HOW MANY EVENTS (values, modulation offsets, control events) THE LAST `processStereo` HANDED THE PLUGIN: a block that carried any is not silence the gate may close on
	/// (`silence_gate.h`). AUDIO THREAD.
	[[nodiscard]] virtual uint32_t eventsInLastBlock() const noexcept { return 0; }
	/// **EXCHANGE PARAMETER EVENTS WITHOUT PROCESSING** (CLAP's `params.flush`), for a plugin nobody is processing: what waits for it goes in, and what it did comes out through
	/// `takeEvents`. The calling thread acts as the audio thread for the call, so the caller guarantees that no `processStereo` runs at the same time. No allocation.
	virtual void flushParams() = 0;
	/// CLEAR THE PLUGIN'S PROCESSING STATE (CLAP's `reset`: filters, delay lines, tails), as a host does when a device comes back from bypass. AUDIO THREAD, no allocation. A plugin with none ignores it.
	virtual void resetPlugin() = 0;
};

/// THE OUTCOME OF OPENING A PLUGIN FILE: the plugin, or why not. Off the audio thread.
struct OpenResult {
	std::unique_ptr<HostedPlugin> plugin;
	std::string error;
};

/// OPEN THE PLUGIN `pluginId` FROM THE FILE AT `path` (the first plugin in it when `pluginId` is empty), whatever format the file is
/// (CLAP is the one so far); a file that does not hold that id is a failure. The plugin
/// is created and initialised but not active.
/// `roads` is lent to the plugin from before it is created, so a request it makes while initialising has somewhere to go.
[[nodiscard]] OpenResult openHostedPlugin(const std::string& path, const std::string& pluginId = {}, const HostRoads& roads = {});

} // namespace feathers::hosting