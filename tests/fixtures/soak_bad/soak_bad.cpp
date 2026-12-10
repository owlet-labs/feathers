/*
 * Copyright © 2026 Owlet Records
 *
 * This file is part of Feathers.
 *
 * Feathers is free software: you can redistribute it and/or modify it under the
 * terms of the GNU General Public License as published by the Free Software Foundation,
 * either version 3 of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 * without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with this program.
 * If not, see <https://www.gnu.org/licenses/>.
 */

// THE SOAK BATTERY'S OWN TEST PLUGINS: one .clap file whose factory offers a plugin for every way a plugin can go wrong, chosen by id, and one that behaves. tests/soak-host-check.sh
// runs tools/soak-host over it and asserts the row each one must get, so the tool's verdicts are known to be able to come out as CRASH, HANG and FAIL.

#include <clap/clap.h>

#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

namespace {

enum class Mode { Good, CrashProcess, HangProcess, NotANumber, EndlessTail, Denormals, CrashDestroy, ParamNotANumber, StateForgets, TooSlow };

struct Spec {
	const char* id;
	const char* name;
	Mode mode;
};

constexpr Spec kSpecs[] = {
	{ "test.feathers.soak.good", "Soak Good", Mode::Good },
	{ "test.feathers.soak.crash-process", "Soak Crash In Process", Mode::CrashProcess },
	{ "test.feathers.soak.hang-process", "Soak Hang In Process", Mode::HangProcess },
	{ "test.feathers.soak.nan", "Soak Not A Number", Mode::NotANumber },
	{ "test.feathers.soak.endless-tail", "Soak Endless Tail", Mode::EndlessTail },
	{ "test.feathers.soak.denormals", "Soak Denormals", Mode::Denormals },
	{ "test.feathers.soak.crash-destroy", "Soak Crash In Destroy", Mode::CrashDestroy },
	{ "test.feathers.soak.param-nan", "Soak Parameter Not A Number", Mode::ParamNotANumber },
	{ "test.feathers.soak.state-forgets", "Soak State Forgets", Mode::StateForgets },
	{ "test.feathers.soak.too-slow", "Soak Too Slow", Mode::TooSlow },
};

const char* const kFeatures[] = { CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, CLAP_PLUGIN_FEATURE_UTILITY, nullptr };

clap_plugin_descriptor gDescriptors[std::size(kSpecs)];

struct Plug {
	clap_plugin plugin {};
	const clap_host* host = nullptr;
	Mode mode = Mode::Good;
	double gain = 1.0;
	double trigger = 0.0;
	uint32_t blocks = 0;
	double rate = 48000.0;
	float ring = 0.0f;
	std::chrono::steady_clock::time_point due {}; // TooSlow: when the block in hand is due (one schedule for the whole run, see process)
	bool paced = false;
};

Plug& of(const clap_plugin* p) { return *static_cast<Plug*>(p->plugin_data); }

// ---- params ------------------------------------------------------------------------------------------------------------------------------------------------------

const clap_plugin_params kParams {
	[](const clap_plugin*) -> uint32_t { return 2; },
	[](const clap_plugin*, uint32_t i, clap_param_info* info) -> bool {
		if (i > 1) {
			return false;
		}
		*info = {};
		info->id = i + 1;
		info->flags = i == 0 ? CLAP_PARAM_IS_AUTOMATABLE | CLAP_PARAM_IS_MODULATABLE : CLAP_PARAM_IS_AUTOMATABLE | CLAP_PARAM_IS_STEPPED;
		std::snprintf(info->name, sizeof(info->name), "%s", i == 0 ? "Gain" : "Trigger");
		info->min_value = 0.0;
		info->max_value = i == 0 ? 2.0 : 1.0;
		info->default_value = i == 0 ? 1.0 : 0.0;
		return true;
	},
	[](const clap_plugin* p, clap_id id, double* value) -> bool {
		if (id != 1 && id != 2) {
			return false;
		}
		*value = id == 1 ? of(p).gain : of(p).trigger;
		return true;
	},
	[](const clap_plugin*, clap_id, double value, char* out, uint32_t size) -> bool {
		std::snprintf(out, size, "%g", value);
		return true;
	},
	[](const clap_plugin*, clap_id, const char*, double*) -> bool { return false; },
	[](const clap_plugin*, const clap_input_events*, const clap_output_events*) {},
};

// ---- state: every mode but one saves both values; StateForgets saves a magic word only -----------------------------------------------------------------

const clap_plugin_state kState {
	[](const clap_plugin* p, const clap_ostream* s) -> bool {
		const double v[2] = { of(p).gain, of(p).trigger };
		const uint32_t magic = 0x534F414Bu;
		if (s->write(s, &magic, sizeof(magic)) != static_cast<int64_t>(sizeof(magic))) {
			return false;
		}
		if (of(p).mode == Mode::StateForgets) {
			return true;
		}
		return s->write(s, v, sizeof(v)) == static_cast<int64_t>(sizeof(v));
	},
	[](const clap_plugin* p, const clap_istream* s) -> bool {
		uint32_t magic = 0;
		if (s->read(s, &magic, sizeof(magic)) != static_cast<int64_t>(sizeof(magic)) || magic != 0x534F414Bu) {
			return false;
		}
		double v[2] = { of(p).gain, of(p).trigger };
		if (of(p).mode != Mode::StateForgets && s->read(s, v, sizeof(v)) == static_cast<int64_t>(sizeof(v))) {
			of(p).gain = v[0];
			of(p).trigger = v[1];
		}
		return true;
	},
};

const clap_plugin_audio_ports kPorts {
	[](const clap_plugin*, bool) -> uint32_t { return 1; },
	[](const clap_plugin*, uint32_t i, bool, clap_audio_port_info* info) -> bool {
		if (i != 0) {
			return false;
		}
		*info = {};
		std::snprintf(info->name, sizeof(info->name), "main");
		info->flags = CLAP_AUDIO_PORT_IS_MAIN;
		info->channel_count = 2;
		info->port_type = CLAP_PORT_STEREO;
		info->in_place_pair = CLAP_INVALID_ID;
		return true;
	},
};

// ---- process -----------------------------------------------------------------------------------------------------------------------------------------------------

void takeEvents(Plug& s, const clap_input_events* in) {
	for (uint32_t i = 0; i < in->size(in); ++i) {
		const clap_event_header* h = in->get(in, i);
		if (h->type == CLAP_EVENT_PARAM_VALUE) {
			const auto* e = reinterpret_cast<const clap_event_param_value*>(h);
			(e->param_id == 1 ? s.gain : s.trigger) = e->value;
		}
	}
}

clap_process_status process(const clap_plugin* p, const clap_process* proc) {
	Plug& s = of(p);
	takeEvents(s, proc->in_events);
	++s.blocks;
	if (s.mode == Mode::CrashProcess && s.blocks > 20) {
		std::raise(SIGSEGV);
	}
	if (s.mode == Mode::HangProcess && s.blocks > 5) {
		for (;;) {
			std::this_thread::sleep_for(std::chrono::seconds(1));
		}
	}
	if (s.mode == Mode::TooSlow) {
		// SLOW BY A BOUNDED AMOUNT THAT DOES NOT DEPEND ON THE RUNNER: block k is due 1.5 block-durations after block k-1, on ONE absolute schedule. A sleep that wakes late (a loaded or
		// timer-coalescing machine) is made up by the next block, so the whole run takes 1.5 times the audio it renders, however late each single wake-up is; a per-block sleep_for instead
		// adds every wake-up's lateness to the run (the macOS runner turned the ~16 s run into more than the tool's 40 s timeout). A stall longer than half a second (outside the blocks)
		// starts the schedule again, so it cannot eat the slowness the tool must see.
		using Clock = std::chrono::steady_clock;
		const auto step = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1.5 * proc->frames_count / s.rate));
		const auto now = Clock::now();
		if (!s.paced || now - s.due > std::chrono::milliseconds(500)) {
			s.due = now;
			s.paced = true;
		}
		s.due += step;
		std::this_thread::sleep_until(s.due);
	}
	for (uint32_t c = 0; c < 2; ++c) {
		const float* in = proc->audio_inputs[0].data32[c];
		float* out = proc->audio_outputs[0].data32[c];
		for (uint32_t i = 0; i < proc->frames_count; ++i) {
			float v = in[i] * static_cast<float>(s.gain);
			switch (s.mode) {
			case Mode::NotANumber:
				if (s.blocks > 10) {
					v = std::nanf("");
				}
				break;
			case Mode::EndlessTail:
				if (in[i] != 0.0f) {
					s.ring = 0.05f; // heard something: rings for ever
				}
				v += s.ring;
				break;
			case Mode::Denormals:
				v = 1.0e-39f;
				break;
			case Mode::ParamNotANumber:
				if (s.trigger >= 1.0) {
					v = INFINITY;
				}
				break;
			default:
				break;
			}
			out[i] = v;
		}
	}
	return CLAP_PROCESS_CONTINUE;
}

