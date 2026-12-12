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
#include <functional>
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
inline constexpr const char* kFormatVst3 = "vst3";


// THE BANK: `kBankSize` controls, each standing for one of the plugin's parameters, plus one control, `bound`, that says how many are bound. Control `k`
// of the bank is parameter `1 + k` of this device (`kFirstBank`). Each is 0..1 and drives its bound parameter linearly over the parameter's own range
// (a stepped parameter rounds). WHICH PARAMETER A CONTROL DRIVES is not in the row: it is the device's body, so the row holds only what each control is set
// to. EVERY PARAMETER IS GIVEN A CONTROL as the plugin arrives, in its own order, while there are controls; such a control RESTS (it mirrors the plugin and
// drives nothing) until a hand, a route or a host pin takes it. `bound` is a MIRROR of the body's binding count (written by the device's `service` beat,
// never by a hand), hidden everywhere; a bank control past it is hidden too, because a control bound to nothing changes no sound (the honesty rule).

inline constexpr size_t kBoundControl = 0;
inline constexpr size_t kFirstBank = 1;
/// THE MASKS after the bank: MIRRORS, a bit per bank control that is bound to a parameter a route may reach (hidden like `bound`). The first,
/// `modmask`, holds controls 0..15, as saved patches know it; each of the rest holds the next 24, which a field's number holds exactly.
inline constexpr size_t kFirstMaskBits = 16;
inline constexpr size_t kMaskBits = 24;
inline constexpr size_t kMaskControls = 1 + (kBankSize - kFirstMaskBits + kMaskBits - 1) / kMaskBits;
inline constexpr size_t kModMaskControl = kFirstBank + kBankSize;
/// Which mask bank control `k`'s bit is in (0: `modmask`), and where in it.
[[nodiscard]] constexpr size_t maskOf(size_t k) { return k < kFirstMaskBits ? 0 : 1 + (k - kFirstMaskBits) / kMaskBits; }
[[nodiscard]] constexpr unsigned maskBitOf(size_t k) { return static_cast<unsigned>(k < kFirstMaskBits ? k : (k - kFirstMaskBits) % kMaskBits); }
/// The last control: the device's ENABLE (a bypass: off, the signal passes dry and the plugin is not run), declared as every audio device's is, so the lane's head draws its switch.
inline constexpr size_t kEnableControl = kModMaskControl + kMaskControls;
/// The controls on a compact face.
inline constexpr size_t kFaceControls = 16;

// THE EXPORT BANK (the draft mod-outputs extension, `guest/mod_outputs.h`): `kExportCount` (16) sources the device publishes, `e01`..`e16`, each bound in the body
// to one of the plugin's declared modulation outputs by that output's stable id, prefilled in the plugin's own order. Each export has two hidden MIRRORS in the
// row (written by the device's beat, never by a hand): ON, whether it is bound to an output the running plugin has (an export that is not publishes its rest
// value, `SourceDesc::enableControl`), and BIPOLAR, the output's declared polarity (`SourceDesc::bipolarControl`). An export that is not ON is not shown on any
// card (`cardHidden`, and the card shows only the ON ones), so nothing offers it as a source.
inline constexpr size_t kExportCount = 16;
inline constexpr size_t kFirstExportControl = kEnableControl + 1;
[[nodiscard]] constexpr size_t exportOnControl(size_t k) { return kFirstExportControl + 2 * k; }
[[nodiscard]] constexpr size_t exportBipolarControl(size_t k) { return kFirstExportControl + 2 * k + 1; }
/// AFTER THEM, a third mirror per export: STEREO, whether its output is a left and right pair, which is what makes the source one (`SourceDesc::pairWhile`).
inline constexpr size_t kFirstStereoControl = kFirstExportControl + 2 * kExportCount;
[[nodiscard]] constexpr size_t exportStereoControl(size_t k) { return kFirstStereoControl + k; }
inline constexpr size_t kParamCount = kFirstStereoControl + kExportCount;

