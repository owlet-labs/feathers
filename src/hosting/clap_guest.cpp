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
#include <cmath>
#include <cstring>
#include <functional>
#include <thread>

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

// WHAT THE PLUGIN MAY ASK ITS HOST (CLAP's host extensions), answered from the roads the device lent (`HostRoads`). Every call finds its guest through `host_data`.
struct ClapHostExtensions {
	static uint64_t thisThread() { return static_cast<uint64_t>(std::hash<std::thread::id> {}(std::this_thread::get_id())); }

	// thread-check: the main thread is the one that opened the plugin (and runs `onMainThread`); the audio thread is the last that processed a block.
	static bool isMain(const clap_host* h) { return guestOf(h)->mainThread_.load(std::memory_order_acquire) == thisThread(); }
	static bool isAudio(const clap_host* h) { return guestOf(h)->audioThread_.load(std::memory_order_acquire) == thisThread(); }
	static constexpr clap_host_thread_check kThreadCheck { isMain, isAudio };

	// state: the plugin's state changed. Passed to the device on the main thread's beat, whichever thread asked.
	static void markDirty(const clap_host* h) {
		ClapGuest* g = guestOf(h);
		g->dirtyRequested_.store(true, std::memory_order_release);
		if (g->roads_.requestMainThread != nullptr) {
			g->roads_.requestMainThread(g->roads_.ctx);
		}
	}
	static constexpr clap_host_state kState { markDirty };

	// timer-support: multiplexed onto the outer host's timers; the id the plugin is given is the device's.
	static bool registerTimer(const clap_host* h, uint32_t periodMs, clap_id* id) {
		ClapGuest* g = guestOf(h);
		if (g->roads_.registerTimer == nullptr) {
			return false;
		}
		const uint32_t got = g->roads_.registerTimer(g->roads_.ctx, periodMs);
		if (got == 0) {
			return false;
		}
		*id = got;
		return true;
	}
	static bool unregisterTimer(const clap_host* h, clap_id id) {
		ClapGuest* g = guestOf(h);
		if (g->roads_.unregisterTimer == nullptr) {
			return false;
		}
		g->roads_.unregisterTimer(g->roads_.ctx, id);
		return true;
	}
	static constexpr clap_host_timer_support kTimer { registerTimer, unregisterTimer };

	// posix-fd-support
	static bool registerFd(const clap_host* h, int fd, clap_posix_fd_flags_t flags) {
		ClapGuest* g = guestOf(h);
		return g->roads_.registerFd != nullptr && g->roads_.registerFd(g->roads_.ctx, fd, flags);
	}
	static bool modifyFd(const clap_host* h, int fd, clap_posix_fd_flags_t flags) {
		ClapGuest* g = guestOf(h);
		if (g->roads_.registerFd == nullptr || g->roads_.unregisterFd == nullptr) {
			return false;
		}
		g->roads_.unregisterFd(g->roads_.ctx, fd);
		return g->roads_.registerFd(g->roads_.ctx, fd, flags);
	}
	static bool unregisterFd(const clap_host* h, int fd) {
		ClapGuest* g = guestOf(h);
		if (g->roads_.unregisterFd == nullptr) {
			return false;
		}
		g->roads_.unregisterFd(g->roads_.ctx, fd);
		return true;
	}
	static constexpr clap_host_posix_fd_support kFd { registerFd, modifyFd, unregisterFd };

	// gui: the plugin's own window asking its host. Passed to the device, which owns the frame the plugin sits in.
	static void resizeHintsChanged(const clap_host*) {}
	static bool requestResize(const clap_host* h, uint32_t w, uint32_t hgt) {
		ClapGuest* g = guestOf(h);
		return g->roads_.guiRequestResize != nullptr && g->roads_.guiRequestResize(g->roads_.ctx, w, hgt);
	}
	static bool requestShow(const clap_host* h) {
		ClapGuest* g = guestOf(h);
		if (g->roads_.guiRequestShow == nullptr) {
			return false;
		}
		g->roads_.guiRequestShow(g->roads_.ctx);
		return true;
	}
	static bool requestHide(const clap_host* h) {
		ClapGuest* g = guestOf(h);
		if (g->roads_.guiRequestHide == nullptr) {
			return false;
		}
		g->roads_.guiRequestHide(g->roads_.ctx);
		return true;
	}
	static void closed(const clap_host* h, bool wasDestroyed) {
		ClapGuest* g = guestOf(h);
		if (wasDestroyed) {
			g->guiOpen_ = false; // the plugin let go of its window itself: it is not to be destroyed again
		}
		if (g->roads_.guiClosed != nullptr) {
			g->roads_.guiClosed(g->roads_.ctx, wasDestroyed);
		}
	}
	static constexpr clap_host_gui kGui { resizeHintsChanged, requestResize, requestShow, requestHide, closed };

