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
#include "hosting/plugin_directory.h"

#if defined(FEATHERS_HOST_VST3)
#include "hosting/vst3_guest.h"
#endif

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <functional>
#include <thread>

namespace feathers::hosting {

namespace {

ClapGuest* guestOf(const clap_host* host) { return static_cast<ClapGuest*>(host->host_data); }
/// The id this host gives the control events' space (the core space is 0; any other number is ours to choose).
constexpr uint16_t kControlSpaceId = 1;
/// Whether the host offers the display extension at all (a test seam: false is a host that does not know it).
std::atomic<bool> gOfferDisplay { true };

} // namespace

void setOfferOptInDisplayForTest(bool offer) { gOfferDisplay.store(offer, std::memory_order_relaxed); }

// THE EVENT LISTS THE PLUGIN IS HANDED: the parameter values waiting (`queueParamValue`), and a recorder for what it does to its own parameters.
struct ClapEventLists {
	static uint32_t inSize(const clap_input_events* l) {
		const auto* g = static_cast<const ClapGuest*>(l->ctx);
		return static_cast<uint32_t>(g->inCount_ + g->modCount_ + g->controlCount_ + (g->notesInList_ ? g->noteCount_ : 0));
	}
	static const clap_event_header* inAt(const clap_input_events* l, uint32_t i) {
		const auto* g = static_cast<const ClapGuest*>(l->ctx);
		if (i < g->inCount_) {
			return &g->inEvents_[i].header;
		}
		if (i - g->inCount_ < g->modCount_) {
			return &g->modEvents_[i - g->inCount_].header;
		}
		const size_t at = i - g->inCount_ - g->modCount_;
		// ITS FIRST FIVE WORDS ARE A CLAP EVENT'S HEADER (`control_events.h`).
		if (at < g->controlCount_) {
			return reinterpret_cast<const clap_event_header*>(&g->controlEvents_[at]);
		}
		// THE NOTES COME LAST: the values and the offsets are at time 0 and the notes follow in the order they were queued, so the list is in time order as CLAP asks.
		const size_t note = at - g->controlCount_;
		return g->notesInList_ && note < g->noteCount_ ? reinterpret_cast<const clap_event_header*>(&g->noteEvents_[note]) : nullptr;
	}
	static bool outPush(const clap_output_events* l, const clap_event_header* h) {
		auto* g = static_cast<ClapGuest*>(l->ctx);
		if (h == nullptr) {
			return false;
		}
		if (const uint16_t space = g->controlSpace_.load(std::memory_order_acquire); space != 0 && h->space_id == space) {
			outControl(*g, *h);
			return true;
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
	/// A HAND ON A DECLARED CONTROL (`control_events.h`): an event too short, with no key, or a value that is no number is let go.
	static void outControl(ClapGuest& g, const clap_event_header& h) {
		ClapGuest::GuestEvent e;
		const char* key = nullptr;
		if ((h.type == OPTIN_EVENT_CONTROL_GESTURE_BEGIN || h.type == OPTIN_EVENT_CONTROL_GESTURE_END) && h.size >= sizeof(optin_event_control_gesture)) {
			e.kind = h.type == OPTIN_EVENT_CONTROL_GESTURE_BEGIN ? ClapGuest::GuestEvent::Kind::ControlBegin : ClapGuest::GuestEvent::Kind::ControlEnd;
			key = reinterpret_cast<const optin_event_control_gesture&>(h).key;
		}
		else if (h.type == OPTIN_EVENT_CONTROL_SET && h.size >= sizeof(optin_event_control_set)) {
			const auto& set = reinterpret_cast<const optin_event_control_set&>(h);
			e.kind = ClapGuest::GuestEvent::Kind::ControlValue;
			e.value = set.value;
			key = set.key;
		}
		if (key == nullptr || key[0] == 0 || std::memchr(key, 0, OPTIN_KEY_SIZE) == nullptr || !std::isfinite(e.value)) {
			return;
		}
		static_assert(ClapGuest::GuestEvent::kKeyBytes == OPTIN_KEY_SIZE);
		std::memcpy(e.key.data(), key, std::strlen(key) + 1);
		// A RUN OF VALUES FOR ONE CONTROL IS ITS LAST, so that a long drag within a block leaves room for its end.
		if (e.kind == ClapGuest::GuestEvent::Kind::ControlValue && g.outCount_ > 0 && g.outEvents_[g.outCount_ - 1].kind == e.kind
		    && g.outEvents_[g.outCount_ - 1].key == e.key) {
			g.outEvents_[g.outCount_ - 1] = e;
		}
		else if (g.outCount_ < g.outEvents_.size()) {
			g.outEvents_[g.outCount_++] = e;
		}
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
	// param-mod-display (draft, `guest/param_mod_display.h`): THREAD-SAFE, answered from the device's published snapshot. Each struct is filled whole on our
	// side and copied no further than the plugin's `size` says, which is then set to what was written: a plugin built against a shorter struct gets its prefix.
	template <typename T>
	static void copyPrefix(T* out, const T& full) {
		const uint32_t n = std::min<uint32_t>(out->size, static_cast<uint32_t>(sizeof(T)));
		if (n < sizeof(uint32_t)) {
			return;
		}
		std::memcpy(reinterpret_cast<char*>(out) + sizeof(uint32_t), reinterpret_cast<const char*>(&full) + sizeof(uint32_t), n - sizeof(uint32_t));
		out->size = n;
	}
	// THE TABLE'S CONTEXT IS THE GUEST'S OWN `clap_host` (the CLAP binding's choice), so each call finds its guest as every other extension does.
	static ClapGuest* guestOfCtx(void* ctx) { return guestOf(static_cast<const clap_host*>(ctx)); }
	static uint64_t modGeneration(void* ctx) {
		ClapGuest* g = guestOfCtx(ctx);
		return g->roads_.modDisplayGeneration(g->roads_.ctx);
	}
	static bool modGet(void* ctx, uint32_t id, optin_param_mod_display* out) {
		ClapGuest* g = guestOfCtx(ctx);
		if (out == nullptr) {
			return false;
		}
		optin_param_mod_display full {};
		full.size = sizeof(full);
		if (!g->roads_.modDisplayGet(g->roads_.ctx, id, &full)) {
			return false;
		}
		copyPrefix(out, full);
		return true;
	}
	// MANY AT ONCE: the device fills its whole structs from one snapshot, each then copied no further than the plugin's own `size` for it.
	static bool modGetMany(void* ctx, const uint32_t* ids, uint32_t n, optin_param_mod_display* out) {
		ClapGuest* g = guestOfCtx(ctx);
		if (out == nullptr || (ids == nullptr && n > 0)) {
			return false;
		}
		constexpr uint32_t kChunk = 64; // the stack, not the heap: an editor with more dials is answered in chunks of one snapshot each
		for (uint32_t at = 0; at < n; at += kChunk) {
			const uint32_t m = std::min(kChunk, n - at);
			std::array<optin_param_mod_display, kChunk> full {};
			for (uint32_t i = 0; i < m; ++i) {
				full[i].size = sizeof(optin_param_mod_display);
			}
			if (!g->roads_.modDisplayGetMany(g->roads_.ctx, ids + at, m, full.data())) {
				return false;
			}
			for (uint32_t i = 0; i < m; ++i) {
				copyPrefix(&out[at + i], full[i]);
			}
		}
		return true;
	}
	static bool modColors(void* ctx, optin_param_mod_display_colors* out) {
		ClapGuest* g = guestOfCtx(ctx);
		if (out == nullptr) {
			return false;
		}
		optin_param_mod_display_colors full {};
		full.size = sizeof(full);
		if (!g->roads_.modDisplayColors(g->roads_.ctx, &full)) {
			return false;
		}
		copyPrefix(out, full);
		return true;
	}
	static void modDrawsFromBase(void* ctx, uint32_t id) {
		ClapGuest* g = guestOfCtx(ctx);
		if (g->roads_.modDisplayDrawsFromBase != nullptr) {
			g->roads_.modDisplayDrawsFromBase(g->roads_.ctx, id);
		}
	}
	static bool modAssignClick(void* ctx, uint32_t id) {
		ClapGuest* g = guestOfCtx(ctx);
		return g->roads_.modDisplayAssignClick(g->roads_.ctx, id);
	}
	static bool modAssignDrag(void* ctx, uint32_t id, uint32_t phase, double travel) {
		ClapGuest* g = guestOfCtx(ctx);
		return g->roads_.modDisplayAssignDrag != nullptr && g->roads_.modDisplayAssignDrag(g->roads_.ctx, id, phase, travel);
	}

	static bool modGetControl(void* ctx, const char* key, optin_param_mod_display* out) {
		ClapGuest* g = guestOfCtx(ctx);
		if (key == nullptr || out == nullptr || g->roads_.modDisplayGetControl == nullptr) {
			return false;
		}
		optin_param_mod_display full {};
		full.size = sizeof(full);
		if (!g->roads_.modDisplayGetControl(g->roads_.ctx, key, &full)) {
			return false;
		}
		copyPrefix(out, full);
		return true;
	}
	static bool modAssignClickControl(void* ctx, const char* key) {
		ClapGuest* g = guestOfCtx(ctx);
		return key != nullptr && g->roads_.modDisplayAssignClickControl != nullptr && g->roads_.modDisplayAssignClickControl(g->roads_.ctx, key);
	}
	static bool modAssignDragControl(void* ctx, const char* key, uint32_t phase, double travel) {
		ClapGuest* g = guestOfCtx(ctx);
		return key != nullptr && g->roads_.modDisplayAssignDragControl != nullptr && g->roads_.modDisplayAssignDragControl(g->roads_.ctx, key, phase, travel);
	}

	// mod-outputs, the host's side (draft, `guest/mod_outputs.h`): the plugin's list changed. Main thread, passed to the device.
	static void modOutputsChanged(void* ctx) {
		ClapGuest* g = guestOfCtx(ctx);
		if (g->roads_.modOutputsChanged != nullptr) {
			g->roads_.modOutputsChanged(g->roads_.ctx);
		}
	}

	// event-registry: the one space beside the core's this host speaks, the declared controls' events.
	static bool queryEventSpace(const clap_host* h, const char* name, uint16_t* space) {
		if (name == nullptr || space == nullptr || std::strcmp(name, OPTIN_CONTROL_EVENT_SPACE) != 0) {
			if (space != nullptr) {
				*space = UINT16_MAX;
			}
			return false;
		}
		*space = kControlSpaceId;
		guestOf(h)->controlSpace_.store(kControlSpaceId, std::memory_order_release);
		return true;
	}
	static constexpr clap_host_event_registry kEventRegistry { queryEventSpace };

	static const void* extension(const clap_host* h, const char* id) {
		if (std::strcmp(id, CLAP_EXT_EVENT_REGISTRY) == 0) {
			return &kEventRegistry;
		}
		if (std::strcmp(id, OPTIN_EXT_MOD_OUTPUTS_HOST) == 0) {
			return &guestOf(h)->modOutputsHostTable_;
		}
		if (std::strcmp(id, OPTIN_EXT_DECLARATION_HOST) == 0) {
			return &guestOf(h)->declarationHostTable_;
		}
		if (!gOfferDisplay.load(std::memory_order_relaxed) && (std::strncmp(id, "com.owletrecords.opt-in.param-mod-display", 41) == 0 || std::strcmp(id, OPTIN_EXT_DECLARED_DISPLAY) == 0)) {
			return nullptr; // a host without the display extension (a test seam)
		}
		if (std::strcmp(id, OPTIN_EXT_DECLARED_DISPLAY) == 0) {
			const HostRoads& r = guestOf(h)->roads_;
			return r.modDisplayGetControl != nullptr && r.modDisplayAssignClickControl != nullptr && r.modDisplayAssignDragControl != nullptr
			           ? &guestOf(h)->declaredDisplayTable_
			           : nullptr;
		}
		// v1, and the drafts before it (5, 4, 3), all with the one table.
		if (std::strcmp(id, OPTIN_EXT_PARAM_MOD_DISPLAY) == 0 || std::strcmp(id, OPTIN_EXT_PARAM_MOD_DISPLAY_DRAFT5) == 0
		    || std::strcmp(id, OPTIN_EXT_PARAM_MOD_DISPLAY_BEFORE) == 0 || std::strcmp(id, OPTIN_EXT_PARAM_MOD_DISPLAY_BEFORE_THAT) == 0) {
			const HostRoads& r = guestOf(h)->roads_;
			return r.modDisplayGeneration != nullptr && r.modDisplayGet != nullptr && r.modDisplayGetMany != nullptr && r.modDisplayColors != nullptr
			               && r.modDisplayAssignClick != nullptr
			           ? &guestOf(h)->modDisplayTable_
			           : nullptr;
		}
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
	// WHAT THIS HOST HONOURS of mod outputs: both values of a stereo output.
	g->modOutputsHostTable_ = optin_host_mod_outputs { sizeof(optin_host_mod_outputs), &g->host_, OPTIN_MOD_OUTPUTS_HOST_STEREO, ClapHostExtensions::modOutputsChanged };
	g->declarationHostTable_ = optin_host_declaration { sizeof(optin_host_declaration), &g->host_,
		                                                OPTIN_DECLARATION_HOST_STEREO | (roads.takesControlEdits ? OPTIN_DECLARATION_HOST_EDITS : 0u) };
	g->modDisplayTable_ = optin_host_param_mod_display { sizeof(optin_host_param_mod_display), &g->host_, ClapHostExtensions::modGeneration,
		                                                 ClapHostExtensions::modGet, ClapHostExtensions::modGetMany, ClapHostExtensions::modColors,
		                                                 ClapHostExtensions::modAssignClick, ClapHostExtensions::modAssignDrag, ClapHostExtensions::modDrawsFromBase };
	g->declaredDisplayTable_ = optin_host_declared_display { sizeof(optin_host_declared_display), &g->host_, ClapHostExtensions::modGetControl,
		                                                   ClapHostExtensions::modAssignClickControl, ClapHostExtensions::modAssignDragControl };

	// A FILE THAT HAS NEVER OPENED is guarded while its code runs (load, entry init, create, init): see FirstOpenScope.
	const FirstOpenScope firstOpen(path, false);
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
	// ITS MODULATION OUTPUTS, if it publishes them: a table whose three calls lie within its size, or none.
	if (const auto* mo = static_cast<const optin_plugin_mod_outputs*>(g->plugin_->get_extension(g->plugin_, OPTIN_EXT_MOD_OUTPUTS));
	    mo != nullptr && mo->size >= offsetof(optin_plugin_mod_outputs, values) + sizeof(mo->values) && mo->count != nullptr && mo->get_info != nullptr && mo->values != nullptr) {
		g->modOutputs_ = mo;
	}
	// ITS DECLARED SOURCES' VALUES come through its declaration's table, where it has that entry.
	if (const auto* said = static_cast<const optin_plugin_declaration*>(g->plugin_->get_extension(g->plugin_, OPTIN_EXT_DECLARATION));
	    said != nullptr && said->size >= offsetof(optin_plugin_declaration, source_values) + sizeof(said->source_values) && said->source_values != nullptr) {
		g->declaration_ = said;
	}
	return g;
}

size_t ClapGuest::modOutputCount() { return modOutputs_ != nullptr ? modOutputs_->count(modOutputs_->ctx) : 0; }

bool ClapGuest::modOutputInfo(size_t index, ModOutputInfo* out) {
	if (modOutputs_ == nullptr || out == nullptr) {
		return false;
	}
	optin_mod_output_info info {};
	info.size = sizeof(info);
	if (!modOutputs_->get_info(modOutputs_->ctx, static_cast<uint32_t>(index), &info)) {
		return false;
	}
	info.name[sizeof(info.name) - 1] = 0;
	out->id = info.id;
	out->name = info.name;
	out->bipolar = (info.flags & OPTIN_MOD_OUTPUTS_BIPOLAR) != 0u;
	out->stereo = (info.flags & OPTIN_MOD_OUTPUTS_STEREO) != 0u;
	out->rgb = (static_cast<uint32_t>(info.color.red) << 16) | (static_cast<uint32_t>(info.color.green) << 8) | info.color.blue;
	return true;
}

size_t ClapGuest::modOutputValues(float* out, size_t capacity) {
	if (modOutputs_ == nullptr || out == nullptr || capacity == 0 || !active_) {
		return 0;
	}
	const uint32_t n = modOutputs_->values(modOutputs_->ctx, out, static_cast<uint32_t>(std::min<size_t>(capacity, UINT32_MAX)));
	return std::min<size_t>(n, capacity);
}

size_t ClapGuest::declaredSourceValues(float* out, size_t capacity) {
	if (declaration_ == nullptr || out == nullptr || capacity == 0 || !active_) {
		return 0;
	}
	const uint32_t n = declaration_->source_values(declaration_->ctx, out, static_cast<uint32_t>(std::min<size_t>(capacity, UINT32_MAX)));
	return std::min<size_t>(n, capacity);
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
	// EXACTLY THE INPUTS IT DECLARED, none included: an instrument that has no audio input is handed none (CLAP's `audio_inputs_count` is the plugin's own number). A plugin
	// with no `audio-ports` extension at all has one stereo port each way.
	const uint32_t inPorts = hasPorts ? ports->count(plugin_, true) : 1;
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
	port0In_ = inPorts == 0 ? 0u : channelsOf(0, true);
	hasAudioIn_ = inPorts > 0;
	// THE NOTE INPUT: the first port that reads CLAP's own note events. The host's port 0 is delivered there. A plugin with no such port but one that reads MIDI is
	// fed MIDI note on and off instead (the first such port); where a port reads both, CLAP's notes are kept.
	takesNotes_ = false;
	noteMidi_ = false;
	notePort_ = 0;
	noteCount_ = 0;
	noteLastOffset_ = 0;
	heldCount_ = 0;
	heldShown_.store(0, std::memory_order_relaxed);
	notesDropped_ = 0;
	if (const auto* notePorts = static_cast<const clap_plugin_note_ports*>(plugin_->get_extension(plugin_, CLAP_EXT_NOTE_PORTS));
	    notePorts != nullptr && notePorts->count != nullptr && notePorts->get != nullptr) {
		const uint32_t nIn = notePorts->count(plugin_, true);
		for (uint32_t i = 0; i < nIn && !takesNotes_; ++i) {
			clap_note_port_info info {};
			if (notePorts->get(plugin_, i, true, &info) && (info.supported_dialects & CLAP_NOTE_DIALECT_CLAP) != 0) {
				takesNotes_ = true;
				notePort_ = static_cast<uint16_t>(i);
			}
		}
		for (uint32_t i = 0; i < nIn && !takesNotes_; ++i) {
			clap_note_port_info info {};
			if (notePorts->get(plugin_, i, true, &info) && (info.supported_dialects & CLAP_NOTE_DIALECT_MIDI) != 0) {
				takesNotes_ = true;
				noteMidi_ = true;
				notePort_ = static_cast<uint16_t>(i);
			}
		}
		clap_note_port_info chosen {};
		noteMidiToo_ = takesNotes_ && notePorts->get(plugin_, notePort_, true, &chosen) && (chosen.supported_dialects & CLAP_NOTE_DIALECT_MIDI) != 0;
	}
	else {
		noteMidiToo_ = false;
	}
	controllersDropped_ = 0;
	// WHAT A PREVIOUS ACTIVATION LEFT HELD (a pedal down, a bend) is let go before anything else this one is told.
	if (takesNotes_) {
		queueNeutrals(-1, 0);
	}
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
	FirstOpenScope firstActivation(path_, true); // the first activation of a file that has never opened ends the guard for it
	if (!plugin_->activate(plugin_, sampleRate, 1, static_cast<uint32_t>(maxFrames))) {
		return false;
	}
	firstActivation.succeeded();
	maxFrames_ = maxFrames;
	active_ = true;
	return true;
}

void ClapGuest::deactivate() {
	// WHAT WAS WAITING FOR A BLOCK THAT WILL NOT COME is forgotten with the activation (a plugin deactivated drops its voices).
	forgetWaitingHolds();
	takesNotes_ = false;
	noteMidi_ = false;
	noteCount_ = 0;
	noteLastOffset_ = 0;
	heldCount_ = 0;
	heldShown_.store(0, std::memory_order_relaxed);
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
	if (port0In_ == 0) {
		// THE PLUGIN DECLARED NO AUDIO INPUT: nothing is handed it.
	}
	else if (port0In_ == 1) {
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
	// THE OUTPUT STARTS AS SILENCE, every block: a plugin that has nothing to say (an instrument with no note, an effect that went quiet and returns without writing) leaves
	// its buffers alone, and a host that hands back what it finds there replays the last block it heard, for ever. The scratch ports too: nobody reads them, but a plugin that
	// sums into its output starts from zero.
	const size_t bytes = sizeof(float) * static_cast<size_t>(frames);
	std::memset(outL_.data(), 0, bytes);
	std::memset(outR_.data(), 0, bytes);
	for (std::vector<float>& scratch : discard_) {
		std::memset(scratch.data(), 0, bytes);
	}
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
	// THE NOTES RIDE THIS BLOCK: each at its offset, none past the block's last sample (the order is kept, so the list stays in time order).
	for (size_t i = 0; i < noteCount_; ++i) {
		auto* header = reinterpret_cast<clap_event_header*>(&noteEvents_[i]);
		header->time = std::min<uint32_t>(header->time, static_cast<uint32_t>(frames) - 1u);
	}
	notesInList_ = true;
	eventsLastBlock_ = static_cast<uint32_t>(inCount_ + modCount_ + controlCount_ + noteCount_);
	inProcess_.store(true, std::memory_order_release);
	const clap_process_status status = plugin_->process(plugin_, &p);
	inProcess_.store(false, std::memory_order_release);
	notesInList_ = false;
	noteCount_ = 0; // the plugin has had them too
	heldDelivered_ = { sustainHeld_, sostenutoHeld_, bendHeld_, pressureHeld_ }; // what it has had of the controllers: the release record
	noteLastOffset_ = 0;
	inCount_ = 0; // the plugin has had them, whatever it answered
	modCount_ = 0;
	controlCount_ = 0;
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
	controlCount_ = 0;
}

bool ClapGuest::isInstrumentClass() const noexcept {
	bool instrument = false;
	for (const char* const* f = plugin_ != nullptr && plugin_->desc != nullptr ? plugin_->desc->features : nullptr; f != nullptr && *f != nullptr; ++f) {
		if (std::strcmp(*f, CLAP_PLUGIN_FEATURE_AUDIO_EFFECT) == 0) {
			return false; // an effect that also lists instrument is an effect
		}
		instrument = instrument || std::strcmp(*f, CLAP_PLUGIN_FEATURE_INSTRUMENT) == 0;
	}
	return instrument;
}

bool ClapGuest::queueNote(const HostNote& n) noexcept {
	if (!active_ || !takesNotes_) {
		return false;
	}
	if (n.kind == HostNote::Kind::Midi) {
		return queueController(n, std::max(n.offset, noteLastOffset_), n.port == 0 ? static_cast<int16_t>(notePort_) : n.port);
	}
	// AN END FOR EVERY NOTE (CC123/120 arrive so) ALSO LETS GO OF WHAT THE CHANNELS IT NAMES WERE LEFT HOLDING: put ahead of the ends, at their time.
	if ((n.kind == HostNote::Kind::Off || n.kind == HostNote::Kind::Choke) && n.key < 0 && n.noteId < 0) {
		queueNeutrals(n.channel, std::max(n.offset, noteLastOffset_));
	}
	if (noteMidi_ && n.kind == HostNote::Kind::Expression) {
		return queueMidiExpression(n, std::max(n.offset, noteLastOffset_), n.port == 0 ? static_cast<int16_t>(notePort_) : n.port);
	}
	const bool end = n.kind == HostNote::Kind::Off || n.kind == HostNote::Kind::Choke || (n.kind == HostNote::Kind::On && n.velocity <= 0.0);
	// A START OR AN EXPRESSION STOPS BEING TAKEN BEFORE THE LIST IS FULL, so that the ends of the notes already sounding always have room.
	if (noteCount_ >= (end ? kNoteCapacity : kNoteCapacity - kNoteReserve)) {
		++notesDropped_;
		return false;
	}
	const uint32_t time = std::max(n.offset, noteLastOffset_);
	const int16_t port = n.port == 0 ? static_cast<int16_t>(notePort_) : n.port;
	if (noteMidi_) {
		return queueMidiNote(n, end, time, port);
	}
	NoteEvent& slot = noteEvents_[noteCount_];
	if (n.kind == HostNote::Kind::Expression) {
		clap_event_note_expression e {};
		e.header = { sizeof(e), time, CLAP_CORE_EVENT_SPACE_ID, static_cast<uint16_t>(CLAP_EVENT_NOTE_EXPRESSION), 0 };
		e.expression_id = n.expressionId;
		e.note_id = n.noteId;
		e.port_index = port;
		e.channel = n.channel;
		e.key = n.key;
		e.value = n.value;
		slot.expression = e;
	}
	else {
		clap_event_note e {};
		e.header = { sizeof(e), time, CLAP_CORE_EVENT_SPACE_ID, static_cast<uint16_t>(end ? (n.kind == HostNote::Kind::Choke ? CLAP_EVENT_NOTE_CHOKE : CLAP_EVENT_NOTE_OFF) : CLAP_EVENT_NOTE_ON), 0 };
		e.note_id = n.noteId;
		e.port_index = port;
		e.channel = n.channel;
		e.key = n.key;
		e.velocity = end ? 0.0 : n.velocity;
		if (!end) {
			bool known = false;
			for (size_t i = 0; i < heldCount_ && !known; ++i) {
				known = held_[i].id == n.noteId && held_[i].port == port && held_[i].channel == n.channel && held_[i].key == n.key;
			}
			if (!known) {
				if (heldCount_ >= kHeldCapacity) {
					++notesDropped_;
					return false; // a note that could not be tracked is not started: it could never be ended
				}
				held_[heldCount_++] = HeldNote { n.noteId, port, n.channel, n.key };
			}
		}
		else {
			// AN END IS MATCHED AS CLAP MATCHES IT: -1 in the id, port, channel or key is any.
			for (size_t i = 0; i < heldCount_;) {
				const HeldNote& h = held_[i];
				if ((n.noteId < 0 || h.id == n.noteId) && (port < 0 || h.port == port) && (n.channel < 0 || h.channel == n.channel) && (n.key < 0 || h.key == n.key)) {
					held_[i] = held_[--heldCount_];
				}
				else {
					++i;
				}
			}
		}
		slot.note = e;
	}
	noteLastOffset_ = time;
	++noteCount_;
	heldShown_.store(static_cast<uint32_t>(heldCount_), std::memory_order_relaxed);
	return true;
}

// THE MIDI DIALECT: a note on is 0x9n key velocity (1..127: the velocity 0 that means "off" in MIDI is never sent for a start), a note off or a choke is 0x8n key 0, the channel and
// key as the host gave them (a key past 127 or a channel past 15 is not a MIDI note: refused, counted). An expression has no MIDI form here and is refused. An end is matched as CLAP
// matches it (-1 is any), and one MIDI note off goes for each distinct note it ends, so a wildcard end is expanded against what is held. The list room is the same as CLAP's.
bool ClapGuest::queueMidiNote(const HostNote& n, bool end, uint32_t time, int16_t port) noexcept {
	if (n.kind == HostNote::Kind::Expression) {
		return false;
	}
	const auto put = [&](uint8_t status, int16_t channel, int16_t key, uint8_t velocity) {
		clap_event_midi e {};
		e.header = { sizeof(e), time, CLAP_CORE_EVENT_SPACE_ID, static_cast<uint16_t>(CLAP_EVENT_MIDI), 0 };
		e.port_index = static_cast<uint16_t>(port < 0 ? notePort_ : port);
		e.data[0] = static_cast<uint8_t>(status | (channel & 0x0f));
		e.data[1] = static_cast<uint8_t>(key & 0x7f);
		e.data[2] = velocity;
		noteEvents_[noteCount_++].midi = e;
	};
	if (!end) {
		if (n.channel < 0 || n.channel > 15 || n.key < 0 || n.key > 127) {
			++notesDropped_;
			return false;
		}
		bool known = false;
		for (size_t i = 0; i < heldCount_ && !known; ++i) {
			known = held_[i].id == n.noteId && held_[i].port == port && held_[i].channel == n.channel && held_[i].key == n.key;
		}
		if (!known) {
			if (heldCount_ >= kHeldCapacity) {
				++notesDropped_;
				return false;
			}
			held_[heldCount_++] = HeldNote { n.noteId, port, n.channel, n.key };
		}
		put(0x90, n.channel, n.key, static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(n.velocity * 127.0)), 1, 127)));
	}
	else {
		// ONE END PER (channel, key) AMONG WHAT IT MATCHES, and only while the list has room (the ends' reserve is what a start leaves).
		bool any = false;
		for (size_t i = 0; i < heldCount_;) {
			const HeldNote& h = held_[i];
			if ((n.noteId < 0 || h.id == n.noteId) && (port < 0 || h.port == port) && (n.channel < 0 || h.channel == n.channel) && (n.key < 0 || h.key == n.key)) {
				const HeldNote gone = h;
				held_[i] = held_[--heldCount_];
				bool twin = false; // another note on the same channel and key is still held (its id differs): one MIDI note off would end it too, so wait for it
				for (size_t j = 0; j < heldCount_ && !twin; ++j) {
					twin = held_[j].port == gone.port && held_[j].channel == gone.channel && held_[j].key == gone.key;
				}
				if (!twin && noteCount_ < kNoteCapacity) {
					put(0x80, gone.channel, gone.key, 0);
					any = true;
				}
			}
			else {
				++i;
			}
		}
		if (!any && n.channel >= 0 && n.channel <= 15 && n.key >= 0 && n.key <= 127 && noteCount_ < kNoteCapacity) {
			put(0x80, n.channel, n.key, 0); // an end for a note the host never started: sent as asked, as CLAP's would be
		}
	}
	noteLastOffset_ = time;
	heldShown_.store(static_cast<uint32_t>(heldCount_), std::memory_order_relaxed);
	return true;
}

void ClapGuest::putMidi(uint32_t time, int16_t port, uint8_t status, uint8_t data1, uint8_t data2) noexcept {
	clap_event_midi e {};
	e.header = { sizeof(e), time, CLAP_CORE_EVENT_SPACE_ID, static_cast<uint16_t>(CLAP_EVENT_MIDI), 0 };
	e.port_index = static_cast<uint16_t>(port < 0 ? notePort_ : port);
	e.data[0] = status;
	e.data[1] = static_cast<uint8_t>(data1 & 0x7f);
	e.data[2] = static_cast<uint8_t>(data2 & 0x7f);
	noteEvents_[noteCount_++].midi = e;
	noteLastOffset_ = time;
}

void ClapGuest::putExpression(uint32_t time, int16_t port, int16_t channel, int16_t key, clap_note_expression id, double value) noexcept {
	clap_event_note_expression e {};
	e.header = { sizeof(e), time, CLAP_CORE_EVENT_SPACE_ID, static_cast<uint16_t>(CLAP_EVENT_NOTE_EXPRESSION), 0 };
	e.expression_id = id;
	e.note_id = -1;
	e.port_index = port;
	e.channel = channel;
	e.key = key;
	e.value = value;
	noteEvents_[noteCount_++].expression = e;
	noteLastOffset_ = time;
}

// **A CONTROLLER, IN THE FORM THE NOTE PORT READS.** A port that reads MIDI (even one fed CLAP's notes) gets the bytes as they came. A CLAP-only port gets what CLAP declares a form
// for: channel pressure as PRESSURE on every key of the channel (key -1), poly pressure as PRESSURE on its key, both 0..1 from 0..127; pitch bend as TUNING on every key of the
// channel, in semitones at MIDI's default range of +-2 (the 14-bit value less 8192, over 8192, times 2). A CC or a program change has none (CLAP has no MIDI-to-parameter mapping
// this host reads): dropped, counted in `controllersDropped_`. A controller that lets go of a hold has the ends' room; one that sets one has a start's.
bool ClapGuest::queueController(const HostNote& n, uint32_t time, int16_t port) noexcept {
	const uint8_t type = n.midiStatus & 0xf0;
	const int16_t channel = static_cast<int16_t>(n.midiStatus & 0x0f);
	const uint16_t bit = static_cast<uint16_t>(1u << channel);
	const uint8_t d1 = n.midiData1 & 0x7f;
	const uint8_t d2 = n.midiData2 & 0x7f;
	if (type < 0xa0 || type > 0xe0) {
		++controllersDropped_;
		return false; // a note or a system message is not a controller
	}
	const bool lets = (type == 0xb0 && ((d1 == 64 && (sustainHeld_ & bit) != 0) || (d1 == 66 && (sostenutoHeld_ & bit) != 0)) && d2 < 64)
	                  || (type == 0xe0 && d1 == 0 && d2 == 64) || (type == 0xd0 && d1 == 0);
	if (noteCount_ >= (lets ? kNoteCapacity : kNoteCapacity - kNoteReserve)) {
		++notesDropped_;
		return false;
	}
	if (!noteMidiToo_) {
		switch (type) {
		case 0xd0: putExpression(time, port, channel, -1, CLAP_NOTE_EXPRESSION_PRESSURE, d1 / 127.0); break;
		case 0xa0: putExpression(time, port, channel, static_cast<int16_t>(d1), CLAP_NOTE_EXPRESSION_PRESSURE, d2 / 127.0); break;
		case 0xe0: putExpression(time, port, channel, -1, CLAP_NOTE_EXPRESSION_TUNING, 2.0 * (static_cast<double>((d2 << 7) | d1) - 8192.0) / 8192.0); break;
		default: ++controllersDropped_; return false;
		}
	}
	else {
		putMidi(time, port, n.midiStatus, d1, type == 0xc0 || type == 0xd0 ? 0 : d2);
	}
	// THE RECORD OF WHAT IS HELD follows what was delivered.
	const auto mark = [&](uint16_t& held, bool on) { held = static_cast<uint16_t>(on ? (held | bit) : (held & ~bit)); };
	if (type == 0xb0 && d1 == 64) {
		mark(sustainHeld_, d2 >= 64);
	}
	else if (type == 0xb0 && d1 == 66) {
		mark(sostenutoHeld_, d2 >= 64);
	}
	else if (type == 0xe0) {
		mark(bendHeld_, !(d1 == 0 && d2 == 64));
	}
	else if (type == 0xd0) {
		mark(pressureHeld_, d1 != 0);
	}
	return true;
}

// **A NOTE EXPRESSION TO A PORT THAT READS ONLY MIDI**: a PRESSURE on a key is poly pressure on its channel (0..1 to 0..127, rounded); a PRESSURE on every key of a channel is
// channel pressure. Nothing else has a MIDI form on one channel (a per-note tuning would bend every note on it): refused, counted in `controllersDropped_`.
bool ClapGuest::queueMidiExpression(const HostNote& n, uint32_t time, int16_t port) noexcept {
	if (n.expressionId != CLAP_NOTE_EXPRESSION_PRESSURE || n.channel < 0 || n.channel > 15 || n.key > 127) {
		++controllersDropped_;
		return false;
	}
	const auto amount = static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(n.value * 127.0)), 0, 127));
	if (n.key < 0) {
		putMidi(time, port, static_cast<uint8_t>(0xd0 | n.channel), amount, 0);
		const uint16_t bit = static_cast<uint16_t>(1u << n.channel);
		pressureHeld_ = static_cast<uint16_t>(amount != 0 ? (pressureHeld_ | bit) : (pressureHeld_ & ~bit));
	}
	else {
		putMidi(time, port, static_cast<uint8_t>(0xa0 | n.channel), static_cast<uint8_t>(n.key), amount);
	}
	return true;
}

