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

#include <cstring>

namespace feathers::hosting {

namespace {

ClapGuest* guestOf(const clap_host* host) { return static_cast<ClapGuest*>(host->host_data); }

} // namespace

// THE EVENT LISTS THE PLUGIN IS HANDED: the parameter values waiting (`queueParamValue`), and a recorder for what it does to its own parameters.
struct ClapEventLists {
	static uint32_t inSize(const clap_input_events* l) {
		const auto* g = static_cast<const ClapGuest*>(l->ctx);
		return static_cast<uint32_t>(g->inCount_ + g->modCount_);
	}
	static const clap_event_header* inAt(const clap_input_events* l, uint32_t i) {
		const auto* g = static_cast<const ClapGuest*>(l->ctx);
		if (i < g->inCount_) {
			return &g->inEvents_[i].header;
		}
		return i - g->inCount_ < g->modCount_ ? &g->modEvents_[i - g->inCount_].header : nullptr;
	}
	static bool outPush(const clap_output_events* l, const clap_event_header* h) {
		auto* g = static_cast<ClapGuest*>(l->ctx);
		if (h == nullptr) {
			return false;
		}
		if (h->space_id != CLAP_CORE_EVENT_SPACE_ID || g->outCount_ >= g->outEvents_.size()) {
			return true; // not ours to record, or no room: taken and let go
		}
		ClapGuest::GuestEvent e;
		if (h->type == CLAP_EVENT_PARAM_VALUE) {
			const auto* v = reinterpret_cast<const clap_event_param_value*>(h);
			e.kind = ClapGuest::GuestEvent::Kind::Value;
			e.id = v->param_id;
			e.value = v->value;
		}
		else if (h->type == CLAP_EVENT_PARAM_GESTURE_BEGIN || h->type == CLAP_EVENT_PARAM_GESTURE_END) {
			const auto* v = reinterpret_cast<const clap_event_param_gesture*>(h);
			e.kind = h->type == CLAP_EVENT_PARAM_GESTURE_BEGIN ? ClapGuest::GuestEvent::Kind::GestureBegin : ClapGuest::GuestEvent::Kind::GestureEnd;
			e.id = v->param_id;
		}
		else {
			return true; // an event we do not record is taken and let go
		}
		g->outEvents_[g->outCount_++] = e;
		return true;
	}
};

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

bool ClapGuest::activate(double sampleRate, int maxFrames) {
	deactivate();
	if (plugin_ == nullptr || maxFrames < 1) {
		return false;
	}
	const size_t n = static_cast<size_t>(maxFrames);
	outL_.assign(n, 0.0f);
	outR_.assign(n, 0.0f);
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
	clap_audio_buffer in {};
	in.data32 = inCh;
	in.channel_count = 2;
	clap_audio_buffer out {};
	out.data32 = outCh;
	out.channel_count = 2;
	const clap_input_events inEvents { this, ClapEventLists::inSize, ClapEventLists::inAt };
	const clap_output_events outEvents { this, ClapEventLists::outPush };
	outCount_ = 0;
	clap_process p {};
	p.steady_time = -1;
	p.frames_count = static_cast<uint32_t>(frames);
	p.transport = nullptr;
	p.audio_inputs = &in;
	p.audio_inputs_count = 1;
	p.audio_outputs = &out;
	p.audio_outputs_count = 1;
	p.in_events = &inEvents;
	p.out_events = &outEvents;
	const clap_process_status status = plugin_->process(plugin_, &p);
	inCount_ = 0; // the plugin has had them, whatever it answered
	modCount_ = 0;
	if (status == CLAP_PROCESS_ERROR) {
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

namespace feathers::hosting {

bool ClapGuest::paramInfo(uint32_t id, ParamInfo* out) {
	if (plugin_ == nullptr) {
		return false;
	}
	const auto* ext = static_cast<const clap_plugin_params*>(plugin_->get_extension(plugin_, CLAP_EXT_PARAMS));
	if (ext == nullptr || ext->count == nullptr || ext->get_info == nullptr) {
		return false;
	}
	const uint32_t n = ext->count(plugin_);
	for (uint32_t i = 0; i < n; ++i) {
		clap_param_info info {};
		if (ext->get_info(plugin_, i, &info) && info.id == id) {
			out->id = id;
			out->name = info.name;
			out->min = info.min_value;
			out->max = info.max_value;
			out->def = info.default_value;
			out->stepped = (info.flags & CLAP_PARAM_IS_STEPPED) != 0;
			out->modulatable = (info.flags & CLAP_PARAM_IS_MODULATABLE) != 0;
			return true;
		}
	}
	return false;
}

bool ClapGuest::paramValue(uint32_t id, double* out) {
	if (plugin_ == nullptr) {
		return false;
	}
	const auto* ext = static_cast<const clap_plugin_params*>(plugin_->get_extension(plugin_, CLAP_EXT_PARAMS));
	return ext != nullptr && ext->get_value != nullptr && ext->get_value(plugin_, id, out);
}

void ClapGuest::queueParamValue(uint32_t id, double value) {
	for (size_t i = 0; i < inCount_; ++i) {
		if (inEvents_[i].param_id == id) {
			inEvents_[i].value = value;
			return;
		}
	}
	if (inCount_ >= inEvents_.size()) {
		return;
	}
	clap_event_param_value e {};
	e.header.size = sizeof(e);
	e.header.time = 0;
	e.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
	e.header.type = CLAP_EVENT_PARAM_VALUE;
	e.header.flags = 0;
	e.param_id = id;
	e.cookie = nullptr;
	e.note_id = -1;
	e.port_index = -1;
	e.channel = -1;
	e.key = -1;
	e.value = value;
	inEvents_[inCount_++] = e;
}

size_t ClapGuest::takeEvents(GuestEvent* out, size_t capacity) {
	const size_t n = outCount_ < capacity ? outCount_ : capacity;
	for (size_t i = 0; i < n; ++i) {
		out[i] = outEvents_[i];
	}
	outCount_ = 0;
	return n;
}

} // namespace feathers::hosting

namespace feathers::hosting {

void ClapGuest::queueParamMod(uint32_t id, double amount) {
	for (size_t i = 0; i < modCount_; ++i) {
		if (modEvents_[i].param_id == id) {
			modEvents_[i].amount = amount;
			return;
		}
	}
	if (modCount_ >= modEvents_.size()) {
		return;
	}
	clap_event_param_mod e {};
	e.header.size = sizeof(e);
	e.header.time = 0;
	e.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
	e.header.type = CLAP_EVENT_PARAM_MOD;
	e.header.flags = 0;
	e.param_id = id;
	e.cookie = nullptr;
	e.note_id = -1;
	e.port_index = -1;
	e.channel = -1;
	e.key = -1;
	e.amount = amount;
	modEvents_[modCount_++] = e;
}

void ClapGuest::setParamIndication(uint32_t id, bool mapped, bool modulated, const char* label) {
	if (plugin_ == nullptr) {
		return;
	}
	const auto* ext = static_cast<const clap_plugin_param_indication*>(plugin_->get_extension(plugin_, CLAP_EXT_PARAM_INDICATION));
	if (ext == nullptr) {
		return;
	}
	// THE HOST'S COLOUR for what it drives: a fixed teal, the same for a mapping and for a modulation, so a plugin window can say "ours".
	const clap_color color { 255, 0x2A, 0xB7, 0xA8 };
	if (ext->set_mapping != nullptr) {
		ext->set_mapping(plugin_, id, mapped, mapped ? &color : nullptr, mapped ? label : nullptr, nullptr);
	}
	if (ext->set_automation != nullptr) {
		ext->set_automation(plugin_, id, mapped && modulated ? CLAP_PARAM_INDICATION_AUTOMATION_PLAYING : CLAP_PARAM_INDICATION_AUTOMATION_NONE,
		                    mapped && modulated ? &color : nullptr);
	}
}

} // namespace feathers::hosting