namespace detail {
/// A key or a name made of words and a number, held here so that a descriptor may point at it.
struct Word {
	char text[24] {};
};
/// `lead`, then `n` in at least `width` digits, then nothing.
[[nodiscard]] constexpr Word numbered(const char* lead, size_t n, size_t width) {
	Word w {};
	size_t at = 0;
	for (; lead[at] != 0; ++at) {
		w.text[at] = lead[at];
	}
	size_t digits = 1;
	for (size_t rest = n; rest >= 10; rest /= 10) {
		++digits;
	}
	digits = digits < width ? width : digits;
	for (size_t i = digits; i-- > 0; n /= 10) {
		w.text[at + i] = static_cast<char>('0' + n % 10);
	}
	return w;
}
template <size_t N>
[[nodiscard]] constexpr std::array<Word, N> numberedRun(const char* lead, size_t first, size_t width) {
	std::array<Word, N> run {};
	for (size_t i = 0; i < N; ++i) {
		run[i] = numbered(lead, first + i, width);
	}
	return run;
}
inline constexpr std::array<Word, kBankSize> kRowKeys = numberedRun<kBankSize>("a", 1, 2);
inline constexpr std::array<Word, kBankSize> kRowNames = numberedRun<kBankSize>("Plugin A", 1, 2);
inline constexpr std::array<Word, kBankSize> kRowShortNames = numberedRun<kBankSize>("A", 1, 2);
inline constexpr std::array<Word, kMaskControls - 1> kMaskKeys = numberedRun<kMaskControls - 1>("modmask", 2, 1);
inline constexpr std::array<Word, kMaskControls - 1> kMaskNames = numberedRun<kMaskControls - 1>("Plugin Modulatable ", 2, 1);
inline constexpr const char* kOffOnNames[] = { "Off", "On" };
inline constexpr const char* kExportStereoKeys[] = { "e01_st", "e02_st", "e03_st", "e04_st", "e05_st", "e06_st", "e07_st", "e08_st",
	                                                 "e09_st", "e10_st", "e11_st", "e12_st", "e13_st", "e14_st", "e15_st", "e16_st" };
inline constexpr const char* kExportStereoNames[] = { "Plugin E01 Stereo", "Plugin E02 Stereo", "Plugin E03 Stereo", "Plugin E04 Stereo",
	                                                  "Plugin E05 Stereo", "Plugin E06 Stereo", "Plugin E07 Stereo", "Plugin E08 Stereo",
	                                                  "Plugin E09 Stereo", "Plugin E10 Stereo", "Plugin E11 Stereo", "Plugin E12 Stereo",
	                                                  "Plugin E13 Stereo", "Plugin E14 Stereo", "Plugin E15 Stereo", "Plugin E16 Stereo" };
inline constexpr const char* kExportKeys[] = { "e01", "e02", "e03", "e04", "e05", "e06", "e07", "e08",
	                                           "e09", "e10", "e11", "e12", "e13", "e14", "e15", "e16" };
inline constexpr const char* kExportNames[] = { "Plugin E01", "Plugin E02", "Plugin E03", "Plugin E04", "Plugin E05", "Plugin E06",
	                                            "Plugin E07", "Plugin E08", "Plugin E09", "Plugin E10", "Plugin E11", "Plugin E12",
	                                            "Plugin E13", "Plugin E14", "Plugin E15", "Plugin E16" };
inline constexpr const char* kExportShort[] = { "E01", "E02", "E03", "E04", "E05", "E06", "E07", "E08",
	                                            "E09", "E10", "E11", "E12", "E13", "E14", "E15", "E16" };
inline constexpr const char* kExportOnKeys[] = { "e01_on", "e02_on", "e03_on", "e04_on", "e05_on", "e06_on", "e07_on", "e08_on",
	                                             "e09_on", "e10_on", "e11_on", "e12_on", "e13_on", "e14_on", "e15_on", "e16_on" };
inline constexpr const char* kExportBiKeys[] = { "e01_bi", "e02_bi", "e03_bi", "e04_bi", "e05_bi", "e06_bi", "e07_bi", "e08_bi",
	                                             "e09_bi", "e10_bi", "e11_bi", "e12_bi", "e13_bi", "e14_bi", "e15_bi", "e16_bi" };
inline constexpr const char* kExportOnNames[] = { "Plugin E01 Bound", "Plugin E02 Bound", "Plugin E03 Bound", "Plugin E04 Bound",
	                                              "Plugin E05 Bound", "Plugin E06 Bound", "Plugin E07 Bound", "Plugin E08 Bound",
	                                              "Plugin E09 Bound", "Plugin E10 Bound", "Plugin E11 Bound", "Plugin E12 Bound",
	                                              "Plugin E13 Bound", "Plugin E14 Bound", "Plugin E15 Bound", "Plugin E16 Bound" };
inline constexpr const char* kExportBiNames[] = { "Plugin E01 Bipolar", "Plugin E02 Bipolar", "Plugin E03 Bipolar", "Plugin E04 Bipolar",
	                                              "Plugin E05 Bipolar", "Plugin E06 Bipolar", "Plugin E07 Bipolar", "Plugin E08 Bipolar",
	                                              "Plugin E09 Bipolar", "Plugin E10 Bipolar", "Plugin E11 Bipolar", "Plugin E12 Bipolar",
	                                              "Plugin E13 Bipolar", "Plugin E14 Bipolar", "Plugin E15 Bipolar", "Plugin E16 Bipolar" };

constexpr std::array<device::ParamDesc, kParamCount> makeParams() {
	std::array<device::ParamDesc, kParamCount> p {};
	// BOUND: a stepped count, not modulatable, no host slot, and hidden by a gate that is never open (above a count it never passes).
	constexpr int32_t kNever = static_cast<int32_t>(kBankSize);
	p[kBoundControl] = device::ParamDesc { .key = "bound", .name = "Plugin Bound", .min = 0.0, .max = static_cast<double>(kBankSize), .def = 0.0,
		                                   .stepped = true, .unit = device::Unit::Number, .names = {}, .modulatable = false,
		                                   .tooltip = "How many of the controls are bound to a parameter of the plugin (kept by the device)",
		                                   .gateControl = kBoundControl, .gateMask = 0, .hostSlot = false, .derived = true, .gateFloor = kNever };
	for (size_t k = 0; k < kBankSize; ++k) {
		// RELEVANT WHILE `bound` IS ABOVE `k`.
		p[kFirstBank + k] = device::ParamDesc { .key = kRowKeys[k].text, .name = kRowNames[k].text, .min = 0.0, .max = 1.0, .def = 0.0,
			                                    .stepped = false, .unit = device::Unit::Number, .names = {}, .modulatable = true,
			                                    .tooltip = "A parameter of the hosted plugin",
			                                    .gateControl = kBoundControl, .gateMask = 0, .shortName = kRowShortNames[k].text,
			                                    .gateFloor = static_cast<int32_t>(k) };
	}
	for (size_t m = 0; m < kMaskControls; ++m) {
		p[kModMaskControl + m] = device::ParamDesc { .key = m == 0 ? "modmask" : kMaskKeys[m - 1].text,
			                                         .name = m == 0 ? "Plugin Modulatable" : kMaskNames[m - 1].text, .min = 0.0,
			                                         .max = static_cast<double>((1u << (m == 0 ? kFirstMaskBits : kMaskBits)) - 1u), .def = 0.0,
			                                         .stepped = true, .unit = device::Unit::Number, .names = {}, .modulatable = false,
			                                         .tooltip = "Which bound controls the plugin lets a host modulate (kept by the device)",
			                                         .gateControl = kBoundControl, .gateMask = 0, .hostSlot = false, .derived = true, .gateFloor = kNever };
	}
	p[kEnableControl] = device::ParamDesc { .key = "enabled", .name = "Plugin Enabled", .min = 0.0, .max = 1.0, .def = 1.0,
		                                    .stepped = true, .unit = device::Unit::Choice, .names = kOffOnNames, .modulatable = true,
		                                    .tooltip = "Whether the hosted plugin runs (off: the signal passes dry and the plugin is not run)" };
	for (size_t k = 0; k < kExportCount; ++k) {
		p[exportOnControl(k)] = device::ParamDesc { .key = kExportOnKeys[k], .name = kExportOnNames[k], .min = 0.0, .max = 1.0, .def = 0.0,
			                                        .stepped = true, .unit = device::Unit::Number, .names = {}, .modulatable = false,
			                                        .tooltip = "Whether this export is bound to an output the plugin has (kept by the device)",
			                                        .gateControl = 0, .gateMask = 0, .hostSlot = false, .derived = true };
		p[exportBipolarControl(k)] = device::ParamDesc { .key = kExportBiKeys[k], .name = kExportBiNames[k], .min = 0.0, .max = 1.0, .def = 0.0,
			                                             .stepped = true, .unit = device::Unit::Number, .names = {}, .modulatable = false,
			                                             .tooltip = "Whether this export's output swings both ways (kept by the device)",
			                                             .gateControl = 0, .gateMask = 0, .hostSlot = false, .derived = true };
		p[exportStereoControl(k)] = device::ParamDesc { .key = kExportStereoKeys[k], .name = kExportStereoNames[k], .min = 0.0, .max = 1.0, .def = 0.0,
			                                            .stepped = true, .unit = device::Unit::Number, .names = {}, .modulatable = false,
			                                            .tooltip = "Whether this export's output has a left and a right (kept by the device)",
			                                            .gateControl = 0, .gateMask = 0, .hostSlot = false, .derived = true };
	}
	return p;
}

constexpr std::array<device::SourceDesc, kExportCount> makeOutputs() {
	std::array<device::SourceDesc, kExportCount> o {};
	for (size_t k = 0; k < kExportCount; ++k) {
		o[k] = device::SourceDesc { .key = kExportKeys[k], .name = kExportNames[k], .bipolar = true,
			                        .bipolarControl = static_cast<int>(exportBipolarControl(k)), .pairWhile = static_cast<int>(exportStereoControl(k)),
			                        .cardHidden = true, .shortName = kExportShort[k], .enableControl = static_cast<int>(exportOnControl(k)) };
	}
	return o;
}

constexpr std::array<uint8_t, kFaceControls> makeFace() {
	std::array<uint8_t, kFaceControls> f {};
	for (size_t k = 0; k < kFaceControls; ++k) {
		f[k] = static_cast<uint8_t>(kFirstBank + k);
	}
	return f;
}
} // namespace detail