	// latency: the plugin's report changed. CLAP lets it change only through a restart, so this is a request for one, which the host answers by deactivating and
	// activating (and the device then asks the plugin again).
	static void latencyChanged(const clap_host* h) {
		ClapGuest* g = guestOf(h);
		// THE SAME NUMBER AGAIN IS NOT A CHANGE: a plugin reports its latency once the host has activated it, and again after the restart that report caused.
		if (g->plugin_ != nullptr && g->readLatency() == g->lastLatency_.load(std::memory_order_acquire)) {
			return;
		}
		requestRestart(h);
	}
	static constexpr clap_host_latency kLatency { latencyChanged };

	// params: the plugin's declarations changed (a rename, a range, a count). It cannot be acted on from whatever thread this arrives on, so it is noted and the main thread's
	// beat reads the table again (`takeParamsRescanned`).
	static void paramsRescan(const clap_host* h, clap_param_rescan_flags flags) {
		ClapGuest* g = guestOf(h);
		if ((flags & (CLAP_PARAM_RESCAN_VALUES | CLAP_PARAM_RESCAN_ALL)) != 0) {
			g->valuesRescanned_.store(true, std::memory_order_release);
		}
		g->paramsRescanned_.store(true, std::memory_order_release);
		requestCallback(h);
	}
	static void paramsClear(const clap_host*, clap_id, clap_param_clear_flags) {}
	static void paramsRequestFlush(const clap_host* h) { requestProcess(h); }

	/// `request_process` and `request_flush`: passed on, so that a plugin nobody is processing is heard. Dropped when it comes from inside the plugin's own block —
	/// forwarding that would keep the DAW calling us for as long as the plugin kept asking, output silent or not.
	static void requestProcess(const clap_host* h) {
		ClapGuest* g = guestOf(h);
		if (g->inProcess_.load(std::memory_order_acquire) && isAudio(h)) {
			return;
		}
		if (g->roads_.requestProcess != nullptr) {
			g->roads_.requestProcess(g->roads_.ctx);
		}
	}
	static constexpr clap_host_params kParamsHost { paramsRescan, paramsClear, paramsRequestFlush };

	static const void* extension(const clap_host* h, const char* id) {
		if (std::strcmp(id, CLAP_EXT_THREAD_CHECK) == 0) {
			return &kThreadCheck;
		}
		if (std::strcmp(id, CLAP_EXT_STATE) == 0) {
			return &kState;
		}
		if (std::strcmp(id, CLAP_EXT_LATENCY) == 0) {
			return &kLatency;
		}
		if (std::strcmp(id, CLAP_EXT_PARAMS) == 0) {
			return &kParamsHost;
		}
		if (std::strcmp(id, CLAP_EXT_GUI) == 0) {
			return &kGui;
		}
		if (std::strcmp(id, CLAP_EXT_TIMER_SUPPORT) == 0 && guestOf(h)->roads_.registerTimer != nullptr) {
			return &kTimer;
		}
		// posix-fd-support IS NOT OFFERED ON WINDOWS (CLAP defines it for POSIX hosts; a Windows plugin has no descriptor to give): nothing there ever registers one.
#if !defined(_WIN32)
		if (std::strcmp(id, CLAP_EXT_POSIX_FD_SUPPORT) == 0 && guestOf(h)->roads_.registerFd != nullptr) {
			return &kFd;
		}
#endif
		return nullptr;
	}
	// request_callback / request_restart: recorded, then passed to the device's roads (thread-safe, from any thread). The callback is run, once, by `onMainThread`.
	static void requestCallback(const clap_host* h) {
		ClapGuest* g = guestOf(h);
		g->callbackRequested_.store(true, std::memory_order_release);
		if (g->roads_.requestMainThread != nullptr) {
			g->roads_.requestMainThread(g->roads_.ctx);
		}
	}
	static void requestRestart(const clap_host* h) {
		ClapGuest* g = guestOf(h);
		g->restartRequested_.store(true, std::memory_order_release);
		if (g->roads_.requestRestart != nullptr) {
			g->roads_.requestRestart(g->roads_.ctx);
		}
	}
};

