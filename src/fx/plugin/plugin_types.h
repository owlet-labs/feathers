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

#include "device/device.h"
#include "device/registry.h"
#include "hosting/hosted_plugin.h"
#include "hosting/plugin_directory.h"
#include "hosting/plugin_frame.h"

#include "fx/plugin/plugin_body.h"

#include <array>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

// PLUGIN — A THIRD-PARTY PLUGIN HOSTED AS A RACK DEVICE (first milestone). It loads the plugin file named by the
// environment variable `FEATHERS_GUEST_PATH`, takes the first plugin in it (or the one `FEATHERS_GUEST_ID` names), and passes the stereo signal through it.
// It has no parameters, no window and no stored state yet.
//
// IT TALKS TO `hosting::HostedPlugin` AND TO NOTHING OF ANY PLUGIN FORMAT, so a second format is a new class behind
// `hosting::openHostedPlugin` with this device untouched.
//
// WHERE EACH STEP RUNS: the file is opened, and the plugin created and ACTIVATED, in `AudioOps::prepare` (the engine
// calls it off the audio thread, in provisioning and in every re-prepare); it is deactivated and destroyed in
// `destruct`, which also never runs on the audio thread. `processStereo` only forwards the block.
//
// A MISSING OR FAILING PLUGIN PASSES THE SIGNAL THROUGH DRY: an unset variable, a file that will not load, a plugin
// that refuses to activate or that refuses a block all leave the buffers as they arrived, and `statusForTest` says why.
//
// NOT OFFERED IN ANY ADD MENU (`device::unlistedInAddMenus`): with the variable unset it does nothing, and a control
// that does nothing is not offered. It is reached by a patch that names it, or by a test.

