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

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

// A STEREO GAIN AS A CLAP PLUGIN, built by the tests as a .clap module and loaded through the real entry point. It does one
// thing (multiply by its Gain parameter, id 7, default 0.5, range 0..2) and refuses what a CLAP host must not do: it answers
// `process` only while active AND started, so a host that skips `activate` or `start_processing` gets CLAP_PROCESS_ERROR.

namespace probe = feathers::test::probe;

namespace {

struct Probe {
	clap_plugin plugin {};
	const clap_host* host = nullptr;
	bool active = false;
	bool processing = false;
	double gain = probe::kGainDefault;
	/// THE GAIN'S MODULATION OFFSET (CLAP_EVENT_PARAM_MOD): the sounding gain is gain + gainMod, and the stored gain never moves.
	double gainMod = 0.0;
	probe::Report report {};
};

Probe& self(const clap_plugin* p) { return *static_cast<Probe*>(p->plugin_data); }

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
uint32_t portCount(const clap_plugin*, bool isInput) { return isInput ? 2 : 1; }
#else
uint32_t portCount(const clap_plugin*, bool) { return 1; }
#endif
bool portInfo(const clap_plugin*, uint32_t index, bool isInput, clap_audio_port_info* info) {
	if (index != 0 && !(isInput && index == 1 && portCount(nullptr, true) == 2)) {
		return false;
	}
	*info = {};
	info->id = index;
	std::strncpy(info->name, isInput ? (index == 0 ? "in" : "sidechain") : "out", sizeof(info->name) - 1);
	info->channel_count = 2;
	info->flags = index == 0 ? CLAP_AUDIO_PORT_IS_MAIN : 0;
	info->port_type = CLAP_PORT_STEREO;
	info->in_place_pair = CLAP_INVALID_ID;
	return true;
}
const clap_plugin_audio_ports kAudioPorts { portCount, portInfo };

// --- params: the gain ---
uint32_t paramCount(const clap_plugin*) { return 1; }
bool paramInfo(const clap_plugin*, uint32_t index, clap_param_info* info) {
	if (index != 0) {
		return false;
	}
	*info = {};
	info->id = probe::kGainParamId;
	info->flags = CLAP_PARAM_IS_AUTOMATABLE | CLAP_PARAM_IS_MODULATABLE;
	std::strncpy(info->name, "Gain", sizeof(info->name) - 1);
	info->min_value = probe::kGainMin;
	info->max_value = probe::kGainMax;
	info->default_value = probe::kGainDefault;
	return true;
}
bool paramValue(const clap_plugin* p, clap_id id, double* out) {
	if (id != probe::kGainParamId) {
		return false;
	}
	*out = self(p).gain;
	return true;
}
bool paramText(const clap_plugin*, clap_id, double value, char* out, uint32_t size) {
	std::snprintf(out, size, "%.3f", value);
	return true;
}
bool paramFromText(const clap_plugin*, clap_id, const char*, double*) { return false; }
void takeEvents(Probe& s, const clap_input_events* events) {
	if (events == nullptr) {
		return;
	}
	for (uint32_t i = 0; i < events->size(events); ++i) {
		const clap_event_header* h = events->get(events, i);
		if (h != nullptr && h->space_id == CLAP_CORE_EVENT_SPACE_ID && h->type == CLAP_EVENT_PARAM_MOD) {
			const auto* e = reinterpret_cast<const clap_event_param_mod*>(h);
			if (e->param_id == probe::kGainParamId) {
				s.gainMod = e->amount;
			}
		}
		if (h != nullptr && h->space_id == CLAP_CORE_EVENT_SPACE_ID && h->type == CLAP_EVENT_PARAM_VALUE) {
			const auto* e = reinterpret_cast<const clap_event_param_value*>(h);
			if (e->param_id == probe::kGainParamId) {
				s.gain = e->value;
			}
		}
	}
}
void paramFlush(const clap_plugin* p, const clap_input_events* in, const clap_output_events*) { takeEvents(self(p), in); }
const clap_plugin_params kParams { paramCount, paramInfo, paramValue, paramText, paramFromText, paramFlush };

// --- state: the counter, behind a magic word, little-endian ---
constexpr uint32_t kStateMagic = 0x42525046u; // "FPRB"
bool stateSave(const clap_plugin* p, const clap_ostream* stream) {
	Probe& s = self(p);
	uint8_t bytes[8];
	for (int i = 0; i < 4; ++i) {
		bytes[i] = static_cast<uint8_t>((kStateMagic >> (8 * i)) & 0xFFu);
		bytes[4 + i] = static_cast<uint8_t>((s.report.counter >> (8 * i)) & 0xFFu);
	}
	++s.report.stateSaves;
	s.report.stateSaveThread = probe::thisThread();
	return stream->write(stream, bytes, sizeof(bytes)) == static_cast<int64_t>(sizeof(bytes));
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
	return true;
}
const clap_plugin_state kState { stateSave, stateLoad };

// --- the test extension ---
void reportOut(const clap_plugin* p, probe::Report* out) { *out = self(p).report; }
void setCounter(const clap_plugin* p, uint32_t value) { self(p).report.counter = value; }
const probe::Extension kProbeExt { reportOut, setCounter };

// --- the plugin ---
bool init(const clap_plugin* p) {
	++self(p).report.init;
	return true;
}
void destroy(const clap_plugin* p) {
	Probe* s = &self(p);
	++s->report.destroy;
	delete s;
}
bool activate(const clap_plugin* p, double rate, uint32_t minFrames, uint32_t maxFrames) {
	Probe& s = self(p);
	if (s.active) {
		return false; // activating twice is a host fault
	}
	s.active = true;
	++s.report.activate;
	s.report.activateThread = probe::thisThread();
	s.report.sampleRate = rate;
	s.report.minFrames = minFrames;
	s.report.maxFrames = maxFrames;
	return true;
}
void deactivate(const clap_plugin* p) {
	Probe& s = self(p);
	s.active = false;
	++s.report.deactivate;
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
	const float g = static_cast<float>(s.gain + s.gainMod);
	for (uint32_t ch = 0; ch < 2; ++ch) {
		const float* src = in->audio_inputs[0].data32[ch];
		float* dst = in->audio_outputs[0].data32[ch];
		for (uint32_t i = 0; i < in->frames_count; ++i) {
			dst[i] = src[i] * g;
		}
	}
	if (s.report.logged < probe::kMaxLoggedCalls) {
		s.report.frames[s.report.logged] = in->frames_count;
		s.report.processThread[s.report.logged] = probe::thisThread();
		++s.report.logged;
	}
	++s.report.process;
	s.report.lastInputPorts = in->audio_inputs_count;
	s.report.lastTempo = in->transport != nullptr ? in->transport->tempo : -1.0;
	if (in->audio_inputs_count > 1) {
		// THE SIDECHAIN PORT'S PEAK, and its channel count: the host's extra input must be readable and silent.
		s.report.sidechainChannels = in->audio_inputs[1].channel_count;
		float peak = 0.0f;
		for (uint32_t c = 0; c < in->audio_inputs[1].channel_count; ++c) {
			for (uint32_t i = 0; i < in->frames_count; ++i) {
				peak = std::max(peak, std::fabs(in->audio_inputs[1].data32[c][i]));
			}
		}
		s.report.sidechainPeak = peak;
	}
	return CLAP_PROCESS_CONTINUE;
}
const void* extension(const clap_plugin*, const char* id) {
	if (std::strcmp(id, CLAP_EXT_AUDIO_PORTS) == 0) {
		return &kAudioPorts;
	}
	if (std::strcmp(id, CLAP_EXT_PARAMS) == 0) {
		return &kParams;
	}
	if (std::strcmp(id, CLAP_EXT_STATE) == 0) {
		return &kState;
	}
	if (std::strcmp(id, probe::kExtensionId) == 0) {
		return &kProbeExt;
	}
	return nullptr;
}
void onMainThread(const clap_plugin*) {}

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
	auto* s = new Probe();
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
	return &s->plugin;
}
const clap_plugin_factory kFactory { factoryCount, factoryDescriptor, factoryCreate };

bool entryInit(const char*) { return true; }
void entryDeinit() {}
const void* entryFactory(const char* id) { return std::strcmp(id, CLAP_PLUGIN_FACTORY_ID) == 0 ? &kFactory : nullptr; }

} // namespace

extern "C" {
CLAP_EXPORT const clap_plugin_entry clap_entry = { CLAP_VERSION_INIT, entryInit, entryDeinit, entryFactory };
}