// **LET GO OF WHAT THE PLUGIN WAS LEFT HOLDING** on `channel` (-1: every channel): sustain and sostenuto up, the bend centred, the pressure 0, each once, in the port's form, and the
// record cleared. Ends' room: what does not fit stays recorded for the next release.
void ClapGuest::queueNeutrals(int16_t channel, uint32_t time) noexcept {
	for (int16_t c = 0; c < 16; ++c) {
		if (channel >= 0 && channel != c) {
			continue;
		}
		const auto bit = static_cast<uint16_t>(1u << c);
		const int16_t port = static_cast<int16_t>(notePort_);
		const auto let = [&](uint16_t& held, auto send) {
			if ((held & bit) != 0 && noteCount_ < kNoteCapacity) {
				send();
				held = static_cast<uint16_t>(held & ~bit);
			}
		};
		let(sustainHeld_, [&] { putMidi(time, port, static_cast<uint8_t>(0xb0 | c), 64, 0); });
		let(sostenutoHeld_, [&] { putMidi(time, port, static_cast<uint8_t>(0xb0 | c), 66, 0); });
		let(bendHeld_, [&] {
			if (noteMidiToo_) {
				putMidi(time, port, static_cast<uint8_t>(0xe0 | c), 0, 64);
			}
			else {
				putExpression(time, port, c, -1, CLAP_NOTE_EXPRESSION_TUNING, 0.0);
			}
		});
		let(pressureHeld_, [&] {
			if (noteMidiToo_) {
				putMidi(time, port, static_cast<uint8_t>(0xd0 | c), 0, 0);
			}
			else {
				putExpression(time, port, c, -1, CLAP_NOTE_EXPRESSION_PRESSURE, 0.0);
			}
		});
	}
}