// ---- the plugin --------------------------------------------------------------------------------------------------------------------------------------------------

const void* getExtension(const clap_plugin*, const char* id) {
	if (std::strcmp(id, CLAP_EXT_PARAMS) == 0) {
		return &kParams;
	}
	if (std::strcmp(id, CLAP_EXT_STATE) == 0) {
		return &kState;
	}
	if (std::strcmp(id, CLAP_EXT_AUDIO_PORTS) == 0) {
		return &kPorts;
	}
	return nullptr;
}

const clap_plugin* make(const clap_host* host, size_t index) {
	auto* s = new Plug();
	s->host = host;
	s->mode = kSpecs[index].mode;
	s->plugin.desc = &gDescriptors[index];
	s->plugin.plugin_data = s;
	s->plugin.init = [](const clap_plugin*) { return true; };
	s->plugin.destroy = [](const clap_plugin* p) {
		if (of(p).mode == Mode::CrashDestroy) {
			std::abort();
		}
		delete &of(p);
	};
	s->plugin.activate = [](const clap_plugin* p, double rate, uint32_t, uint32_t) {
		of(p).rate = rate;
		of(p).paced = false;
		return true;
	};
	s->plugin.deactivate = [](const clap_plugin*) {};
	s->plugin.start_processing = [](const clap_plugin*) { return true; };
	s->plugin.stop_processing = [](const clap_plugin*) {};
	s->plugin.reset = [](const clap_plugin* p) { of(p).ring = 0.0f; };
	s->plugin.process = process;
	s->plugin.get_extension = getExtension;
	s->plugin.on_main_thread = [](const clap_plugin*) {};
	return &s->plugin;
}

