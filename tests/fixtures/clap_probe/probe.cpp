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

#include "probe_ext.h"

#include "guest/control_events.h"
#include "guest/declaration.h"
#include "guest/declared_display.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdlib>

#if defined(__linux__)
#include <pthread.h>
#include <X11/cursorfont.h>
#include <X11/Xlib.h> // after the CLAP headers: its macros (None, Status, Bool) collide with names above them
#endif

// A STEREO GAIN AS A CLAP PLUGIN, built by the tests as a .clap module and loaded through the real entry point. It does one
// thing (multiply by its Gain parameter, id 7, default 0.5, range 0..2) and refuses what a CLAP host must not do: it answers
// `process` only while active AND started, so a host that skips `activate` or `start_processing` gets CLAP_PROCESS_ERROR.

namespace probe = feathers::test::probe;

namespace {

#if defined(__linux__)
// THE EDITOR'S X STATE: a connection of its own and one window, whose parent is the host's frame.
struct ProbeGui {
	Display* display = nullptr;
	Window window = 0;
	bool created = false;
	int fd = -1;
	uint32_t width = 0;
	uint32_t height = 0;
};
#else
struct ProbeGui {};
#endif

/// HOW OFTEN A PLUGIN WAS CREATED from its factory (`feathers_probe_plugins_created`): a scan that only lists never moves it.
std::atomic<uint32_t> gCreated { 0 };
/// The plugin created last, while it lives: what the module's own exports act on, for a case that cannot reach the instance through its host.
const clap_plugin* gLast = nullptr;

/// **THE LIFE JOURNAL** (`feathers_probe_journal`): every instance's `stop_processing`, `deactivate`, `destroy` and editor create and destroy,
/// process-wide and in the order they happened, each as `serial << 8 | event` (the serial is the instance's creation count, from 1). What a
/// case reads once the instance is gone, which its own `Report` cannot be. The first `kJournal` events are kept; the count is all of them.
constexpr uint32_t kJournal = 4096;
std::array<std::atomic<uint32_t>, kJournal> gJournal {};
std::atomic<uint32_t> gJournalCount { 0 };
/// Instances made and not yet destroyed (`feathers_probe_live`), and editors created and not yet destroyed (`feathers_probe_editors_live`).
std::atomic<int32_t> gLive { 0 };
std::atomic<int32_t> gEditorsLive { 0 };
void journal(uint32_t serial, uint32_t event) {
	const uint32_t at = gJournalCount.fetch_add(1);
	if (at < kJournal) {
		gJournal[at].store(serial << 8 | event);
	}
}

constexpr uint32_t kPending = 16;
struct Pending {
	uint16_t type = 0;
	clap_id id = 0;
	double value = 0.0;
	/// A control event (`guest/control_events.h`) naming `key`, when it has one.
	char key[OPTIN_KEY_SIZE] {};
};

struct Probe {
	clap_plugin plugin {};
	const clap_host* host = nullptr;
	bool active = false;
	bool processing = false;
	/// Its creation count, from 1: how the journal names it.
	uint32_t serial = 0;
	double gain = probe::kGainDefault;
	char gainName[CLAP_NAME_SIZE] = "Gain"; ///< what the plugin calls its gain parameter (a test renames it)
	double mode = probe::kModeDefault;
	/// A GAIN A LOADED STATE HELD THAT THE PLUGIN HAS NOT YET APPLIED (state mode 2): it takes it on its next flush or block, as a plugin whose state is applied on its audio thread does.
	bool stateGainWaiting = false;
	double stateGain = 0.0;
	/// A LEVEL THE PLUGIN ADDS TO ITS OUTPUT ON ITS OWN, whatever its input (a floor, a decaying tail, a self-oscillation, a late wake-up): `ring` after `ringWait` blocks, times `ringDecay` each block.
	double ring = 0.0;
	double ringDecay = 1.0;
	uint32_t ringWait = 0;
	clap_id gainId = probe::kGainParamId;
	double gainMin = probe::kGainMin;
	double gainMax = probe::kGainMax;
	uint32_t gainFlags = CLAP_PARAM_IS_AUTOMATABLE | CLAP_PARAM_IS_MODULATABLE;
	double echoQuantum = -1.0;
	double gainMod = 0.0;
	double modeMod = 0.0;
	uint32_t pendingCount = 0;
	Pending pending[kPending] = {};
	bool wantCallback = false;
	bool wantProcessAlways = false;
	uint32_t latency = 0;
	uint32_t tail = 0;
	bool hasTail = false; ///< whether the plugin offers the tail extension at all
	ProbeGui gui {};
	probe::Report report {};
	/// As a declared plugin: the variant it was made as (0: it declares nothing), the space it was given for control events, and what came in it.
	uint32_t declared = 0;
	uint16_t controlSpace = UINT16_MAX;
	probe::ControlSeen seen[probe::kMaxSeenControls] {};
	optin_plugin_declaration declaration {};
#if defined(FEATHERS_PROBE_MOD_OUTPUTS)
	/// ITS MODULATION OUTPUTS (mod-outputs): the table, with this probe as its context, and whether the bipolar one has been withdrawn.
	optin_plugin_mod_outputs modOutputs {};
	bool swingGone = false;
	bool swingPair = false;
#endif
};

Probe& self(const clap_plugin* p) { return *static_cast<Probe*>(p->plugin_data); }

std::atomic<uint32_t> gDeclare { 0 };
std::atomic<uint32_t> gModTableSize { 0 };

struct ProbeControl {
	const char* key;
	const char* name;
	uint32_t kind;
	double min;
	double max;
	double def;
	uint32_t param;
	uint32_t flags;
	uint32_t gate = OPTIN_NONE;
	uint32_t gateMask = 0;
};
constexpr ProbeControl kDeclaredGain { "gain", "Gain", OPTIN_CONTROL_NUMBER, 0.0, 2.0, 0.5, probe::kGainParamId, OPTIN_CONTROL_MODULATABLE };
constexpr ProbeControl kDeclaredDrive { "drive", "Drive", OPTIN_CONTROL_NUMBER, 0.0, 1.0, 0.25, OPTIN_NONE, OPTIN_CONTROL_MODULATABLE };
constexpr ProbeControl kDeclaredShape { "shape", "Shape", OPTIN_CONTROL_CHOICE, 0.0, 2.0, 0.0, OPTIN_NONE, 0 };
constexpr ProbeControl kDeclaredTone { "tone", "Tone", OPTIN_CONTROL_NUMBER, 0.0, 10.0, 5.0, OPTIN_NONE, OPTIN_CONTROL_MODULATABLE };
constexpr ProbeControl kDeclaredStereoGain { "gain", "Gain", OPTIN_CONTROL_NUMBER, 0.0, 2.0, 0.5, probe::kGainParamId, OPTIN_CONTROL_MODULATABLE | OPTIN_CONTROL_STEREO };
// A KIND NO HOST KNOWS, over the mode parameter; a gain gated on the shape (index 1 of the table) and a drive gated on the unknown one (index 0).
constexpr ProbeControl kDeclaredOdd { "odd", "Odd", 77u, 0.0, 1.0, 0.0, probe::kModeParamId, OPTIN_CONTROL_MODULATABLE };
constexpr ProbeControl kDeclaredGatedGain { "gain", "Gain", OPTIN_CONTROL_NUMBER, 0.0, 2.0, 0.5, probe::kGainParamId, OPTIN_CONTROL_MODULATABLE, 1u, 0b010u };
constexpr ProbeControl kDeclaredGatedDrive { "drive", "Drive", OPTIN_CONTROL_NUMBER, 0.0, 1.0, 0.25, OPTIN_NONE, OPTIN_CONTROL_MODULATABLE, 0u, 0b001u };
// A STEREO CONTROL THAT IS NO PARAMETER.
constexpr ProbeControl kDeclaredStereoDrive { "drive", "Drive", OPTIN_CONTROL_NUMBER, 0.0, 1.0, 0.25, OPTIN_NONE, OPTIN_CONTROL_MODULATABLE | OPTIN_CONTROL_STEREO };
const ProbeControl* const kVariants[10][4] = { {},
	                                          { &kDeclaredGain, &kDeclaredDrive, &kDeclaredShape },
	                                          { &kDeclaredShape, &kDeclaredTone, &kDeclaredGain, &kDeclaredDrive },
	                                          { &kDeclaredGain, &kDeclaredShape },
	                                          {}, // 4 is made by number
	                                          { &kDeclaredStereoGain, &kDeclaredDrive, &kDeclaredShape },
	                                          { &kDeclaredOdd, &kDeclaredShape, &kDeclaredGatedGain, &kDeclaredGatedDrive },
	                                          { &kDeclaredDrive },
	                                          { &kDeclaredDrive, &kDeclaredDrive }, // one key twice: refused
	                                          { &kDeclaredGain, &kDeclaredStereoDrive, &kDeclaredShape } };
uint32_t declCount(void* ctx) {
	if (static_cast<Probe*>(ctx)->declared == 4) {
		return probe::kManyControls;
	}
	uint32_t n = 0;
	while (n < 4 && kVariants[static_cast<Probe*>(ctx)->declared][n] != nullptr) {
		++n;
	}
	return n;
}
bool declInfo(void* ctx, uint32_t index, optin_control_info* out) {
	if (index >= declCount(ctx) || out == nullptr || out->size < sizeof(*out)) {
		return false;
	}
	if (static_cast<Probe*>(ctx)->declared == 4) {
		*out = {};
		out->size = sizeof(*out);
		out->kind = OPTIN_CONTROL_NUMBER;
		out->flags = OPTIN_CONTROL_MODULATABLE;
		out->max = 1.0;
		out->gate = OPTIN_NONE;
		out->param_id = OPTIN_NONE;
		std::snprintf(out->key, sizeof(out->key), "c%u", index);
		std::snprintf(out->name, sizeof(out->name), "Control %u", index);
		return true;
	}
	const ProbeControl& c = *kVariants[static_cast<Probe*>(ctx)->declared][index];
	*out = {};
	out->size = sizeof(*out);
	out->kind = c.kind;
	out->flags = c.flags;
	out->min = c.min;
	out->max = c.max;
	out->def = c.def;
	out->choices = c.kind == OPTIN_CONTROL_CHOICE ? 3u : 0u;
	out->gate = c.gate;
	out->gate_mask = c.gateMask;
	out->param_id = c.param;
	std::snprintf(out->key, sizeof(out->key), "%s", c.key);
	std::snprintf(out->name, sizeof(out->name), "%s", c.name);
	return true;
}
bool declChoice(void*, uint32_t, uint32_t choice, char* out, uint32_t capacity) {
	const char* const names[] = { "Soft", "Hard", "Fold" };
	if (choice >= 3) {
		return false;
	}
	std::snprintf(out, capacity, "%s", names[choice]);
	return true;
}
uint32_t declNone(void*) { return 0; }
// ITS SOURCES, where it publishes outputs (the mod probe): "ramp" and "swing", in the order its values come in.
#if defined(FEATHERS_PROBE_MOD_OUTPUTS)
uint32_t declSources(void*) { return 2; }
bool declSource(void*, uint32_t index, optin_source_info* out) {
	if (index >= 2 || out == nullptr || out->size < sizeof(*out)) {
		return false;
	}
	*out = {};
	out->size = sizeof(*out);
	out->flags = index == 0 ? 0u : OPTIN_SOURCE_BIPOLAR;
	std::snprintf(out->key, sizeof(out->key), "%s", index == 0 ? "ramp" : "swing");
	std::snprintf(out->name, sizeof(out->name), "%s", index == 0 ? "Ramp" : "Swing");
	return true;
}
// AS A DECLARED PLUGIN IT HANDS THE SAME VALUES THROUGH ITS DECLARATION.
uint32_t modValues(void* ctx, float* out, uint32_t capacity);
uint32_t declValues(void* ctx, float* out, uint32_t capacity) { return modValues(ctx, out, capacity); }
#else
uint32_t declSources(void* ctx) { return static_cast<Probe*>(ctx)->declared == 7 ? 3u : 0u; }
bool declSource(void* ctx, uint32_t index, optin_source_info* out) {
	if (index >= declSources(ctx) || out == nullptr || out->size < sizeof(*out)) {
		return false;
	}
	*out = {};
	out->size = sizeof(*out);
	out->flags = index == 1 ? OPTIN_SOURCE_BIPOLAR | OPTIN_SOURCE_STEREO : 0u;
	const char* const keys[] = { "low", "wide", "last" };
	std::snprintf(out->key, sizeof(out->key), "%s", keys[index]);
	std::snprintf(out->name, sizeof(out->name), "%s", keys[index]);
	return true;
}
uint32_t declValues(void* ctx, float* out, uint32_t capacity) {
	const float values[] = { 0.25f, -0.5f, 0.75f, 0.125f };
	const uint32_t n = declSources(ctx) != 0 ? std::min(capacity, 4u) : 0u;
	std::copy_n(values, n, out);
	return n;
}
#endif
bool declNoKey(void*, uint32_t, char*, uint32_t) { return false; }
void guiPump(const clap_plugin* p);

const char* const kFeatures[] = { CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, CLAP_PLUGIN_FEATURE_UTILITY, nullptr };

const clap_plugin_descriptor kDescriptor {
	.clap_version = CLAP_VERSION_INIT,
	.id = probe::kPluginId,
	.name = "Feathers Test Probe",
	.vendor = "Owlet Records",
	.url = "",
	.manual_url = "",
	.support_url = "",
	.version = "1.0",
	.description = "A stereo gain for tests",
	.features = kFeatures,
};

#ifdef FEATHERS_PROBE_SECOND_ID
// A SECOND PLUGIN IN THE SAME FILE (the `clap_probe_pair` build), so a host's choice by id has something to choose between.
const clap_plugin_descriptor kDescriptorSecond {
	.clap_version = CLAP_VERSION_INIT,
	.id = FEATHERS_PROBE_SECOND_ID,
	.name = "Feathers Test Probe Second",
	.vendor = "Owlet Records",
	.url = "",
	.manual_url = "",
	.support_url = "",
	.version = "1.0",
	.description = "The second plugin of a two-plugin file",
	.features = kFeatures,
};
#endif

// --- audio ports: one stereo in, one stereo out ---
#ifdef FEATHERS_PROBE_SECOND_ID
// THE TWO-PLUGIN BUILD ALSO DECLARES A SIDECHAIN INPUT PORT, so a host's handling of an input the caller has no signal for is observable.
uint32_t portCount(const clap_plugin*, bool) { return 2; } // a sidechain input and an auxiliary output
#else
uint32_t portCount(const clap_plugin*, bool) { return 1; }
#endif
bool portInfo(const clap_plugin*, uint32_t index, bool isInput, clap_audio_port_info* info) {
	if (index >= portCount(nullptr, isInput)) {
		return false;
	}
	*info = {};
	info->id = index;
	std::strncpy(info->name, isInput ? (index == 0 ? "in" : "sidechain") : (index == 0 ? "out" : "aux"), sizeof(info->name) - 1);
	info->channel_count = 2;
	info->flags = index == 0 ? CLAP_AUDIO_PORT_IS_MAIN : 0;
	info->port_type = CLAP_PORT_STEREO;
	info->in_place_pair = CLAP_INVALID_ID;
	return true;
}
const clap_plugin_audio_ports kAudioPorts { portCount, portInfo };

// --- params: the gain and a stepped mode ---
/// FURTHER PARAMETERS AFTER THE TWO, for a list of thousands (`feathers_probe_extra_params`): ids `kExtraParamId` + i; every tenth hidden (i % 10 == 3) or not
/// automatable (i % 10 == 5), the rest automatable and modulatable.
std::atomic<uint32_t> gExtraParams { 0 };
/// WHAT THE PLUGIN'S STATE HOLDS (`feathers_probe_state_mode`): 0 the counter only; 1 the counter and the gain, the gain taken at once on load; 2 the same, the gain taken on the next flush or block, and a flush asked for on load.
std::atomic<uint32_t> gStateMode { 0 };
/// WHETHER THE STATE SAVE FAILS (`feathers_probe_state_save_fails`): the plugin answers false from `state.save`, writing nothing, as a plugin that cannot serialise does.
std::atomic<uint32_t> gStateSaveFails { 0 };
/// WHETHER process WRITES ITS OUTPUT (default yes): off, it returns CONTINUE having touched nothing, as an instrument with no note or a quiet effect may.
std::atomic<uint32_t> gWriteOutput { 1 };
uint32_t paramCount(const clap_plugin*) { return 2 + gExtraParams.load(); }
bool paramInfo(const clap_plugin* p, uint32_t index, clap_param_info* info) {
	if (index >= paramCount(p)) {
		return false;
	}
	*info = {};
	if (index >= 2) {
		const uint32_t i = index - 2;
		info->id = probe::kExtraParamId + i;
		info->flags = i % 10 == 3 ? (CLAP_PARAM_IS_AUTOMATABLE | CLAP_PARAM_IS_HIDDEN)
		              : i % 10 == 5 ? 0u : (CLAP_PARAM_IS_AUTOMATABLE | CLAP_PARAM_IS_MODULATABLE);
		std::snprintf(info->name, sizeof(info->name), "Extra %u", i);
		info->min_value = 0.0;
		info->max_value = 1.0;
		info->default_value = 0.25;
	}
	else if (index == 0) {
		info->id = self(p).gainId;
		info->flags = self(p).gainFlags;
		std::strncpy(info->name, self(p).gainName, sizeof(info->name) - 1);
		info->min_value = self(p).gainMin;
		info->max_value = self(p).gainMax;
		info->default_value = probe::kGainDefault;
	}
	else {
		info->id = probe::kModeParamId;
		info->flags = CLAP_PARAM_IS_AUTOMATABLE | CLAP_PARAM_IS_STEPPED;
		std::strncpy(info->name, "Mode", sizeof(info->name) - 1);
		info->min_value = probe::kModeMin;
		info->max_value = probe::kModeMax;
		info->default_value = probe::kModeDefault;
	}
	return true;
}
bool paramValue(const clap_plugin* p, clap_id id, double* out) {
	if (id == self(p).gainId) {
		*out = self(p).gain;
		return true;
	}
	if (id == probe::kModeParamId) {
		*out = self(p).mode;
		return true;
	}
	if (id >= probe::kExtraParamId && id < probe::kExtraParamId + gExtraParams.load()) {
		*out = 0.25;
		return true;
	}
	return false;
}
bool paramText(const clap_plugin*, clap_id, double value, char* out, uint32_t size) {
	std::snprintf(out, size, "%.3f", value);
	return true;
}
bool paramFromText(const clap_plugin*, clap_id, const char*, double*) { return false; }
void queuePending(Probe& s, uint16_t type, clap_id id, double value);
void takeEvents(Probe& s, const clap_input_events* events) {
	if (s.stateGainWaiting) {
		s.gain = s.stateGain;
		s.stateGainWaiting = false;
	}
	if (events == nullptr) {
		return;
	}
	for (uint32_t i = 0; i < events->size(events); ++i) {
		const clap_event_header* h = events->get(events, i);
		if (h != nullptr && s.controlSpace != UINT16_MAX && h->space_id == s.controlSpace) {
			// A CONTROL EVENT: its first five words are a CLAP header.
			if (h->type == OPTIN_EVENT_CONTROL_VALUE && h->size >= sizeof(optin_event_control_value)) {
				const auto* e = reinterpret_cast<const optin_event_control_value*>(h);
				if (e->control < probe::kMaxSeenControls) {
					s.seen[e->control].value = e->value;
					++s.seen[e->control].values;
				}
			}
			else if (h->type == OPTIN_EVENT_CONTROL_MOD && h->size >= sizeof(optin_event_control_mod)) {
				const auto* e = reinterpret_cast<const optin_event_control_mod*>(h);
				if (e->control < probe::kMaxSeenControls) {
					s.seen[e->control].left = e->left;
					s.seen[e->control].right = e->right;
					++s.seen[e->control].mods;
				}
			}
		}
		else if (h != nullptr && h->space_id == CLAP_CORE_EVENT_SPACE_ID && h->type == CLAP_EVENT_PARAM_VALUE) {
			const auto* e = reinterpret_cast<const clap_event_param_value*>(h);
			if (s.report.eventCount < probe::kMaxLoggedEvents) {
				s.report.events[s.report.eventCount] = probe::LoggedEvent { h->type, h->time, e->param_id, e->value };
			}
			++s.report.eventCount;
			++s.report.valueEvents;
			if (e->param_id == s.gainId) {
				s.gain = e->value;
			}
			else if (e->param_id == probe::kModeParamId) {
				s.mode = e->value;
			}
			if (s.echoQuantum >= 0.0) {
				queuePending(s, CLAP_EVENT_PARAM_VALUE, e->param_id, s.echoQuantum > 0.0 ? std::round(e->value / s.echoQuantum) * s.echoQuantum : e->value);
			}
		}
		else if (h != nullptr && h->space_id == CLAP_CORE_EVENT_SPACE_ID && h->type == CLAP_EVENT_PARAM_MOD) {
			const auto* e = reinterpret_cast<const clap_event_param_mod*>(h);
			if (s.report.eventCount < probe::kMaxLoggedEvents) {
				s.report.events[s.report.eventCount] = probe::LoggedEvent { h->type, h->time, e->param_id, e->amount };
			}
			++s.report.eventCount;
			++s.report.modEvents;
			if (e->param_id == probe::kGainParamId) {
				s.gainMod = e->amount;
			}
			else if (e->param_id == probe::kModeParamId) {
				s.modeMod = e->amount;
			}
		}
	}
}
/// WHAT THE PLUGIN'S "GUI" DID SINCE THE LAST CALL, pushed out at time 0.
void sendPending(Probe& s, const clap_output_events* out) {
	if (out == nullptr) {
		s.pendingCount = 0;
		return;
	}
	for (uint32_t i = 0; i < s.pendingCount; ++i) {
		const Pending& e = s.pending[i];
		if (e.key[0] != 0) {
			if (s.controlSpace == UINT16_MAX) {
				continue;
			}
			if (e.type == OPTIN_EVENT_CONTROL_SET) {
				optin_event_control_set c {};
				c.header = { static_cast<uint32_t>(sizeof(c)), 0, s.controlSpace, e.type, 0 };
				c.value = e.value;
				std::memcpy(c.key, e.key, sizeof(c.key));
				out->try_push(out, reinterpret_cast<const clap_event_header*>(&c));
			}
			else {
				optin_event_control_gesture c {};
				c.header = { static_cast<uint32_t>(sizeof(c)), 0, s.controlSpace, e.type, 0 };
				std::memcpy(c.key, e.key, sizeof(c.key));
				out->try_push(out, reinterpret_cast<const clap_event_header*>(&c));
			}
		}
		else if (e.type == CLAP_EVENT_PARAM_VALUE) {
			clap_event_param_value v {};
			v.header = { static_cast<uint32_t>(sizeof(v)), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0 };
			v.param_id = e.id;
			v.note_id = -1;
			v.port_index = -1;
			v.channel = -1;
			v.key = -1;
			v.value = e.value;
			out->try_push(out, &v.header);
		}
		else {
			clap_event_param_gesture g {};
			g.header = { static_cast<uint32_t>(sizeof(g)), 0, CLAP_CORE_EVENT_SPACE_ID, e.type, 0 };
			g.param_id = e.id;
			out->try_push(out, &g.header);
		}
	}
	s.pendingCount = 0;
}
void paramFlush(const clap_plugin* p, const clap_input_events* in, const clap_output_events* out) {
	Probe& s = self(p);
	++s.report.flushes;
	s.report.flushThread = probe::thisThread();
	const auto* check = static_cast<const clap_host_thread_check*>(s.host->get_extension(s.host, CLAP_EXT_THREAD_CHECK));
	s.report.flushIsAudio = check != nullptr && check->is_audio_thread(s.host);
	takeEvents(s, in);
	sendPending(s, out);
}
const clap_plugin_params kParams { paramCount, paramInfo, paramValue, paramText, paramFromText, paramFlush };

// --- state: the counter, behind a magic word, little-endian ---
constexpr uint32_t kStateMagic = 0x42525046u; // "FPRB"
bool stateSave(const clap_plugin* p, const clap_ostream* stream) {
	Probe& s = self(p);
	if (gStateSaveFails.load() != 0) {
		return false;
	}
	uint8_t bytes[8];
	for (int i = 0; i < 4; ++i) {
		bytes[i] = static_cast<uint8_t>((kStateMagic >> (8 * i)) & 0xFFu);
		bytes[4 + i] = static_cast<uint8_t>((s.report.counter >> (8 * i)) & 0xFFu);
	}
	++s.report.stateSaves;
	s.report.stateSaveThread = probe::thisThread();
	if (stream->write(stream, bytes, sizeof(bytes)) != static_cast<int64_t>(sizeof(bytes))) {
		return false;
	}
	if (gStateMode.load() == 0) {
		return true;
	}
	uint8_t gainBytes[sizeof(double)];
	std::memcpy(gainBytes, &s.gain, sizeof(double));
	return stream->write(stream, gainBytes, sizeof(gainBytes)) == static_cast<int64_t>(sizeof(gainBytes));
}
bool stateLoad(const clap_plugin* p, const clap_istream* stream) {
	Probe& s = self(p);
	uint8_t bytes[8];
	if (stream->read(stream, bytes, sizeof(bytes)) != static_cast<int64_t>(sizeof(bytes))) {
		return false;
	}
	uint32_t magic = 0;
	uint32_t counter = 0;
	for (int i = 0; i < 4; ++i) {
		magic |= static_cast<uint32_t>(bytes[i]) << (8 * i);
		counter |= static_cast<uint32_t>(bytes[4 + i]) << (8 * i);
	}
	if (magic != kStateMagic) {
		return false;
	}
	s.report.counter = counter;
	++s.report.stateLoads;
	s.report.stateLoadThread = probe::thisThread();
	uint8_t gainBytes[sizeof(double)];
	if (gStateMode.load() != 0 && stream->read(stream, gainBytes, sizeof(gainBytes)) == static_cast<int64_t>(sizeof(gainBytes))) {
		double held = 0.0;
		std::memcpy(&held, gainBytes, sizeof(double));
		if (gStateMode.load() == 1) {
			s.gain = held;
		}
		else {
			s.stateGain = held;
			s.stateGainWaiting = true;
			const auto* params = static_cast<const clap_host_params*>(s.host->get_extension(s.host, CLAP_EXT_PARAMS));
			if (params != nullptr) {
				params->request_flush(s.host);
			}
		}
	}
	return true;
}
const clap_plugin_state kState { stateSave, stateLoad };

// --- param indication: what the host says it drives ---
probe::Indication& indicationOf(const clap_plugin* p, clap_id id) {
	Probe& s = self(p);
	return s.report.indication[id == probe::kGainParamId ? 0 : 1];
}
void setMapping(const clap_plugin* p, clap_id id, bool has, const clap_color* color, const char* label, const char*) {
	probe::Indication& i = indicationOf(p, id);
	i.seen = true;
	i.mapped = has;
	if (color != nullptr) {
		i.red = color->red;
		i.green = color->green;
		i.blue = color->blue;
	}
	std::snprintf(i.label, sizeof(i.label), "%s", label != nullptr ? label : "");
}
void setAutomation(const clap_plugin* p, clap_id id, uint32_t state, const clap_color*) {
	probe::Indication& i = indicationOf(p, id);
	i.seen = true;
	i.automation = state;
}
const clap_plugin_param_indication kIndication { setMapping, setAutomation };

// --- the main-thread roads: thread-check, request_callback, timers, descriptors ---
bool askHost(const clap_plugin* p, bool audio) {
	const Probe& s = self(p);
	const auto* tc = static_cast<const clap_host_thread_check*>(s.host->get_extension(s.host, CLAP_EXT_THREAD_CHECK));
	return tc != nullptr && (audio ? tc->is_audio_thread(s.host) : tc->is_main_thread(s.host));
}
void onMainThread(const clap_plugin* p) {
	Probe& s = self(p);
	++s.report.onMainThreadCalls;
	s.report.onMainThreadThread = probe::thisThread();
	s.report.mainCallIsMain = askHost(p, false);
	s.report.mainCallIsAudio = askHost(p, true);
}
void onTimer(const clap_plugin* p, clap_id id) {
	Probe& s = self(p);
	++s.report.timerFires;
	s.report.lastTimerId = id;
	s.report.timerThread = probe::thisThread();
}
const clap_plugin_timer_support kTimerSupport { onTimer };
void onFd(const clap_plugin* p, int fd, clap_posix_fd_flags_t flags) {
	Probe& s = self(p);
	++s.report.fdFires;
	s.report.lastFd = fd;
	s.report.lastFdFlags = flags;
	s.report.fdThread = probe::thisThread();
	guiPump(p);
}
const clap_plugin_posix_fd_support kFdSupport { onFd };
void askCallbackInProcess(const clap_plugin* p) { self(p).wantCallback = true; }
void markDirtyNow(const clap_plugin* p) {
	Probe& s = self(p);
	const auto* st = static_cast<const clap_host_state*>(s.host->get_extension(s.host, CLAP_EXT_STATE));
	if (st != nullptr) {
		st->mark_dirty(s.host);
	}
}
uint32_t registerTimer(const clap_plugin* p, uint32_t periodMs) {
	Probe& s = self(p);
	const auto* t = static_cast<const clap_host_timer_support*>(s.host->get_extension(s.host, CLAP_EXT_TIMER_SUPPORT));
	clap_id id = 0;
	return t != nullptr && t->register_timer(s.host, periodMs, &id) ? id : 0u;
}
bool registerFd(const clap_plugin* p, int fd) {
	Probe& s = self(p);
	const auto* f = static_cast<const clap_host_posix_fd_support*>(s.host->get_extension(s.host, CLAP_EXT_POSIX_FD_SUPPORT));
	return f != nullptr && f->register_fd(s.host, fd, CLAP_POSIX_FD_READ);
}

/// A parameter event the editor or a test seam made, waiting for the next flush or block (defined with the extension).
void queuePending(Probe& s, uint16_t type, clap_id id, double value);

// --- the editor: an X11 window of one colour, on a connection of its own ---
#if defined(__linux__)
std::atomic<uint32_t> gOrderViolations { 0 };
std::atomic<uint32_t> gDestroyedTotal { 0 };

ProbeGui& guiOf(const clap_plugin* p) { return self(p).gui; }

bool guiApiSupported(const clap_plugin*, const char* api, bool floating) { return !floating && std::strcmp(api, CLAP_WINDOW_API_X11) == 0; }
bool guiPreferredApi(const clap_plugin*, const char** api, bool* floating) {
	*api = CLAP_WINDOW_API_X11;
	*floating = false;
	return true;
}
bool guiCreate(const clap_plugin* p, const char* api, bool floating) {
	if (!guiApiSupported(p, api, floating) || guiOf(p).created) {
		return false;
	}
	guiOf(p).created = true;
	++self(p).report.guiCreates;
	journal(self(p).serial, feathers::test::probe::kJournalEditorCreate);
	++gEditorsLive;
	return true;
}
void guiClose(const clap_plugin* p) {
	Probe& s = self(p);
	ProbeGui& g = s.gui;
	if (!g.created) {
		return;
	}
	// THE ORDER CHECK: an editor is destroyed while its plugin is still active; after the deactivate it is a violation.
	if (!s.active) {
		++gOrderViolations;
	}
	if (g.fd >= 0) {
		const auto* f = static_cast<const clap_host_posix_fd_support*>(s.host->get_extension(s.host, CLAP_EXT_POSIX_FD_SUPPORT));
		if (f != nullptr) {
			f->unregister_fd(s.host, g.fd);
		}
	}
	if (g.display != nullptr) {
		if (g.window != 0) {
			XDestroyWindow(g.display, g.window);
		}
		XCloseDisplay(g.display);
	}
	g = ProbeGui {};
	++s.report.guiDestroys;
	++gDestroyedTotal;
	journal(s.serial, feathers::test::probe::kJournalEditorDestroy);
	--gEditorsLive;
	s.report.guiShown = false;
}
void guiDestroy(const clap_plugin* p) { guiClose(p); }
/// `feathers_probe_refuse_scale`: the editor takes no scale from its host and stays its own size.
std::atomic<bool> gRefuseScale { false };
bool guiSetScale(const clap_plugin* p, double scale) {
	if (gRefuseScale.load()) {
		return false;
	}
	self(p).report.guiScale = scale;
	return true;
}
bool guiGetSize(const clap_plugin* p, uint32_t* w, uint32_t* h) {
	const double scale = self(p).report.guiScale > 0.0 ? self(p).report.guiScale : 1.0;
	guiOf(p).width = static_cast<uint32_t>(probe::kGuiWidth * scale + 0.5);
	guiOf(p).height = static_cast<uint32_t>(probe::kGuiHeight * scale + 0.5);
	*w = guiOf(p).width;
	*h = guiOf(p).height;
	self(p).report.guiWidth = *w;
	self(p).report.guiHeight = *h;
	return true;
}
bool guiCanResize(const clap_plugin*) { return true; }
bool guiGetResizeHints(const clap_plugin*, clap_gui_resize_hints* hints) {
	*hints = {};
	hints->can_resize_horizontally = true;
	hints->can_resize_vertically = true;
	return true;
}
bool guiAdjustSize(const clap_plugin*, uint32_t*, uint32_t*) { return true; }
bool guiSetSize(const clap_plugin* p, uint32_t w, uint32_t h) {
	ProbeGui& g = guiOf(p);
	g.width = w;
	g.height = h;
	self(p).report.guiWidth = w;
	self(p).report.guiHeight = h;
	if (g.display != nullptr && g.window != 0) {
		XResizeWindow(g.display, g.window, w, h);
		XFlush(g.display);
	}
	return true;
}
bool guiSetParent(const clap_plugin* p, const clap_window* parent) {
	Probe& s = self(p);
	ProbeGui& g = s.gui;
	if (!g.created || g.display != nullptr || parent == nullptr || std::strcmp(parent->api, CLAP_WINDOW_API_X11) != 0) {
		return false;
	}
	g.display = XOpenDisplay(nullptr);
	if (g.display == nullptr) {
		return false;
	}
	g.window = XCreateSimpleWindow(g.display, static_cast<Window>(parent->x11), 0, 0, g.width, g.height, 0, 0, probe::kGuiColor);
	XSelectInput(g.display, g.window, ButtonPressMask | KeyPressMask | ExposureMask);
	s.report.guiParent = static_cast<uint64_t>(parent->x11);
	XFlush(g.display);
	g.fd = ConnectionNumber(g.display);
	const auto* f = static_cast<const clap_host_posix_fd_support*>(s.host->get_extension(s.host, CLAP_EXT_POSIX_FD_SUPPORT));
	if (f != nullptr) {
		(void)f->register_fd(s.host, g.fd, CLAP_POSIX_FD_READ);
	}
	return true;
}
bool guiSetTransient(const clap_plugin*, const clap_window*) { return true; }
void guiSuggestTitle(const clap_plugin*, const char*) {}
bool guiShow(const clap_plugin* p) {
	ProbeGui& g = guiOf(p);
	if (g.display == nullptr) {
		return false;
	}
	XMapRaised(g.display, g.window);
	XFlush(g.display);
	self(p).report.guiShown = true;
	return true;
}
bool guiHide(const clap_plugin* p) {
	ProbeGui& g = guiOf(p);
	if (g.display == nullptr) {
		return false;
	}
	XUnmapWindow(g.display, g.window);
	XFlush(g.display);
	self(p).report.guiShown = false;
	return true;
}
const clap_plugin_gui kGui { guiApiSupported, guiPreferredApi, guiCreate, guiDestroy, guiSetScale, guiGetSize, guiCanResize, guiGetResizeHints,
	                         guiAdjustSize, guiSetSize, guiSetParent, guiSetTransient, guiSuggestTitle, guiShow, guiHide };

// A CLICK ANYWHERE IN THE EDITOR: the plugin touches its stepped Mode — a gesture, a value, the gesture's end — which go out with the next block.
void guiPump(const clap_plugin* p) {
	Probe& s = self(p);
	ProbeGui& g = s.gui;
	while (g.display != nullptr && XPending(g.display) > 0) {
		XEvent e;
		XNextEvent(g.display, &e);
		if (e.type == KeyPress) {
			++s.report.guiKeys;
		}
		if (e.type == ButtonPress) {
			++s.report.guiClicks;
			queuePending(s, CLAP_EVENT_PARAM_GESTURE_BEGIN, probe::kModeParamId, 0.0);
			s.mode = std::fmod(s.mode + 1.0, probe::kModeMax + 1.0);
			queuePending(s, CLAP_EVENT_PARAM_VALUE, probe::kModeParamId, s.mode);
			queuePending(s, CLAP_EVENT_PARAM_GESTURE_END, probe::kModeParamId, 0.0);
			const auto* params = static_cast<const clap_host_params*>(s.host->get_extension(s.host, CLAP_EXT_PARAMS));
			if (params != nullptr) {
				params->request_flush(s.host); // as a framework whose GUI has its own thread does
			}
		}
	}
}
uint64_t guiWindowId(const clap_plugin* p) { return static_cast<uint64_t>(guiOf(p).window); }
bool guiRequestResize(const clap_plugin* p, uint32_t w, uint32_t h) {
	Probe& s = self(p);
	const auto* gui = static_cast<const clap_host_gui*>(s.host->get_extension(s.host, CLAP_EXT_GUI));
	if (gui == nullptr || !gui->request_resize(s.host, w, h)) {
		return false;
	}
	return guiSetSize(p, w, h);
}
uint32_t guiViolations() { return gOrderViolations.load(); }
uint32_t guiDestroyedTotal() { return gDestroyedTotal.load(); }
#else
const clap_plugin_gui* const kGuiPtr = nullptr;
void guiPump(const clap_plugin*) {}
uint64_t guiWindowId(const clap_plugin*) { return 0; }
bool guiRequestResize(const clap_plugin*, uint32_t, uint32_t) { return false; }
uint32_t guiViolations() { return 0; }
uint32_t guiDestroyedTotal() { return 0; }
void guiClose(const clap_plugin*) {}
#endif

// --- latency: what the plugin reports, changeable, with `latency.changed` to its host ---
uint32_t latencyGet(const clap_plugin* p) { return self(p).latency; }
const clap_plugin_latency kLatency { latencyGet };
void setLatency(const clap_plugin* p, uint32_t samples) { self(p).latency = samples; }
void changeLatency(const clap_plugin* p) {
	Probe& s = self(p);
	const auto* l = static_cast<const clap_host_latency*>(s.host->get_extension(s.host, CLAP_EXT_LATENCY));
	if (l != nullptr) {
		++s.report.latencyChanges;
		l->changed(s.host);
	}
}

// --- tail: what the plugin says it keeps sounding after its input stops (offered only once a test gives it one) ---
uint32_t tailGet(const clap_plugin* p) { return self(p).tail; }
const clap_plugin_tail kTail { tailGet };
void setTail(const clap_plugin* p, uint32_t samples, bool present) {
	self(p).tail = samples;
	self(p).hasTail = present;
}

// --- a rename: the plugin calls its gain parameter something else and says its parameters changed (`params.rescan`) ---
void touchFromGui(const clap_plugin* p, clap_id id) {
	Probe& s = self(p);
	queuePending(s, CLAP_EVENT_PARAM_GESTURE_BEGIN, id, 0.0);
	queuePending(s, CLAP_EVENT_PARAM_VALUE, id, id == probe::kGainParamId ? s.gain : s.mode);
	queuePending(s, CLAP_EVENT_PARAM_GESTURE_END, id, 0.0);
	const auto* params = static_cast<const clap_host_params*>(s.host->get_extension(s.host, CLAP_EXT_PARAMS));
	if (params != nullptr) {
		params->request_flush(s.host);
	}
}
void askProcessEveryBlock(const clap_plugin* p, bool on) { self(p).wantProcessAlways = on; }

void renameGain(const clap_plugin* p, const char* name) {
	Probe& s = self(p);
	std::strncpy(s.gainName, name, sizeof(s.gainName) - 1);
	s.gainName[sizeof(s.gainName) - 1] = '\0';
	const auto* params = static_cast<const clap_host_params*>(s.host->get_extension(s.host, CLAP_EXT_PARAMS));
	if (params != nullptr) {
		params->rescan(s.host, CLAP_PARAM_RESCAN_INFO | CLAP_PARAM_RESCAN_TEXT);
	}
}

void reuseGain(const clap_plugin* p, clap_id id, const char* name, double min, double max, double value, uint32_t flags) {
	Probe& s = self(p);
	s.gainId = id;
	std::strncpy(s.gainName, name, sizeof(s.gainName) - 1);
	s.gainName[sizeof(s.gainName) - 1] = '\0';
	s.gainMin = min;
	s.gainMax = max;
	s.gain = value;
	s.gainFlags = flags;
	const auto* params = static_cast<const clap_host_params*>(s.host->get_extension(s.host, CLAP_EXT_PARAMS));
	if (params != nullptr) {
		params->rescan(s.host, CLAP_PARAM_RESCAN_INFO | CLAP_PARAM_RESCAN_VALUES | CLAP_PARAM_RESCAN_TEXT);
	}
}
void setEcho(const clap_plugin* p, double quantum) { self(p).echoQuantum = quantum; }
bool setTextCursor(const clap_plugin* p, bool on) {
#if defined(__linux__)
	ProbeGui& g = guiOf(p);
	if (g.display == nullptr || g.window == 0) {
		return false;
	}
	if (on) {
		Cursor c = XCreateFontCursor(g.display, XC_xterm);
		XDefineCursor(g.display, g.window, c);
		XFreeCursor(g.display, c);
	}
	else {
		XUndefineCursor(g.display, g.window);
	}
	XSync(g.display, False);
	return true;
#else
	(void)p;
	(void)on;
	return false;
#endif
}
bool takeKeyboard(const clap_plugin* p) {
#if defined(__linux__)
	ProbeGui& g = guiOf(p);
	if (g.display == nullptr || g.window == 0) {
		return false;
	}
	XSetInputFocus(g.display, g.window, RevertToParent, CurrentTime);
	XSync(g.display, False);
	return true;
#else
	(void)p;
	return false;
#endif
}
void setRing(const clap_plugin* p, double level, double decayPerBlock, uint32_t afterBlocks) {
	self(p).ring = level;
	self(p).ringDecay = decayPerBlock;
	self(p).ringWait = afterBlocks;
}

// --- the test extension ---
void reportOut(const clap_plugin* p, probe::Report* out) {
	*out = self(p).report;
	out->gain = self(p).gain;
	out->mode = self(p).mode;
	out->gainMod = self(p).gainMod;
	out->latency = self(p).latency;
	out->modeMod = self(p).modeMod;
}
void queuePending(Probe& s, uint16_t type, clap_id id, double value) {
	if (s.pendingCount < kPending) {
		s.pending[s.pendingCount++] = Pending { type, id, value };
	}
}
/// ONE CONTROL EVENT FROM THE PLUGIN'S "EDITOR", and the ask for a flush its own thread would make.
void controlEdit(const clap_plugin* p, uint16_t type, const char* key, double value) {
	Probe& s = self(p);
	if (s.pendingCount < kPending) {
		Pending e { type, 0, value };
		std::snprintf(e.key, sizeof(e.key), "%s", key);
		s.pending[s.pendingCount++] = e;
	}
	const auto* params = static_cast<const clap_host_params*>(s.host->get_extension(s.host, CLAP_EXT_PARAMS));
	if (params != nullptr) {
		params->request_flush(s.host);
	}
}
void emitValue(const clap_plugin* p, clap_id id, double value) {
	Probe& s = self(p);
	if (id == probe::kGainParamId) {
		s.gain = value;
	}
	else if (id == probe::kModeParamId) {
		s.mode = value;
	}
	queuePending(s, CLAP_EVENT_PARAM_VALUE, id, value);
}
void emitGesture(const clap_plugin* p, clap_id id, bool begin) {
	queuePending(self(p), begin ? CLAP_EVENT_PARAM_GESTURE_BEGIN : CLAP_EVENT_PARAM_GESTURE_END, id, 0.0);
}
void setCounter(const clap_plugin* p, uint32_t value) { self(p).report.counter = value; }
// param-mod-display, asked as a plugin's editor would ask it: the table found through `get_extension`, each entry used only inside the table's `size`.
const optin_host_param_mod_display* modDisplayOf(const Probe& s) {
	const auto* ext = static_cast<const optin_host_param_mod_display*>(s.host->get_extension(s.host, OPTIN_EXT_PARAM_MOD_DISPLAY));
	return ext != nullptr && ext->size >= sizeof(optin_host_param_mod_display) ? ext : nullptr;
}
// the declared-display table (a control declared by key), found the same way
const optin_host_declared_display* declaredDisplayOf(const Probe& s) {
	const auto* ext = static_cast<const optin_host_declared_display*>(s.host->get_extension(s.host, OPTIN_EXT_DECLARED_DISPLAY));
	return ext != nullptr && ext->size >= sizeof(optin_host_declared_display) ? ext : nullptr;
}
bool queryModDisplay(const clap_plugin* p, clap_id id) {
	Probe& s = self(p);
	probe::ModRead& r = s.report.modRead[id == probe::kModeParamId ? 1 : 0];
	r = probe::ModRead {};
	r.thread = probe::thisThread();
	const optin_host_param_mod_display* ext = modDisplayOf(s);
	if (ext == nullptr) {
		return false;
	}
	r.extension = true;
	s.report.numberBeforeSame = s.host->get_extension(s.host, OPTIN_EXT_PARAM_MOD_DISPLAY_BEFORE) == ext;
	s.report.numberDraft5Same = s.host->get_extension(s.host, OPTIN_EXT_PARAM_MOD_DISPLAY_DRAFT5) == ext;
	s.report.numberDraft3Same = s.host->get_extension(s.host, OPTIN_EXT_PARAM_MOD_DISPLAY_BEFORE_THAT) == ext;
	s.report.modGeneration = ext->generation(ext->ctx);
	optin_param_mod_display d {};
	d.size = sizeof(d);
	r.answered = ext->get(ext->ctx, id, &d);
	r.size = d.size;
	r.flags = d.flags;
	r.generation = s.report.modGeneration;
	r.reachLo = d.reach_lo;
	r.reachHi = d.reach_hi;
	r.reachLoNorm = d.reach_lo_norm;
	r.reachHiNorm = d.reach_hi_norm;
	r.hostControl = d.host_control;
	r.valueFlags = d.value_flags;
	r.base = d.base;
	r.liveOffset = d.live_offset;
	r.offsetLeft = d.offset_left;
	r.offsetRight = d.offset_right;
	optin_param_mod_display_colors c {};
	c.size = sizeof(c);
	s.report.colorsRead = ext->get_colors(ext->ctx, &c);
	const uint8_t mapped[3] { c.mapped.red, c.mapped.green, c.mapped.blue };
	const uint8_t modulated[3] { c.modulated.red, c.modulated.green, c.modulated.blue };
	const uint8_t armed[3] { c.armed.red, c.armed.green, c.armed.blue };
	std::memcpy(s.report.mappedRgb, mapped, 3);
	std::memcpy(s.report.modulatedRgb, modulated, 3);
	std::memcpy(s.report.armedRgb, armed, 3);
	const uint8_t left[3] { c.left.red, c.left.green, c.left.blue };
	const uint8_t right[3] { c.right.red, c.right.green, c.right.blue };
	std::memcpy(s.report.leftRgb, left, 3);
	std::memcpy(s.report.rightRgb, right, 3);
	return true;
}
bool queryModDisplayMany(const clap_plugin* p) {
	Probe& s = self(p);
	const optin_host_param_mod_display* ext = modDisplayOf(s);
	if (ext == nullptr || ext->get_many == nullptr) {
		return false;
	}
	const uint32_t ids[2] = { probe::kGainParamId, probe::kModeParamId };
	optin_param_mod_display d[2] {};
	d[0].size = sizeof(d[0]);
	d[1].size = sizeof(d[1]);
	const bool answered = ext->get_many(ext->ctx, ids, 2, d);
	s.report.modGeneration = ext->generation(ext->ctx);
	for (int i = 0; i < 2; ++i) {
		probe::ModRead& r = s.report.modRead[i];
		r = probe::ModRead {};
		r.thread = probe::thisThread();
		r.extension = true;
		r.answered = answered;
		r.size = d[i].size;
		r.flags = d[i].flags;
		r.generation = s.report.modGeneration;
		r.reachLo = d[i].reach_lo;
		r.reachHi = d[i].reach_hi;
		r.reachLoNorm = d[i].reach_lo_norm;
		r.reachHiNorm = d[i].reach_hi_norm;
		r.hostControl = d[i].host_control;
		r.valueFlags = d[i].value_flags;
		r.base = d[i].base;
		r.liveOffset = d[i].live_offset;
		r.offsetLeft = d[i].offset_left;
		r.offsetRight = d[i].offset_right;
	}
	return answered;
}
int assignClick(const clap_plugin* p, clap_id id) {
	Probe& s = self(p);
	const optin_host_param_mod_display* ext = modDisplayOf(s);
	if (ext == nullptr) {
		return -1;
	}
	++s.report.assignClicks;
	const bool taken = ext->assign_click(ext->ctx, id);
	if (taken) {
		++s.report.assignTaken;
	}
	return taken ? 1 : 0;
}
bool drawsFromBase(const clap_plugin* p, clap_id id) {
	const optin_host_param_mod_display* ext = modDisplayOf(self(p));
	if (ext == nullptr || ext->draws_from_base == nullptr) {
		return false;
	}
	ext->draws_from_base(ext->ctx, id);
	return true;
}
void dropSwing(const clap_plugin* p);
void stereoSwing(const clap_plugin* p, bool pair);
bool queryControlDisplay(const clap_plugin* p, const char* key, probe::ModRead* out) {
	const optin_host_declared_display* ext = declaredDisplayOf(self(p));
	*out = probe::ModRead {};
	if (ext == nullptr || ext->get_control == nullptr) {
		return false;
	}
	out->extension = true;
	optin_param_mod_display d {};
	d.size = sizeof(d);
	out->answered = ext->get_control(ext->ctx, key, &d);
	out->size = d.size;
	out->flags = d.flags;
	out->reachLo = d.reach_lo;
	out->reachHi = d.reach_hi;
	out->reachLoNorm = d.reach_lo_norm;
	out->reachHiNorm = d.reach_hi_norm;
	out->hostControl = d.host_control;
	out->valueFlags = d.value_flags;
	out->base = d.base;
	out->liveOffset = d.live_offset;
	out->offsetLeft = d.offset_left;
	out->offsetRight = d.offset_right;
	return out->answered;
}
int assignClickControl(const clap_plugin* p, const char* key) {
	const optin_host_declared_display* ext = declaredDisplayOf(self(p));
	return ext == nullptr || ext->assign_click_control == nullptr ? -1 : ext->assign_click_control(ext->ctx, key) ? 1 : 0;
}
int assignDragControl(const clap_plugin* p, const char* key, uint32_t phase, double travel) {
	const optin_host_declared_display* ext = declaredDisplayOf(self(p));
	return ext == nullptr || ext->assign_drag_control == nullptr ? -1 : ext->assign_drag_control(ext->ctx, key, phase, travel) ? 1 : 0;
}
int assignDrag(const clap_plugin* p, clap_id id, uint32_t phase, double travel) {
	const optin_host_param_mod_display* ext = modDisplayOf(self(p));
	if (ext == nullptr || ext->size < sizeof(optin_host_param_mod_display) || ext->assign_drag == nullptr) {
		return -1;
	}
	return ext->assign_drag(ext->ctx, id, phase, travel) ? 1 : 0;
}
const probe::Extension kProbeExt { reportOut, setCounter, emitValue, emitGesture, askCallbackInProcess, markDirtyNow, registerTimer, registerFd, guiWindowId, guiRequestResize, guiViolations, guiDestroyedTotal, setLatency, changeLatency, setTail, renameGain, touchFromGui, askProcessEveryBlock, queryModDisplay, assignClick, dropSwing, queryModDisplayMany, reuseGain, setEcho, assignDrag, drawsFromBase, controlEdit, queryControlDisplay, assignClickControl, assignDragControl, stereoSwing, setRing, takeKeyboard, setTextCursor };

// --- the plugin ---
bool init(const clap_plugin* p) {
	Probe& s = self(p);
	++s.report.init;
	if (s.declared != 0) {
		const auto* registry = static_cast<const clap_host_event_registry*>(s.host->get_extension(s.host, CLAP_EXT_EVENT_REGISTRY));
		if (registry == nullptr || !registry->query(s.host, OPTIN_CONTROL_EVENT_SPACE, &s.controlSpace)) {
			s.controlSpace = UINT16_MAX;
		}
		const auto* said = static_cast<const optin_host_declaration*>(s.host->get_extension(s.host, OPTIN_EXT_DECLARATION_HOST));
		s.report.declarationHostSeen = said != nullptr && said->size >= sizeof(*said);
		s.report.declarationHostFlags = s.report.declarationHostSeen ? said->flags : 0xFFFFFFFFu;
	}
	return true;
}
void destroy(const clap_plugin* p) {
	guiClose(p); // an editor left standing is destroyed here, and counted as out of order
	if (gLast == p) {
		gLast = nullptr;
	}
	Probe* s = &self(p);
	++s->report.destroy;
	journal(s->serial, feathers::test::probe::kJournalDestroy);
	--gLive;
	delete s;
}
/// `feathers_probe_refuse_activate_above`: an `activate` at a rate above this is refused (0 refuses none), as a plugin that cannot run at a host's new rate.
std::atomic<double> gRefuseActivateAbove { 0.0 };

bool activate(const clap_plugin* p, double rate, uint32_t minFrames, uint32_t maxFrames) {
	Probe& s = self(p);
	if (s.active) {
		return false; // activating twice is a host fault
	}
	if (const double above = gRefuseActivateAbove.load(); above > 0.0 && rate > above) {
		return false;
	}
	s.active = true;
	++s.report.activate;
	s.report.activateThread = probe::thisThread();
	s.report.activateIsMain = askHost(p, false);
	s.report.sampleRate = rate;
	s.report.minFrames = minFrames;
	s.report.maxFrames = maxFrames;
	return true;
}
void deactivate(const clap_plugin* p) {
	Probe& s = self(p);
	s.active = false;
	++s.report.deactivate;
	journal(s.serial, feathers::test::probe::kJournalDeactivate);
	s.report.deactivateThread = probe::thisThread();
}
bool startProcessing(const clap_plugin* p) {
	Probe& s = self(p);
	s.processing = true;
	++s.report.startProcessing;
	s.report.startProcessingThread = probe::thisThread();
	return true;
}
void stopProcessing(const clap_plugin* p) {
	Probe& s = self(p);
	s.processing = false;
	++s.report.stopProcessing;
	journal(s.serial, feathers::test::probe::kJournalStopProcessing);
	s.report.stopProcessingThread = probe::thisThread();
}
void reset(const clap_plugin*) {}
clap_process_status process(const clap_plugin* p, const clap_process* in) {
	Probe& s = self(p);
	if (!s.active || !s.processing || in->audio_inputs_count < 1 || in->audio_outputs_count < 1) {
		++s.report.processRefused;
		return CLAP_PROCESS_ERROR;
	}
	takeEvents(s, in->in_events);
	sendPending(s, in->out_events);
	s.report.processIsAudio = askHost(p, true);
	s.report.processIsMain = askHost(p, false);
	if (s.wantCallback) {
		s.wantCallback = false;
		s.host->request_callback(s.host);
	}
	if (s.wantProcessAlways) {
		s.host->request_process(s.host);
	}
	const float g = static_cast<float>(s.gain + s.gainMod);
	for (uint32_t ch = 0; ch < 2 && gWriteOutput.load() != 0; ++ch) {
		const float* src = in->audio_inputs[0].data32[ch];
		float* dst = in->audio_outputs[0].data32[ch];
		for (uint32_t i = 0; i < in->frames_count; ++i) {
			dst[i] = src[i] * g;
		}
	}
	if (s.ringWait > 0) {
		--s.ringWait;
	}
	else if (s.ring != 0.0) {
		const float level = static_cast<float>(s.ring);
		for (uint32_t ch = 0; ch < 2; ++ch) {
			float* dst = in->audio_outputs[0].data32[ch];
			for (uint32_t i = 0; i < in->frames_count; ++i) {
				dst[i] += level;
			}
		}
		s.ring *= s.ringDecay;
	}
	if (s.report.logged < probe::kMaxLoggedCalls) {
		s.report.frames[s.report.logged] = in->frames_count;
		s.report.processThread[s.report.logged] = probe::thisThread();
		++s.report.logged;
	}
	++s.report.process;
	s.report.lastInputPorts = in->audio_inputs_count;
	// THE TRANSPORT THE HOST HANDED THIS BLOCK, by value (a null pointer is recorded as not seen).
	if (in->transport != nullptr) {
		const clap_event_transport& t = *in->transport;
		s.report.transportSeen = true;
		s.report.transportFlags = t.flags;
		s.report.transportTempo = t.tempo;
		s.report.lastTempo = t.tempo;
		s.report.transportBeats = static_cast<double>(t.song_pos_beats) / static_cast<double>(CLAP_BEATTIME_FACTOR);
		s.report.transportSeconds = static_cast<double>(t.song_pos_seconds) / static_cast<double>(CLAP_SECTIME_FACTOR);
		s.report.sigNum = t.tsig_num;
		s.report.sigDen = t.tsig_denom;
		s.report.barStartBeats = static_cast<double>(t.bar_start) / static_cast<double>(CLAP_BEATTIME_FACTOR);
		s.report.barNumber = static_cast<uint32_t>(t.bar_number);
	}
	else {
		s.report.transportSeen = false;
		s.report.lastTempo = -1.0;
	}
	if (in->audio_inputs_count > 1) {
		// THE SIDECHAIN PORT'S PEAK, and its channel count: the host's extra input must be readable and silent.
		const clap_audio_buffer& sc = in->audio_inputs[1];
		s.report.sidechainChannels = sc.channel_count;
		bool valid = sc.data32 != nullptr;
		for (uint32_t c = 0; sc.data32 != nullptr && c < sc.channel_count; ++c) {
			valid = valid && sc.data32[c] != nullptr;
		}
		s.report.sidechainValid = valid;
		float peak = 0.0f;
		for (uint32_t c = 0; sc.data32 != nullptr && c < sc.channel_count; ++c) {
			for (uint32_t i = 0; sc.data32[c] != nullptr && i < in->frames_count; ++i) {
				peak = std::max(peak, std::fabs(sc.data32[c][i]));
			}
		}
		s.report.sidechainPeak = peak;
	}
	if (in->audio_outputs_count > 1) {
		// THE AUXILIARY OUTPUT is written (ones) over the whole block: a host must have given it room.
		const clap_audio_buffer& aux = in->audio_outputs[1];
		s.report.auxOutputChannels = aux.channel_count;
		bool auxOk = aux.data32 != nullptr;
		for (uint32_t c = 0; aux.data32 != nullptr && c < aux.channel_count; ++c) {
			auxOk = auxOk && aux.data32[c] != nullptr;
		}
		s.report.auxValid = auxOk;
		for (uint32_t c = 0; aux.data32 != nullptr && c < aux.channel_count; ++c) {
			for (uint32_t i = 0; aux.data32[c] != nullptr && i < in->frames_count; ++i) {
				aux.data32[c][i] = 1.0f;
			}
		}
	}
	return CLAP_PROCESS_CONTINUE;
}
#if defined(FEATHERS_PROBE_MOD_OUTPUTS)
// THE MODULATION OUTPUTS (mod-outputs, `guest/mod_outputs.h`): the ramp and the bipolar swing of `probe_ext.h`, each a function of how many process calls the
// probe has answered, read by the host right after the call.
uint32_t modCount(void* ctx) { return static_cast<Probe*>(ctx)->swingGone ? 1u : 2u; }
/// WHAT THE PROBE READ OF ITS HOST'S SIDE (the table, and what it honours), asked as a plugin would at init.
void readModHost(Probe& s) {
	const auto* h = static_cast<const optin_host_mod_outputs*>(s.host->get_extension(s.host, OPTIN_EXT_MOD_OUTPUTS_HOST));
	s.report.modHostSeen = h != nullptr && h->size >= sizeof(*h);
	s.report.modHostFlags = s.report.modHostSeen ? h->flags : 0xFFFFFFFFu;
}
bool modInfo(void* ctx, uint32_t index, optin_mod_output_info* out) {
	readModHost(*static_cast<Probe*>(ctx));
	if (index >= modCount(ctx) || out == nullptr) {
		return false;
	}
	out->size = sizeof(*out);
	out->id = index == 0 ? probe::kRampOutputId : probe::kSwingOutputId;
	out->flags = index == 0 ? 0u : OPTIN_MOD_OUTPUTS_BIPOLAR | (static_cast<Probe*>(ctx)->swingPair ? OPTIN_MOD_OUTPUTS_STEREO : 0u);
	out->color = optin_rgb8 { 0x40, 0x80, 0xC0, 0 };
	std::snprintf(out->name, sizeof(out->name), "%s", index == 0 ? "Ramp" : "Swing");
	return true;
}
uint32_t modValues(void* ctx, float* out, uint32_t capacity) {
	const Probe& s = *static_cast<Probe*>(ctx);
	const uint32_t n = std::min(capacity, modCount(ctx));
	if (n > 0) {
		out[0] = probe::rampValue(s.report.process);
	}
	if (n > 1) {
		out[1] = probe::swingValue(s.report.process);
	}
	if (s.swingPair && n == 2 && capacity > 2) {
		out[2] = probe::swingRight(s.report.process);
		return 3;
	}
	return n;
}
void stereoSwing(const clap_plugin* p, bool pair) {
	Probe& s = self(p);
	s.swingPair = pair;
	const auto* h = static_cast<const optin_host_mod_outputs*>(s.host->get_extension(s.host, OPTIN_EXT_MOD_OUTPUTS_HOST));
	if (h != nullptr && h->size >= sizeof(*h) && h->changed != nullptr) {
		h->changed(h->ctx);
	}
}
void dropSwing(const clap_plugin* p) {
	Probe& s = self(p);
	s.swingGone = true;
	const auto* h = static_cast<const optin_host_mod_outputs*>(s.host->get_extension(s.host, OPTIN_EXT_MOD_OUTPUTS_HOST));
	if (h != nullptr && h->size >= sizeof(*h) && h->changed != nullptr) {
		h->changed(h->ctx);
	}
}
#else
void dropSwing(const clap_plugin*) {}
void stereoSwing(const clap_plugin*, bool) {}
#endif

const void* extension(const clap_plugin* plugin, const char* id) {
#if defined(FEATHERS_PROBE_MOD_OUTPUTS)
	if (std::strcmp(id, OPTIN_EXT_MOD_OUTPUTS) == 0) {
		return &self(plugin).modOutputs;
	}
#endif
	if (std::strcmp(id, OPTIN_EXT_DECLARATION) == 0) {
		return self(plugin).declared != 0 ? &self(plugin).declaration : nullptr;
	}
	if (std::strcmp(id, CLAP_EXT_AUDIO_PORTS) == 0) {
		return &kAudioPorts;
	}
	if (std::strcmp(id, CLAP_EXT_PARAMS) == 0) {
		return &kParams;
	}
#if defined(__linux__) && !defined(FEATHERS_PROBE_NO_GUI) // the "other" probe has no editor at all
	if (std::strcmp(id, CLAP_EXT_GUI) == 0) {
		return &kGui;
	}
#endif
	if (std::strcmp(id, CLAP_EXT_LATENCY) == 0) {
		return &kLatency;
	}
	if (std::strcmp(id, CLAP_EXT_TAIL) == 0) {
		return self(plugin).hasTail ? &kTail : nullptr;
	}
	if (std::strcmp(id, CLAP_EXT_PARAM_INDICATION) == 0) {
		return &kIndication;
	}
	if (std::strcmp(id, CLAP_EXT_TIMER_SUPPORT) == 0) {
		return &kTimerSupport;
	}
	if (std::strcmp(id, CLAP_EXT_POSIX_FD_SUPPORT) == 0) {
		return &kFdSupport;
	}
	if (std::strcmp(id, CLAP_EXT_STATE) == 0) {
		return &kState;
	}
	if (std::strcmp(id, probe::kExtensionId) == 0) {
		return &kProbeExt;
	}
	return nullptr;
}

// --- the factory and the entry ---
#ifdef FEATHERS_PROBE_SECOND_ID
uint32_t factoryCount(const clap_plugin_factory*) { return 2; }
const clap_plugin_descriptor* factoryDescriptor(const clap_plugin_factory*, uint32_t index) {
	return index == 0 ? &kDescriptor : index == 1 ? &kDescriptorSecond : nullptr;
}
#else
uint32_t factoryCount(const clap_plugin_factory*) { return 1; }
const clap_plugin_descriptor* factoryDescriptor(const clap_plugin_factory*, uint32_t index) { return index == 0 ? &kDescriptor : nullptr; }
#endif
const clap_plugin* factoryCreate(const clap_plugin_factory*, const clap_host* host, const char* id) {
	if (id == nullptr) {
		return nullptr;
	}
	const clap_plugin_descriptor* chosen = nullptr;
	if (std::strcmp(id, probe::kPluginId) == 0) {
		chosen = &kDescriptor;
	}
#ifdef FEATHERS_PROBE_SECOND_ID
	else if (std::strcmp(id, FEATHERS_PROBE_SECOND_ID) == 0) {
		chosen = &kDescriptorSecond;
	}
#endif
	if (chosen == nullptr) {
		return nullptr;
	}
	const uint32_t serial = ++gCreated;
	auto* s = new Probe();
	s->serial = serial;
	++gLive;
	s->host = host;
	s->plugin.desc = chosen;
	s->plugin.plugin_data = s;
	s->plugin.init = init;
	s->plugin.destroy = destroy;
	s->plugin.activate = activate;
	s->plugin.deactivate = deactivate;
	s->plugin.start_processing = startProcessing;
	s->plugin.stop_processing = stopProcessing;
	s->plugin.reset = reset;
	s->plugin.process = process;
	s->plugin.get_extension = extension;
	s->plugin.on_main_thread = onMainThread;
	s->declared = std::min(gDeclare.load(), 9u);
	s->declaration = optin_plugin_declaration { sizeof(optin_plugin_declaration), s, declCount, declInfo, declChoice, declSources, declSource, declValues, declNone, declNoKey };
	gLast = &s->plugin;
#if defined(FEATHERS_PROBE_MOD_OUTPUTS)
	s->modOutputs = optin_plugin_mod_outputs { gModTableSize.load() != 0 ? gModTableSize.load() : static_cast<uint32_t>(sizeof(optin_plugin_mod_outputs)), s, modCount, modInfo, modValues };
#endif
	return &s->plugin;
}
const clap_plugin_factory kFactory { factoryCount, factoryDescriptor, factoryCreate };

// HOW OFTEN THE MODULE'S ENTRY WAS INITIALISED in this process (read through `feathers_probe_entry_inits`): a scan that reuses its cache does not move it.
std::atomic<uint32_t> gEntryInits { 0 };
#ifdef FEATHERS_PROBE_THREAD_IN_ENTRY
// THE THREAD THAT RAN THE ENTRY'S INIT (read through `feathers_probe_entry_thread`): a plugin's code runs only on the main thread, whichever thread decided to open the file.
std::atomic<uint64_t> gEntryThread { 0 };
#endif
bool entryInit(const char*) {
	++gEntryInits;
#ifdef FEATHERS_PROBE_THREAD_IN_ENTRY
	gEntryThread.store(probe::currentThreadToken());
#if defined(__linux__)
	// WHAT A PLUGIN BUILT ON A WINDOW LIBRARY MAY DO AT INIT: ask Xlib for threads and open a connection (the probe's own, closed again). Where there is no display it does nothing.
	// (Xlib is Linux's: elsewhere the probe still records the thread that ran the init and skips only these calls.)
	(void)XInitThreads();
	if (Display* display = XOpenDisplay(nullptr); display != nullptr) {
		XCloseDisplay(display);
	}
#endif
#endif
#ifdef FEATHERS_PROBE_ABORT_IN_ENTRY
	std::abort(); // the crashing plugin of the sentinel cases: the process ends here
#endif
	return true;
}
void entryDeinit() {}
const void* entryFactory(const char* id) { return std::strcmp(id, CLAP_PLUGIN_FACTORY_ID) == 0 ? &kFactory : nullptr; }

} // namespace

