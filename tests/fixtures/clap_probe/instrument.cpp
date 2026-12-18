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

#include "clap_probe/instrument_ext.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <numbers>

namespace inst = feathers::test::instrument;

// A POLYPHONIC INSTRUMENT AS A CLAP PLUGIN (see instrument_ext.h for its contract): a sine voice per note, sample-accurate, with the record of
// everything it was handed. One instance at a time per process is all a test makes, so its record is file-scope.

namespace {

constexpr uint32_t kMaxLog = 8192;
constexpr size_t kVoices = 64;

std::array<inst::Event, kMaxLog> gLog {};
uint32_t gLogged = 0;
uint64_t gFrames = 0;
uint32_t gBlocks = 0;
uint32_t gAudioInputs = 99;
float gInputPeak = 0.0f;
uint32_t gOutOfOrder = 0;
uint32_t gResets = 0;
uint32_t gLongest = 0;
double gRate = 48000.0;
double gFloor = 0.0;

struct Voice {
	bool on = false;
	bool releasing = false;
	int32_t id = -1;
	int16_t port = 0;
	int16_t channel = 0;
	int16_t key = 0;
	double phase = 0.0;
	double inc = 0.0;
	uint32_t fadeLeft = 0;
};
std::array<Voice, kVoices> gVoices {};

void resetAll() {
	for (Voice& v : gVoices) {
		v = Voice {};
	}
}

const char* const kFeatures[] = { CLAP_PLUGIN_FEATURE_INSTRUMENT, CLAP_PLUGIN_FEATURE_STEREO, nullptr };
const clap_plugin_descriptor kDescriptor {
	.clap_version = CLAP_VERSION_INIT,
	.id = inst::kPluginId,
	.name = "Feathers Instrument Probe",
	.vendor = "Owlet Records",
	.url = "",
	.manual_url = "",
	.support_url = "",
	.version = "1.0",
	.description = "a polyphonic sine instrument that records what it was handed",
	.features = kFeatures,
};

// THE VARIANT WITH AN AUDIO INPUT (an instrument that also takes audio, as a vocoder or Six Sines' own "Audio In" does): declared when this variable is set when the plugin is made.
// Set through an exported function, not the environment (a process's environment is not one thing on Windows: each C runtime keeps its own copy, and a probe with its own never sees the test's).
std::atomic<bool> gWithAudioInput { false };
bool withAudioInput() { return gWithAudioInput.load(); }
/// WHICH NOTE DIALECT THE NOTE PORT OFFERS (`feathers_probe_instrument_dialect`): 0 CLAP only (default), 1 MIDI only, 2 both, preferring MIDI.
std::atomic<uint32_t> gDialect { 0 };
/// WHAT THE INSTRUMENT DOES WITH AN AUDIO INPUT IT DECLARES (`feathers_probe_instrument_input_gain`): its output gets the input times this added, 0 (default) being a plugin that ignores it.
std::atomic<float> gInputGain { 0.0f };
/// THE OUTPUT IS EXACT SILENCE while notes are held (`feathers_probe_instrument_mute`): a held note under a closed filter, a sustained note nobody can hear. Its tail extension still says zero.
std::atomic<bool> gMute { false };
uint32_t audioPortsCount(const clap_plugin*, bool isInput) { return isInput ? (withAudioInput() ? 1u : 0u) : 1u; }
bool audioPortsGet(const clap_plugin*, uint32_t index, bool isInput, clap_audio_port_info* info) {
	if (index != 0 || (isInput && !withAudioInput())) {
		return false;
	}
	*info = {};
	info->id = isInput ? 1 : 0;
	std::strncpy(info->name, isInput ? "in" : "out", sizeof(info->name) - 1);
	info->flags = CLAP_AUDIO_PORT_IS_MAIN;
	info->channel_count = 2;
	info->port_type = CLAP_PORT_STEREO;
	info->in_place_pair = CLAP_INVALID_ID;
	return true;
}
const clap_plugin_audio_ports kAudioPorts { audioPortsCount, audioPortsGet };

uint32_t notePortsCount(const clap_plugin*, bool isInput) { return isInput ? 1u : 0u; }
bool notePortsGet(const clap_plugin*, uint32_t index, bool isInput, clap_note_port_info* info) {
	if (!isInput || index != 0) {
		return false;
	}
	*info = {};
	info->id = 0;
	const uint32_t dialect = gDialect.load();
	info->supported_dialects = dialect == 0 ? CLAP_NOTE_DIALECT_CLAP : dialect == 1 ? CLAP_NOTE_DIALECT_MIDI : (CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI);
	info->preferred_dialect = dialect == 0 ? CLAP_NOTE_DIALECT_CLAP : CLAP_NOTE_DIALECT_MIDI;
	std::strncpy(info->name, "notes", sizeof(info->name) - 1);
	return true;
}
const clap_plugin_note_ports kNotePorts { notePortsCount, notePortsGet };

// THE TAIL IT REPORTS IS ZERO WHILE ITS RELEASE RINGS: a plugin's own word about its tail cannot be what ends a host's wait.
uint32_t tailValue(const clap_plugin*) { return 0; }
const clap_plugin_tail kTail { tailValue };

uint32_t extLogged(const clap_plugin*) { return gLogged; }
void extEvent(const clap_plugin*, uint32_t i, inst::Event* out) {
	if (out != nullptr && i < gLogged) {
		*out = gLog[i];
	}
}
void extClear(const clap_plugin*) {
	gLogged = 0;
	gOutOfOrder = 0;
}
uint32_t extSounding(const clap_plugin*) {
	uint32_t n = 0;
	for (const Voice& v : gVoices) {
		n += v.on ? 1u : 0u;
	}
	return n;
}
uint32_t extAudioInputs(const clap_plugin*) { return gAudioInputs; }
float extInputPeak(const clap_plugin*) { return gInputPeak; }
uint32_t extOutOfOrder(const clap_plugin*) { return gOutOfOrder; }
uint32_t extResets(const clap_plugin*) { return gResets; }
uint32_t extBlocks(const clap_plugin*) { return gBlocks; }
uint32_t extLongest(const clap_plugin*) { return gLongest; }
void extSetFloor(const clap_plugin*, double v) { gFloor = v; }
const inst::Extension kExtension { extLogged, extEvent, extClear, extSounding, extAudioInputs, extOutOfOrder, extResets, extBlocks, extLongest, extSetFloor, extInputPeak };

void render(float* l, float* r, uint32_t from, uint32_t to) {
	for (Voice& v : gVoices) {
		if (!v.on) {
			continue;
		}
		for (uint32_t i = from; i < to; ++i) {
			float gain = static_cast<float>(inst::kAmplitude);
			if (v.releasing) {
				gain *= static_cast<float>(v.fadeLeft) / static_cast<float>(inst::kReleaseSamples);
				if (v.fadeLeft == 0) {
					v.on = false;
					break;
				}
				--v.fadeLeft;
			}
			const auto s = static_cast<float>(std::cos(v.phase)) * gain;
			l[i] += s;
			r[i] += s;
			v.phase += v.inc;
		}
	}
}

void handle(const clap_event_header* h, uint32_t blockFrames) {
	(void)blockFrames;
	inst::Event e;
	e.type = h->type;
	e.time = h->time;
	e.frame = gFrames + h->time;
	e.block = gBlocks;
	// A MIDI note on / off (a status of 0x9n with a velocity, 0x8n, or 0x9n with velocity 0) is read as the same note, with the key and channel its bytes carry and no id.
	clap_event_note fromMidi {};
	uint16_t noteType = h->type;
	if (h->type == CLAP_EVENT_MIDI) {
		const auto* m = reinterpret_cast<const clap_event_midi*>(h);
		const uint8_t status = m->data[0] & 0xf0;
		e.midi = { m->data[0], m->data[1], m->data[2] };
		if (status != 0x80 && status != 0x90) {
			// A CONTROLLER (or any MIDI message that is not a note): recorded with its bytes and time, and nothing else is done with it.
			e.port = static_cast<int16_t>(m->port_index);
			e.channel = static_cast<int16_t>(m->data[0] & 0x0f);
			e.key = -1;
			if (gLogged < kMaxLog) {
				gLog[gLogged++] = e;
			}
			return;
		}
		noteType = (status == 0x90 && m->data[2] > 0) ? CLAP_EVENT_NOTE_ON : CLAP_EVENT_NOTE_OFF;
		fromMidi.header = *h;
		fromMidi.note_id = -1;
		fromMidi.port_index = static_cast<int16_t>(m->port_index);
		fromMidi.channel = static_cast<int16_t>(m->data[0] & 0x0f);
		fromMidi.key = static_cast<int16_t>(m->data[1]);
		fromMidi.velocity = m->data[2] / 127.0;
	}
	if (noteType == CLAP_EVENT_NOTE_ON || noteType == CLAP_EVENT_NOTE_OFF || noteType == CLAP_EVENT_NOTE_CHOKE || noteType == CLAP_EVENT_NOTE_END) {
		const auto* n = h->type == CLAP_EVENT_MIDI ? &fromMidi : reinterpret_cast<const clap_event_note*>(h);
		e.noteId = n->note_id;
		e.port = n->port_index;
		e.channel = n->channel;
		e.key = n->key;
		e.value = n->velocity;
		if (noteType == CLAP_EVENT_NOTE_ON) {
			Voice* free = nullptr;
			for (Voice& v : gVoices) {
				if (!v.on) {
					free = &v;
					break;
				}
			}
			if (free == nullptr) {
				free = &gVoices[0];
			}
			*free = Voice {};
			free->on = true;
			free->id = n->note_id;
			free->port = n->port_index;
			free->channel = n->channel;
			free->key = n->key;
			free->inc = 2.0 * std::numbers::pi * 440.0 * std::pow(2.0, (n->key - 69) / 12.0) / gRate;
		}
		else {
			// CLAP'S WILDCARDS: -1 in the id, port, channel or key is any.
			for (Voice& v : gVoices) {
				if (v.on && !v.releasing && (n->note_id < 0 || v.id == n->note_id) && (n->port_index < 0 || v.port == n->port_index)
				    && (n->channel < 0 || v.channel == n->channel) && (n->key < 0 || v.key == n->key)) {
					if (noteType == CLAP_EVENT_NOTE_CHOKE) {
						v.on = false;
					}
					else {
						v.releasing = true;
						v.fadeLeft = inst::kReleaseSamples;
					}
				}
			}
		}
	}
	else if (h->type == CLAP_EVENT_NOTE_EXPRESSION) {
		const auto* x = reinterpret_cast<const clap_event_note_expression*>(h);
		e.noteId = x->note_id;
		e.port = x->port_index;
		e.channel = x->channel;
		e.key = x->key;
		e.expressionId = x->expression_id;
		e.value = x->value;
	}
	else {
		return; // not a note event: not recorded
	}
	if (gLogged < kMaxLog) {
		gLog[gLogged++] = e;
	}
}

bool pluginInit(const clap_plugin*) { return true; }
void pluginDestroy(const clap_plugin* plugin) { delete plugin; }
bool pluginActivate(const clap_plugin*, double sampleRate, uint32_t, uint32_t) {
	gRate = sampleRate;
	gFrames = 0;
	gBlocks = 0;
	gLogged = 0;
	gOutOfOrder = 0;
	gResets = 0;
	gLongest = 0;
	gFloor = 0.0;
	resetAll();
	return true;
}
void pluginDeactivate(const clap_plugin*) { resetAll(); }
bool pluginStartProcessing(const clap_plugin*) { return true; }
void pluginStopProcessing(const clap_plugin*) {}
void pluginReset(const clap_plugin*) {
	++gResets;
	resetAll();
}
clap_process_status pluginProcess(const clap_plugin*, const clap_process* p) {
	gAudioInputs = p->audio_inputs_count;
	gInputPeak = 0.0f;
	for (uint32_t i = 0; i < p->audio_inputs_count; ++i) {
		for (uint32_t c = 0; c < p->audio_inputs[i].channel_count; ++c) {
			const float* in = p->audio_inputs[i].data32 != nullptr ? p->audio_inputs[i].data32[c] : nullptr;
			for (uint32_t k = 0; in != nullptr && k < p->frames_count; ++k) {
				gInputPeak = std::max(gInputPeak, std::fabs(in[k]));
			}
		}
	}
	gLongest = std::max(gLongest, p->frames_count);
	float* l = p->audio_outputs[0].data32[0];
	float* r = p->audio_outputs[0].data32[1];
	std::fill(l, l + p->frames_count, 0.0f);
	std::fill(r, r + p->frames_count, 0.0f);
	const uint32_t n = p->in_events->size(p->in_events);
	uint32_t pos = 0;
	uint32_t last = 0;
	for (uint32_t i = 0; i < n; ++i) {
		const clap_event_header* h = p->in_events->get(p->in_events, i);
		if (h == nullptr || h->space_id != CLAP_CORE_EVENT_SPACE_ID) {
			continue;
		}
		if (h->time < last) {
			++gOutOfOrder;
		}
		last = std::max(last, h->time);
		const uint32_t at = std::min(h->time, p->frames_count);
		render(l, r, pos, at);
		pos = std::max(pos, at);
		handle(h, p->frames_count);
	}
	render(l, r, pos, p->frames_count);
	if (gFloor != 0.0) {
		for (uint32_t i = 0; i < p->frames_count; ++i) {
			l[i] += static_cast<float>(gFloor);
			r[i] += static_cast<float>(gFloor);
		}
	}
	const float gain = gInputGain.load();
	if (gain != 0.0f && p->audio_inputs_count > 0 && p->audio_inputs[0].channel_count >= 2) {
		for (uint32_t i = 0; i < p->frames_count; ++i) {
			l[i] += gain * p->audio_inputs[0].data32[0][i];
			r[i] += gain * p->audio_inputs[0].data32[1][i];
		}
	}
	if (gMute.load()) {
		std::fill(l, l + p->frames_count, 0.0f);
		std::fill(r, r + p->frames_count, 0.0f);
	}
	gFrames += p->frames_count;
	++gBlocks;
	return CLAP_PROCESS_CONTINUE;
}
const void* pluginExtension(const clap_plugin*, const char* id) {
	if (std::strcmp(id, CLAP_EXT_AUDIO_PORTS) == 0) {
		return &kAudioPorts;
	}
	if (std::strcmp(id, CLAP_EXT_NOTE_PORTS) == 0) {
		return &kNotePorts;
	}
	if (std::strcmp(id, CLAP_EXT_TAIL) == 0) {
		return &kTail;
	}
	if (std::strcmp(id, inst::kExtensionId) == 0) {
		return &kExtension;
	}
	return nullptr;
}
void pluginOnMainThread(const clap_plugin*) {}

uint32_t factoryCount(const clap_plugin_factory*) { return 1; }
const clap_plugin_descriptor* factoryDescriptor(const clap_plugin_factory*, uint32_t index) { return index == 0 ? &kDescriptor : nullptr; }
const clap_plugin* factoryCreate(const clap_plugin_factory*, const clap_host*, const char* id) {
	if (id == nullptr || std::strcmp(id, inst::kPluginId) != 0) {
		return nullptr;
	}
	auto* plugin = new clap_plugin {};
	plugin->desc = &kDescriptor;
	plugin->plugin_data = nullptr;
	plugin->init = pluginInit;
	plugin->destroy = pluginDestroy;
	plugin->activate = pluginActivate;
	plugin->deactivate = pluginDeactivate;
	plugin->start_processing = pluginStartProcessing;
	plugin->stop_processing = pluginStopProcessing;
	plugin->reset = pluginReset;
	plugin->process = pluginProcess;
	plugin->get_extension = pluginExtension;
	plugin->on_main_thread = pluginOnMainThread;
	return plugin;
}
const clap_plugin_factory kFactory { factoryCount, factoryDescriptor, factoryCreate };

bool entryInit(const char*) { return true; }
void entryDeinit() {}
const void* entryFactory(const char* id) { return std::strcmp(id, CLAP_PLUGIN_FACTORY_ID) == 0 ? &kFactory : nullptr; }

} // namespace

