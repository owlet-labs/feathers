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

// AN EFFECT-ONLY CHAIN IN feathers-chain.clap, PLAYED A CHORD: a Smooth Shaper (Poly on, its default), a Poly-on Filter, a
// Delay and a Reverb over a two-tone input, driven through the plugin's CLAP surface with no transport. Shared by the case
// that pins its render (test_chain_plugin) and the bench that times it (bench_chain_effect), so both run the same blocks.
// It uses nothing the chain plugin did not have before it owned voices, so the same file builds against an older tree.

#include "rack/rack_bridge.h"
#include "rack/rack_clap.h"
#include "rack/rack_test_ext.h"

#include <clap/clap.h>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace feathers::test {

struct ChainEffectRig {
	static constexpr double kRate = 48000.0;
	static constexpr int kFrames = 512;

	clap_host host {};
	const clap_plugin* plugin = nullptr;
	std::vector<float> l = std::vector<float>(kFrames), r = std::vector<float>(kFrames);
	std::vector<float> inL = std::vector<float>(kFrames), inR = std::vector<float>(kFrames);
	clap_audio_buffer out {}, in {};
	float* outPtr[2] {};
	float* inPtr[2] {};
	int64_t at = 0;
	int block = 0;

	/// One note event, as `events` hands it to the plugin.
	struct Note {
		clap_event_note e {};
	};
	std::vector<Note> notes;
	clap_input_events events {};

	ChainEffectRig() {
		host.clap_version = CLAP_VERSION_INIT;
		host.name = "chain-effect-rig";
		host.vendor = "Owlet";
		host.url = "";
		host.version = "1";
		host.get_extension = [](const clap_host*, const char*) -> const void* { return nullptr; };
		host.request_restart = [](const clap_host*) {};
		host.request_process = [](const clap_host*) {};
		host.request_callback = [](const clap_host*) {};
		plugin = rack::create(&host);
		plugin->init(plugin);
		plugin->activate(plugin, kRate, 1, kFrames);
		plugin->start_processing(plugin);
		outPtr[0] = l.data();
		outPtr[1] = r.data();
		inPtr[0] = inL.data();
		inPtr[1] = inR.data();
		out.data32 = outPtr;
		out.channel_count = 2;
		in.data32 = inPtr;
		in.channel_count = 2;
		events.ctx = this;
		events.size = [](const clap_input_events* list) -> uint32_t {
			return static_cast<uint32_t>(static_cast<const ChainEffectRig*>(list->ctx)->notes.size());
		};
		events.get = [](const clap_input_events* list, uint32_t i) -> const clap_event_header* {
			return &static_cast<const ChainEffectRig*>(list->ctx)->notes[i].e.header;
		};
		notes.reserve(8);
		const auto* ext = static_cast<const clap_plugin_feathers_rack_test*>(plugin->get_extension(plugin, CLAP_EXT_FEATHERS_RACK_TEST));
		auto& bridge = *static_cast<rack::RackBridge*>(ext->bridge(plugin));
		for (const char* tag : { "smth", "flt1", "DELAY", "FVERB" }) {
			const uint32_t id = ext->add_device(plugin, tag);
			if (std::strcmp(tag, "flt1") == 0) {
				const device::Descriptor* d = bridge.descriptorOf(id);
				for (size_t c = 0; d != nullptr && c < d->params.size(); ++c) {
					if (std::strcmp(d->params[c].key, "filter_poly") == 0) {
						bridge.setField(id, c, 1.0f);
					}
				}
			}
		}
		// TWO SILENT BLOCKS, so every device is adopted and settled before the first measured one.
		for (int i = 0; i < 2; ++i) {
			std::fill(inL.begin(), inL.end(), 0.0f);
			std::fill(inR.begin(), inR.end(), 0.0f);
			process(false);
		}
		at = 0;
		block = 0;
	}
	~ChainEffectRig() {
		plugin->stop_processing(plugin);
		plugin->deactivate(plugin);
		plugin->destroy(plugin);
	}
	ChainEffectRig(const ChainEffectRig&) = delete;
	ChainEffectRig& operator=(const ChainEffectRig&) = delete;

	[[nodiscard]] rack::RackBridge& bridge() const {
		const auto* ext = static_cast<const clap_plugin_feathers_rack_test*>(plugin->get_extension(plugin, CLAP_EXT_FEATHERS_RACK_TEST));
		return *static_cast<rack::RackBridge*>(ext->bridge(plugin));
	}

	/// THE INPUT AT ABSOLUTE SAMPLE `n`: 220 Hz and 3.1 kHz.
	static float input(int64_t n) {
		const double t = static_cast<double>(n) / kRate;
		return static_cast<float>(0.4 * std::sin(2.0 * M_PI * 220.0 * t) + 0.2 * std::sin(2.0 * M_PI * 3100.0 * t));
	}
	/// THE NOTES BLOCK `b` CARRIES (cycling every 64 blocks): a chord at block 3, one of its notes lifted at block 20, the rest at 40.
	static void notesOf(int b, std::vector<Note>& into) {
		into.clear();
		const auto add = [&](uint16_t type, int16_t key, uint32_t time) {
			Note n;
			n.e.header.size = sizeof(n.e);
			n.e.header.time = time;
			n.e.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
			n.e.header.type = type;
			n.e.note_id = key;
			n.e.channel = 0;
			n.e.key = key;
			n.e.velocity = 1.0;
			into.push_back(n);
		};
		switch (b % 64) {
		case 3:
			add(CLAP_EVENT_NOTE_ON, 60, 10);
			add(CLAP_EVENT_NOTE_ON, 64, 200);
			add(CLAP_EVENT_NOTE_ON, 67, 400);
			break;
		case 20:
			add(CLAP_EVENT_NOTE_OFF, 64, 77);
			break;
		case 40:
			add(CLAP_EVENT_NOTE_OFF, 60, 5);
			add(CLAP_EVENT_NOTE_OFF, 67, 6);
			break;
		default:
			break;
		}
	}
	/// ONE BLOCK: the input from where the last stopped (or silence), this block's notes, no transport.
	void process(bool withInput = true) {
		if (withInput) {
			for (int i = 0; i < kFrames; ++i) {
				inL[static_cast<size_t>(i)] = inR[static_cast<size_t>(i)] = input(at + i);
			}
			notesOf(block, notes);
		}
		else {
			notes.clear();
		}
		clap_output_events sink {};
		sink.try_push = [](const clap_output_events*, const clap_event_header*) { return true; };
		clap_process p {};
		p.frames_count = kFrames;
		p.transport = nullptr;
		p.audio_inputs = &in;
		p.audio_inputs_count = 1;
		p.audio_outputs = &out;
		p.audio_outputs_count = 1;
		p.in_events = &events;
		p.out_events = &sink;
		plugin->process(plugin, &p);
		at += kFrames;
		++block;
	}
};

/// FNV-1a over the bytes of the samples, for a pin.
inline uint64_t fnvOfSamples(const std::vector<float>& x) {
	uint64_t h = 1469598103934665603ull;
	const auto* b = reinterpret_cast<const unsigned char*>(x.data());
	for (size_t i = 0; i < x.size() * sizeof(float); ++i) {
		h = (h ^ b[i]) * 1099511628211ull;
	}
	return h;
}

} // namespace feathers::test