std::unique_ptr<ClapGuest> ClapGuest::open(const std::string& path, const std::string& pluginId, const HostRoads& roads, std::string& error) {
	std::unique_ptr<ClapGuest> g(new ClapGuest());
	g->host_.clap_version = CLAP_VERSION;
	g->host_.host_data = g.get();
	g->host_.name = "Feathers";
	g->host_.vendor = "Owlet Records";
	g->host_.url = nullptr;
	g->host_.version = "0";
	g->roads_ = roads;
	g->mainThread_.store(ClapHostExtensions::thisThread(), std::memory_order_release);
	g->host_.get_extension = ClapHostExtensions::extension;
	g->host_.request_restart = ClapHostExtensions::requestRestart;
	g->host_.request_process = ClapHostExtensions::requestProcess;
	g->host_.request_callback = ClapHostExtensions::requestCallback;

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
	g->name_ = desc->name != nullptr ? desc->name : "";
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
	mainThread_.store(ClapHostExtensions::thisThread(), std::memory_order_release);
	deactivate();
	if (plugin_ == nullptr || maxFrames < 1) {
		return false;
	}
	const size_t n = static_cast<size_t>(maxFrames);
	outL_.assign(n, 0.0f);
	outR_.assign(n, 0.0f);
	// THE PORTS THE PLUGIN DECLARES (CLAP's `audio-ports`). Port 0 is ours; any further input is given silence of its own channel count and any further output
	// scratch to discard — all of it built here, so a block allocates nothing. A plugin with no extension has one stereo port each way.
	const auto* ports = static_cast<const clap_plugin_audio_ports*>(plugin_->get_extension(plugin_, CLAP_EXT_AUDIO_PORTS));
	const bool hasPorts = ports != nullptr && ports->count != nullptr && ports->get != nullptr;
	const uint32_t inPorts = hasPorts ? std::max<uint32_t>(1, ports->count(plugin_, true)) : 1;
	const uint32_t outPorts = hasPorts ? std::max<uint32_t>(1, ports->count(plugin_, false)) : 1;
	const auto channelsOf = [&](uint32_t index, bool input) {
		clap_audio_port_info info {};
		return hasPorts && ports->get(plugin_, index, input, &info) ? std::clamp<uint32_t>(info.channel_count, 1, 2) : 2u;
	};
	inBuffers_.assign(inPorts, clap_audio_buffer {});
	outBuffers_.assign(outPorts, clap_audio_buffer {});
	inPtrs_.assign(static_cast<size_t>(inPorts) * 2, nullptr);
	outPtrs_.assign(static_cast<size_t>(outPorts) * 2, nullptr);
	silence_.clear();
	discard_.clear();
	silence_.reserve(static_cast<size_t>(inPorts) * 2);
	discard_.reserve(static_cast<size_t>(outPorts) * 2);
	port0In_ = channelsOf(0, true);
	port0Out_ = channelsOf(0, false);
	monoIn_.assign(port0In_ == 1 ? n : 0, 0.0f);
	for (uint32_t i = 0; i < inPorts; ++i) {
		inBuffers_[i].data32 = &inPtrs_[static_cast<size_t>(i) * 2];
		inBuffers_[i].channel_count = i == 0 ? port0In_ : channelsOf(i, true);
		for (uint32_t c = 0; i > 0 && c < inBuffers_[i].channel_count; ++c) {
			silence_.emplace_back(n, 0.0f);
			inPtrs_[static_cast<size_t>(i) * 2 + c] = silence_.back().data();
		}
	}
	for (uint32_t i = 0; i < outPorts; ++i) {
		outBuffers_[i].data32 = &outPtrs_[static_cast<size_t>(i) * 2];
		outBuffers_[i].channel_count = i == 0 ? port0Out_ : channelsOf(i, false);
		for (uint32_t c = 0; i > 0 && c < outBuffers_[i].channel_count; ++c) {
			discard_.emplace_back(n, 0.0f);
			outPtrs_[static_cast<size_t>(i) * 2 + c] = discard_.back().data();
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
	audioThread_.store(ClapHostExtensions::thisThread(), std::memory_order_release);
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
	// PORT 0 IS THE CALLER'S SIGNAL: stereo through, or a mono port fed the mix of both and answered to both. The other ports were built at `activate`.
	if (port0In_ == 1) {
		for (int i = 0; i < frames; ++i) {
			monoIn_[static_cast<size_t>(i)] = 0.5f * (left[i] + right[i]);
		}
		inPtrs_[0] = monoIn_.data();
		inPtrs_[1] = nullptr;
	}
	else {
		inPtrs_[0] = left;
		inPtrs_[1] = right;
	}
	outPtrs_[0] = outL_.data();
	outPtrs_[1] = port0Out_ == 1 ? nullptr : outR_.data();
	// THE TRANSPORT, every block (a plugin must never read one nobody wrote): what the host has, with the flags saying which parts it has.
	buildTransport();
	const clap_input_events inEvents { this, ClapEventLists::inSize, ClapEventLists::inAt };
	const clap_output_events outEvents { this, ClapEventLists::outPush };
	outCount_ = 0;
	clap_process p {};
	p.steady_time = -1;
	p.frames_count = static_cast<uint32_t>(frames);
	p.transport = &transport_;
	p.audio_inputs = inBuffers_.data();
	p.audio_inputs_count = static_cast<uint32_t>(inBuffers_.size());
	p.audio_outputs = outBuffers_.data();
	p.audio_outputs_count = static_cast<uint32_t>(outBuffers_.size());
	p.in_events = &inEvents;
	p.out_events = &outEvents;
	inProcess_.store(true, std::memory_order_release);
	const clap_process_status status = plugin_->process(plugin_, &p);
	inProcess_.store(false, std::memory_order_release);
	inCount_ = 0; // the plugin has had them, whatever it answered
	modCount_ = 0;
	if (status == CLAP_PROCESS_ERROR) {
		return false;
	}
	// ONLY AN ANSWERED BLOCK REPLACES THE CALLER'S.
	std::memcpy(left, outL_.data(), sizeof(float) * static_cast<size_t>(frames));
	if (port0Out_ == 1) {
		std::memcpy(right, outL_.data(), sizeof(float) * static_cast<size_t>(frames));
	}
	else {
		std::memcpy(right, outR_.data(), sizeof(float) * static_cast<size_t>(frames));
	}
	return true;
}

void ClapGuest::flushParams() {
	if (!active_ || plugin_ == nullptr) {
		return;
	}
	const auto* ext = static_cast<const clap_plugin_params*>(plugin_->get_extension(plugin_, CLAP_EXT_PARAMS));
	if (ext == nullptr || ext->flush == nullptr) {
		return;
	}
	const clap_input_events inEvents { this, ClapEventLists::inSize, ClapEventLists::inAt };
	const clap_output_events outEvents { this, ClapEventLists::outPush };
	outCount_ = 0;
	// THIS THREAD IS THE AUDIO THREAD FOR THE CALL (CLAP lets a host name any thread, one at a time: the caller keeps processing out meanwhile), and a request made from
	// inside it is served by it.
	const uint64_t before = audioThread_.exchange(ClapHostExtensions::thisThread(), std::memory_order_acq_rel);
	inProcess_.store(true, std::memory_order_release);
	ext->flush(plugin_, &inEvents, &outEvents);
	inProcess_.store(false, std::memory_order_release);
	audioThread_.store(before, std::memory_order_release);
	inCount_ = 0;
	modCount_ = 0;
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
	// THE EDITOR GOES FIRST: its window is destroyed before the plugin is deactivated, and it is never touched after.
	guiClose();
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

OpenResult openHostedPlugin(const std::string& path, const std::string& pluginId, const HostRoads& roads) {
	OpenResult r;
	// CLAP IS THE ONLY FORMAT SO FAR. A second one is tried here, by what the file is, and the device never learns which answered.
	r.plugin = ClapGuest::open(path, pluginId, roads, r.error);
	return r;
}

} // namespace feathers::hosting

namespace feathers::hosting {

namespace {
HostedPlugin::ParamInfo declarationOf(const clap_param_info& info) {
	HostedPlugin::ParamInfo p;
	p.id = info.id;
	p.name = info.name;
	p.min = info.min_value;
	p.max = info.max_value;
	p.def = info.default_value;
	p.stepped = (info.flags & CLAP_PARAM_IS_STEPPED) != 0;
	p.modulatable = (info.flags & CLAP_PARAM_IS_MODULATABLE) != 0;
	p.automatable = (info.flags & CLAP_PARAM_IS_AUTOMATABLE) != 0;
	p.hidden = (info.flags & CLAP_PARAM_IS_HIDDEN) != 0;
	p.readOnly = (info.flags & CLAP_PARAM_IS_READONLY) != 0;
	return p;
}
} // namespace

std::vector<HostedPlugin::ParamInfo> ClapGuest::params() {
	std::vector<ParamInfo> all;
	if (plugin_ == nullptr) {
		return all;
	}
	const auto* ext = static_cast<const clap_plugin_params*>(plugin_->get_extension(plugin_, CLAP_EXT_PARAMS));
	if (ext == nullptr || ext->count == nullptr || ext->get_info == nullptr) {
		return all;
	}
	const uint32_t n = ext->count(plugin_);
	all.reserve(n);
	for (uint32_t i = 0; i < n; ++i) {
		clap_param_info info {};
		if (ext->get_info(plugin_, i, &info)) {
			all.push_back(declarationOf(info));
		}
	}
	return all;
}

bool ClapGuest::valueText(uint32_t id, double value, std::string* out) {
	if (plugin_ == nullptr) {
		return false;
	}
	const auto* ext = static_cast<const clap_plugin_params*>(plugin_->get_extension(plugin_, CLAP_EXT_PARAMS));
	char text[CLAP_NAME_SIZE] = {};
	if (ext == nullptr || ext->value_to_text == nullptr || !ext->value_to_text(plugin_, id, value, text, sizeof(text))) {
		return false;
	}
	text[sizeof(text) - 1] = '\0';
	*out = text;
	return true;
}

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
			*out = declarationOf(info);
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

namespace feathers::hosting {

void ClapGuest::onMainThread() {
	if (plugin_ == nullptr) {
		return;
	}
	mainThread_.store(ClapHostExtensions::thisThread(), std::memory_order_release);
	if (callbackRequested_.exchange(false, std::memory_order_acq_rel)) {
		plugin_->on_main_thread(plugin_);
	}
	if (dirtyRequested_.exchange(false, std::memory_order_acq_rel) && roads_.markDirty != nullptr) {
		roads_.markDirty(roads_.ctx);
	}
}

void ClapGuest::onTimer(uint32_t timerId) {
	if (plugin_ == nullptr) {
		return;
	}
	const auto* ext = static_cast<const clap_plugin_timer_support*>(plugin_->get_extension(plugin_, CLAP_EXT_TIMER_SUPPORT));
	if (ext != nullptr && ext->on_timer != nullptr) {
		ext->on_timer(plugin_, timerId);
	}
}

void ClapGuest::onFd(int fd, uint32_t flags) {
	if (plugin_ == nullptr) {
		return;
	}
	const auto* ext = static_cast<const clap_plugin_posix_fd_support*>(plugin_->get_extension(plugin_, CLAP_EXT_POSIX_FD_SUPPORT));
	if (ext != nullptr && ext->on_fd != nullptr) {
		ext->on_fd(plugin_, fd, static_cast<clap_posix_fd_flags_t>(flags));
	}
}

} // namespace feathers::hosting

namespace feathers::hosting {

namespace {

#if defined(__linux__)
constexpr const char* kGuiApi = CLAP_WINDOW_API_X11;
#elif defined(__APPLE__)
constexpr const char* kGuiApi = CLAP_WINDOW_API_COCOA;
#else
constexpr const char* kGuiApi = CLAP_WINDOW_API_WIN32;
#endif

const clap_plugin_gui* guiExt(const clap_plugin* p) {
	return p == nullptr ? nullptr : static_cast<const clap_plugin_gui*>(p->get_extension(p, CLAP_EXT_GUI));
}

clap_window windowOf(uint64_t native) {
	clap_window w {};
	w.api = kGuiApi;
#if defined(__linux__)
	w.x11 = static_cast<clap_xwnd>(native);
#else
	w.ptr = reinterpret_cast<void*>(static_cast<uintptr_t>(native));
#endif
	return w;
}

} // namespace

ClapGuest::GuiKind ClapGuest::guiKind() {
	const clap_plugin_gui* gui = guiExt(plugin_);
	if (gui == nullptr || gui->is_api_supported == nullptr || gui->create == nullptr) {
		return GuiKind::None;
	}
	if (gui->is_api_supported(plugin_, kGuiApi, false)) {
		return GuiKind::Embedded;
	}
	return gui->is_api_supported(plugin_, kGuiApi, true) ? GuiKind::FloatingOnly : GuiKind::None;
}

bool ClapGuest::guiRescale(double scale, uint32_t* width, uint32_t* height) {
	const clap_plugin_gui* gui = guiExt(plugin_);
	uint32_t w = 0;
	uint32_t h = 0;
	if (gui == nullptr || !guiOpen_ || gui->get_size == nullptr) {
		return false;
	}
#if !defined(__APPLE__) // a macOS editor is sized in points and the system scales it (see `guiOpen`)
	if (gui->set_scale != nullptr) {
		(void)gui->set_scale(plugin_, scale); // one that refuses keeps its own size, which is what it answers below
	}
#else
	(void)scale;
#endif
	// THE SIZE IS WHAT THE PLUGIN SAYS IT IS, whether or not it took the scale.
	if (!gui->get_size(plugin_, &w, &h) || w == 0 || h == 0) {
		return false;
	}
	*width = w;
	*height = h;
	return true;
}

bool ClapGuest::guiOpen(uint64_t parent, double scale, uint32_t* width, uint32_t* height) {
	const clap_plugin_gui* gui = guiExt(plugin_);
	if (gui == nullptr || guiOpen_ || guiKind() != GuiKind::Embedded) {
		return false;
	}
	if (!gui->create(plugin_, kGuiApi, false)) {
		return false;
	}
	guiOpen_ = true;
	// SCALE: Windows and Linux editors are sized in physical pixels and told the scale; a macOS editor is sized in logical points and the system scales it, so CLAP's `set_scale` is not called there.
#if !defined(__APPLE__)
	if (gui->set_scale != nullptr) {
		(void)gui->set_scale(plugin_, scale); // a plugin that ignores it sizes itself
	}
#else
	(void)scale;
#endif
	uint32_t w = 0;
	uint32_t h = 0;
	if (gui->get_size == nullptr || !gui->get_size(plugin_, &w, &h) || w == 0 || h == 0) {
		guiClose();
		return false;
	}
	const clap_window win = windowOf(parent);
	if (gui->set_parent == nullptr || !gui->set_parent(plugin_, &win)) {
		guiClose();
		return false;
	}
	*width = w;
	*height = h;
	return true;
}

bool ClapGuest::guiOpenFloating(uint64_t transientFor, double scale) {
	const clap_plugin_gui* gui = guiExt(plugin_);
	if (gui == nullptr || guiOpen_ || guiKind() == GuiKind::None) {
		return false;
	}
	if (!gui->create(plugin_, kGuiApi, true)) {
		return false;
	}
	guiOpen_ = true;
#if !defined(__APPLE__)
	if (gui->set_scale != nullptr) {
		(void)gui->set_scale(plugin_, scale);
	}
#else
	(void)scale;
#endif
	if (transientFor != 0 && gui->set_transient != nullptr) {
		const clap_window win = windowOf(transientFor);
		(void)gui->set_transient(plugin_, &win);
	}
	return true;
}

bool ClapGuest::guiCanResize() {
	const clap_plugin_gui* gui = guiExt(plugin_);
	return guiOpen_ && gui != nullptr && gui->can_resize != nullptr && gui->can_resize(plugin_);
}

bool ClapGuest::guiSetSize(uint32_t* width, uint32_t* height) {
	const clap_plugin_gui* gui = guiExt(plugin_);
	if (!guiOpen_ || gui == nullptr || gui->set_size == nullptr) {
		return false;
	}
	if (gui->adjust_size != nullptr) {
		(void)gui->adjust_size(plugin_, width, height);
	}
	return gui->set_size(plugin_, *width, *height);
}

void ClapGuest::guiShow() {
	const clap_plugin_gui* gui = guiExt(plugin_);
	if (guiOpen_ && gui != nullptr && gui->show != nullptr) {
		(void)gui->show(plugin_);
	}
}

void ClapGuest::guiHide() {
	const clap_plugin_gui* gui = guiExt(plugin_);
	if (guiOpen_ && gui != nullptr && gui->hide != nullptr) {
		(void)gui->hide(plugin_);
	}
}

void ClapGuest::guiClose() {
	const clap_plugin_gui* gui = guiExt(plugin_);
	if (guiOpen_ && gui != nullptr) {
		if (gui->hide != nullptr) {
			(void)gui->hide(plugin_);
		}
		if (gui->destroy != nullptr) {
			gui->destroy(plugin_);
		}
	}
	guiOpen_ = false;
}

} // namespace feathers::hosting

namespace feathers::hosting {

void ClapGuest::buildTransport() noexcept {
	const HostTransport& in = transportIn_;
	clap_event_transport& t = transport_;
	t = {};
	t.header.size = sizeof(t);
	t.header.time = 0;
	t.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
	t.header.type = CLAP_EVENT_TRANSPORT;
	t.header.flags = 0;
	uint32_t flags = 0;
	if (in.tempoBpm > 0.0) {
		flags |= CLAP_TRANSPORT_HAS_TEMPO;
		t.tempo = in.tempoBpm;
	}
	if (std::isfinite(in.songBeats)) {
		flags |= CLAP_TRANSPORT_HAS_BEATS_TIMELINE;
		t.song_pos_beats = static_cast<clap_beattime>(std::llround(in.songBeats * static_cast<double>(CLAP_BEATTIME_FACTOR)));
	}
	if (std::isfinite(in.songSeconds)) {
		flags |= CLAP_TRANSPORT_HAS_SECONDS_TIMELINE;
		t.song_pos_seconds = static_cast<clap_sectime>(std::llround(in.songSeconds * static_cast<double>(CLAP_SECTIME_FACTOR)));
	}
	if (in.signatureNumerator > 0 && in.signatureDenominator > 0) {
		flags |= CLAP_TRANSPORT_HAS_TIME_SIGNATURE;
		t.tsig_num = static_cast<uint16_t>(in.signatureNumerator);
		t.tsig_denom = static_cast<uint16_t>(in.signatureDenominator);
		// THE BAR THE SONG IS IN, when the beats are known: a bar is `num * 4 / den` quarter-note beats long.
		if (std::isfinite(in.songBeats) && in.songBeats >= 0.0) {
			const double barLength = static_cast<double>(in.signatureNumerator) * 4.0 / static_cast<double>(in.signatureDenominator);
			const double bar = std::floor(in.songBeats / barLength);
			t.bar_number = static_cast<int32_t>(bar);
			t.bar_start = static_cast<clap_beattime>(std::llround(bar * barLength * static_cast<double>(CLAP_BEATTIME_FACTOR)));
		}
	}
	if (in.playing) {
		flags |= CLAP_TRANSPORT_IS_PLAYING;
	}
	if (in.recording) {
		flags |= CLAP_TRANSPORT_IS_RECORDING;
	}
	if (in.looping) {
		flags |= CLAP_TRANSPORT_IS_LOOP_ACTIVE;
	}
	t.flags = flags;
}

uint32_t ClapGuest::readLatency() const {
	if (plugin_ == nullptr) {
		return 0;
	}
	const auto* ext = static_cast<const clap_plugin_latency*>(plugin_->get_extension(plugin_, CLAP_EXT_LATENCY));
	return ext != nullptr && ext->get != nullptr ? ext->get(plugin_) : 0u;
}

uint32_t ClapGuest::latencySamples() {
	const uint32_t samples = readLatency();
	lastLatency_.store(samples, std::memory_order_release);
	return samples;
}

bool ClapGuest::tailSamples(uint32_t* out) {
	if (plugin_ == nullptr) {
		return false;
	}
	const auto* ext = static_cast<const clap_plugin_tail*>(plugin_->get_extension(plugin_, CLAP_EXT_TAIL));
	if (ext == nullptr || ext->get == nullptr) {
		return false;
	}
	*out = ext->get(plugin_);
	return true;
}

} // namespace feathers::hosting

namespace feathers::hosting {

void ClapGuest::resetPlugin() {
	// ONLY A PLUGIN THAT IS PROCESSING has anything to clear (CLAP: `reset` is for the audio thread, active and started).
	if (plugin_ != nullptr && plugin_->reset != nullptr && processing_) {
		plugin_->reset(plugin_);
	}
}

} // namespace feathers::hosting
