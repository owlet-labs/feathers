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

#include <memory>
#include <string>
#include <vector>

// A SPIKE: THE SECOND IMPLEMENTATION OF THE HostedPlugin SEAM, FOR A VST3 PLUGIN (a stereo effect, on Linux). Nothing outside this file and its test knows it exists:
// `openHostedPlugin` still answers CLAP only, and the rack device is untouched. What it proves is in tests/test_vst3_guest.cpp; what it leaves out is listed under
// "NOT IN THIS STAGE" in vst3_guest.cpp.
//
// THE VALUE ROAD, AS VST3 HAS IT: every parameter is a NORMALISED 0..1 value (`ParamInfo` here reports min 0, max 1, and `stepped` from the plugin's step count); the
// plugin's own units and words come only from its controller (`valueText`). There is no non-destructive modulation (`nonDestructiveMod()` is false).
//
// THREADS: `open`, `activate`, `deactivate`, the state calls, `params`, `paramValue`, `valueText` and destruction are MESSAGE THREAD (a third-party plugin initialises
// there). `queueParamValue`, `processStereo`, `takeEvents` and `flushParams` are the audio thread's and allocate nothing after `activate`.

namespace feathers::hosting {

/// ONE CLASS A VST3 FILE'S FACTORY OFFERS.
struct Vst3ClassInfo {
	/// The class id as 32 hex digits (the plugin's identity within its file, what a saved body names).
	std::string classId;
	std::string name;
	/// "Audio Module Class" for a processor; other categories (the controller class) are listed too.
	std::string category;
	/// The sub-categories joined by "|" ("Fx|Reverb", "Instrument|Synth").
	std::string subCategories;
	std::string vendor;
	[[nodiscard]] bool isAudioModule() const { return category == "Audio Module Class"; }
	[[nodiscard]] bool isEffect() const { return isAudioModule() && subCategories.rfind("Fx", 0) == 0; }
};

struct Vst3BundleInfo {
	std::string vendor;
	std::vector<Vst3ClassInfo> classes;
};

/// **WHAT THE FILE AT `path` OFFERS** (a `.vst3` bundle directory): its factory's classes. The file is loaded (its entry point runs, on the calling thread: message thread) and stays mapped.
[[nodiscard]] bool scanVst3Bundle(const std::string& path, Vst3BundleInfo* out, std::string* error);

/// **A VST3 PLUGIN BEHIND THE SEAM.** Make one with `openVst3Plugin`.
class Vst3Guest final : public HostedPlugin {
public:
	~Vst3Guest() override;
	Vst3Guest(const Vst3Guest&) = delete;
	Vst3Guest& operator=(const Vst3Guest&) = delete;

	// The extras a test (and the device, in time) wants beyond the seam. MESSAGE THREAD.
	/// SET A PARAMETER ON THE CONTROLLER (its display value), as a host does beside the value it queues for the processor. Normalised.
	bool setControllerValue(uint32_t id, double normalised);
	/// HOW A CHANGED VALUE REACHES THE PROCESSOR: 1 (the default) is one point at the start of the block, as the CLAP guest does; N (2..8) is N linear steps across the block ending at the new value, for a plugin that does not smooth a stepped
	/// parameter itself. Set before processing starts (not synchronised with it).
	void setRampPoints(int points);
	/// THE HOST'S \`IComponentHandler\` AS THE PLUGIN HOLDS IT, with one more reference for the caller to release (\`FUnknown::release\`): for a test of what a plugin that outlives its guest may still call. Returns a bare pointer, no SDK type.
	[[nodiscard]] void* handlerForTest() const;
	/// WHAT THE PLUGIN'S CONTROLLER HAS DONE TO ITS HOST (`IComponentHandler`) since last asked: edits are also forwarded to the processor on the next block or flush.
	struct HandlerCounts {
		uint32_t begins = 0, performs = 0, ends = 0, restarts = 0;
		int32_t lastRestartFlags = 0;
	};
	[[nodiscard]] HandlerCounts handlerCounts() const;
	/// Whether the main buses are the stereo pair, and how many channels the main input and output have (1 or 2), as the plugin accepted them at activate.
	[[nodiscard]] bool stereoAccepted() const;
	[[nodiscard]] int channels(bool input) const;
	/// Whether the plugin is one object that is both processor and controller (what nih-plug and the clap-wrapper build).
	[[nodiscard]] bool isSingleComponent() const;