extern "C" {
CLAP_EXPORT const clap_plugin_entry clap_entry = { CLAP_VERSION_INIT, entryInit, entryDeinit, entryFactory };
}

extern "C" {
CLAP_EXPORT uint32_t feathers_probe_entry_inits() { return gEntryInits.load(); }
#ifdef FEATHERS_PROBE_THREAD_IN_ENTRY
CLAP_EXPORT uint64_t feathers_probe_entry_thread() { return gEntryThread.load(); }
#endif
CLAP_EXPORT uint32_t feathers_probe_plugins_created() { return gCreated.load(); }
CLAP_EXPORT int32_t feathers_probe_live() { return gLive.load(); }
CLAP_EXPORT int32_t feathers_probe_editors_live() { return gEditorsLive.load(); }
/// The journal's events so far (all of them), with the first `capacity` written to `out`.
CLAP_EXPORT uint32_t feathers_probe_journal(uint32_t* out, uint32_t capacity) {
	const uint32_t n = gJournalCount.load();
	for (uint32_t i = 0; i < n && i < capacity && i < kJournal; ++i) {
		out[i] = gJournal[i].load();
	}
	return n;
}
// THE LAST PLUGIN CREATED, DRIVEN FROM OUTSIDE ITS HOST: a touch in its window (`touchFromGui`), the ask-in-every-block switch, and how many events still wait.
CLAP_EXPORT void feathers_probe_ring_last(double level, double decayPerBlock, uint32_t afterBlocks) {
	if (gLast != nullptr) {
		setRing(gLast, level, decayPerBlock, afterBlocks);
	}
}
CLAP_EXPORT void feathers_probe_touch_last(uint32_t id) {
	if (gLast != nullptr) {
		touchFromGui(gLast, id);
	}
}
CLAP_EXPORT void feathers_probe_ask_every_block(uint32_t on) {
	if (gLast != nullptr) {
		askProcessEveryBlock(gLast, on != 0);
	}
}
CLAP_EXPORT void feathers_probe_extra_params(uint32_t n) { gExtraParams.store(n); }
CLAP_EXPORT void feathers_probe_state_mode(uint32_t mode) { gStateMode.store(mode); }
CLAP_EXPORT void feathers_probe_state_save_fails(uint32_t fails) { gStateSaveFails.store(fails); }
/// 0: the probe's process leaves its output alone (the host's buffer is all it has).
CLAP_EXPORT void feathers_probe_write_output(uint32_t on) { gWriteOutput.store(on); }
CLAP_EXPORT void feathers_probe_declare(uint32_t variant) { gDeclare.store(variant); }
/// The size the next instance's mod-outputs table says it is (0: the header's own), as a plugin built with another header's would.
CLAP_EXPORT void feathers_probe_mod_table_size(uint32_t bytes) { gModTableSize.store(bytes); }
CLAP_EXPORT bool feathers_probe_control(uint32_t index, feathers::test::probe::ControlSeen* out) {
	if (gLast == nullptr || index >= feathers::test::probe::kMaxSeenControls || out == nullptr) {
		return false;
	}
	*out = self(gLast).seen[index];
	return true;
}
#if defined(__linux__) && !defined(FEATHERS_PROBE_NO_GUI)
CLAP_EXPORT void feathers_probe_refuse_scale(bool refuse) { gRefuseScale.store(refuse); }
CLAP_EXPORT void feathers_probe_refuse_activate_above(double rate) { gRefuseActivateAbove.store(rate); }
#endif
CLAP_EXPORT uint32_t feathers_probe_pending() { return gLast != nullptr ? self(gLast).pendingCount : 0u; }
}