inline constexpr std::array<device::ParamDesc, kParamCount> kParamDescs = detail::makeParams();
inline constexpr std::array<device::SourceDesc, kExportCount> kExportOutputs = detail::makeOutputs();
inline constexpr std::array<uint8_t, kFaceControls> kFaceOrder = detail::makeFace();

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
	// THE EXPORTS COME FROM THE PLUGIN'S PROCESS CALLS: in the modulator strip, where only the mod road runs, they would never move.
	.outputsFromAudio = true,
};

extern const device::AudioOps kAudioOps;
extern const device::BodyOps kBodyOps;
/// THE EXPORTS' MOD ROAD, over the same object: each export's value is the plugin's output as it stood after its last process call, so a destination reads it
/// one tick later, as it reads our own modulators.
extern const device::ModOps kModOps;
extern const device::NoteOps kNoteOps;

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
/// the bank. Parameters are given bank controls as the plugin arrives, one each, and those rest (see THE BANK). A parameter past the bank's size takes one
/// when something is to stand on it (a hand, a route, a host pin) — `acquireControl`: one nothing stands on, a resting one first; with every control in
/// use nothing is bound and the face says so.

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
/// The bank control that drives parameter `id`, or -1: a resting one drives nothing yet and is not answered.
[[nodiscard]] int controlOf(const void* storage, uint32_t id);
/// THE CONTROL FOR PARAMETER `id`, taken now if it has none or its own rests: -1 when every control is in use (the face then says so) or the plugin has no
/// such parameter.
int acquireControl(void* storage, uint32_t id);
/// THE PARAMETER'S VALUE in the plugin's units (a write still on its way to the plugin is answered as written), and the plugin's words for a value.
[[nodiscard]] double paramValueOf(void* storage, uint32_t id);
[[nodiscard]] std::string paramTextOf(void* storage, uint32_t id, double value);
/// SET A PARAMETER NOTHING STANDS ON, directly, in the plugin's units: handed to the plugin with its next block or flush.
void setParamValue(void* storage, uint32_t id, double value);
/// A HAND ON PARAMETER `id` IN THE CARD'S LIST: it is the last touched, as one moved in the plugin's editor is.
void noteTouched(void* storage, uint32_t id);
/// A DRAG IN THE PLUGIN'S EDITOR WHILE ASSIGNING (param-mod-display's `assign_drag`), for whoever holds the assign: `field` is the device's control the
/// parameter is reached through (a bank control, taken at the drag's beginning; a declared device's own), `travel` the whole drag so far.
struct AssignDrag {
	uint32_t phase = 0;
	size_t field = 0;
	double travel = 0.0;
};
/// What came since the last call, for `owner`: a drag goes whole to the one that took its beginning. MESSAGE THREAD.
[[nodiscard]] std::vector<AssignDrag> takeAssignDrags(void* storage, const void* owner);
/// **A HAND THE PLUGIN'S EDITOR PUT ON A DECLARED CONTROL, FINISHED** (control events, or the parameter's gesture): the device's control, what it stood on
/// when taken and what the hand left it at. The device has written the row and told the host's parameters; the undo step is an editor's to record.
struct HandStep {
	size_t field = 0;
	float before = 0.0f;
	float after = 0.0f;
};
/// Those finished since the last call. MESSAGE THREAD.
[[nodiscard]] std::vector<HandStep> takeHandSteps(void* storage);
/// A DECLARED DEVICE's control `field` touched (its card, a pick in the editor): the last touched is then that field. And what stands on it (`DeviceHost`
/// routes and slots, the bits of `controlUse`). Nothing for the Plugin device.
void noteTouchedField(void* storage, size_t field);
[[nodiscard]] uint32_t useOfField(const void* storage, size_t field);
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
	/// A DECLARED DEVICE WHOSE CONTROLS REACH NOTHING: its plugin is not running, or declares nothing this version can read.
	bool deaf = false;
	size_t bound = 0;
	std::vector<std::string> boundNames;
	/// The parameter last touched, in the plugin's editor or in the list (-1: none yet), and a count that moves with every touch.
	int64_t lastTouched = -1;
	uint32_t touches = 0;
	/// How many times a control was asked for with every one in use, and how many times Escape was pressed in the editor's frame.
	uint32_t refusals = 0;
	uint32_t escapes = 0;
	/// A HOSTED INSTRUMENT (it takes notes and has no audio input of its own to be fed): the card says so, with how many notes it holds now.
	bool instrument = false;
	uint32_t heldNotes = 0;
	/// A guest that is an instrument AND declares an audio input: that input is fed silence in this version, and the card says so.
	bool audioInputUnused = false;
};