/// THE VARIANT WITH AN AUDIO INPUT (`feathers_probe_instrument_audio_in`): from the next plugin made on, an instrument that also declares one stereo audio input; 0 puts it back.
extern "C" CLAP_EXPORT void feathers_probe_instrument_audio_in(uint32_t on) { gWithAudioInput.store(on != 0); }
/// THE INPUT GAIN (`feathers_probe_instrument_input_gain`) and THE MUTE (`feathers_probe_instrument_mute`), each live from the next block; 0 puts them back.
extern "C" CLAP_EXPORT void feathers_probe_instrument_input_gain(float gain) { gInputGain.store(gain); }
extern "C" CLAP_EXPORT void feathers_probe_instrument_mute(uint32_t on) { gMute.store(on != 0); }
/// THE NOTE DIALECT THE NOTE PORT OFFERS from the next activate on (0 CLAP, 1 MIDI only, 2 both preferring MIDI).
extern "C" CLAP_EXPORT void feathers_probe_instrument_dialect(uint32_t dialect) { gDialect.store(dialect); }
extern "C" CLAP_EXPORT const clap_plugin_entry clap_entry = { CLAP_VERSION_INIT, entryInit, entryDeinit, entryFactory };
/// THE RECORD, READ WITHOUT THE PLUGIN'S POINTER (a probe hosted deep inside another plugin, where the test cannot reach the instance): the file-scope log the extension reads.
extern "C" CLAP_EXPORT uint32_t feathers_probe_instrument_logged() { return gLogged; }
extern "C" CLAP_EXPORT void feathers_probe_instrument_event(uint32_t index, inst::Event* out) {
	if (out != nullptr) {
		*out = index < gLogged ? gLog[index] : inst::Event {};
	}
}
