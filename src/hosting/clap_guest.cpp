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

#include "hosting/clap_guest.h"

#include <algorithm>
#include <cstring>

namespace feathers::hosting {

namespace {

ClapGuest* guestOf(const clap_host* host) { return static_cast<ClapGuest*>(host->host_data); }

// EVENTS IN ARE THE MODULATION OFFSETS ONLY (`setParamModulation`); NONE OUT: an output list that takes nothing.
uint32_t eventCount(const clap_input_events* list) { return static_cast<const ClapGuest*>(list->ctx)->pendingEventCount(); }
const clap_event_header* eventAt(const clap_input_events* list, uint32_t i) {
	return static_cast<const ClapGuest*>(list->ctx)->pendingEvent(i);
}
bool refuseEvent(const clap_output_events*, const clap_event_header*) { return false; }

} // namespace

std::unique_ptr<ClapGuest> ClapGuest::open(const std::string& path, const std::string& pluginId, std::string& error) {
	std::unique_ptr<ClapGuest> g(new ClapGuest());
	g->host_.clap_version = CLAP_VERSION;
	g->host_.host_data = g.get();
	g->host_.name = "Feathers";
	g->host_.vendor = "Owlet Records";
	g->host_.url = nullptr;
	g->host_.version = "0";
	g->host_.get_extension = [](const clap_host*, const char*) -> const void* { return nullptr; };
	g->host_.request_restart = [](const clap_host* h) { guestOf(h)->restartRequested_.store(true); };
	g->host_.request_process = [](const clap_host*) {};
	g->host_.request_callback = [](const clap_host* h) { guestOf(h)->callbackRequested_.store(true); };

	std::string why;
	if (!g->module_.open(path, why)) {
		error = "cannot load the plugin file: " + why;
		return nullptr;
	}
	g->entry_ = static_cast<const clap_plugin_entry*>(g->module_.symbol("clap_entry"));
	if (g->entry_ == nullptr) {
		error = "the file has no clap_entry";
		return nullptr;
	}
	if (!g->entry_->init(path.c_str())) {
		error = "clap_entry.init refused";
		return nullptr;
	}
	g->entryInited_ = true;
	const auto* factory = static_cast<const clap_plugin_factory*>(g->entry_->get_factory(CLAP_PLUGIN_FACTORY_ID));
	if (factory == nullptr || factory->get_plugin_count(factory) == 0) {
		error = "the file offers no plugin";
		return nullptr;
	}
	// THE PLUGIN ASKED FOR BY ID, or the first when none is named.
	const clap_plugin_descriptor* desc = nullptr;
	const uint32_t count = factory->get_plugin_count(factory);
	for (uint32_t i = 0; i < count && desc == nullptr; ++i) {
		const clap_plugin_descriptor* d = factory->get_plugin_descriptor(factory, i);
		if (d != nullptr && d->id != nullptr && (pluginId.empty() || pluginId == d->id)) {
			desc = d;
		}
	}
	if (desc == nullptr) {
		error = pluginId.empty() ? "the first plugin has no descriptor" : "the file does not hold the plugin " + pluginId;
		return nullptr;
	}
	g->id_ = desc->id;
	g->path_ = path;
	g->plugin_ = factory->create_plugin(factory, &g->host_, desc->id);
	if (g->plugin_ == nullptr) {
		error = "create_plugin failed";
		return nullptr;
	}
	if (!g->plugin_->init(g->plugin_)) {
		// A plugin whose init refused is destroyed without a deactivate (it was never active).
		error = "plugin.init refused";
		return nullptr;
	}
	return g;
}

bool ClapGuest::setParamModulation(clap_id param, double amount) noexcept {
	for (ModSlot& m : mods_) {
		if (m.id.load() == param) {
			m.amount.store(amount);
			m.dirty.store(true);
			return true;
		}
	}
	for (ModSlot& m : mods_) {
		clap_id expected = CLAP_INVALID_ID;
		if (m.id.compare_exchange_strong(expected, param)) {
			m.amount.store(amount);
			m.dirty.store(true);
			return true;
		}
	}
	return false;
}

bool ClapGuest::activate(double sampleRate, int maxFrames) {
	deactivate();
	if (plugin_ == nullptr || maxFrames < 1) {
		return false;
	}
	const size_t n = static_cast<size_t>(maxFrames);
	outL_.assign(n, 0.0f);
	outR_.assign(n, 0.0f);
	// THE INPUT PORTS THE PLUGIN DECLARES, for the silent extras (port 0 is the caller's).
	uint32_t inPorts = 1;
	const auto* ports = static_cast<const clap_plugin_audio_ports*>(plugin_->get_extension(plugin_, CLAP_EXT_AUDIO_PORTS));
	if (ports != nullptr && ports->count != nullptr) {
		inPorts = std::max<uint32_t>(1, ports->count(plugin_, true));
	}
	inBuffers_.assign(inPorts, clap_audio_buffer {});
	silence_.clear();
	silencePtrs_.clear();
	silence_.reserve(static_cast<size_t>(inPorts) * 2);
	silencePtrs_.assign(static_cast<size_t>(inPorts) * 2, nullptr);
	for (uint32_t i = 1; i < inPorts; ++i) {
		clap_audio_port_info info {};
		const uint32_t channels = ports->get(plugin_, i, true, &info) ? std::clamp<uint32_t>(info.channel_count, 1, 2) : 2;
		inBuffers_[i].channel_count = channels;
		inBuffers_[i].data32 = &silencePtrs_[static_cast<size_t>(i) * 2];
		for (uint32_t c = 0; c < channels; ++c) {
			silence_.emplace_back(n, 0.0f);
			silencePtrs_[static_cast<size_t>(i) * 2 + c] = silence_.back().data();
		}
	}
	if (!plugin_->activate(plugin_, sampleRate, 1, static_cast<uint32_t>(maxFrames))) {
		return false;
	}
	maxFrames_ = maxFrames;
	active_ = true;
	return true;
}

void ClapGuest::deactivate() {
	if (plugin_ == nullptr || !active_) {
		return;
	}
	if (processing_) {
		plugin_->stop_processing(plugin_);
		processing_ = false;
	}
	plugin_->deactivate(plugin_);
	active_ = false;
}

bool ClapGuest::processStereo(float* left, float* right, int frames) {
	if (!active_ || frames <= 0) {
		return false;
	}
	if (!processing_) {
		if (!plugin_->start_processing(plugin_)) {
			return false;
		}
		processing_ = true;
	}
	// A CALL LONGER THAN THE PROMISE is refused (dry), so the plugin is never handed more than it was activated for.
	if (frames > maxFrames_) {
		return false;
	}
	float* inCh[2] = { left, right };
	float* outCh[2] = { outL_.data(), outR_.data() };
	// THE INPUT PORTS: port 0 is the caller's stereo signal; any further port the plugin declares (a sidechain) is fed silence of its own
	// channel count, so a plugin that reads every port it declared never reads past what it was given. Sized at `activate`.
	inBuffers_[0] = {};
	inBuffers_[0].data32 = inCh;
	inBuffers_[0].channel_count = 2;
	clap_audio_buffer out {};
	out.data32 = outCh;
	out.channel_count = 2;
	// THE MODULATION OFFSETS SET SINCE THE LAST BLOCK, as param_mod events at frame 0 (no allocation: the array is a member).
	pendingCount_ = 0;
	for (ModSlot& m : mods_) {
		if (m.dirty.exchange(false) && pendingCount_ < kMaxModulated) {
			clap_event_param_mod& ev = pending_[pendingCount_++];
			ev = {};
			ev.header.size = sizeof(ev);
			ev.header.time = 0;
			ev.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
			ev.header.type = CLAP_EVENT_PARAM_MOD;
			ev.param_id = m.id.load();
			ev.note_id = -1;
			ev.port_index = -1;
			ev.channel = -1;
			ev.key = -1;
			ev.amount = m.amount.load();
		}
	}
	const clap_input_events inEvents { this, eventCount, eventAt };
	const clap_output_events outEvents { nullptr, refuseEvent };
	clap_process p {};
	p.steady_time = -1;
	p.frames_count = static_cast<uint32_t>(frames);
	// THE TRANSPORT, when the host has been given a tempo (`setTempo`): a stopped transport that knows only the tempo.
	const double tempo = tempo_.load();
	if (tempo > 0.0) {
		transport_ = {};
		transport_.header.size = sizeof(transport_);
		transport_.header.time = 0;
		transport_.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
		transport_.header.type = CLAP_EVENT_TRANSPORT;
		transport_.flags = CLAP_TRANSPORT_HAS_TEMPO;
		transport_.tempo = tempo;
		p.transport = &transport_;
	}
	else {
		p.transport = nullptr;
	}
	p.audio_inputs = inBuffers_.data();
	p.audio_inputs_count = static_cast<uint32_t>(inBuffers_.size());
	p.audio_outputs = &out;
	p.audio_outputs_count = 1;
	p.in_events = &inEvents;
	p.out_events = &outEvents;
	if (plugin_->process(plugin_, &p) == CLAP_PROCESS_ERROR) {
		return false;
	}
	// ONLY AN ANSWERED BLOCK REPLACES THE CALLER'S.
	std::memcpy(left, outL_.data(), sizeof(float) * static_cast<size_t>(frames));
	std::memcpy(right, outR_.data(), sizeof(float) * static_cast<size_t>(frames));
	return true;
}

bool ClapGuest::saveState(std::vector<uint8_t>& out) {
	out.clear();
	if (plugin_ == nullptr) {
		return false;
	}
	const auto* ext = static_cast<const clap_plugin_state*>(plugin_->get_extension(plugin_, CLAP_EXT_STATE));
	if (ext == nullptr || ext->save == nullptr) {
		return true; // a plugin with no state has an empty one
	}
	clap_ostream stream {};
	stream.ctx = &out;
	stream.write = [](const clap_ostream* s, const void* buffer, uint64_t size) -> int64_t {
		auto* bytes = static_cast<std::vector<uint8_t>*>(s->ctx);
		const auto* p = static_cast<const uint8_t*>(buffer);
		bytes->insert(bytes->end(), p, p + size);
		return static_cast<int64_t>(size);
	};
	if (!ext->save(plugin_, &stream)) {
		out.clear();
		return false;
	}
	return true;
}

bool ClapGuest::loadState(const uint8_t* data, size_t bytes) {
	if (plugin_ == nullptr) {
		return false;
	}
	const auto* ext = static_cast<const clap_plugin_state*>(plugin_->get_extension(plugin_, CLAP_EXT_STATE));
	if (ext == nullptr || ext->load == nullptr) {
		return bytes == 0;
	}
	struct Cursor {
		const uint8_t* data;
		size_t left;
	} cursor { data, bytes };
	clap_istream stream {};
	stream.ctx = &cursor;
	stream.read = [](const clap_istream* s, void* buffer, uint64_t size) -> int64_t {
		auto* c = static_cast<Cursor*>(s->ctx);
		const size_t n = static_cast<size_t>(size) < c->left ? static_cast<size_t>(size) : c->left;
		if (n > 0) {
			std::memcpy(buffer, c->data, n);
		}
		c->data += n;
		c->left -= n;
		return static_cast<int64_t>(n);
	};
	return ext->load(plugin_, &stream);
}

void ClapGuest::teardown() noexcept {
	deactivate();
	if (plugin_ != nullptr) {
		plugin_->destroy(plugin_);
		plugin_ = nullptr;
	}
	if (entryInited_ && entry_ != nullptr) {
		entry_->deinit();
		entryInited_ = false;
	}
	module_.close();
}

ClapGuest::~ClapGuest() { teardown(); }

OpenResult openHostedPlugin(const std::string& path, const std::string& pluginId) {
	OpenResult r;
	// CLAP IS THE ONLY FORMAT SO FAR. A second one is tried here, by what the file is, and the device never learns which answered.
	r.plugin = ClapGuest::open(path, pluginId, r.error);
	return r;
}

} // namespace feathers::hosting