namespace feathers::fx::plugin {

inline constexpr const char* kPathVariable = "FEATHERS_GUEST_PATH";

/// WHICH PLUGIN OF THAT FILE, by its CLAP id, when a file holds several. Unset takes the first; an id the file does not offer leaves the
/// device dry with the reason. A saved body's own id wins over it (a patch names its plugin; the environment names the file).
inline constexpr const char* kIdVariable = "FEATHERS_GUEST_ID";

/// **MAY AN ENVIRONMENT VARIABLE NAME THE PLUGIN FILE?** A diagnostic build says yes (`FEATHERS_GUEST_PATH`, `FEATHERS_GUEST_ID`), a release build no: its device loads only from
/// a file a scan found. A test sets it either way (the identity cases turn it off).
[[nodiscard]] bool envOverrideAllowed() noexcept;
void setEnvOverrideAllowed(bool allowed) noexcept;

/// THE FORMAT A BODY NAMES FOR A CLAP PLUGIN.
inline constexpr const char* kFormatClap = "clap";


// THE BANK: `kBankSize` (16) controls the user binds to the plugin's own parameters, plus one control, `bound`, that says how many are bound.
// Control `k` of the bank is parameter `1 + k` of this device (`kFirstBank`). Each is 0..1 and drives its bound parameter linearly over the
// parameter's own range (a stepped parameter rounds). WHICH PARAMETER A CONTROL DRIVES is not in the row: it is the device's body, so the
// row holds only what each control is set to. `bound` is a MIRROR of the body's binding count (written by the device's `service` beat, never by a hand),
// hidden everywhere; a bank control past it is hidden too, because a control bound to nothing changes no sound (the honesty rule).

inline constexpr size_t kBoundControl = 0;
inline constexpr size_t kFirstBank = 1;
/// The control after the bank: a MIRROR, a bit per bank control that is bound to a parameter the plugin lets a host modulate (hidden like `bound`).
inline constexpr size_t kModMaskControl = kFirstBank + kBankSize;
/// The last control: the device's ENABLE (a bypass: off, the signal passes dry and the plugin is not run), declared as every audio device's is, so the lane's head draws its switch.
inline constexpr size_t kEnableControl = kModMaskControl + 1;

namespace detail {
inline constexpr const char* kKeys[] = { "bound", "a01", "a02", "a03", "a04", "a05", "a06", "a07", "a08",
	                                     "a09", "a10", "a11", "a12", "a13", "a14", "a15", "a16", "modmask", "enabled" };
inline constexpr const char* kNames[] = { "Plugin Bound", "Plugin A01", "Plugin A02", "Plugin A03", "Plugin A04",
	                                      "Plugin A05", "Plugin A06", "Plugin A07", "Plugin A08", "Plugin A09",
	                                      "Plugin A10", "Plugin A11", "Plugin A12", "Plugin A13", "Plugin A14",
	                                      "Plugin A15", "Plugin A16", "Plugin Modulatable", "Plugin Enabled" };
inline constexpr const char* kShortNames[] = { nullptr, "A01", "A02", "A03", "A04", "A05", "A06", "A07", "A08",
	                                           "A09", "A10", "A11", "A12", "A13", "A14", "A15", "A16", nullptr, nullptr };
inline constexpr const char* kOffOnNames[] = { "Off", "On" };

constexpr std::array<device::ParamDesc, kBankSize + 3> makeParams() {
	std::array<device::ParamDesc, kBankSize + 3> p {};
	// BOUND: a stepped count, not modulatable, no host slot, and hidden by a gate that is never open (a control whose gate is itself, with an empty mask).
	p[0] = device::ParamDesc { .key = kKeys[0], .name = kNames[0], .min = 0.0, .max = static_cast<double>(kBankSize), .def = 0.0,
		                       .stepped = true, .unit = device::Unit::Number, .names = {}, .modulatable = false,
		                       .tooltip = "How many of the controls are bound to a parameter of the plugin (kept by the device)",
		                       .gateControl = 0, .gateMask = 0, .hostSlot = false, .derived = true };
	for (size_t k = 0; k < kBankSize; ++k) {
		// RELEVANT WHILE `bound` > k: bits k+1 .. 16 of the gate's value mask.
		const uint32_t mask = static_cast<uint32_t>(((uint64_t { 1 } << (kBankSize + 1)) - 1) & ~((uint64_t { 1 } << (k + 1)) - 1));
		p[k + 1] = device::ParamDesc { .key = kKeys[k + 1], .name = kNames[k + 1], .min = 0.0, .max = 1.0, .def = 0.0,
			                           .stepped = false, .unit = device::Unit::Number, .names = {}, .modulatable = true,
			                           .tooltip = "A parameter of the hosted plugin, bound by touching it in the plugin's own window",
			                           .gateControl = 0, .gateMask = mask, .shortName = kShortNames[k + 1] };
	}
	p[kBankSize + 1] = device::ParamDesc { .key = kKeys[kBankSize + 1], .name = kNames[kBankSize + 1], .min = 0.0, .max = 65535.0, .def = 0.0,
		                                   .stepped = true, .unit = device::Unit::Number, .names = {}, .modulatable = false,
		                                   .tooltip = "Which bound controls the plugin lets a host modulate (kept by the device)",
		                                   .gateControl = 0, .gateMask = 0, .hostSlot = false, .derived = true };
	p[kBankSize + 2] = device::ParamDesc { .key = kKeys[kBankSize + 2], .name = kNames[kBankSize + 2], .min = 0.0, .max = 1.0, .def = 1.0,
		                                   .stepped = true, .unit = device::Unit::Choice, .names = kOffOnNames, .modulatable = true,
		                                   .tooltip = "Whether the hosted plugin runs (off: the signal passes dry and the plugin is not run)" };
	return p;
}

constexpr std::array<uint8_t, kBankSize> makeFace() {
	std::array<uint8_t, kBankSize> f {};
	for (size_t k = 0; k < kBankSize; ++k) {
		f[k] = static_cast<uint8_t>(k + 1);
	}
	return f;
}
} // namespace detail

inline constexpr std::array<device::ParamDesc, kBankSize + 3> kParamDescs = detail::makeParams();
inline constexpr std::array<uint8_t, kBankSize> kFaceOrder = detail::makeFace();

inline constexpr const char* kTags[] = { "utility", "fx" };

inline constexpr device::Traits kTraits {
	.tag = "plugin",
	.name = "Plugin",
	.hasCard = false,
	.hasExpanded = false,
	.perVoiceControl = -1,
	.enableControl = static_cast<int>(kEnableControl),
	.faceOrder = kFaceOrder,
	.tags = kTags,
};

extern const device::AudioOps kAudioOps;
extern const device::BodyOps kBodyOps;

/// TEST ONLY — what the device made of its plugin.
struct Status {
	/// A plugin is loaded and active.
	bool active = false;
	/// The body names a plugin that could not be loaded: the device is a placeholder (dry), its body kept as it was.
	bool missing = false;
	/// The plugin loaded but refused the state its body carries.
	bool stateRefused = false;
	/// How many bank controls are bound.
	size_t boundCount = 0;
	/// Why not, when it is not: empty while active.
	std::string_view error;
};
[[nodiscard]] Status statusForTest(const void* storage);

/// **BINDING IS IMPLICIT** (message thread, on the instance's storage as the host files it). The card lists every parameter of the plugin; the user never manages
/// the bank. A parameter takes a bank control only when something is to stand on it (a route, a host pin) — `acquireControl` — and one control per parameter. With no
/// unused control left, one that nothing stands on is given to the new parameter; with all sixteen in use nothing is bound and the face says so.

/// ONE PARAMETER AS THE CARD LISTS IT: the plugin's automatable ones it does not hide, in its order.
struct ParamRow {
	uint32_t id = 0;
	std::string name;
	double min = 0.0;
	double max = 1.0;
	bool stepped = false;
	/// A route may stand on it: as the plugin's own offset where it lets a host modulate it, else by its value (base plus offset).
	bool modulatable = false;
	/// A ROUTE STANDS ON A PARAMETER THAT TAKES NONE ANY MORE (the plugin took it away, or stopped it being automated): the route is kept and sends nothing.
	bool unavailable = false;
};
[[nodiscard]] size_t paramCount(const void* storage);
/// Row `index` of the list, or null past its end.
[[nodiscard]] const ParamRow* paramRow(const void* storage, size_t index);
/// A count that moves whenever the list was read again (another plugin, a rescan).
[[nodiscard]] uint32_t listGeneration(const void* storage);
/// The bank control that drives parameter `id`, or -1.
[[nodiscard]] int controlOf(const void* storage, uint32_t id);
/// THE CONTROL FOR PARAMETER `id`, taken now if it has none: -1 when all sixteen are in use (the face then says so) or the plugin has no such parameter.
int acquireControl(void* storage, uint32_t id);
/// THE PARAMETER'S VALUE in the plugin's units (a write still on its way to the plugin is answered as written), and the plugin's words for a value.
[[nodiscard]] double paramValueOf(void* storage, uint32_t id);
[[nodiscard]] std::string paramTextOf(void* storage, uint32_t id, double value);
/// SET A PARAMETER NOTHING STANDS ON, directly, in the plugin's units: handed to the plugin with its next block or flush.
void setParamValue(void* storage, uint32_t id, double value);
/// A HAND ON PARAMETER `id` IN THE CARD'S LIST: it is the last touched, as one moved in the plugin's editor is.
void noteTouched(void* storage, uint32_t id);
/// **A MODULATION ASSIGN RUNNING IN AN EDITOR**, held for as long as what is returned lives: the frame around the plugin's editor glows while any hold stands (an
/// Escape in that frame puts the glow out). Dropping the hold calls nothing of the host's, and is safe after the device has gone.
[[nodiscard]] std::shared_ptr<void> holdAssign(void* storage);
/// TEST ONLY — Escape, as the frame around the editor hands it on.
void pressEscapeForTest(void* storage);
/// WHAT STANDS ON BANK CONTROL `bankControl` OUTSIDE ITS ROW (`device::kControlRouted` and the host-slot bits), as the host answers it.
[[nodiscard]] uint32_t useOfControl(const void* storage, size_t bankControl);

/// THE BINDING OF BANK CONTROL `bankControl` (its parameter id, name and range), false when unbound.
[[nodiscard]] bool bindingOf(const void* storage, size_t bankControl, Binding* out);

/// **THE PLUGIN'S OWN EDITOR, FOR THE CARD** (message thread, on the instance's storage as the host files it). `available` is false for a plugin with no editor, and the card then
/// shows no button (hidden, not greyed). `floatingOnly` is a plugin whose editor is a window of its own that cannot sit in ours. `note` says why an open failed, or what the
/// editor is, in words for the status line.
struct EditorInfo {
	bool available = false;
	bool open = false;
	bool floatingOnly = false;
	std::string note;
};
[[nodiscard]] EditorInfo editorInfo(const void* storage);
/// OPEN THE EDITOR in our frame, above the host's window `transientFor` (a native id; 0 for none) at `scale`; true when it is open (or already was).
bool openEditor(void* storage, uint64_t transientFor, double scale, const hosting::PluginFrameMaker& maker = {});
/// THE HOST'S SCALE CHANGED with the editor open (a zoom, another monitor): the frame and the plugin follow.
void setEditorScale(void* storage, double scale);
/// CLOSE IT (the plugin's window first, then ours). Safe when none is open.
void closeEditor(void* storage);
/// THE ASSIGN GLOW'S COLOUR (0xRRGGBB): the card sets the host's own mapping colour; the frame wears it while a modulation assign runs.

/// **WHAT THE CARD SHOWS OF THE DEVICE**, read from the instance on the message thread: the plugin's own name, one line of status (missing, no editor, floating only, a full
/// bank), how many controls are bound with each one's parameter name, and the parameter last touched.
struct FaceInfo {
	std::string name;
	std::string status;
	/// Why a blocklisted plugin is not loaded and where to clear it; empty otherwise.
	std::string notice;
	bool missing = false;
	size_t bound = 0;
	std::vector<std::string> boundNames;
	/// The parameter last touched, in the plugin's editor or in the list (-1: none yet), and a count that moves with every touch.
	int64_t lastTouched = -1;
	uint32_t touches = 0;
	/// How many times a control was asked for with all sixteen in use, and how many times Escape was pressed in the editor's frame.
	uint32_t refusals = 0;
	uint32_t escapes = 0;
};

/// WHAT THE FACE SAYS WHEN A TOUCH FINDS NO CONTROL TO GIVE.
inline constexpr const char* kBankFullMessage = "16 plugin parameters in use: remove a route or a host pin to use another";
[[nodiscard]] FaceInfo faceInfo(const void* storage);
void setEditorGlowColor(void* storage, uint32_t rgb);
/// TEST ONLY — the frame around the open editor, or null.
[[nodiscard]] const hosting::PluginFrame* frameForTest(const void* storage);

/// TEST ONLY — the loaded plugin (null when there is none), for a test that knows its format and reads a probe's counts.
[[nodiscard]] const hosting::HostedPlugin* hostedForTest(const void* storage);

inline constexpr device::Descriptor kDescriptor {
	.traits = kTraits,
	.params = kParamDescs,
	.outputs = {},
	.audio = &kAudioOps,
	// THE BODY: which plugin, where from, and what it saved (plugin_body.h).
	.body = &kBodyOps,
	.category = device::Category::Utility,
};

} // namespace feathers::fx::plugin