const clap_plugin_factory kFactory {
	[](const clap_plugin_factory*) -> uint32_t { return static_cast<uint32_t>(std::size(kSpecs)); },
	[](const clap_plugin_factory*, uint32_t i) -> const clap_plugin_descriptor* { return i < std::size(kSpecs) ? &gDescriptors[i] : nullptr; },
	[](const clap_plugin_factory*, const clap_host* host, const char* id) -> const clap_plugin* {
		for (size_t i = 0; i < std::size(kSpecs); ++i) {
			if (std::strcmp(kSpecs[i].id, id) == 0) {
				return make(host, i);
			}
		}
		return nullptr;
	},
};

bool entryInit(const char*) {
	for (size_t i = 0; i < std::size(kSpecs); ++i) {
		gDescriptors[i] = {};
		gDescriptors[i].clap_version = CLAP_VERSION_INIT;
		gDescriptors[i].id = kSpecs[i].id;
		gDescriptors[i].name = kSpecs[i].name;
		gDescriptors[i].vendor = "Owlet Records";
		gDescriptors[i].url = "";
		gDescriptors[i].manual_url = "";
		gDescriptors[i].support_url = "";
		gDescriptors[i].version = "1.0";
		gDescriptors[i].description = "A test plugin for the soak battery";
		gDescriptors[i].features = kFeatures;
	}
	return true;
}

void entryDeinit() {}

const void* entryFactory(const char* id) { return std::strcmp(id, CLAP_PLUGIN_FACTORY_ID) == 0 ? &kFactory : nullptr; }

} // namespace

extern "C" {
CLAP_EXPORT extern const clap_plugin_entry clap_entry; // declared extern first: a const has internal linkage otherwise, and the symbol would not be exported
const clap_plugin_entry clap_entry = { CLAP_VERSION_INIT, entryInit, entryDeinit, entryFactory };
}