/// WHAT THE FACE SAYS OF A DECLARED DEVICE WHOSE RUNNING PLUGIN DECLARES NOTHING THIS VERSION CAN READ.
/// WHAT THE FACE SAYS OF A HOSTED INSTRUMENT (the status line, when nothing more pressing is said): what it is and what it is playing, or what is not used.
inline constexpr const char* kInstrumentMessage = "an instrument: it plays the notes this chain gets";
inline constexpr const char* kAudioInputUnusedSuffix = ", its audio input is not used in this version";
[[nodiscard]] inline std::string instrumentStatus(uint32_t held, bool audioInputUnused = false) {
	std::string s = held == 0 ? std::string(kInstrumentMessage) : std::string(kInstrumentMessage) + " (" + std::to_string(held) + " held)";
	return audioInputUnused ? s + kAudioInputUnusedSuffix : s;
}
inline constexpr const char* kUnreadDeclarationMessage = "this version can't read its declaration";

/// WHAT THE FACE SAYS WHEN A TOUCH FINDS NO CONTROL TO GIVE.
inline constexpr const char* kBankFullMessage = "240 plugin parameters in use: remove a route or a host pin to use another";
static_assert(kBankSize == 240, "the message says the bank's size");
[[nodiscard]] FaceInfo faceInfo(const void* storage);
void setEditorGlowColor(void* storage, uint32_t rgb);
/// **PUBLISH WHAT THE PLUGIN'S OWN EDITOR READS, NOW** (the draft param-mod-display extension, `guest/param_mod_display.h`; message thread): the bindings, the
/// arming, the colours, and the REACH of the routes onto each bound control, asked of the host that owns the routes (`LeafServices::routeReach`), into the snapshot
/// the editor reads from any thread. The generation it reads moves only when something in it changed. The device publishes on its own beats: a bind, an arming,
/// `service`, and a timer that runs while its editor is open (a route edited elsewhere tells the device nothing). A card may call this too; it adds nothing but
/// promptness.
void publishModDisplay(void* storage);