void ClapGuest::forgetWaitingHolds() noexcept {
	sustainHeld_ = heldDelivered_[0];
	sostenutoHeld_ = heldDelivered_[1];
	bendHeld_ = heldDelivered_[2];
	pressureHeld_ = heldDelivered_[3];
}

void ClapGuest::releaseNotes() noexcept {
	// WHAT WAITED IS FORGOTTEN (a start that never reached the plugin must not start now), AND AN END GOES FOR EVERY NOTE THE PLUGIN WAS TOLD OF.
	// A NOTE WHOSE START IS AMONG WHAT WAITED WAS NEVER HEARD, so it gets no end either.
	const auto waiting = [&](const HeldNote& h) {
		for (size_t j = 0; j < noteCount_; ++j) {
			const clap_event_header& hd = noteEvents_[j].note.header;
			if (hd.type == CLAP_EVENT_MIDI) {
				const clap_event_midi& m = noteEvents_[j].midi;
				if ((m.data[0] & 0xf0) == 0x90 && m.data[1] == (h.key & 0x7f) && (m.data[0] & 0x0f) == (h.channel & 0x0f) && m.port_index == static_cast<uint16_t>(h.port)) {
					return true;
				}
				continue;
			}
			if (hd.type == CLAP_EVENT_NOTE_ON && noteEvents_[j].note.note_id == h.id && noteEvents_[j].note.key == h.key
			    && noteEvents_[j].note.channel == h.channel && noteEvents_[j].note.port_index == h.port) {
				return true;
			}
		}
		return false;
	};
	forgetWaitingHolds(); // only what the plugin received is let go
	bool skip[kHeldCapacity] = {};
	for (size_t i = 0; i < heldCount_ && i < kHeldCapacity; ++i) {
		skip[i] = waiting(held_[i]);
	}
	noteCount_ = 0;
	noteLastOffset_ = 0;
	if (!active_ || !takesNotes_) {
		heldCount_ = 0;
		heldShown_.store(0, std::memory_order_relaxed);
		return; // what the channels hold stays recorded: the next activation lets go of it
	}
	for (size_t i = 0; i < heldCount_ && noteCount_ < kNoteCapacity; ++i) {
		if (skip[i]) {
			continue;
		}
		if (noteMidi_) {
			clap_event_midi m {};
			m.header = { sizeof(m), 0, CLAP_CORE_EVENT_SPACE_ID, static_cast<uint16_t>(CLAP_EVENT_MIDI), 0 };
			m.port_index = static_cast<uint16_t>(held_[i].port < 0 ? notePort_ : held_[i].port);
			m.data[0] = static_cast<uint8_t>(0x80 | (held_[i].channel & 0x0f));
			m.data[1] = static_cast<uint8_t>(held_[i].key & 0x7f);
			m.data[2] = 0;
			noteEvents_[noteCount_++].midi = m;
			continue;
		}
		clap_event_note e {};
		e.header = { sizeof(e), 0, CLAP_CORE_EVENT_SPACE_ID, static_cast<uint16_t>(CLAP_EVENT_NOTE_OFF), 0 };
		e.note_id = held_[i].id;
		e.port_index = held_[i].port;
		e.channel = held_[i].channel;
		e.key = held_[i].key;
		e.velocity = 0.0;
		noteEvents_[noteCount_++].note = e;
	}
	heldCount_ = 0;
	heldShown_.store(0, std::memory_order_relaxed);
	queueNeutrals(-1, 0); // the pedals, the bends and the pressures the plugin was left holding go with the notes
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
	// THE FORMAT IS WHAT THE FILE IS (its extension), and the device never learns which answered.
#if defined(FEATHERS_HOST_VST3)
	if (path.size() >= 5) {
		std::string ext = path.substr(path.size() - 5);
		std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		if (ext == ".vst3") {
			return openVst3Plugin(path, pluginId, roads);
		}
	}
#endif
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

void ClapGuest::paramValues(const uint32_t* ids, size_t count, double* out, uint8_t* ok) {
	const auto* ext = plugin_ != nullptr ? static_cast<const clap_plugin_params*>(plugin_->get_extension(plugin_, CLAP_EXT_PARAMS)) : nullptr;
	const bool can = ext != nullptr && ext->get_value != nullptr;
	for (size_t i = 0; i < count; ++i) {
		ok[i] = can && ext->get_value(plugin_, ids[i], &out[i]) ? 1u : 0u;
	}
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

bool ClapGuest::declaration(Declaration* out, std::string* why, std::vector<uint32_t>* at) {
	why->clear();
	const auto* table = plugin_ != nullptr ? static_cast<const optin_plugin_declaration*>(plugin_->get_extension(plugin_, OPTIN_EXT_DECLARATION)) : nullptr;
	return table != nullptr && readDeclaration(table, out, why, at);
}

namespace {
template <typename E>
E controlEvent(uint16_t space, uint16_t type, uint32_t control) {
	E e {};
	e.header.size = sizeof(E);
	e.header.time = 0;
	e.header.space_id = space;
	e.header.type = type;
	e.header.flags = 0;
	e.control = control;
	return e;
}
} // namespace

bool ClapGuest::queueControlValue(uint32_t control, double value) {
	const uint16_t space = controlSpace_.load(std::memory_order_acquire);
	if (space == 0 || controlCount_ >= controlEvents_.size()) {
		return false;
	}
	auto e = controlEvent<optin_event_control_value>(space, OPTIN_EVENT_CONTROL_VALUE, control);
	e.value = value;
	controlEvents_[controlCount_++].value = e;
	return true;
}

bool ClapGuest::queueControlMod(uint32_t control, double left, double right) {
	const uint16_t space = controlSpace_.load(std::memory_order_acquire);
	if (space == 0 || controlCount_ >= controlEvents_.size()) {
		return false;
	}
	auto e = controlEvent<optin_event_control_mod>(space, OPTIN_EVENT_CONTROL_MOD, control);
	e.left = left;
	e.right = right;
	controlEvents_[controlCount_++].mod = e;
	return true;
}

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
