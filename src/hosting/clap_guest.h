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

#include "guest/control_events.h"
#include "guest/declared_display.h"
#include "hosting/module.h"

#include <clap/clap.h>

#include <array>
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
// recorded (`requested*`) until a later milestone gives them somewhere to go. No events go in and none are read out.
// No parameters, no GUI; its state (the `state` extension) is saved and loaded as opaque bytes on the main thread.

namespace feathers::hosting {

/// TEST SEAM: false makes every host hand out no display extension (a host that has not the opt-in); true is the default.
void setOfferOptInDisplayForTest(bool offer);

class ClapGuest final : public HostedPlugin {
public:
	~ClapGuest() override;
	ClapGuest(const ClapGuest&) = delete;
	ClapGuest& operator=(const ClapGuest&) = delete;

	/// OPEN THE FIRST PLUGIN OF THE .clap AT `path`; null with `error` set on any step's failure (each names its step).
	/// `pluginId` picks the plugin in the factory; empty is the first.
	[[nodiscard]] static std::unique_ptr<ClapGuest> open(const std::string& path, const std::string& pluginId, const HostRoads& roads, std::string& error);

	bool activate(double sampleRate, int maxFrames) override;
	void deactivate() override;
	bool processStereo(float* left, float* right, int frames) override;
	[[nodiscard]] uint32_t eventsInLastBlock() const noexcept override { return eventsLastBlock_; }
	void flushParams() override;
	[[nodiscard]] std::vector<ParamInfo> params() override;
	[[nodiscard]] bool valueText(uint32_t id, double value, std::string* out) override;
	void resetPlugin() override;
	[[nodiscard]] const std::string& format() const override { return format_; }
	[[nodiscard]] const std::string& pluginId() const override { return id_; }
	[[nodiscard]] const std::string& path() const override { return path_; }
	[[nodiscard]] const std::string& displayName() const override { return name_; }
	[[nodiscard]] bool saveState(std::vector<uint8_t>& out) override;
	[[nodiscard]] bool loadState(const uint8_t* data, size_t bytes) override;
	[[nodiscard]] bool paramInfo(uint32_t id, ParamInfo* out) override;
	[[nodiscard]] bool paramValue(uint32_t id, double* out) override;
	void paramValues(const uint32_t* ids, size_t count, double* out, uint8_t* ok) override;
	[[nodiscard]] GuiKind guiKind() override;
	[[nodiscard]] bool guiOpen(uint64_t parent, double scale, uint32_t* width, uint32_t* height) override;
	[[nodiscard]] bool guiOpenFloating(uint64_t transientFor, double scale) override;
	[[nodiscard]] bool guiOpen() const override { return guiOpen_; }
	[[nodiscard]] bool guiCanResize() override;
	[[nodiscard]] bool guiSetSize(uint32_t* width, uint32_t* height) override;
	[[nodiscard]] bool guiRescale(double scale, uint32_t* width, uint32_t* height) override;
	void guiShow() override;
	void guiHide() override;
	void guiClose() override;
	void setTransport(const HostTransport& transport) override { transportIn_ = transport; }
	[[nodiscard]] uint32_t latencySamples() override;
	[[nodiscard]] bool tailSamples(uint32_t* out) override;
	[[nodiscard]] bool paramsRescanPending(bool* values) const noexcept override {
		const bool pending = paramsRescanned_.load(std::memory_order_acquire);
		if (values != nullptr) {
			*values = pending && valuesRescanned_.load(std::memory_order_acquire);
		}
		return pending;
	}
	[[nodiscard]] bool declaration(Declaration* out, std::string* why, std::vector<uint32_t>* at = nullptr) override;
	[[nodiscard]] size_t declaredSourceValues(float* out, size_t capacity) override;
	bool queueControlValue(uint32_t control, double value) override;
	bool queueControlMod(uint32_t control, double left, double right) override;
	void paramsRescanHandled() override {
		valuesRescanned_.store(false, std::memory_order_release);
		paramsRescanned_.store(false, std::memory_order_release);
	}
	[[nodiscard]] uint32_t readLatency() const;
	void onMainThread() override;
	void onTimer(uint32_t timerId) override;
	void onFd(int fd, uint32_t flags) override;
	void queueParamValue(uint32_t id, double value) override;
	[[nodiscard]] bool takesNotes() const noexcept override { return takesNotes_; }
	[[nodiscard]] bool hasAudioInput() const noexcept override { return hasAudioIn_; }
	[[nodiscard]] bool isInstrumentClass() const noexcept override;
	bool queueNote(const HostNote& note) noexcept override;
	[[nodiscard]] uint32_t heldNotes() const noexcept override { return static_cast<uint32_t>(heldCount_); }
	[[nodiscard]] bool pedalsHeld() const noexcept override { return (sustainHeld_ | sostenutoHeld_) != 0; }
	[[nodiscard]] uint32_t heldNotesShown() const noexcept override { return heldShown_.load(std::memory_order_relaxed); }
	void releaseNotes() noexcept override;
	[[nodiscard]] uint32_t notesDropped() const noexcept override { return notesDropped_; }
	/// THE CONTROLLERS: handed with the notes wherever the plugin has a note port (raw to a port that reads MIDI, as CLAP's expressions where CLAP has a form, otherwise dropped).
	[[nodiscard]] bool takesControllers() const noexcept override { return takesNotes_; }
	/// HOW MANY CONTROLLERS (and note expressions) WERE NOT DELIVERED FOR WANT OF A FORM the note port reads, since `activate`. Those dropped for want of room are `notesDropped`. AUDIO THREAD.
	[[nodiscard]] uint32_t controllersDropped() const noexcept override { return controllersDropped_; }
	[[nodiscard]] bool nonDestructiveMod() const override { return true; }
	void queueParamMod(uint32_t id, double amount) override;
	void setParamIndication(uint32_t id, bool mapped, bool modulated, const char* label) override;
	[[nodiscard]] size_t modOutputCount() override;
	[[nodiscard]] bool modOutputInfo(size_t index, ModOutputInfo* out) override;
	[[nodiscard]] size_t modOutputValues(float* out, size_t capacity) override;
	[[nodiscard]] size_t takeEvents(GuestEvent* out, size_t capacity) override;