	// --- HostedPlugin
	bool activate(double sampleRate, int maxFrames) override;
	void deactivate() override;
	[[nodiscard]] const std::string& format() const override;
	[[nodiscard]] const std::string& pluginId() const override;
	[[nodiscard]] const std::string& path() const override;
	[[nodiscard]] const std::string& displayName() const override;
	[[nodiscard]] bool saveState(std::vector<uint8_t>& out) override;
	[[nodiscard]] bool loadState(const uint8_t* data, size_t bytes) override;
	[[nodiscard]] std::vector<ParamInfo> params() override;
	[[nodiscard]] bool valueText(uint32_t id, double value, std::string* out) override;
	[[nodiscard]] bool paramInfo(uint32_t id, ParamInfo* out) override;
	[[nodiscard]] bool paramValue(uint32_t id, double* out) override;
	void queueParamValue(uint32_t id, double value) override;
	[[nodiscard]] bool nonDestructiveMod() const override { return false; }
	void queueParamMod(uint32_t id, double amount) override;
	void setParamIndication(uint32_t id, bool mapped, bool modulated, const char* label) override;
	[[nodiscard]] size_t takeEvents(GuestEvent* out, size_t capacity) override;
	[[nodiscard]] GuiKind guiKind() override;
	[[nodiscard]] bool guiOpen(uint64_t parent, double scale, uint32_t* width, uint32_t* height) override;
	[[nodiscard]] bool guiOpenFloating(uint64_t transientFor, double scale) override;
	[[nodiscard]] bool guiOpen() const override;
	[[nodiscard]] bool guiCanResize() override;
	[[nodiscard]] bool guiSetSize(uint32_t* width, uint32_t* height) override;
	[[nodiscard]] bool guiRescale(double scale, uint32_t* width, uint32_t* height) override;
	void guiFrameSized(uint32_t width, uint32_t height) override;
	void guiShow() override;
	void guiHide() override;
	void guiClose() override;
	void onMainThread() override;
	void onTimer(uint32_t timerId) override;
	void onFd(int fd, uint32_t flags) override;
	void setTransport(const HostTransport& transport) override;
	[[nodiscard]] uint32_t latencySamples() override;
	[[nodiscard]] bool tailSamples(uint32_t* out) override;
	[[nodiscard]] bool paramsRescanPending(bool* values) const noexcept override;
	[[nodiscard]] bool declaration(Declaration* out, std::string* why, std::vector<uint32_t>* at = nullptr) override;
	[[nodiscard]] bool queueControlValue(uint32_t control, double value) override;
	[[nodiscard]] bool queueControlMod(uint32_t control, double left, double right) override;
	void paramsRescanHandled() override;
	bool processStereo(float* left, float* right, int frames) override;
	[[nodiscard]] uint32_t eventsInLastBlock() const noexcept override;
	void flushParams() override;
	void resetPlugin() override;
	// NOTES: an instrument's (or an effect's) event input bus. The host's terms are turned into VST3's (see queueNote).
	[[nodiscard]] bool takesNotes() const noexcept override;
	// CONTROLLERS: CC, channel pressure, pitch bend and program change go to the parameters the plugin's IMidiMapping names, as points at the event's offset; polyphonic pressure is VST3's own event.
	[[nodiscard]] bool takesControllers() const noexcept override;
	[[nodiscard]] bool isInstrumentClass() const noexcept override;
	[[nodiscard]] bool hasAudioInput() const noexcept override;
	bool queueNote(const HostNote& note) noexcept override;
	[[nodiscard]] uint32_t heldNotes() const noexcept override;
	[[nodiscard]] bool pedalsHeld() const noexcept override;
	[[nodiscard]] uint32_t heldNotesShown() const noexcept override;
	void releaseNotes() noexcept override;
	[[nodiscard]] uint32_t notesDropped() const noexcept override;

	struct Impl;

private:
	friend OpenResult openVst3Plugin(const std::string&, const std::string&, const HostRoads&);
	Vst3Guest();
	std::unique_ptr<Impl> d_;
};

/// **OPEN THE VST3 PLUGIN `classId`** (32 hex digits; empty: the first audio effect, else the first audio module) FROM THE BUNDLE AT `path`. Created and initialised (the component, its controller,
/// the connection between them, the host's component handler), not active. Message thread.
[[nodiscard]] OpenResult openVst3Plugin(const std::string& path, const std::string& classId = {}, const HostRoads& roads = {});

} // namespace feathers::hosting