/// **THE EXPORT BANK, FOR THE CARD AND THE CASES** (message thread): export `k`'s binding (false when unbound), and which exports are ON (bound to an output the
/// running plugin has) as a bit mask: what the card shows, and nothing else.
[[nodiscard]] bool exportOf(const void* storage, size_t k, ExportBinding* out);
[[nodiscard]] uint32_t exportsOnMask(const void* storage);
/// **BIND EXPORT `k` TO THE PLUGIN'S OUTPUT `outputId`** (message thread; `k` at most the next free export): the export reads that output from now on, its name
/// follows, and the patch is dirty. False for an output the running plugin does not declare.
bool bindExport(void* storage, size_t k, uint32_t outputId);
/// TEST ONLY — export `k`'s published value (what `ModOps::outputAt` answers), and whether the device holds its plugin awake because an export is routed.
[[nodiscard]] float exportValueForTest(const void* storage, size_t k);

/// TEST ONLY — the frame around the open editor, or null.
[[nodiscard]] const hosting::PluginFrame* frameForTest(const void* storage);

/// TEST ONLY — told of each record the plugin's editor reads and of each press the host takes from it (a click or a drag's beginning), on the thread that
/// asked and under the display's lock: a watcher calls nothing back. Set while no editor reads.
struct EditorWatch {
	std::function<void(uint32_t paramId, const optin_param_mod_display& record)> read;
	std::function<void(uint32_t paramId)> taken;
	std::function<void(const char* key, const optin_param_mod_display& record)> readControl;
	std::function<void(const char* key)> takenControl;
};
void watchEditorForTest(void* storage, EditorWatch watch);

/// TEST ONLY — the loaded plugin (null when there is none), for a test that knows its format and reads a probe's counts.
[[nodiscard]] const hosting::HostedPlugin* hostedForTest(const void* storage);

inline constexpr device::Descriptor kDescriptor {
	.traits = kTraits,
	.params = kParamDescs,
	.outputs = kExportOutputs,
	.audio = &kAudioOps,
	.mod = &kModOps,
	.notes = &kNoteOps,
	// THE BODY: which plugin, where from, and what it saved (plugin_body.h).
	.body = &kBodyOps,
	.category = device::Category::Utility,
};

} // namespace feathers::fx::plugin