	/// THE PLUGIN ITSELF, for a caller that knows an extension this class does not (a test's probe, a later milestone).
	[[nodiscard]] const clap_plugin* raw() const noexcept { return plugin_; }
	[[nodiscard]] bool isActive() const noexcept { return active_; }

	/// WHAT THE PLUGIN ASKED OF ITS HOST, recorded and not yet acted on.
	[[nodiscard]] bool requestedRestart() const noexcept { return restartRequested_.load(); }
	[[nodiscard]] bool requestedCallback() const noexcept { return callbackRequested_.load(); }

private:
	ClapGuest() = default;
	void teardown() noexcept;

	std::string format_ = "clap";
	std::string id_;
	std::string path_;
	std::string name_;
	Module module_;
	const clap_plugin_entry* entry_ = nullptr;
	bool entryInited_ = false;
	const clap_plugin* plugin_ = nullptr;
	clap_host host_ {};
	bool active_ = false;
	bool processing_ = false;
	bool guiOpen_ = false;
	int maxFrames_ = 0;
	/// THE PLUGIN'S OUTPUT, sized at `activate`: a plugin may not read and write one buffer, and a refused block must leave the caller's untouched.
	std::vector<float> outL_;
	std::vector<float> outR_;
	/// THE PORTS THE PLUGIN DECLARES, built at `activate` so the audio thread allocates nothing: port 0 is the caller's stereo signal in and out; every further INPUT
	/// port is fed silence of its own channel count, and every further OUTPUT port is given scratch of its own and discarded. (Where a real sidechain would connect later:
	/// the silence buffers of an input port are what its signal would be copied into.)
	std::vector<clap_audio_buffer> inBuffers_ = std::vector<clap_audio_buffer>(1);
	std::vector<clap_audio_buffer> outBuffers_ = std::vector<clap_audio_buffer>(1);
	std::vector<std::vector<float>> silence_;
	std::vector<std::vector<float>> discard_;
	std::vector<float*> inPtrs_;
	std::vector<float*> outPtrs_;
	/// THE HOST'S TRANSPORT as last handed, and the CLAP event built from it for each block.
	HostTransport transportIn_ {};
	uint32_t port0In_ = 2;
	uint32_t port0Out_ = 2;
	std::vector<float> monoIn_;
	void buildTransport() noexcept;
	clap_event_transport transport_ {};
	/// THE PARAMETER VALUES WAITING FOR THE NEXT BLOCK, and what the plugin did to its parameters in the last one: fixed arrays, so the audio thread allocates nothing.
	static constexpr size_t kEventCapacity = 64;
	std::array<clap_event_param_value, kEventCapacity> inEvents_ {};
	uint32_t eventsLastBlock_ = 0; ///< what the last `processStereo` handed the plugin
	size_t inCount_ = 0;
	std::array<clap_event_param_mod, kEventCapacity> modEvents_ {};
	size_t modCount_ = 0;
	/// The declared controls' events waiting (`guest/control_events.h`), room for a base and an offset for every control a declaration may have.
	union ControlEvent {
		optin_event_control_value value;
		optin_event_control_mod mod;
	};
	static constexpr size_t kControlEvents = 2 * kMaxDeclaredControls;
	std::array<ControlEvent, kControlEvents> controlEvents_ {};
	size_t controlCount_ = 0;
	/// The id the plugin was given for the control events' space, once it has asked (0: it has not).
	std::atomic<uint16_t> controlSpace_ { 0 };
	/// The MIDI-dialect half of `queueNote` (a port that reads no CLAP notes).
	bool queueMidiNote(const HostNote& n, bool end, uint32_t time, int16_t port) noexcept;
	/// **THE NOTES WAITING FOR THE NEXT BLOCK**, fixed like every list here, in the order queued (and by `queueNote` at offsets that never go back, which CLAP asks of an event list).
	/// The last `kNoteReserve` places are for note ends: a start or an expression stops being taken before them.
	static constexpr size_t kNoteCapacity = 256;
	static constexpr size_t kNoteReserve = 64;
	union NoteEvent {
		clap_event_note note;
		clap_event_note_expression expression;
		clap_event_midi midi; ///< the MIDI dialect: a port that reads no CLAP notes is handed note on and off as MIDI bytes
	};
	std::array<NoteEvent, kNoteCapacity> noteEvents_ {};
	size_t noteCount_ = 0;
	uint32_t noteLastOffset_ = 0;
	/// Whether the list the plugin is handed this call carries the notes: a `process` does, a parameter flush does not.
	bool notesInList_ = false;
	/// THE NOTES STARTED AND NOT ENDED, as the host's queue has gone: what an end is looked up against, and what `releaseNotes` ends.
	struct HeldNote {
		int32_t id;
		int16_t port;
		int16_t channel;
		int16_t key;
	};
	static constexpr size_t kHeldCapacity = 128;
	std::array<HeldNote, kHeldCapacity> held_ {};
	size_t heldCount_ = 0;
	std::atomic<uint32_t> heldShown_ { 0 }; ///< `heldCount_` as the message thread reads it
	uint32_t notesDropped_ = 0;
	bool takesNotes_ = false;
	bool hasAudioIn_ = true;
	/// THE PLUGIN'S FIRST CLAP-dialect NOTE INPUT: the host's port 0 is delivered there.
	uint16_t notePort_ = 0;
	/// WHICH DIALECT THAT PORT IS FED IN: CLAP's own note events wherever the port reads them (even when it also reads MIDI), and MIDI note on / note off only for a port that offers nothing else.
	bool noteMidi_ = false;
	/// **THE CONTROLLERS** (`HostNote::Kind::Midi`). `noteMidiToo_`: the chosen note port reads the MIDI dialect (whichever dialect the notes go in), so a controller goes as its own bytes.
	/// Otherwise channel pressure, poly pressure and pitch bend go as CLAP note expressions and the rest is dropped (`controllersDropped_`).
	bool noteMidiToo_ = false;
	uint32_t controllersDropped_ = 0;
	/// **WHAT THE PLUGIN WAS LEFT HOLDING**, one bit per MIDI channel of the note port: a sustain or sostenuto pedal down, a bend off centre, a channel pressure above 0. Every
	/// place the held notes are released also sends each its neutral value, once (`queueNeutrals`). Kept across a deactivation: the next activation sends them first.
	uint16_t sustainHeld_ = 0;
	uint16_t sostenutoHeld_ = 0;
	uint16_t bendHeld_ = 0;
	uint16_t pressureHeld_ = 0;
	/// THE SAME RECORD AS THE PLUGIN HAS HAD IT (taken after each block): a controller still waiting when the list is forgotten never reached it, so it is never let go.
	std::array<uint16_t, 4> heldDelivered_ {};
	void forgetWaitingHolds() noexcept;
	bool queueController(const HostNote& n, uint32_t time, int16_t port) noexcept;
	bool queueMidiExpression(const HostNote& n, uint32_t time, int16_t port) noexcept;
	void queueNeutrals(int16_t channel, uint32_t time) noexcept;
	void putMidi(uint32_t time, int16_t port, uint8_t status, uint8_t data1, uint8_t data2) noexcept;
	void putExpression(uint32_t time, int16_t port, int16_t channel, int16_t key, clap_note_expression id, double value) noexcept;
	std::array<GuestEvent, kEventCapacity> outEvents_ {};
	size_t outCount_ = 0;
	friend struct ClapEventLists;
	std::atomic<bool> restartRequested_ { false };
	std::atomic<bool> paramsRescanned_ { false };
	std::atomic<bool> valuesRescanned_ { false };
	/// WHAT THE DEVICE WAS LAST TOLD THE LATENCY IS (`latencySamples`): a `latency.changed` that names the same number asks for nothing, so a plugin that reports its
	/// latency again after the restart it caused does not start a restart loop.
	std::atomic<uint32_t> lastLatency_ { 0 };
	std::atomic<bool> callbackRequested_ { false };
	std::atomic<bool> dirtyRequested_ { false };
	HostRoads roads_ {};
	/// THE THREADS THE PLUGIN MAY ASK ABOUT (`thread-check`): the one that opened and activated it (and runs `onMainThread`), and the last that processed a block.
	std::atomic<uint64_t> mainThread_ { 0 };
	std::atomic<uint64_t> audioThread_ { 0 };
	/// True while the plugin's own `process` runs: a request for processing made from inside it is already being served.
	std::atomic<bool> inProcess_ { false };
	friend struct ClapHostExtensions;
	/// THE PARAM-MOD-DISPLAY TABLE THIS GUEST HANDS ITS PLUGIN (its context is `host_`), made at `open`.
	optin_host_param_mod_display modDisplayTable_ {};
	/// THE DECLARED-DISPLAY TABLE (a control declared by key), made at `open`.
	optin_host_declared_display declaredDisplayTable_ {};
	/// THE PLUGIN'S DECLARATION TABLE as found at `open` (null: it declares nothing), for the audio thread's read of its sources.
	const optin_plugin_declaration* declaration_ = nullptr;
	/// WHAT THIS HOST HONOURS OF A PLUGIN'S DECLARATION, made at `open`.
	optin_host_declaration declarationHostTable_ {};
	/// THE PLUGIN'S MOD-OUTPUTS TABLE (null: it publishes none), found at `open`; and the host's own table it may ask for.
	const optin_plugin_mod_outputs* modOutputs_ = nullptr;
	optin_host_mod_outputs modOutputsHostTable_ {};
};

} // namespace feathers::hosting