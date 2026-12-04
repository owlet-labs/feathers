// SPDX-License-Identifier: MIT
//
// The opt-in extensions this demo adopts are in `uptake.h`: level 1 is stable (v1); levels 2 and 3 are alpha drafts that may change without notice.
//
// The CLAP plugin: a tremolo with a tone filter and drive.

#include "demo.h"
#include "editor.h"
#if GUEST_DEMO_OPT_IN
#include "uptake.h"
#else
#include "uptake_none.h"
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>

namespace demo {

float wave(double turns, int shape) {
	const double t = turns - std::floor(turns);
	switch (shape) {
		case 1: return static_cast<float>(t < 0.5 ? 2.0 * t : 2.0 - 2.0 * t);
		case 2: return t < 0.5 ? 1.0f : 0.0f;
		case 3: return static_cast<float>(t);
		default: return static_cast<float>(0.5 - 0.5 * std::cos(6.283185307179586 * t));
	}
}

namespace {

#ifndef GUEST_DEMO_ID
#define GUEST_DEMO_ID "com.example.guest-demo"
#endif

struct Plugin {
	clap_plugin plugin {};
	const clap_host* host = nullptr;
	Shared shared;
	std::unique_ptr<Uptake> uptake;
	std::unique_ptr<Editor> editor;
	double rate = 48000.0;
	double phase = 0.0;
	double lead = 0.0; ///< how far the right channel's oscillator runs ahead of the left, in turns
	float low[2] {};
	double scale = 1.0;
	std::atomic<bool> changed { false }; ///< a setting no host keeps for us was set: our state changed
};

Plugin& self(const clap_plugin* p) { return *static_cast<Plugin*>(p->plugin_data); }

int paramAt(clap_id id) {
	for (size_t i = 0; i < kParamCount; ++i) {
		if (isParam(i) && idOf(kParams[i].key) == id) {
			return static_cast<int>(i);
		}
	}
	return -1;
}

void take(Plugin& s, const clap_input_events* in) {
	for (uint32_t i = 0; in != nullptr && i < in->size(in); ++i) {
		const clap_event_header* h = in->get(in, i);
		if (h != nullptr && s.uptake != nullptr && s.uptake->take(*h)) {
			continue; // a declared control's base or offset, from a host that knows the declaration
		}
		if (h != nullptr && h->space_id == CLAP_CORE_EVENT_SPACE_ID && h->type == CLAP_EVENT_PARAM_VALUE) {
			const auto* e = reinterpret_cast<const clap_event_param_value*>(h);
			if (const int at = paramAt(e->param_id); at >= 0) {
				const ParamSpec& p = kParams[static_cast<size_t>(at)];
				s.shared.value[static_cast<size_t>(at)].store(std::clamp(e->value, p.min, p.max), std::memory_order_relaxed);
			}
		}
	}
}

/// What a hand in the editor did, out to the host.
void tell(Plugin& s, const clap_output_events* out) {
	Gesture g;
	while (out != nullptr && s.shared.hear(&g)) {
		if (!isParam(g.param)) {
			// A SETTING OF OUR OWN: a host that takes such hands keeps it; under any other, our state changed.
			if (!s.uptake->say(g, *out) && g.type == CLAP_EVENT_PARAM_VALUE) {
				s.changed.store(true);
				s.host->request_callback(s.host);
			}
		}
		else if (g.type == CLAP_EVENT_PARAM_VALUE) {
			clap_event_param_value e {};
			e.header = { sizeof(e), 0, CLAP_CORE_EVENT_SPACE_ID, g.type, 0 };
			e.param_id = idOf(kParams[g.param].key);
			e.note_id = -1;
			e.port_index = -1;
			e.channel = -1;
			e.key = -1;
			e.value = g.value;
			out->try_push(out, &e.header);
		}
		else {
			clap_event_param_gesture e {};
			e.header = { sizeof(e), 0, CLAP_CORE_EVENT_SPACE_ID, g.type, 0 };
			e.param_id = idOf(kParams[g.param].key);
			out->try_push(out, &e.header);
		}
	}
}

clap_process_status process(const clap_plugin* plugin, const clap_process* p) {
	Plugin& s = self(plugin);
	take(s, p->in_events);
	tell(s, p->out_events);
	if (p->audio_inputs_count == 0 || p->audio_outputs_count == 0) {
		return CLAP_PROCESS_CONTINUE;
	}
	// EACH CONTROL AS IT SOUNDS: its value and what the host adds to it, within its range.
	const auto v = [&](Param at, bool right = false) {
		const auto& added = right ? s.shared.offsetRight : s.shared.offset;
		return std::clamp(s.shared.value[at].load(std::memory_order_relaxed) + added[at].load(std::memory_order_relaxed), kParams[at].min, kParams[at].max);
	};
	const double step = v(kRate) / s.rate;
	// THE RIGHT EAR HAS A RATE OF ITS OWN under a stereo modulation: its oscillator gains on the left by the difference, and is back in step without one.
	const double apart = (v(kRate, true) - v(kRate)) / s.rate;
	s.lead = apart != 0.0 ? s.lead : 0.0;
	const int shape = static_cast<int>(v(kShape) + 0.5);
	const double offset = v(kSpread) > 0.5 ? 0.25 : 0.0;
	const auto depth = static_cast<float>(v(kDepth));
	const auto mix = static_cast<float>(v(kMix));
	const auto drive = static_cast<float>(1.0 + 9.0 * v(kDrive));
	const auto open = static_cast<float>(0.02 + 0.98 * v(kTone) * v(kTone));
	for (uint32_t i = 0; i < p->frames_count; ++i) {
		for (uint32_t ch = 0; ch < 2; ++ch) {
			const float in = p->audio_inputs[0].data32[ch][i];
			const float driven = drive > 1.0f ? std::tanh(drive * in) / std::tanh(drive) : in;
			s.low[ch] += open * (driven - s.low[ch]);
			const float gain = 1.0f - depth * wave(s.phase + (ch == 1 ? offset + s.lead : 0.0), shape);
			p->audio_outputs[0].data32[ch][i] = in + mix * (s.low[ch] * gain - in);
		}
		s.phase += step;
		s.phase -= std::floor(s.phase);
		s.lead += apart;
		s.lead -= std::floor(s.lead);
	}
	s.shared.phase.store(s.phase, std::memory_order_relaxed);
	s.shared.ahead.store(offset + s.lead, std::memory_order_relaxed);
	return CLAP_PROCESS_CONTINUE;
}

// ---- parameters and state ------------------------------------------------------------------------------------------------

const clap_plugin_params kParamsExt {
	[](const clap_plugin*) -> uint32_t { return kFormatParams; },
	[](const clap_plugin*, uint32_t index, clap_param_info* info) -> bool {
		if (index >= kFormatParams) {
			return false;
		}
		const ParamSpec& p = kParams[index < kShape ? index : index + 1];
		*info = {};
		info->id = idOf(p.key);
		info->flags = CLAP_PARAM_IS_AUTOMATABLE | (p.stepped ? CLAP_PARAM_IS_STEPPED : 0u);
		std::snprintf(info->name, sizeof(info->name), "%s", p.name);
		info->min_value = p.min;
		info->max_value = p.max;
		info->default_value = p.def;
		return true;
	},
	[](const clap_plugin* plugin, clap_id id, double* out) -> bool {
		const int at = paramAt(id);
		if (at >= 0) {
			*out = self(plugin).shared.value[static_cast<size_t>(at)].load(std::memory_order_relaxed);
		}
		return at >= 0;
	},
	[](const clap_plugin*, clap_id, double value, char* out, uint32_t size) -> bool { return std::snprintf(out, size, "%.2f", value) > 0; },
	[](const clap_plugin*, clap_id, const char* text, double* out) -> bool {
		*out = std::atof(text);
		return true;
	},
	[](const clap_plugin* plugin, const clap_input_events* in, const clap_output_events* out) {
		take(self(plugin), in);
		tell(self(plugin), out);
	},
};

const clap_plugin_state kStateExt {
	[](const clap_plugin* plugin, const clap_ostream* out) -> bool {
		double values[kParamCount];
		for (size_t i = 0; i < kParamCount; ++i) {
			values[i] = self(plugin).shared.value[i].load(std::memory_order_relaxed);
		}
		return out->write(out, values, sizeof(values)) == static_cast<int64_t>(sizeof(values));
	},
	[](const clap_plugin* plugin, const clap_istream* in) -> bool {
		double values[kParamCount];
		auto* at = reinterpret_cast<char*>(values);
		for (size_t left = sizeof(values); left > 0;) {
			const int64_t got = in->read(in, at, left);
			if (got <= 0) {
				return false;
			}
			at += got;
			left -= static_cast<size_t>(got);
		}
		for (size_t i = 0; i < kParamCount; ++i) {
			self(plugin).shared.value[i].store(std::clamp(values[i], kParams[i].min, kParams[i].max), std::memory_order_relaxed);
		}
		return true;
	},
};

const clap_plugin_audio_ports kPortsExt {
	[](const clap_plugin*, bool) -> uint32_t { return 1; },
	[](const clap_plugin*, uint32_t index, bool, clap_audio_port_info* info) -> bool {
		if (index != 0) {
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

// ---- the editor ------------------------------------------------------------------------------------------------------------

const clap_plugin_gui kGuiExt {
	[](const clap_plugin*, const char* api, bool floating) -> bool { return !floating && std::strcmp(api, CLAP_WINDOW_API_X11) == 0; },
	[](const clap_plugin*, const char** api, bool* floating) -> bool {
		*api = CLAP_WINDOW_API_X11;
		*floating = false;
		return true;
	},
	[](const clap_plugin*, const char* api, bool floating) -> bool { return !floating && std::strcmp(api, CLAP_WINDOW_API_X11) == 0; },
	[](const clap_plugin* plugin) { self(plugin).editor.reset(); },
	[](const clap_plugin* plugin, double scale) -> bool {
		self(plugin).scale = scale > 0.0 ? scale : 1.0;
		return true;
	},
	[](const clap_plugin* plugin, uint32_t* w, uint32_t* h) -> bool {
		*w = static_cast<uint32_t>(std::lround(Editor::kWidth * self(plugin).scale));
		*h = static_cast<uint32_t>(std::lround(Editor::kHeight * self(plugin).scale));
		return true;
	},
	[](const clap_plugin*) -> bool { return false; },
	[](const clap_plugin*, clap_gui_resize_hints*) -> bool { return false; },
	[](const clap_plugin*, uint32_t*, uint32_t*) -> bool { return false; },
	[](const clap_plugin*, uint32_t, uint32_t) -> bool { return false; },
	[](const clap_plugin* plugin, const clap_window* parent) -> bool {
		Plugin& s = self(plugin);
		s.editor = Editor::open(s.shared, *s.host, static_cast<uint64_t>(parent->x11), s.scale);
		return s.editor != nullptr;
	},
	[](const clap_plugin*, const clap_window*) -> bool { return false; },
	[](const clap_plugin*, const char*) {},
	[](const clap_plugin*) -> bool { return true; },
	[](const clap_plugin*) -> bool { return true; },
};

const void* extension(const clap_plugin* plugin, const char* id) {
	if (std::strcmp(id, CLAP_EXT_PARAMS) == 0) {
		return &kParamsExt;
	}
	if (std::strcmp(id, CLAP_EXT_STATE) == 0) {
		return &kStateExt;
	}
	if (std::strcmp(id, CLAP_EXT_AUDIO_PORTS) == 0) {
		return &kPortsExt;
	}
	if (std::strcmp(id, CLAP_EXT_GUI) == 0) {
		return &kGuiExt;
	}
	return self(plugin).uptake != nullptr ? self(plugin).uptake->pluginExtension(id) : nullptr;
}

const char* const kFeatures[] = { CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, nullptr };
const clap_plugin_descriptor kDescriptor { CLAP_VERSION, GUEST_DEMO_ID, "Slapstick", "Example Audio", "", "", "", "1.0.0",
	                                      "A tremolo with a tone filter and drive", kFeatures };

const clap_plugin* create(const clap_plugin_factory*, const clap_host* host, const char* id) {
	if (std::strcmp(id, kDescriptor.id) != 0) {
		return nullptr;
	}
	auto* s = new Plugin;
	s->host = host;
	s->plugin = { &kDescriptor,
		          s,
		          [](const clap_plugin* p) -> bool {
			          self(p).uptake = std::make_unique<Uptake>(*self(p).host, self(p).shared);
			          self(p).uptake->start(*self(p).host);
			          return true;
		          },
		          [](const clap_plugin* p) {
			          delete &self(p);
		          },
		          [](const clap_plugin* p, double rate, uint32_t, uint32_t) -> bool {
			          self(p).rate = rate > 0.0 ? rate : 48000.0;
			          return true;
		          },
		          [](const clap_plugin*) {},
		          [](const clap_plugin*) -> bool { return true; },
		          [](const clap_plugin*) {},
		          [](const clap_plugin* p) { self(p).low[0] = self(p).low[1] = 0.0f; },
		          process,
		          extension,
		          [](const clap_plugin* p) {
			          const clap_host* host = self(p).host;
			          const auto* state = static_cast<const clap_host_state*>(host->get_extension(host, CLAP_EXT_STATE));
			          if (self(p).changed.exchange(false) && state != nullptr) {
				          state->mark_dirty(host);
			          }
		          } };
	return &s->plugin;
}

const clap_plugin_factory kFactory { [](const clap_plugin_factory*) -> uint32_t { return 1; },
	                                 [](const clap_plugin_factory*, uint32_t index) -> const clap_plugin_descriptor* { return index == 0 ? &kDescriptor : nullptr; },
	                                 create };

} // namespace
} // namespace demo

extern "C" CLAP_EXPORT const clap_plugin_entry_t clap_entry = { CLAP_VERSION, [](const char*) -> bool { return true; }, [] {},
	                                                            [](const char* id) -> const void* {
		                                                            return std::strcmp(id, CLAP_PLUGIN_FACTORY_ID) == 0 ? &demo::kFactory : nullptr;
	                                                            } };
