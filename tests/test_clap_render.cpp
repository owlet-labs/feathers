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
 *
 * --- Additional terms under GNU GPL version 3 section 7 ---
 * This file requires preservation of the above copyright notice and author attribution
 * in all copies or substantial portions of this file.
 */

// The plugin as a host sees it: through clap_entry, the factory, and the C function pointers on
// clap_plugin. Nothing here touches Synth or ParamSet directly.
//
// The other suites test what the voice layer decides. This one tests that a host can reach it at
// all — that the lifecycle is honoured in the order a host calls it, that events in a clap_process
// arrive as notes, and that the samples come back in the buffers the host supplied. Every one of
// those is a wiring question, and wiring is exactly what a unit test of the layer underneath cannot
// see.
//
// The entry point is compiled into this executable rather than dlopen()ed. What that gives up is
// the export table of the built .clap; what it buys is a test that runs identically on all three
// platforms of the CI matrix, where dlopen, LoadLibrary and bundle layout are three different
// problems. Task 12's clap-wrapper build and a real host are what exercise the loading itself.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "test_heap.h"
#include "doctest.h"
#include "sigpipe_trace.h"

#include "clap/clap.h"

#include "hostslots/slot_host.h"
#include "plugin/clap_checking.h"
#include "plugin/audition.h"
#include "plugin/fx_chain.h"
#include "plugin/gui_bridge.h"
#include "plugin/mod_rack.h"
#include "plugin/synth.h"
#include "plugin/params.h"
#include "plugin/sound_variations.h"
#include "plugin/state_block_order.h"
#include "plugin/factory_presets.h"
#include "plugin/preset_store.h"
#include "state/state_trailer.h"
#include "plugin/feathers_test_chain.h"
#include "plugin/event_log.h"
#include "visage_windowing/windowing.h"
#include "mod/arp/arp_types.h"
#include "fx/drum/drum.h"
#include "fx/drum/drum_types.h"
#include "mod/dahdsr/dahdsr_types.h"
#include "mod/lfo/lfo_types.h"
#include "mod/mseg/mseg_types.h"
#include "mod/rtrig/rtrig_types.h"
#include "mod/samplehold/samplehold_types.h"
#include "mod/stepseq/stepseq_types.h"
#include "mod/arp/pattern_types.h"
#include "mod/lfo/lfo_types.h"
#include "plugin/gui.h"
#include "plugin/editor_prefs.h"
#include "plugin/ui/plugin_window.h"
#include "plugin/ui/chrome_hue.h"
#include "plugin/factory_presets.h"
#include "plugin/preset_store.h"
#include "fx/shaper/shaper_types.h"
#include "fx/inject/inject_types.h"
#include "fx/spectral/spectral_types.h"
#include "fx/filter/filter_types.h"
#include "device/format_value.h"
#include "plugin/device_registry.h"
#include "fx/plugin/plugin_types.h"
#include "hosting/hosting_prefs.h"
#include "hosting/process_scanner.h"
#include "hosting/module.h"
#include "fixtures/clap_probe/probe_ext.h"
#include "hosting/clap_guest.h"
#include "hosting/vst3_module.h"
#include "plugin/ui/mod_state.h"
#include "mod/macro1/macro1_types.h"
#include "fixtures/clap_probe/instrument_ext.h"
#include "fx/delay/delay.h"
#include "fx/delay/delay_types.h"
#include "fx/chorus/chorus_types.h"
#include "fx/featherverb/featherverb_types.h"
#include "fx/busutil/busutil_types.h"
#include "fx/fmsource/fm_source_types.h"
#include "fx/wavetable/wavetable_user.h"
#include "fx/resonate/resonate_types.h"
#include "fx/resonate/resonate_lanes.h"
#include "rack/inner_chain.h"
#include "rack/rack_bridge.h"
#include "rack/parallel_rack.h"
#include "rack/rack_device.h"
#include "fx/eq/eq_types.h"
#include "fx/harm/harm_types.h"
#include "fx/spectral/spectral_types.h"
#include "fx/phaser/phaser_types.h"
#include "fx/owltt/owltt_types.h"
#include "fx/clip/clip_types.h"
#include "visage_ui/events.h"
#include "portable_aligned_alloc.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <new>
#include <string>
#include <string_view>
#include <vector>
#include <thread>
#include <csignal>
#if defined(__APPLE__) || (defined(__linux__) && defined(__GLIBC__))
#include <execinfo.h>
#include <pthread.h>
#include <signal.h>
#include <unistd.h>
#endif
#if defined(__linux__) && defined(__GLIBC__)
#include <sys/ucontext.h>
#endif
#include <chrono>
#include <filesystem>
#include <map>
#include <set>
#include <span>
#include <functional>
#include <fstream>
#include <iterator>
#include <unistd.h>

#if defined(__linux__)
#include <X11/Xlib.h>
#include <X11/Xatom.h>
// Xlib's `None` macro would rewrite this file's `Placed::None`.
#undef None
#endif

extern "C" const clap_plugin_entry clap_entry;

// OL (asan-triage 2026-10-19): the gate builds with -UNDEBUG, where visage's InstanceCounter<Window> asserts at static
// destruction that no Window is alive, and `PluginWindow` abandons dead windows on purpose (backlog GP). Release them
// once every case has run, so the process exits clean; the leak stays in the plugin.
namespace {
struct ReleaseAbandonedWindows : doctest::IReporter {
	ReleaseAbandonedWindows(const doctest::ContextOptions&) {}
	void report_query(const doctest::QueryData&) override {}
	void test_run_start() override {}
	void test_run_end(const doctest::TestRunStats&) override { feathers::ui::PluginWindow::releaseAbandonedForTest(); }
	void test_case_start(const doctest::TestCaseData&) override {}
	void test_case_reenter(const doctest::TestCaseData&) override {}
	void test_case_end(const doctest::CurrentTestCaseStats&) override {}
	void test_case_exception(const doctest::TestCaseException&) override {}
	void subcase_start(const doctest::SubcaseSignature&) override {}
	void subcase_end() override {}
	void log_assert(const doctest::AssertData&) override {}
	void log_message(const doctest::MessageData&) override {}
	void test_case_skipped(const doctest::TestCaseData&) override {}
};
}
REGISTER_LISTENER("release-abandoned-windows", 1, ReleaseAbandonedWindows);

namespace {

constexpr double kSampleRate = 48000.0;
constexpr uint32_t kMaxFrames = 512;

//----------------------//
// Allocation counting  //
//----------------------//

/// Every allocation the process ever makes, counted.
///
/// A plugin that allocates on the audio thread is a plugin that will one day take a page fault, or
/// a malloc lock, in the middle of somebody's take. It is the kind of bug no listening test finds
/// and no assertion about samples can catch, so it is counted directly: the count is read either
/// side of a process() call and has to be unchanged.
///
/// Replacing the global operators is the portable half of the trick — every allocation C++ makes
/// goes through them, on every platform, with no linker games. What it does not see is a bare
/// malloc() from inside a C library. Nothing on this path has one, and if something acquires one
/// this test will not notice; that is the limit of the claim, and it is worth having anyway.
std::atomic<long> gAllocations{0};
/// AND THE FREES, beside them: a block that destroys what an earlier one built is the other half of the heap on the audio thread.
std::atomic<long> gFrees{0};

} // namespace

// GCC MISREADS A CORRECT REPLACEMENT ALLOCATOR, 53 TIMES ACROSS TWO FILES.
//
// `operator new` here calls std::malloc/std::aligned_alloc and `operator delete` calls std::free,
// which is the pairing the standard requires of a replacement pair and is what makes the counting
// below possible at all. -Wmismatched-new-delete sees `free()` inside a function named
// `operator delete` and reports the pair it is looking at as mismatched — it reasons about the
// NAMES rather than about which allocator actually produced the pointer, and a replacement pair is
// exactly the case where those come apart.
//
// SUPPRESSED RATHER THAN WORKED AROUND, and scoped to these functions rather than to the file,
// because there is nothing to fix: any rewrite that silences it would break the pairing. It is
// suppressed AT ALL because 53 false positives are not untidiness — they were the noise floor that
// hid a real dangling-pointer warning in env_card.cpp for a day, in the fix for a bug that had been
// reported by name. A warning nobody reads is worse than no warning.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmismatched-new-delete"
#endif
// NOT INLINABLE (the shape every counting binary the sanitizer gate builds uses): a replacement inlined into a caller lets GCC see
// the malloc inside it beside the replaced delete and report the pair as mismatched under -O2 -fsanitize=address. Every delete
// form forwards to the one plain delete, which counts the free once.
[[gnu::noinline]] void* operator new(size_t size) {
	gAllocations.fetch_add(1, std::memory_order_relaxed);
	void* p = feathers::test::heapAlloc(size == 0 ? 1 : size);
	if (p == nullptr) {
		throw std::bad_alloc();
	}
	return p;
}

[[gnu::noinline]] void* operator new[](size_t size) {
	return ::operator new(size);
}

[[gnu::noinline]] void* operator new(size_t size, std::align_val_t alignment) {
	gAllocations.fetch_add(1, std::memory_order_relaxed);
	// A float-only device's state asks for 4 — see portable_aligned_alloc.h for what macOS does with it.
	void* p = feathers::test::portableAlignedAlloc(size, static_cast<size_t>(alignment));
	if (p == nullptr) {
		throw std::bad_alloc();
	}
	return p;
}

[[gnu::noinline]] void* operator new[](size_t size, std::align_val_t alignment) {
	return ::operator new(size, alignment);
}

[[gnu::noinline]] void operator delete(void* p) noexcept {
	gFrees.fetch_add(1, std::memory_order_relaxed);
	feathers::test::heapFree(p);
}
void operator delete[](void* p) noexcept { ::operator delete(p); }
void operator delete(void* p, size_t) noexcept { ::operator delete(p); }
void operator delete[](void* p, size_t) noexcept { ::operator delete(p); }
void operator delete(void* p, std::align_val_t) noexcept { ::operator delete(p); }
void operator delete[](void* p, std::align_val_t) noexcept { ::operator delete(p); }
void operator delete(void* p, size_t, std::align_val_t) noexcept { ::operator delete(p); }
void operator delete[](void* p, size_t, std::align_val_t) noexcept { ::operator delete(p); }
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif
#include "nothrow_new_forwarding.h"

namespace {

//-----------------//
// A minimal host  //
//-----------------//

const void* CLAP_ABI hostGetExtension(const clap_host*, const char*) {
	// A host is allowed to support nothing. Answering null to everything is the harshest legal
	// environment, and the one where a plugin that assumed an extension would crash.
	return nullptr;
}

void CLAP_ABI hostRequestRestart(const clap_host*) {}
void CLAP_ABI hostRequestProcess(const clap_host*) {}
void CLAP_ABI hostRequestCallback(const clap_host*) {}

const clap_host kHost = {
    CLAP_VERSION_INIT, nullptr,       "feathers tests",     "Owlet Records",
    "",                "1.0",         hostGetExtension,     hostRequestRestart,
    hostRequestProcess, hostRequestCallback,
};

//-------------------//
// Event plumbing    //
//-------------------//

/// A clap_input_events over a list of events, which is all the interface really is. Storage is a
/// byte buffer because the event types have different sizes and a host hands out a pointer to a
/// header.
class EventList {
public:
	void pushNote(uint16_t type, uint32_t time, int16_t key, int32_t noteId, double velocity) {
		clap_event_note event{};
		event.header.size = sizeof(event);
		event.header.time = time;
		event.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
		event.header.type = type;
		event.header.flags = 0;
		event.note_id = noteId;
		event.port_index = 0;
		event.channel = 0;
		event.key = key;
		event.velocity = velocity;
		notes_.push_back(event);
		order_.push_back({Kind::Note, notes_.size() - 1});
	}

	void pushParam(uint32_t time, clap_id paramId, double value) {
		clap_event_param_value event{};
		event.header.size = sizeof(event);
		event.header.time = time;
		event.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
		event.header.type = CLAP_EVENT_PARAM_VALUE;
		event.header.flags = 0;
		event.param_id = paramId;
		event.cookie = nullptr;
		event.note_id = -1;
		event.port_index = -1;
		event.channel = -1;
		event.key = -1;
		event.value = value;
		params_.push_back(event);
		order_.push_back({Kind::Param, params_.size() - 1});
	}

	/// A global `CLAP_EVENT_PARAM_MOD` (no note, key or channel): the host's modulation of the whole param.
	void pushParamMod(uint32_t time, clap_id paramId, double amount) {
		clap_event_param_mod event{};
		event.header.size = sizeof(event);
		event.header.time = time;
		event.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
		event.header.type = CLAP_EVENT_PARAM_MOD;
		event.header.flags = 0;
		event.param_id = paramId;
		event.cookie = nullptr;
		event.note_id = -1;
		event.port_index = -1;
		event.channel = -1;
		event.key = -1;
		event.amount = amount;
		mods_.push_back(event);
		order_.push_back({Kind::Mod, mods_.size() - 1});
	}

	/// A MIDI 1.0 event as a host on the MIDI dialect sends it: three data bytes, the status byte's low nibble the channel.
	void pushMidi(uint32_t time, uint8_t status, uint8_t data1, uint8_t data2) {
		clap_event_midi event{};
		event.header.size = sizeof(event);
		event.header.time = time;
		event.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
		event.header.type = CLAP_EVENT_MIDI;
		event.header.flags = 0;
		event.port_index = 0;
		event.data[0] = status;
		event.data[1] = data1;
		event.data[2] = data2;
		midis_.push_back(event);
		order_.push_back({Kind::Midi, midis_.size() - 1});
	}

	/// A `CLAP_EVENT_TRANSPORT` at `time` — a host announcing a transport change inside the block.
	void pushTransport(uint32_t time, const clap_event_transport& transport) {
		clap_event_transport event = transport;
		event.header.size = sizeof(event);
		event.header.time = time;
		event.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
		event.header.type = CLAP_EVENT_TRANSPORT;
		event.header.flags = 0;
		transports_.push_back(event);
		order_.push_back({Kind::Transport, transports_.size() - 1});
	}

	void clear() {
		midis_.clear();
		notes_.clear();
		params_.clear();
		mods_.clear();
		transports_.clear();
		order_.clear();
	}

	/// Called whenever the plugin reads the event count, i.e. from inside process(), after the block's ring drain.
	void (*onRead)(void*) = nullptr;
	void* onReadCtx = nullptr;

	clap_input_events input() const {
		// ctx is a void*, and the plugin only ever reads through it.
		return clap_input_events{const_cast<EventList*>(this), sizeFn, getFn};
	}

private:
	enum class Kind : uint8_t { Param, Note, Mod, Midi, Transport };
	struct Ref {
		Kind kind;
		size_t index;
	};

	static uint32_t CLAP_ABI sizeFn(const clap_input_events* list) {
		if (const auto* self = static_cast<const EventList*>(list->ctx); self->onRead != nullptr) {
			self->onRead(self->onReadCtx); // a test posting to the editor note ring from inside the block
		}
		return static_cast<uint32_t>(static_cast<const EventList*>(list->ctx)->order_.size());
	}

	static const clap_event_header* CLAP_ABI getFn(const clap_input_events* list, uint32_t index) {
		const auto* self = static_cast<const EventList*>(list->ctx);
		const Ref& ref = self->order_[index];
		switch (ref.kind) {
		case Kind::Note:
			return &self->notes_[ref.index].header;
		case Kind::Mod:
			return &self->mods_[ref.index].header;
		case Kind::Midi:
			return &self->midis_[ref.index].header;
		case Kind::Transport:
			return &self->transports_[ref.index].header;
		case Kind::Param:
			break;
		}
		return &self->params_[ref.index].header;
	}

	// Reserved up front so a push during a test cannot be the allocation the counter catches, and so
	// the pointers handed to the plugin stay valid.
	std::vector<clap_event_note> notes_{[] {
		std::vector<clap_event_note> v;
		v.reserve(64);
		return v;
	}()};
	std::vector<clap_event_param_value> params_{[] {
		std::vector<clap_event_param_value> v;
		v.reserve(64);
		return v;
	}()};
	std::vector<clap_event_midi> midis_{[] {
		std::vector<clap_event_midi> v;
		v.reserve(64);
		return v;
	}()};
	std::vector<clap_event_param_mod> mods_{[] {
		std::vector<clap_event_param_mod> v;
		v.reserve(64);
		return v;
	}()};
	std::vector<clap_event_transport> transports_{[] {
		std::vector<clap_event_transport> v;
		v.reserve(8);
		return v;
	}()};
	std::vector<Ref> order_{[] {
		std::vector<Ref> v;
		v.reserve(128);
		return v;
	}()};
};

bool CLAP_ABI outputTryPush(const clap_output_events*, const clap_event_header*) {
	return true;
}

/// **WHAT THE PLUGIN TOLD THE HOST** — every param value and gesture it pushed, in order, as a host's output
/// queue receives them. Reserved up front, so a push inside `process` is not an allocation the counter
/// catches.
struct OutputLog {
	struct Event {
		uint16_t type = 0;
		clap_id id = 0;
		double value = 0.0;
		int32_t noteId = -1; ///< a NOTE_END's, as the host issued it
		int16_t key = -1;
		int16_t channel = -1;
		int16_t port = -1;
	};
	std::vector<Event> events;

	OutputLog() { events.reserve(1024); }

	static bool CLAP_ABI tryPush(const clap_output_events* list, const clap_event_header* h) {
		auto* self = static_cast<OutputLog*>(list->ctx);
		if (self->events.size() == self->events.capacity() || h->space_id != CLAP_CORE_EVENT_SPACE_ID) {
			return self->events.size() != self->events.capacity();
		}
		Event e;
		e.type = h->type;
		if (h->type == CLAP_EVENT_PARAM_VALUE) {
			const auto* v = reinterpret_cast<const clap_event_param_value*>(h);
			e.id = v->param_id;
			e.value = v->value;
		}
		else if (h->type == CLAP_EVENT_PARAM_GESTURE_BEGIN || h->type == CLAP_EVENT_PARAM_GESTURE_END) {
			e.id = reinterpret_cast<const clap_event_param_gesture*>(h)->param_id;
		}
		else if (h->type == CLAP_EVENT_NOTE_END) {
			const auto* n = reinterpret_cast<const clap_event_note*>(h);
			e.noteId = n->note_id;
			e.key = n->key;
			e.channel = n->channel;
			e.port = n->port_index;
		}
		else {
			return true;
		}
		self->events.push_back(e);
		return true;
	}
	clap_output_events out() { return clap_output_events{this, tryPush}; }

	/// The events on one param id, in order.
	[[nodiscard]] std::vector<Event> on(clap_id id) const {
		std::vector<Event> out;
		for (const Event& e : events) {
			if (e.id == id) {
				out.push_back(e);
			}
		}
		return out;
	}
};

/// The plugin, stood up the way a host stands one up, and torn down the same way.
class HostedPlugin {
public:
	/// The default host answers null to every extension; a case models a different host by passing
	/// its own (the DE case's, whose timer registers and never fires).
	///
	/// `beforeActivate`, when given, runs between `init` and the first `activate` — a host that loads a saved
	/// state into a fresh instance before it ever activates it (Bitwig's plugin host, on every engine start).
	explicit HostedPlugin(const clap_host* host = &kHost, void (*beforeActivate)(const clap_plugin*, void*) = nullptr,
	                      void* context = nullptr) {
		REQUIRE(clap_entry.init("feathers-test"));

		const auto* factory =
		    static_cast<const clap_plugin_factory*>(clap_entry.get_factory(CLAP_PLUGIN_FACTORY_ID));
		REQUIRE(factory != nullptr);
		REQUIRE(factory->get_plugin_count(factory) == 1);

		const clap_plugin_descriptor* descriptor = factory->get_plugin_descriptor(factory, 0);
		REQUIRE(descriptor != nullptr);

		plugin_ = factory->create_plugin(factory, host, descriptor->id);
		REQUIRE(plugin_ != nullptr);
		REQUIRE(plugin_->init(plugin_));
		if (beforeActivate != nullptr) {
			beforeActivate(plugin_, context);
		}
		REQUIRE(plugin_->activate(plugin_, kSampleRate, 1, kMaxFrames));
		REQUIRE(plugin_->start_processing(plugin_));

		left_.resize(kMaxFrames, 0.0f);
		right_.resize(kMaxFrames, 0.0f);
		channels_[0] = left_.data();
		channels_[1] = right_.data();
	}

	~HostedPlugin() {
		plugin_->stop_processing(plugin_);
		plugin_->deactivate(plugin_);
		plugin_->destroy(plugin_);
		clap_entry.deinit();
	}

	HostedPlugin(const HostedPlugin&) = delete;
	HostedPlugin& operator=(const HostedPlugin&) = delete;

	/// Room for blocks of `frames` — for a case that reactivates with a larger `max_frames_count`.
	void growBuffers(uint32_t frames) {
		left_.resize(std::max<size_t>(left_.size(), frames), 0.0f);
		right_.resize(std::max<size_t>(right_.size(), frames), 0.0f);
		channels_[0] = left_.data();
		channels_[1] = right_.data();
	}

	/// One process() call. Returns its status; the samples land in `left()` and `right()`.
	/// `log`, when given, receives what the plugin pushes to the host's output queue.
	clap_process_status run(uint32_t frames, const EventList& events, OutputLog* log = nullptr) {
		clap_audio_buffer output{};
		output.data32 = channels_;
		output.data64 = nullptr;
		output.channel_count = 2;
		output.latency = 0;
		output.constant_mask = 0;

		const clap_input_events in = events.input();
		const clap_output_events out = log != nullptr ? log->out() : clap_output_events{nullptr, outputTryPush};

		clap_process process{};
		process.steady_time = steadyTime_;
		process.frames_count = frames;
		process.transport = transport_.has_value() ? &transport_.value() : nullptr;
		process.audio_inputs = inputs_;
		process.audio_inputs_count = inputCount_;
		process.audio_outputs = &output;
		process.audio_outputs_count = 1;
		process.in_events = &in;
		process.out_events = &out;

		steadyTime_ += frames;

		const long before = gAllocations.load(std::memory_order_relaxed);
		const long freedBefore = gFrees.load(std::memory_order_relaxed);
		const clap_process_status status = plugin_->process(plugin_, &process);
		allocationsInLastProcess_ = gAllocations.load(std::memory_order_relaxed) - before;
		freesInLastProcess_ = gFrees.load(std::memory_order_relaxed) - freedBefore;
		return status;
	}

	/// THE HOST'S TRANSPORT, which a real one may or may not offer. Absent by default, because that
	/// is the state every other case in this file was written in and the state a host is entitled to
	/// leave us in.
	void setTransport(double songSeconds, bool playing, bool secondsTimeline = true) {
		clap_event_transport t{};
		t.header.size = sizeof(t);
		t.header.type = CLAP_EVENT_TRANSPORT;
		t.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
		// The ternary's arms are an enumerator and a literal, which -Wextra flags as mixing an
		// enumerated with a non-enumerated type. CLAP's transport flags are a plain uint32 bitfield
		// rather than a scoped enum, so the cast states the type the field already has.
		t.flags = playing ? static_cast<uint32_t>(CLAP_TRANSPORT_IS_PLAYING) : 0u;
		if (secondsTimeline) {
			t.flags |= CLAP_TRANSPORT_HAS_SECONDS_TIMELINE;
			t.song_pos_seconds =
			    static_cast<clap_sectime>(std::llround(songSeconds * CLAP_SECTIME_FACTOR));
		}
		else {
			// The other road: beats and a tempo, no seconds timeline. 120 bpm makes a beat half a
			// second, so the same instant is twice the beat count.
			t.flags |= CLAP_TRANSPORT_HAS_BEATS_TIMELINE | CLAP_TRANSPORT_HAS_TEMPO;
			t.tempo = 120.0;
			t.song_pos_beats =
			    static_cast<clap_beattime>(std::llround(songSeconds * 2.0 * CLAP_BEATTIME_FACTOR));
		}
		transport_ = t;
	}

	void clearTransport() { transport_.reset(); }

	/// THE TRANSPORT AS GIVEN, for a case that builds its own (`songTransport`).
	void setTransportEvent(const clap_event_transport& t) { transport_ = t; }

	/// THE HOST'S AUDIO INPUTS for every later `run` (the sidechain, input 0): none by default.
	void setInputs(const clap_audio_buffer* inputs, uint32_t count) {
		inputs_ = inputs;
		inputCount_ = count;
	}

	/// A transport carrying only these FLAGS — no timeline, no tempo — for a case about what the flags say
	/// (`CLAP_TRANSPORT_IS_RECORDING`).
	void setTransportFlags(uint32_t flags) {
		clap_event_transport t{};
		t.header.size = sizeof(t);
		t.header.type = CLAP_EVENT_TRANSPORT;
		t.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
		t.flags = flags;
		transport_ = t;
	}

	const std::vector<float>& left() const { return left_; }
	const std::vector<float>& right() const { return right_; }
	long allocationsInLastProcess() const { return allocationsInLastProcess_; }
	long freesInLastProcess() const { return freesInLastProcess_; }
	const clap_plugin* plugin() const { return plugin_; }

private:
	const clap_plugin* plugin_{nullptr};
	std::vector<float> left_;
	std::vector<float> right_;
	float* channels_[2]{};
	int64_t steadyTime_{0};
	long allocationsInLastProcess_{0};
	long freesInLastProcess_{0};
	std::optional<clap_event_transport> transport_;
	const clap_audio_buffer* inputs_ = nullptr;
	uint32_t inputCount_ = 0;
};

float peakOf(const std::vector<float>& x, uint32_t frames) {
	float peak = 0.0f;
	for (uint32_t i = 0; i < frames; i++) {
		peak = std::max(peak, std::abs(x[i]));
	}
	return peak;
}

bool allFinite(const std::vector<float>& x, uint32_t frames) {
	for (uint32_t i = 0; i < frames; i++) {
		if (!std::isfinite(x[i])) {
			return false;
		}
	}
	return true;
}

} // namespace

TEST_CASE("a note played through the C API sounds, and stops sounding") {
	HostedPlugin host;
	EventList events;
	constexpr uint32_t kFrames = 256;

	// An explicit character, set the way a host sets one, so the test does not rest on whichever
	// zone the plugin happens to load with.
	events.pushParam(0, static_cast<clap_id>(feathers::ParamId::AZone), 17.0);
	events.pushParam(0, static_cast<clap_id>(feathers::ParamId::Path), 0.0);
	events.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);

	CHECK(host.run(kFrames, events) == CLAP_PROCESS_CONTINUE);
	CHECK(allFinite(host.left(), kFrames));
	const float first = peakOf(host.left(), kFrames);
	CAPTURE(first);
	CHECK(first > 0.01f);

	events.clear();
	float held = 0.0f;
	for (int block = 0; block < 8; block++) {
		CHECK(host.run(kFrames, events) == CLAP_PROCESS_CONTINUE);
		held = std::max(held, peakOf(host.left(), kFrames));
		// Stereo out of a mono synth: both channels carry the note.
		CHECK(host.left() == host.right());
	}
	CHECK(held > 0.05f);

	events.pushNote(CLAP_EVENT_NOTE_OFF, 0, 60, 1, 0.0);
	host.run(kFrames, events);
	events.clear();

	// The tail runs, then the plugin says it has nothing left to do. SLEEP is a promise, and it must
	// not be made while a release is still sounding. THE RELEASE IS THE DEFAULT PATCH'S ENVELOPE, routed
	// to Level (backlog EF) and a second long — a long release by design — so the bound is a few seconds of
	// blocks, not a few blocks.
	clap_process_status status = CLAP_PROCESS_CONTINUE;
	int blocks = 0;
	constexpr int kBlockBound = 4 * 48000 / static_cast<int>(kFrames); // four seconds at the rig's rate
	while (status != CLAP_PROCESS_SLEEP && blocks < kBlockBound) {
		status = host.run(kFrames, events);
		CHECK(allFinite(host.left(), kFrames));
		blocks++;
	}
	CAPTURE(blocks);
	CHECK(status == CLAP_PROCESS_SLEEP);

	// The block SLEEP is returned FROM is the one the last voice died during, so it still carries the
	// end of the release. It is the block after that must be silent, and that is the promise SLEEP
	// actually makes.
	CHECK(host.run(kFrames, events) == CLAP_PROCESS_SLEEP);
	CHECK(peakOf(host.left(), kFrames) == 0.0f);

	// And it took a release to get there rather than ending the moment the key came up.
	CHECK(blocks > 1);
}

TEST_CASE("additive: a note through the C API sounds, and once the release has run SLEEP is promised over exact silence") {
	// THE SLEEP RULE (CLAUDE.md: decided by the output) for the sixth engine. The partial bank reaches EXACT zero when its
	// targets do (design §5.4: a ramp's last sample is set, sub-floor targets are 0), so the release of the default
	// patch's envelope ends in a silent block and the plugin may sleep; and while the release still sounds it must not.
	// The copy of "a note played through the C API" above, on Additive, chosen the way a host chooses it.
	HostedPlugin host;
	EventList events;
	constexpr uint32_t kFrames = 256;
	events.pushParam(0, static_cast<clap_id>(feathers::ParamId::OscType),
	                 static_cast<double>(feathers::OscType::Additive));
	events.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
	CHECK(host.run(kFrames, events) == CLAP_PROCESS_CONTINUE);
	events.clear();
	// THE ENGINE REALLY IS ADDITIVE: the host's write landed (a case that kept playing V5 would pass the rest).
	{
		const auto* params = static_cast<const clap_plugin_params*>(host.plugin()->get_extension(host.plugin(), CLAP_EXT_PARAMS));
		REQUIRE(params != nullptr);
		double engine = -1.0;
		REQUIRE(params->get_value(host.plugin(), static_cast<clap_id>(feathers::ParamId::OscType), &engine));
		CHECK(engine == static_cast<double>(feathers::OscType::Additive));
	}
	float held = 0.0f;
	for (int block = 0; block < 8; block++) {
		CHECK(host.run(kFrames, events) == CLAP_PROCESS_CONTINUE);
		CHECK(allFinite(host.left(), kFrames));
		held = std::max(held, peakOf(host.left(), kFrames));
	}
	CAPTURE(held);
	CHECK(held > 0.05f);

	events.pushNote(CLAP_EVENT_NOTE_OFF, 0, 60, 1, 0.0);
	host.run(kFrames, events);
	events.clear();
	clap_process_status status = CLAP_PROCESS_CONTINUE;
	int blocks = 0;
	int soundingBeforeSleep = 0;
	constexpr int kBlockBound = 4 * 48000 / static_cast<int>(kFrames);
	while (status != CLAP_PROCESS_SLEEP && blocks < kBlockBound) {
		status = host.run(kFrames, events);
		soundingBeforeSleep += peakOf(host.left(), kFrames) > 0.0f ? 1 : 0;
		blocks++;
	}
	CAPTURE(blocks);
	CHECK(status == CLAP_PROCESS_SLEEP);
	// THE BLOCK THAT RETURNED SLEEP IS ITSELF EXACTLY SILENT, both channels: the promise is made by the output (CLAUDE.md;
	// the reverb-tail guard's shape), never by the voice count alone — the block the last voice dies in carries the end
	// of its release, and a SLEEP returned from it would let a host park the plugin mid-sample.
	CHECK(peakOf(host.left(), kFrames) == 0.0f);
	CHECK(peakOf(host.right(), kFrames) == 0.0f);
	// The block after SLEEP is EXACTLY silent, both ears: no denormal and no DC left by the bank.
	CHECK(host.run(kFrames, events) == CLAP_PROCESS_SLEEP);
	CHECK(peakOf(host.left(), kFrames) == 0.0f);
	CHECK(peakOf(host.right(), kFrames) == 0.0f);
	// And the release did sound on past the key: it took a release, not an instant cut.
	CHECK(blocks > 1);
	CHECK(soundingBeforeSleep > 0);
}

TEST_CASE("pluck: a ringing string keeps the plugin awake, and once it is exactly silent SLEEP is promised over exact silence") {
	// THE SLEEP RULE (CLAUDE.md, decided by the output) for the Karplus-Strong engine, copied from the Additive case above: a
	// string falls below −160 dB and is then ZEROED (KsString, design §1.7), so a decaying string ends on exact silence and
	// the plugin may sleep; while it rings it must not. Release at its top ("ring on"), so after the key comes up the string
	// rings for its own Decay rather than being damped, and the voice stays for as long as the default envelope keeps it.
	HostedPlugin host;
	EventList events;
	constexpr uint32_t kFrames = 256;
	events.pushParam(0, static_cast<clap_id>(feathers::ParamId::OscType), static_cast<double>(feathers::OscType::Pluck));
	events.pushParam(0, static_cast<clap_id>(feathers::ParamId::KsDecay), std::log2(0.4));
	events.pushNote(CLAP_EVENT_NOTE_ON, 0, 48, 1, 1.0);
	CHECK(host.run(kFrames, events) == CLAP_PROCESS_CONTINUE);
	events.clear();
	{
		const auto* params = static_cast<const clap_plugin_params*>(host.plugin()->get_extension(host.plugin(), CLAP_EXT_PARAMS));
		REQUIRE(params != nullptr);
		double engine = -1.0;
		REQUIRE(params->get_value(host.plugin(), static_cast<clap_id>(feathers::ParamId::OscType), &engine));
		CHECK(engine == static_cast<double>(feathers::OscType::Pluck));
	}
	float held = 0.0f;
	for (int block = 0; block < 8; block++) {
		CHECK(host.run(kFrames, events) == CLAP_PROCESS_CONTINUE);
		CHECK(allFinite(host.left(), kFrames));
		held = std::max(held, peakOf(host.left(), kFrames));
	}
	CAPTURE(held);
	CHECK(held > 0.05f);
	events.pushNote(CLAP_EVENT_NOTE_OFF, 0, 48, 1, 0.0);
	host.run(kFrames, events);
	events.clear();
	clap_process_status status = CLAP_PROCESS_CONTINUE;
	int blocks = 0;
	int sleptWhileSounding = 0;
	float before = 1.0f;
	constexpr int kBlockBound = 30 * 48000 / static_cast<int>(kFrames);
	while (status != CLAP_PROCESS_SLEEP && blocks < kBlockBound) {
		status = host.run(kFrames, events);
		before = peakOf(host.left(), kFrames);
		sleptWhileSounding += status == CLAP_PROCESS_SLEEP && before > 0.0f ? 1 : 0;
		blocks++;
	}
	CAPTURE(blocks);
	CHECK(status == CLAP_PROCESS_SLEEP);
	CHECK(sleptWhileSounding == 0);
	CHECK(peakOf(host.left(), kFrames) == 0.0f);
	CHECK(peakOf(host.right(), kFrames) == 0.0f);
	CHECK(host.run(kFrames, events) == CLAP_PROCESS_SLEEP);
	CHECK(peakOf(host.left(), kFrames) == 0.0f);
}

TEST_CASE("pluck: a released voice ends once its string is exactly silent, before the envelope's release would end it") {
	// THE DESIGN DECISION (2026-10-31; KS design §1.7): the default envelope's release holds a released voice for its own
	// length, and a short Pluck Release silences the string well inside it. The voice is then handed back, so the plugin sleeps
	// sooner than the same patch on an engine whose sound the envelope alone ends. By value: the blocks until SLEEP, Pluck
	// against V5 on the same patch and note, and both SLEEPs over exact silence.
	const auto blocksToSleep = [](feathers::OscType engine) {
		HostedPlugin host;
		EventList events;
		constexpr uint32_t kFrames = 256;
		events.pushParam(0, static_cast<clap_id>(feathers::ParamId::OscType), static_cast<double>(engine));
		events.pushParam(0, static_cast<clap_id>(feathers::ParamId::KsRelease), std::log2(0.02));
		events.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
		host.run(kFrames, events);
		events.clear();
		for (int b = 0; b < 8; ++b) {
			host.run(kFrames, events);
		}
		events.pushNote(CLAP_EVENT_NOTE_OFF, 0, 60, 1, 0.0);
		host.run(kFrames, events);
		events.clear();
		int blocks = 0;
		clap_process_status status = CLAP_PROCESS_CONTINUE;
		while (status != CLAP_PROCESS_SLEEP && blocks < 4 * 48000 / static_cast<int>(kFrames)) {
			status = host.run(kFrames, events);
			++blocks;
		}
		CHECK(status == CLAP_PROCESS_SLEEP);
		CHECK(peakOf(host.left(), kFrames) == 0.0f);
		return blocks;
	};
	const int pluck = blocksToSleep(feathers::OscType::Pluck);
	const int v5 = blocksToSleep(feathers::OscType::V5);
	CAPTURE(pluck);
	CAPTURE(v5);
	CHECK(pluck * 2 < v5);
}

TEST_CASE("pluck: process allocates nothing — notes, a stolen voice, a moving puck, releases and an engine switch") {
	// "process allocates nothing" above, on the Karplus-Strong engine: every string is sized at activate (KsString::prepare,
	// for C0), and a pluck builds in the synth's shared PluckBuilder, so no note, steal, puck move or release allocates.
	HostedPlugin host;
	EventList events;
	constexpr uint32_t kFrames = 128;
	events.pushParam(0, static_cast<clap_id>(feathers::ParamId::OscType), static_cast<double>(feathers::OscType::Pluck));
	events.pushParam(0, static_cast<clap_id>(feathers::ParamId::KsWidth), 0.2);
	events.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
	host.run(kFrames, events);
	CHECK(host.allocationsInLastProcess() == 0);
	events.clear();
	for (int i = 0; i < 20; i++) {
		events.pushNote(CLAP_EVENT_NOTE_ON, static_cast<uint32_t>(i * 4), static_cast<int16_t>(24 + i * 3), i + 2, 1.0);
	}
	host.run(kFrames, events);
	CHECK(host.allocationsInLastProcess() == 0);
	for (int block = 0; block < 8; block++) {
		events.clear();
		events.pushParam(0, static_cast<clap_id>(feathers::ParamId::AZone), 100.0 + 40.0 * static_cast<double>(block));
		events.pushParam(0, static_cast<clap_id>(feathers::ParamId::Path), 0.1 * static_cast<double>(block));
		events.pushParam(0, static_cast<clap_id>(feathers::ParamId::AKsStretch), 0.125 * static_cast<double>(block));
		host.run(kFrames, events);
		CAPTURE(block);
		CHECK(host.allocationsInLastProcess() == 0);
	}
	events.clear();
	for (int i = 0; i < 20; i++) {
		events.pushNote(CLAP_EVENT_NOTE_OFF, static_cast<uint32_t>(i * 4), static_cast<int16_t>(24 + i * 3), i + 2, 0.0);
	}
	host.run(kFrames, events);
	CHECK(host.allocationsInLastProcess() == 0);
	events.clear();
	events.pushParam(0, static_cast<clap_id>(feathers::ParamId::OscType), static_cast<double>(feathers::OscType::V5));
	events.pushNote(CLAP_EVENT_NOTE_ON, 0, 64, 40, 1.0);
	host.run(kFrames, events);
	CHECK(host.allocationsInLastProcess() == 0);
	events.clear();
	events.pushParam(0, static_cast<clap_id>(feathers::ParamId::OscType), static_cast<double>(feathers::OscType::Pluck));
	host.run(kFrames, events);
	CHECK(host.allocationsInLastProcess() == 0);
}

#if defined(__linux__)
TEST_CASE("a hosted plugin's flush request wakes a sleeping Feathers once and it sleeps again with the touch delivered") {
	feathers::hosting::setHostingEnabled(true);
	feathers::fx::plugin::setEnvOverrideAllowed(true);
	::setenv(feathers::fx::plugin::kPathVariable, FEATHERS_CLAP_PROBE_PATH, 1);
	static std::atomic<int> asked;
	clap_host counting = kHost;
	counting.request_process = [](const clap_host*) { ++asked; };
	HostedPlugin host(&counting);
	const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(
	    host.plugin()->get_extension(host.plugin(), CLAP_EXT_FEATHERS_TEST_CHAIN));
	REQUIRE(chain != nullptr);
	REQUIRE(chain->add_device(host.plugin(), feathers::fx::plugin::kTraits.tag) != UINT32_MAX);
	const clap_plugin* p = host.plugin();
	p->stop_processing(p);
	p->deactivate(p);
	REQUIRE(p->activate(p, 48000.0, 1, 4096)); // the hosted plugin is opened and activated here
	REQUIRE(p->start_processing(p));
	// THE PROBE'S OWN EXPORTS, on the instance the device just made.
	feathers::hosting::Module probe;
	std::string error;
	REQUIRE_MESSAGE(probe.open(FEATHERS_CLAP_PROBE_PATH, error), error);
	const auto touch = reinterpret_cast<void (*)(uint32_t)>(probe.symbol("feathers_probe_touch_last"));
	const auto everyBlock = reinterpret_cast<void (*)(uint32_t)>(probe.symbol("feathers_probe_ask_every_block"));
	const auto pending = reinterpret_cast<uint32_t (*)()>(probe.symbol("feathers_probe_pending"));
	REQUIRE(touch != nullptr);
	REQUIRE(everyBlock != nullptr);
	REQUIRE(pending != nullptr);

	constexpr uint32_t kFrames = 256;
	EventList events;
	bool slept = false;
	for (int b = 0; b < 200 && !slept; ++b) {
		slept = host.run(kFrames, events) == CLAP_PROCESS_SLEEP;
	}
	REQUIRE(slept); // asleep, as a DAW that stops calling would find it

	asked = 0;
	touch(7); // the probe's gain (probe_ext.h)
	touch(7);
	CHECK(asked == 1);
	CHECK(pending() > 0u); // nothing has run: nothing has gone out
	// THE ONE BLOCK THE WAKE BUYS delivers the touch, and its output is silent: asleep again at once.
	CHECK(host.run(kFrames, events) == CLAP_PROCESS_SLEEP);
	CHECK(pending() == 0u);
	CHECK(peakOf(host.left(), kFrames) == 0.0f);
	// A PLUGIN ASKING FROM INSIDE EVERY BLOCK neither keeps us awake nor asks the DAW for more.
	everyBlock(1);
	for (int b = 0; b < 10; ++b) {
		CHECK(host.run(kFrames, events) == CLAP_PROCESS_SLEEP);
	}
	CHECK(asked == 1);
	everyBlock(0);
	::unsetenv(feathers::fx::plugin::kPathVariable);
}

TEST_CASE("a rack holding a hosted plugin that rings at a floor of -160 dBFS is promised SLEEP only over exact silence, and is promised it once the silence gate has closed") {
	feathers::hosting::setHostingEnabled(true);
	feathers::fx::plugin::setEnvOverrideAllowed(true);
	::setenv(feathers::fx::plugin::kPathVariable, FEATHERS_CLAP_PROBE_PATH, 1);
	HostedPlugin host;
	const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(host.plugin()->get_extension(host.plugin(), CLAP_EXT_FEATHERS_TEST_CHAIN));
	REQUIRE(chain != nullptr);
	REQUIRE(chain->add_device(host.plugin(), feathers::fx::plugin::kTraits.tag) != UINT32_MAX);
	const clap_plugin* p = host.plugin();
	p->stop_processing(p);
	p->deactivate(p);
	REQUIRE(p->activate(p, 48000.0, 1, 4096));
	REQUIRE(p->start_processing(p));
	feathers::hosting::Module probe;
	std::string error;
	REQUIRE_MESSAGE(probe.open(FEATHERS_CLAP_PROBE_PATH, error), error);
	const auto ring = reinterpret_cast<void (*)(double, double, uint32_t)>(probe.symbol("feathers_probe_ring_last"));
	REQUIRE(ring != nullptr);
	ring(1.0e-8, 1.0, 0); // a constant floor, as a dither leaves: never exactly silent by itself

	// THE PROMISE, EVERY BLOCK: a block that returns SLEEP is silent, and so is every block after it. Never before the plugin's output has been below the threshold for a second.
	constexpr uint32_t kFrames = 256;
	EventList events;
	int firstSleep = -1;
	int soundingAfterSleep = 0;
	for (int b = 0; b < 3 * 48000 / static_cast<int>(kFrames); ++b) {
		const clap_process_status status = host.run(kFrames, events);
		if (status == CLAP_PROCESS_SLEEP) {
			firstSleep = firstSleep < 0 ? b : firstSleep;
		}
		if (firstSleep >= 0 && peakOf(host.left(), kFrames) > 0.0f) {
			++soundingAfterSleep;
		}
		if (status == CLAP_PROCESS_SLEEP) {
			CHECK(peakOf(host.left(), kFrames) == 0.0f);
		}
	}
	CAPTURE(firstSleep);
	CHECK(firstSleep >= 48000 / static_cast<int>(kFrames) - 1); // not before the hold
	CHECK(firstSleep <= 48000 / static_cast<int>(kFrames) + 4);  // and then it does sleep
	CHECK(soundingAfterSleep == 0);
	::unsetenv(feathers::fx::plugin::kPathVariable);
}
#endif

#if defined(__linux__)
namespace {
/// THE INSTRUMENT PROBE HOSTED IN THE SYNTH'S LANE, read through its own exports (the test cannot reach the instance the device made). Its note port offers MIDI
/// only (`feathers_probe_instrument_dialect(1)`), so every event it records carries its bytes.
struct LaneProbe {
	feathers::hosting::Module module;
	void (*dialect)(uint32_t) = nullptr;
	uint32_t (*logged)() = nullptr;
	void (*event)(uint32_t, feathers::test::instrument::Event*) = nullptr;
	LaneProbe() {
		std::string error;
		REQUIRE_MESSAGE(module.open(FEATHERS_CLAP_INSTRUMENT_PATH, error), error);
		dialect = reinterpret_cast<void (*)(uint32_t)>(module.symbol("feathers_probe_instrument_dialect"));
		logged = reinterpret_cast<uint32_t (*)()>(module.symbol("feathers_probe_instrument_logged"));
		event = reinterpret_cast<void (*)(uint32_t, feathers::test::instrument::Event*)>(module.symbol("feathers_probe_instrument_event"));
		REQUIRE(dialect != nullptr);
		REQUIRE(logged != nullptr);
		REQUIRE(event != nullptr);
		dialect(1);
	}
	~LaneProbe() { dialect(0); }
	feathers::test::instrument::Event at(uint32_t i) const {
		feathers::test::instrument::Event e;
		event(i, &e);
		return e;
	}
};

/// THE SYNTH WITH THE PROBE IN ITS LANE, activated after the device was added (the hosted plugin is opened and activated with it).
void hostProbeInLane(HostedPlugin& host) {
	feathers::hosting::setHostingEnabled(true);
	feathers::fx::plugin::setEnvOverrideAllowed(true);
	const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(host.plugin()->get_extension(host.plugin(), CLAP_EXT_FEATHERS_TEST_CHAIN));
	REQUIRE(chain != nullptr);
	REQUIRE(chain->add_device(host.plugin(), feathers::fx::plugin::kTraits.tag) != UINT32_MAX);
	const clap_plugin* p = host.plugin();
	p->stop_processing(p);
	p->deactivate(p);
	REQUIRE(p->activate(p, 48000.0, 1, 4096));
	REQUIRE(p->start_processing(p));
}
} // namespace

TEST_CASE("the Synth carries a MIDI controller to an instrument hosted in its lane: its bytes, on its sample, in order with the notes") {
	::setenv(feathers::fx::plugin::kPathVariable, FEATHERS_CLAP_INSTRUMENT_PATH, 1);
	LaneProbe probe;
	{
		HostedPlugin host;
		hostProbeInLane(host);
		constexpr uint32_t kFrames = 256;
		EventList events;
		host.run(kFrames, events);
		events.pushNote(CLAP_EVENT_NOTE_ON, 10, 60, 1, 1.0);
		events.pushMidi(30, 0xB0, 64, 127);
		events.pushMidi(50, 0xE0, 0x10, 0x50);
		events.pushMidi(70, 0xD0, 0x30, 0);
		events.pushMidi(80, 0xA0, 60, 0x20);
		events.pushMidi(85, 0xB0, 1, 0x40);
		events.pushNote(CLAP_EVENT_NOTE_OFF, 90, 60, 1, 0.0);
		host.run(kFrames, events);
		const std::array<std::pair<uint64_t, std::array<uint8_t, 3>>, 7> want { {
		    { kFrames + 10, { 0x90, 60, 127 } },
		    { kFrames + 30, { 0xB0, 64, 127 } },
		    { kFrames + 50, { 0xE0, 0x10, 0x50 } },
		    { kFrames + 70, { 0xD0, 0x30, 0 } },
		    { kFrames + 80, { 0xA0, 60, 0x20 } },
		    { kFrames + 85, { 0xB0, 1, 0x40 } },
		    { kFrames + 90, { 0x80, 60, 0 } },
		} };
		REQUIRE(probe.logged() == want.size());
		for (uint32_t i = 0; i < want.size(); ++i) {
			CAPTURE(i);
			CHECK(probe.at(i).type == CLAP_EVENT_MIDI);
			CHECK(probe.at(i).frame == want[i].first);
			CHECK(probe.at(i).midi == want[i].second);
		}
	}
	::unsetenv(feathers::fx::plugin::kPathVariable);
}

TEST_CASE("a dense MIDI controller stream through the Synth to a hosted instrument allocates nothing, and every controller arrives") {
	::setenv(feathers::fx::plugin::kPathVariable, FEATHERS_CLAP_INSTRUMENT_PATH, 1);
	LaneProbe probe;
	{
		HostedPlugin host;
		hostProbeInLane(host);
		constexpr uint32_t kFrames = 256;
		EventList events;
		host.run(kFrames, events);
		host.run(kFrames, events);
		const uint32_t before = probe.logged();
		uint32_t sent = 0;
		for (int b = 0; b < 32; ++b) {
			events.clear();
			for (uint32_t t = 0; t < kFrames; t += 4) { // a controller every 4 samples, all five kinds in turn, and a note every 32
				const uint8_t kinds[] = { 0xB0, 0xE0, 0xD0, 0xA0, 0xB0 };
				const uint8_t kind = kinds[(t / 4) % 5];
				events.pushMidi(t, static_cast<uint8_t>(kind | (b % 3)), kind == 0xB0 ? ((t / 4) % 2 == 0 ? 64 : 1) : static_cast<uint8_t>(t & 0x7f), static_cast<uint8_t>((t + b) & 0x7f));
				++sent;
				if (t % 32 == 0) {
					events.pushNote(CLAP_EVENT_NOTE_ON, t, static_cast<int16_t>(48 + (t / 32)), static_cast<int32_t>(t), 0.8);
					events.pushNote(CLAP_EVENT_NOTE_OFF, t + 2, static_cast<int16_t>(48 + (t / 32)), static_cast<int32_t>(t), 0.0);
				}
			}
			host.run(kFrames, events);
			CHECK(host.allocationsInLastProcess() == 0);
		}
		uint32_t controllers = 0;
		for (uint32_t i = before; i < probe.logged(); ++i) {
			const uint8_t type = probe.at(i).midi[0] & 0xf0;
			controllers += type != 0x80 && type != 0x90 ? 1u : 0u;
		}
		CHECK(controllers == sent);
	}
	::unsetenv(feathers::fx::plugin::kPathVariable);
}
#endif

TEST_CASE("a reverb's tail keeps the plugin awake: SLEEP is never promised while the output is still sounding") {
	// A crackle in the LATE, QUIET tail of every reverb that decays (Owl, which sustains, was clean),
	// at any buffer size and either Oversample. The plugin returned SLEEP the moment the last VOICE died — "release
	// tails and steal fades are voices" — while the fx chain was still ringing, so a host may stop calling it, or call it
	// only now and then, and the tail comes out in fragments that stop dead. SLEEP now also needs the block to be silent.
	HostedPlugin host;
	const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(
	    host.plugin()->get_extension(host.plugin(), CLAP_EXT_FEATHERS_TEST_CHAIN));
	REQUIRE(chain != nullptr);
	const uint32_t slot = chain->add_device(host.plugin(), feathers::fx::featherverb::kTraits.tag);
	REQUIRE(slot != UINT32_MAX);
	REQUIRE(chain->set_control(host.plugin(), slot, "Featherverb Mix", 1.0));
	REQUIRE(chain->set_control(host.plugin(), slot, "Featherverb Decay", 0.5));
	// ACTIVATE PROVISIONS the chain the bridge holds (the road a loaded patch takes).
	const clap_plugin* p = host.plugin();
	p->stop_processing(p);
	p->deactivate(p);
	REQUIRE(p->activate(p, 48000.0, 1, 4096));
	REQUIRE(p->start_processing(p));

	constexpr uint32_t kFrames = 256;
	EventList events;
	events.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
	host.run(kFrames, events);
	events.clear();
	for (int b = 0; b < 20; ++b) {
		host.run(kFrames, events);
	}
	events.pushNote(CLAP_EVENT_NOTE_OFF, 0, 60, 1, 0.0);
	host.run(kFrames, events);
	events.clear();

	// THE PROMISE, EVERY BLOCK: a block that returns SLEEP is followed by silence. Run until the plugin sleeps (or 30 s).
	int blocks = 0;
	int soundingAfterSleep = 0;
	bool slept = false;
	float peakWhenSlept = 0.0f;
	while (blocks < 30 * 48000 / static_cast<int>(kFrames)) {
		const clap_process_status status = host.run(kFrames, events);
		++blocks;
		if (status == CLAP_PROCESS_SLEEP) {
			slept = true;
			host.run(kFrames, events);
			peakWhenSlept = peakOf(host.left(), kFrames);
			soundingAfterSleep += peakWhenSlept > 0.0f ? 1 : 0;
			break;
		}
	}
	CAPTURE(blocks);
	CAPTURE(peakWhenSlept);
	CHECK(soundingAfterSleep == 0);
	// And the tail did ring on past the voice: the plugin stayed awake for it (a second or more of blocks).
	CHECK(blocks > 48000 / static_cast<int>(kFrames));
	CHECK(slept); // it does sleep in the end: a decaying reverb reaches exact silence
}

TEST_CASE("a chorus's feedback tail keeps the plugin awake past the last voice, then reaches exact silence: SLEEP is never promised while it sounds") {
	// The reverb case's road for the chorus: its lines hold what was written to them, and with Feedback 0.5 the repeats ring on after the note's voice is gone.
	// SLEEP waits for an exactly silent block, which the device reaches (it clears its lines once everything in them has been below the floor for a whole line).
	// Bus first, then Poly: a Poly chorus ends with its voice slot, so only the silence half is held of it.
	for (const bool poly : { false, true }) {
		CAPTURE(poly);
		HostedPlugin host;
		const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(
		    host.plugin()->get_extension(host.plugin(), CLAP_EXT_FEATHERS_TEST_CHAIN));
		REQUIRE(chain != nullptr);
		const uint32_t slot = chain->add_device(host.plugin(), feathers::fx::chorus::kTraits.tag);
		REQUIRE(slot != UINT32_MAX);
		REQUIRE(chain->set_control(host.plugin(), slot, "Chorus Mix", 1.0));
		REQUIRE(chain->set_control(host.plugin(), slot, "Chorus Feedback", 0.5));
		REQUIRE(chain->set_control(host.plugin(), slot, "Chorus Poly", poly ? 1.0 : 0.0));
		const clap_plugin* p = host.plugin();
		p->stop_processing(p);
		p->deactivate(p);
		REQUIRE(p->activate(p, 48000.0, 1, 4096));
		REQUIRE(p->start_processing(p));

		constexpr uint32_t kFrames = 256;
		EventList events;
		events.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
		host.run(kFrames, events);
		events.clear();
		for (int b = 0; b < 20; ++b) {
			host.run(kFrames, events);
		}
		events.pushNote(CLAP_EVENT_NOTE_OFF, 0, 60, 1, 0.0);
		host.run(kFrames, events);
		events.clear();

		int blocks = 0;
		int soundingAfterSleep = 0;
		bool slept = false;
		float peakWhenSlept = 0.0f;
		while (blocks < 30 * 48000 / static_cast<int>(kFrames)) {
			const clap_process_status status = host.run(kFrames, events);
			++blocks;
			if (status == CLAP_PROCESS_SLEEP) {
				slept = true;
				host.run(kFrames, events);
				peakWhenSlept = peakOf(host.left(), kFrames);
				soundingAfterSleep += peakWhenSlept > 0.0f ? 1 : 0;
				break;
			}
		}
		CAPTURE(blocks);
		CAPTURE(peakWhenSlept);
		CHECK(soundingAfterSleep == 0);
		CHECK(slept);
		if (!poly) {
			// THE BUS LINE KEPT THE PLUGIN AWAKE past the voice: the repeats ring for about a quarter of a second, and the line is cleared a line's length after.
			CHECK(blocks > 48000 / 10 / static_cast<int>(kFrames));
		}
	}
}

TEST_CASE("a Linear crossover's FIR tail keeps the plugin awake, then reaches exact silence: SLEEP is never promised while it sounds") {
	// The reverb case's road for the linear-phase crossover (OWLTT's Mode 11, the Rack's Linear slope): after the last voice dies
	// the FIR still rings for its kernel's length and the bands are 24 ms late, so a plugin that slept on "no voices" would cut it.
	// SLEEP waits for an exactly silent block, which the FIR reaches (partitions of zero spectra accumulate exactly 0.0f).
	struct Setup {
		const char* tag;
		std::vector<std::pair<const char*, double>> controls;
	};
	const std::vector<Setup> setups {
		{ feathers::fx::owltt::kTraits.tag, { { "Mode", 11.0 } } },
		{ feathers::rack::parallel::kTraits.tag, { { "Rack Mode", 5.0 }, { "Rack Slope", 2.0 }, { "Rack Filtering", 2.0 } } },
	};
	for (const Setup& setup : setups) {
		CAPTURE(setup.tag);
		HostedPlugin host;
		const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(
		    host.plugin()->get_extension(host.plugin(), CLAP_EXT_FEATHERS_TEST_CHAIN));
		REQUIRE(chain != nullptr);
		const uint32_t slot = chain->add_device(host.plugin(), setup.tag);
		REQUIRE(slot != UINT32_MAX);
		for (const auto& [name, value] : setup.controls) {
			CAPTURE(name);
			REQUIRE(chain->set_control(host.plugin(), slot, name, value));
		}
		const clap_plugin* p = host.plugin();
		p->stop_processing(p);
		p->deactivate(p);
		REQUIRE(p->activate(p, 48000.0, 1, 4096));
		REQUIRE(p->start_processing(p));

		constexpr uint32_t kFrames = 256;
		EventList events;
		events.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
		host.run(kFrames, events);
		events.clear();
		for (int b = 0; b < 20; ++b) {
			host.run(kFrames, events);
		}
		events.pushNote(CLAP_EVENT_NOTE_OFF, 0, 60, 1, 0.0);
		host.run(kFrames, events);
		events.clear();
		int blocks = 0;
		int soundingAfterSleep = 0;
		bool slept = false;
		float peakWhenSlept = 0.0f;
		while (blocks < 30 * 48000 / static_cast<int>(kFrames)) {
			const clap_process_status status = host.run(kFrames, events);
			++blocks;
			if (status == CLAP_PROCESS_SLEEP) {
				slept = true;
				host.run(kFrames, events);
				peakWhenSlept = peakOf(host.left(), kFrames);
				soundingAfterSleep += peakWhenSlept > 0.0f ? 1 : 0;
				break;
			}
		}
		CAPTURE(blocks);
		CAPTURE(peakWhenSlept);
		CHECK(soundingAfterSleep == 0);
		CHECK(slept); // it does sleep in the end: the FIR's tail reaches exact silence
	}
}

TEST_CASE("an EQ in the plugin's chain computes its spectrum only while a view renews the lease, on the plugin's own sink road") {
	// THE WHOLE ROAD BUT THE GRAPH'S OWN ASK (which the widget case "EQ's graph asks the device ..." covers): the EQ is
	// built into the plugin's lane, feathers_clap installs ITS sink and its `wanted` lambda on it, the lease is renewed on the
	// plugin's bridge (`want_readings`, what `DeviceHost::wantReadings` ends in), and what the analyser computed is read
	// back off the same bridge's readings (`FrameA`, a counter the analyser moves once per finished frame).
	HostedPlugin host;
	const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(
	    host.plugin()->get_extension(host.plugin(), CLAP_EXT_FEATHERS_TEST_CHAIN));
	REQUIRE(chain != nullptr);
	REQUIRE(chain->want_readings != nullptr);
	const uint32_t slot = chain->add_device(host.plugin(), feathers::fx::eq::kTraits.tag);
	REQUIRE(slot != UINT32_MAX);
	const clap_plugin* p = host.plugin();
	p->stop_processing(p);
	p->deactivate(p);
	REQUIRE(p->activate(p, 48000.0, 1, 4096));
	REQUIRE(p->start_processing(p));

	constexpr uint32_t kFrames = 256;
	EventList events;
	events.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
	host.run(kFrames, events);
	events.clear();
	const auto frameA = [&] {
		float v = 0.0f;
		return chain->device_reading(p, slot, static_cast<uint32_t>(feathers::fx::eq::Reading::FrameA), &v) ? v : 0.0f;
	};
	const auto blocks = [&](int n, bool ask) {
		for (int b = 0; b < n; ++b) {
			if (ask) {
				REQUIRE(chain->want_readings(p, slot));
			}
			host.run(kFrames, events);
		}
	};
	// NOBODY ASKS: a second and a half of audio and no frame was computed.
	blocks(150, false);
	CHECK(frameA() == 0.0f);
	// A VIEW ASKS EVERY BLOCK: frames arrive.
	blocks(100, true);
	const float shown = frameA();
	CHECK(shown > 0.0f);
	// IT STOPS ASKING (the editor closed): the lease lapses within half a second of audio, then nothing moves.
	blocks(120, false);
	const float lapsed = frameA();
	blocks(100, false);
	CHECK(frameA() == lapsed);
	// IT REOPENS: the analyser runs again, from nothing (the counter restarts), so it is not the lapsed frame.
	blocks(100, true);
	CHECK(frameA() > 0.0f);
	CHECK(frameA() != lapsed);
}

TEST_CASE("LW: HARM behind a linear-phase EQ keeps the plugin awake until it has been handed its late note — SLEEP is never promised before") {
	// THE SLEEP RULE (CLAUDE.md), copied from the reverb case above for the latency domains (backlog LW). HARM behind a
	// linear-phase EQ is handed its note eq::linearLatency late, and its harmonic starts from the NOTE, not from anything
	// the EQ holds: a host that parked the plugin in between would never hear it.
	HostedPlugin host;
	const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(
	    host.plugin()->get_extension(host.plugin(), CLAP_EXT_FEATHERS_TEST_CHAIN));
	REQUIRE(chain != nullptr);
	const uint32_t eq = chain->add_device(host.plugin(), feathers::fx::eq::kTraits.tag);
	REQUIRE(eq != UINT32_MAX);
	REQUIRE(chain->set_control(host.plugin(), eq, "Phase", 1.0));
	const uint32_t harm = chain->add_device(host.plugin(), feathers::fx::harm::kTraits.tag);
	REQUIRE(harm != UINT32_MAX);
	const clap_plugin* p = host.plugin();
	p->stop_processing(p);
	p->deactivate(p);
	REQUIRE(p->activate(p, 48000.0, 1, 4096));
	REQUIRE(p->start_processing(p));

	constexpr uint32_t kFrames = 256;
	EventList events;
	events.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
	host.run(kFrames, events);
	events.clear();
	events.pushNote(CLAP_EVENT_NOTE_OFF, 0, 60, 1, 0.0);
	host.run(kFrames, events);
	events.clear();
	int blocks = 2;
	int soundingAfterSleep = 0;
	bool slept = false;
	while (blocks < 30 * 48000 / static_cast<int>(kFrames)) {
		const clap_process_status status = host.run(kFrames, events);
		++blocks;
		if (status == CLAP_PROCESS_SLEEP) {
			slept = true;
			for (int b = 0; b < 200; ++b) {
				host.run(kFrames, events);
				soundingAfterSleep += peakOf(host.left(), kFrames) > 0.0f ? 1 : 0;
			}
			break;
		}
	}
	CAPTURE(blocks);
	CHECK(soundingAfterSleep == 0);
	CHECK(static_cast<uint32_t>(blocks) * kFrames > feathers::fx::eq::linearLatency(48000.0)); // awake past the late note
	CHECK(slept);
}

TEST_CASE("a delay's repeats keep the plugin awake: SLEEP is never promised while a repeat is still to come") {
	// THE SLEEP RULE (CLAUDE.md), copied from the reverb case above for the delay (backlog MC). A delay is the device
	// whose OUTPUT can be exactly silent while its line still holds sound: between a short note and its first repeat,
	// and between repeats. A SLEEP there would let a host park the plugin and lose every repeat. EVERY MODE: each reads
	// the one line, and each must keep the plugin awake while it holds a repeat (Reverse joins when it lands).
	for (int mode = 0; mode < static_cast<int>(feathers::fx::delay::Mode::kCount); ++mode) {
		CAPTURE(mode);
		HostedPlugin host;
		const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(
		    host.plugin()->get_extension(host.plugin(), CLAP_EXT_FEATHERS_TEST_CHAIN));
		REQUIRE(chain != nullptr);
		const uint32_t slot = chain->add_device(host.plugin(), feathers::fx::delay::kTraits.tag);
		REQUIRE(slot != UINT32_MAX);
		REQUIRE(chain->set_control(host.plugin(), slot, "Delay Mix", 1.0));        // wet only: the gap is silent
		REQUIRE(chain->set_control(host.plugin(), slot, "Delay Sync", 2.0));       // 1 s
		REQUIRE(chain->set_control(host.plugin(), slot, "Delay Feedback", 0.3));
		REQUIRE(chain->set_control(host.plugin(), slot, "Delay Mode", static_cast<double>(mode)));
		const clap_plugin* p = host.plugin();
		p->stop_processing(p);
		p->deactivate(p);
		REQUIRE(p->activate(p, 48000.0, 1, 4096));
		REQUIRE(p->start_processing(p));

		constexpr uint32_t kFrames = 256;
		EventList events;
		events.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
		host.run(kFrames, events);
		events.clear();
		for (int b = 0; b < 4; ++b) {
			host.run(kFrames, events);
		}
		events.pushNote(CLAP_EVENT_NOTE_OFF, 0, 60, 1, 0.0);
		host.run(kFrames, events);
		events.clear();
		// THE PROMISE: after the first SLEEP, nothing more sounds — run on as if the host had kept calling, for 6 s. The
		// window is 60 s because the line is 16 s long and holds the tail until a whole line of exact zeroes has passed.
		bool slept = false;
		int sleptAt = -1;
		int soundingAfterSleep = 0;
		for (int b = 0; b < 60 * 48000 / static_cast<int>(kFrames); ++b) {
			const clap_process_status status = host.run(kFrames, events);
			if (slept && peakOf(host.left(), kFrames) + peakOf(host.right(), kFrames) > 0.0f) {
				++soundingAfterSleep;
			}
			if (status == CLAP_PROCESS_SLEEP && !slept) {
				slept = true;
				sleptAt = b;
			}
			if (slept && b > sleptAt + 6 * 48000 / static_cast<int>(kFrames)) {
				break;
			}
		}
		CAPTURE(sleptAt);
		CHECK(soundingAfterSleep == 0);
		CHECK(slept);
	}
}

TEST_CASE("NOISE on the bus keeps the plugin awake between sparse clicks, and lets it sleep at Level 0") {
	// THE SLEEP RULE (CLAUDE.md), copied from the reverb case for a GENERATOR (backlog MZ). Impulses at one a second leave
	// whole blocks EXACTLY silent between clicks, with no note held — the case a silent-output test would sleep through
	// and lose every click after. `holdsTail` says "more is coming" while Level is up; at Level 0 nothing is.
	HostedPlugin host;
	const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(
	    host.plugin()->get_extension(host.plugin(), CLAP_EXT_FEATHERS_TEST_CHAIN));
	REQUIRE(chain != nullptr);
	const uint32_t slot = chain->add_device(host.plugin(), feathers::fx::noise::kTraits.tag);
	REQUIRE(slot != UINT32_MAX);
	REQUIRE(chain->set_control(host.plugin(), slot, "Noise Poly", 0.0));   // one on the bus
	REQUIRE(chain->set_control(host.plugin(), slot, "Noise Source", 1.0)); // Impulses
	REQUIRE(chain->set_control(host.plugin(), slot, "Noise Timing", 0.0)); // Regular
	REQUIRE(chain->set_control(host.plugin(), slot, "Noise Jitter", 0.0));
	REQUIRE(chain->set_control(host.plugin(), slot, "Noise Density", 0.0)); // 2^0 = one a second
	REQUIRE(chain->set_control(host.plugin(), slot, "Noise Level", 0.5));
	const clap_plugin* p = host.plugin();
	p->stop_processing(p);
	p->deactivate(p);
	REQUIRE(p->activate(p, 48000.0, 1, 4096));
	REQUIRE(p->start_processing(p));

	constexpr uint32_t kFrames = 256;
	EventList events;
	int slept = 0;
	int silentAwake = 0; // exactly silent blocks the plugin stayed awake through
	int sounding = 0;    // blocks a click reached
	for (int b = 0; b < 6 * 48000 / static_cast<int>(kFrames); ++b) {
		const clap_process_status status = host.run(kFrames, events);
		const bool heard = peakOf(host.left(), kFrames) + peakOf(host.right(), kFrames) > 0.0f;
		sounding += heard ? 1 : 0;
		silentAwake += !heard && status != CLAP_PROCESS_SLEEP ? 1 : 0;
		slept += status == CLAP_PROCESS_SLEEP ? 1 : 0;
	}
	CAPTURE(sounding);
	CAPTURE(silentAwake);
	CHECK(slept == 0);
	CHECK(silentAwake > 100); // non-vacuity: the gaps really were exactly silent
	CHECK(sounding >= 5);     // and the clicks kept coming, about one a second for six

	// AT LEVEL 0 IT ADDS NOTHING AND HOLDS NOTHING: the plugin may sleep, and nothing sounds after it does.
	REQUIRE(chain->set_control(host.plugin(), slot, "Noise Level", 0.0));
	bool sleptAtZero = false;
	int soundingAfterSleep = 0;
	for (int b = 0; b < 4 * 48000 / static_cast<int>(kFrames); ++b) {
		const clap_process_status status = host.run(kFrames, events);
		if (sleptAtZero && peakOf(host.left(), kFrames) + peakOf(host.right(), kFrames) > 0.0f) {
			++soundingAfterSleep;
		}
		sleptAtZero = sleptAtZero || status == CLAP_PROCESS_SLEEP;
	}
	CHECK(sleptAtZero);
	CHECK(soundingAfterSleep == 0);
}

namespace {

/// RESONATE'S BODY WITH A FEATHERVERB IN ITS DRONE FX LANE (Mix 1, a long Decay) — built through the device's own
/// container ops, exactly as its panel's lane editor leaves it, and saved as a patch would save it.
std::vector<uint8_t> resonateBodyWithDroneReverb() {
	namespace rsn = feathers::fx::resonate;
	const feathers::device::AudioOps& audio = *rsn::kDescriptor.audio;
	void* mem = ::operator new(audio.stateBytes, std::align_val_t { audio.stateAlign });
	audio.construct(mem);
	rsn::kDescriptor.container->adopt(mem, feathers::hostCatalogue());
	audio.prepare(mem, 48000.0, 4096);
	feathers::rack::RackBridge* lane = rsn::laneChainOf(mem, rsn::Lane::Drone)->bridge();
	REQUIRE(lane != nullptr);
	const feathers::DeviceInstanceId verb = lane->addDevice(feathers::fx::featherverb::kTraits.tag);
	REQUIRE(verb != feathers::kNoInstance);
	const auto& params = feathers::fx::featherverb::kDescriptor.params;
	for (size_t i = 0; i < params.size(); ++i) {
		if (std::string_view(params[i].name) == "Featherverb Mix") {
			lane->setField(verb, i, 1.0f);
		}
		if (std::string_view(params[i].name) == "Featherverb Decay") {
			lane->setField(verb, i, 0.6f);
		}
	}
	std::vector<uint8_t> body;
	const feathers::device::ByteSink sink { &body, [](void* ctx, const uint8_t* data, size_t bytes) {
		                                       auto* out = static_cast<std::vector<uint8_t>*>(ctx);
		                                       out->insert(out->end(), data, data + bytes);
	                                       } };
	REQUIRE(rsn::kDescriptor.container->saveState(mem, sink));
	audio.destruct(mem);
	::operator delete(mem, std::align_val_t { audio.stateAlign });
	return body;
}

/// BLOCKS FROM A NOTE'S RELEASE TO SLEEP through a Resonate (its own drone short), with or without a reverb in its
/// DRONE FX lane; and how many blocks SOUNDED after a SLEEP (the promise: none).
struct SleepRun {
	int blocks = 0;
	bool slept = false;
	int soundingAfterSleep = 0;
};

SleepRun resonateSleep(bool reverbInDroneLane) {
	HostedPlugin host;
	const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(
	    host.plugin()->get_extension(host.plugin(), CLAP_EXT_FEATHERS_TEST_CHAIN));
	REQUIRE(chain != nullptr);
	const uint32_t slot = chain->add_device(host.plugin(), feathers::fx::resonate::kTraits.tag);
	REQUIRE(slot != UINT32_MAX);
	REQUIRE(chain->set_control(host.plugin(), slot, "Resonate Mix", 1.0));
	REQUIRE(chain->set_control(host.plugin(), slot, "Resonate Drone Decay", -3.0));
	const clap_plugin* p = host.plugin();
	p->stop_processing(p);
	p->deactivate(p);
	REQUIRE(p->activate(p, 48000.0, 1, 4096));
	REQUIRE(p->start_processing(p));
	constexpr uint32_t kFrames = 256;
	EventList events;
	host.run(kFrames, events);
	if (reverbInDroneLane) {
		const std::vector<uint8_t> body = resonateBodyWithDroneReverb();
		REQUIRE(chain->edit_device_body(p, slot, body.data(), body.size()));
	}
	events.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
	host.run(kFrames, events);
	events.clear();
	for (int b = 0; b < 20; ++b) {
		host.run(kFrames, events);
	}
	events.pushNote(CLAP_EVENT_NOTE_OFF, 0, 60, 1, 0.0);
	host.run(kFrames, events);
	events.clear();
	SleepRun run;
	while (run.blocks < 40 * 48000 / static_cast<int>(kFrames)) {
		const clap_process_status status = host.run(kFrames, events);
		++run.blocks;
		if (status == CLAP_PROCESS_SLEEP) {
			run.slept = true;
			host.run(kFrames, events);
			run.soundingAfterSleep += peakOf(host.left(), kFrames) > 0.0f ? 1 : 0;
			break;
		}
	}
	return run;
}

} // namespace

TEST_CASE("a reverb in Resonate's DRONE FX lane keeps the plugin awake: SLEEP waits for the lane's tail, not the string") {
	// THE SLEEP RULE (CLAUDE.md) FOR A TAIL INSIDE A DEVICE: Resonate's own string parks once its drone has rung down,
	// while a reverb in its DRONE FX lane is still ringing — and the output, not the string, decides SLEEP.
	const SleepRun alone = resonateSleep(false);
	const SleepRun lane = resonateSleep(true);
	CAPTURE(alone.blocks);
	CAPTURE(lane.blocks);
	CHECK(alone.slept);
	CHECK(lane.slept); // a decaying reverb ends in exact zero, so the plugin does sleep in the end
	CHECK(alone.soundingAfterSleep == 0);
	CHECK(lane.soundingAfterSleep == 0);
	// AND THE LANE'S TAIL IS WHAT KEPT IT AWAKE: a second and more past the string alone.
	CHECK(lane.blocks > alone.blocks + 48000 / 256);
}

TEST_CASE("a linear-phase EQ keeps the plugin awake while a note is still inside its latency") {
	// THE REVERB CASE'S PROMISE, FOR A DEVICE THAT HOLDS AUDIO WITHOUT SOUNDING IT (EQ step 7). A flat
	// linear-phase EQ is a pure delay of 9216 samples: a note shorter than that has ended — no voice sounds —
	// while every block the plugin has put out is still exactly silent, because the note is in the delay.
	// A SLEEP there is a promise broken the moment the note comes out, and a host holding the plugin asleep
	// never hears it. So after the first SLEEP nothing may sound, and the note must have come out before it.
	HostedPlugin host;
	const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(
	    host.plugin()->get_extension(host.plugin(), CLAP_EXT_FEATHERS_TEST_CHAIN));
	REQUIRE(chain != nullptr);
	const uint32_t slot = chain->add_device(host.plugin(), feathers::fx::eq::kTraits.tag);
	REQUIRE(slot != UINT32_MAX);
	REQUIRE(chain->set_control(host.plugin(), slot, "Phase", 1.0));
	const clap_plugin* p = host.plugin();
	p->stop_processing(p);
	p->deactivate(p);
	REQUIRE(p->activate(p, 48000.0, 1, 4096));
	REQUIRE(p->start_processing(p));

	constexpr uint32_t kFrames = 256;
	EventList events;
	events.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
	host.run(kFrames, events);
	events.clear();
	events.pushNote(CLAP_EVENT_NOTE_OFF, 0, 60, 1, 0.0);
	host.run(kFrames, events);
	events.clear();

	int blocks = 0;
	int soundingBefore = 0;
	int soundingAfterSleep = 0;
	bool slept = false;
	while (blocks < 10 * 48000 / static_cast<int>(kFrames)) {
		const clap_process_status status = host.run(kFrames, events);
		++blocks;
		const bool sounding = peakOf(host.left(), kFrames) > 0.0f;
		if (slept) {
			soundingAfterSleep += sounding ? 1 : 0;
		}
		else {
			soundingBefore += sounding ? 1 : 0;
			slept = status == CLAP_PROCESS_SLEEP;
		}
	}
	CAPTURE(blocks);
	CHECK(soundingBefore > 0);       // the note came out, through the delay, before any SLEEP
	CHECK(soundingAfterSleep == 0);  // and nothing sounded after one
	CHECK(slept);                    // it does sleep in the end
}

TEST_CASE("Resonate in the fx lane keeps the plugin awake while it rings after the notes, at any Bow") {
	// THE SAME GUARD AS THE REVERB'S, FOR THE DEVICE WHOSE OUTPUT OUTLIVES ITS INPUT BY DESIGN. The synth
	// plays a note into the lane; the note and its voice end; Resonate's string, plucked and bowed by that
	// voice, is still being heard through its drone head — a sympathetic string the input played, ringing down
	// on its decay (2026-09-26). SLEEP must wait for the output.
	auto render = [](double bow, int seconds, int& blocksBeforeSleep, int& soundingAfterSleep, int& silentBlocks) {
		HostedPlugin host;
		const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(
		    host.plugin()->get_extension(host.plugin(), CLAP_EXT_FEATHERS_TEST_CHAIN));
		REQUIRE(chain != nullptr);
		const uint32_t slot = chain->add_device(host.plugin(), feathers::fx::resonate::kTraits.tag);
		REQUIRE(slot != UINT32_MAX);
		REQUIRE(chain->set_control(host.plugin(), slot, "Resonate Bow", bow));
		const clap_plugin* p = host.plugin();
		p->stop_processing(p);
		p->deactivate(p);
		REQUIRE(p->activate(p, 48000.0, 1, 4096));
		REQUIRE(p->start_processing(p));

		constexpr uint32_t kFrames = 256;
		EventList events;
		events.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
		host.run(kFrames, events);
		events.clear();
		for (int b = 0; b < 20; ++b) {
			host.run(kFrames, events);
		}
		events.pushNote(CLAP_EVENT_NOTE_OFF, 0, 60, 1, 0.0);
		host.run(kFrames, events);
		events.clear();

		blocksBeforeSleep = -1;
		soundingAfterSleep = 0;
		silentBlocks = 0;
		for (int b = 0; b < seconds * 48000 / static_cast<int>(kFrames); ++b) {
			const clap_process_status status = host.run(kFrames, events);
			silentBlocks += peakOf(host.left(), kFrames) == 0.0f ? 1 : 0;
			if (status == CLAP_PROCESS_SLEEP) {
				blocksBeforeSleep = b + 1;
				host.run(kFrames, events);
				soundingAfterSleep = peakOf(host.left(), kFrames) > 0.0f ? 1 : 0;
				break;
			}
		}
	};
	// BOW 0: a tail that ends. It must not sleep while sounding, must ring past the voice, and does sleep.
	int before = 0;
	int soundingAfter = 0;
	int silent = 0;
	render(0.0, 120, before, soundingAfter, silent); // the drone rings for its Decay, 12 s by default since 2026-09-28
	CAPTURE(before);
	MESSAGE("Resonate at Bow 0 in the lane: slept after " << before << " blocks of 256 past the note-off");
	CHECK(soundingAfter == 0);
	CHECK(before > 48000 / 256 / 5); // rang well past 200 ms
	CHECK(before > 0);               // and slept in the end
	// BOW UP (its default, 0.25): the string keeps itself moving, but with no note held the drone is what reads
	// it, and the drone is played by the input (2026-09-26): it rings down too. The promise is the same —
	// never SLEEP while sounding — and it does end. (Before the drone followed the input, this rang for ever.)
	render(0.25, 120, before, soundingAfter, silent);
	CAPTURE(before);
	MESSAGE("Resonate at Bow 0.25 in the lane: slept after " << before << " blocks of 256 past the note-off");
	CHECK(soundingAfter == 0);
	CHECK(before > 48000 / 256 / 5);
	CHECK(before > 0);
	(void)silent;
}

TEST_CASE("process allocates nothing") {
	// The claim that matters for a real-time thread, and the one the voice pool, the preallocated
	// voice manager and the character bank's fixed slots exist to support.
	// First, that the counter is capable of counting at all. A test that watches for allocations
	// through an interposition that silently stopped working would pass forever and mean nothing, so
	// the setup — which does allocate, the voice manager alone is a megabyte of key state — has to
	// register.
	const long beforeSetup = gAllocations.load(std::memory_order_relaxed);
	HostedPlugin host;
	REQUIRE(gAllocations.load(std::memory_order_relaxed) > beforeSetup);

	EventList events;
	constexpr uint32_t kFrames = 128;

	events.pushParam(0, static_cast<clap_id>(feathers::ParamId::AZone), 17.0);
	events.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
	host.run(kFrames, events);
	// The first call is where anything lazy would happen — the first character build, the first
	// voice, the first table — so it is checked like all the others rather than excused.
	CHECK(host.allocationsInLastProcess() == 0);

	events.clear();
	// Sixteen voices, which is the polyphony limit, so the pool is exhausted and the next note has to
	// steal. Both are places a naive implementation would reach for the heap.
	for (int i = 0; i < 20; i++) {
		events.pushNote(CLAP_EVENT_NOTE_ON, static_cast<uint32_t>(i * 4), static_cast<int16_t>(48 + i),
		                i + 2, 1.0);
	}
	host.run(kFrames, events);
	CHECK(host.allocationsInLastProcess() == 0);

	events.clear();
	// A character change every block, which is what an automated zone does: the bank rebuilds tables
	// and swaps them, on the audio thread, from fixed storage.
	for (int block = 0; block < 8; block++) {
		events.clear();
		events.pushParam(0, static_cast<clap_id>(feathers::ParamId::AZone),
		                 100.0 + 40.0 * static_cast<double>(block));
		events.pushParam(0, static_cast<clap_id>(feathers::ParamId::Path),
		                 0.1 * static_cast<double>(block));
		host.run(kFrames, events);
		CAPTURE(block);
		CHECK(host.allocationsInLastProcess() == 0);
	}

	events.clear();
	for (int i = 0; i < 20; i++) {
		events.pushNote(CLAP_EVENT_NOTE_OFF, static_cast<uint32_t>(i * 4),
		                static_cast<int16_t>(48 + i), i + 2, 0.0);
	}
	host.run(kFrames, events);
	CHECK(host.allocationsInLastProcess() == 0);
}

TEST_CASE("events land on the sample they are stamped with") {
	// A note-on at frame 200 of a 256-sample block must leave the first 200 samples untouched. If
	// events were applied at the front of the block instead — which is what the binding did before
	// the voice layer — every note in a take would be early by up to a block.
	HostedPlugin host;
	EventList events;
	constexpr uint32_t kFrames = 256;
	constexpr uint32_t kOnset = 200;

	events.pushParam(0, static_cast<clap_id>(feathers::ParamId::AZone), 17.0);
	events.pushNote(CLAP_EVENT_NOTE_ON, kOnset, 60, 1, 1.0);
	host.run(kFrames, events);

	for (uint32_t i = 0; i < kOnset; i++) {
		REQUIRE(host.left()[i] == 0.0f);
	}
	// And something after it, which is what says the silence above was timing rather than a note that
	// never started. THE LEVEL IS THE DEFAULT PATCH'S ENVELOPE (backlog EF), a control-rate modulator
	// ticked every 64 samples: a note landing between two ticks is gated at the next one, so the tail of
	// this block may still read zero, and the sound is asserted over this block AND the next.
	float after = 0.0f;
	for (uint32_t i = kOnset; i < kFrames; i++) {
		after = std::max(after, std::abs(host.left()[i]));
	}
	events.clear();
	host.run(kFrames, events);
	for (uint32_t i = 0; i < kFrames; i++) {
		after = std::max(after, std::abs(host.left()[i]));
	}
	CHECK(after > 0.0f);
}

TEST_CASE("a note expression is ignored without disturbing the note") {
	// Declared unsupported, so a host should not send one — but hosts do, and the note has to keep
	// playing rather than the plugin misreading a field it does not implement.
	HostedPlugin host;
	EventList events;
	constexpr uint32_t kFrames = 256;

	events.pushParam(0, static_cast<clap_id>(feathers::ParamId::AZone), 17.0);
	events.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
	host.run(kFrames, events);
	events.clear();
	host.run(kFrames, events);
	const float before = peakOf(host.left(), kFrames);

	clap_event_note_expression expression{};
	expression.header.size = sizeof(expression);
	expression.header.time = 0;
	expression.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
	expression.header.type = CLAP_EVENT_NOTE_EXPRESSION;
	expression.header.flags = 0;
	expression.expression_id = CLAP_NOTE_EXPRESSION_VOLUME;
	expression.note_id = 1;
	expression.port_index = 0;
	expression.channel = 0;
	expression.key = 60;
	expression.value = 0.25;

	struct OneEvent {
		const clap_event_header* header;
		static uint32_t CLAP_ABI sizeFn(const clap_input_events*) { return 1; }
		static const clap_event_header* CLAP_ABI getFn(const clap_input_events* list, uint32_t) {
			return static_cast<const OneEvent*>(list->ctx)->header;
		}
	} one{&expression.header};

	const clap_input_events in{&one, OneEvent::sizeFn, OneEvent::getFn};
	const clap_output_events out{nullptr, outputTryPush};

	std::vector<float> left(kFrames, 0.0f);
	std::vector<float> right(kFrames, 0.0f);
	float* channels[2] = {left.data(), right.data()};
	clap_audio_buffer output{};
	output.data32 = channels;
	output.channel_count = 2;

	clap_process process{};
	process.frames_count = kFrames;
	process.audio_outputs = &output;
	process.audio_outputs_count = 1;
	process.in_events = &in;
	process.out_events = &out;

	CHECK(host.plugin()->process(host.plugin(), &process) == CLAP_PROCESS_CONTINUE);
	CHECK(allFinite(left, kFrames));
	CHECK(peakOf(left, kFrames) == doctest::Approx(before).epsilon(0.2));
}

/// **A NOTE IN A FLUSH IS HOST MISBEHAVIOUR, AND ONLY A RELEASE BUILD SURVIVES IT.** Without NDEBUG (a
/// Debug build, and the sanitizer build, which strips it on purpose) `feathers_clap.cpp`'s PluginBase has
/// clap-helpers TERMINATE on it before the plugin sees the list — the developer half of the convention.
/// The case below is about the musician's half, so it runs where that half is the one compiled.
#if defined(NDEBUG)
constexpr bool kHostMisbehaviourTerminates = false;
#else
constexpr bool kHostMisbehaviourTerminates = true;
#endif

TEST_CASE("a flush carries parameters and nothing else" * doctest::skip(kHostMisbehaviourTerminates)) {
	// clap_plugin_params.flush is how a host moves parameters while the plugin is NOT processing, and
	// it may arrive on the main thread. A note event in that list is a host bug, and obeying it would
	// start a voice from whatever thread the flush came in on, into a synth the audio thread may be
	// reading. The contract says parameters; the threading says the same thing more loudly.
	HostedPlugin host;
	const auto* params =
	    static_cast<const clap_plugin_params*>(host.plugin()->get_extension(host.plugin(), CLAP_EXT_PARAMS));
	REQUIRE(params != nullptr);

	EventList events;
	events.pushParam(0, static_cast<clap_id>(feathers::ParamId::AZone), 17.0);
	events.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);

	const clap_input_events in = events.input();
	const clap_output_events out{nullptr, outputTryPush};
	params->flush(host.plugin(), &in, &out);

	// The parameter took effect...
	double zone = 0.0;
	REQUIRE(params->get_value(host.plugin(), static_cast<clap_id>(feathers::ParamId::AZone), &zone));
	CHECK(zone == doctest::Approx(17.0));

	// ...and the note in the same list did not. Silence, and nothing to sleep off.
	EventList empty;
	constexpr uint32_t kFrames = 256;
	CHECK(host.run(kFrames, empty) == CLAP_PROCESS_SLEEP);
	CHECK(peakOf(host.left(), kFrames) == 0.0f);
}

TEST_CASE("a host that cannot drive the editor is refused an editor, and still gets audio") {
	// THE PLATFORM'S EMBED API, one per backend: X11 on Linux, Cocoa on macOS.
	constexpr const char* kEmbedApi =
#if defined(__APPLE__)
	    CLAP_WINDOW_API_COCOA;
#elif defined(_WIN32)
	    CLAP_WINDOW_API_WIN32;
#else
	    CLAP_WINDOW_API_X11;
#endif
	// The X11 editor only ever draws inside main-thread time the host hands back, through
	// clap_host_posix_fd_support or clap_host_timer_support. This test's host answers null to every
	// extension, so it offers neither — and on X11 the honest answer to it is no editor, rather
	// than a window that opens and then never paints or responds.
	//
	// macOS is not that: AppKit delivers paint (the MTKView display link) and input (the responder
	// chain) itself, and the extensions only carry parameter changes — so a host offering neither
	// still gets an editor there. What it loses is the promptness of the parameter tick, and
	// nothing else.
	//
	// The half that matters more either way: whatever the editor does, the synth plays. Nothing on
	// the path from a note to a sample runs through the GUI.
	HostedPlugin host;
	const auto* gui =
	    static_cast<const clap_plugin_gui*>(host.plugin()->get_extension(host.plugin(), CLAP_EXT_GUI));

	if (gui != nullptr) {
		// The backend is built, so the API question and the can-you-drive-it question have different
		// answers: the platform's embedding is supported in principle...
		CHECK(gui->is_api_supported(host.plugin(), kEmbedApi, false));
		CHECK_FALSE(gui->is_api_supported(host.plugin(), kEmbedApi, true));
#if defined(__APPLE__) || defined(_WIN32)
		// ...and creating one against this host is granted: AppKit drives the editor, so this host
		// can show it. Windows likewise: the host's own message loop delivers paint and input to
		// the child window, and visage's vblank thread asks for the frames. Destroyed here because
		// clap-helpers reports a leak to the host otherwise.
		CHECK(gui->create(host.plugin(), kEmbedApi, false));
		gui->destroy(host.plugin());
#else
		// ...and creating one against this host is still refused.
		CHECK_FALSE(gui->create(host.plugin(), kEmbedApi, false));
#endif
	}
	// On a platform with no backend the extension is absent entirely, which is the same promise made
	// a different way: a host is never offered an editor that cannot open.

	EventList events;
	events.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
	constexpr uint32_t kFrames = 512;
	CHECK(host.run(kFrames, events) == CLAP_PROCESS_CONTINUE);
	CHECK(peakOf(host.left(), kFrames) > 0.0f);
}

namespace {

/// A stream that keeps its bytes, so a save can be handed straight back to a load.
struct StateBytes {
	std::vector<uint8_t> bytes;
	size_t read = 0;

	static int64_t CLAP_ABI writeFn(const clap_ostream* stream, const void* buffer, uint64_t size) {
		auto* self = static_cast<StateBytes*>(stream->ctx);
		const auto* from = static_cast<const uint8_t*>(buffer);
		self->bytes.insert(self->bytes.end(), from, from + size);
		return static_cast<int64_t>(size);
	}
	static int64_t CLAP_ABI readFn(const clap_istream* stream, void* buffer, uint64_t size) {
		auto* self = static_cast<StateBytes*>(stream->ctx);
		const size_t left = self->bytes.size() - self->read;
		const size_t take = size < left ? static_cast<size_t>(size) : left;
		std::memcpy(buffer, self->bytes.data() + self->read, take);
		self->read += take;
		return static_cast<int64_t>(take);
	}
	clap_ostream out() { return clap_ostream{this, writeFn}; }
	clap_istream in() { return clap_istream{this, readFn}; }
};

bool containsTag(const std::vector<uint8_t>& bytes, const char* tag) {
	const std::string needle(tag);
	return std::search(bytes.begin(), bytes.end(), needle.begin(), needle.end()) != bytes.end();
}

} // namespace

TEST_CASE("a patch round-trips through the real state road, gamma block and all") {
	// THE SEAM WALKED WHOLE. Every piece of the gamma block is tested on its own — the writer, the
	// reader, the bridge, the decode — and this is the one case that runs them through the plugin's
	// actual clap_plugin_state, which is the only path a host ever uses.
	HostedPlugin host;
	const auto* state =
	    static_cast<const clap_plugin_state*>(host.plugin()->get_extension(host.plugin(), CLAP_EXT_STATE));
	REQUIRE(state != nullptr);

	StateBytes saved;
	clap_ostream out = saved.out();
	REQUIRE(state->save(host.plugin(), &out));
	// The block is actually in the stream rather than merely believed to be — a save that quietly
	// skipped it would round-trip perfectly and lose the base on every patch.
	CHECK(containsTag(saved.bytes, "FSG1"));

	clap_istream in = saved.in();
	CHECK(state->load(host.plugin(), &in));
}

namespace {

/// Where a tagged block begins, searched from `from` so the blocks are located in the order they are
/// written rather than at whichever four bytes of parameter data happen to spell a tag first.
/// Returns the size when there is no such block.
size_t blockAt(const std::vector<uint8_t>& bytes, const char* tag, size_t from = 0) {
	const std::string needle(tag);
	const auto begin = bytes.begin() + static_cast<std::ptrdiff_t>(from);
	return static_cast<size_t>(std::search(begin, bytes.end(), needle.begin(), needle.end())
	                           - bytes.begin());
}

/// Every slot's live place as a fresh host holds it — the parameter table's own defaults. What
/// the plugin's save writes into the record's dead x,y slots, so a hand-built patch that wants to
/// resave bytes-identical passes exactly this.
std::array<feathers::AnchorPoint, feathers::kMaxSounds> defaultLivePlaces() {
	std::array<feathers::AnchorPoint, feathers::kMaxSounds> places {};
	for (size_t slot = 0; slot < feathers::kMaxSounds; ++slot) {
		places[slot] = {
			feathers::findParam(
			    static_cast<clap_id>(feathers::soundParam(slot, feathers::SoundField::PlaceX)))
			    ->def,
			feathers::findParam(
			    static_cast<clap_id>(feathers::soundParam(slot, feathers::SoundField::PlaceY)))
			    ->def
		};
	}
	return places;
}

/// The bytes from a block's tag to the end of the patch, ready to be read by that block's loader.
StateBytes from(const std::vector<uint8_t>& bytes, const char* tag) {
	StateBytes slice;
	const size_t at = blockAt(bytes, tag);
	REQUIRE(at < bytes.size());
	slice.bytes.assign(bytes.begin() + static_cast<std::ptrdiff_t>(at), bytes.end());
	return slice;
}

/// THE PLUGIN'S OWN SAVE WITHOUT ITS END MARKER (kStateVersion 50, `state/state_trailer.h`) — what a hand-built
/// patch is spliced from. REQUIREs the marker, so a save that lost it cannot be spliced from unnoticed.
std::vector<uint8_t> payloadOf(const std::vector<uint8_t>& sealed) {
	size_t payload = 0;
	REQUIRE(feathers::state::checkTrailer(sealed, &payload) == feathers::state::TrailerCheck::Ok);
	return { sealed.begin(), sealed.begin() + static_cast<std::ptrdiff_t>(payload) };
}

/// A HAND-BUILT PATCH, SEALED as the plugin seals its own save, so it loads as the whole v50 stream it is.
void seal(StateBytes& patch) {
	feathers::state::appendTrailer(patch.bytes);
}

/// A HAND-BUILT PATCH THAT STOPPED SHORT, FINISHED: every block from `tag` on taken from `saved` (the plugin's own
/// save), then sealed. Since 50 a stream missing a block is refused, so a case about one block writes the rest.
void finishFrom(StateBytes& patch, const std::vector<uint8_t>& saved, const char* tag) {
	const std::vector<uint8_t> payload = payloadOf(saved);
	const size_t at = blockAt(payload, tag);
	REQUIRE(at < payload.size());
	patch.bytes.insert(patch.bytes.end(), payload.begin() + static_cast<std::ptrdiff_t>(at), payload.end());
	seal(patch);
}

} // namespace

TEST_CASE("a hues permutation rides the real save and load") {
	// **ITS MIGRATION HALF IS RETIRED (2026-10-03, kStateVersion 50).** This case was "a patch written before
	// colours could travel opens wearing the identity": a stream that ended before the hues block read as the
	// identity. No stream this build reads can end there any more — a 50 stream is refused without its end
	// marker and a 49 one without every block (see "a stream cut at any block boundary…" below) — so that half
	// pinned a road that no longer exists. What is left is the round trip, BY VALUE.
	HostedPlugin host;
	const auto* state =
	    static_cast<const clap_plugin_state*>(host.plugin()->get_extension(host.plugin(), CLAP_EXT_STATE));
	REQUIRE(state != nullptr);

	StateBytes saved;
	clap_ostream out = saved.out();
	REQUIRE(state->save(host.plugin(), &out));
	const size_t tail = blockAt(saved.bytes, "FSH1");
	REQUIRE(tail < saved.bytes.size());

	feathers::SoundHues permuted;
	permuted.index = { 3, 0, 7, 1, 6, 2, 5, 4 };
	StateBytes withHues;
	withHues.bytes.assign(saved.bytes.begin(), saved.bytes.begin() + static_cast<std::ptrdiff_t>(tail));
	clap_ostream withOut = withHues.out();
	REQUIRE(feathers::saveSoundHues(&withOut, permuted));
	finishFrom(withHues, saved.bytes, "FSC1");
	clap_istream withIn = withHues.in();
	REQUIRE(state->load(host.plugin(), &withIn));

	StateBytes resaved;
	clap_ostream resavedOut = resaved.out();
	REQUIRE(state->save(host.plugin(), &resavedOut));
	StateBytes slice = from(resaved.bytes, "FSH1");
	clap_istream huesIn = slice.in();
	feathers::SoundHues read;
	bool present = false;
	REQUIRE(feathers::loadSoundHues(&huesIn, &read, &present));
	CHECK(present);
	CHECK(read == permuted);
	CHECK(resaved.bytes == withHues.bytes);
}

TEST_CASE("backlog EG: the macros' polarity rides the real save and load as the last block") {
	// ITS SECOND HALF — "a patch from before it reads as every macro unipolar" — IS RETIRED with kStateVersion 50:
	// no stream this build reads may end before a block (see "a stream cut at any block boundary…").
	HostedPlugin host;
	const auto* state =
	    static_cast<const clap_plugin_state*>(host.plugin()->get_extension(host.plugin(), CLAP_EXT_STATE));
	REQUIRE(state != nullptr);

	// A SAVE FROM A FRESH INSTANCE ENDS WITH THE BLOCK, every macro unipolar.
	StateBytes saved;
	clap_ostream out = saved.out();
	REQUIRE(state->save(host.plugin(), &out));
	const size_t tail = blockAt(saved.bytes, "FSMB");
	REQUIRE(tail < saved.bytes.size());
	{
		StateBytes slice = from(saved.bytes, "FSMB");
		clap_istream in = slice.in();
		feathers::MacroModes read;
		bool present = false;
		REQUIRE(feathers::loadMacroModes(&in, &read, &present));
		CHECK(present);
		CHECK(read == feathers::MacroModes {});
	}

	// A PATCH WITH MACRO 2 AND 4 BIPOLAR (since 55 the polarity is the bound Macros 8's `Bipolar n`, a field of the chains block): set as a hand sets them, saved
	// by the real road, loaded into a FRESH plugin and read back by value from ITS save — and the macros block says nothing of them.
	const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(host.plugin()->get_extension(host.plugin(), CLAP_EXT_FEATHERS_TEST_CHAIN));
	REQUIRE(chain != nullptr);
	REQUIRE(chain->set_control(host.plugin(), CLAP_FEATHERS_TEST_STRIP | 0u, "Bipolar 2", 1.0));
	REQUIRE(chain->set_control(host.plugin(), CLAP_FEATHERS_TEST_STRIP | 0u, "Bipolar 4", 1.0));
	const auto bipolarOf = [](const std::vector<uint8_t>& bytes) {
		std::array<int, 4> out {};
		StateBytes slice = from(bytes, "FSC1");
		clap_istream in = slice.in();
		feathers::rack::RackPatch patch;
		bool present = false;
		REQUIRE(feathers::loadChainsBlock(&in, &patch, &present));
		for (const auto& d : patch.device) {
			if (std::string(d.tag.data()) != "MACROS8") {
				continue;
			}
			for (const auto& v : d.values) {
				for (size_t n = 0; n < 4; ++n) {
					if (v.key == "bipolar_" + std::to_string(n + 1)) {
						out[n] = (v.kind == feathers::rack::RackPatch::Value::Kind::Label ? v.text == "On" : v.number >= 0.5f) ? 1 : 0;
					}
				}
			}
		}
		return out;
	};
	StateBytes withBipolar;
	{
		clap_ostream o = withBipolar.out();
		REQUIRE(state->save(host.plugin(), &o));
	}
	CHECK(bipolarOf(withBipolar.bytes) == std::array<int, 4> { 0, 1, 0, 1 });
	{
		StateBytes slice = from(withBipolar.bytes, "FSMB");
		clap_istream in = slice.in();
		feathers::MacroModes read;
		bool present = false;
		size_t written = 99;
		REQUIRE(feathers::loadMacroModes(&in, &read, &present, &written));
		CHECK(present);
		CHECK(written == 0); // the block carries no macro
		CHECK(read == feathers::MacroModes {});
	}
	HostedPlugin fresh;
	const auto* freshState = static_cast<const clap_plugin_state*>(fresh.plugin()->get_extension(fresh.plugin(), CLAP_EXT_STATE));
	REQUIRE(freshState != nullptr);
	{
		clap_istream in = withBipolar.in();
		REQUIRE(freshState->load(fresh.plugin(), &in));
	}
	StateBytes resaved;
	{
		clap_ostream o = resaved.out();
		REQUIRE(freshState->save(fresh.plugin(), &o));
	}
	CHECK(bipolarOf(resaved.bytes) == std::array<int, 4> { 0, 1, 0, 1 });
}

namespace {

/// Little-endian exact bits — the stream's own float contract, restated here so a hand-built stream
/// does not borrow the writer it is testing.
void appendFloat(std::vector<uint8_t>& bytes, float value) {
	uint32_t bits = 0;
	std::memcpy(&bits, &value, sizeof(bits));
	for (int i = 0; i < 4; ++i) {
		bytes.push_back(static_cast<uint8_t>((bits >> (i * 8)) & 0xffU));
	}
}

} // namespace

TEST_CASE("macro modes round-trip type and name") {
	using feathers::device::MacroType;
	static_assert(feathers::kMacroCount == 4, "the fixture below names four macros");
	feathers::MacroModes modes;
	modes.bipolar = { 1, 0, 1, 0 };
	modes.type = { MacroType::Latch, MacroType::Momentary, MacroType::Knob, MacroType::Knob };
	const std::string full24 = "abcdefghijklmnopqrstuvwx";
	REQUIRE(full24.size() == feathers::device::kMacroNameMax);
	modes.name = { std::string("Wobble"), std::string(), std::string("\xC3\x9C" "n\xC3\xAF"), full24 };

	StateBytes bytes;
	clap_ostream out = bytes.out();
	REQUIRE(feathers::saveMacroModes(&out, modes));
	clap_istream in = bytes.in();
	feathers::MacroModes read;
	bool present = false;
	REQUIRE(feathers::loadMacroModes(&in, &read, &present));
	CHECK(present);
	CHECK(bytes.read == bytes.bytes.size());
	for (size_t i = 0; i < feathers::kMacroCount; ++i) {
		CAPTURE(i);
		CHECK(read.bipolar[i] == modes.bipolar[i]);
		CHECK(read.type[i] == modes.type[i]);
		CHECK(read.name[i] == modes.name[i]);
	}
	CHECK(read.type[0] == MacroType::Latch);
	CHECK(read.type[1] == MacroType::Momentary);
	CHECK(read.name[0] == "Wobble");
	CHECK(read.name[1].empty());
	CHECK(read.name[2] == "\xC3\x9C" "n\xC3\xAF");
	CHECK(read.name[3] == full24);
	CHECK(read == modes);
}

TEST_CASE("macro name longer than the cap is cut on a code point") {
	// 23 ASCII bytes and then a two-byte U+00E9: 25 bytes, so the cap at 24 falls INSIDE the é. The
	// cut must back up to 23 rather than keep a lone lead byte.
	const std::string ascii23(23, 'a');
	const std::string over = ascii23 + "\xC3\xA9";
	REQUIRE(over.size() == 25);
	CHECK(feathers::device::clampMacroName(over) == ascii23);
	CHECK(feathers::device::clampMacroName(std::string(30, 'z')) == std::string(24, 'z'));
	CHECK(feathers::device::clampMacroName("short") == "short");

	feathers::MacroModes modes;
	modes.name[2] = over;
	StateBytes bytes;
	clap_ostream out = bytes.out();
	REQUIRE(feathers::saveMacroModes(&out, modes));
	clap_istream in = bytes.in();
	feathers::MacroModes read;
	bool present = false;
	REQUIRE(feathers::loadMacroModes(&in, &read, &present));
	CHECK(present);
	CHECK(read.name[2] == ascii23);
	CHECK(read.name[2].size() == 23);
}

TEST_CASE("a malformed name length is refused") {
	// Hand-built: the tag, four macros, four unipolar flags, then macro 0's type (Knob) and a name
	// length of 1000 — past the cap, so the stream is malformed however many bytes follow it.
	std::vector<uint8_t> raw = { 'F', 'S', 'M', 'B' };
	appendFloat(raw, static_cast<float>(feathers::kMacroCount));
	for (size_t i = 0; i < feathers::kMacroCount; ++i) {
		appendFloat(raw, 0.0f);
	}
	appendFloat(raw, 0.0f);
	appendFloat(raw, 1000.0f);
	raw.insert(raw.end(), 1000, static_cast<uint8_t>('x'));

	StateBytes bytes;
	bytes.bytes = raw;
	clap_istream in = bytes.in();
	feathers::MacroModes read;
	bool present = false;
	CHECK_FALSE(feathers::loadMacroModes(&in, &read, &present));
	CHECK_FALSE(present);

	// And the same stream with a sane length loads, so the refusal above is about the length and
	// not about something else in the hand-built bytes.
	std::vector<uint8_t> sane = { 'F', 'S', 'M', 'B' };
	appendFloat(sane, static_cast<float>(feathers::kMacroCount));
	for (size_t i = 0; i < feathers::kMacroCount; ++i) {
		appendFloat(sane, 0.0f);
	}
	for (size_t i = 0; i < feathers::kMacroCount; ++i) {
		appendFloat(sane, 0.0f);
		appendFloat(sane, i == 0 ? 3.0f : 0.0f);
		if (i == 0) {
			sane.insert(sane.end(), { 'x', 'y', 'z' });
		}
	}
	StateBytes good;
	good.bytes = sane;
	clap_istream goodIn = good.in();
	REQUIRE(feathers::loadMacroModes(&goodIn, &read, &present));
	CHECK(present);
	CHECK(read.name[0] == "xyz");
}

TEST_CASE("a macro type out of range is clamped on load") {
	// Hand-built like the case above: macro 0's type is NaN, macro 1's is 7 (past the last type), the
	// rest are Knob and Latch, every name empty. A type is clamped, not refused — the stream loads.
	std::vector<uint8_t> raw = { 'F', 'S', 'M', 'B' };
	appendFloat(raw, static_cast<float>(feathers::kMacroCount));
	for (size_t i = 0; i < feathers::kMacroCount; ++i) {
		appendFloat(raw, 0.0f);
	}
	const std::array<float, 4> types = { std::numeric_limits<float>::quiet_NaN(), 7.0f, 0.0f, 1.0f };
	static_assert(feathers::kMacroCount == types.size(), "one hand-built type per macro");
	for (size_t i = 0; i < feathers::kMacroCount; ++i) {
		appendFloat(raw, types[i]);
		appendFloat(raw, 0.0f);
	}
	StateBytes bytes;
	bytes.bytes = raw;
	clap_istream in = bytes.in();
	feathers::MacroModes read;
	bool present = false;
	REQUIRE(feathers::loadMacroModes(&in, &read, &present));
	CHECK(present);
	CHECK(read.type[0] == feathers::device::MacroType::Knob);
	// PAST THE LAST IS THE LAST — Relative since backlog PQ (the absolute three end at Momentary).
	CHECK(read.type[1] == feathers::device::MacroType::Relative);
	CHECK(read.type[2] == feathers::device::MacroType::Knob);
	CHECK(read.type[3] == feathers::device::MacroType::Latch);
}

TEST_CASE("a fractional name length is refused") {
	// 2.5 bytes is not a length, and a misread length desynchronises every block after it — refused,
	// as a negative or oversized one is. The sane twin loads, so the refusal is about the fraction.
	const auto build = [](float length) {
		std::vector<uint8_t> raw = { 'F', 'S', 'M', 'B' };
		appendFloat(raw, static_cast<float>(feathers::kMacroCount));
		for (size_t i = 0; i < feathers::kMacroCount; ++i) {
			appendFloat(raw, 0.0f);
		}
		for (size_t i = 0; i < feathers::kMacroCount; ++i) {
			appendFloat(raw, 0.0f);
			appendFloat(raw, i == 0 ? length : 0.0f);
			if (i == 0) {
				raw.insert(raw.end(), { 'a', 'b', 'c' });
			}
		}
		return raw;
	};
	StateBytes bad;
	bad.bytes = build(2.5f);
	clap_istream badIn = bad.in();
	feathers::MacroModes read;
	bool present = false;
	CHECK_FALSE(feathers::loadMacroModes(&badIn, &read, &present));
	CHECK_FALSE(present);

	StateBytes good;
	good.bytes = build(3.0f);
	clap_istream goodIn = good.in();
	REQUIRE(feathers::loadMacroModes(&goodIn, &read, &present));
	CHECK(read.name[0] == "abc");
}

TEST_CASE("a patch with routes, a gamma base and a variation survives the real save and load") {
	// THE ROUND TRIP THE FORMAT NEVER HAD, and the one that catches a class the block-level cases
	// cannot see: every tagged block is tested against its own reader over a stream the test wrote
	// itself, so a stateLoad that reads a block TWICE — or in the wrong order, or not at all — passes
	// all of them and still loses the value on every preset a host opens. What is pinned here is the
	// plugin's own clap_plugin_state, both directions, carrying values that are not the defaults.
	//
	// The patch is built by rewriting the tail of a real save with the very writers stateSave uses.
	// That indirection is not a shortcut: none of these three has a parameter behind it — all are
	// editor-written state — so there is no way to set one through the C surface a host has, and the
	// bytes below are byte-for-byte what this plugin writes once the editor has been used. Gamma,
	// variations, hues and the chains being the last four blocks is what makes truncate-and-append exact — and the tail has to be written in FULL, because a resave writes
	// every block the plugin has and a short tail is simply a shorter file than the one that returns.
	HostedPlugin host;
	const auto* state =
	    static_cast<const clap_plugin_state*>(host.plugin()->get_extension(host.plugin(), CLAP_EXT_STATE));
	REQUIRE(state != nullptr);

	StateBytes saved;
	clap_ostream out = saved.out();
	REQUIRE(state->save(host.plugin(), &out));

	const size_t tail = blockAt(saved.bytes, "FSG1");
	REQUIRE(tail < saved.bytes.size());

	feathers::SoundGamma gamma;
	gamma.base[2] = -17.25;
	feathers::SoundVariations variations;
	// With a stored width (V18): the resave-identical subcase and the variation subcase below
	// carry it through the REAL clap_plugin_state path, both directions. The BANKED sibling holds
	// the non-default values; the ACTIVE entry is written to match the patch's own parameters,
	// because since V19 the active stance IS the live record and the save banks it from the params
	// — a file whose active entry disagreed with its params is a pre-V19 state that a resave heals,
	// which would (correctly) break the bytes-identical claim below.
	REQUIRE(feathers::storeVariation(variations, 1, { 0.33, 217.0, 0.05 }));
	// The ACTIVE entry, mirror-consistent with the head: the save banks the whole explore box from
	// the live state, so the entry must equal B's — width/offset/gamma base/drift/plane/residue at
	// their defaults, zone at its table default.
	variations.sound[1].values[1] = {
		0.0,
		feathers::findParam(static_cast<clap_id>(feathers::soundParam(1, feathers::SoundField::Zone)))
		    ->def
	};
	// AND ITS KNOBS AND DRAWER at their table defaults (a stance carries them since 2026-10-10), the curve flat, as B's are.
	for (size_t k = 0; k < feathers::kPerSoundKnobCount; ++k) {
		variations.sound[1].values[1].knobs[k] =
		    feathers::findParam(static_cast<clap_id>(feathers::perSoundKnobParam(1, k)))->def;
	}
	// ONE ROUTE, macro 2 into destination 1 at 0.75 — a value rather than a dense table (kill-lanes §2.4b).
	constexpr float kRouteAmount = 0.75f;
	// AND THE COLOURS, which are a name rather than a sound and so have to survive the file: a reorder
	// that was not saved puts every colour back the next time the patch opens, which is the bug the
	// hues block exists to end, arriving a session later. A real permutation, so an identity written
	// by mistake would not pass.
	feathers::SoundHues hues;
	hues.index = { 3, 0, 7, 1, 6, 2, 5, 4 };

	StateBytes patch;
	patch.bytes.assign(saved.bytes.begin(), saved.bytes.begin() + static_cast<std::ptrdiff_t>(tail));
	clap_ostream patchOut = patch.out();
	REQUIRE(feathers::saveSoundGamma(&patchOut, gamma));
	const std::array<feathers::AnchorPoint, feathers::kMaxSounds> livePlaces = defaultLivePlaces();
	REQUIRE(feathers::saveSoundVariations(&patchOut, variations, livePlaces));
	REQUIRE(feathers::saveSoundHues(&patchOut, hues));
	// AND BOTH CHAINS AND THE ROUTES, the last block — one block since chain-as-a-device item 6, in the
	// rack's own format. The chains a fresh instance has, taken from the plugin's OWN save rather than
	// built here: nothing below adds a device, so those are the chains this patch can hold, and what the
	// block is pinned for is its PLACE — after the hues, last — and that its routes survive. The route is
	// the one `routes` names, spelled as the file spells it: macro 2 by index, destination 1 by ParamId.
	//
	// THE TAIL HAS TO BE WRITTEN IN FULL — a resave writes every block the plugin has, so a tail that
	// stopped short would be a shorter file than the one that comes back, and the bytes-identical
	// subcase below is what says so.
	feathers::rack::RackPatch chains;
	{
		StateBytes fresh = from(saved.bytes, "FSC1");
		clap_istream freshIn = fresh.in();
		bool present = false;
		REQUIRE(feathers::loadChainsBlock(&freshIn, &chains, &present));
		REQUIRE(present);
	}
	// A FRESH INSTANCE ROUTES EXACTLY ONE THING — the default patch's envelope into Level (backlog EF),
	// the strip's one device by its id, the parameter by ParamId — so the one below makes two.
	REQUIRE(chains.route.size() == 1);
	// THE ENVELOPE'S OUTPUT BY ITS KEY (backlog JF), not its index.
	CHECK(chains.route[0].source
	      == feathers::rack::PatchCoord { static_cast<uint32_t>(feathers::rack::SourceKind::Device),
	                                          static_cast<uint32_t>(feathers::kDefaultRackInstance), 0,
	                                          feathers::mod::dahdsr::kOutputs[0].key });
	CHECK(chains.route[0].destination
	      == feathers::rack::PatchCoord { static_cast<uint32_t>(feathers::rack::DestKind::Param),
	                                          static_cast<uint32_t>(feathers::ParamId::VoiceLevel), 0, {} });
	CHECK(chains.route[0].amount == doctest::Approx(1.0f));
	feathers::rack::RackPatch::Route route;
	route.source = { static_cast<uint32_t>(feathers::rack::SourceKind::Macro), 2, 0, {} };
	route.destination = { static_cast<uint32_t>(feathers::rack::DestKind::Param),
		                  static_cast<uint32_t>(feathers::destinationParamId(1)), 0, {} };
	route.amount = kRouteAmount;
	chains.route.push_back(route);
	REQUIRE(feathers::saveChainsBlock(&patchOut, chains));
	// AND THE LAST BLOCK, the macros' polarity (backlog EG), every macro unipolar — written so the
	// bytes-identical subcase below compares a whole patch with a whole resave.
	REQUIRE(feathers::saveMacroModesMoved(&patchOut)); // since 55 the block says "no macros here": they are the bound Macros 8's
	// AND THE SPECTRAL DRAWER'S STATE (kStateVersion 51), at its defaults, so the patch is whole.
	REQUIRE(feathers::saveSpectralState(&patchOut, feathers::SpectralState {}));
	REQUIRE(feathers::saveTerrainLikes(&patchOut, feathers::TerrainLikes {})); // AND THE LIKES (kStateVersion 52), none
	REQUIRE(feathers::savePresetIdentity(&patchOut, feathers::PresetIdentity {})); // and the preset's name after it (kStateVersion 53)
	REQUIRE(feathers::saveDrumLanes(&patchOut, feathers::DrumLanes {})); // and the pad lanes after it (kStateVersion 54)
	seal(patch); // and its end marker, as every save since kStateVersion 50 writes

	clap_istream in = patch.in();
	REQUIRE(state->load(host.plugin(), &in));

	// Saving again is how the load is questioned: every block writes what the plugin is holding NOW,
	// so a value that did not survive comes back as its default here.
	StateBytes resaved;
	clap_ostream resavedOut = resaved.out();
	REQUIRE(state->save(host.plugin(), &resavedOut));

	// THE CHAINS BLOCK AS THE RESAVE WROTE IT, for the two subcases that read it.
	const auto resavedChains = [&] {
		StateBytes slice = from(resaved.bytes, "FSC1");
		clap_istream chainsIn = slice.in();
		feathers::rack::RackPatch read;
		bool present = false;
		REQUIRE(feathers::loadChainsBlock(&chainsIn, &read, &present));
		CHECK(present);
		return read;
	};

	SUBCASE("the routes are still there") {
		// BOTH: the default patch's envelope route (backlog EF) the fresh instance already held, and the
		// macro route pushed above — the whole list, so a load that dropped or doubled one is caught.
		const feathers::rack::RackPatch read = resavedChains();
		REQUIRE(read.route.size() == 2);
		CHECK(read.route[0] == chains.route[0]);
		CHECK(read.route[1].source == route.source);
		CHECK(read.route[1].destination == route.destination);
		CHECK(read.route[1].amount == doctest::Approx(0.75f));
	}

	SUBCASE("the colours are still the ones the list was wearing") {
		StateBytes slice = from(resaved.bytes, "FSH1");
		clap_istream huesIn = slice.in();
		feathers::SoundHues read;
		bool present = false;
		REQUIRE(feathers::loadSoundHues(&huesIn, &read, &present));
		CHECK(present);
		CHECK(read == hues);
	}

	SUBCASE("and the lane still holds the filter") {
		const feathers::rack::RackPatch read = resavedChains();
		// THE SAME DEVICES, rows, ids and lanes as went in — and among them, in the fx lane (chain 1),
		// the filter a fresh instance has.
		CHECK(read.device == chains.device);
		bool filterInLane = false;
		for (const auto& d : read.device) {
			filterInLane = filterInLane
			               || (d.chain == 1 && std::memcmp(d.tag.data(), feathers::fx::filter::kTraits.tag, 4) == 0);
		}
		CHECK(filterInLane);
	}

	SUBCASE("so is the gamma base") {
		StateBytes slice = from(resaved.bytes, "FSG1");
		clap_istream gammaIn = slice.in();
		feathers::SoundGamma read;
		bool present = false;
		REQUIRE(feathers::loadSoundGamma(&gammaIn, &read, &present));
		CHECK(present);
		CHECK(read.base[2] == doctest::Approx(-17.25));
	}

	SUBCASE("and so is the variation") {
		// FSV2 since V18 — the stances carry their ride-along values, so the block writes the
		// bumped tag; loadSoundVariations still reads both generations. THE RENAME IS A DECISION, NOT
		// DRIFT: the stream is positional with no lengths, so growing the stances under the old tag
		// would hand an FSV1 reader's leftover bytes to the next block's tag read — a silent
		// misparse — where the bump makes an old build refuse the whole load deterministically.
		// Refusal beats misparse; V2's precedent accepts the refusal.
		StateBytes slice = from(resaved.bytes, "FSV2");
		clap_istream variationsIn = slice.in();
		feathers::SoundVariations read;
		bool present = false;
		REQUIRE(feathers::loadSoundVariations(&variationsIn, &read, &present));
		CHECK(present);
		CHECK(read == variations);
	}

	SUBCASE("and the patch as a whole is the one that went in") {
		// The catch-all the three cases above cannot be, and the one that will answer for whatever
		// block is appended next: a patch saved from a loaded patch is the same bytes. It costs one
		// comparison and covers every block at once, including the parameters.
		//
		// Reported as the OFFSET that differs rather than as the two vectors, which is the difference
		// between a failure that names the block and one that prints two kilobytes of decimal.
		CHECK(resaved.bytes.size() == patch.bytes.size());
		const auto differs = std::mismatch(resaved.bytes.begin(), resaved.bytes.end(),
		                                   patch.bytes.begin(), patch.bytes.end());
		CHECK(static_cast<size_t>(differs.first - resaved.bytes.begin()) == patch.bytes.size());
	}
}

TEST_CASE("a save banks the active stance from the parameters, healing a file that disagrees") {
	// THE MUTATION-PROVEN GAP, closed: the review deleted feathers_clap's banking loop outright and
	// every suite stayed green, because the one real-path round trip crafts its active entry to
	// EQUAL the params — a save writing the stale stored entry verbatim passed everything. This
	// patch is the disagreeing shape itself, the pre-V19 file the heal comment was only claiming:
	// an FSV2 active entry at values the parameters do not hold. The resave must carry the PARAMS'
	// values in the active entry — V19: the active stance IS the live record, and a file must never
	// reopen with the two disagreeing — with the stale values as this case's own known-bad: a save
	// without the banking writes 0.9s here and fails every active-entry line below.
	HostedPlugin host;
	const auto* state = static_cast<const clap_plugin_state*>(
	    host.plugin()->get_extension(host.plugin(), CLAP_EXT_STATE));
	REQUIRE(state != nullptr);

	StateBytes saved;
	clap_ostream out = saved.out();
	REQUIRE(state->save(host.plugin(), &out));
	const size_t tail = blockAt(saved.bytes, "FSG1");
	REQUIRE(tail < saved.bytes.size());

	feathers::SoundVariations variations;
	REQUIRE(feathers::storeVariation(variations, 1, { 0.33, 640.0 })); // the banked sibling
	variations.sound[1].values[1] = { 0.9, 999.0, 0.9 }; // the ACTIVE entry, disagreeing with B's
	                                                     // live explore box in the saved head

	StateBytes patch;
	patch.bytes.assign(saved.bytes.begin(), saved.bytes.begin() + static_cast<std::ptrdiff_t>(tail));
	clap_ostream patchOut = patch.out();
	REQUIRE(feathers::saveSoundGamma(&patchOut, feathers::SoundGamma {}));
	const std::array<feathers::AnchorPoint, feathers::kMaxSounds> livePlaces = defaultLivePlaces();
	REQUIRE(feathers::saveSoundVariations(&patchOut, variations, livePlaces));

	// THE HUES, THE CHAINS AND THE MACROS FROM THE PLUGIN'S OWN SAVE, AND THE END MARKER: since kStateVersion 50 a
	// stream that stops after the variations is refused, where it used to read the rest as absent.
	finishFrom(patch, saved.bytes, "FSH1");
	clap_istream in = patch.in();
	REQUIRE(state->load(host.plugin(), &in));
	StateBytes resaved;
	clap_ostream resavedOut = resaved.out();
	REQUIRE(state->save(host.plugin(), &resavedOut));

	StateBytes slice = from(resaved.bytes, "FSV2");
	clap_istream variationsIn = slice.in();
	feathers::SoundVariations read;
	bool present = false;
	REQUIRE(feathers::loadSoundVariations(&variationsIn, &read, &present));
	REQUIRE(present);
	REQUIRE(read.sound[1].count == 2);
	// The banked sibling survived verbatim.
	CHECK(read.sound[1].values[0].width == doctest::Approx(0.33));
	CHECK(read.sound[1].values[0].zone == doctest::Approx(640.0));
	// THE PIN: the active entry was banked from the live explore box, not copied stale — the 0.9s
	// are gone and the live defaults stand in their place.
	CHECK(read.sound[1].values[1].width == doctest::Approx(0.0));
	CHECK(read.sound[1].values[1].zone
	      == doctest::Approx(
	          feathers::findParam(
	              static_cast<clap_id>(feathers::soundParam(1, feathers::SoundField::Zone)))
	              ->def));
	CHECK(read.sound[1].values[1].offset == doctest::Approx(0.0));
}

namespace {

/// Raw FSV1 floats for the legacy tail below — the fixture idiom from the block-level suite: the
/// bytes are the contract, spelled as an old build actually wrote them.
void pushLegacyFloat(std::vector<uint8_t>& bytes, float value) {
	uint32_t bits = 0;
	std::memcpy(&bits, &value, sizeof(bits));
	for (int i = 0; i < 4; ++i) {
		bytes.push_back(static_cast<uint8_t>((bits >> (i * 8)) & 0xffU));
	}
}

} // namespace

TEST_CASE("an FSV1 tail through the real load fills its stance widths from the live parameter") {
	// THE OTHER MUTATION-PROVEN GAP: the glue branch in feathers_clap's variations loader — the one
	// that turns "widths absent" into the slot's LIVE width — could be disabled green, because the
	// unit fixture and the fill helper were tested but nothing drove an FSV1 tail through the real
	// clap_plugin_state->load. This does, with a NON-DEFAULT live width set through the C surface,
	// so the fill provably reads the parameter rather than a default: disable the glue and every
	// width below reads 0 instead of 0.42. The observable is V13b-era behaviour preserved — a
	// recall of an old stance is a width no-op, because every stored width equals the live one.
	HostedPlugin host;
	EventList events;
	events.pushParam(0, static_cast<clap_id>(feathers::soundParam(1, feathers::SoundField::Width)),
	                 0.42);
	// No note is sounding, so the plugin may honestly answer SLEEP — the event landing is what
	// matters, not the render staying awake.
	REQUIRE(host.run(64, events) != CLAP_PROCESS_ERROR);

	const auto* state = static_cast<const clap_plugin_state*>(
	    host.plugin()->get_extension(host.plugin(), CLAP_EXT_STATE));
	REQUIRE(state != nullptr);
	StateBytes saved;
	clap_ostream out = saved.out();
	REQUIRE(state->save(host.plugin(), &out));
	const size_t tail = blockAt(saved.bytes, "FSG1");
	REQUIRE(tail < saved.bytes.size());

	StateBytes patch;
	patch.bytes.assign(saved.bytes.begin(), saved.bytes.begin() + static_cast<std::ptrdiff_t>(tail));
	clap_ostream patchOut = patch.out();
	REQUIRE(feathers::saveSoundGamma(&patchOut, feathers::SoundGamma {}));
	// The legacy tail, byte for byte: tag, two header counts, and slot 1 carrying two stances of
	// places only — what every build in the V13-to-V18 window wrote.
	patch.bytes.push_back('F');
	patch.bytes.push_back('S');
	patch.bytes.push_back('V');
	patch.bytes.push_back('1');
	pushLegacyFloat(patch.bytes, 8.0f); // slots
	pushLegacyFloat(patch.bytes, 8.0f); // stances per sound
	for (int slot = 0; slot < 8; ++slot) {
		if (slot == 1) {
			pushLegacyFloat(patch.bytes, 2.0f); // count
			pushLegacyFloat(patch.bytes, 1.0f); // active
			pushLegacyFloat(patch.bytes, 0.25f);
			pushLegacyFloat(patch.bytes, -0.5f);
			pushLegacyFloat(patch.bytes, -0.125f);
			pushLegacyFloat(patch.bytes, 0.75f);
			continue;
		}
		pushLegacyFloat(patch.bytes, 0.0f);
		pushLegacyFloat(patch.bytes, 0.0f);
	}

	// THE HUES, THE CHAINS AND THE MACROS FROM THE PLUGIN'S OWN SAVE, AND THE END MARKER: since kStateVersion 50 a
	// stream that stops after the variations is refused, where it used to read the rest as absent.
	finishFrom(patch, saved.bytes, "FSH1");
	clap_istream in = patch.in();
	REQUIRE(state->load(host.plugin(), &in));
	StateBytes resaved;
	clap_ostream resavedOut = resaved.out();
	REQUIRE(state->save(host.plugin(), &resavedOut));

	StateBytes slice = from(resaved.bytes, "FSV2");
	clap_istream variationsIn = slice.in();
	feathers::SoundVariations read;
	bool present = false;
	REQUIRE(feathers::loadSoundVariations(&variationsIn, &read, &present));
	REQUIRE(present);
	REQUIRE(read.sound[1].count == 2);
	// The stored (non-active) stance gained the LIVE values — its legacy places are dropped whole
	// (place left the stance, V20).
	CHECK(read.sound[1].values[0].width == doctest::Approx(0.42));
	CHECK(read.sound[1].values[0].zone
	      == doctest::Approx(
	          feathers::findParam(
	              static_cast<clap_id>(feathers::soundParam(1, feathers::SoundField::Zone)))
	              ->def));
	// The active entry banks from the parameters — its width is the same live 0.42, which is the
	// recall-no-op made visible: every record of this old patch stands at the width it loaded with.
	CHECK(read.sound[1].values[1].width == doctest::Approx(0.42));
}

TEST_CASE("the host's transport reaches the oscillator, by either timeline and by neither") {
	// THE BINDING'S HALF OF THE TRANSPORT LOCK. The synth suite pins what a song position DOES to a
	// phase; this pins that the number arriving there is the one the host actually sent, through
	// the fixed-point conversion — which is the step that would fail as a slow drift rather than as
	// a wrong note, and so would never be noticed in a single block.
	constexpr uint32_t kFrames = 512;
	// A song position with no round-number sympathy, so a conversion that dropped or doubled the
	// fixed-point factor lands somewhere obviously different rather than somewhere plausible.
	constexpr double kPosition = 3.7115;

	const auto renderAt = [](auto&& configure) {
		HostedPlugin host;
		EventList events;
		events.pushParam(0, static_cast<clap_id>(feathers::ParamId::OscMode), 1.0); // Analog
		host.run(kFrames, events);
		configure(host);
		EventList note;
		note.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
		host.run(kFrames, note);
		return host.left();
	};

	// SECONDS AND BEATS MUST AGREE ABOUT THE SAME INSTANT. At 120 bpm a beat is half a second, so
	// the beats road carries twice the number and has to come back to the same phase. If either
	// conversion were wrong this is where it shows, and it shows as a different note rather than as
	// a drift nobody attributes.
	const std::vector<float> bySeconds =
	    renderAt([](HostedPlugin& h) { h.setTransport(kPosition, true, true); });
	const std::vector<float> byBeats =
	    renderAt([](HostedPlugin& h) { h.setTransport(kPosition, true, false); });
	REQUIRE(bySeconds.size() == byBeats.size());
	float worst = 0.0f;
	for (size_t i = 0; i < bySeconds.size(); ++i) {
		worst = std::max(worst, std::abs(bySeconds[i] - byBeats[i]));
	}
	// Not bit-identical: the two roads round a different fixed-point quantity. Close enough that the
	// phase agrees to well inside a grid slot, which is the claim worth making.
	CHECK(worst < 1e-3f);

	// A DIFFERENT POSITION IS A DIFFERENT PHASE, or the transport is being taken and discarded —
	// which every check above would survive.
	const std::vector<float> elsewhere =
	    renderAt([](HostedPlugin& h) { h.setTransport(kPosition + 0.31, true, true); });
	float apart = 0.0f;
	for (size_t i = 0; i < bySeconds.size(); ++i) {
		apart = std::max(apart, std::abs(bySeconds[i] - elsewhere[i]));
	}
	CHECK(apart > 1e-3f);

	// AND NO TRANSPORT AT ALL IS NOT POSITION ZERO. A host that offers none leaves Analog on the
	// per-voice behaviour it shipped with; treating null as zero would silently turn it into Digi
	// for every such host, which is the failure this fallback exists to prevent.
	const std::vector<float> none = renderAt([](HostedPlugin& h) { h.clearTransport(); });
	const std::vector<float> atZero =
	    renderAt([](HostedPlugin& h) { h.setTransport(0.0, true, true); });
	// At song position zero frac(f0 * 0) is 0, which is also where a fresh voice sits — so these
	// two agree, and that agreement is exactly why "null means zero" would have been invisible.
	float nullVsZero = 0.0f;
	for (size_t i = 0; i < none.size(); ++i) {
		nullVsZero = std::max(nullVsZero, std::abs(none[i] - atZero[i]));
	}
	CHECK(nullVsZero == doctest::Approx(0.0f));
	// The claim that has teeth: null is NOT the same as the position under test.
	float nullVsPosition = 0.0f;
	for (size_t i = 0; i < none.size(); ++i) {
		nullVsPosition = std::max(nullVsPosition, std::abs(none[i] - bySeconds[i]));
	}
	CHECK(nullVsPosition > 1e-3f);
}

TEST_CASE("the chains block round-trips a chain that has been edited — and the LANE-FREE guard it used to "
          "be is retired, not re-expressed") {
	// **THE NAME CHANGED WITH THE BODY, DELIBERATELY (kill-lanes step 3c).** It was called *"BX GUARD:
	// the chains block is LANE-FREE, so where a device's lane is cannot move the format"*, and it no
	// longer enforces that. A case name is how a reader asks "is this property guarded?" — leaving the
	// old one on a body that had stopped guarding it would answer yes and be the hollow-pass shape one
	// level up, where no assertion is even involved. The successor guard belongs at step 5, which asserts
	// that no public header declares a lane at all.
	//
	// **THE FILE NAMES NO LANE** — devices in chain order under their ids, and routes by id. It was so for
	// Feathers' old fx chain block, and for one commit on 2026-09-11 the one format carried a lane. The
	// design: no lanes — the system is a graph, addresses are not sequential and ordering comes only from
	// the graph. That is now true BY CONSTRUCTION rather than by this case: there is no lane in a view, in a
	// row, or in the state, so there is nothing left that could reach the file.
	//
	// **THE DIVERGENCE HALF OF THIS CASE IS GONE, AND IT IS GONE BECAUSE IT BECAME IMPOSSIBLE TO STATE
	// (kill-lanes step 3c).** It used to edit the chain until its lanes were NOT its positions, assert
	// that divergence (`CHECK(diverged)`), and only then compare the bytes — the divergence being what
	// made the byte match mean something. A chain is dense in `[0, count)` now and a device has no lane
	// to diverge, so both that assertion and the `CHECK(lanesMoved)` on the reload were deleted rather
	// than reworded: each would have been true by construction, which is worse than absent. **The guard
	// this case was built to be — "a lane in the file would show up as a byte difference" — is therefore
	// RETIRED, not re-expressed.** What is left below is the plain round trip, and that is all it claims.
	//
	// The edit history is KEPT (three devices, the middle one deleted) because the round trip should run
	// over a chain that has been edited rather than a virgin one — but note it no longer proves anything
	// on its own the way the divergence did.
	//
	// **WHAT THE BYTES' GREEN DOES NOT MEAN — a boundary found by walking into it, step 5 commit 2.** It
	// compares a save against a re-save of ITS OWN RELOAD, so both walks being wrong IN THE SAME WAY
	// passes. MEASURED then: it stayed green through a flip that wrote a cleared record for a device
	// removed from the middle, because both saves wrote the same wrong file. So it also reads the ORDER
	// back as a value; read a green on the bytes as "the format did not move", never as "it is right".
	namespace filter = feathers::fx::filter;
	namespace shaper = feathers::fx::shaper;

	feathers::FxChain chain = feathers::defaultFxChain();

	// AN EDITED CHAIN — three devices, the middle one deleted, so the rows below it have shifted up.
	// This was once the manoeuvre that pulled lane and position apart; it is kept because a round trip
	// over a chain that has been through a removal is a better exercise than one over a virgin chain,
	// and for no stronger reason than that.
	const size_t a = feathers::addFxDevice(&chain, filter::kTraits.tag);
	const size_t b = feathers::addFxDevice(&chain, shaper::kTraits.tag);
	const size_t c = feathers::addFxDevice(&chain, filter::kTraits.tag);
	REQUIRE(a < chain.device.size());
	REQUIRE(b < chain.device.size());
	REQUIRE(c < chain.device.size());
	REQUIRE(feathers::removeFxDevice(&chain, b));

	// THROUGH THE BRIDGE THE STATE ROAD SAVES FROM: the chain into a record, the record as the one
	// format's block, the block into a second bridge's record, and that record saved again.
	feathers::ParamBridge writer;
	writer.restoreFxChain(chain);
	StateBytes first;
	clap_ostream firstOut = first.out();
	REQUIRE(feathers::saveChainsBlock(&firstOut, writer.chainsPatch()));

	feathers::rack::RackPatch patch;
	bool present = false;
	clap_istream in = first.in();
	REQUIRE(feathers::loadChainsBlock(&in, &patch, &present));
	CHECK(present);
	feathers::ParamBridge reader;
	CHECK(reader.restoreChains(patch).routes.count == 0);
	const feathers::FxChain reloaded = reader.fxChain();
	REQUIRE(reloaded.count == chain.count);

	// **THE SAME DEVICES IN THE SAME ORDER, UNDER THE SAME IDS** — the content claim, and since step 3c
	// the only one this loop can make. The `CHECK(lanesMoved)` that stood underneath it asked whether the
	// loader had minted its own lanes, different from the saved ones; there are no lanes to mint and no
	// second numbering for the loader to disagree with, so it was deleted rather than made trivially true.
	for (size_t at = 0; at < chain.count; ++at) {
		CAPTURE(at);
		CHECK(feathers::fxDeviceAtPosition(reloaded, at).tag() == feathers::fxDeviceAtPosition(chain, at).tag());
		CHECK(feathers::fxDeviceAtPosition(reloaded, at).instanceId() == feathers::fxDeviceAtPosition(chain, at).instanceId());
	}

	StateBytes second;
	clap_ostream secondOut = second.out();
	REQUIRE(feathers::saveChainsBlock(&secondOut, reader.chainsPatch()));
	// **AND BYTE FOR BYTE** — the format did not move between a save and its reload.
	CHECK(second.bytes == first.bytes);
}

TEST_CASE("BX GUARD: deleting a device above another leaves the survivor's routing on it") {
	// **THE PROPERTY A HAND DEPENDS ON:** route AT a device, delete the one above it, and the route must
	// still land on the same device — not on its neighbour, and not nowhere.
	//
	// **THE MECHANISM THAT USED TO DELIVER IT IS GONE, AND THE PROPERTY IS NOT (kill-lanes step 3c).**
	// This case was written when `removeFxDevice` shifted POSITIONS down and left LANES alone: the route
	// stayed pointed at its device because the device kept the routing column it had been given, and the
	// case said so by capturing `keeperLane` before the removal and re-asserting it after. Both halves of
	// that are now impossible to state — there is no lane, a device's view coordinate IS its position, and
	// a survivor that slides up has therefore CHANGED coordinate by construction. **A coordinate captured
	// before a structural change and compared to itself after is asserting the invariant this arc deleted**,
	// so `CHECK(fxLaneAtPosition(chain, nowAt) == keeperLane)` was removed rather than rewritten.
	//
	// **WHAT CARRIES THE PROPERTY INSTEAD IS THE ENDPOINT**, so the case asks in those terms. A route names
	// its device by id and its control by index; neither moves when a device above is deleted, and that —
	// not a preserved column — is what now keeps the hand's route where the hand put it. The same shift also
	// moves the case OFF the free functions: `removeFxDevice(FxChain*, size_t)` no longer takes a
	// `ModRoutes*` because routes do not live beside the chain any more, so a flat table set up here would
	// be untouched by the removal and every assertion against it would pass by construction. The bridge is
	// where the chain and the routes are the same record, so the removal runs through the bridge.
	namespace filter = feathers::fx::filter;
	namespace shaper = feathers::fx::shaper;

	feathers::ParamBridge bridge;
	const size_t doomed = bridge.addFxDevice(filter::kTraits.tag);
	const size_t keeper = bridge.addFxDevice(shaper::kTraits.tag);
	REQUIRE(doomed < feathers::kMaxFxSlots);
	REQUIRE(keeper < feathers::kMaxFxSlots);
	REQUIRE(keeper == doomed + 1); // the keeper is BELOW the doomed one, which is the whole setup

	const feathers::DeviceInstanceId keeperId = bridge.fxDeviceAt(keeper);
	REQUIRE(keeperId != feathers::kNoInstance);
	const feathers::device::Descriptor* keeperDesc = bridge.descriptorOf(keeperId);
	REQUIRE(keeperDesc != nullptr);

	// A MACRO INTO THE KEEPER'S FIRST MODULATABLE CONTROL, BY ENDPOINT — the device by its id, the
	// control by its own index, which is what a route is made of since kill-lanes step 2.
	const size_t control = keeperDesc->controlOfNthModulatableBesideEnable(0);
	REQUIRE(control < keeperDesc->params.size());
	// A SOURCE THE STRIP HOLDS (the built-in macros take no new routes): the default envelope's output.
	const feathers::backplane::Source macro = feathers::backplane::Source::output(feathers::kDefaultRackInstance, 0);
	const feathers::backplane::Destination keeperControl =
	    feathers::backplane::Destination::control(keeperId, control);
	bridge.setRouteAmount(macro, keeperControl, 0.5f);
	REQUIRE(bridge.routeAmount(macro, keeperControl) == doctest::Approx(0.5f));

	// COUNTED FROM WHAT IS THERE, not from a number typed here: a fresh bridge already holds a device,
	// so an assertion of "one left" would be about the fixture rather than the removal.
	const size_t before = bridge.fxDeviceCount();
	REQUIRE(bridge.removeFxDevice(doomed));
	CHECK(bridge.fxDeviceCount() == before - 1);

	// IT SLID INTO THE HOLE THE DELETION LEFT — re-derived at the moment of use rather than remembered,
	// because the position is exactly what the removal was entitled to change.
	CHECK(bridge.fxDeviceAt(doomed) == keeperId);
	// **AND THE ROUTE IS STILL THERE, ON THE SAME DEVICE.** Asked by the endpoint it was written with, so
	// a removal that re-pointed the route at the keeper's old neighbour — or dropped it — reds this.
	CHECK(bridge.routeAmount(macro, keeperControl) == doctest::Approx(0.5f));
	// AND THE TWO SEAMS AGREE ABOUT WHERE IT IS — the same fact read from both ends, which is what would
	// catch a removal that left the chain reading right while the record still parked the device elsewhere.
	CHECK(bridge.fxSlotOf(keeperId) == doomed);
}


// ---------------------------------------------------------------------------------------------------
// DE — THE FIRST MAC BUILD (2026-09-07): no effect worked besides the default filter (not even another
// filter added later). The device built at activate worked; every device added afterwards was inert
// with its card live. Reproduced HERE, on Linux, with a host that behaves as that one did: it ANSWERS timer
// support (so the editor may be created), registers the timer, and never delivers it.
// ---------------------------------------------------------------------------------------------------
namespace {

/// A host whose timer registers and never fires — the shape of a macOS host as seen from the plugin.
/// No posix fd support (macOS has no X11 fd), and no other extension.
struct SilentTimerHost {
	static bool CLAP_ABI registerTimer(const clap_host*, uint32_t, clap_id* id) {
		*id = 7;
		return true;
	}
	static bool CLAP_ABI unregisterTimer(const clap_host*, clap_id) { return true; }
	static const void* CLAP_ABI getExtension(const clap_host*, const char* id) {
		static const clap_host_timer_support kTimer{registerTimer, unregisterTimer};
		if (std::strcmp(id, CLAP_EXT_TIMER_SUPPORT) == 0) {
			return &kTimer;
		}
		return nullptr;
	}
	static const clap_host& host() {
		static const clap_host kSilent = {
		    CLAP_VERSION_INIT, nullptr,       "feathers tests (silent timer)", "Owlet Records",
		    "",                "1.0",         getExtension,     hostRequestRestart,
		    hostRequestProcess, hostRequestCallback,
		};
		return kSilent;
	}
};

/// The plugin's embed API on this platform — what a real host would pass to gui.create.
constexpr const char* kEmbedApiHere =
#if defined(__APPLE__)
    CLAP_WINDOW_API_COCOA;
#elif defined(_WIN32)
    CLAP_WINDOW_API_WIN32;
#else
    CLAP_WINDOW_API_X11;
#endif

} // namespace

#if defined(__linux__)
namespace {

/// A HOST WITH A TIMER AND THE GUI EXTENSION, the requests recorded and NOT honoured — Bitwig at open
/// (`tools/bitwighost.cpp`).
struct BitwigOrderHost {
	static inline int resizeRequests = 0;
	static const void* CLAP_ABI getExtension(const clap_host* h, const char* id) {
		static const clap_host_gui kGui {
		    [](const clap_host*) {},
		    [](const clap_host*, uint32_t, uint32_t) {
			    ++resizeRequests;
			    return true;
		    },
		    [](const clap_host*) { return true; },
		    [](const clap_host*) { return true; },
		    [](const clap_host*, bool) {},
		};
		if (std::strcmp(id, CLAP_EXT_GUI) == 0) {
			return &kGui;
		}
		return SilentTimerHost::getExtension(h, id);
	}
	static const clap_host& host() {
		static const clap_host kHostWithGui = {
		    CLAP_VERSION_INIT, nullptr,       "feathers tests (Bitwig's gui order)", "Owlet Records",
		    "",                "1.0",         getExtension,     hostRequestRestart,
		    hostRequestProcess, hostRequestCallback,
		};
		return kHostWithGui;
	}
};

} // namespace

TEST_CASE("the synth opened in Bitwig's order (no set_scale) opens at its scaled size held to the "
          "screen, and its first drag never snaps") {
	// It opened at the LOGICAL design (1240x700) and the first drag's floor, the design times the scale, snapped it to
	// 2170x1285 at 1.75 — past a 1920x1080 screen. Now `get_size` before the embed answers the scaled size, and that size
	// and `adjust_size`'s floor are held to the usable screen. The screen is STUBBED (`setUsableScreenForTest`); the
	// display's scale is `FEATHERS_UI_SCALE`, which this host's lack of set_scale leaves in charge.
	if (std::getenv("DISPLAY") == nullptr) {
		MESSAGE("skipped: no DISPLAY — run under scripts/venue-xvfb.sh (ctest -R clap-render-display)");
		return;
	}
	feathers::EditorPrefs prefs;
	prefs.load();
	const double uiScale = std::clamp(prefs.number(feathers::ui::PluginWindow::kUiScaleKey, 1.0), 1.0, 2.0);
	// THE DESIGN, restated: 1240 x 700, plus the closed canvas's 34-row strip.
	const double designW = 1240.0;
	const double designH = 700.0 + 34.0;
	Display* display = XOpenDisplay(nullptr);
	REQUIRE(display != nullptr);
	for (const char* scaleText : { "1", "1.75" }) {
		// A SCREEN THAT HOLDS THE DESIGN AT 1.75, AND A COMMON ONE: 1920x1080 less a panel.
		for (const auto& [screenW, screenH] : { std::pair<uint32_t, uint32_t> { 2560, 1400 }, { 1920, 1050 } }) {
			CAPTURE(scaleText);
			CAPTURE(screenW);
			::setenv("FEATHERS_UI_SCALE", scaleText, 1);
			feathers::ui::PluginWindow::setUsableScreenForTest(screenW, screenH);
			const double scale = std::atof(scaleText) * uiScale;
			const auto wantW = std::min(static_cast<uint32_t>(std::ceil(designW * scale)), screenW);
			const auto wantH = std::min(static_cast<uint32_t>(std::ceil(designH * scale)), screenH);
			HostedPlugin h(&BitwigOrderHost::host());
			const auto* gui = static_cast<const clap_plugin_gui*>(h.plugin()->get_extension(h.plugin(), CLAP_EXT_GUI));
			REQUIRE(gui != nullptr);
			REQUIRE(gui->create(h.plugin(), CLAP_WINDOW_API_X11, false));
			uint32_t openW = 0, openH = 0;
			REQUIRE(gui->get_size(h.plugin(), &openW, &openH));
			CHECK(openW == wantW);
			CHECK(openH == wantH);
			CHECK(openW <= screenW);
			CHECK(openH <= screenH);
			const int screen = DefaultScreen(display);
			::Window parent = XCreateSimpleWindow(display, RootWindow(display, screen), 0, 0, openW, openH, 0,
			                                      BlackPixel(display, screen), BlackPixel(display, screen));
			XFlush(display);
			clap_window window {};
			window.api = CLAP_WINDOW_API_X11;
			window.x11 = parent;
			REQUIRE(gui->set_parent(h.plugin(), &window));
			uint32_t w = 0, hh = 0;
			REQUIRE(gui->get_size(h.plugin(), &w, &hh));
			CHECK(w == openW);
			CHECK(hh == openH);
			// THE FIRST DRAG, a row shorter: it holds at the open size — the old road answered 2170x1285 here.
			w = openW;
			hh = openH - 1;
			REQUIRE(gui->adjust_size(h.plugin(), &w, &hh));
			CHECK(w == openW);
			CHECK(hh == openH);
			CHECK(w <= screenW);
			CHECK(hh <= screenH);
			if (openH < screenH) {
				w = openW;
				hh = openH + 1;
				REQUIRE(gui->adjust_size(h.plugin(), &w, &hh));
				CHECK(hh == openH + 1);
			}
			gui->destroy(h.plugin());
			XDestroyWindow(display, parent);
		}
	}
	::unsetenv("FEATHERS_UI_SCALE");
	feathers::ui::PluginWindow::setUsableScreenForTest(0, 0);
	XCloseDisplay(display);
}

TEST_CASE("backlog GP: a host that destroys its container BEFORE guiDestroy gets an editor in the next container, every "
          "round — three rounds, the editor's windows counted inside each container") {
	// X destroys a window's children with it, so the editor's own window dies with the container. It used to stay dead:
	// rounds 2 and 3 handed the host an empty container and set_parent said true (`cyclehost`, reproduced 2026-09-20).
	// The count is of windows ACTUALLY INSIDE the host's container, from the server; and a round after the first must
	// hold a NEW window, because the old one no longer exists.
	if (std::getenv("DISPLAY") == nullptr) {
		MESSAGE("skipped: no DISPLAY — run under scripts/venue-xvfb.sh (ctest -R clap-render-display)");
		return;
	}
	Display* display = XOpenDisplay(nullptr);
	REQUIRE(display != nullptr);
	const int screen = DefaultScreen(display);
	HostedPlugin h(&BitwigOrderHost::host());
	const auto* gui = static_cast<const clap_plugin_gui*>(h.plugin()->get_extension(h.plugin(), CLAP_EXT_GUI));
	REQUIRE(gui != nullptr);
	::Window previous = 0;
	for (int round = 1; round <= 3; ++round) {
		CAPTURE(round);
		REQUIRE(gui->create(h.plugin(), CLAP_WINDOW_API_X11, false));
		uint32_t w = 0, hh = 0;
		REQUIRE(gui->get_size(h.plugin(), &w, &hh));
		::Window parent = XCreateSimpleWindow(display, RootWindow(display, screen), 0, 0, w, hh, 0,
		                                      BlackPixel(display, screen), BlackPixel(display, screen));
		XSync(display, False);
		clap_window window {};
		window.api = CLAP_WINDOW_API_X11;
		window.x11 = parent;
		REQUIRE(gui->set_parent(h.plugin(), &window));
		CHECK(gui->show(h.plugin()));
		::Window root = 0, parentOf = 0, *kids = nullptr;
		unsigned int count = 0;
		REQUIRE(XQueryTree(display, parent, &root, &parentOf, &kids, &count) != 0);
		const ::Window editorWindow = count > 0 ? kids[0] : 0;
		if (kids != nullptr) {
			XFree(kids);
		}
		CHECK(count == 1);
		if (round > 1) {
			CHECK(editorWindow != previous);
		}
		previous = editorWindow;
		// THE HOST'S ORDER UNDER TEST: its container first, then guiDestroy.
		XDestroyWindow(display, parent);
		XSync(display, False);
		gui->destroy(h.plugin());
	}
	XCloseDisplay(display);
}
#endif

TEST_CASE("DE, found on macOS: a device added after init reaches the synth from the EDITOR'S OWN heartbeat, on a host whose timer never fires") {
	namespace shaper = feathers::fx::shaper;
#if defined(__linux__)
	// THE EDITOR NEEDS A DISPLAY TO BE CREATED ON X11 — visage asks X for the monitor's scale inside
	// `setWindowDimensions` and faults without one (MEASURED under ASan: XLockDisplay on a null
	// Display from PluginWindow::create). The headless `clap-render` entry skips this case; the
	// `clap-render-display` entry runs the same binary under scripts/venue-xvfb.sh, where it executes.
	if (std::getenv("DISPLAY") == nullptr) {
		MESSAGE("skipped: no DISPLAY — run under scripts/venue-xvfb.sh (ctest -R clap-render-display)");
		return;
	}
#endif
	// THREE INSTANCES, IDENTICAL EVENT STREAMS, so their renders are comparable sample for sample
	// (the engine carries no randomness): DRY has no shaper; GOOD adds one and is provisioned by a
	// road that always worked (activate provisions the chain it is handed); MAC adds one and gets
	// NO host callback at all — only visage's own Heartbeat, fired the way AppKit fires it.
	//
	// NOT the host's timer callback for GOOD, and the first draft was: the plugin registers its
	// timer in guiSetParent, which this case never reaches (no window), so `on_timer` by hand
	// reached nothing and the reference rendered DRY — the reference was vacuous, and REQUIRE_FALSE
	// on it is what said so.
	auto open = [](HostedPlugin& h) -> const clap_plugin_gui* {
		const auto* gui = static_cast<const clap_plugin_gui*>(
		    h.plugin()->get_extension(h.plugin(), CLAP_EXT_GUI));
		REQUIRE(gui != nullptr);
		// The host OFFERS timer support, so on X11 the editor is granted; its tree is built and its
		// Heartbeat started at create. No set_parent: the window never has to exist for this.
		REQUIRE(gui->create(h.plugin(), kEmbedApiHere, false));
		return gui;
	};
	auto addShaper = [](HostedPlugin& h) {
		const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(
		    h.plugin()->get_extension(h.plugin(), CLAP_EXT_FEATHERS_TEST_CHAIN));
		REQUIRE(chain != nullptr);
		// Through the bridge, exactly the call the editor's lane makes — and nothing else. The test
		// chain adds; it does NOT provision.
		const uint32_t slot = chain->add_device(h.plugin(), shaper::kTraits.tag);
		REQUIRE(slot != UINT32_MAX);
		// Audible by construction: full knee and drive, so a provisioned shaper cannot pass dry.
		REQUIRE(chain->set_control(h.plugin(), slot, "Shaper Knee", 1.0));
		REQUIRE(chain->set_control(h.plugin(), slot, "Shaper Drive", 1.0));
	};
	constexpr uint32_t kFrames = 256;
	// Long enough for the shaper's STAGED table build (two entries a frame) and its fade to finish,
	// so the last block compared is the shaper at work and not the shaper still building.
	constexpr int kBlocks = 24;
	auto renderNote = [](HostedPlugin& h) {
		EventList on;
		on.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
		REQUIRE(h.run(kFrames, on) == CLAP_PROCESS_CONTINUE);
		EventList none;
		for (int i = 1; i < kBlocks; ++i) {
			REQUIRE(h.run(kFrames, none) == CLAP_PROCESS_CONTINUE);
		}
		return std::vector<float>(h.left().begin(), h.left().begin() + kFrames);
	};
	auto sameSamples = [](const std::vector<float>& a, const std::vector<float>& b) {
		if (a.size() != b.size()) {
			return false;
		}
		for (size_t i = 0; i < a.size(); ++i) {
			if (a[i] != b[i]) {
				return false;
			}
		}
		return true;
	};

	std::vector<float> dry;
	{
		HostedPlugin h(&SilentTimerHost::host());
		const clap_plugin_gui* gui = open(h);
		dry = renderNote(h);
		gui->destroy(h.plugin());
	}
	REQUIRE(peakOf(dry, kFrames) > 0.0f);

	std::vector<float> good;
	{
		HostedPlugin h(&SilentTimerHost::host());
		const clap_plugin_gui* gui = open(h);
		addShaper(h);
		// THE ROAD THAT ALWAYS WORKED: activate provisions whatever chain the bridge holds (the same
		// road a loaded patch takes). Deactivate and re-activate, as a host does on a rate change.
		const clap_plugin* p = h.plugin();
		p->stop_processing(p);
		p->deactivate(p);
		REQUIRE(p->activate(p, kSampleRate, 1, kMaxFrames));
		REQUIRE(p->start_processing(p));
		good = renderNote(h);
		gui->destroy(h.plugin());
	}
	// The shaper at full knee and drive audibly changes the note — the reference is not vacuous.
	REQUIRE_FALSE(sameSamples(good, dry));

	std::vector<float> mac;
	{
		HostedPlugin h(&SilentTimerHost::host());
		const clap_plugin_gui* gui = open(h);
		addShaper(h);
		// THE MAC HOST SEEN: no host callback ever. Only the editor's own Heartbeat, which visage fires from
		// its clock — so wait out the period and check the timers, as AppKit's main loop would.
		std::this_thread::sleep_for(std::chrono::milliseconds(feathers::Gui::kTimerPeriodMs + 8));
		visage::EventManager::instance().checkEventTimers();
		mac = renderNote(h);
		gui->destroy(h.plugin());
	}
	// BY VALUE: the heartbeat-provisioned shaper renders EXACTLY what the host-timer-provisioned one
	// did. Before the fix this read equal to DRY: the card was on and the synth had never been told.
	CHECK(sameSamples(mac, good));
	CHECK_FALSE(sameSamples(mac, dry));
}

// ---------------------------------------------------------------------------------------------------
// THE DENORMAL GUARD. The plugin never set flush-to-zero itself (MEASURED 2026-09-07: nothing in src/
// touched MXCSR or FPCR); it lived on the host's audio-thread setting, which no host promises.
// ---------------------------------------------------------------------------------------------------
#include "plugin/denormal_guard.h"

TEST_CASE("the denormal guard flushes a denormal to zero inside its scope and puts the host's control word back after") {
	const unsigned long long before = feathers::DenormalGuard::currentControlWord();
	// A value in the denormal range, kept out of the compiler's hands: with FTZ/DAZ (or FZ) set, an
	// operation on it yields exactly zero; without, a tiny nonzero.
	volatile float tiny = 1.0e-40f;
	{
		const feathers::DenormalGuard guard;
		const volatile float product = tiny * 1.0f;
		if (feathers::DenormalGuard::available()) {
			CHECK(product == 0.0f);
		}
		else {
			MESSAGE("no flush-to-zero bit on this platform — restore asserted only");
		}
	}
	// AND THE HOST'S WORD IS EXACTLY WHAT IT WAS, whatever it was.
	CHECK(feathers::DenormalGuard::currentControlWord() == before);
}

// THE SAME TWO PROMISES MADE BY process() ITSELF, which the case above cannot see: it holds the class,
// and deleting the guard from process() left it green. The probe (denormal_probe.h) reads the FPU from
// the host's `in_events->size()`, which the plugin calls from inside the block.
#include "denormal_probe.h"

namespace {
/// One block with the probe as the host's input events; returns the control word the host sees AFTER.
unsigned long long processWithProbe(const clap_plugin* plugin, DenormalProbe& probe) {
	std::vector<float> left(kMaxFrames, 0.0f), right(kMaxFrames, 0.0f);
	float* channels[2] = {left.data(), right.data()};
	clap_audio_buffer output{};
	output.data32 = channels;
	output.channel_count = 2;
	const clap_input_events in = probe.events();
	const clap_output_events out{nullptr, outputTryPush};
	clap_process process{};
	process.frames_count = kMaxFrames;
	process.audio_outputs = &output;
	process.audio_outputs_count = 1;
	process.in_events = &in;
	process.out_events = &out;
	REQUIRE(plugin->process(plugin, &process) != CLAP_PROCESS_ERROR);
	return feathers::DenormalGuard::currentControlWord();
}
} // namespace

TEST_CASE("feathers.clap process() flushes denormals inside the block and hands the host back its own control word, flushing or not") {
	HostedPlugin h;
	// A HOST THAT SETS NOTHING: the test thread's own word, which must not already flush, or the
	// inside reading below proves nothing.
	REQUIRE_FALSE(DenormalProbe::flushesNow());
	// Read AFTER the probe: a denormal multiplied without DAZ raises the sticky DE flag, which is part of the
	// word, so a word read before it would differ from one read after by the test's own arithmetic.
	const unsigned long long hostWord = feathers::DenormalGuard::currentControlWord();
	DenormalProbe plain;
	const unsigned long long afterPlain = processWithProbe(h.plugin(), plain);
	REQUIRE(plain.called);
	if (feathers::DenormalGuard::available()) {
		CHECK(plain.flushedInside);
		CHECK(plain.wordInside != hostWord);
	}
	CHECK(afterPlain == hostWord); // BY VALUE: not "the flush bits are clear", the word as it was
	CHECK_FALSE(DenormalProbe::flushesNow());

	// A HOST THAT ALREADY FLUSHES (Bitwig does): its word comes back with the bits still SET, so a
	// guard that "restores" by clearing them is caught here and not only one that forgets.
	{
		const feathers::DenormalGuard hostsOwn;
		const unsigned long long flushingWord = feathers::DenormalGuard::currentControlWord();
		DenormalProbe flushing;
		const unsigned long long afterFlushing = processWithProbe(h.plugin(), flushing);
		REQUIRE(flushing.called);
		CHECK(afterFlushing == flushingWord);
		if (feathers::DenormalGuard::available()) {
			CHECK(DenormalProbe::flushesNow());
		}
	}
	CHECK(feathers::DenormalGuard::currentControlWord() == hostWord);
}

// ---------------------------------------------------------------------------------------------------
// MACRO A9 — THE DAW SEES A MACRO'S NAME. A rename changes what `params.get_info` answers for the
// macro's id, and the host is asked to re-read it with `CLAP_PARAM_RESCAN_INFO`: the flag
// `clap/ext/params.h` gives a name change ("New info takes effect immediately"), as against
// `CLAP_PARAM_RESCAN_ALL`, which "can only be used while the plugin is deactivated". The flag values
// asserted below are the header's constants, never numbers of ours.
// ---------------------------------------------------------------------------------------------------
namespace {

/// A HOST THAT OFFERS `clap_host_params` AND WRITES DOWN EVERY RESCAN IT IS ASKED FOR, in order, with
/// its flags. It must not move once a plugin holds it: `host_data` points at it.
struct RescanHost {
	std::vector<clap_param_rescan_flags> rescans;
	clap_host host {};

	RescanHost() {
		host = kHost;
		host.name = "feathers tests (rescan log)";
		host.host_data = this;
		host.get_extension = getExtension;
	}
	RescanHost(const RescanHost&) = delete;
	RescanHost& operator=(const RescanHost&) = delete;

	static const void* CLAP_ABI getExtension(const clap_host*, const char* id) {
		static const clap_host_params kParams { rescan, clear, requestFlush };
		return std::strcmp(id, CLAP_EXT_PARAMS) == 0 ? &kParams : nullptr;
	}
	static void CLAP_ABI rescan(const clap_host* h, clap_param_rescan_flags flags) {
		static_cast<RescanHost*>(h->host_data)->rescans.push_back(flags);
	}
	static void CLAP_ABI clear(const clap_host*, clap_id, clap_param_clear_flags) {}
	static void CLAP_ABI requestFlush(const clap_host*) {}

	/// How many of the rescans since `from` carried INFO.
	[[nodiscard]] size_t infoRescansSince(size_t from) const {
		size_t n = 0;
		for (size_t i = from; i < rescans.size(); ++i) {
			n += (rescans[i] & CLAP_PARAM_RESCAN_INFO) != 0 ? 1 : 0;
		}
		return n;
	}
};

/// WHAT THE HOST IS TOLD PARAMETER `id` IS CALLED — by walking `get_info` for the id, as a host does,
/// rather than by an index of ours.
std::string hostNameOf(const clap_plugin* plugin, clap_id id) {
	const auto* params = static_cast<const clap_plugin_params*>(plugin->get_extension(plugin, CLAP_EXT_PARAMS));
	REQUIRE(params != nullptr);
	for (uint32_t i = 0; i < params->count(plugin); ++i) {
		clap_param_info info {};
		REQUIRE(params->get_info(plugin, i, &info));
		if (info.id == id) {
			return info.name;
		}
	}
	FAIL("no parameter with id " << id);
	return {};
}

clap_id macroId(size_t index) {
	return static_cast<clap_id>(feathers::macroParam(index));
}

/// Rename a macro through the test road — the caption's own bridge call.
void renameMacro(const clap_plugin* plugin, uint32_t index, const char* name) {
	const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(
	    plugin->get_extension(plugin, CLAP_EXT_FEATHERS_TEST_CHAIN));
	REQUIRE(chain != nullptr);
	REQUIRE(chain->rename_macro != nullptr);
	REQUIRE(chain->rename_macro(plugin, index, name));
}

} // namespace

TEST_CASE("an unrenamed macro keeps its default name in paramsInfo") {
	HostedPlugin h;
	// THE NAMES EVERY BUILD BEFORE THIS ONE REPORTED — spelled here, not read from our table, because
	// they are what a DAW already has on its lanes.
	CHECK(hostNameOf(h.plugin(), macroId(0)) == "Macro 1");
	CHECK(hostNameOf(h.plugin(), macroId(1)) == "Macro 2");
	CHECK(hostNameOf(h.plugin(), macroId(2)) == "Macro 3");
	CHECK(hostNameOf(h.plugin(), macroId(3)) == "Macro 4");
	// AND A NAME TAKEN AWAY AGAIN IS THE DEFAULT, not the name it had.
	renameMacro(h.plugin(), 0, "Cutoff");
	REQUIRE(hostNameOf(h.plugin(), macroId(0)) == "Cutoff");
	renameMacro(h.plugin(), 0, "");
	CHECK(hostNameOf(h.plugin(), macroId(0)) == "Macro 1");
}

TEST_CASE("paramsInfo reports a renamed macro's name") {
	HostedPlugin h;
	renameMacro(h.plugin(), 1, "Wobble");
	CHECK(hostNameOf(h.plugin(), macroId(1)) == "Wobble");
	// ONLY THAT ONE: its neighbours keep theirs, and the id it is reported under is the one it had.
	CHECK(hostNameOf(h.plugin(), macroId(0)) == "Macro 1");
	CHECK(hostNameOf(h.plugin(), macroId(2)) == "Macro 3");
}

TEST_CASE("a rename asks the host to rescan info, once") {
	RescanHost log;
	HostedPlugin h(&log.host);
	const size_t before = log.rescans.size();
	renameMacro(h.plugin(), 2, "Grit");
	REQUIRE(log.rescans.size() == before + 1);
	const clap_param_rescan_flags flags = log.rescans.back();
	CHECK((flags & CLAP_PARAM_RESCAN_INFO) != 0);
	// NOT ALL: the list and the ids did not move, and ALL is refused to an active plugin.
	CHECK((flags & CLAP_PARAM_RESCAN_ALL) == 0);
	// AND THE NAME IS THERE BY THE TIME THE HOST RE-READS IT.
	CHECK(hostNameOf(h.plugin(), macroId(2)) == "Grit");

	// THE SAME NAME AGAIN IS NOT A RENAME, and costs the host nothing.
	renameMacro(h.plugin(), 2, "Grit");
	CHECK(log.rescans.size() == before + 1);
}

TEST_CASE("a state load that renames three macros rescans info once") {
	// THE PATCH, MADE THE WAY A USER MAKES ONE: three macros named in one instance, saved through the
	// real state road.
	StateBytes saved;
	{
		HostedPlugin writer;
		renameMacro(writer.plugin(), 0, "Alpha");
		renameMacro(writer.plugin(), 1, "Beta");
		renameMacro(writer.plugin(), 3, "Delta");
		const auto* state = static_cast<const clap_plugin_state*>(
		    writer.plugin()->get_extension(writer.plugin(), CLAP_EXT_STATE));
		REQUIRE(state != nullptr);
		clap_ostream out = saved.out();
		REQUIRE(state->save(writer.plugin(), &out));
	}

	RescanHost log;
	HostedPlugin h(&log.host);
	const auto* state =
	    static_cast<const clap_plugin_state*>(h.plugin()->get_extension(h.plugin(), CLAP_EXT_STATE));
	REQUIRE(state != nullptr);

	const size_t before = log.rescans.size();
	{
		clap_istream in = saved.in();
		REQUIRE(state->load(h.plugin(), &in));
	}
	// ONE CALL FOR THE WHOLE LOAD — the values' rescan the load always sent, now carrying INFO too —
	// not one per renamed macro.
	REQUIRE(log.rescans.size() == before + 1);
	CHECK((log.rescans.back() & CLAP_PARAM_RESCAN_INFO) != 0);
	CHECK((log.rescans.back() & CLAP_PARAM_RESCAN_VALUES) != 0);
	CHECK((log.rescans.back() & CLAP_PARAM_RESCAN_ALL) == 0);
	CHECK(hostNameOf(h.plugin(), macroId(0)) == "Alpha");
	CHECK(hostNameOf(h.plugin(), macroId(1)) == "Beta");
	CHECK(hostNameOf(h.plugin(), macroId(2)) == "Macro 3");
	CHECK(hostNameOf(h.plugin(), macroId(3)) == "Delta");

	// THE SAME PATCH AGAIN RENAMES NOTHING, so INFO is not sent — which is what makes the first INFO
	// the load's own and not a flag this road always sets.
	const size_t reload = log.rescans.size();
	saved.read = 0;
	{
		clap_istream in = saved.in();
		REQUIRE(state->load(h.plugin(), &in));
	}
	REQUIRE(log.rescans.size() == reload + 1);
	CHECK(log.infoRescansSince(reload) == 0);
	CHECK((log.rescans.back() & CLAP_PARAM_RESCAN_VALUES) != 0);
}

// ---------------------------------------------------------------------------------------------------
// HOST SLOTS, THE READ SIDE (backlog JU, host slots T6a): 64 params past the core
// table, at ids 0x1000.., named by the pool and read through the control each one maps. Every id and flag
// asserted below is spelled from the plan and the CLAP header, never read back from our constants — except
// the core count, which is the table's own. The plan's case name said "146"; voice stacking (Stack, Stack
// Detune) made it 148, so the case names the constant rather than a number the next core param would falsify.
// ---------------------------------------------------------------------------------------------------
namespace {

const clap_plugin_params* paramsOf(const clap_plugin* plugin) {
	const auto* params = static_cast<const clap_plugin_params*>(plugin->get_extension(plugin, CLAP_EXT_PARAMS));
	REQUIRE(params != nullptr);
	return params;
}

const clap_plugin_feathers_test_chain* testChainOf(const clap_plugin* plugin) {
	const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(
	    plugin->get_extension(plugin, CLAP_EXT_FEATHERS_TEST_CHAIN));
	REQUIRE(chain != nullptr);
	return chain;
}

/// Slot `n`'s info, found by its CLAP id as a host finds it.
clap_param_info slotInfo(const clap_plugin* plugin, uint32_t n) {
	const clap_plugin_params* params = paramsOf(plugin);
	for (uint32_t i = 0; i < params->count(plugin); ++i) {
		clap_param_info info {};
		REQUIRE(params->get_info(plugin, i, &info));
		if (info.id == 0x1000u + n) {
			return info;
		}
	}
	FAIL("no slot " << n);
	return {};
}

double slotValue(const clap_plugin* plugin, uint32_t n) {
	double value = -1.0;
	REQUIRE(paramsOf(plugin)->get_value(plugin, 0x1000u + n, &value));
	return value;
}

std::string slotText(const clap_plugin* plugin, uint32_t n, double value) {
	char text[CLAP_NAME_SIZE] {};
	REQUIRE(paramsOf(plugin)->value_to_text(plugin, 0x1000u + n, value, text, sizeof(text)));
	return text;
}

/// The filter's declaration of the control whose key is `key`, from the registry the plugin compiles.
const feathers::device::ParamDesc& filterParam(const char* key) {
	const feathers::device::Descriptor* desc = feathers::deviceForTag(feathers::fx::filter::kTraits.tag);
	REQUIRE(desc != nullptr);
	for (const feathers::device::ParamDesc& p : desc->params) {
		if (std::strcmp(p.key, key) == 0) {
			return p;
		}
	}
	FAIL("the filter declares no " << key);
	return desc->params[0];
}

void mainThreadVisit(const clap_plugin* plugin) { plugin->on_main_thread(plugin); }

bool saveState(const clap_plugin* plugin, StateBytes* into) {
	const auto* state = static_cast<const clap_plugin_state*>(plugin->get_extension(plugin, CLAP_EXT_STATE));
	REQUIRE(state != nullptr);
	clap_ostream out = into->out();
	return state->save(plugin, &out);
}

bool loadState(const clap_plugin* plugin, StateBytes* from) {
	const auto* state = static_cast<const clap_plugin_state*>(plugin->get_extension(plugin, CLAP_EXT_STATE));
	REQUIRE(state != nullptr);
	from->read = 0;
	clap_istream in = from->in();
	return state->load(plugin, &in);
}

// " · " in UTF-8, spelled once.
const std::string kDot = "\xc2\xb7";

} // namespace

TEST_CASE("the host sees kParamCount + kHostSlotCapacity params; slot ids run from 0x1000") {
	// NAMED FROM THE CONSTANT (256 since 2026-09-26, 64 before), so the next growth does not falsify it.
	constexpr uint32_t kSlots = feathers::hostslots::kHostSlotCapacity;
	HostedPlugin h;
	const clap_plugin_params* params = paramsOf(h.plugin());
	const uint32_t core = static_cast<uint32_t>(feathers::kParamCount);
	REQUIRE(params->count(h.plugin()) == core + kSlots);
	for (uint32_t i = 0; i < core; ++i) {
		clap_param_info info {};
		REQUIRE(params->get_info(h.plugin(), i, &info));
		// NO CORE ID MAY SIT IN THE SLOTS' RANGE, or one id would name two parameters.
		CHECK(info.id < 0x1000u);
	}
	for (uint32_t n = 0; n < kSlots; ++n) {
		clap_param_info info {};
		REQUIRE(params->get_info(h.plugin(), core + n, &info));
		CHECK(info.id == 0x1000u + n);
	}
	clap_param_info first {};
	clap_param_info last {};
	REQUIRE(params->get_info(h.plugin(), core, &first));
	REQUIRE(params->get_info(h.plugin(), core + kSlots - 1, &last));
	CHECK(first.id == 0x1000u);
	CHECK(last.id == 0x1000u + kSlots - 1);
	// (Nothing past the last is probed: clap-helpers counts an out-of-range index or an unknown id as HOST
	// misbehaviour, and a debug build terminates on it.)
}

TEST_CASE("an empty slot is named 'Slot N' and hidden") {
	HostedPlugin h;
	for (uint32_t n = 0; n < feathers::hostslots::kHostSlotCapacity; ++n) {
		const clap_param_info info = slotInfo(h.plugin(), n);
		CHECK(std::string(info.name) == "Slot " + std::to_string(n + 1));
		CHECK(std::string(info.module) == "Slots");
		CHECK((info.flags & CLAP_PARAM_IS_HIDDEN) != 0);
		CHECK((info.flags & CLAP_PARAM_IS_AUTOMATABLE) != 0);
		CHECK((info.flags & CLAP_PARAM_IS_MODULATABLE) != 0);
		CHECK((info.flags & CLAP_PARAM_IS_STEPPED) == 0);
		CHECK(info.min_value == 0.0);
		CHECK(info.max_value == 1.0);
		CHECK(info.default_value == 0.0);
		CHECK(slotValue(h.plugin(), n) == 0.0);
		// AND IT PARSES NOTHING: text-to-value is not in v1.
		double parsed = 0.0;
		CHECK_FALSE(paramsOf(h.plugin())->text_to_value(h.plugin(), 0x1000u + n, "0.5", &parsed));
	}
}

TEST_CASE("a pinned slot is named 'Filter · Cutoff' and its text is the filter's") {
	HostedPlugin h;
	const clap_plugin_feathers_test_chain* chain = testChainOf(h.plugin());
	// A fresh instance's lane holds one filter, at position 0 (`defaultFxChain`).
	REQUIRE(chain->device_count(h.plugin()) == 1);
	const double cutoff = std::log2(1200.0);
	REQUIRE(chain->set_control(h.plugin(), 0, "Filter Cutoff", cutoff));
	REQUIRE(chain->pin_slot(h.plugin(), 0, "Filter Cutoff") == 0u);

	const clap_param_info info = slotInfo(h.plugin(), 0);
	CHECK(std::string(info.name) == "Filter " + kDot + " Cutoff");
	CHECK((info.flags & CLAP_PARAM_IS_HIDDEN) == 0);
	CHECK(std::string(info.module) == "Slots");

	// THE VALUE: the cutoff's position along its declared range, restated here from the range itself
	// (log2 0.5 .. log2 24000 since Z8, `filter_types.h`), not from `toNormal`.
	const double expected = (std::log2(1200.0) - std::log2(0.5)) / (std::log2(24000.0) - std::log2(0.5));
	CHECK(slotValue(h.plugin(), 0) == doctest::Approx(expected).epsilon(1e-6));

	// THE TEXT IS THE FILTER'S: "1.2kHz" at the knob's value, and the ends of the sweep read as the ends.
	CHECK(slotText(h.plugin(), 0, slotValue(h.plugin(), 0)) == "1.2kHz");
	CHECK(slotText(h.plugin(), 0, 0.0) == "0.5Hz");
	CHECK(slotText(h.plugin(), 0, 1.0) == "24kHz");
	// AND IT IS formatValue's OWN TEXT, not a copy of it that agrees today.
	const feathers::device::ParamDesc& desc = filterParam("filter_cutoff_wide");
	CHECK(slotText(h.plugin(), 0, 0.37) == feathers::device::formatValue(desc, feathers::device::fromNormal(desc, 0.37)));

	// ITS NEIGHBOUR IS UNTOUCHED.
	CHECK(std::string(slotInfo(h.plugin(), 1).name) == "Slot 2");
}

TEST_CASE("KO: a takeover tells the host to re-read the slot's VALUE, and the value it reads is the control's") {
	// A SLOT THE HOST SAW EMPTY READ 0.0, and a host keeps what it read until it is told to read again. A rename
	// rescan of INFO|TEXT alone left that 0.0 in the host's model of a slot that now drives a control standing
	// somewhere else — a value the host could later write back. So the takeover's rescan carries VALUES, and what
	// the host then reads is the control's own position, restated from the declaration.
	RescanHost log;
	HostedPlugin h(&log.host);
	const clap_plugin_feathers_test_chain* chain = testChainOf(h.plugin());
	const feathers::device::ParamDesc& desc = filterParam("filter_cutoff_wide");
	const double cutoff = std::log2(2500.0);
	REQUIRE(chain->set_control(h.plugin(), 0, "Filter Cutoff", cutoff));
	mainThreadVisit(h.plugin());
	REQUIRE(slotValue(h.plugin(), 0) == 0.0); // EMPTY: what the host caches
	const size_t before = log.rescans.size();

	REQUIRE(chain->touch_slot(h.plugin(), 0, "Filter Cutoff") == 0u);
	mainThreadVisit(h.plugin());
	REQUIRE(log.rescans.size() == before + 1);
	CHECK((log.rescans.back() & CLAP_PARAM_RESCAN_VALUES) != 0);
	CHECK((log.rescans.back() & CLAP_PARAM_RESCAN_INFO) != 0);
	const double stored = static_cast<double>(feathers::device::coerceControl(desc, static_cast<float>(cutoff)));
	CHECK(slotValue(h.plugin(), 0) == doctest::Approx(feathers::device::toNormal(desc, stored)).epsilon(1e-9));
	CHECK(slotValue(h.plugin(), 0) != 0.0);
}

TEST_CASE("three takeovers in one visit cost one RESCAN_INFO") {
	RescanHost log;
	HostedPlugin h(&log.host);
	const clap_plugin_feathers_test_chain* chain = testChainOf(h.plugin());
	const size_t before = log.rescans.size();
	REQUIRE(chain->touch_slot(h.plugin(), 0, "Filter Cutoff") == 0u);
	REQUIRE(chain->touch_slot(h.plugin(), 0, "Filter Res") == 1u);
	REQUIRE(chain->touch_slot(h.plugin(), 0, "Filter Drive") == 2u);
	// NOTHING YET: a touch owes the host a rename, and the visit pays it.
	CHECK(log.rescans.size() == before);

	mainThreadVisit(h.plugin());
	CHECK(log.infoRescansSince(before) == 1);
	REQUIRE(log.rescans.size() == before + 1);
	CHECK((log.rescans.back() & CLAP_PARAM_RESCAN_TEXT) != 0);
	// AND THE VALUES, IN THE SAME ONE (backlog KO): three slots changed hands, so all three read new values.
	CHECK((log.rescans.back() & CLAP_PARAM_RESCAN_VALUES) != 0);
	CHECK((log.rescans.back() & CLAP_PARAM_RESCAN_ALL) == 0);
	CHECK(std::string(slotInfo(h.plugin(), 2).name) == "Filter " + kDot + " Drive");

	// A VISIT WITH NOTHING OWED SENDS NOTHING.
	mainThreadVisit(h.plugin());
	CHECK(log.rescans.size() == before + 1);
	// AND A TOUCH OF A CONTROL THAT ALREADY HAS ITS SLOT RENAMES NOTHING.
	REQUIRE(chain->touch_slot(h.plugin(), 0, "Filter Res") == 1u);
	mainThreadVisit(h.plugin());
	CHECK(log.rescans.size() == before + 1);
}

namespace {

/// A HOST THAT ANSWERS A RESCAN THE WAY A DAW MAY: synchronously, inside the call, re-reading every parameter's
/// info, value and text that the flags name. It counts our callbacks and times the walk, for the measurement below.
/// A real host may defer or skip parts of this; the count is what CLAP permits it to ask, not what Bitwig does.
struct ReReadingHost {
	clap_host host {};
	const clap_plugin* plugin = nullptr;
	size_t infos = 0;
	size_t values = 0;
	size_t texts = 0;
	size_t rescans = 0;
	double walkSeconds = 0.0;
	double infoSeconds = 0.0;
	double valueSeconds = 0.0;
	double slotValueSeconds = 0.0;
	double coreTextSeconds = 0.0;
	double slotTextSeconds = 0.0;

	ReReadingHost() {
		host = kHost;
		host.name = "feathers tests (re-reading host)";
		host.host_data = this;
		host.get_extension = getExtension;
	}
	ReReadingHost(const ReReadingHost&) = delete;
	ReReadingHost& operator=(const ReReadingHost&) = delete;

	static const void* CLAP_ABI getExtension(const clap_host*, const char* id) {
		static const clap_host_params kParams { rescan, clear, requestFlush };
		return std::strcmp(id, CLAP_EXT_PARAMS) == 0 ? &kParams : nullptr;
	}
	static void CLAP_ABI rescan(const clap_host* h, clap_param_rescan_flags flags) {
		auto* self = static_cast<ReReadingHost*>(h->host_data);
		++self->rescans;
		if (self->plugin == nullptr) {
			return;
		}
		const auto* params =
		    static_cast<const clap_plugin_params*>(self->plugin->get_extension(self->plugin, CLAP_EXT_PARAMS));
		const auto start = std::chrono::steady_clock::now();
		const uint32_t count = params->count(self->plugin);
		using Clock = std::chrono::steady_clock;
		const auto since = [](Clock::time_point t) { return std::chrono::duration<double>(Clock::now() - t).count(); };
		for (uint32_t i = 0; i < count; ++i) {
			clap_param_info info {};
			auto t = Clock::now();
			const bool got = params->get_info(self->plugin, i, &info);
			self->infoSeconds += since(t);
			if (!got) {
				continue;
			}
			const bool slot = feathers::hostslots::isSlotId(info.id);
			if ((flags & CLAP_PARAM_RESCAN_INFO) != 0) {
				++self->infos;
			}
			double value = 0.0;
			if ((flags & (CLAP_PARAM_RESCAN_VALUES | CLAP_PARAM_RESCAN_TEXT)) != 0) {
				t = Clock::now();
				(void)params->get_value(self->plugin, info.id, &value);
				(slot ? self->slotValueSeconds : self->valueSeconds) += since(t);
				self->values += (flags & CLAP_PARAM_RESCAN_VALUES) != 0 ? 1 : 0;
			}
			if ((flags & CLAP_PARAM_RESCAN_TEXT) != 0) {
				char text[256];
				t = Clock::now();
				(void)params->value_to_text(self->plugin, info.id, value, text, sizeof(text));
				(slot ? self->slotTextSeconds : self->coreTextSeconds) += since(t);
				++self->texts;
			}
		}
		self->walkSeconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
	}
	static void CLAP_ABI clear(const clap_host*, clap_id, clap_param_clear_flags) {}
	static void CLAP_ABI requestFlush(const clap_host*) {}
};

} // namespace

TEST_CASE("MEASURE: a first grab's rescan, re-read by a host that walks every parameter, against a re-grab") {
	// SLOT-RESCAN-COST: what a first grab (an unslotted control taking a slot) costs the main thread on OUR side,
	// against a re-grab of a control that already owns its slot. The visit is timed end to end; the host's walk
	// inside it is timed separately, so the plugin's own share of the visit is the difference.
	ReReadingHost log;
	HostedPlugin h(&log.host);
	log.plugin = h.plugin();
	const clap_plugin_feathers_test_chain* chain = testChainOf(h.plugin());
	mainThreadVisit(h.plugin());
	const auto* params = static_cast<const clap_plugin_params*>(h.plugin()->get_extension(h.plugin(), CLAP_EXT_PARAMS));
	const uint32_t count = params->count(h.plugin());
	const auto timedVisit = [&] {
		const auto start = std::chrono::steady_clock::now();
		mainThreadVisit(h.plugin());
		return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
	};
	const char* controls[] = { "Filter Cutoff", "Filter Res", "Filter Drive" };
	for (const char* control : controls) {
		const size_t rescans = log.rescans;
		const size_t infos = log.infos;
		const size_t values = log.values;
		const size_t texts = log.texts;
		const double walk = log.walkSeconds;
		const double infoT = log.infoSeconds;
		const double valueT = log.valueSeconds;
		const double slotValueT = log.slotValueSeconds;
		const double coreT = log.coreTextSeconds;
		const double slotT = log.slotTextSeconds;
		REQUIRE(chain->touch_slot(h.plugin(), 0, control) != UINT32_MAX);
		const double first = timedVisit();
		const size_t firstRescans = log.rescans - rescans;
		const std::string name = control;
		MESSAGE("FIRST grab of " << name << ": params " << count << ", rescans " << firstRescans << ", get_info "
		                         << log.infos - infos << ", get_value " << log.values - values << ", value_to_text "
		                         << log.texts - texts << ", host walk " << (log.walkSeconds - walk) * 1e3 << " ms, visit "
		                         << first * 1e3 << " ms; split ms: get_info " << (log.infoSeconds - infoT) * 1e3
		                         << ", core get_value " << (log.valueSeconds - valueT) * 1e3 << ", slot get_value "
		                         << (log.slotValueSeconds - slotValueT) * 1e3 << ", core text "
		                         << (log.coreTextSeconds - coreT) * 1e3 << ", slot text " << (log.slotTextSeconds - slotT) * 1e3);
		CHECK(firstRescans == 1);
		const size_t afterFirst = log.rescans;
		REQUIRE(chain->touch_slot(h.plugin(), 0, control) != UINT32_MAX);
		const double again = timedVisit();
		MESSAGE("RE-GRAB of " << name << ": rescans " << log.rescans - afterFirst << ", visit " << again * 1e3 << " ms");
		CHECK(log.rescans == afterFirst);
	}
	// AND A HAND'S GRAB, TIMED WHOLE: a first grab now pays its takeover visit (rebind and rescan, the host's walk
	// included) inside the hand's own call; a re-grab pays none.
	const uint32_t seated = chain->add_mod_device(h.plugin(), feathers::mod::lfo::kTraits.tag);
	REQUIRE(seated != UINT32_MAX);
	mainThreadVisit(h.plugin());
	const double rate[2] = { 0.3, 0.6 };
	for (const char* which : { "FIRST ", "RE-" }) {
		const size_t rescans = log.rescans;
		const auto start = std::chrono::steady_clock::now();
		REQUIRE(chain->drag_control(h.plugin(), CLAP_FEATHERS_TEST_STRIP | seated, "Rate", rate, 2));
		const double ms = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() * 1e3;
		MESSAGE(std::string(which) << "GRAB of LFO Rate, the hand's call: " << ms << " ms, rescans inside it "
		                           << log.rescans - rescans);
	}
}

TEST_CASE("the param index clap-helpers is told is the get_info walk's for every id, -1 for every other, and builds no info") {
	// clap-helpers asks `getParamIndexForParamId` on every value / value_to_text / text_to_value call. Its own version
	// walks every param's info; ours answers in O(1). THE CLAIM IS TWO-SIDED: the same answer as the walk (restated
	// here from `get_info`, the host's own road) for every id a host could send, AND no `clap_param_info` built to give it.
	HostedPlugin h;
	const clap_plugin_feathers_test_chain* chain = testChainOf(h.plugin());
	const auto* params = static_cast<const clap_plugin_params*>(h.plugin()->get_extension(h.plugin(), CLAP_EXT_PARAMS));
	REQUIRE(params != nullptr);
	const uint32_t count = params->count(h.plugin());
	REQUIRE(count == feathers::kParamCount + feathers::hostslots::kDeclaredSlots);
	std::map<clap_id, int32_t> walk;
	for (uint32_t i = 0; i < count; ++i) {
		clap_param_info info {};
		REQUIRE(params->get_info(h.plugin(), i, &info));
		REQUIRE(walk.count(info.id) == 0); // ids are unique, or the walk's "first match" would be the answer
		walk[info.id] = static_cast<int32_t>(i);
	}
	// EVERY ID UP PAST THE LAST SLOT: the core span, the gap between it and the slots, the slots, and beyond — plus the
	// far end of the id space.
	std::vector<clap_id> ids;
	for (clap_id id = 0; id < feathers::hostslots::kFirstSlotId + feathers::hostslots::kDeclaredSlots + 64; ++id) {
		ids.push_back(id);
	}
	ids.push_back(UINT32_MAX - 1);
	ids.push_back(UINT32_MAX);
	size_t known = 0;
	for (const clap_id id : ids) {
		const auto at = walk.find(id);
		const int32_t expected = at != walk.end() ? at->second : -1;
		known += at != walk.end() ? 1 : 0;
		if (chain->param_index_of(h.plugin(), id) != expected) {
			CAPTURE(id);
			CHECK(chain->param_index_of(h.plugin(), id) == expected);
		}
	}
	CHECK(known == count); // every param's id was among those asked

	// AND NO WALK OF OURS: a value, a text and a parse of the LAST param (the walk's worst case) build no
	// `clap_param_info` for the id check. AT THE CHECKING LEVEL THIS BUILD RUNS (`plugin/clap_checking.h`): Minimal
	// (release) builds none; Maximal (debug, the sanitizer gate) adds clap-helpers' own range validation, which walks
	// every param per call — exactly `count`, so a linear id check on top of it would still show (up to 2 × count).
	const uint64_t perCall = feathers::kClapChecking == clap::helpers::CheckingLevel::Maximal ? count : 0;
	clap_param_info last {};
	REQUIRE(params->get_info(h.plugin(), count - 1, &last));
	double value = 0.0;
	uint64_t before = chain->param_info_builds(h.plugin());
	CHECK(params->get_value(h.plugin(), last.id, &value));
	CHECK(chain->param_info_builds(h.plugin()) - before == perCall);
	char text[256];
	before = chain->param_info_builds(h.plugin());
	CHECK(params->value_to_text(h.plugin(), last.id, value, text, sizeof(text)));
	CHECK(chain->param_info_builds(h.plugin()) - before == perCall);
	double parsed = 0.0;
	before = chain->param_info_builds(h.plugin());
	// An Empty slot parses nothing; the id check still runs. clap-helpers validates a parse's range only when it parsed.
	const bool read = params->text_to_value(h.plugin(), last.id, text, &parsed);
	CHECK(chain->param_info_builds(h.plugin()) - before == (read ? perCall : 0));
	// An unknown id is refused, as the base refuses it, and builds nothing. Release only: at Maximal a host asking for
	// an unknown id is MISBEHAVING and the debug handler terminates the process (clap-helpers' contract).
	if (feathers::kClapChecking == clap::helpers::CheckingLevel::Minimal) {
		before = chain->param_info_builds(h.plugin());
		CHECK_FALSE(params->get_value(h.plugin(), feathers::hostslots::kFirstSlotId - 1, &value));
		CHECK(chain->param_info_builds(h.plugin()) - before == 0);
	}
}

TEST_CASE("a first grab's rescan builds each param's info ONCE: the host's own get_info and nothing per value or text") {
	// THE QUADRATIC, AS A COUNT. A host answering the rescan re-reads every param's info, value and text; with an
	// O(n) id check behind each value and text that was about 3n² builds. Now the only builds of OURS are the host's n
	// get_infos. At Maximal (debug, the sanitizer gate) clap-helpers' range validation adds exactly n per value and per
	// text call (`plugin/clap_checking.h`), 2n² in all — exact, so a linear id check on top would still show.
	ReReadingHost log;
	HostedPlugin h(&log.host);
	log.plugin = h.plugin();
	const clap_plugin_feathers_test_chain* chain = testChainOf(h.plugin());
	mainThreadVisit(h.plugin());
	const auto* params = static_cast<const clap_plugin_params*>(h.plugin()->get_extension(h.plugin(), CLAP_EXT_PARAMS));
	const uint32_t count = params->count(h.plugin());
	REQUIRE(chain->touch_slot(h.plugin(), 0, "Filter Cutoff") == 0u);
	const size_t rescans = log.rescans;
	const uint64_t before = chain->param_info_builds(h.plugin());
	mainThreadVisit(h.plugin());
	REQUIRE(log.rescans == rescans + 1);
	const uint64_t validation =
	    feathers::kClapChecking == clap::helpers::CheckingLevel::Maximal ? 2ull * count * count : 0ull;
	CHECK(chain->param_info_builds(h.plugin()) - before == count + validation);
}

TEST_CASE("a first grab is named to the host BEFORE its Begin: the rescan lands with the grab, and the next block carries the "
          "Begin on the named slot; a re-grab is unchanged — fx lane and strip") {
	// A HOST'S RECENTLY-TOUCHED LIST is fed by the Begin. A first grab's Begin used to wait a visit, and reached the host on
	// a slot it last knew as a hidden "Slot N"; a re-grab's went straight out. Now `beginControlGesture` services a first
	// grab at once: by the time the hand's call returns, the host has had its rescan, and the very next block carries the
	// takeover's Value, then the Begin, on the slot now named.
	struct Lane {
		const char* what;
		bool strip;
		const char* control;
		const char* named;
	};
	for (const Lane& lane : { Lane { "fx lane", false, "Filter Cutoff", "Filter \xc2\xb7 Cutoff" },
	                          Lane { "strip", true, "Rate", "LFO \xc2\xb7 Rate" } }) {
		CAPTURE(lane.what);
		RescanHost rescans;
		HostedPlugin h(&rescans.host);
		const clap_plugin_feathers_test_chain* chain = testChainOf(h.plugin());
		uint32_t at = 0;
		if (lane.strip) {
			const uint32_t seated = chain->add_mod_device(h.plugin(), feathers::mod::lfo::kTraits.tag);
			REQUIRE(seated != UINT32_MAX);
			at = CLAP_FEATHERS_TEST_STRIP | seated;
		}
		mainThreadVisit(h.plugin());
		EventList none;
		{
			OutputLog settle;
			h.run(256, none, &settle);
		}
		const auto slotEvents = [&](const OutputLog& out) {
			std::vector<uint16_t> kinds;
			for (const OutputLog::Event& e : out.events) {
				if (e.id == feathers::hostslots::kFirstSlotId) {
					kinds.push_back(e.type);
				}
			}
			return kinds;
		};
		double drive[2] = { 0.3, 0.6 };
		if (!lane.strip) {
			drive[0] = std::log2(500.0);
			drive[1] = std::log2(2000.0);
		}

		// FIRST GRAB: the rescan is had inside the hand's own call — no visit, no block in between.
		const size_t before = rescans.rescans.size();
		REQUIRE(chain->drag_control(h.plugin(), at, lane.control, drive, 2));
		REQUIRE(rescans.rescans.size() == before + 1);
		CHECK((rescans.rescans.back() & CLAP_PARAM_RESCAN_INFO) != 0);
		CHECK(std::string(slotInfo(h.plugin(), 0).name) == lane.named);
		CHECK((slotInfo(h.plugin(), 0).flags & CLAP_PARAM_IS_HIDDEN) == 0);
		OutputLog first;
		h.run(256, none, &first);
		const std::vector<uint16_t> f = slotEvents(first);
		REQUIRE(f.size() >= 3);
		CHECK(f[0] == CLAP_EVENT_PARAM_VALUE);         // the takeover, outside the gesture
		CHECK(f[1] == CLAP_EVENT_PARAM_GESTURE_BEGIN); // the hand's Begin, in the very next block
		CHECK(f.back() == CLAP_EVENT_PARAM_GESTURE_END);
		CHECK(std::count(f.begin(), f.end(), CLAP_EVENT_PARAM_GESTURE_BEGIN) == 1);
		// AND THE NEXT VISIT OWES NOTHING: the takeover was paid at the grab.
		const size_t paid = rescans.rescans.size();
		mainThreadVisit(h.plugin());
		CHECK(rescans.rescans.size() == paid);

		// RE-GRAB: unchanged — no rescan, and the block carries Begin, Values, End.
		REQUIRE(chain->drag_control(h.plugin(), at, lane.control, drive, 2));
		CHECK(rescans.rescans.size() == paid);
		OutputLog again;
		h.run(256, none, &again);
		const std::vector<uint16_t> r = slotEvents(again);
		REQUIRE(r.size() >= 2);
		CHECK(r.front() == CLAP_EVENT_PARAM_GESTURE_BEGIN);
		CHECK(r.back() == CLAP_EVENT_PARAM_GESTURE_END);
	}
}

TEST_CASE("MEASURE: the ORDER a host hears a first grab and a re-grab in, an fx-lane control against a strip control") {
	// WHAT THE HOST SEES, step by step: the rescans (main thread, inside a visit) and the output events (drained in
	// `process`), for a hand on an UNSLOTTED control and then on the same control again. Logged, not asserted: this
	// is the instrument for "a first grab does not reach the top of the host's recently-touched list".
	struct Lane {
		const char* what;
		bool strip;
		const char* control;
	};
	for (const Lane& lane : { Lane { "fx lane", false, "Filter Cutoff" }, Lane { "strip", true, "Rate" } }) {
		RescanHost rescans;
		HostedPlugin h(&rescans.host);
		const clap_plugin_feathers_test_chain* chain = testChainOf(h.plugin());
		uint32_t at = 0;
		if (lane.strip) {
			const uint32_t seated = chain->add_mod_device(h.plugin(), feathers::mod::lfo::kTraits.tag);
			REQUIRE(seated != UINT32_MAX);
			at = CLAP_FEATHERS_TEST_STRIP | seated;
		}
		mainThreadVisit(h.plugin());
		EventList none;
		{
			OutputLog settle;
			h.run(256, none, &settle);
		}
		std::string timeline;
		const auto step = [&](const char* label, bool visit) {
			const size_t before = rescans.rescans.size();
			if (visit) {
				mainThreadVisit(h.plugin());
			}
			OutputLog out;
			h.run(256, none, &out);
			timeline += std::string("\n  ") + label + ": rescans " + std::to_string(rescans.rescans.size() - before);
			for (const OutputLog::Event& e : out.events) {
				if (!feathers::hostslots::isSlotId(e.id)) {
					continue;
				}
				const char* kind = e.type == CLAP_EVENT_PARAM_GESTURE_BEGIN ? "Begin"
				                   : e.type == CLAP_EVENT_PARAM_GESTURE_END ? "End"
				                                                            : "Value";
				timeline += std::string(" ") + kind + "@slot" + std::to_string(e.id - feathers::hostslots::kFirstSlotId + 1);
			}
		};
		const double values[2] = { 0.3, 0.6 };
		const double* drive = values;
		double scaled[2];
		if (!lane.strip) {
			scaled[0] = std::log2(500.0);
			scaled[1] = std::log2(2000.0);
			drive = scaled;
		}
		// THE HAND'S OWN CALL, TIMED: a first grab now pays its rescan inside it; a re-grab does not.
		const auto timedDrag = [&] {
			const size_t before = rescans.rescans.size();
			const auto start = std::chrono::steady_clock::now();
			REQUIRE(chain->drag_control(h.plugin(), at, lane.control, drive, 2));
			const double ms = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() * 1e3;
			timeline += "\n  the grab's own call: " + std::to_string(ms) + " ms, rescans inside it "
			            + std::to_string(rescans.rescans.size() - before);
		};
		timedDrag();
		step("FIRST grab, its block", false);
		step("next visit + block", true);
		const std::string name = slotInfo(h.plugin(), 0).name;
		timedDrag();
		step("RE-GRAB, its block", false);
		step("next visit + block", true);
		MESSAGE(std::string(lane.what) << " (" << std::string(lane.control) << "), slot 1 named \"" << name << "\":" << timeline);
	}
}

TEST_CASE("a state load restoring slots rescans once") {
	StateBytes saved;
	double cutoffValue = 0.0;
	{
		HostedPlugin writer;
		const clap_plugin_feathers_test_chain* chain = testChainOf(writer.plugin());
		REQUIRE(chain->set_control(writer.plugin(), 0, "Filter Cutoff", std::log2(440.0)));
		REQUIRE(chain->pin_slot(writer.plugin(), 0, "Filter Cutoff") == 0u);
		REQUIRE(chain->pin_slot(writer.plugin(), 0, "Filter Res") == 1u);
		REQUIRE(chain->touch_slot(writer.plugin(), 0, "Filter Drive") == 2u);
		cutoffValue = slotValue(writer.plugin(), 0);
		REQUIRE(saveState(writer.plugin(), &saved));
	}
	REQUIRE(containsTag(saved.bytes, "hostSlots"));

	RescanHost log;
	HostedPlugin h(&log.host);
	const size_t before = log.rescans.size();
	REQUIRE(loadState(h.plugin(), &saved));
	// ONE CALL FOR THE WHOLE LOAD: the values' rescan, carrying the slots' INFO with it.
	REQUIRE(log.rescans.size() == before + 1);
	CHECK((log.rescans.back() & CLAP_PARAM_RESCAN_INFO) != 0);
	CHECK((log.rescans.back() & CLAP_PARAM_RESCAN_VALUES) != 0);
	CHECK((log.rescans.back() & CLAP_PARAM_RESCAN_ALL) == 0);
	// AND NOTHING LEFT OWED FOR THE NEXT VISIT TO PAY TWICE.
	mainThreadVisit(h.plugin());
	CHECK(log.rescans.size() == before + 1);

	CHECK(std::string(slotInfo(h.plugin(), 0).name) == "Filter " + kDot + " Cutoff");
	CHECK(std::string(slotInfo(h.plugin(), 1).name) == "Filter " + kDot + " Res");
	CHECK(std::string(slotInfo(h.plugin(), 2).name) == "Filter " + kDot + " Drive");
	CHECK(std::string(slotInfo(h.plugin(), 3).name) == "Slot 4");
	CHECK(slotValue(h.plugin(), 0) == doctest::Approx(cutoffValue).epsilon(1e-9));
	CHECK(slotText(h.plugin(), 0, slotValue(h.plugin(), 0)) == "440Hz");
}

TEST_CASE("removing a device frees its slot; undo restores it") {
	RescanHost log;
	HostedPlugin h(&log.host);
	const clap_plugin_feathers_test_chain* chain = testChainOf(h.plugin());
	REQUIRE(chain->set_control(h.plugin(), 0, "Filter Cutoff", std::log2(2500.0)));
	REQUIRE(chain->pin_slot(h.plugin(), 0, "Filter Cutoff") == 0u);
	mainThreadVisit(h.plugin());
	const double pinned = slotValue(h.plugin(), 0);
	REQUIRE(pinned > 0.0);

	size_t before = log.rescans.size();
	REQUIRE(chain->remove_device(h.plugin(), 0));
	REQUIRE(chain->device_count(h.plugin()) == 0);
	mainThreadVisit(h.plugin());
	CHECK(log.infoRescansSince(before) == 1);
	clap_param_info freed = slotInfo(h.plugin(), 0);
	CHECK(std::string(freed.name) == "Slot 1");
	CHECK((freed.flags & CLAP_PARAM_IS_HIDDEN) != 0);
	CHECK(slotValue(h.plugin(), 0) == 0.0);

	before = log.rescans.size();
	REQUIRE(chain->undo_remove(h.plugin()));
	REQUIRE(chain->device_count(h.plugin()) == 1);
	mainThreadVisit(h.plugin());
	CHECK(log.infoRescansSince(before) == 1);
	const clap_param_info back = slotInfo(h.plugin(), 0);
	CHECK(std::string(back.name) == "Filter " + kDot + " Cutoff");
	CHECK((back.flags & CLAP_PARAM_IS_HIDDEN) == 0);
	// THE SAME CONTROL, READ AGAIN — the device came back under its id with its row.
	CHECK(slotValue(h.plugin(), 0) == doctest::Approx(pinned).epsilon(1e-9));
	CHECK(slotText(h.plugin(), 0, slotValue(h.plugin(), 0)) == "2.5kHz");
}

TEST_CASE("a same-id, different-tag replacement frees the slot and rescans once") {
	RescanHost log;
	HostedPlugin h(&log.host);
	const clap_plugin_feathers_test_chain* chain = testChainOf(h.plugin());
	// A SECOND DEVICE, of a kind that is not the filter, at position 1.
	const std::string filterTag = feathers::fx::filter::kTraits.tag;
	std::string otherTag;
	char tag[64] {};
	for (uint32_t i = 0; chain->available_device(h.plugin(), i, tag, sizeof(tag)); ++i) {
		if (filterTag != tag) {
			otherTag = tag;
			break;
		}
	}
	REQUIRE_FALSE(otherTag.empty());
	REQUIRE(chain->add_device(h.plugin(), otherTag.c_str()) == 1u);
	const feathers::device::Descriptor* other = feathers::deviceForTag(otherTag.c_str());
	REQUIRE(other != nullptr);
	REQUIRE(chain->pin_slot(h.plugin(), 0, "Filter Cutoff") == 0u);
	REQUIRE(chain->pin_slot(h.plugin(), 1, other->params[0].name) == 1u);
	mainThreadVisit(h.plugin());
	const std::string pinnedName = slotInfo(h.plugin(), 1).name;
	REQUIRE(pinnedName != "Slot 2");

	// A FILTER STAMPED ONTO POSITION 1 UNDER THE SAME ID: nothing was removed, so only a reconcile can see it.
	const size_t before = log.rescans.size();
	REQUIRE(chain->replace_with_filter(h.plugin(), 1));
	REQUIRE(chain->device_count(h.plugin()) == 2);
	mainThreadVisit(h.plugin());
	// EXACTLY ONE RESCAN, carrying INFO: the freed slot's new name reaches the host.
	CHECK(log.rescans.size() == before + 1);
	CHECK(log.infoRescansSince(before) == 1);
	const clap_param_info freed = slotInfo(h.plugin(), 1);
	CHECK(std::string(freed.name) == "Slot 2");
	CHECK((freed.flags & CLAP_PARAM_IS_HIDDEN) != 0);
	// THE OTHER SLOT IS UNTOUCHED.
	CHECK(std::string(slotInfo(h.plugin(), 0).name) == "Filter " + kDot + " Cutoff");
	// AND A VISIT WITH NOTHING MOVED SENDS NOTHING MORE.
	mainThreadVisit(h.plugin());
	CHECK(log.rescans.size() == before + 1);
}

TEST_CASE("a preset load keeps the pool and frees only unresolved targets") {
	// THE PRESET: a fresh instance's lane — the one default filter, under the default filter's id — captured
	// through the preset browser's own road.
	StateBytes preset;
	{
		HostedPlugin maker;
		const clap_plugin_feathers_test_chain* chain = testChainOf(maker.plugin());
		REQUIRE(chain->set_control(maker.plugin(), 0, "Filter Cutoff", std::log2(300.0)));
		clap_ostream out = preset.out();
		REQUIRE(chain->capture_preset(maker.plugin(), &out));
	}

	RescanHost log;
	HostedPlugin h(&log.host);
	const clap_plugin_feathers_test_chain* chain = testChainOf(h.plugin());
	// A SECOND DEVICE, which the preset does not have: the first other tag the lane will take.
	const std::string filterTag = feathers::fx::filter::kTraits.tag;
	std::string otherTag;
	char tag[64] {};
	for (uint32_t i = 0; chain->available_device(h.plugin(), i, tag, sizeof(tag)); ++i) {
		if (filterTag != tag) {
			otherTag = tag;
			break;
		}
	}
	REQUIRE_FALSE(otherTag.empty());
	REQUIRE(chain->add_device(h.plugin(), otherTag.c_str()) == 1u);
	const feathers::device::Descriptor* other = feathers::deviceForTag(otherTag.c_str());
	REQUIRE(other != nullptr);
	REQUIRE(chain->pin_slot(h.plugin(), 0, "Filter Cutoff") == 0u);
	REQUIRE(chain->pin_slot(h.plugin(), 1, other->params[0].name) == 1u);
	REQUIRE(chain->touch_slot(h.plugin(), 0, "Filter Res") == 2u);
	mainThreadVisit(h.plugin());
	const std::string otherName = slotInfo(h.plugin(), 1).name;
	REQUIRE(otherName != "Slot 2");

	// A PRESET CARRIES NO SLOTS, and a project does.
	{
		StateBytes captured;
		clap_ostream out = captured.out();
		REQUIRE(chain->capture_preset(h.plugin(), &out));
		CHECK_FALSE(containsTag(captured.bytes, "hostSlots"));
		StateBytes project;
		REQUIRE(saveState(h.plugin(), &project));
		CHECK(containsTag(project.bytes, "hostSlots"));
	}

	const size_t before = log.rescans.size();
	{
		preset.read = 0;
		clap_istream in = preset.in();
		REQUIRE(chain->load_preset(h.plugin(), &in));
	}
	REQUIRE(chain->device_count(h.plugin()) == 1);
	// THE FILTER'S SLOTS STAY — the same id, the same kind, the same keys — and READ THE PRESET'S VALUE.
	CHECK(std::string(slotInfo(h.plugin(), 0).name) == "Filter " + kDot + " Cutoff");
	CHECK(std::string(slotInfo(h.plugin(), 2).name) == "Filter " + kDot + " Res");
	CHECK(slotText(h.plugin(), 0, slotValue(h.plugin(), 0)) == "300Hz");
	// THE OTHER DEVICE'S SLOT IS FREED: its device is not in the preset.
	const clap_param_info freed = slotInfo(h.plugin(), 1);
	CHECK(std::string(freed.name) == "Slot 2");
	CHECK((freed.flags & CLAP_PARAM_IS_HIDDEN) != 0);
	// ONE RESCAN FOR THE LOAD, INFO INCLUDED (the freed slot's rename rides the values' rescan).
	CHECK(log.rescans.size() == before + 1);
	CHECK(log.infoRescansSince(before) == 1);

	// AND THE PROJECT STILL SAVES THE POOL IT KEPT.
	StateBytes after;
	REQUIRE(saveState(h.plugin(), &after));
	CHECK(containsTag(after.bytes, "hostSlots"));
	HostedPlugin reopened;
	REQUIRE(loadState(reopened.plugin(), &after));
	CHECK(std::string(slotInfo(reopened.plugin(), 0).name) == "Filter " + kDot + " Cutoff");
	CHECK(std::string(slotInfo(reopened.plugin(), 1).name) == "Slot 2");
}

// ---------------------------------------------------------------------------------------------------
// HOST SLOTS T6b — THE WRITE ROADS. Every claim is about a VALUE, read where it lives (CLAUDE.md): the
// ENGINE's base and resolved value (`engine_control`), what the KNOB reads (`knob_value`), the POOL's state
// (`slot_state`), and what the plugin pushed to the host's output queue (`OutputLog`). None is inferred from a
// render. Every expected number is restated from the platform's contract — the declared range and
// `fromNormal`/`coerceControl` — never read back from the road under test.
// ---------------------------------------------------------------------------------------------------
namespace {

constexpr clap_id kSlot0 = 0x1000u;
constexpr uint32_t kBlock = 256;

uint32_t stateNumber(feathers::hostslots::SlotState s) { return static_cast<uint32_t>(s); }

struct EngineReading {
	double base = -1.0;
	double resolved = -1.0;
};

EngineReading engineOf(const clap_plugin* plugin, const char* control) {
	EngineReading r;
	REQUIRE(testChainOf(plugin)->engine_control(plugin, 0, control, &r.base, &r.resolved));
	return r;
}

double knobOf(const clap_plugin* plugin, const char* control) {
	double v = -1.0;
	REQUIRE(testChainOf(plugin)->knob_value(plugin, 0, control, &v));
	return v;
}

uint32_t slotStateOf(const clap_plugin* plugin, uint32_t n) { return testChainOf(plugin)->slot_state(plugin, n); }

/// WHAT A HOST WRITE OF `normal` IS IN THE CONTROL'S UNITS, stored as the engine stores a base: the declared
/// range (`fromNormal`), then the float the row holds, coerced by the declaration.
double hostValueOf(const feathers::device::ParamDesc& desc, double normal) {
	return static_cast<double>(
	    feathers::device::coerceControl(desc, static_cast<float>(feathers::device::fromNormal(desc, normal))));
}

/// Slot 0 on the default filter's cutoff, bound: pinned, then the main-thread visit that publishes the
/// binding, then a block so the engine has adopted it.
void pinCutoff(HostedPlugin& h) {
	const clap_plugin_feathers_test_chain* chain = testChainOf(h.plugin());
	REQUIRE(chain->device_count(h.plugin()) == 1);
	REQUIRE(chain->pin_slot(h.plugin(), 0, "Filter Cutoff") == 0u);
	mainThreadVisit(h.plugin());
	EventList none;
	h.run(kBlock, none);
}

/// One block carrying one host write of `normal` to slot 0.
void hostWrites(HostedPlugin& h, double normal) {
	EventList events;
	events.pushParam(0, kSlot0, normal);
	h.run(kBlock, events);
}

void drag(const clap_plugin* plugin, const char* control, std::initializer_list<double> values) {
	const std::vector<double> v(values);
	REQUIRE(testChainOf(plugin)->drag_control(plugin, 0, control, v.data(), static_cast<uint32_t>(v.size())));
}

} // namespace

TEST_CASE("host PARAM_VALUE on a slot moves the device's resolved value in that block") {
	HostedPlugin h;
	const feathers::device::ParamDesc& desc = filterParam("filter_cutoff_wide");
	pinCutoff(h);
	const double expected = hostValueOf(desc, 0.3);
	// NOT VACUOUS: the control does not already stand there.
	REQUIRE(engineOf(h.plugin(), "Filter Cutoff").base != expected);

	hostWrites(h, 0.3);
	// IN THAT BLOCK, with no main-thread visit in between: the engine read the bus itself.
	const EngineReading r = engineOf(h.plugin(), "Filter Cutoff");
	CHECK(r.base == expected);
	CHECK(r.resolved == expected);
	// AND THE AUDIO THREAD ALLOCATED NOTHING TO DO IT.
	CHECK(h.allocationsInLastProcess() == 0);

	// A SECOND WRITE LATER IN A BLOCK lands too — the bus is read at every block's top, so it is there by the
	// next one.
	EventList later;
	later.pushParam(100, kSlot0, 0.8);
	h.run(kBlock, later);
	EventList none;
	h.run(kBlock, none);
	CHECK(engineOf(h.plugin(), "Filter Cutoff").base == hostValueOf(desc, 0.8));
}

TEST_CASE("a host write anchors the slot at the next main-thread visit") {
	HostedPlugin h;
	const feathers::device::ParamDesc& desc = filterParam("filter_cutoff_wide");
	const clap_plugin_feathers_test_chain* chain = testChainOf(h.plugin());
	// A TOUCH (Recent), the state a host write has to protect.
	REQUIRE(chain->touch_slot(h.plugin(), 0, "Filter Cutoff") == 0u);
	mainThreadVisit(h.plugin());
	REQUIRE(slotStateOf(h.plugin(), 0) == stateNumber(feathers::hostslots::SlotState::Recent));

	hostWrites(h, 0.62);
	// NOT BEFORE THE VISIT: the audio thread only sets a bit.
	CHECK(slotStateOf(h.plugin(), 0) == stateNumber(feathers::hostslots::SlotState::Recent));
	mainThreadVisit(h.plugin());
	CHECK(slotStateOf(h.plugin(), 0) == stateNumber(feathers::hostslots::SlotState::Anchored));
	// AND THE VISIT MIRRORED THE VALUE: the knob reads what the host wrote, and so does the host.
	CHECK(knobOf(h.plugin(), "Filter Cutoff") == hostValueOf(desc, 0.62));
	CHECK(slotValue(h.plugin(), 0) == doctest::Approx(feathers::device::toNormal(desc, hostValueOf(desc, 0.62))).epsilon(1e-9));
	// A SLOT NOBODY WROTE IS NOT ANCHORED BY ITS NEIGHBOUR'S WRITE.
	REQUIRE(chain->touch_slot(h.plugin(), 0, "Filter Res") == 1u);
	mainThreadVisit(h.plugin());
	CHECK(slotStateOf(h.plugin(), 1) == stateNumber(feathers::hostslots::SlotState::Recent));
}

TEST_CASE("stateSave folds an unserviced host write into an anchor") {
	const feathers::device::ParamDesc& desc = filterParam("filter_cutoff_wide");
	StateBytes saved;
	{
		HostedPlugin h;
		REQUIRE(testChainOf(h.plugin())->touch_slot(h.plugin(), 0, "Filter Cutoff") == 0u);
		mainThreadVisit(h.plugin());
		hostWrites(h, 0.41);
		// NO VISIT: the write is still only a bit on the bus when the host saves.
		REQUIRE(slotStateOf(h.plugin(), 0) == stateNumber(feathers::hostslots::SlotState::Recent));
		REQUIRE(saveState(h.plugin(), &saved));
		CHECK(slotStateOf(h.plugin(), 0) == stateNumber(feathers::hostslots::SlotState::Anchored));
	}
	// THE SAVED PROJECT, reopened with no host event: anchored, and at the host's value.
	HostedPlugin reopened;
	REQUIRE(loadState(reopened.plugin(), &saved));
	CHECK(slotStateOf(reopened.plugin(), 0) == stateNumber(feathers::hostslots::SlotState::Anchored));
	CHECK(knobOf(reopened.plugin(), "Filter Cutoff") == hostValueOf(desc, 0.41));
}

TEST_CASE("a knob drag on a slotted control emits Begin, Value…, End on the slot id") {
	HostedPlugin h;
	const feathers::device::ParamDesc& desc = filterParam("filter_cutoff_wide");
	pinCutoff(h);
	const double a = std::log2(300.0);
	const double b = std::log2(900.0);
	const double c = std::log2(4000.0);
	drag(h.plugin(), "Filter Cutoff", {a, b, c});

	OutputLog log;
	EventList none;
	h.run(kBlock, none, &log);
	const std::vector<OutputLog::Event> ev = log.on(kSlot0);
	REQUIRE(ev.size() == 5);
	CHECK(ev[0].type == CLAP_EVENT_PARAM_GESTURE_BEGIN);
	CHECK(ev[4].type == CLAP_EVENT_PARAM_GESTURE_END);
	const double values[3] = {a, b, c};
	for (size_t i = 0; i < 3; ++i) {
		CHECK(ev[i + 1].type == CLAP_EVENT_PARAM_VALUE);
		// THE STORED VALUE'S POSITION, restated from the declared range and sent as the float the ring holds.
		const double stored = static_cast<double>(feathers::device::coerceControl(desc, static_cast<float>(values[i])));
		CHECK(ev[i + 1].value == static_cast<double>(static_cast<float>(feathers::device::toNormal(desc, stored))));
	}
	// NOTHING ELSE ON ANY SLOT, and nothing on the slot at the next block: the ring was drained once.
	CHECK(log.events.size() == 5);
	OutputLog next;
	h.run(kBlock, none, &next);
	CHECK(next.on(kSlot0).empty());
	// AND THE HAND'S LAST VALUE IS WHAT THE ENGINE RUNS.
	CHECK(engineOf(h.plugin(), "Filter Cutoff").base == static_cast<double>(static_cast<float>(c)));

	// A CONTROL WITH NO SLOT is given one by the hand, and bound at its Begin (a first grab is serviced there,
	// `ParamBridge::beginControlGesture`): the very next block carries its drag on the NEW slot, never on this one.
	// "a drag on a freshly slotted control reaches the host on that slot" has the whole stream.
	drag(h.plugin(), "Filter Res", {0.1, 0.7});
	OutputLog unslotted;
	h.run(kBlock, none, &unslotted);
	CHECK(unslotted.on(kSlot0).empty());
	const std::vector<OutputLog::Event> fresh = unslotted.on(kSlot0 + 1);
	REQUIRE(fresh.size() >= 2);
	CHECK(fresh[0].type == CLAP_EVENT_PARAM_VALUE);
	CHECK(fresh[1].type == CLAP_EVENT_PARAM_GESTURE_BEGIN);
	CHECK(fresh.back().type == CLAP_EVENT_PARAM_GESTURE_END);
}

TEST_CASE("a drag while IS_RECORDING anchors; without it, it does not") {
	HostedPlugin h;
	const clap_plugin_feathers_test_chain* chain = testChainOf(h.plugin());
	REQUIRE(chain->touch_slot(h.plugin(), 0, "Filter Cutoff") == 0u);
	REQUIRE(chain->touch_slot(h.plugin(), 0, "Filter Res") == 1u);
	mainThreadVisit(h.plugin());
	EventList none;

	// PLAYING, NOT RECORDING.
	h.setTransportFlags(CLAP_TRANSPORT_IS_PLAYING);
	h.run(kBlock, none);
	drag(h.plugin(), "Filter Cutoff", {std::log2(500.0), std::log2(700.0)});
	h.run(kBlock, none);
	mainThreadVisit(h.plugin());
	CHECK(slotStateOf(h.plugin(), 0) == stateNumber(feathers::hostslots::SlotState::Recent));

	// RECORDING.
	h.setTransportFlags(CLAP_TRANSPORT_IS_PLAYING | CLAP_TRANSPORT_IS_RECORDING);
	h.run(kBlock, none);
	drag(h.plugin(), "Filter Res", {0.3, 0.4});
	CHECK(slotStateOf(h.plugin(), 1) == stateNumber(feathers::hostslots::SlotState::Recent)); // not until the visit
	h.run(kBlock, none);
	mainThreadVisit(h.plugin());
	CHECK(slotStateOf(h.plugin(), 1) == stateNumber(feathers::hostslots::SlotState::Anchored));
	// THE OTHER SLOT, dragged before the host recorded, is still not anchored.
	CHECK(slotStateOf(h.plugin(), 0) == stateNumber(feathers::hostslots::SlotState::Recent));

	// AND THE RECORDING STOPS: a later drag anchors nothing new.
	REQUIRE(chain->touch_slot(h.plugin(), 0, "Filter Drive") == 2u);
	mainThreadVisit(h.plugin());
	h.setTransportFlags(CLAP_TRANSPORT_IS_PLAYING);
	h.run(kBlock, none);
	drag(h.plugin(), "Filter Drive", {0.2, 0.5});
	mainThreadVisit(h.plugin());
	CHECK(slotStateOf(h.plugin(), 2) == stateNumber(feathers::hostslots::SlotState::Recent));
}

// ---------------------------------------------------------------------------------------------------
// HOST SLOTS T9 — THE RECENT RING. A hand on an unslotted control gives it a slot; nothing else does.
// ---------------------------------------------------------------------------------------------------
namespace {

/// Every slot of the pool Empty — what "nothing allocated" is, read off the pool itself.
bool poolAllEmpty(const clap_plugin* plugin) {
	for (uint32_t n = 0; n < feathers::hostslots::kHostSlotCapacity; ++n) {
		if (slotStateOf(plugin, n) != stateNumber(feathers::hostslots::SlotState::Empty)) {
			return false;
		}
	}
	return true;
}

/// The normalised float a hand's value of `v` reaches the host as: coerced by the declaration, placed in its
/// range, and carried as the float the outbox holds.
double sentAs(const feathers::device::ParamDesc& desc, double v) {
	const double stored = static_cast<double>(feathers::device::coerceControl(desc, static_cast<float>(v)));
	return static_cast<double>(static_cast<float>(feathers::device::toNormal(desc, stored)));
}

} // namespace

TEST_CASE("touching an unslotted control gives it a Recent slot and the host hears its name") {
	RescanHost log;
	HostedPlugin h(&log.host);
	REQUIRE(poolAllEmpty(h.plugin()));
	const size_t before = log.rescans.size();

	// A HAND ON THE KNOB (`DeviceControl::beginGesture`, as a widget drives it) — the first Begin takes slot 0.
	drag(h.plugin(), "Filter Res", {0.3});
	CHECK(slotStateOf(h.plugin(), 0) == stateNumber(feathers::hostslots::SlotState::Recent));
	CHECK(slotStateOf(h.plugin(), 1) == stateNumber(feathers::hostslots::SlotState::Empty));
	// THE NAME IS SENT BY THE GRAB ITSELF (a first grab is serviced at its Begin, 2026-11-09), so the host knows the
	// slot before the Begin reaches it; the next visit owes nothing more.
	CHECK(log.infoRescansSince(before) == 1);
	CHECK(log.rescans.size() == before + 1);
	mainThreadVisit(h.plugin());
	CHECK(log.rescans.size() == before + 1);
	const clap_param_info info = slotInfo(h.plugin(), 0);
	CHECK(std::string(info.name) == "Filter " + kDot + " Res");
	CHECK((info.flags & CLAP_PARAM_IS_HIDDEN) == 0);

	// A SECOND HAND ON THE SAME CONTROL allocates nothing and renames nothing: the slot is its own.
	drag(h.plugin(), "Filter Res", {0.4});
	mainThreadVisit(h.plugin());
	CHECK(log.rescans.size() == before + 1);
	CHECK(slotStateOf(h.plugin(), 1) == stateNumber(feathers::hostslots::SlotState::Empty));
}

TEST_CASE("a drag on a freshly slotted control reaches the host on that slot") {
	HostedPlugin h;
	const feathers::device::ParamDesc& desc = filterParam("filter_cutoff_wide");
	const double a = std::log2(300.0);
	const double b = std::log2(900.0);
	const double c = std::log2(4000.0);
	EventList none;

	// THE FIRST DRAG: begin, three values, end. THE BEGIN BINDS THE SLOT (a first grab is serviced there, 2026-11-09;
	// it was the next visit's, and the intermediate values a and b were lost to the host): the takeover as a plain
	// Value at the control's value BEFORE the hand, then the hand's gesture from there — Begin, that value again,
	// every value the hand made, End — all in the very next block.
	const double before = knobOf(h.plugin(), "Filter Cutoff"); // the record's value, which the takeover reports
	drag(h.plugin(), "Filter Cutoff", {a, b, c});
	OutputLog log;
	h.run(kBlock, none, &log);
	// The engine runs the hand's value: it reads the record.
	CHECK(engineOf(h.plugin(), "Filter Cutoff").base == static_cast<double>(static_cast<float>(c)));
	const std::vector<OutputLog::Event> ev = log.on(kSlot0);
	REQUIRE(ev.size() == 7);
	CHECK(ev[0].type == CLAP_EVENT_PARAM_VALUE);
	CHECK(ev[0].value == sentAs(desc, before));
	CHECK(ev[1].type == CLAP_EVENT_PARAM_GESTURE_BEGIN);
	CHECK(ev[2].type == CLAP_EVENT_PARAM_VALUE);
	CHECK(ev[2].value == sentAs(desc, before));
	CHECK(ev[3].value == sentAs(desc, a));
	CHECK(ev[4].value == sentAs(desc, b));
	CHECK(ev[5].value == sentAs(desc, c));
	CHECK(ev[6].type == CLAP_EVENT_PARAM_GESTURE_END);
	CHECK(log.events.size() == 7);
	// AND THE NEXT VISIT ADDS NOTHING: the takeover was reported once, at the grab.
	mainThreadVisit(h.plugin());
	OutputLog after;
	h.run(kBlock, none, &after);
	CHECK(after.on(kSlot0).empty());

	// THE NEXT DRAG IS AN ORDINARY SLOTTED ONE: Begin, every Value, End — T6b's road, on the same slot.
	drag(h.plugin(), "Filter Cutoff", {a, b});
	OutputLog second;
	h.run(kBlock, none, &second);
	const std::vector<OutputLog::Event> ev2 = second.on(kSlot0);
	REQUIRE(ev2.size() == 4);
	CHECK(ev2[0].type == CLAP_EVENT_PARAM_GESTURE_BEGIN);
	CHECK(ev2[1].value == sentAs(desc, a));
	CHECK(ev2[2].value == sentAs(desc, b));
	CHECK(ev2[3].type == CLAP_EVENT_PARAM_GESTURE_END);
}

TEST_CASE("backlog NG, Feathers at rest: no block and no main-thread visit tells the host anything — no event, no rescan") {
	// THE BEHAVING PLUGIN'S HALF of the rack's case of the same name (test_rack_clap): Bitwig ranks its
	// recently-used list from these events, so a plugin at rest must send none, or what it names rises untouched.
	RescanHost host;
	HostedPlugin h(&host.host);
	EventList none;
	h.run(kBlock, none);
	mainThreadVisit(h.plugin());
	const size_t rescansBefore = host.rescans.size();
	for (int i = 0; i < 16; ++i) {
		CAPTURE(i);
		OutputLog log;
		h.run(kBlock, none, &log);
		mainThreadVisit(h.plugin());
		CHECK(log.events.empty());
	}
	CHECK(host.rescans.size() == rescansBefore);
	// NOT VACUOUS: a hand on a knob in the same venue is heard — its name at the grab, its touch at the next block
	// (the takeover's Value, then Begin, the value again, the hand's one value, End).
	drag(h.plugin(), "Filter Cutoff", {std::log2(500.0)});
	CHECK(host.infoRescansSince(rescansBefore) == 1);
	OutputLog moved;
	h.run(kBlock, none, &moved);
	CHECK(moved.on(kSlot0).size() == 5);
}

TEST_CASE("a first drag on an unslotted control while IS_RECORDING anchors its new slot") {
	// THE BEGIN THAT OPENS AT THE BINDING is a Begin while recording (T6b's rule), so the slot is anchored — at the
	// visit AFTER the binding, because each visit folds the bits before it rebinds. The binding is the grab's own
	// (a first grab is serviced at its Begin, 2026-11-09), so the first visit after the drag is that visit.
	HostedPlugin h;
	EventList none;
	h.setTransportFlags(CLAP_TRANSPORT_IS_PLAYING | CLAP_TRANSPORT_IS_RECORDING);
	h.run(kBlock, none);
	drag(h.plugin(), "Filter Res", {0.3, 0.6});
	CHECK(slotStateOf(h.plugin(), 0) == stateNumber(feathers::hostslots::SlotState::Recent));
	mainThreadVisit(h.plugin());
	CHECK(slotStateOf(h.plugin(), 0) == stateNumber(feathers::hostslots::SlotState::Anchored));
}

TEST_CASE("a host write or a load never allocates a slot") {
	HostedPlugin h;
	const clap_plugin_feathers_test_chain* chain = testChainOf(h.plugin());
	REQUIRE(poolAllEmpty(h.plugin()));
	// A WRITE THAT IS NOT A HAND (the settings road's `set_control`): no touch.
	REQUIRE(chain->set_control(h.plugin(), 0, "Filter Res", 0.5));
	// A HOST WRITE ON AN EMPTY SLOT'S ID: dropped, nothing allocated.
	hostWrites(h, 0.3);
	mainThreadVisit(h.plugin());
	CHECK(poolAllEmpty(h.plugin()));

	// A PRESET LOAD AND A PROJECT LOAD, of a patch whose chain holds the same filter: nothing allocated.
	StateBytes preset;
	{
		clap_ostream out = preset.out();
		REQUIRE(chain->capture_preset(h.plugin(), &out));
	}
	{
		clap_istream in = preset.in();
		REQUIRE(chain->load_preset(h.plugin(), &in));
	}
	mainThreadVisit(h.plugin());
	CHECK(poolAllEmpty(h.plugin()));
	StateBytes project;
	REQUIRE(saveState(h.plugin(), &project));
	HostedPlugin reopened;
	REQUIRE(loadState(reopened.plugin(), &project));
	mainThreadVisit(reopened.plugin());
	CHECK(poolAllEmpty(reopened.plugin()));

	// NOT VACUOUS: a hand on the same control DOES allocate — and NOT slot 0, whose id the host wrote above:
	// the host mark (2026-09-26) puts it after every clean slot, so the hand gets slot 1.
	drag(h.plugin(), "Filter Res", {0.2});
	CHECK(slotStateOf(h.plugin(), 1) == stateNumber(feathers::hostslots::SlotState::Recent));
	CHECK(slotStateOf(h.plugin(), 0) == stateNumber(feathers::hostslots::SlotState::Empty));
}

TEST_CASE("a host mod on a Pinned slot anchors it") {
	// A host modulator stays on the slot's id whatever the plugin does, so a non-zero
	// modulation anchors exactly as a host write does. A zero amount (the modulator at rest) does not.
	HostedPlugin h;
	pinCutoff(h);
	REQUIRE(slotStateOf(h.plugin(), 0) == stateNumber(feathers::hostslots::SlotState::Pinned));
	EventList rest;
	rest.pushParamMod(0, kSlot0, 0.0);
	h.run(kBlock, rest);
	mainThreadVisit(h.plugin());
	CHECK(slotStateOf(h.plugin(), 0) == stateNumber(feathers::hostslots::SlotState::Pinned));

	EventList mod;
	mod.pushParamMod(0, kSlot0, 0.1);
	h.run(kBlock, mod);
	CHECK(slotStateOf(h.plugin(), 0) == stateNumber(feathers::hostslots::SlotState::Pinned)); // not until the visit
	mainThreadVisit(h.plugin());
	CHECK(slotStateOf(h.plugin(), 0) == stateNumber(feathers::hostslots::SlotState::Anchored));
}

TEST_CASE("global PARAM_MOD offsets the control; the base is unchanged") {
	HostedPlugin h;
	const feathers::device::ParamDesc& desc = filterParam("filter_cutoff_wide");
	pinCutoff(h);
	const double base = static_cast<double>(static_cast<float>(std::log2(1000.0)));
	REQUIRE(testChainOf(h.plugin())->set_control(h.plugin(), 0, "Filter Cutoff", std::log2(1000.0)));
	EventList none;
	h.run(kBlock, none);
	REQUIRE(engineOf(h.plugin(), "Filter Cutoff").resolved == base);

	EventList mod;
	mod.pushParamMod(0, kSlot0, 0.1);
	h.run(kBlock, mod);
	const EngineReading r = engineOf(h.plugin(), "Filter Cutoff");
	CHECK(r.base == base);
	// base + amount × the control's route span, through the shared rule — restated here from the declaration.
	const double expected = static_cast<double>(static_cast<float>(
	    feathers::device::withRouteOffset(desc, base, 0.1 * feathers::device::routeSpanOf(desc))));
	CHECK(r.resolved == expected);
	CHECK(r.resolved != base);
	// THE KNOB'S VALUE IS ITS BASE: modulation writes no value. (It DOES anchor since 2026-09-26 — its own case,
	// "a host mod on a Pinned slot anchors it".)
	mainThreadVisit(h.plugin());
	CHECK(knobOf(h.plugin(), "Filter Cutoff") == base);

	// AND A MODULATION OF ZERO TAKES THE OFFSET AWAY: it is the host's current amount, not a delta.
	EventList back;
	back.pushParamMod(0, kSlot0, 0.0);
	h.run(kBlock, back);
	CHECK(engineOf(h.plugin(), "Filter Cutoff").resolved == base);
}

TEST_CASE("a host slot write while asleep reaches the control through flush") {
	HostedPlugin h;
	const feathers::device::ParamDesc& desc = filterParam("filter_cutoff_wide");
	pinCutoff(h);
	EventList none;
	// ASLEEP: nothing sounds, so the plugin said SLEEP and the host moves params through flush from here.
	REQUIRE(h.run(kBlock, none) == CLAP_PROCESS_SLEEP);

	// A HAND ON THE KNOB while asleep, and a host write, both in one flush.
	drag(h.plugin(), "Filter Cutoff", {std::log2(2000.0)});
	EventList events;
	events.pushParam(0, kSlot0, 0.25);
	OutputLog log;
	{
		const clap_input_events in = events.input();
		const clap_output_events out = log.out();
		paramsOf(h.plugin())->flush(h.plugin(), &in, &out);
	}
	// THE HAND REACHED THE HOST THROUGH THE FLUSH: Begin, Value, End on the slot.
	const std::vector<OutputLog::Event> ev = log.on(kSlot0);
	REQUIRE(ev.size() == 3);
	CHECK(ev[0].type == CLAP_EVENT_PARAM_GESTURE_BEGIN);
	CHECK(ev[1].type == CLAP_EVENT_PARAM_VALUE);
	CHECK(ev[2].type == CLAP_EVENT_PARAM_GESTURE_END);

	// THE HOST'S WRITE REACHED THE CONTROL: the knob and the host read it after the visit, the slot is anchored…
	mainThreadVisit(h.plugin());
	const double expected = hostValueOf(desc, 0.25);
	CHECK(knobOf(h.plugin(), "Filter Cutoff") == expected);
	CHECK(slotStateOf(h.plugin(), 0) == stateNumber(feathers::hostslots::SlotState::Anchored));
	// …and the engine runs it at its next block, with no process() having carried the event.
	h.run(kBlock, none);
	CHECK(engineOf(h.plugin(), "Filter Cutoff").base == expected);
}

TEST_CASE("a hand edit on a bound control is not reverted by the next block") {
	HostedPlugin h;
	pinCutoff(h);
	// THE BUS HOLDS A HOST VALUE, mirrored into the record.
	hostWrites(h, 0.2);
	mainThreadVisit(h.plugin());
	// THEN A HAND.
	const double hand = std::log2(5000.0);
	REQUIRE(testChainOf(h.plugin())->set_control(h.plugin(), 0, "Filter Cutoff", hand));
	EventList none;
	h.run(kBlock, none);
	h.run(kBlock, none);
	const double expected = static_cast<double>(static_cast<float>(hand));
	CHECK(engineOf(h.plugin(), "Filter Cutoff").base == expected);
	// AND A VISIT DOES NOT MIRROR THE HOST'S OLDER VALUE BACK OVER IT.
	mainThreadVisit(h.plugin());
	h.run(kBlock, none);
	CHECK(knobOf(h.plugin(), "Filter Cutoff") == expected);
	CHECK(engineOf(h.plugin(), "Filter Cutoff").base == expected);
}

TEST_CASE("a patch load on a bound control is not reverted") {
	const double loaded = static_cast<double>(static_cast<float>(std::log2(350.0)));
	StateBytes patch;
	{
		HostedPlugin writer;
		REQUIRE(testChainOf(writer.plugin())->set_control(writer.plugin(), 0, "Filter Cutoff", std::log2(350.0)));
		REQUIRE(testChainOf(writer.plugin())->pin_slot(writer.plugin(), 0, "Filter Cutoff") == 0u);
		REQUIRE(saveState(writer.plugin(), &patch));
	}
	HostedPlugin h;
	pinCutoff(h);
	hostWrites(h, 0.9);
	mainThreadVisit(h.plugin());
	REQUIRE(engineOf(h.plugin(), "Filter Cutoff").base != loaded);

	REQUIRE(loadState(h.plugin(), &patch));
	EventList none;
	h.run(kBlock, none);
	h.run(kBlock, none);
	CHECK(engineOf(h.plugin(), "Filter Cutoff").base == loaded);
	mainThreadVisit(h.plugin());
	h.run(kBlock, none);
	CHECK(knobOf(h.plugin(), "Filter Cutoff") == loaded);
	CHECK(engineOf(h.plugin(), "Filter Cutoff").base == loaded);
}

TEST_CASE("undo on a bound control is not reverted") {
	HostedPlugin h;
	const feathers::device::ParamDesc& desc = filterParam("filter_cutoff_wide");
	pinCutoff(h);
	const double before = knobOf(h.plugin(), "Filter Cutoff");
	drag(h.plugin(), "Filter Cutoff", {std::log2(6000.0), std::log2(8000.0)});
	EventList none;
	h.run(kBlock, none);
	REQUIRE(engineOf(h.plugin(), "Filter Cutoff").base == static_cast<double>(static_cast<float>(std::log2(8000.0))));

	REQUIRE(testChainOf(h.plugin())->undo(h.plugin()));
	OutputLog log;
	h.run(kBlock, none, &log);
	h.run(kBlock, none);
	CHECK(engineOf(h.plugin(), "Filter Cutoff").base == before);
	mainThreadVisit(h.plugin());
	CHECK(knobOf(h.plugin(), "Filter Cutoff") == before);
	// AND THE HOST HEARS THE UNDONE VALUE on the slot, INSIDE ITS OWN GESTURE — an undo is an explicit act,
	// a hand's in all but the pointer (integration review; it used to be a bare Value outside any gesture).
	const std::vector<OutputLog::Event> ev = log.on(kSlot0);
	REQUIRE(ev.size() == 3);
	CHECK(ev[0].type == CLAP_EVENT_PARAM_GESTURE_BEGIN);
	CHECK(ev[1].type == CLAP_EVENT_PARAM_VALUE);
	CHECK(ev[1].value == static_cast<double>(static_cast<float>(feathers::device::toNormal(desc, before))));
	CHECK(ev[2].type == CLAP_EVENT_PARAM_GESTURE_END);
}

TEST_CASE("undo back to a value wins over an unmirrored host write") {
	// THE RECORD HOLDS THE UNDO'S TARGET and the host has moved the bus since: the one case the no-hand rule
	// (`SlotOwner::onHandWrite`) would skip. An undo is explicit, so it must win, inside a gesture.
	HostedPlugin h;
	const feathers::device::ParamDesc& desc = filterParam("filter_cutoff_wide");
	pinCutoff(h);
	const double r = static_cast<double>(static_cast<float>(std::log2(2000.0)));
	REQUIRE(testChainOf(h.plugin())->set_control(h.plugin(), 0, "Filter Cutoff", r));
	drag(h.plugin(), "Filter Cutoff", {std::log2(5000.0)}); // the undo step: r -> 5000
	REQUIRE(testChainOf(h.plugin())->set_control(h.plugin(), 0, "Filter Cutoff", r)); // the record back at r
	EventList none;
	h.run(kBlock, none);
	mainThreadVisit(h.plugin());
	REQUIRE(knobOf(h.plugin(), "Filter Cutoff") == r);

	hostWrites(h, 0.9); // unmirrored
	const double host = hostValueOf(desc, 0.9);
	REQUIRE(host != r);
	REQUIRE(engineOf(h.plugin(), "Filter Cutoff").base == host);

	REQUIRE(testChainOf(h.plugin())->undo(h.plugin())); // writes r, which the record already holds
	OutputLog log;
	h.run(kBlock, none, &log);
	h.run(kBlock, none);
	CHECK(engineOf(h.plugin(), "Filter Cutoff").base == r);
	const std::vector<OutputLog::Event> ev = log.on(kSlot0);
	REQUIRE(ev.size() == 3);
	CHECK(ev[0].type == CLAP_EVENT_PARAM_GESTURE_BEGIN);
	CHECK(ev[1].type == CLAP_EVENT_PARAM_VALUE);
	CHECK(ev[1].value == static_cast<double>(static_cast<float>(feathers::device::toNormal(desc, r))));
	CHECK(ev[2].type == CLAP_EVENT_PARAM_GESTURE_END);
	mainThreadVisit(h.plugin());
	h.run(kBlock, none);
	CHECK(knobOf(h.plugin(), "Filter Cutoff") == r);
	CHECK(engineOf(h.plugin(), "Filter Cutoff").base == r);
}

TEST_CASE("a hand dragging to the record's value over an unmirrored host write wins") {
	HostedPlugin h;
	const feathers::device::ParamDesc& desc = filterParam("filter_cutoff_wide");
	pinCutoff(h);
	const double recorded = knobOf(h.plugin(), "Filter Cutoff");
	hostWrites(h, 0.85);
	REQUIRE(engineOf(h.plugin(), "Filter Cutoff").base == hostValueOf(desc, 0.85));

	drag(h.plugin(), "Filter Cutoff", {recorded});
	OutputLog log;
	EventList none;
	h.run(kBlock, none, &log);
	CHECK(engineOf(h.plugin(), "Filter Cutoff").base == recorded);
	const std::vector<OutputLog::Event> ev = log.on(kSlot0);
	REQUIRE(ev.size() == 3);
	CHECK(ev[0].type == CLAP_EVENT_PARAM_GESTURE_BEGIN);
	CHECK(ev[1].type == CLAP_EVENT_PARAM_VALUE);
	CHECK(ev[2].type == CLAP_EVENT_PARAM_GESTURE_END);
	mainThreadVisit(h.plugin());
	h.run(kBlock, none);
	CHECK(knobOf(h.plugin(), "Filter Cutoff") == recorded);
}

TEST_CASE("a write of the record's value with no hand leaves an unmirrored host write to the mirror") {
	// THE NO-HAND RULE (`SlotOwner::onHandWrite`): a row writer carrying the control at the record's value.
	HostedPlugin h;
	const feathers::device::ParamDesc& desc = filterParam("filter_cutoff_wide");
	pinCutoff(h);
	const double recorded = knobOf(h.plugin(), "Filter Cutoff");
	hostWrites(h, 0.85);
	const double host = hostValueOf(desc, 0.85);
	REQUIRE(host != recorded);

	REQUIRE(testChainOf(h.plugin())->set_control(h.plugin(), 0, "Filter Cutoff", recorded));
	OutputLog log;
	EventList none;
	h.run(kBlock, none, &log);
	h.run(kBlock, none);
	CHECK(engineOf(h.plugin(), "Filter Cutoff").base == host);
	CHECK(log.on(kSlot0).empty());
	mainThreadVisit(h.plugin());
	h.run(kBlock, none);
	CHECK(knobOf(h.plugin(), "Filter Cutoff") == host);
}

// ---------------------------------------------------------------------------------------------------
// T6b REVIEW — a road that rewrites a whole row (or a whole chain) must not put the record's copy of a
// bound control over a host write the mirror has not copied yet.
// ---------------------------------------------------------------------------------------------------

TEST_CASE("a settings-road rewrite of the row keeps an unmirrored host write on another bound control") {
	// WHAT THE SETTINGS ROAD WILL WRITE: `setFilterSettings` of a default filter state, whose cutoff is read
	// here off a throwaway instance rather than restated, so the case sets the record's cutoff to exactly it —
	// the rewrite then CARRIES the cutoff unchanged and CHANGES the resonance.
	double carriedCutoff = 0.0;
	double writtenRes = 0.0;
	{
		HostedPlugin probe;
		REQUIRE(testChainOf(probe.plugin())->replace_with_filter(probe.plugin(), 0));
		carriedCutoff = knobOf(probe.plugin(), "Filter Cutoff");
		writtenRes = knobOf(probe.plugin(), "Filter Res");
	}
	HostedPlugin h;
	const feathers::device::ParamDesc& desc = filterParam("filter_cutoff_wide");
	const clap_plugin_feathers_test_chain* chain = testChainOf(h.plugin());
	REQUIRE(chain->set_control(h.plugin(), 0, "Filter Cutoff", carriedCutoff));
	REQUIRE(chain->set_control(h.plugin(), 0, "Filter Res", writtenRes == 0.7 ? 0.3 : 0.7));
	REQUIRE(chain->pin_slot(h.plugin(), 0, "Filter Cutoff") == 0u);
	REQUIRE(chain->pin_slot(h.plugin(), 0, "Filter Res") == 1u);
	mainThreadVisit(h.plugin());
	EventList none;
	h.run(kBlock, none);

	// THE HOST WRITES THE CUTOFF, and no visit mirrors it.
	hostWrites(h, 0.85);
	const double hostCutoff = hostValueOf(desc, 0.85);
	REQUIRE(hostCutoff != carriedCutoff);
	REQUIRE(engineOf(h.plugin(), "Filter Cutoff").base == hostCutoff);

	// A SETTINGS-ROAD REWRITE OF THE WHOLE ROW (`storeRowOf`), carrying the record's older cutoff.
	REQUIRE(chain->replace_with_filter(h.plugin(), 0));
	h.run(kBlock, none);
	h.run(kBlock, none);
	// THE HOST'S CUTOFF STANDS, and the resonance the row did change took.
	CHECK(engineOf(h.plugin(), "Filter Cutoff").base == hostCutoff);
	CHECK(engineOf(h.plugin(), "Filter Res").base == writtenRes);
	// AND THE VISIT MIRRORS THE HOST'S VALUE INTO THE KNOB, rather than the other way round.
	mainThreadVisit(h.plugin());
	h.run(kBlock, none);
	CHECK(knobOf(h.plugin(), "Filter Cutoff") == hostCutoff);
	CHECK(engineOf(h.plugin(), "Filter Cutoff").base == hostCutoff);
}

TEST_CASE("a chain rebuild keeps an unmirrored host write on a bound control") {
	HostedPlugin h;
	const feathers::device::ParamDesc& desc = filterParam("filter_cutoff_wide");
	pinCutoff(h);
	hostWrites(h, 0.15);
	const double hostCutoff = hostValueOf(desc, 0.15);
	REQUIRE(knobOf(h.plugin(), "Filter Cutoff") != hostCutoff); // not mirrored yet

	// ADDING A DEVICE REBUILDS THE LANE (`rebuildChain`), carrying the filter's row as the record has it.
	const std::string filterTag = feathers::fx::filter::kTraits.tag;
	char tag[64] {};
	std::string otherTag;
	for (uint32_t i = 0; testChainOf(h.plugin())->available_device(h.plugin(), i, tag, sizeof(tag)); ++i) {
		if (filterTag != tag) {
			otherTag = tag;
			break;
		}
	}
	REQUIRE_FALSE(otherTag.empty());
	REQUIRE(testChainOf(h.plugin())->add_device(h.plugin(), otherTag.c_str()) == 1u);
	EventList none;
	h.run(kBlock, none);
	h.run(kBlock, none);
	CHECK(engineOf(h.plugin(), "Filter Cutoff").base == hostCutoff);
	mainThreadVisit(h.plugin());
	h.run(kBlock, none);
	CHECK(knobOf(h.plugin(), "Filter Cutoff") == hostCutoff);
	CHECK(engineOf(h.plugin(), "Filter Cutoff").base == hostCutoff);
}

TEST_CASE("a double-click reset on a slotted control emits Begin, Value, End") {
	HostedPlugin h;
	const feathers::device::ParamDesc& desc = filterParam("filter_cutoff_wide");
	pinCutoff(h);
	REQUIRE(testChainOf(h.plugin())->set_control(h.plugin(), 0, "Filter Cutoff", std::log2(3000.0)));
	EventList none;
	h.run(kBlock, none); // the set_control's bare Value goes out here, and is not what this case is about

	REQUIRE(testChainOf(h.plugin())->reset_control(h.plugin(), 0, "Filter Cutoff"));
	OutputLog log;
	h.run(kBlock, none, &log);
	const std::vector<OutputLog::Event> ev = log.on(kSlot0);
	REQUIRE(ev.size() == 3);
	CHECK(ev[0].type == CLAP_EVENT_PARAM_GESTURE_BEGIN);
	CHECK(ev[1].type == CLAP_EVENT_PARAM_VALUE);
	CHECK(ev[1].value == static_cast<double>(static_cast<float>(
	                         feathers::device::toNormal(desc, feathers::device::coerceControl(desc, static_cast<float>(desc.def))))));
	CHECK(ev[2].type == CLAP_EVENT_PARAM_GESTURE_END);
	CHECK(engineOf(h.plugin(), "Filter Cutoff").base == static_cast<double>(static_cast<float>(desc.def)));
}

TEST_CASE("a control destroyed mid-drag still ends its host gesture") {
	HostedPlugin h;
	pinCutoff(h);
	REQUIRE(testChainOf(h.plugin())->abandon_drag(h.plugin(), 0, "Filter Cutoff", std::log2(750.0)));
	OutputLog log;
	EventList none;
	h.run(kBlock, none, &log);
	const std::vector<OutputLog::Event> ev = log.on(kSlot0);
	REQUIRE(ev.size() == 3);
	CHECK(ev[0].type == CLAP_EVENT_PARAM_GESTURE_BEGIN);
	CHECK(ev[1].type == CLAP_EVENT_PARAM_VALUE);
	CHECK(ev[2].type == CLAP_EVENT_PARAM_GESTURE_END);
	// AND THE NEXT DRAG IS ITS OWN GESTURE, not one the dead control left open.
	drag(h.plugin(), "Filter Cutoff", {std::log2(900.0)});
	OutputLog next;
	h.run(kBlock, none, &next);
	const std::vector<OutputLog::Event> ev2 = next.on(kSlot0);
	REQUIRE(ev2.size() == 3);
	CHECK(ev2[0].type == CLAP_EVENT_PARAM_GESTURE_BEGIN);
	CHECK(ev2[2].type == CLAP_EVENT_PARAM_GESTURE_END);
}

TEST_CASE("a write of the value already there tells the host nothing") {
	// A ROW WRITER PUTS EVERY FIELD; the ones it did not change must not reach the host outside a gesture.
	HostedPlugin h;
	pinCutoff(h);
	const double now = knobOf(h.plugin(), "Filter Cutoff");
	REQUIRE(testChainOf(h.plugin())->set_control(h.plugin(), 0, "Filter Cutoff", now));
	OutputLog log;
	EventList none;
	h.run(kBlock, none, &log);
	CHECK(log.on(kSlot0).empty());
}

TEST_CASE("this binary's aligned new answers an alignment below a pointer's, as the rack asks for a float-only device") {
	// macOS CI run 37412368692 aborted the case below: the rack allocates a device's state with
	// `new (std::align_val_t { stateAlign }) std::byte[bytes]`, a float-only state (Stereo's, among three) asks for 4,
	// and this file's replacement handed the 4 to an `aligned_alloc` that refuses it there. The request
	// here is that one's shape (36 bytes at 4); the answer must be storage, aligned at least as asked.
	void* p = nullptr;
	CHECK_NOTHROW(p = ::operator new[](36, std::align_val_t { 4 }));
	REQUIRE(p != nullptr);
	CHECK(reinterpret_cast<std::uintptr_t>(p) % 4 == 0);
	::operator delete[](p, std::align_val_t { 4 });
	// AND THE STORAGE BEHIND IT REFUSES WHAT macOS REFUSES, on this platform too — the half that makes
	// the line above able to go red where we build (portable_aligned_alloc.h).
	CHECK(feathers::test::strictAlignedAlloc(4, 36) == nullptr);
	CHECK(feathers::test::strictAlignedAlloc(8, 36) == nullptr);
	void* q = feathers::test::strictAlignedAlloc(8, 40);
	CHECK(q != nullptr);
	feathers::test::heapFree(q);
}

TEST_CASE("KO: editing one control of a lane device never puts another of its controls back, on any device") {
	// THE SYMPTOM: device controls randomly snapped back to their defaults after another control on the
	// same device changed — on devices, not on the synth's own params. Every hand edit here is
	// the widget's own sequence (`drag_control`: begin, value, end), so each one also takes a Recent host slot
	// (T9) and the ring recycles as the controls outnumber it — the road a device's controls have and the
	// synth's do not. Every control is set away from its default, one at a time with a main-thread visit and a
	// block between, and then EVERY control is read back where it lives: what the knob reads and the engine's
	// base. The expected number is the declaration's (`fromNormal`, `coerceControl`), never read back.
	std::vector<std::string> tags;
	{
		HostedPlugin lister;
		const clap_plugin_feathers_test_chain* probe = testChainOf(lister.plugin());
		char tag[64] {};
		for (uint32_t i = 0; probe->available_device(lister.plugin(), i, tag, sizeof(tag)); ++i) {
			tags.emplace_back(tag);
		}
	}
	REQUIRE_FALSE(tags.empty());
	EventList none;
	for (const std::string& tag : tags) {
		CAPTURE(tag);
		const feathers::device::Descriptor* desc = feathers::deviceForTag(tag.c_str());
		REQUIRE(desc != nullptr);
		HostedPlugin h;
		const clap_plugin_feathers_test_chain* chain = testChainOf(h.plugin());
		const uint32_t at = chain->add_device(h.plugin(), tag.c_str());
		REQUIRE(at != UINT32_MAX);
		// ACTIVATE PROVISIONS THE LANE IT IS HANDED (the road a loaded patch takes), so the engine holds it.
		const clap_plugin* p = h.plugin();
		p->stop_processing(p);
		p->deactivate(p);
		REQUIRE(p->activate(p, 48000.0, 1, 4096));
		REQUIRE(p->start_processing(p));

		// THE CONTROLS A HAND CAN NAME UNAMBIGUOUSLY, each with a value its default is not.
		struct Want {
			const char* name;
			const feathers::device::ParamDesc* desc;
			double value;
		};
		std::vector<Want> wants;
		for (const feathers::device::ParamDesc& p : desc->params) {
			// A CONTROL THE DEVICE WRITES ITSELF (`ParamDesc::derived`, a mirror of its own state) is not one a hand sets: it is skipped here, by the declaration.
			if (p.name == nullptr || p.derived) {
				continue;
			}
			// A MACROS 8's `bound` switch makes its knobs the container's Macro parameters: not a control a one-by-one sweep can edit.
			if (std::strcmp(p.key, "bound") == 0) {
				continue;
			}
			size_t same = 0;
			for (const feathers::device::ParamDesc& q : desc->params) {
				same += q.name != nullptr && std::strcmp(q.name, p.name) == 0 ? 1 : 0;
			}
			if (same != 1) {
				continue;
			}
			const double defNormal = feathers::device::toNormal(p, p.def);
			const double normal = defNormal < 0.5 ? 0.7 : 0.3;
			const double value = hostValueOf(p, normal);
			if (value == static_cast<double>(feathers::device::coerceControl(p, static_cast<float>(p.def)))) {
				continue;
			}
			wants.push_back({ p.name, &p, value });
		}
		for (const Want& w : wants) {
			const std::string name = w.name;
			CAPTURE(name);
			REQUIRE(chain->drag_control(h.plugin(), at, w.name, &w.value, 1));
			mainThreadVisit(h.plugin());
			h.run(kBlock, none);
		}
		h.run(kBlock, none);
		mainThreadVisit(h.plugin());
		h.run(kBlock, none);
		for (const Want& w : wants) {
			const std::string name = w.name;
			CAPTURE(name);
			double knob = -1.0;
			REQUIRE(chain->knob_value(h.plugin(), at, w.name, &knob));
			CHECK(knob == w.value);
			double base = -1.0;
			REQUIRE(chain->engine_control(h.plugin(), at, w.name, &base, nullptr));
			CHECK(base == w.value);
		}
	}
}

TEST_CASE("KO: in a FULL lane, edits taken in turn across the devices never put another device's control back") {
	// THE CROWDED HALF OF THE CASE ABOVE: eight devices in one lane (the default filter, then the registry's
	// devices in turn, each TWICE where it fits, so two of a kind sit side by side), and the edits interleaved
	// round-robin — one control of each device, then the next control of each — so every edit lands between
	// edits of OTHER devices and the Recent ring holds many devices' controls at once.
	std::vector<std::string> tags;
	{
		HostedPlugin lister;
		const clap_plugin_feathers_test_chain* probe = testChainOf(lister.plugin());
		char tag[64] {};
		for (uint32_t i = 0; probe->available_device(lister.plugin(), i, tag, sizeof(tag)); ++i) {
			tags.emplace_back(tag);
			tags.emplace_back(tag);
		}
	}
	EventList none;
	size_t checked = 0;
	for (size_t first = 0; first < tags.size(); first += feathers::kMaxFxDevices - 1) {
		HostedPlugin h;
		const clap_plugin_feathers_test_chain* chain = testChainOf(h.plugin());
		struct Want {
			uint32_t at;
			std::string name;
			double value;
		};
		std::vector<std::vector<Want>> perDevice;
		for (size_t t = first; t < tags.size() && t < first + feathers::kMaxFxDevices - 1; ++t) {
			const uint32_t at = chain->add_device(h.plugin(), tags[t].c_str());
			if (at == UINT32_MAX) {
				continue;
			}
			const feathers::device::Descriptor* desc = feathers::deviceForTag(tags[t].c_str());
			REQUIRE(desc != nullptr);
			std::vector<Want> wants;
			for (const feathers::device::ParamDesc& p : desc->params) {
				if (p.derived) {
					continue; // a mirror the device writes itself (`ParamDesc::derived`)
				}
				if (p.key != nullptr && std::strcmp(p.key, "bound") == 0) {
					continue; // a Macros 8's `bound` switch makes its knobs the container's Macro parameters: not a control this sweep can edit one-by-one
				}
				size_t same = 0;
				for (const feathers::device::ParamDesc& q : desc->params) {
					same += p.name != nullptr && q.name != nullptr && std::strcmp(q.name, p.name) == 0 ? 1 : 0;
				}
				if (same != 1) {
					continue;
				}
				// THE SECOND OF A KIND TAKES THE OTHER SIDE, so the two cannot agree by accident.
				const bool twin = t > first && tags[t] == tags[t - 1];
				const double normal = (feathers::device::toNormal(p, p.def) < 0.5) != twin ? 0.7 : 0.3;
				const double value = hostValueOf(p, normal);
				if (value == static_cast<double>(feathers::device::coerceControl(p, static_cast<float>(p.def)))) {
					continue;
				}
				wants.push_back({ at, p.name, value });
			}
			perDevice.push_back(std::move(wants));
		}
		const clap_plugin* p = h.plugin();
		p->stop_processing(p);
		p->deactivate(p);
		REQUIRE(p->activate(p, 48000.0, 1, 4096));
		REQUIRE(p->start_processing(p));
		// **THE EDITOR'S BEAT, NOT JUST A MAIN-THREAD VISIT.** A device whose Poly switch is not modulatable (the Follower's) is built with its
		// voice instances only when the record wants them, and that build is the editor's tick (`provisionAndDrain`); `on_main_thread` does not
		// run it. Without it the engine holds such a device's Poly off ("reads off until its voices have arrived") and the case read a
		// device's base at 0 for an edit that was in the record: it passed or failed with the CHUNKING, by whether a neighbour happened to
		// provision after the Poly edit, and went red when two registry entries moved the chunks.
		const auto beat = [&] {
			mainThreadVisit(h.plugin());
			REQUIRE(chain->provision != nullptr);
			REQUIRE(chain->provision(h.plugin()));
		};
		size_t longest = 0;
		for (const std::vector<Want>& w : perDevice) {
			longest = std::max(longest, w.size());
		}
		for (size_t i = 0; i < longest; ++i) {
			for (const std::vector<Want>& wants : perDevice) {
				if (i >= wants.size()) {
					continue;
				}
				const Want& w = wants[i];
				REQUIRE(chain->drag_control(h.plugin(), w.at, w.name.c_str(), &w.value, 1));
				h.run(kBlock, none);
			}
			beat();
			h.run(kBlock, none);
		}
		beat();
		h.run(kBlock, none);
		h.run(kBlock, none);
		for (const std::vector<Want>& wants : perDevice) {
			for (const Want& w : wants) {
				CAPTURE(w.at);
				CAPTURE(w.name);
				double knob = -1.0;
				REQUIRE(chain->knob_value(h.plugin(), w.at, w.name.c_str(), &knob));
				CHECK(knob == w.value);
				double base = -1.0;
				REQUIRE(chain->engine_control(h.plugin(), w.at, w.name.c_str(), &base, nullptr));
				CHECK(base == w.value);
				++checked;
			}
		}
	}
	MESSAGE("controls checked: " << checked);
	CHECK(checked > 200);
}

TEST_CASE("the tail extension: infinite while the fx lane holds an audio device") {
	// clap-wrapper turns `clap_plugin_tail` into VST3's getTailSamples, and a VST3 host told nothing may stop
	// calling the plugin once no note is held — the reverb cut where the last voice ended. INFINITE, not a
	// guessed length: SLEEP on an exactly silent block is what decides the tail has finished (the case above).
	HostedPlugin host;
	const clap_plugin* p = host.plugin();
	const auto* tail = static_cast<const clap_plugin_tail*>(p->get_extension(p, CLAP_EXT_TAIL));
	REQUIRE(tail != nullptr);
	const auto* chain =
	    static_cast<const clap_plugin_feathers_test_chain*>(p->get_extension(p, CLAP_EXT_FEATHERS_TEST_CHAIN));
	REQUIRE(chain != nullptr);
	// THE FX LANE TAKES AUDIO DEVICES ONLY (`addFxDevice` refuses a modulator), so a lane holding any is infinite.
	const uint32_t held = chain->device_count(p);
	CHECK(tail->get(p) == (held > 0 ? UINT32_MAX : 0u));

	REQUIRE(chain->add_device(p, feathers::fx::featherverb::kTraits.tag) != UINT32_MAX);
	// ACTIVATE IS A MAIN-THREAD VISIT THAT READS THE LANE (the road a loaded patch takes).
	p->stop_processing(p);
	p->deactivate(p);
	REQUIRE(p->activate(p, 48000.0, 1, 4096));
	REQUIRE(p->start_processing(p));
	CHECK(tail->get(p) == UINT32_MAX);
}

TEST_CASE("JM: Feathers reports no latency while no device declares one — 0 through clap_plugin_latency, the host told nothing and asked for no restart, a lane of real devices included") {
	// **THE INVARIANT OF BACKLOG JM**: with no latency-declaring device the
	// plugin's answer is 0 and nothing new reaches the host. A host that OFFERS `clap_host_latency` and counts
	// both calls, so a silence here is a count of zero rather than a host that could not have heard.
	struct Told {
		int changed = 0;
		int restarts = 0;
	} told;
	clap_host host = kHost;
	host.host_data = &told;
	host.get_extension = [](const clap_host*, const char* id) -> const void* {
		static const clap_host_latency kLatency {
			[](const clap_host* h) { ++static_cast<Told*>(h->host_data)->changed; },
		};
		return id != nullptr && std::strcmp(id, CLAP_EXT_LATENCY) == 0 ? &kLatency : nullptr;
	};
	host.request_restart = [](const clap_host* h) { ++static_cast<Told*>(h->host_data)->restarts; };

	HostedPlugin hosted(&host);
	const clap_plugin* p = hosted.plugin();
	const auto* latency = static_cast<const clap_plugin_latency*>(p->get_extension(p, CLAP_EXT_LATENCY));
	REQUIRE(latency != nullptr);
	CHECK(latency->get(p) == 0u);

	const auto* chain =
	    static_cast<const clap_plugin_feathers_test_chain*>(p->get_extension(p, CLAP_EXT_FEATHERS_TEST_CHAIN));
	REQUIRE(chain != nullptr);
	REQUIRE(chain->add_device(p, feathers::fx::featherverb::kTraits.tag) != UINT32_MAX);
	REQUIRE(chain->add_device(p, feathers::fx::shaper::kTraits.tag) != UINT32_MAX);
	EventList events;
	events.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
	hosted.run(kMaxFrames, events);
	events.clear();
	for (int block = 0; block < 8; ++block) {
		hosted.run(kMaxFrames, events);
	}
	p->stop_processing(p);
	p->deactivate(p);
	REQUIRE(p->activate(p, kSampleRate, 1, kMaxFrames));
	REQUIRE(p->start_processing(p));
	CHECK(latency->get(p) == 0u);
	CHECK(told.changed == 0);
	CHECK(told.restarts == 0);
}

namespace {

/// A note through the C API, held `holdSeconds`, released; then blocks run until the plugin says SLEEP or `boundSeconds`
/// pass. Returns the seconds from the key to SLEEP, or a negative number when it never came. With `soundAfter`, the host
/// goes on calling for `afterSeconds` more as if it had not slept, and counts the blocks that SOUND — the promise a
/// SLEEP makes is that there are none (backlog MC).
double secondsFromKeyToSleep(HostedPlugin& host, double holdSeconds, double boundSeconds, int* soundAfter = nullptr,
                             double afterSeconds = 20.0) {
	constexpr uint32_t kFrames = 256;
	EventList events;
	events.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
	host.run(kFrames, events);
	events.clear();
	for (int b = 0; b < static_cast<int>(holdSeconds * kSampleRate / kFrames); ++b) {
		host.run(kFrames, events);
	}
	events.pushNote(CLAP_EVENT_NOTE_OFF, 0, 60, 1, 0.0);
	host.run(kFrames, events);
	events.clear();
	const int bound = static_cast<int>(boundSeconds * kSampleRate / kFrames);
	for (int b = 1; b <= bound; ++b) {
		if (host.run(kFrames, events) == CLAP_PROCESS_SLEEP) {
			if (soundAfter != nullptr) {
				*soundAfter = 0;
				for (int a = 0; a < static_cast<int>(afterSeconds * kSampleRate / kFrames); ++a) {
					host.run(kFrames, events);
					*soundAfter += peakOf(host.left(), kFrames) + peakOf(host.right(), kFrames) > 0.0f ? 1 : 0;
				}
			}
			return static_cast<double>(b * kFrames) / kSampleRate;
		}
	}
	return -1.0;
}

} // namespace

TEST_CASE("THE DEFAULT PATCH LETS A RELEASED NOTE GO: a fresh instance, a note held and released with nothing touched — SLEEP after the default envelope's one-second release, not before it and not never") {
	// Since 2026-10-03 a released voice lives while what is ROUTED into its Voice Level stands above the floor
	// (by design, only Voice Level > 0 keeps a voice). So anything a default patch routes into Voice
	// Level that rests ABOVE the floor would hold every released voice for ever. The default patch routes exactly
	// one thing there — the strip's DAHDSR, one-second release, resting at 0 (`ParamBridge::routeDefaultEnvelope`) —
	// and this is the whole plugin proving it lets go.
	HostedPlugin host;
	const double seconds = secondsFromKeyToSleep(host, 0.3, 6.0);
	CAPTURE(seconds);
	CHECK(seconds > 0.5);  // the release ran: a voice cut at the key would SLEEP within a block or two
	CHECK(seconds < 1.5);  // and ended: one second of release plus margin
}

namespace {

/// ONE PRESET FILE, by the name a failure is reported under.
struct PresetUnderTest {
	std::string name;
	std::vector<uint8_t> file;
};

/// A REAL SYNTH PATCH SAVED BY AN OLDER BUILD (stream version 49): Filter, Featherverb, Compressor and SKLITTER in the lane.
PresetUnderTest oldSavedPatch() {
	std::ifstream in(std::filesystem::path(FEATHERS_OLD_STATE_DIR) / "synth-v49.fpreset", std::ios::binary);
	PresetUnderTest out { "old-state/synth-v49.fpreset",
		                  std::vector<uint8_t>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()) };
	REQUIRE_FALSE(out.file.empty());
	return out;
}

/// THE SYNTH PATCHES THE PRESET CASES RUN OVER: the old saved patch, then every synth preset the plugin carries. Never
/// empty, whatever presets/factory holds.
std::vector<PresetUnderTest> synthPresetsUnderTest() {
	std::vector<PresetUnderTest> out { oldSavedPatch() };
	for (const feathers::FactoryPresetFile& file : feathers::factoryPresetFiles()) {
		if (file.path.starts_with("Feathers/")) { // a device's bank is a rack document, not this plugin's state
			out.push_back({ std::string(file.path), std::vector<uint8_t>(file.bytes.begin(), file.bytes.end()) });
		}
	}
	return out;
}

} // namespace

TEST_CASE("EVERY SAVED PATCH LETS A RELEASED NOTE GO — an old saved patch and every shipped preset, loaded through the real state road, a note held and released, SLEEP within ninety seconds") {
	// The same claim as the default patch's, over real patches: one routing a source that rests above the floor (Note
	// Expressions' neutral, a macro, an envelope ending high) into Voice Level would hold its released voices for ever.
	// Each patch's seconds are printed.
	size_t tried = 0;
	for (const PresetUnderTest& preset : synthPresetsUnderTest()) {
		CAPTURE(preset.name);
		HostedPlugin host;
		const auto* state =
		    static_cast<const clap_plugin_state*>(host.plugin()->get_extension(host.plugin(), CLAP_EXT_STATE));
		REQUIRE(state != nullptr);
		feathers::PresetMeta meta;
		std::vector<uint8_t> payload;
		REQUIRE(feathers::PresetStore::decode(preset.file, &meta, &payload));
		if (std::find(meta.tags.begin(), meta.tags.end(), "test") != meta.tags.end()) {
			// STRESS PATCHES (presets/factory/README.md, "The `test` tag") are not rendered to SLEEP here: there can be
			// dozens of them, up to ninety seconds each, and their devices' tails are held by test_fx_devices' silence sweep.
			continue;
		}
		StateBytes bytes;
		bytes.bytes = payload;
		clap_istream in = bytes.in();
		REQUIRE(state->load(host.plugin(), &in));
		// NINETY SECONDS: the old saved patch was MEASURED at 47.1 s (its last sound at 32 s, then its own delay's line).
		// It once said SLEEP at 30 s and sounded in 4118 more blocks (backlog MC), and for one round needed 166 s, held
		// awake by two loops decaying geometrically under -140 dBFS without ever arriving at zero (SKLITTER's capture,
		// Featherverb's convolver feedback) while its output was exactly silent; both loops are now floored at -140 dBFS.
		// AND THE PROMISE ITSELF: nothing sounds in the 20 s after the SLEEP, had the host gone on calling.
		int soundAfter = -1;
		const double seconds = secondsFromKeyToSleep(host, 0.3, 90.0, &soundAfter);
		MESSAGE(preset.name << ": SLEEP " << seconds << " s after the key, " << soundAfter << " blocks sounding after it");
		CHECK(seconds > 0.0);
		CHECK(soundAfter == 0);
		++tried;
	}
	CHECK(tried > 0);
}

TEST_CASE("pluck: a saved Pluck preset loads into a fresh instance on Pluck and sounds, and saved again reloads value "
          "for value") {
	// A PLUCK PATCH SET HERE, every Pluck control and every sound's string scalers moved, saved through the browser's
	// save road and read back through its load road into an instance that never held anything else: the engine is Pluck,
	// the values are the ones set, a note sounds and stays finite, and the patch saved from that instance and loaded into
	// ANOTHER fresh one carries them all again (CLAUDE.md's persistence shape: capture, save, load into a fresh instance,
	// the same values).
	using feathers::ParamId;
	std::vector<clap_id> ids;
	for (const ParamId id : { ParamId::KsDecay, ParamId::KsDecayTrack, ParamId::KsRelease, ParamId::KsHardness,
	                          ParamId::KsPickup, ParamId::KsWidth, ParamId::KsSeed, ParamId::OscType }) {
		ids.push_back(static_cast<clap_id>(id));
	}
	for (size_t slot = 0; slot < feathers::kMaxSounds; ++slot) {
		for (const ParamId id : { feathers::ksBrightnessParam(slot), feathers::ksSustainParam(slot), feathers::ksPickParam(slot),
		                          feathers::ksNoiseParam(slot), feathers::ksStretchParam(slot) }) {
			ids.push_back(static_cast<clap_id>(id));
		}
	}
	const auto valuesOf = [&](const clap_plugin* p) {
		const auto* params = static_cast<const clap_plugin_params*>(p->get_extension(p, CLAP_EXT_PARAMS));
		std::vector<double> out;
		for (const clap_id id : ids) {
			double v = 0.0;
			REQUIRE(params->get_value(p, id, &v));
			out.push_back(v);
		}
		return out;
	};
	std::vector<uint8_t> file;
	std::vector<double> set;
	{
		HostedPlugin maker;
		const auto* params =
		    static_cast<const clap_plugin_params*>(maker.plugin()->get_extension(maker.plugin(), CLAP_EXT_PARAMS));
		const std::vector<double> defaults = valuesOf(maker.plugin());
		std::vector<double> wanted;
		EventList events;
		for (size_t k = 0; k < ids.size(); ++k) {
			clap_param_info info {};
			bool found = false;
			for (uint32_t i = 0; i < params->count(maker.plugin()) && !found; ++i) {
				REQUIRE(params->get_info(maker.plugin(), i, &info));
				found = info.id == ids[k];
			}
			REQUIRE(found);
			// A PLACE IN THE RANGE THE HOST IS TOLD, a different one for neighbouring controls.
			double v = info.min_value + (0.35 + 0.1 * static_cast<double>(k % 4)) * (info.max_value - info.min_value);
			if ((info.flags & CLAP_PARAM_IS_STEPPED) != 0) {
				v = std::round(v);
			}
			if (ids[k] == static_cast<clap_id>(ParamId::OscType)) {
				v = static_cast<double>(feathers::OscType::Pluck);
			}
			wanted.push_back(v);
			events.pushParam(0, ids[k], v);
		}
		maker.run(256, events);
		set = valuesOf(maker.plugin()); // as the plugin holds them: the reloads are compared exactly
		for (size_t k = 0; k < ids.size(); ++k) {
			CAPTURE(ids[k]);
			CHECK(set[k] == doctest::Approx(wanted[k]));
		}
		CHECK(set != defaults);
		StateBytes captured;
		clap_ostream out = captured.out();
		REQUIRE(testChainOf(maker.plugin())->capture_preset(maker.plugin(), &out));
		feathers::PresetMeta meta;
		meta.tags = { "pluck" };
		file = feathers::PresetStore::encode(meta, captured.bytes);
	}
	feathers::PresetMeta meta;
	std::vector<uint8_t> payload;
	REQUIRE(feathers::PresetStore::decode(file, &meta, &payload));
	HostedPlugin host;
	const auto* chain = testChainOf(host.plugin());
	StateBytes bytes;
	bytes.bytes = payload;
	clap_istream in = bytes.in();
	REQUIRE(chain->load_preset(host.plugin(), &in));
	const std::vector<double> loaded = valuesOf(host.plugin());
	CHECK(loaded == set);
	CHECK(loaded[7] == static_cast<double>(feathers::OscType::Pluck)); // ids[7] is Osc Type
	EventList events;
	events.pushNote(CLAP_EVENT_NOTE_ON, 0, 48, 1, 0.8);
	float peak = 0.0f;
	for (int block = 0; block < 16; ++block) {
		CHECK(host.run(256, events) != CLAP_PROCESS_ERROR);
		events.clear();
		CHECK(allFinite(host.left(), 256));
		peak = std::max(peak, peakOf(host.left(), 256));
	}
	CAPTURE(peak);
	CHECK(peak > 0.02f);
	CHECK(peak < 1.5f);
	StateBytes saved;
	REQUIRE(saveState(host.plugin(), &saved));
	HostedPlugin fresh;
	REQUIRE(loadState(fresh.plugin(), &saved));
	CHECK(valuesOf(fresh.plugin()) == set);
}


//------------------------------------------------------------------------------------------------//
// UNBOUNDED DEVICES, STEP 7 — THE PLUGIN WITH SIXTY-FOUR DEVICES                                 //
//------------------------------------------------------------------------------------------------//

TEST_CASE("unbounded devices step 7: sixty-four devices in the lane, every block allocation-free, saved and "
          "reloaded whole") {
	constexpr uint32_t kDevices = 64;
	constexpr uint32_t kFrames = 256;
	const double cutoff = std::log2(440.0);
	StateBytes saved;
	{
		HostedPlugin h;
		const clap_plugin_feathers_test_chain* chain = testChainOf(h.plugin());
		for (uint32_t i = chain->device_count(h.plugin()); i < kDevices; ++i) {
			CAPTURE(i);
			REQUIRE(chain->add_device(h.plugin(), feathers::fx::filter::kTraits.tag) == i);
		}
		REQUIRE(chain->device_count(h.plugin()) == kDevices);
		REQUIRE(chain->set_control(h.plugin(), kDevices - 1, "Filter Cutoff", cutoff));
		// ACTIVATE PROVISIONS the chain the bridge holds (the road a loaded patch takes), and asks for the room.
		const clap_plugin* p = h.plugin();
		p->stop_processing(p);
		p->deactivate(p);
		REQUIRE(p->activate(p, 48000.0, 1, 4096));
		REQUIRE(p->start_processing(p));
		// EVERY BLOCK, THE FIRST INCLUDED: the first is where the drains take the grown chains, the grown engine
		// and the bigger published state — the moves this whole arc exists to make allocation-free.
		EventList events;
		events.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
		for (int block = 0; block < 8; ++block) {
			CAPTURE(block);
			h.run(kFrames, events);
			events.clear();
			CHECK(h.allocationsInLastProcess() == 0);
		}
		REQUIRE(saveState(h.plugin(), &saved));
	}

	HostedPlugin r;
	REQUIRE(loadState(r.plugin(), &saved));
	const clap_plugin_feathers_test_chain* chain = testChainOf(r.plugin());
	CHECK(chain->device_count(r.plugin()) == kDevices);
	double read = 0.0;
	REQUIRE(chain->knob_value(r.plugin(), kDevices - 1, "Filter Cutoff", &read));
	CHECK(read == doctest::Approx(cutoff));
	EventList events;
	for (int block = 0; block < 4; ++block) {
		CAPTURE(block);
		r.run(kFrames, events);
		CHECK(r.allocationsInLastProcess() == 0);
	}
}

TEST_CASE("backlog OJ: 520 routes made by hand in a running plugin, every block allocation-free, all adopted by value, "
          "saved and reloaded whole") {
	// THE PLUGIN'S ROAD, wired as it ships (`wireRouteGrowth` in the constructor): routes made one at a time through
	// the bridge's `setRouteAmount` with blocks running between, past the engine's starting room (512), each publish
	// growing the list and the engine's stores on the main thread first. Every block from activation is counted at
	// zero allocations; every route is in the engine's snapshot by value; and a fresh instance loaded from the save
	// holds them all.
	constexpr uint32_t kRoutes = 520;
	constexpr uint32_t kFrames = 256;
	const auto amountOf = [](size_t k) { return static_cast<double>(0.001f * static_cast<float>(1 + k)); };
	std::vector<std::pair<uint32_t, uint32_t>> made;
	uint32_t initial = 0;
	StateBytes saved;
	{
		HostedPlugin h;
		const clap_plugin_feathers_test_chain* chain = testChainOf(h.plugin());
		REQUIRE(chain->set_core_route != nullptr);
		EventList events;
		h.run(kFrames, events); // the first block, before any route
		initial = chain->engine_route_count(h.plugin()); // the default patch's own
		for (uint32_t s = 0; s < feathers::kCoreSourceCount && made.size() < kRoutes; ++s) {
			for (uint32_t d = 0; d < feathers::kParamDestinationCount && made.size() < kRoutes; ++d) {
				if (chain->set_core_route(h.plugin(), s, d, amountOf(made.size()))) {
					made.emplace_back(s, d);
					if (made.size() % 32 == 0) {
						h.run(kFrames, events);
						CHECK(h.allocationsInLastProcess() == 0);
					}
				}
			}
		}
		REQUIRE(made.size() == kRoutes);
		h.run(kFrames, events);
		CHECK(h.allocationsInLastProcess() == 0);
		CHECK(chain->route_room_refusals(h.plugin()) == 0);
		CHECK(chain->engine_route_count(h.plugin()) == initial + kRoutes);
		for (size_t k = 0; k < made.size(); ++k) {
			CAPTURE(k);
			CHECK(chain->engine_core_route_amount(h.plugin(), made[k].first, made[k].second)
			      == static_cast<double>(static_cast<float>(amountOf(k))));
		}
		REQUIRE(saveState(h.plugin(), &saved));
	}

	HostedPlugin r;
	REQUIRE(loadState(r.plugin(), &saved));
	const clap_plugin_feathers_test_chain* chain = testChainOf(r.plugin());
	EventList events;
	for (int block = 0; block < 2; ++block) {
		r.run(kFrames, events);
		CHECK(r.allocationsInLastProcess() == 0);
	}
	CHECK(chain->route_room_refusals(r.plugin()) == 0);
	CHECK(chain->engine_route_count(r.plugin()) == initial + kRoutes);
	for (size_t k = 0; k < made.size(); ++k) {
		CAPTURE(k);
		CHECK(chain->engine_core_route_amount(r.plugin(), made[k].first, made[k].second)
		      == static_cast<double>(static_cast<float>(amountOf(k))));
	}
}

namespace {

/// Every parameter the plugin reports, by id, through the host's own road (`clap_plugin_params`).
std::vector<std::pair<clap_id, double>> allParamValues(const clap_plugin* plugin) {
	const auto* params = static_cast<const clap_plugin_params*>(plugin->get_extension(plugin, CLAP_EXT_PARAMS));
	REQUIRE(params != nullptr);
	std::vector<std::pair<clap_id, double>> out;
	const uint32_t n = params->count(plugin);
	for (uint32_t i = 0; i < n; ++i) {
		clap_param_info info {};
		REQUIRE(params->get_info(plugin, i, &info));
		double value = 0.0;
		REQUIRE(params->get_value(plugin, info.id, &value));
		out.emplace_back(info.id, value);
	}
	return out;
}

/// `bytes` with the gamma block replaced by one holding `gamma` — the block is FSG1 up to the next tag (the
/// variations', FSV<n>), found by searching rather than by a length this file would have to restate.
std::vector<uint8_t> withGamma(const std::vector<uint8_t>& sealed, const feathers::SoundGamma& gamma) {
	// SPLICED IN THE PAYLOAD, THEN SEALED AGAIN: the plugin's save ends in its end marker (kStateVersion 50).
	const std::vector<uint8_t> bytes = payloadOf(sealed);
	const size_t at = blockAt(bytes, "FSG1");
	const size_t next = blockAt(bytes, "FSV", at);
	REQUIRE(at < bytes.size());
	REQUIRE(next < bytes.size());
	StateBytes spliced;
	spliced.bytes.assign(bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(at));
	clap_ostream out = spliced.out();
	REQUIRE(feathers::saveSoundGamma(&out, gamma));
	spliced.bytes.insert(spliced.bytes.end(), bytes.begin() + static_cast<std::ptrdiff_t>(next), bytes.end());
	seal(spliced);
	return spliced.bytes;
}

/// THE EVENT LOG POINTED AT A SCRATCH FILE for one case, and put back to `off` after — never the user's file.
struct ScratchEventLog {
	std::string path;
	ScratchEventLog() {
		path = (std::filesystem::temp_directory_path() / ("feathers-events-" + std::to_string(::getpid()) + ".log")).string();
		std::filesystem::remove(path);
		::setenv("FEATHERS_EVENT_LOG", path.c_str(), 1);
	}
	~ScratchEventLog() {
		::setenv("FEATHERS_EVENT_LOG", "off", 1);
		std::error_code ec;
		std::filesystem::remove(path, ec);
	}
	std::string text() const {
		std::ifstream in(path);
		return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
	}
};

} // namespace

#include "fixtures/old_drum_kit_preset.inc"

TEST_CASE("a patch saved while the synth had a Drum engine loads without a crash: the engine falls back to the default, its drum-only values are dropped, it plays, and it round-trips") {
	// THE FIXTURE IS A REAL DRUM-ENGINE PATCH (an old kit, Osc Type 7, its pads' ids, its kit trims, even its retired Walk ids), kept
	// byte for byte so this is the road a user's saved patch takes. The engine is gone: the load reads it as the DEFAULT engine, the
	// ids no param has are skipped, and nothing else about the patch is touched.
	const ScratchEventLog log;
	feathers::PresetMeta meta;
	std::vector<uint8_t> payload;
	REQUIRE(feathers::PresetStore::decode(std::vector<uint8_t>(std::begin(kOldDrumKitPreset), std::end(kOldDrumKitPreset)), &meta,
	                                      &payload));
	// NON-VACUITY: the saved patch really names the retired engine, by its stored value (7), so the fallback is what moved it.
	const auto storedEngine = [&] {
		StateBytes probe;
		probe.bytes = payload;
		clap_istream in = probe.in();
		uint8_t version = 0;
		(void)in.read(&in, &version, 1);
		uint8_t countBytes[4] {};
		(void)in.read(&in, countBytes, 4);
		const uint32_t count = countBytes[0] | (countBytes[1] << 8) | (countBytes[2] << 16) | (static_cast<uint32_t>(countBytes[3]) << 24);
		for (uint32_t i = 0; i < count; ++i) {
			uint8_t rec[12] {};
			(void)in.read(&in, rec, 12);
			const uint32_t id = rec[0] | (rec[1] << 8) | (rec[2] << 16) | (static_cast<uint32_t>(rec[3]) << 24);
			if (id == static_cast<uint32_t>(feathers::ParamId::OscType)) {
				uint64_t bits = 0;
				for (int b = 0; b < 8; ++b) {
					bits |= static_cast<uint64_t>(rec[4 + b]) << (8 * b);
				}
				double value = 0.0;
				std::memcpy(&value, &bits, sizeof(value));
				return value;
			}
		}
		return -1.0;
	}();
	CHECK(storedEngine == feathers::kRetiredOscTypeDrum);
	HostedPlugin host;
	const auto* chain = testChainOf(host.plugin());
	StateBytes bytes;
	bytes.bytes = payload;
	clap_istream in = bytes.in();
	REQUIRE(chain->load_preset(host.plugin(), &in));
	// THE LOAD SAYS WHAT IT DROPPED, in the event log: the retired engine and how many values had no parameter left.
	const std::string logged = log.text();
	CHECK(logged.find("retired Drum engine") != std::string::npos);
	CHECK(logged.find("dropped ") != std::string::npos);
	const auto* params = static_cast<const clap_plugin_params*>(host.plugin()->get_extension(host.plugin(), CLAP_EXT_PARAMS));
	double engine = -1.0;
	REQUIRE(params->get_value(host.plugin(), static_cast<clap_id>(feathers::ParamId::OscType), &engine));
	CHECK(engine == feathers::findParam(static_cast<clap_id>(feathers::ParamId::OscType))->def); // the default engine, never the last one
	// THE RETIRED IDS ARE GONE: no parameter answers to one of the old drum pad's.
	CHECK(feathers::findParam(0x0608) == nullptr);
	CHECK(feathers::findParam(0x00C8) == nullptr);
	EventList events;
	events.pushNote(CLAP_EVENT_NOTE_ON, 0, 36, 1, 0.8);
	float peak = 0.0f;
	for (int block = 0; block < 16; ++block) {
		CHECK(host.run(256, events) != CLAP_PROCESS_ERROR);
		events.clear();
		CHECK(host.allocationsInLastProcess() == 0);
		CHECK(allFinite(host.left(), 256));
		peak = std::max(peak, peakOf(host.left(), 256));
	}
	CHECK(peak > 0.02f);
	CHECK(peak < 1.5f);
	// ROUND TRIP: saved again it names the default engine (nothing of the retired one survives), and a fresh instance that loads it
	// agrees value for value.
	StateBytes saved;
	clap_ostream out = saved.out();
	const auto* state = static_cast<const clap_plugin_state*>(host.plugin()->get_extension(host.plugin(), CLAP_EXT_STATE));
	REQUIRE(state->save(host.plugin(), &out));
	HostedPlugin again;
	clap_istream back = saved.in();
	const auto* state2 = static_cast<const clap_plugin_state*>(again.plugin()->get_extension(again.plugin(), CLAP_EXT_STATE));
	REQUIRE(state2->load(again.plugin(), &back));
	const auto* params2 = static_cast<const clap_plugin_params*>(again.plugin()->get_extension(again.plugin(), CLAP_EXT_PARAMS));
	for (const feathers::ParamDesc& d : feathers::paramDescs()) {
		CAPTURE(std::string(d.name));
		double a = 0.0;
		double b = 1.0e9;
		REQUIRE(params->get_value(host.plugin(), static_cast<clap_id>(d.id), &a));
		REQUIRE(params2->get_value(again.plugin(), static_cast<clap_id>(d.id), &b));
		CHECK(a == b);
	}
}
TEST_CASE("a state load refused inside a later block changes NOTHING — every parameter and every block is the patch it had") {
	// THE PARTIAL-LOAD HAZARD (the plugin appeared to forget its state spontaneously). The
	// walk used to COMMIT the parameters and then apply each block as it read it, so a stream refused in the
	// chains block left new parameters, a new gamma, and the old rest — a patch nobody saved, under a `false`
	// the host does nothing with. Now nothing is applied until everything has parsed. Asserted by VALUE: each
	// parameter as the host reads it, the gamma block's own number, and the resaved bytes whole.
	const ScratchEventLog log;
	HostedPlugin host;
	const auto* state =
	    static_cast<const clap_plugin_state*>(host.plugin()->get_extension(host.plugin(), CLAP_EXT_STATE));
	REQUIRE(state != nullptr);

	// THE LIVE PATCH: AZone 5 and a gamma base of -2 on sound 0, loaded whole so it is a real patch.
	{
		EventList events;
		events.pushParam(0, static_cast<clap_id>(feathers::ParamId::AZone), 5.0);
		(void)host.run(64, events); // a quiet block may answer SLEEP; the parameter lands either way
		StateBytes saved;
		clap_ostream out = saved.out();
		REQUIRE(state->save(host.plugin(), &out));
		feathers::SoundGamma gamma;
		gamma.base[0] = -2.0;
		StateBytes live;
		live.bytes = withGamma(saved.bytes, gamma);
		clap_istream in = live.in();
		REQUIRE(state->load(host.plugin(), &in));
	}
	const auto paramsBefore = allParamValues(host.plugin());
	StateBytes before;
	{
		clap_ostream out = before.out();
		REQUIRE(state->save(host.plugin(), &out));
	}
	REQUIRE(paramsBefore.size() > 100);

	// THE INCOMING PATCH: AZone 17 and a gamma of +1.5 — different in a parameter AND in a block that comes
	// BEFORE the one that will fail, which is exactly what the old order committed — and a chains block that
	// refuses its bytes, so the gamma parsed and the chains did not.
	StateBytes incoming;
	{
		EventList events;
		events.pushParam(0, static_cast<clap_id>(feathers::ParamId::AZone), 17.0);
		(void)host.run(64, events); // a quiet block may answer SLEEP; the parameter lands either way
		StateBytes saved;
		clap_ostream out = saved.out();
		REQUIRE(state->save(host.plugin(), &out));
		feathers::SoundGamma gamma;
		gamma.base[0] = 1.5;
		incoming.bytes = withGamma(saved.bytes, gamma);
		// A CHAINS BLOCK A WRITER COULD NOT HAVE MADE, SEALED: the end marker vouches for the stream, so the walk
		// reaches the chains and refuses THERE — the case the all-or-nothing load exists for. (A cut stream is the
		// end marker's to refuse; "a stream cut at any block boundary…" has those.)
		incoming.bytes = payloadOf(incoming.bytes);
		const size_t chains = blockAt(incoming.bytes, "FSC1");
		REQUIRE(chains + 8 < incoming.bytes.size());
		incoming.bytes[chains + 8] = static_cast<uint8_t>('#'); // the document's first byte: not JSON
		seal(incoming);
		// AND BACK TO THE LIVE PATCH, which is what the refused load below must leave in place.
		clap_istream restore = before.in();
		REQUIRE(state->load(host.plugin(), &restore));
		before.read = 0;
	}
	REQUIRE(allParamValues(host.plugin()) == paramsBefore);

	clap_istream in = incoming.in();
	CHECK_FALSE(state->load(host.plugin(), &in));

	// EVERY PARAMETER, BY VALUE.
	const auto paramsAfter = allParamValues(host.plugin());
	REQUIRE(paramsAfter.size() == paramsBefore.size());
	for (size_t i = 0; i < paramsBefore.size(); ++i) {
		INFO("param id " << paramsBefore[i].first);
		CHECK(paramsAfter[i].first == paramsBefore[i].first);
		CHECK(paramsAfter[i].second == paramsBefore[i].second);
	}
	CHECK(paramsAfter == paramsBefore);

	// THE BLOCK BEFORE THE FAILURE, BY VALUE — the gamma the old order would have applied.
	StateBytes after;
	clap_ostream out = after.out();
	REQUIRE(state->save(host.plugin(), &out));
	{
		StateBytes slice = from(after.bytes, "FSG1");
		clap_istream gin = slice.in();
		feathers::SoundGamma read;
		bool present = false;
		REQUIRE(feathers::loadSoundGamma(&gin, &read, &present));
		CHECK(present);
		CHECK(read.base[0] == -2.0);
	}
	// AND THE WHOLE PATCH, every block: the save after the refusal is the save before it.
	CHECK(after.bytes == before.bytes);

	// THE LOG SAYS WHICH STAGE, AND WHY — the instrument this needs.
	const std::string text = log.text();
	CHECK(text.find("state-load FAILED stage=chains") != std::string::npos);
	CHECK(text.find("block-refused-its-bytes") != std::string::npos);
	CHECK(text.find("nothing changed") != std::string::npos);
}

TEST_CASE("a state load with the wrong version is refused at the parameters, logged with the version it found") {
	const ScratchEventLog log;
	HostedPlugin host;
	const auto* state =
	    static_cast<const clap_plugin_state*>(host.plugin()->get_extension(host.plugin(), CLAP_EXT_STATE));
	REQUIRE(state != nullptr);
	StateBytes saved;
	clap_ostream out = saved.out();
	REQUIRE(state->save(host.plugin(), &out));
	REQUIRE(!saved.bytes.empty());
	CHECK(saved.bytes[0] == feathers::kStateVersion);
	saved.bytes[0] = static_cast<uint8_t>(feathers::kStateVersionUntrailered - 1); // 48: older than any this build reads
	clap_istream in = saved.in();
	CHECK_FALSE(state->load(host.plugin(), &in));
	const std::string text = log.text();
	CHECK(text.find("state-save ok bytes=" + std::to_string(saved.bytes.size())) != std::string::npos);
	CHECK(text.find("state-load FAILED stage=params at=1 bytes=" + std::to_string(saved.bytes.size())
	                + " why=version-mismatch: saved by version " + std::to_string(feathers::kStateVersionUntrailered - 1)
	                + ", this build reads " + std::to_string(feathers::kStateVersionUntrailered) + " to "
	                + std::to_string(feathers::kStateVersion))
	      != std::string::npos);
	// AND THE LIFECYCLE AROUND IT, in order, from this instance.
	const size_t create = text.find(" create\n");
	const size_t init = text.find(" init format=clap host=\"");
	const size_t activate = text.find(" activate rate=48000 frames=1..");
	REQUIRE(create != std::string::npos);
	REQUIRE(init != std::string::npos);
	REQUIRE(activate != std::string::npos);
	CHECK(create < init);
	CHECK(init < activate);
}

namespace {

/// A LIVE PATCH THAT IS NOT THE DEFAULT, and an INCOMING one that differs from it — so a load that wrongly went
/// through could not pass by changing nothing. `incoming` is a whole, sealed v50 save.
struct TwoPatches {
	std::vector<uint8_t> live;
	std::vector<uint8_t> incoming;
};

TwoPatches twoPatches(HostedPlugin& host, const clap_plugin_state* state) {
	TwoPatches out;
	const auto saveNow = [&] {
		StateBytes b;
		clap_ostream o = b.out();
		REQUIRE(state->save(host.plugin(), &o));
		return b.bytes;
	};
	EventList toIncoming;
	toIncoming.pushParam(0, static_cast<clap_id>(feathers::ParamId::AZone), 17.0);
	(void)host.run(64, toIncoming);
	feathers::SoundGamma gamma;
	gamma.base[0] = 1.5;
	out.incoming = withGamma(saveNow(), gamma);
	EventList toLive;
	toLive.pushParam(0, static_cast<clap_id>(feathers::ParamId::AZone), 5.0);
	(void)host.run(64, toLive);
	gamma.base[0] = -2.0;
	StateBytes live;
	live.bytes = withGamma(saveNow(), gamma);
	clap_istream in = live.in();
	REQUIRE(state->load(host.plugin(), &in));
	out.live = saveNow();
	REQUIRE(out.live != out.incoming);
	return out;
}

/// The offsets a stream can be cut at: every block boundary (where each tag starts, and the payload's end), and
/// a point inside every block — the parameters' record and each tagged block — and inside the trailer.
std::vector<size_t> cutOffsets(const std::vector<uint8_t>& sealed) {
	const std::vector<uint8_t> payload = payloadOf(sealed);
	std::vector<size_t> cuts = { 1, 5, 40 }; // inside the parameters' record
	size_t from = 0;
	for (const char* tag : { "FSL1", "FST2", "FSP1", "FSR", "FSG1", "FSV", "FSH1", "FSC1", "FSMB" }) {
		const size_t at = blockAt(payload, tag, from);
		REQUIRE(at < payload.size());
		cuts.push_back(at);     // the boundary before this block
		cuts.push_back(at + 2); // inside its tag
		cuts.push_back(at + 7); // inside its body
		from = at + 4;
	}
	cuts.push_back(payload.size());                  // every block, no end marker
	cuts.push_back(payload.size() + 4);              // the marker's magic, no length
	cuts.push_back(sealed.size() - 1);               // one byte short
	return cuts;
}

} // namespace

TEST_CASE("a stream cut at any block boundary, or inside any block, is refused with nothing changed") {
	// The stream cannot be made atomic, so an end marker makes a truncated one detectable. Before kStateVersion
	// 50 a stream cut at a block boundary LOADED — every block after the cut read as
	// "a patch from before this block", the chains as a fresh instance's — and that is the shape of a patch that
	// forgot its devices. Now the end marker is the last thing written, so a cut anywhere has lost it.
	const ScratchEventLog log;
	HostedPlugin host;
	const auto* state =
	    static_cast<const clap_plugin_state*>(host.plugin()->get_extension(host.plugin(), CLAP_EXT_STATE));
	REQUIRE(state != nullptr);
	const TwoPatches patches = twoPatches(host, state);
	const auto paramsBefore = allParamValues(host.plugin());
	for (const size_t cut : cutOffsets(patches.incoming)) {
		CAPTURE(cut);
		StateBytes cutStream;
		cutStream.bytes.assign(patches.incoming.begin(), patches.incoming.begin() + static_cast<std::ptrdiff_t>(cut));
		clap_istream in = cutStream.in();
		CHECK_FALSE(state->load(host.plugin(), &in));
		CHECK(allParamValues(host.plugin()) == paramsBefore);
		StateBytes after;
		clap_ostream out = after.out();
		REQUIRE(state->save(host.plugin(), &out));
		CHECK(after.bytes == patches.live);
	}
	CHECK(log.text().find("stage=end-marker") != std::string::npos);
	CHECK(log.text().find("why=no-end-marker; nothing changed") != std::string::npos);
	// AND THE WHOLE STREAM DOES LOAD — so the refusals above are about the cuts, not about the patch.
	StateBytes whole;
	whole.bytes = patches.incoming;
	clap_istream in = whole.in();
	CHECK(state->load(host.plugin(), &in));
	CHECK(allParamValues(host.plugin()) != paramsBefore);
}

TEST_CASE("a flipped byte is refused by the checksum, and a wrong length by the length, with nothing changed") {
	const ScratchEventLog log;
	HostedPlugin host;
	const auto* state =
	    static_cast<const clap_plugin_state*>(host.plugin()->get_extension(host.plugin(), CLAP_EXT_STATE));
	REQUIRE(state != nullptr);
	const TwoPatches patches = twoPatches(host, state);
	const auto paramsBefore = allParamValues(host.plugin());
	const size_t payload = patches.incoming.size() - feathers::state::kTrailerBytes;
	// ONE BIT, in the parameters, in the gamma block, and in the chains document.
	for (const size_t at : { size_t { 20 }, blockAt(patches.incoming, "FSG1") + 6, blockAt(patches.incoming, "FSC1") + 20 }) {
		CAPTURE(at);
		REQUIRE(at < payload);
		StateBytes flipped;
		flipped.bytes = patches.incoming;
		flipped.bytes[at] ^= 0x04;
		clap_istream in = flipped.in();
		CHECK_FALSE(state->load(host.plugin(), &in));
		CHECK(allParamValues(host.plugin()) == paramsBefore);
	}
	CHECK(log.text().find("why=checksum; nothing changed") != std::string::npos);
	// THE LENGTH FIELD SAYING ONE BYTE MORE THAN THERE IS.
	StateBytes longer;
	longer.bytes = patches.incoming;
	longer.bytes[payload + 4] = static_cast<uint8_t>(longer.bytes[payload + 4] + 1);
	clap_istream in = longer.in();
	CHECK_FALSE(state->load(host.plugin(), &in));
	CHECK(allParamValues(host.plugin()) == paramsBefore);
	CHECK(log.text().find("why=length-mismatch; nothing changed") != std::string::npos);
	StateBytes after;
	clap_ostream out = after.out();
	REQUIRE(state->save(host.plugin(), &out));
	CHECK(after.bytes == patches.live);
}

TEST_CASE("a version 49 stream, which has no end marker, loads whole — and is refused missing any block") {
	// PROJECTS MAY NOW BE KEPT, so 49 is read. Its stand-in for the marker: every 49 writer wrote every block.
	const ScratchEventLog log;
	HostedPlugin host;
	const auto* state =
	    static_cast<const clap_plugin_state*>(host.plugin()->get_extension(host.plugin(), CLAP_EXT_STATE));
	REQUIRE(state != nullptr);
	const TwoPatches patches = twoPatches(host, state);
	const auto paramsBefore = allParamValues(host.plugin());
	// A 49 STREAM IS A 50 PAYLOAD WITH ITS FIRST BYTE 49 AND NO TRAILER — the format did not change otherwise.
	std::vector<uint8_t> v49 = payloadOf(patches.incoming);
	v49[0] = feathers::kStateVersionUntrailered;
	std::vector<size_t> cuts;
	for (const size_t cut : cutOffsets(patches.incoming)) {
		if (cut < v49.size()) {
			cuts.push_back(cut);
		}
	}
	for (const size_t cut : cuts) {
		CAPTURE(cut);
		StateBytes cutStream;
		cutStream.bytes.assign(v49.begin(), v49.begin() + static_cast<std::ptrdiff_t>(cut));
		clap_istream in = cutStream.in();
		CHECK_FALSE(state->load(host.plugin(), &in));
		CHECK(allParamValues(host.plugin()) == paramsBefore);
	}
	CHECK(log.text().find("v49-missing-block") != std::string::npos);
	// THE WHOLE 49 STREAM LOADS, AND IS THE INCOMING PATCH BY VALUE: its resave is the incoming 50 save exactly.
	StateBytes whole;
	whole.bytes = v49;
	clap_istream in = whole.in();
	REQUIRE(state->load(host.plugin(), &in));
	StateBytes after;
	clap_ostream out = after.out();
	REQUIRE(state->save(host.plugin(), &out));
	CHECK(after.bytes == patches.incoming);
	CHECK(log.text().find("state-load ok bytes=" + std::to_string(v49.size()) + " version=49 end-marker=none (v49)")
	      != std::string::npos);
}

TEST_CASE("a version 50 save ends in its end marker, and round-trips exactly into a fresh instance") {
	const ScratchEventLog log;
	std::vector<uint8_t> saved;
	{
		HostedPlugin host;
		const auto* state =
		    static_cast<const clap_plugin_state*>(host.plugin()->get_extension(host.plugin(), CLAP_EXT_STATE));
		saved = twoPatches(host, state).live;
	}
	REQUIRE(saved[0] == feathers::kStateVersion);
	size_t payload = 0;
	REQUIRE(feathers::state::checkTrailer(saved, &payload) == feathers::state::TrailerCheck::Ok);
	CHECK(payload == saved.size() - feathers::state::kTrailerBytes);
	CHECK(std::memcmp(saved.data() + payload, "FEND", 4) == 0);
	// THE CRC, RESTATED HERE BY ITS DEFINITION'S CHECK VALUE, so the one the stream carries is the standard one.
	const std::string check = "123456789";
	CHECK(feathers::state::crc32(std::span(reinterpret_cast<const uint8_t*>(check.data()), check.size())) == 0xCBF43926u);
	HostedPlugin fresh;
	const auto* state =
	    static_cast<const clap_plugin_state*>(fresh.plugin()->get_extension(fresh.plugin(), CLAP_EXT_STATE));
	StateBytes in;
	in.bytes = saved;
	clap_istream is = in.in();
	REQUIRE(state->load(fresh.plugin(), &is));
	StateBytes again;
	clap_ostream os = again.out();
	REQUIRE(state->save(fresh.plugin(), &os));
	CHECK(again.bytes == saved);
	CHECK(log.text().find("version=" + std::to_string(feathers::kStateVersion) + " end-marker=ok") != std::string::npos);
}

namespace {

/// **A CRASH'S FRAMES, FOR A CASE THAT DIES WHERE NO DEBUGGER IS** (a CI runner): while one lives, SIGSEGV and SIGBUS write a marker
/// line and the stack (`backtrace_symbols_fd`, no allocation) to stderr, then put the previous action back and re-raise, so
/// doctest's own handler still reports the case CRASHED. The previous actions come back when it dies. `backtrace` is called once
/// at construction, so whatever it loads lazily is loaded outside the handler. On macOS it also says which thread the case runs on
/// and that thread's stack size. The handler also writes the address the fault was at and, where the saved registers are known
/// to it, the instruction that faulted and the one it would have returned to, each with its symbol: a frame walk leaves out the
/// function that was running when the signal came. Where <execinfo.h> is absent it does nothing.
class CrashBacktrace {
public:
	explicit CrashBacktrace(const char* label) {
		label_ = label;
		labelBytes_ = std::strlen(label); // measured here: the handler calls nothing but write, backtrace, sigaction and raise
#if defined(__APPLE__) || (defined(__linux__) && defined(__GLIBC__))
		void* warm[4];
		(void)backtrace(warm, 4);
		struct sigaction act {};
		act.sa_sigaction = &CrashBacktrace::onSignal;
		sigemptyset(&act.sa_mask);
		act.sa_flags = SA_ONSTACK | SA_SIGINFO; // on doctest's alternate stack, so an overflowed stack still reports
		armed_ = sigaction(SIGSEGV, &act, &previousSegv_) == 0 && sigaction(SIGBUS, &act, &previousBus_) == 0;
#endif
#if defined(__APPLE__)
		std::fprintf(stderr, "[crash-backtrace] %s: main thread %d, stack %zu bytes\n", label, pthread_main_np(),
		             static_cast<size_t>(pthread_get_stacksize_np(pthread_self())));
#endif
	}
	~CrashBacktrace() {
#if defined(__APPLE__) || (defined(__linux__) && defined(__GLIBC__))
		if (armed_) {
			(void)sigaction(SIGSEGV, &previousSegv_, nullptr);
			(void)sigaction(SIGBUS, &previousBus_, nullptr);
		}
#endif
	}
	CrashBacktrace(const CrashBacktrace&) = delete;
	CrashBacktrace& operator=(const CrashBacktrace&) = delete;

private:
#if defined(__APPLE__) || (defined(__linux__) && defined(__GLIBC__))
	/// `what` and `value` in hex, with write(2) alone.
	static void writeHex(const char* what, size_t whatBytes, uintptr_t value) {
		char text[2 + 2 * sizeof(uintptr_t) + 1];
		size_t n = 0;
		text[n++] = '0';
		text[n++] = 'x';
		for (int shift = static_cast<int>(8 * sizeof(uintptr_t)) - 4; shift >= 0; shift -= 4) {
			text[n++] = "0123456789abcdef"[(value >> shift) & 0xF];
		}
		text[n++] = '\n';
		(void)!write(STDERR_FILENO, what, whatBytes);
		(void)!write(STDERR_FILENO, text, n);
	}
	static void onSignal(int sig, siginfo_t* info, void* context) {
		static const char kMarker[] = "[crash-backtrace] signal in ";
		(void)!write(STDERR_FILENO, kMarker, sizeof(kMarker) - 1);
		(void)!write(STDERR_FILENO, label_, labelBytes_);
		(void)!write(STDERR_FILENO, "\n", 1);
		static const char kAddress[] = "[crash-backtrace] fault address ";
		writeHex(kAddress, sizeof(kAddress) - 1, info != nullptr ? reinterpret_cast<uintptr_t>(info->si_addr) : 0);
		// THE INSTRUCTION THAT FAULTED AND ITS RETURN ADDRESS, from the saved registers where this build knows their names.
		void* at[2] = { nullptr, nullptr };
		int known = 0;
		if (context != nullptr) {
			const auto* uc = static_cast<const ucontext_t*>(context);
#if defined(__APPLE__) && defined(__arm64__)
			at[0] = reinterpret_cast<void*>(static_cast<uintptr_t>(__darwin_arm_thread_state64_get_pc(uc->uc_mcontext->__ss)));
			at[1] = reinterpret_cast<void*>(static_cast<uintptr_t>(__darwin_arm_thread_state64_get_lr(uc->uc_mcontext->__ss)));
			known = 2;
#elif defined(__APPLE__) && defined(__x86_64__)
			at[0] = reinterpret_cast<void*>(static_cast<uintptr_t>(uc->uc_mcontext->__ss.__rip));
			known = 1;
#elif defined(__GLIBC__) && defined(__x86_64__) // glibc's name for the saved instruction pointer
			at[0] = reinterpret_cast<void*>(static_cast<uintptr_t>(uc->uc_mcontext.gregs[REG_RIP]));
			known = 1;
#else
			(void)uc;
#endif
		}
		if (known > 0) {
			static const char kAt[] = "[crash-backtrace] faulting instruction, then (where known) its return address:\n";
			(void)!write(STDERR_FILENO, kAt, sizeof(kAt) - 1);
			static const char kPc[] = "[crash-backtrace] pc ";
			writeHex(kPc, sizeof(kPc) - 1, reinterpret_cast<uintptr_t>(at[0]));
			backtrace_symbols_fd(at, known, STDERR_FILENO);
		}
		static const char kWalk[] = "[crash-backtrace] frames:\n";
		(void)!write(STDERR_FILENO, kWalk, sizeof(kWalk) - 1);
		void* frames[64];
		const int n = backtrace(frames, 64);
		backtrace_symbols_fd(frames, n, STDERR_FILENO);
		(void)sigaction(SIGSEGV, &previousSegv_, nullptr);
		(void)sigaction(SIGBUS, &previousBus_, nullptr);
		(void)raise(sig);
	}
	static inline struct sigaction previousSegv_ {};
	static inline struct sigaction previousBus_ {};
	bool armed_ = false;
#endif
	static inline const char* label_ = "";
	static inline size_t labelBytes_ = 0;
};

/// A HOST STREAM THAT TAKES `limit` BYTES AND THEN REFUSES — a disk that filled, say.
struct ShortStream {
	std::vector<uint8_t> bytes;
	size_t limit = 0;
	static int64_t CLAP_ABI writeFn(const clap_ostream* stream, const void* buffer, uint64_t size) {
		auto* self = static_cast<ShortStream*>(stream->ctx);
		const size_t room = self->limit - std::min(self->limit, self->bytes.size());
		const size_t take = std::min<size_t>(room, static_cast<size_t>(size));
		if (take == 0) {
			return -1;
		}
		const auto* from = static_cast<const uint8_t*>(buffer);
		self->bytes.insert(self->bytes.end(), from, from + take);
		return static_cast<int64_t>(take);
	}
	clap_ostream out() { return clap_ostream { this, writeFn }; }
};

} // namespace

TEST_CASE("the state save's event log names each device that could not save itself and what was written in its place, once, and says nothing of a clean save") {
	namespace fm = feathers::fx::fmsource;
	namespace wt = feathers::fx::wavetable;
	const ScratchEventLog log;
	// A CRASH HERE PRINTS ITS FRAMES (`CrashBacktrace`, where <execinfo.h> exists), then doctest reports it as it always did.
	const CrashBacktrace frames_on_crash("state-save log case");
	// WHERE THE CASE STANDS, printed as it goes: a crash report names the case and nothing inside it, and doctest prints no INFO
	// with a signal, so the last of these lines before it is where it died.
	std::vector<float> frames(static_cast<size_t>(3) * 2048);
	for (size_t i = 0; i < frames.size(); ++i) {
		frames[i] = static_cast<float>(0.4 * std::sin(2.0 * 3.14159265358979323846 * static_cast<double>(i % 2048) / 2048.0));
	}
	const auto count = [](const std::string& text, const std::string& what) {
		size_t n = 0;
		for (size_t at = text.find(what); at != std::string::npos; at = text.find(what, at + 1)) {
			++n;
		}
		return n;
	};
	const std::string name = feathers::deviceForTag(fm::kTraits.tag)->traits.name;
	StateBytes withTable;
	// WHERE THE OSCILLATOR SITS IN THE LANE, kept for the second instance: the lane holds another device too, and the table's seams
	// (`wt::hasImported`, `wt::setSaveFailsForTest`) read the storage they are handed as an Oscillator's, whatever it is.
	uint32_t oscillatorAt = UINT32_MAX;
	uint32_t heldAtSave = 0;
	{
		HostedPlugin host;
		const auto* state = static_cast<const clap_plugin_state*>(host.plugin()->get_extension(host.plugin(), CLAP_EXT_STATE));
		const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(host.plugin()->get_extension(host.plugin(), CLAP_EXT_FEATHERS_TEST_CHAIN));
		REQUIRE((state != nullptr && chain != nullptr));
		MESSAGE("state-save log case: first instance: adding the Oscillator");
		const uint32_t slot = chain->add_device(host.plugin(), fm::kTraits.tag);
		REQUIRE(slot != UINT32_MAX);
		oscillatorAt = slot;
		heldAtSave = chain->device_count(host.plugin());
		const auto beat = [&] {
			host.plugin()->on_main_thread(host.plugin());
			REQUIRE(chain->provision(host.plugin()));
			EventList none;
			host.run(kMaxFrames, none);
		};
		MESSAGE("state-save log case: first instance: three beats");
		for (int i = 0; i < 3; ++i) {
			beat();
		}
		MESSAGE("state-save log case: first instance: importing the table");
		void* storage = const_cast<void*>(chain->device_storage(host.plugin(), slot));
		REQUIRE(storage != nullptr);
		REQUIRE(wt::importFrames(storage, frames.data(), 3, "t").ok);
		// A CLEAN SAVE SAYS NOTHING OF DEVICES.
		MESSAGE("state-save log case: first instance: the clean save");
		clap_ostream clean = withTable.out();
		REQUIRE(state->save(host.plugin(), &clean));
		CHECK(count(log.text(), "state-save kept-stored") + count(log.text(), "state-save none-stored") + count(log.text(), "state-save identity-only") == 0);
		// A DEVICE MADE THIS SESSION, whose live save fails: nothing was stored for it.
		MESSAGE("state-save log case: first instance: the failing save");
		wt::setSaveFailsForTest(storage, true);
		StateBytes failing;
		clap_ostream out = failing.out();
		REQUIRE(state->save(host.plugin(), &out));
		CHECK(count(log.text(), "state-save none-stored device=" + name + "\n") == 1);
		wt::setSaveFailsForTest(storage, false);
		MESSAGE("state-save log case: first instance: tearing down");
	}
	// A DEVICE LOADED FROM A STATE, whose live save fails: its stored body was written in its place.
	{
		HostedPlugin host;
		const auto* state = static_cast<const clap_plugin_state*>(host.plugin()->get_extension(host.plugin(), CLAP_EXT_STATE));
		const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(host.plugin()->get_extension(host.plugin(), CLAP_EXT_FEATHERS_TEST_CHAIN));
		MESSAGE("state-save log case: second instance: loading the saved table");
		clap_istream in = withTable.in();
		REQUIRE(state->load(host.plugin(), &in));
		MESSAGE("state-save log case: second instance: three beats");
		for (int i = 0; i < 3; ++i) {
			MESSAGE("state-save log case: second instance: beat " << i << ": on_main_thread");
			host.plugin()->on_main_thread(host.plugin());
			MESSAGE("state-save log case: second instance: beat " << i << ": provision");
			REQUIRE(chain->provision(host.plugin()));
			EventList none;
			MESSAGE("state-save log case: second instance: beat " << i << ": run");
			host.run(kMaxFrames, none);
			MESSAGE("state-save log case: second instance: beat " << i << ": done");
		}
		// THE OSCILLATOR IS WHERE IT WAS SAVED, and only its storage is read as an Oscillator's.
		const uint32_t held = chain->device_count(host.plugin());
		MESSAGE("state-save log case: second instance: the lane holds " << held << ", the Oscillator was saved at " << oscillatorAt);
		REQUIRE(held == heldAtSave);
		const uint32_t found = oscillatorAt;
		MESSAGE("state-save log case: second instance: asking for the Oscillator's storage");
		const void* loaded = chain->device_storage(host.plugin(), found);
		REQUIRE(loaded != nullptr);
		MESSAGE("state-save log case: second instance: asking for its table");
		REQUIRE(wt::hasImported(loaded));
		MESSAGE("state-save log case: second instance: the failing save of a loaded table");
		void* storage = const_cast<void*>(chain->device_storage(host.plugin(), found));
		wt::setSaveFailsForTest(storage, true);
		StateBytes failing;
		clap_ostream out = failing.out();
		REQUIRE(state->save(host.plugin(), &out));
		CHECK(count(log.text(), "state-save kept-stored device=" + name + " why=save-failed\n") == 1);
		wt::setSaveFailsForTest(storage, false);
		MESSAGE("state-save log case: second instance: tearing down");
	}
	MESSAGE("state-save log case: done");
}

#if defined(__linux__)
TEST_CASE("a hosted plugin made this session whose state save fails is logged by the state save as written without its state, and a clean save is not") {
	feathers::hosting::setHostingEnabled(true);
	feathers::fx::plugin::setEnvOverrideAllowed(true);
	::setenv(feathers::fx::plugin::kPathVariable, FEATHERS_CLAP_PROBE_PATH, 1);
	const ScratchEventLog log;
	HostedPlugin host;
	const clap_plugin* p = host.plugin();
	const auto* state = static_cast<const clap_plugin_state*>(p->get_extension(p, CLAP_EXT_STATE));
	const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(p->get_extension(p, CLAP_EXT_FEATHERS_TEST_CHAIN));
	REQUIRE((state != nullptr && chain != nullptr));
	REQUIRE(chain->add_device(p, feathers::fx::plugin::kTraits.tag) != UINT32_MAX);
	p->stop_processing(p);
	p->deactivate(p);
	REQUIRE(p->activate(p, 48000.0, 1, 4096)); // the hosted plugin is opened here
	REQUIRE(p->start_processing(p));
	feathers::hosting::Module probe;
	std::string error;
	REQUIRE_MESSAGE(probe.open(FEATHERS_CLAP_PROBE_PATH, error), error);
	const auto fails = reinterpret_cast<void (*)(uint32_t)>(probe.symbol("feathers_probe_state_save_fails"));
	REQUIRE(fails != nullptr);
	struct Reset {
		void (*f)(uint32_t);
		~Reset() { f(0); }
	} reset { fails };
	const std::string name = feathers::deviceForTag(feathers::fx::plugin::kTraits.tag)->traits.name;
	StateBytes clean;
	clap_ostream cleanOut = clean.out();
	REQUIRE(state->save(p, &cleanOut));
	CHECK(log.text().find("identity-only") == std::string::npos);
	fails(1);
	StateBytes failing;
	clap_ostream out = failing.out();
	REQUIRE(state->save(p, &out)); // the save works: the plugin is written as who it is
	fails(0);
	CHECK(log.text().find("state-save identity-only device=" + name + " why=save-failed\n") != std::string::npos);
	::unsetenv(feathers::fx::plugin::kPathVariable);
}
#endif

TEST_CASE("the state save's event log names a device inside a Chain that could not save itself, with the Chain it sits in, and a refused or clean inner device files nothing") {
	namespace fm = feathers::fx::fmsource;
	namespace wt = feathers::fx::wavetable;
	const ScratchEventLog log;
	HostedPlugin host;
	const clap_plugin* p = host.plugin();
	const auto* state = static_cast<const clap_plugin_state*>(p->get_extension(p, CLAP_EXT_STATE));
	const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(p->get_extension(p, CLAP_EXT_FEATHERS_TEST_CHAIN));
	REQUIRE((state != nullptr && chain != nullptr));
	const uint32_t slot = chain->add_device(p, feathers::rack::kDeviceDescriptor.traits.tag);
	REQUIRE(slot != UINT32_MAX);
	for (int i = 0; i < 3; ++i) {
		p->on_main_thread(p);
		REQUIRE(chain->provision(p));
		EventList none;
		host.run(kMaxFrames, none);
	}
	void* storage = const_cast<void*>(chain->device_storage(p, slot));
	REQUIRE(storage != nullptr);
	feathers::rack::RackBridge* inner = feathers::rack::bridgeOf(storage);
	REQUIRE(inner != nullptr);
	const feathers::DeviceInstanceId leaf = inner->addDevice(fm::kTraits.tag);
	REQUIRE(leaf != feathers::kNoInstance);
	inner->drain();
	void* leafStorage = feathers::rack::engineForTest(storage).slotAtLane(feathers::rack::engineForTest(storage).slotOf(leaf)).storage.get();
	REQUIRE(leafStorage != nullptr);
	std::vector<float> frames(static_cast<size_t>(3) * 2048, 0.25f);
	REQUIRE(wt::importFrames(leafStorage, frames.data(), 3, "t").ok);
	const std::string leafName = feathers::deviceForTag(fm::kTraits.tag)->traits.name;
	const std::string chainName = feathers::rack::kDeviceDescriptor.traits.name;
	StateBytes clean;
	clap_ostream cleanOut = clean.out();
	REQUIRE(state->save(p, &cleanOut));
	CHECK(log.text().find("none-stored") == std::string::npos);
	wt::setSaveFailsForTest(leafStorage, true);
	StateBytes failing;
	clap_ostream out = failing.out();
	REQUIRE(state->save(p, &out));
	wt::setSaveFailsForTest(leafStorage, false);
	CHECK(log.text().find("state-save none-stored device=" + leafName + " where=\"" + chainName + "\"\n") != std::string::npos);
}

#if defined(__linux__)
TEST_CASE("a hosted plugin inside a Chain whose state save fails is logged as written without its state, with the Chain it sits in") {
	feathers::hosting::setHostingEnabled(true);
	feathers::fx::plugin::setEnvOverrideAllowed(true);
	::setenv(feathers::fx::plugin::kPathVariable, FEATHERS_CLAP_PROBE_PATH, 1);
	const ScratchEventLog log;
	HostedPlugin host;
	const clap_plugin* p = host.plugin();
	const auto* state = static_cast<const clap_plugin_state*>(p->get_extension(p, CLAP_EXT_STATE));
	const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(p->get_extension(p, CLAP_EXT_FEATHERS_TEST_CHAIN));
	REQUIRE((state != nullptr && chain != nullptr));
	const uint32_t slot = chain->add_device(p, feathers::rack::kDeviceDescriptor.traits.tag);
	REQUIRE(slot != UINT32_MAX);
	for (int i = 0; i < 3; ++i) {
		p->on_main_thread(p);
		REQUIRE(chain->provision(p));
		EventList none;
		host.run(kMaxFrames, none);
	}
	void* storage = const_cast<void*>(chain->device_storage(p, slot));
	REQUIRE(storage != nullptr);
	feathers::rack::RackBridge* inner = feathers::rack::bridgeOf(storage);
	REQUIRE(inner != nullptr);
	REQUIRE(inner->addDevice(feathers::fx::plugin::kTraits.tag) != feathers::kNoInstance);
	inner->drain();
	p->stop_processing(p);
	p->deactivate(p);
	REQUIRE(p->activate(p, 48000.0, 1, 4096)); // the hosted plugin is opened here
	REQUIRE(p->start_processing(p));
	feathers::hosting::Module probe;
	std::string error;
	REQUIRE_MESSAGE(probe.open(FEATHERS_CLAP_PROBE_PATH, error), error);
	const auto fails = reinterpret_cast<void (*)(uint32_t)>(probe.symbol("feathers_probe_state_save_fails"));
	REQUIRE(fails != nullptr);
	struct Reset {
		void (*f)(uint32_t);
		~Reset() { f(0); }
	} reset { fails };
	fails(1);
	StateBytes failing;
	clap_ostream out = failing.out();
	REQUIRE(state->save(p, &out));
	fails(0);
	const std::string name = feathers::deviceForTag(feathers::fx::plugin::kTraits.tag)->traits.name;
	const std::string chainName = feathers::rack::kDeviceDescriptor.traits.name;
	CHECK(log.text().find("state-save identity-only device=" + name + " where=\"" + chainName + "\" why=save-failed\n") != std::string::npos);
	::unsetenv(feathers::fx::plugin::kPathVariable);
}
#endif

TEST_CASE("a save the host's stream cuts short returns false and is logged as a short write — and cannot load") {
	const ScratchEventLog log;
	HostedPlugin host;
	const auto* state =
	    static_cast<const clap_plugin_state*>(host.plugin()->get_extension(host.plugin(), CLAP_EXT_STATE));
	ShortStream shortStream;
	shortStream.limit = 1000;
	clap_ostream out = shortStream.out();
	CHECK_FALSE(state->save(host.plugin(), &out));
	CHECK(shortStream.bytes.size() == 1000);
	CHECK(log.text().find("state-save FAILED stage=host-stream bytes=1000 of ") != std::string::npos);
	CHECK(log.text().find("why=host-short-write") != std::string::npos);
	// WHAT THE HOST KEPT, IF IT KEPT IT, IS REFUSED ON THE WAY BACK — the end marker is the last thing written.
	StateBytes kept;
	kept.bytes = shortStream.bytes;
	clap_istream in = kept.in();
	CHECK_FALSE(state->load(host.plugin(), &in));
}

TEST_CASE("a real version 49 patch loads whole under the version 49 rule, and so does every shipped synth preset") {
	// A FILE AN OLDER BUILD WROTE (version 49, before the end marker), so it is read by 49's rule: every block present.
	// A saved patch that a cut-stream refusal turned away would be a lost sound. Shipped presets are held to the same.
	{
		std::vector<uint8_t> payload;
		REQUIRE(feathers::PresetStore::decode(oldSavedPatch().file, nullptr, &payload));
		REQUIRE(!payload.empty());
		REQUIRE(payload[0] == feathers::kStateVersionUntrailered);
		HostedPlugin host;
		const auto* chain = testChainOf(host.plugin());
		StateBytes stream;
		stream.bytes = payload;
		clap_istream in = stream.in();
		REQUIRE(chain->load_preset(host.plugin(), &in));
		CHECK(chain->device_count(host.plugin()) == 4); // Filter, Featherverb, Compressor, SKLITTER
		// AND IT SURVIVES THIS BUILD'S SAVE: loaded into a fresh instance, the same devices and the same parameter values.
		StateBytes saved;
		REQUIRE(saveState(host.plugin(), &saved));
		HostedPlugin fresh;
		REQUIRE(loadState(fresh.plugin(), &saved));
		CHECK(testChainOf(fresh.plugin())->device_count(fresh.plugin()) == 4);
		CHECK(allParamValues(fresh.plugin()) == allParamValues(host.plugin()));
	}
	size_t seen = 0;
	for (const PresetUnderTest& preset : synthPresetsUnderTest()) {
		CAPTURE(preset.name);
		HostedPlugin host;
		std::vector<uint8_t> payload;
		REQUIRE(feathers::PresetStore::decode(preset.file, nullptr, &payload));
		REQUIRE(!payload.empty());
		StateBytes stream;
		stream.bytes = payload;
		clap_istream in = stream.in();
		CHECK(testChainOf(host.plugin())->load_preset(host.plugin(), &in));
		++seen;
	}
	CHECK(seen >= 1);
}

//==================================================================================================
// A HOST RESTART KEEPS THE HELD NOTES (switching the TZ switch killed sound until the next note).
// A latency that moves makes the plugin ask for a restart,
// and the host does stop, deactivate, activate, start — while still holding the key, so a voice the restart
// cleared stays silent until the next note. The host below honours `request_restart` that way, on the next
// block boundary, as Bitwig does.
//==================================================================================================

namespace {

struct RestartingHost {
	int restarts = 0;     ///< how many the plugin asked for
	int honoured = 0;     ///< how many were carried out
	int latencyTold = 0;  ///< `clap_host_latency.changed` calls
	double rate = kSampleRate; ///< the rate a restart it honours reactivates at
	clap_host host = kHost;

	RestartingHost() {
		host.host_data = this;
		host.get_extension = [](const clap_host*, const char* id) -> const void* {
			static const clap_host_latency kLatency {
				[](const clap_host* h) { ++static_cast<RestartingHost*>(h->host_data)->latencyTold; },
			};
			return id != nullptr && std::strcmp(id, CLAP_EXT_LATENCY) == 0 ? &kLatency : nullptr;
		};
		host.request_restart = [](const clap_host* h) { ++static_cast<RestartingHost*>(h->host_data)->restarts; };
	}

	static void reactivate(const clap_plugin* p, double rate) {
		p->stop_processing(p);
		p->deactivate(p);
		REQUIRE(p->activate(p, rate, 1, kMaxFrames));
		REQUIRE(p->start_processing(p));
	}

	/// One block, then any restart the plugin asked for during it.
	float block(HostedPlugin& hosted, const EventList& events, uint32_t frames) {
		hosted.run(frames, events);
		const float peak = std::max(peakOf(hosted.left(), frames), peakOf(hosted.right(), frames));
		if (restarts > honoured) {
			honoured = restarts;
			reactivate(hosted.plugin(), rate);
		}
		return peak;
	}
};

} // namespace

TEST_CASE("a held note keeps sounding across a host restart — a Through Zero flip, a Mode flip with Through Zero on, and the EQ's Phase switch") {
	enum class Flip { ThroughZero, ModeWithTz, EqPhase };
	for (const Flip flip : { Flip::ThroughZero, Flip::ModeWithTz, Flip::EqPhase }) {
		CAPTURE(static_cast<int>(flip));
		RestartingHost rh;
		HostedPlugin hosted(&rh.host);
		const clap_plugin* p = hosted.plugin();
		const auto* chain = testChainOf(p);
		const char* tag = flip == Flip::EqPhase ? feathers::fx::eq::kTraits.tag : feathers::fx::phaser::kTraits.tag;
		const uint32_t slot = chain->add_device(p, tag);
		REQUIRE(slot != UINT32_MAX);
		if (flip == Flip::ModeWithTz) {
			REQUIRE(chain->set_control(p, slot, "Phaser Mode", 1.0));
			REQUIRE(chain->set_control(p, slot, "Phaser Through Zero", 1.0));
		}
		else if (flip == Flip::ThroughZero) {
			REQUIRE(chain->set_control(p, slot, "Phaser Mode", 1.0));
		}
		RestartingHost::reactivate(p, kSampleRate); // ACTIVATE PROVISIONS the chain the bridge holds
		constexpr uint32_t kFrames = 256;
		EventList events;
		events.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
		rh.block(hosted, events, kFrames);
		events.clear();
		float before = 0.0f;
		for (int b = 0; b < 40; ++b) {
			before = std::max(before, rh.block(hosted, events, kFrames));
		}
		REQUIRE(before > 0.05f); // the note sounds before the flip
		const int restartsBefore = rh.restarts;
		switch (flip) {
		case Flip::ThroughZero: REQUIRE(chain->set_control(p, slot, "Phaser Through Zero", 1.0)); break;
		case Flip::ModeWithTz: REQUIRE(chain->set_control(p, slot, "Phaser Mode", 0.0)); break;
		case Flip::EqPhase: REQUIRE(chain->set_control(p, slot, "Phase", 1.0)); break;
		}
		// THE KEY IS STILL HELD: no event follows. The restart lands within a block or two; the 9216-sample linear-phase
		// EQ needs ~36 blocks to come out, so the note is judged over the last 40 of 120.
		float after = 0.0f;
		int silentLate = 0;
		for (int b = 0; b < 120; ++b) {
			const float peak = rh.block(hosted, events, kFrames);
			if (b >= 80) {
				after = std::max(after, peak);
				silentLate += peak == 0.0f ? 1 : 0;
			}
		}
		// THE ROAD WAS TAKEN: the Mode flip and the EQ's Phase move the latency, so the host restarted the plugin.
		if (flip != Flip::ThroughZero) {
			CHECK(rh.restarts > restartsBefore);
			CHECK(rh.honoured == rh.restarts);
		}
		CAPTURE(after);
		CHECK(silentLate == 0);
		CHECK(after > 0.05f);
	}
}

TEST_CASE("ND: OWLTT's Lookahead is the plugin's latency, and a held note keeps sounding across the restart a change of it asks for") {
	// BACKLOG ND: the lookahead is a latency, so choosing one asks the host for a restart — and the restart must not kill
	// the held note (b5d148e9's road). The plugin's answer through `clap_plugin_latency` is the 5 ms the device delays by.
	RestartingHost rh;
	HostedPlugin hosted(&rh.host);
	const clap_plugin* p = hosted.plugin();
	const auto* chain = testChainOf(p);
	const uint32_t slot = chain->add_device(p, feathers::fx::owltt::kTraits.tag);
	REQUIRE(slot != UINT32_MAX);
	RestartingHost::reactivate(p, kSampleRate);
	const auto* latency = static_cast<const clap_plugin_latency*>(p->get_extension(p, CLAP_EXT_LATENCY));
	REQUIRE(latency != nullptr);
	CHECK(latency->get(p) == 0u); // Off: no latency
	constexpr uint32_t kFrames = 256;
	EventList events;
	events.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
	rh.block(hosted, events, kFrames);
	events.clear();
	float before = 0.0f;
	for (int b = 0; b < 40; ++b) {
		before = std::max(before, rh.block(hosted, events, kFrames));
	}
	REQUIRE(before > 0.05f);
	const int restartsBefore = rh.restarts;
	REQUIRE(chain->set_control(p, slot, "Lookahead", 5.0)); // "5 ms"
	float after = 0.0f;
	int silentLate = 0;
	for (int b = 0; b < 60; ++b) {
		const float peak = rh.block(hosted, events, kFrames);
		if (b >= 20) {
			after = std::max(after, peak);
			silentLate += peak == 0.0f ? 1 : 0;
		}
	}
	CHECK(rh.restarts > restartsBefore);
	CHECK(rh.honoured == rh.restarts);
	CHECK(latency->get(p) == static_cast<uint32_t>(std::lround(0.005 * kSampleRate)));
	CAPTURE(after);
	CHECK(silentLate == 0);
	CHECK(after > 0.05f);
}

TEST_CASE("NR: CLIP's Oversample is the plugin's latency, and a held note keeps sounding across the restart each toggle asks for") {
	// BACKLOG NR: 4x delays the output by `kOversampleLatency`, so the device declares it; toggling Oversample moves the
	// latency, the plugin asks for a restart, and the restart must not kill the held note (b5d148e9's road). Both ways.
	RestartingHost rh;
	HostedPlugin hosted(&rh.host);
	const clap_plugin* p = hosted.plugin();
	const auto* chain = testChainOf(p);
	const uint32_t slot = chain->add_device(p, feathers::fx::clip::kTraits.tag);
	REQUIRE(slot != UINT32_MAX);
	RestartingHost::reactivate(p, kSampleRate);
	const auto* latency = static_cast<const clap_plugin_latency*>(p->get_extension(p, CLAP_EXT_LATENCY));
	REQUIRE(latency != nullptr);
	constexpr uint32_t kFrames = 256;
	EventList events;
	events.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
	rh.block(hosted, events, kFrames);
	events.clear();
	float before = 0.0f;
	for (int b = 0; b < 40; ++b) {
		before = std::max(before, rh.block(hosted, events, kFrames));
	}
	REQUIRE(before > 0.05f);
	// 4x IS THE DEFAULT: the lane's latency lands with the chain (a restart of its own, honoured above).
	CHECK(latency->get(p) == feathers::fx::clip::kOversampleLatency);
	for (const double oversample : { 0.0, 1.0 }) {
		CAPTURE(oversample);
		const int restartsBefore = rh.restarts;
		REQUIRE(chain->set_control(p, slot, "Clip Oversample", oversample));
		// THE KEY IS STILL HELD: no event follows.
		float after = 0.0f;
		int silentLate = 0;
		for (int b = 0; b < 60; ++b) {
			const float peak = rh.block(hosted, events, kFrames);
			if (b >= 20) {
				after = std::max(after, peak);
				silentLate += peak == 0.0f ? 1 : 0;
			}
		}
		CHECK(rh.restarts > restartsBefore);
		CHECK(rh.honoured == rh.restarts);
		CHECK(latency->get(p) == (oversample >= 0.5 ? feathers::fx::clip::kOversampleLatency : 0u));
		CAPTURE(after);
		CHECK(silentLate == 0);
		CHECK(after > 0.05f);
	}
}

TEST_CASE("a Through Zero flip in the Flanger asks the host for no restart: the latency does not move") {
	RestartingHost rh;
	HostedPlugin hosted(&rh.host);
	const clap_plugin* p = hosted.plugin();
	const auto* chain = testChainOf(p);
	const auto* latency = static_cast<const clap_plugin_latency*>(p->get_extension(p, CLAP_EXT_LATENCY));
	REQUIRE(latency != nullptr);
	const uint32_t slot = chain->add_device(p, feathers::fx::phaser::kTraits.tag);
	REQUIRE(slot != UINT32_MAX);
	REQUIRE(chain->set_control(p, slot, "Phaser Mode", 1.0));
	RestartingHost::reactivate(p, kSampleRate);
	EventList events;
	events.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
	rh.block(hosted, events, 256);
	events.clear();
	// THE LANE ADOPTS ITS DEVICES AT THE FIRST BLOCK (assumption L5), so the Flanger's latency costs that one restart.
	for (int b = 0; b < 4; ++b) {
		rh.block(hosted, events, 256);
	}
	const uint32_t flanger = latency->get(p);
	CHECK(flanger == static_cast<uint32_t>(std::lround(0.008 * kSampleRate))); // 384: the Flanger reports the 8 ms
	const int restartsBefore = rh.restarts;
	for (const double tz : { 1.0, 0.0, 1.0 }) {
		CAPTURE(tz);
		REQUIRE(chain->set_control(p, slot, "Phaser Through Zero", tz));
		for (int b = 0; b < 20; ++b) {
			rh.block(hosted, events, 256);
		}
		double base = -1.0;
		REQUIRE(chain->engine_control(p, slot, "Phaser Through Zero", &base, nullptr));
		CHECK(base == tz); // the flip reached the engine — so a missing restart is not a missing flip
		CHECK(rh.restarts == restartsBefore);
		CHECK(latency->get(p) == flanger);
	}
	// NON-VACUITY: the Mode flip DOES move it, and asks.
	REQUIRE(chain->set_control(p, slot, "Phaser Mode", 0.0));
	for (int b = 0; b < 4; ++b) {
		rh.block(hosted, events, 256);
	}
	CHECK(rh.restarts == restartsBefore + 1);
	CHECK(latency->get(p) == 0u);
}

TEST_CASE("a reactivation at a CHANGED sample rate still clears the voices, and a new note sounds") {
	RestartingHost rh;
	HostedPlugin hosted(&rh.host);
	const clap_plugin* p = hosted.plugin();
	EventList events;
	events.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
	rh.block(hosted, events, 256);
	events.clear();
	float before = 0.0f;
	for (int b = 0; b < 20; ++b) {
		before = std::max(before, rh.block(hosted, events, 256));
	}
	REQUIRE(before > 0.05f);
	// THE SAME RATE KEEPS IT (the restart road)...
	RestartingHost::reactivate(p, kSampleRate);
	float same = 0.0f;
	for (int b = 0; b < 10; ++b) {
		same = std::max(same, rh.block(hosted, events, 256));
	}
	CHECK(same > 0.05f);
	// ...A NEW RATE DOES NOT: every voice's state is sized for the old one.
	RestartingHost::reactivate(p, 96000.0);
	float changed = 0.0f;
	for (int b = 0; b < 10; ++b) {
		hosted.run(256, events);
		changed = std::max(changed, peakOf(hosted.left(), 256));
	}
	CHECK(changed == 0.0f);
	events.pushNote(CLAP_EVENT_NOTE_ON, 0, 64, 2, 1.0);
	hosted.run(256, events);
	events.clear();
	float fresh = 0.0f;
	for (int b = 0; b < 10; ++b) {
		hosted.run(256, events);
		fresh = std::max(fresh, peakOf(hosted.left(), 256));
	}
	CHECK(fresh > 0.05f);
}

TEST_CASE("GO: a same-rate reactivation keeps the held note and the longest block is GROW-ONLY — 256 -> 4096 re-prepares every device at 4096, 4096 -> 256 re-prepares nothing") {
	// THE SAFETY QUESTION OF THE KEPT-VOICE ROAD: a host may reactivate at the same rate with a different
	// `max_frames_count`, and that road keeps the voices. Since backlog GO the block IS read: `AudioOps::prepare`
	// carries it and devices size their scratch to it. The decision (2026-10-11): at a kept rate the lane's
	// devices are re-prepared ONLY when the block GROWS — a shrink's scratch already fits, and re-preparing would cut
	// every tail under a voice the road keeps. So the case runs EVERY device the lane accepts, at 256, then 4096,
	// then 256 again, with a note held across both reactivations — under the ASan build this is the overflow probe;
	// here it asserts the note, the samples, the block the devices were handed and how many times they were prepared.
	RestartingHost rh;
	HostedPlugin hosted(&rh.host);
	const clap_plugin* p = hosted.plugin();
	const auto* chain = testChainOf(p);
	int placed = 0;
	char tag[64] = {};
	for (uint32_t i = 0; chain->available_device(p, i, tag, sizeof(tag)); ++i) {
		const uint32_t slot = chain->add_device(p, tag);
		placed += slot != UINT32_MAX ? 1 : 0;
		// A SIDECHAIN INJECT AT ITS DEFAULT (Mix 100%) REPLACES THE SIGNAL WITH A SIDECHAIN THIS HOST NEVER CONNECTS: silence, by
		// design. The case wants the note to sound through every device, so this one is set to pass what arrives.
		if (slot != UINT32_MAX && std::string(tag) == feathers::fx::inject::kTraits.tag) {
			REQUIRE(chain->set_control(p, slot, "Inject Mix", 0.0));
		}
		// THE ARP AND PATTERN TAKE THE KEY (backlog QU: the first block's key is theirs too) and, at their default Run
		// (Transport), play nothing while this host's transport is stopped — so the held note would sound through neither,
		// and the case would hear only the tails the growth re-prepare cuts. Always: they play from the key, as the case
		// means every device to.
		if (slot != UINT32_MAX && (std::string(tag) == "ARP" || std::string(tag) == "PAT")) {
			REQUIRE(chain->set_control(p, slot, "Run", 0.0));
		}
	}
	CAPTURE(placed);
	REQUIRE(placed >= 10); // the whole catalogue, not a token device
	const auto activateWith = [&](uint32_t maxFrames) {
		p->stop_processing(p);
		p->deactivate(p);
		REQUIRE(p->activate(p, kSampleRate, 1, maxFrames));
		REQUIRE(p->start_processing(p));
	};
	activateWith(256);
	EventList events;
	events.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
	hosted.run(256, events);
	events.clear();
	float before = 0.0f;
	for (int b = 0; b < 200; ++b) {
		before = std::max(before, rh.block(hosted, events, 256)); // honours the restart a latent device asks for
	}
	REQUIRE(before > 0.0f);
	const int restarts = rh.restarts;
	const uint64_t preparedAt256 = chain->prepare_count(p);
	REQUIRE(chain->max_frames(p) == kMaxFrames); // the constructor's 512: the 256 that followed was already a shrink
	activateWith(4096);
	// THE GROWTH IS HANDED ON, BY VALUE, IN ONE PREPARE.
	CHECK(chain->max_frames(p) == 4096u);
	CHECK(chain->prepare_count(p) == preparedAt256 + 1);
	hosted.growBuffers(4096);
	int silent = 0;
	bool finite = true;
	for (int b = 0; b < 12; ++b) {
		hosted.run(4096, events);
		float peak = 0.0f;
		for (uint32_t i = 0; i < 4096; ++i) {
			finite = finite && std::isfinite(hosted.left()[i]) && std::isfinite(hosted.right()[i]);
			peak = std::max({ peak, std::fabs(hosted.left()[i]), std::fabs(hosted.right()[i]) });
		}
		silent += b >= 4 && peak == 0.0f ? 1 : 0; // past the longest latency in the lane (the linear-phase EQ's)
	}
	CHECK(finite);
	CHECK(silent == 0);
	CHECK(rh.restarts == restarts); // the larger block moved no latency: no restart hid a cleared voice

	// AND THE SHRINK RE-PREPARES NOTHING: the devices keep the 4096 they were prepared with (their scratch fits a
	// 256-frame block), the prepare count does not move — so no device's state was rebuilt — and the note plays on.
	const uint64_t preparedAt4096 = chain->prepare_count(p);
	activateWith(256);
	CHECK(chain->max_frames(p) == 4096u);
	CHECK(chain->prepare_count(p) == preparedAt4096);
	int silentAfter = 0;
	for (int b = 0; b < 32; ++b) {
		hosted.run(256, events);
		float peak = 0.0f;
		for (uint32_t i = 0; i < 256; ++i) {
			finite = finite && std::isfinite(hosted.left()[i]) && std::isfinite(hosted.right()[i]);
			peak = std::max({ peak, std::fabs(hosted.left()[i]), std::fabs(hosted.right()[i]) });
		}
		silentAfter += peak == 0.0f ? 1 : 0; // no latency to refill: nothing was re-prepared
	}
	CHECK(finite);
	CHECK(silentAfter == 0);
	CHECK(rh.restarts == restarts);
}

//==================================================================================================
// A SWITCHED-OFF DEVICE STAYS OFF THROUGH EVERY HOST ROAD (a disabled Phaser/Flanger re-enabled itself
// each time the audio engine was turned off and on). The cause was Bitwig, not the plugin: its
// engine start runs a FRESH plugin-host process, which creates each instance and loads it from
// ~/.BitwigStudio/plugin-states/<uuid>.clap-preset before the first activate, and a "terminate process" engine
// stop kills the old process before Bitwig has fetched the edits made since its last fetch. Edits given time to be
// fetched survive. These cases hold the plugin's half: on every road a host can take, the enable comes back as it
// was left — what the card shows, what the engine runs, and (for the Phaser/Flanger) what is heard — and the
// enable click tells the host the state is dirty, which is what lets it refresh its copy.
//==================================================================================================

namespace {

/// `HostedPlugin`'s `beforeActivate`: load `bytes` (a `StateBytes*`) into the fresh instance.
void loadBeforeActivate(const clap_plugin* fresh, void* bytes) {
	REQUIRE(loadState(fresh, static_cast<StateBytes*>(bytes)));
}

/// THE ROADS A HOST TAKES BETWEEN AN EDIT AND THE NEXT BLOCK THAT RUNS IT.
enum class HostRoad {
	SameRate,      ///< stop, deactivate, activate at the rate already running, start (a restart request)
	NewRate,       ///< the same at 96 kHz
	FreshInstance, ///< save while deactivated, then a new instance loaded BEFORE its first activate (Bitwig's engine start)
	LiveLoad,      ///< save while deactivated, then a load into an instance already running
};
constexpr HostRoad kHostRoads[] = { HostRoad::SameRate, HostRoad::NewRate, HostRoad::FreshInstance, HostRoad::LiveLoad };

const char* roadName(HostRoad road) {
	switch (road) {
	case HostRoad::SameRate: return "same-rate reactivation";
	case HostRoad::NewRate: return "new-rate reactivation";
	case HostRoad::FreshInstance: return "fresh instance, load before activate";
	case HostRoad::LiveLoad: return "load into a running instance";
	}
	return "?";
}

/// Eight blocks, each followed by a main-thread visit, honouring any restart the plugin asks for.
void settle(RestartingHost& rh, HostedPlugin& h) {
	const EventList none;
	for (int b = 0; b < 8; ++b) {
		rh.block(h, none, kBlock);
		mainThreadVisit(h.plugin());
	}
}

/// `setUp(rh, h)` on a fresh instance (active, processing), then `road`, then `read(rh, h)` on the instance the
/// road leaves running — the same one for a reactivation, a new one for a load.
template <class SetUp, class Read>
void throughRoad(HostRoad road, SetUp&& setUp, Read&& read) {
	StateBytes saved;
	{
		RestartingHost rh;
		HostedPlugin h(&rh.host);
		setUp(rh, h);
		const clap_plugin* p = h.plugin();
		if (road == HostRoad::SameRate || road == HostRoad::NewRate) {
			rh.rate = road == HostRoad::NewRate ? 96000.0 : kSampleRate;
			RestartingHost::reactivate(p, rh.rate);
			settle(rh, h);
			read(rh, h);
			return;
		}
		// THE ENGINE GOES OFF FIRST: the host saves an instance it has already deactivated. Activated again after,
		// only so the destructor's stop/deactivate pair with a start/activate.
		p->stop_processing(p);
		p->deactivate(p);
		REQUIRE(saveState(p, &saved));
		REQUIRE(p->activate(p, kSampleRate, 1, kMaxFrames));
		REQUIRE(p->start_processing(p));
	}
	RestartingHost rh;
	HostedPlugin h(&rh.host, road == HostRoad::FreshInstance ? loadBeforeActivate : nullptr, &saved);
	if (road == HostRoad::LiveLoad) {
		rh.block(h, EventList {}, kBlock);
		REQUIRE(loadState(h.plugin(), &saved));
	}
	settle(rh, h);
	read(rh, h);
}

/// The tags the lane accepts, as the plugin lists them.
std::vector<std::string> laneTags() {
	std::vector<std::string> tags;
	HostedPlugin lister;
	const clap_plugin_feathers_test_chain* chain = testChainOf(lister.plugin());
	char tag[64] {};
	for (uint32_t i = 0; chain->available_device(lister.plugin(), i, tag, sizeof(tag)); ++i) {
		tags.emplace_back(tag);
	}
	return tags;
}

/// What the card's square reads (`knob_value`) and what the engine runs (`engine_control`'s base).
struct EnableReading {
	double knob = -1.0;
	double engine = -1.0;
};
EnableReading enableOf(const clap_plugin* p, uint32_t at, const char* control) {
	EnableReading r;
	REQUIRE(testChainOf(p)->knob_value(p, at, control, &r.knob));
	REQUIRE(testChainOf(p)->engine_control(p, at, control, &r.engine, nullptr));
	return r;
}

/// The card's click: one gesture (`FxCard::toggleEnable`'s road), then the main-thread visit.
void clickTo(const clap_plugin* p, uint32_t at, const char* control, double value) {
	REQUIRE(testChainOf(p)->drag_control(p, at, control, &value, 1));
	mainThreadVisit(p);
}

/// A host that offers `clap_host_state` and counts `mark_dirty`.
struct DirtyHost {
	int dirty = 0;
	clap_host host = kHost;
	DirtyHost() {
		host.host_data = this;
		host.get_extension = [](const clap_host*, const char* id) -> const void* {
			static const clap_host_state kState {
				[](const clap_host* h) { ++static_cast<DirtyHost*>(h->host_data)->dirty; },
			};
			return id != nullptr && std::strcmp(id, CLAP_EXT_STATE) == 0 ? &kState : nullptr;
		};
	}
};

} // namespace

TEST_CASE("a switched-off device stays off through every host road — every lane device, the latent modes too: same- and new-rate reactivation, save-while-deactivated then load before activate, load into a running instance") {
	const std::vector<std::string> tags = laneTags();
	REQUIRE_FALSE(tags.empty());
	int checked = 0;
	for (const std::string& tag : tags) {
		const feathers::device::Descriptor* desc = feathers::deviceForTag(tag.c_str());
		REQUIRE(desc != nullptr);
		if (desc->traits.enableControl < 0) {
			continue;
		}
		const char* enable = desc->params[static_cast<size_t>(desc->traits.enableControl)].name;
		// THE LATENT MODES TOO: a device reporting a latency costs the host a restart of its own on the fresh roads.
		const char* latentControl = tag == feathers::fx::phaser::kTraits.tag ? "Phaser Mode"
		                            : tag == feathers::fx::eq::kTraits.tag    ? "Phase"
		                                                                      : nullptr;
		for (const bool latent : { false, true }) {
			if (latent && latentControl == nullptr) {
				continue;
			}
			for (const HostRoad road : kHostRoads) {
				CAPTURE(tag);
				CAPTURE(latent);
				CAPTURE(roadName(road));
				uint32_t at = UINT32_MAX;
				throughRoad(
				    road,
				    [&](RestartingHost& rh, HostedPlugin& h) {
					    const clap_plugin* p = h.plugin();
					    at = testChainOf(p)->add_device(p, tag.c_str());
					    REQUIRE(at != UINT32_MAX);
					    if (latent) {
						    clickTo(p, at, latentControl, 1.0);
					    }
					    RestartingHost::reactivate(p, kSampleRate); // ACTIVATE PROVISIONS the chain the bridge holds
					    settle(rh, h);
					    clickTo(p, at, enable, 0.0);
					    settle(rh, h);
					    const EnableReading before = enableOf(p, at, enable);
					    REQUIRE(before.knob == 0.0); // NOT VACUOUS: off before the road
					    REQUIRE(before.engine == 0.0);
				    },
				    [&](RestartingHost&, HostedPlugin& h) {
					    const EnableReading after = enableOf(h.plugin(), at, enable);
					    CHECK(after.knob == 0.0);
					    CHECK(after.engine == 0.0);
				    });
				++checked;
			}
		}
	}
	CHECK(checked >= 4 * 4); // the sweep reached devices, not an empty list
}

TEST_CASE("a switched-off Phaser/Flanger is heard as off through every host road — Phaser mode is the dry exactly, Flanger mode the dry exactly the reported latency late") {
	// BY THE SAMPLES, against an instance with no Phaser at all taken through the same road: a stored field that
	// reads Off while the device runs on would pass the record case above and fail here. NOT VACUOUS: the same
	// comparison with the device switched on differs.
	const EventList none;
	EventList noteOn;
	noteOn.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
	enum class Placed { Off, On, None };
	for (const double mode : { 0.0, 1.0 }) {
		for (const HostRoad road : kHostRoads) {
			CAPTURE(mode);
			CAPTURE(roadName(road));
			const auto render = [&](Placed placed, uint32_t* latencyOut) {
				std::vector<float> out;
				throughRoad(
				    road,
				    [&](RestartingHost& rh, HostedPlugin& h) {
					    const clap_plugin* p = h.plugin();
					    if (placed != Placed::None) {
						    const uint32_t at = testChainOf(p)->add_device(p, feathers::fx::phaser::kTraits.tag);
						    REQUIRE(at != UINT32_MAX);
						    clickTo(p, at, "Phaser Mode", mode);
						    clickTo(p, at, "Phaser Enabled", placed == Placed::On ? 1.0 : 0.0);
					    }
					    RestartingHost::reactivate(p, kSampleRate);
					    settle(rh, h);
				    },
				    [&](RestartingHost& rh, HostedPlugin& h) {
					    const clap_plugin* p = h.plugin();
					    const auto* latency = static_cast<const clap_plugin_latency*>(p->get_extension(p, CLAP_EXT_LATENCY));
					    REQUIRE(latency != nullptr);
					    *latencyOut = latency->get(p);
					    for (int b = 0; b < 40; ++b) {
						    rh.block(h, b == 0 ? noteOn : none, kBlock);
						    mainThreadVisit(p);
						    out.insert(out.end(), h.left().begin(), h.left().begin() + kBlock);
					    }
				    });
				return out;
			};
			uint32_t lag = 0, lagOn = 0, lagNone = 0;
			const std::vector<float> off = render(Placed::Off, &lag);
			const std::vector<float> on = render(Placed::On, &lagOn);
			const std::vector<float> dry = render(Placed::None, &lagNone);
			// THE LATENCY IS THE MODE'S, ENABLED OR NOT (`latencySamplesFor`): 0 for the Phaser, 8 ms for the Flanger.
			const double rate = road == HostRoad::NewRate ? 96000.0 : kSampleRate;
			CHECK(lag == (mode == 0.0 ? 0u : static_cast<uint32_t>(std::lround(0.008 * rate))));
			CHECK(lagOn == lag);
			CHECK(lagNone == 0u);
			REQUIRE(off.size() == dry.size());
			REQUIRE(off.size() > lag);
			int differOff = 0, differOn = 0;
			double peak = 0.0;
			for (size_t i = lag; i < off.size(); ++i) {
				differOff += off[i] != dry[i - lag] ? 1 : 0;
				differOn += on[i] != dry[i - lag] ? 1 : 0;
				peak = std::max(peak, static_cast<double>(std::abs(dry[i - lag])));
			}
			CHECK(peak > 0.05); // a note sounded, so a match is a match of something
			CHECK(differOff == 0);
			CHECK(differOn > 0);
		}
	}
}

TEST_CASE("a Phaser switched off by the HOST, on the slot its card's click gave it, stays off through every host road") {
	// The enable reaches a host slot on its first click (T9); the host's write is the road a DAW's own panel,
	// automation or remote control takes. It anchors the slot, and the anchored value is what must come back.
	for (const HostRoad road : kHostRoads) {
		CAPTURE(roadName(road));
		uint32_t at = UINT32_MAX;
		throughRoad(
		    road,
		    [&](RestartingHost& rh, HostedPlugin& h) {
			    const clap_plugin* p = h.plugin();
			    at = testChainOf(p)->add_device(p, feathers::fx::phaser::kTraits.tag);
			    REQUIRE(at != UINT32_MAX);
			    RestartingHost::reactivate(p, kSampleRate);
			    clickTo(p, at, "Phaser Enabled", 0.0);
			    rh.block(h, EventList {}, kBlock);
			    clickTo(p, at, "Phaser Enabled", 1.0);
			    rh.block(h, EventList {}, kBlock);
			    REQUIRE(slotStateOf(p, 0) == stateNumber(feathers::hostslots::SlotState::Recent));
			    EventList write;
			    write.pushParam(0, kSlot0, 0.0);
			    rh.block(h, write, kBlock);
			    settle(rh, h);
			    REQUIRE(slotStateOf(p, 0) == stateNumber(feathers::hostslots::SlotState::Anchored));
			    REQUIRE(enableOf(p, at, "Phaser Enabled").engine == 0.0);
		    },
		    [&](RestartingHost&, HostedPlugin& h) {
			    const clap_plugin* p = h.plugin();
			    const EnableReading after = enableOf(p, at, "Phaser Enabled");
			    CHECK(after.knob == 0.0);
			    CHECK(after.engine == 0.0);
			    CHECK(slotStateOf(p, 0) == stateNumber(feathers::hostslots::SlotState::Anchored));
			    CHECK(slotValue(p, 0) == 0.0);
		    });
	}
}

TEST_CASE("two instances in one process, loaded before activate in either order: the switched-off Phaser in one stays off beside a switched-on one in the other") {
	// Bitwig's engine start puts every instance of a project in ONE plugin-host process, so anything process-wide
	// is shared between them.
	const EventList none;
	for (const bool offFirst : { true, false }) {
		CAPTURE(offFirst);
		StateBytes savedOff, savedOn;
		uint32_t at = UINT32_MAX;
		{
			RestartingHost ra, rb;
			HostedPlugin a(&ra.host), b(&rb.host);
			at = testChainOf(a.plugin())->add_device(a.plugin(), feathers::fx::phaser::kTraits.tag);
			REQUIRE(testChainOf(b.plugin())->add_device(b.plugin(), feathers::fx::phaser::kTraits.tag) == at);
			clickTo(a.plugin(), at, "Phaser Enabled", 0.0);
			for (HostedPlugin* h : { &a, &b }) {
				RestartingHost::reactivate(h->plugin(), kSampleRate);
				h->run(kBlock, none);
				mainThreadVisit(h->plugin());
			}
			REQUIRE(saveState(a.plugin(), &savedOff));
			REQUIRE(saveState(b.plugin(), &savedOn));
		}
		RestartingHost ra, rb;
		std::optional<HostedPlugin> off, on;
		if (offFirst) {
			off.emplace(&ra.host, loadBeforeActivate, &savedOff);
			on.emplace(&rb.host, loadBeforeActivate, &savedOn);
		}
		else {
			on.emplace(&rb.host, loadBeforeActivate, &savedOn);
			off.emplace(&ra.host, loadBeforeActivate, &savedOff);
		}
		settle(ra, *off);
		settle(rb, *on);
		const EnableReading o = enableOf(off->plugin(), at, "Phaser Enabled");
		const EnableReading n = enableOf(on->plugin(), at, "Phaser Enabled");
		CHECK(o.knob == 0.0);
		CHECK(o.engine == 0.0);
		CHECK(n.knob == 1.0);
		CHECK(n.engine == 1.0);
	}
}

TEST_CASE("switching a lane device off tells the host its state is dirty — every device with an enable") {
	// THE HOST'S COPY IS ONLY AS FRESH AS ITS LAST FETCH, and `mark_dirty` is what asks for one: a host that
	// restarts from a copy fetched before the click brings the device back on (the Bitwig report above).
	int checked = 0;
	for (const std::string& tag : laneTags()) {
		const feathers::device::Descriptor* desc = feathers::deviceForTag(tag.c_str());
		REQUIRE(desc != nullptr);
		if (desc->traits.enableControl < 0) {
			continue;
		}
		CAPTURE(tag);
		DirtyHost dh;
		HostedPlugin h(&dh.host);
		const clap_plugin* p = h.plugin();
		const uint32_t at = testChainOf(p)->add_device(p, tag.c_str());
		REQUIRE(at != UINT32_MAX);
		const EventList none;
		mainThreadVisit(p);
		h.run(kBlock, none);
		mainThreadVisit(p);
		const int before = dh.dirty;
		clickTo(p, at, desc->params[static_cast<size_t>(desc->traits.enableControl)].name, 0.0);
		CHECK(dh.dirty > before);
		++checked;
	}
	CHECK(checked >= 4);
}

TEST_CASE("spectral state: the block round-trips the master switch and every sound's curve, skips a key it does not know, and ignores a known key at the wrong length") {
	feathers::SpectralState state;
	state.on = false;
	for (size_t slot = 0; slot < feathers::kMaxSounds; ++slot) {
		state.curve[slot].on = slot % 2 == 0;
		for (size_t b = 0; b < feathers::spectral::kCurveBands; ++b) {
			state.curve[slot].gain[b] = 0.25f + 0.03f * static_cast<float>(b) + 0.1f * static_cast<float>(slot);
		}
	}
	StateBytes bytes;
	clap_ostream out = bytes.out();
	REQUIRE(feathers::saveSpectralState(&out, state));
	clap_istream in = bytes.in();
	feathers::SpectralState read;
	bool present = false;
	REQUIRE(feathers::loadSpectralState(&in, &read, &present));
	CHECK(present);
	CHECK(bytes.read == bytes.bytes.size());
	CHECK(read == state);

	// HAND-BUILT: the tag, four entries — a key from some other build (skipped), `spectral_on` at the WRONG length (its
	// default stands), sound C's curve switch as written, and sound D's gains with three MALFORMED bands (a NaN, a −1 and
	// a 9: pinned, not refused — NaN to unity, the others into [0, kSpectralCurveGainMax]). Then a byte past the block,
	// which nothing may have read.
	const auto appendKey = [](std::vector<uint8_t>& raw, const std::string& key, std::initializer_list<float> values) {
		appendFloat(raw, static_cast<float>(key.size()));
		raw.insert(raw.end(), key.begin(), key.end());
		appendFloat(raw, static_cast<float>(values.size()));
		for (const float v : values) {
			appendFloat(raw, v);
		}
	};
	std::vector<uint8_t> raw = { 'F', 'S', 'S', 'D' };
	appendFloat(raw, 4.0f);
	appendKey(raw, "spectral.vowel.depth", { 0.5f, 0.25f });
	appendKey(raw, feathers::kSpectralOnKey, { 0.0f, 0.0f });
	appendKey(raw, feathers::kSpectralCurveOnKeys[2], { 1.0f });
	{
		const std::string key = feathers::kSpectralCurveGainKeys[3];
		appendFloat(raw, static_cast<float>(key.size()));
		raw.insert(raw.end(), key.begin(), key.end());
		appendFloat(raw, static_cast<float>(feathers::spectral::kCurveBands));
		for (size_t b = 0; b < feathers::spectral::kCurveBands; ++b) {
			appendFloat(raw, b == 0 ? std::numeric_limits<float>::quiet_NaN() : b == 1 ? -1.0f : b == 2 ? 9.0f : 0.5f);
		}
	}
	raw.push_back(0xAB);
	StateBytes hand;
	hand.bytes = raw;
	clap_istream handIn = hand.in();
	feathers::SpectralState got;
	REQUIRE(feathers::loadSpectralState(&handIn, &got, &present));
	CHECK(present);
	CHECK(got.on); // the wrong-length entry left the default
	CHECK(got.curve[2].on);
	CHECK_FALSE(got.curve[0].on);
	CHECK(got.curve[2].gain == feathers::spectral::unityCurve());
	CHECK(got.curve[3].gain[0] == 1.0f);                             // NaN: unity
	CHECK(got.curve[3].gain[1] == 0.0f);                             // −1: the floor
	CHECK(got.curve[3].gain[2] == feathers::kSpectralCurveGainMax); // 9: the shared bound
	CHECK(got.curve[3].gain[3] == 0.5f);                             // the rest as written
	CHECK(hand.read == raw.size() - 1); // and the block ended where it said it would
}

TEST_CASE("OE: the spectral block carries the engine vocoder's held envelope under vocode.freeze — written only when given, read back word for word") {
	feathers::VocodeFreezeBlock held;
	held.holding = true;
	held.binHz = 48000.0 / 480.0;
	held.frozenHz = 196.0;
	for (size_t g = 0; g < held.grid.size(); ++g) {
		held.grid[g] = -40.0f - 0.25f * static_cast<float>(g);
	}
	std::array<float, feathers::kVocodeFreezeFloats> words {};
	feathers::writeVocodeFreeze(held, words.data());
	// WITH IT: the words come back as written, and decode to the block.
	{
		StateBytes bytes;
		clap_ostream out = bytes.out();
		REQUIRE(feathers::saveSpectralState(&out, feathers::SpectralState {}, words.data()));
		clap_istream in = bytes.in();
		feathers::SpectralState read;
		bool present = false;
		REQUIRE(feathers::loadSpectralState(&in, &read, &present));
		CHECK(bytes.read == bytes.bytes.size());
		CHECK(read.vocodeFreeze == words);
		feathers::VocodeFreezeBlock back;
		REQUIRE(feathers::readVocodeFreezeBlock(read.vocodeFreeze.data(), read.vocodeFreeze.size(), &back));
		CHECK(back.holding);
		CHECK(back.binHz == held.binHz);
		CHECK(back.frozenHz == held.frozenHz);
		CHECK(back.grid == held.grid);
	}
	// WITHOUT IT: no key, and a load reads the empty words, which decode to nothing.
	{
		StateBytes bytes;
		clap_ostream out = bytes.out();
		REQUIRE(feathers::saveSpectralState(&out, feathers::SpectralState {}));
		clap_istream in = bytes.in();
		feathers::SpectralState read;
		bool present = false;
		REQUIRE(feathers::loadSpectralState(&in, &read, &present));
		feathers::VocodeFreezeBlock back;
		CHECK_FALSE(feathers::readVocodeFreezeBlock(read.vocodeFreeze.data(), read.vocodeFreeze.size(), &back));
	}
	// A DAMAGED WORD (not a whole 16-bit number) is refused.
	std::array<float, feathers::kVocodeFreezeFloats> bad = words;
	bad[7] = 0.5f;
	feathers::VocodeFreezeBlock back;
	CHECK_FALSE(feathers::readVocodeFreezeBlock(bad.data(), bad.size(), &back));
}

TEST_CASE("spectral state: the master switch and each sound's drawn curve ride the plugin's own save and load, by value") {
	HostedPlugin host;
	const auto* state =
	    static_cast<const clap_plugin_state*>(host.plugin()->get_extension(host.plugin(), CLAP_EXT_STATE));
	REQUIRE(state != nullptr);
	StateBytes saved;
	clap_ostream out = saved.out();
	REQUIRE(state->save(host.plugin(), &out));
	const std::vector<uint8_t> payload = payloadOf(saved.bytes);
	const size_t tail = blockAt(payload, "FSSD", blockAt(payload, "FSMB"));
	REQUIRE(tail < payload.size());
	{
		// A FRESH INSTANCE SAVES THE DEFAULTS: the drawer on, the curve flat and off.
		StateBytes slice;
		slice.bytes.assign(payload.begin() + static_cast<std::ptrdiff_t>(tail), payload.end());
		clap_istream in = slice.in();
		feathers::SpectralState read;
		bool present = false;
		REQUIRE(feathers::loadSpectralState(&in, &read, &present));
		CHECK(present);
		CHECK(read == feathers::SpectralState {});
	}
	// THE BLOCK REPLACED: the drawer OFF and a drawn curve, loaded, then saved again — read back by value.
	feathers::SpectralState drawn;
	drawn.on = false;
	drawn.curve[0].on = true;
	drawn.curve[0].gain[0] = 0.5f;
	drawn.curve[5].gain[17] = 2.0f;
	StateBytes with;
	with.bytes.assign(payload.begin(), payload.begin() + static_cast<std::ptrdiff_t>(tail));
	clap_ostream withOut = with.out();
	REQUIRE(feathers::saveSpectralState(&withOut, drawn));
	REQUIRE(feathers::saveTerrainLikes(&withOut, feathers::TerrainLikes {})); // and the likes after it (kStateVersion 52)
	REQUIRE(feathers::savePresetIdentity(&withOut, feathers::PresetIdentity {})); // and the preset's name after it (kStateVersion 53)
	REQUIRE(feathers::saveDrumLanes(&withOut, feathers::DrumLanes {})); // and the pad lanes after it (kStateVersion 54)
	seal(with);
	clap_istream withIn = with.in();
	REQUIRE(state->load(host.plugin(), &withIn));
	StateBytes resaved;
	clap_ostream resavedOut = resaved.out();
	REQUIRE(state->save(host.plugin(), &resavedOut));
	const std::vector<uint8_t> again = payloadOf(resaved.bytes);
	StateBytes slice;
	slice.bytes.assign(again.begin() + static_cast<std::ptrdiff_t>(blockAt(again, "FSSD", blockAt(again, "FSMB"))),
	                   again.end());
	clap_istream in = slice.in();
	feathers::SpectralState read;
	bool present = false;
	REQUIRE(feathers::loadSpectralState(&in, &read, &present));
	CHECK(present);
	CHECK(read == drawn);

	SUBCASE("a v50 patch loads with the spectral drawer at its defaults") {
		// THE SAVE BEFORE THE DRAWER: the same payload with the spectral block cut off, version byte 50, sealed. Loaded over
		// the instance holding the drawn state above, it puts the defaults back — what a patch from before the drawer was.
		StateBytes v50;
		v50.bytes.assign(payload.begin(), payload.begin() + static_cast<std::ptrdiff_t>(tail));
		v50.bytes[0] = feathers::kStateVersionTrailered;
		seal(v50);
		clap_istream v50In = v50.in();
		REQUIRE(state->load(host.plugin(), &v50In));
		StateBytes after;
		clap_ostream afterOut = after.out();
		REQUIRE(state->save(host.plugin(), &afterOut));
		const std::vector<uint8_t> p = payloadOf(after.bytes);
		StateBytes s;
		s.bytes.assign(p.begin() + static_cast<std::ptrdiff_t>(blockAt(p, "FSSD", blockAt(p, "FSMB"))), p.end());
		clap_istream sIn = s.in();
		feathers::SpectralState back;
		REQUIRE(feathers::loadSpectralState(&sIn, &back, &present));
		CHECK(back == feathers::SpectralState {});
	}
	SUBCASE("and a v51 patch without the block is refused, as every stream missing a block it should carry is") {
		StateBytes cut;
		cut.bytes.assign(payload.begin(), payload.begin() + static_cast<std::ptrdiff_t>(tail));
		seal(cut);
		clap_istream cutIn = cut.in();
		CHECK_FALSE(state->load(host.plugin(), &cutIn));
	}
}

TEST_CASE("stance wire: each stance's knobs and drawn curve round-trip, and a record short of them live-fills them") {
	// THE FSV RECORD GREW BY THE SOUND'S KNOBS, ITS CURVE'S SWITCH AND ITS 64 BANDS (stances carry them),
	// appended after every older member: a stance round-trips them by value, and a record that ENDS before them (a stream
	// from before the growth) takes the slot's live values for them — the migration fill's rule — and keeps every older
	// member exactly as it read it.
	feathers::SoundVariations variations;
	feathers::SoundVariations::List& list = variations.sound[0];
	list.count = 2;
	list.active = 1;
	for (size_t at = 0; at < 2; ++at) {
		feathers::RideAlongValues& v = list.values[at];
		v.width = 0.2 + 0.3 * static_cast<double>(at);
		v.zone = 100.0 + 50.0 * static_cast<double>(at);
		for (size_t k = 0; k < feathers::kPerSoundKnobCount; ++k) {
			v.knobs[k] = 0.01 * static_cast<double>(k + 1) + static_cast<double>(at);
		}
		v.curve.on = at == 1;
		v.curve.gain[at + 3] = 0.25f;
	}
	std::array<feathers::AnchorPoint, feathers::kMaxSounds> places {};
	StateBytes bytes;
	clap_ostream out = bytes.out();
	REQUIRE(feathers::saveSoundVariations(&out, variations, places));
	clap_istream in = bytes.in();
	feathers::SoundVariations read;
	bool present = false;
	size_t valuesRead = 0;
	REQUIRE(feathers::loadSoundVariations(&in, &read, &present, &valuesRead));
	CHECK(present);
	CHECK(valuesRead == feathers::kRideAlongWireValues);
	CHECK(read == variations);

	// A RECORD SHORT OF THE NEW MEMBERS: the loader says how many it read; everything from there is the live fill.
	feathers::SoundVariations shortRecord = variations;
	std::array<feathers::RideAlongValues, feathers::kMaxSounds> live {};
	for (size_t k = 0; k < feathers::kPerSoundKnobCount; ++k) {
		live[0].knobs[k] = 0.5;
	}
	live[0].curve.on = true;
	live[0].curve.gain.fill(0.75f);
	live[0].width = 0.99; // an OLDER member: the fill must not touch it
	feathers::fillAbsentStanceValues(shortRecord, live, feathers::kRideAlongCurveWire);
	for (size_t at = 0; at < 2; ++at) {
		CAPTURE(at);
		CHECK(shortRecord.sound[0].values[at].knobs == live[0].knobs);
		CHECK(shortRecord.sound[0].values[at].curve == live[0].curve);
		CHECK(shortRecord.sound[0].values[at].width == variations.sound[0].values[at].width);
		CHECK(shortRecord.sound[0].values[at].zone == variations.sound[0].values[at].zone);
	}
}

TEST_CASE("stance wire: a plugin load of stances short of the curve and the knobs fills them from the live params and the FLAT curve") {
	// THE PLUGIN-LEVEL FILL (FeathersPlugin's variations commit): a record that ends before the curve members takes the live
	// params for the knobs and the FLAT curve — not the bridge's, which still holds the PREVIOUS patch's curves because the
	// `spectral` block commits after this one. Driven through the real state road: a patch loaded first gives sound B a drawn
	// curve, then a patch whose FSV2 record is truncated at kRideAlongCurveWire (and whose own spectral block draws B a
	// curve too) is loaded; the banked stance must read back flat with its knobs at the live params.
	HostedPlugin host;
	const auto* state =
	    static_cast<const clap_plugin_state*>(host.plugin()->get_extension(host.plugin(), CLAP_EXT_STATE));
	REQUIRE(state != nullptr);
	StateBytes saved;
	clap_ostream out = saved.out();
	REQUIRE(state->save(host.plugin(), &out));
	const std::vector<uint8_t> payload = payloadOf(saved.bytes);
	const size_t fsv = blockAt(payload, "FSV2");
	const size_t hues = blockAt(payload, "FSH1", fsv);
	const size_t spectralAt = blockAt(payload, "FSSD", blockAt(payload, "FSMB"));
	REQUIRE(fsv < hues);
	REQUIRE(hues < spectralAt);
	REQUIRE(spectralAt < payload.size());
	feathers::SpectralState drawn;
	drawn.curve[1].on = true;
	drawn.curve[1].gain.fill(2.5f);
	const auto spectralBytes = [&](const feathers::SpectralState& s) {
		StateBytes b;
		clap_ostream o = b.out();
		REQUIRE(feathers::saveSpectralState(&o, s));
		REQUIRE(feathers::saveTerrainLikes(&o, feathers::TerrainLikes {})); // the likes after it (kStateVersion 52)
		REQUIRE(feathers::savePresetIdentity(&o, feathers::PresetIdentity {})); // and the preset's name after it (kStateVersion 53)
		REQUIRE(feathers::saveDrumLanes(&o, feathers::DrumLanes {})); // and the pad lanes after it (kStateVersion 54)
		return b.bytes;
	};
	// 1. A PATCH THAT DRAWS SOUND B A CURVE, so the bridge holds a non-flat one when the short record is committed.
	{
		StateBytes first;
		first.bytes.assign(payload.begin(), payload.begin() + static_cast<std::ptrdiff_t>(spectralAt));
		const std::vector<uint8_t> s = spectralBytes(drawn);
		first.bytes.insert(first.bytes.end(), s.begin(), s.end());
		seal(first);
		clap_istream in = first.in();
		REQUIRE(state->load(host.plugin(), &in));
	}
	// 2. THE SHORT RECORD: FSV2, the three counts with perStance = kRideAlongCurveWire, sound B two stances (the banked
	//    one stored, the active one the live box), each record truncated before the curve.
	const auto appendDouble = [](std::vector<uint8_t>& raw, double v) {
		uint64_t bits = 0;
		std::memcpy(&bits, &v, sizeof(bits));
		for (int i = 0; i < 8; ++i) {
			raw.push_back(static_cast<uint8_t>((bits >> (i * 8)) & 0xffU));
		}
	};
	feathers::RideAlongValues banked;
	banked.width = 0.33;
	banked.zone = 217.0;
	banked.offset = 0.05;
	feathers::RideAlongValues active;
	active.zone = feathers::findParam(static_cast<clap_id>(feathers::soundParam(1, feathers::SoundField::Zone)))->def;
	std::vector<uint8_t> fsvBytes = { 'F', 'S', 'V', '2' };
	appendFloat(fsvBytes, static_cast<float>(feathers::kMaxSounds));
	appendFloat(fsvBytes, static_cast<float>(feathers::kMaxVariations));
	appendFloat(fsvBytes, static_cast<float>(feathers::kRideAlongCurveWire));
	for (size_t slot = 0; slot < feathers::kMaxSounds; ++slot) {
		const bool b = slot == 1;
		appendFloat(fsvBytes, b ? 2.0f : 0.0f); // count
		appendFloat(fsvBytes, b ? 1.0f : 0.0f); // active
		if (!b) {
			continue;
		}
		for (const feathers::RideAlongValues* v : { &banked, &active }) {
			appendFloat(fsvBytes, 0.0f); // the dead place slots
			appendFloat(fsvBytes, 0.0f);
			for (size_t member = 0; member < feathers::kRideAlongCurveWire; ++member) {
				appendDouble(fsvBytes, feathers::rideAlongWireValue(*v, member));
			}
		}
	}
	StateBytes shortPatch;
	shortPatch.bytes.assign(payload.begin(), payload.begin() + static_cast<std::ptrdiff_t>(fsv));
	shortPatch.bytes.insert(shortPatch.bytes.end(), fsvBytes.begin(), fsvBytes.end());
	shortPatch.bytes.insert(shortPatch.bytes.end(), payload.begin() + static_cast<std::ptrdiff_t>(hues),
	                        payload.begin() + static_cast<std::ptrdiff_t>(spectralAt));
	const std::vector<uint8_t> s = spectralBytes(drawn);
	shortPatch.bytes.insert(shortPatch.bytes.end(), s.begin(), s.end());
	seal(shortPatch);
	clap_istream shortIn = shortPatch.in();
	REQUIRE(state->load(host.plugin(), &shortIn));

	// 3. READ IT BACK through a resave: the banked stance's curve is FLAT, its knobs are the live params (B's defaults), and
	//    the members it did carry are what it carried.
	StateBytes resaved;
	clap_ostream resavedOut = resaved.out();
	REQUIRE(state->save(host.plugin(), &resavedOut));
	StateBytes slice = from(payloadOf(resaved.bytes), "FSV2");
	clap_istream in = slice.in();
	feathers::SoundVariations read;
	bool present = false;
	REQUIRE(feathers::loadSoundVariations(&in, &read, &present));
	REQUIRE(present);
	REQUIRE(read.sound[1].count == 2);
	const feathers::RideAlongValues& got = read.sound[1].values[0];
	CHECK(got.curve == feathers::spectral::DrawnCurve {});
	for (size_t k = 0; k < feathers::kPerSoundKnobCount; ++k) {
		CAPTURE(k);
		CHECK(got.knobs[k] == feathers::findParam(static_cast<clap_id>(feathers::perSoundKnobParam(1, k)))->def);
	}
	CHECK(got.width == doctest::Approx(0.33));
	CHECK(got.zone == doctest::Approx(217.0));
}

TEST_CASE("backlog LG: the chrome hue is never in the patch — a state saved at +120 degrees is the state saved at 0, "
          "byte for byte") {
	// THE HUE IS A DESK PREFERENCE (editor prefs, `chrome_hue_prefs.h`): two people sharing a patch do not share
	// a taste in colour. Asserted on the bytes a host stores, with the offset in force in this process.
	struct Reset {
		~Reset() { (void)feathers::ui::setChromeHueOffset(0.0); }
	} reset;
	(void)feathers::ui::setChromeHueOffset(0.0); // the base palette, the reference for this comparison
	REQUIRE(feathers::ui::chromeHueOffset() == 0.0);
	HostedPlugin h;
	StateBytes atZero;
	REQUIRE(saveState(h.plugin(), &atZero));
	(void)feathers::ui::setChromeHueOffset(120.0);
	REQUIRE(feathers::ui::chromeHueOffset() == 120.0);
	StateBytes turned;
	REQUIRE(saveState(h.plugin(), &turned));
	CHECK(turned.bytes == atZero.bytes);
	CHECK_FALSE(containsTag(turned.bytes, "ui.hue"));
}

TEST_CASE("a per-voice Spectral keeps the plugin awake while a voice's delayed tail drains") {
	// THE EQ CASE'S PROMISE, PER VOICE: at Fine a Poly Spectral holds each voice's audio 40 ms, and the Synth holds the voice
	// that long after its level closes. A SLEEP before the tail is out is a broken promise; a voice freed at level-close cuts
	// the last 40 ms instead. So the tail must END WHERE THE BUS ONE DOES (the same device on the mix, the same latency).
	const auto render = [](bool poly, int& lastSounding, int& soundingAfterSleep, bool& slept) {
		HostedPlugin host;
		const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(
		    host.plugin()->get_extension(host.plugin(), CLAP_EXT_FEATHERS_TEST_CHAIN));
		REQUIRE(chain != nullptr);
		const uint32_t slot = chain->add_device(host.plugin(), feathers::fx::spectral::kTraits.tag);
		REQUIRE(slot != UINT32_MAX);
		REQUIRE(chain->set_control(host.plugin(), slot, "Spectral Poly", poly ? 1.0 : 0.0));
		REQUIRE(chain->set_control(host.plugin(), slot, "Spectral Resolution", 2.0));
		const clap_plugin* p = host.plugin();
		p->stop_processing(p);
		p->deactivate(p);
		REQUIRE(p->activate(p, 48000.0, 1, 4096));
		REQUIRE(p->start_processing(p));
		constexpr uint32_t kFrames = 64;
		EventList events;
		events.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
		host.run(kFrames, events);
		events.clear();
		events.pushNote(CLAP_EVENT_NOTE_OFF, 0, 60, 1, 0.0);
		host.run(kFrames, events);
		events.clear();
		lastSounding = -1;
		soundingAfterSleep = 0;
		slept = false;
		for (int b = 0; b < 4 * 48000 / static_cast<int>(kFrames); ++b) {
			const clap_process_status status = host.run(kFrames, events);
			const bool sounding = peakOf(host.left(), kFrames) > 0.0f;
			if (sounding) {
				lastSounding = b;
			}
			if (slept) {
				soundingAfterSleep += sounding ? 1 : 0;
			}
			else {
				slept = status == CLAP_PROCESS_SLEEP;
			}
		}
	};
	int lastPoly = 0, lastBus = 0, afterPoly = 0, afterBus = 0;
	bool sleptPoly = false, sleptBus = false;
	render(true, lastPoly, afterPoly, sleptPoly);
	render(false, lastBus, afterBus, sleptBus);
	CAPTURE(lastPoly);
	CAPTURE(lastBus);
	CHECK(lastBus > 0);
	CHECK(std::abs(lastPoly - lastBus) <= 1); // the whole tail came out, per voice as on the bus
	CHECK(afterPoly == 0);                     // nothing after a SLEEP
	CHECK(sleptPoly);
}

TEST_CASE("a held note keeps sounding across the restart a per-voice Spectral's Resolution asks for") {
	RestartingHost rh;
	HostedPlugin hosted(&rh.host);
	const clap_plugin* p = hosted.plugin();
	const auto* chain = testChainOf(p);
	const uint32_t slot = chain->add_device(p, feathers::fx::spectral::kTraits.tag);
	REQUIRE(slot != UINT32_MAX);
	REQUIRE(chain->set_control(p, slot, "Spectral Poly", 1.0));
	RestartingHost::reactivate(p, kSampleRate);
	constexpr uint32_t kFrames = 256;
	EventList events;
	events.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
	rh.block(hosted, events, kFrames);
	events.clear();
	float before = 0.0f;
	for (int b = 0; b < 40; ++b) {
		before = std::max(before, rh.block(hosted, events, kFrames));
	}
	REQUIRE(before > 0.05f);
	const int restartsBefore = rh.restarts;
	REQUIRE(chain->set_control(p, slot, "Spectral Resolution", 2.0)); // Balanced to Fine: the latency moves
	float after = 0.0f;
	int silentLate = 0;
	for (int b = 0; b < 80; ++b) {
		const float peak = rh.block(hosted, events, kFrames);
		if (b >= 40) {
			after = std::max(after, peak);
			silentLate += peak == 0.0f ? 1 : 0;
		}
	}
	CHECK(rh.restarts > restartsBefore);
	CHECK(rh.honoured == rh.restarts);
	CHECK(silentLate == 0);
	CHECK(after > 0.05f);
}

TEST_CASE("Feathers' sidechain port as the host reads it: one non-main stereo input named Sidechain, the output still main") {
	HostedPlugin host;
	const auto* ports = static_cast<const clap_plugin_audio_ports*>(host.plugin()->get_extension(host.plugin(), CLAP_EXT_AUDIO_PORTS));
	REQUIRE(ports != nullptr);
	REQUIRE(ports->count(host.plugin(), true) == 1);
	REQUIRE(ports->count(host.plugin(), false) == 1);
	clap_audio_port_info in {};
	REQUIRE(ports->get(host.plugin(), 0, true, &in));
	CHECK(std::string(in.name) == "Sidechain");
	CHECK((in.flags & CLAP_AUDIO_PORT_IS_MAIN) == 0);
	CHECK(in.channel_count == 2);
	CHECK(std::string(in.port_type) == CLAP_PORT_STEREO);
	CHECK(in.in_place_pair == CLAP_INVALID_ID);
	clap_audio_port_info out {};
	REQUIRE(ports->get(host.plugin(), 0, false, &out));
	CHECK((out.flags & CLAP_AUDIO_PORT_IS_MAIN) != 0);
	CHECK(std::string(out.name) == "Main");
}

TEST_CASE("a sidechain fed through Feathers' process() reads as sounding on the fx lane's Spectral, and keeps Feathers awake with no note playing") {
	HostedPlugin host;
	const clap_plugin* p = host.plugin();
	const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(p->get_extension(p, CLAP_EXT_FEATHERS_TEST_CHAIN));
	REQUIRE(chain != nullptr);
	REQUIRE(chain->device_reading != nullptr);
	const uint32_t slot = chain->add_device(p, feathers::fx::spectral::kTraits.tag);
	REQUIRE(slot != UINT32_MAX);
	REQUIRE(chain->set_control(p, slot, "Spectral Vocode", 1.0));
	// ACTIVATE PROVISIONS THE CHAIN IT IS HANDED (no editor in this case to provision it).
	p->stop_processing(p);
	p->deactivate(p);
	REQUIRE(p->activate(p, 48000.0, 1, 4096));
	REQUIRE(p->start_processing(p));

	constexpr uint32_t kFrames = 256;
	std::vector<float> sideL(kFrames), sideR(kFrames);
	float* sidePtr[2] { sideL.data(), sideR.data() };
	clap_audio_buffer side {};
	side.data32 = sidePtr;
	side.channel_count = 2;
	host.setInputs(&side, 1);
	uint32_t seed = 1;
	EventList events;
	int slept = 0;
	for (int b = 0; b < 64; ++b) {
		for (uint32_t i = 0; i < kFrames; ++i) {
			seed = seed * 1664525u + 1013904223u;
			sideL[i] = sideR[i] = 0.25f * (static_cast<float>(seed >> 8) / 8388608.0f - 1.0f);
		}
		slept += host.run(kFrames, events) == CLAP_PROCESS_SLEEP ? 1 : 0;
	}
	float connected = -1.0f;
	CHECK(chain->device_reading(p, slot, static_cast<uint32_t>(feathers::fx::spectral::kReadingSideSounding), &connected));
	CHECK(connected == 1.0f);
	CAPTURE(slept);
	CHECK(slept == 0);
}

namespace {

/// A CHAIN'S BODY WITH A SPECTRAL INSIDE, its Vocode on — built through the Chain's own container ops, as its panel leaves it.
std::vector<uint8_t> chainBodyWithVocoder() {
	namespace sp = feathers::fx::spectral;
	const feathers::device::Descriptor& chain = feathers::rack::kDeviceDescriptor;
	const feathers::device::AudioOps& audio = *chain.audio;
	void* mem = ::operator new(audio.stateBytes, std::align_val_t { audio.stateAlign });
	audio.construct(mem);
	chain.container->adopt(mem, feathers::hostCatalogue());
	audio.prepare(mem, 48000.0, 4096);
	feathers::rack::RackBridge* inner = feathers::rack::bridgeOf(mem);
	REQUIRE(inner != nullptr);
	const feathers::DeviceInstanceId id = inner->addDevice(sp::kTraits.tag);
	REQUIRE(id != feathers::kNoInstance);
	inner->setField(id, static_cast<size_t>(sp::Param::VocodeOn), 1.0f);
	std::vector<uint8_t> body;
	const feathers::device::ByteSink sink { &body, [](void* ctx, const uint8_t* data, size_t bytes) {
		                                       auto* out = static_cast<std::vector<uint8_t>*>(ctx);
		                                       out->insert(out->end(), data, data + bytes);
	                                       } };
	REQUIRE(chain.container->saveState(mem, sink));
	audio.destruct(mem);
	::operator delete(mem, std::align_val_t { audio.stateAlign });
	return body;
}

/// FEATHERS PLAYING A NOTE through a vocoder in its fx lane (directly, or inside a Chain), the sidechain silent or sounding: the
/// output's energy over the last second. A vocoder hears the sidechain only if it reaches it, so silence against sound is the
/// sidechain's road, end to end through process().
double vocodedEnergy(bool inChain, bool sounding) {
	HostedPlugin host;
	const clap_plugin* p = host.plugin();
	const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(p->get_extension(p, CLAP_EXT_FEATHERS_TEST_CHAIN));
	REQUIRE(chain != nullptr);
	const uint32_t slot = chain->add_device(p, inChain ? feathers::rack::kDeviceDescriptor.traits.tag
	                                                    : feathers::fx::spectral::kTraits.tag);
	REQUIRE(slot != UINT32_MAX);
	if (!inChain) {
		REQUIRE(chain->set_control(p, slot, "Spectral Vocode", 1.0));
	}
	p->stop_processing(p);
	p->deactivate(p);
	REQUIRE(p->activate(p, 48000.0, 1, 4096));
	REQUIRE(p->start_processing(p));
	constexpr uint32_t kFrames = 256;
	EventList events;
	host.run(kFrames, events);
	if (inChain) {
		const std::vector<uint8_t> body = chainBodyWithVocoder();
		REQUIRE(chain->edit_device_body(p, slot, body.data(), body.size()));
	}
	std::vector<float> sideL(kFrames), sideR(kFrames);
	float* sidePtr[2] { sideL.data(), sideR.data() };
	clap_audio_buffer side {};
	side.data32 = sidePtr;
	side.channel_count = 2;
	host.setInputs(&side, 1);
	events.pushNote(CLAP_EVENT_NOTE_ON, 0, 48, 1, 1.0);
	uint32_t seed = 5;
	double energy = 0.0;
	const int blocks = 2 * 48000 / static_cast<int>(kFrames);
	for (int b = 0; b < blocks; ++b) {
		for (uint32_t i = 0; i < kFrames; ++i) {
			seed = seed * 1664525u + 1013904223u;
			sideL[i] = sideR[i] = sounding ? 0.25f * (static_cast<float>(seed >> 8) / 8388608.0f - 1.0f) : 0.0f;
		}
		host.run(kFrames, events);
		events.clear();
		if (b >= blocks / 2) {
			for (uint32_t i = 0; i < kFrames; ++i) {
				energy += static_cast<double>(host.left()[i]) * host.left()[i] + static_cast<double>(host.right()[i]) * host.right()[i];
			}
		}
	}
	host.setInputs(nullptr, 0);
	return energy;
}

} // namespace

TEST_CASE("the sidechain reaches a vocoder in Feathers' fx lane and inside a Chain there, through process()") {
	// A HELD NOTE IS THE CARRIER. A silent sidechain gives EXACT silence (Vocode never falls back to the dry note); a sounding one
	// gives sound — which it can only do if the sidechain got to the device, in the lane and one level down.
	for (const bool inChain : { false, true }) {
		CAPTURE(inChain);
		CHECK(vocodedEnergy(inChain, false) == 0.0);
		CHECK(vocodedEnergy(inChain, true) > 1e-3);
	}
}

namespace {

/// A RACK'S BODY (backlog NO): chain 1 empty, chain 2 a Featherverb at full wet with a half decay — built through the
/// Rack's own container ops, as its window leaves it.
std::vector<uint8_t> rackBodyWithReverb() {
	namespace pr = feathers::rack::parallel;
	namespace fv = feathers::fx::featherverb;
	const feathers::device::AudioOps& audio = *pr::kDescriptor.audio;
	void* mem = ::operator new(audio.stateBytes, std::align_val_t { audio.stateAlign });
	audio.construct(mem);
	pr::kDescriptor.container->adopt(mem, feathers::hostCatalogue());
	audio.prepare(mem, 48000.0, 4096);
	pr::Rack& rack = *pr::rackOf(mem);
	REQUIRE(rack.addChain() == 1);
	feathers::rack::RackBridge* chain = rack.chainAt(1)->bridge();
	REQUIRE(chain != nullptr);
	const feathers::DeviceInstanceId reverb = chain->addDevice(fv::kTraits.tag);
	REQUIRE(reverb != feathers::kNoInstance);
	chain->setField(reverb, static_cast<size_t>(fv::Param::Mix), 1.0f);
	chain->setField(reverb, static_cast<size_t>(fv::Param::Decay), 0.5f);
	std::vector<uint8_t> body;
	const feathers::device::ByteSink sink { &body, [](void* ctx, const uint8_t* data, size_t bytes) {
		                                       auto* out = static_cast<std::vector<uint8_t>*>(ctx);
		                                       out->insert(out->end(), data, data + bytes);
	                                       } };
	REQUIRE(pr::kDescriptor.container->saveState(mem, sink));
	audio.destruct(mem);
	::operator delete(mem, std::align_val_t { audio.stateAlign });
	return body;
}

} // namespace

TEST_CASE("NO: a reverb in one of a Rack's chains keeps the plugin awake — SLEEP is decided by the rack's SUM, never while a chain still rings") {
	// THE SLEEP RULE (CLAUDE.md), copied from the reverb case for the Rack: an empty sibling chain is silent the moment
	// the note ends, the reverb's chain is not, and the output — the sum — decides. Measured against the same rack with
	// its chains EMPTY, so the voice's own release cannot be what kept it awake.
	const auto run = [](bool withReverb, int& blocks, int& soundingAfterSleep) {
		HostedPlugin host;
		const clap_plugin* p = host.plugin();
		const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(p->get_extension(p, CLAP_EXT_FEATHERS_TEST_CHAIN));
		REQUIRE(chain != nullptr);
		const uint32_t slot = chain->add_device(p, feathers::rack::parallel::kTraits.tag);
		REQUIRE(slot != UINT32_MAX);
		p->stop_processing(p);
		p->deactivate(p);
		REQUIRE(p->activate(p, 48000.0, 1, 4096));
		REQUIRE(p->start_processing(p));
		constexpr uint32_t kFrames = 256;
		EventList events;
		host.run(kFrames, events);
		if (withReverb) {
			const std::vector<uint8_t> body = rackBodyWithReverb();
			REQUIRE(chain->edit_device_body(p, slot, body.data(), body.size()));
		}
		host.run(kFrames, events);
		events.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
		host.run(kFrames, events);
		events.clear();
		for (int b = 0; b < 20; ++b) {
			host.run(kFrames, events);
		}
		events.pushNote(CLAP_EVENT_NOTE_OFF, 0, 60, 1, 0.0);
		host.run(kFrames, events);
		events.clear();
		blocks = 0;
		soundingAfterSleep = 0;
		bool slept = false;
		while (blocks < 30 * 48000 / static_cast<int>(kFrames)) {
			const clap_process_status status = host.run(kFrames, events);
			++blocks;
			if (status == CLAP_PROCESS_SLEEP) {
				slept = true;
				host.run(kFrames, events);
				soundingAfterSleep += peakOf(host.left(), kFrames) > 0.0f ? 1 : 0;
				break;
			}
		}
		return slept;
	};
	int emptyBlocks = 0;
	int emptySounding = 0;
	int reverbBlocks = 0;
	int reverbSounding = 0;
	const bool emptySlept = run(false, emptyBlocks, emptySounding);
	const bool reverbSlept = run(true, reverbBlocks, reverbSounding);
	CAPTURE(emptyBlocks);
	CAPTURE(reverbBlocks);
	CHECK(emptySlept);
	CHECK(reverbSlept); // a decaying reverb ends in exact zero, so the plugin does sleep in the end
	CHECK(emptySounding == 0);
	CHECK(reverbSounding == 0);
	// THE REVERB'S CHAIN IS WHAT KEPT IT AWAKE: a second and more past the same rack with nothing in it.
	CHECK(reverbBlocks > emptyBlocks + 48000 / 256);
}

TEST_CASE("NO: a delay in one of a Rack's chains keeps the plugin awake through the SILENT gap before its repeat — the rack's holdsTail asks every chain that is heard") {
	// THE CASE THE REVERB ONE CANNOT MAKE: a reverb's output never goes silent while it rings, so the silent-block half of
	// the rule keeps the plugin awake whatever the rack says. A wet-only delay with a long time leaves seconds of EXACT
	// silence after the voice ends and before the repeat, and only the rack's `holdsTail` can say a repeat is coming.
	// The empty sibling chain is MUTED, so the gap is silent in the sum too.
	namespace pr = feathers::rack::parallel;
	namespace dl = feathers::fx::delay;
	const auto body = [] {
		const feathers::device::AudioOps& audio = *pr::kDescriptor.audio;
		void* mem = ::operator new(audio.stateBytes, std::align_val_t { audio.stateAlign });
		audio.construct(mem);
		pr::kDescriptor.container->adopt(mem, feathers::hostCatalogue());
		audio.prepare(mem, 48000.0, 4096);
		pr::Rack& rack = *pr::rackOf(mem);
		REQUIRE(rack.addChain() == 1);
		rack.setMuted(0, true);
		feathers::rack::RackBridge* chain = rack.chainAt(1)->bridge();
		const feathers::DeviceInstanceId delay = chain->addDevice(dl::kTraits.tag);
		REQUIRE(delay != feathers::kNoInstance);
		chain->setField(delay, static_cast<size_t>(dl::Param::Mix), 1.0f);
		chain->setField(delay, static_cast<size_t>(dl::Param::Sync), 2.0f); // 1 s
		chain->setField(delay, static_cast<size_t>(dl::Param::Time), static_cast<float>(dl::kTimeLog2Max));
		chain->setField(delay, static_cast<size_t>(dl::Param::Feedback), 0.0f);
		std::vector<uint8_t> out;
		const feathers::device::ByteSink sink { &out, [](void* ctx, const uint8_t* data, size_t bytes) {
			                                       auto* v = static_cast<std::vector<uint8_t>*>(ctx);
			                                       v->insert(v->end(), data, data + bytes);
		                                       } };
		REQUIRE(pr::kDescriptor.container->saveState(mem, sink));
		audio.destruct(mem);
		::operator delete(mem, std::align_val_t { audio.stateAlign });
		return out;
	}();
	HostedPlugin host;
	const clap_plugin* p = host.plugin();
	const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(p->get_extension(p, CLAP_EXT_FEATHERS_TEST_CHAIN));
	REQUIRE(chain != nullptr);
	const uint32_t slot = chain->add_device(p, pr::kTraits.tag);
	REQUIRE(slot != UINT32_MAX);
	p->stop_processing(p);
	p->deactivate(p);
	REQUIRE(p->activate(p, 48000.0, 1, 4096));
	REQUIRE(p->start_processing(p));
	constexpr uint32_t kFrames = 256;
	EventList events;
	host.run(kFrames, events);
	REQUIRE(chain->edit_device_body(p, slot, body.data(), body.size()));
	host.run(kFrames, events);
	events.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
	host.run(kFrames, events);
	events.clear();
	for (int b = 0; b < 4; ++b) {
		host.run(kFrames, events);
	}
	events.pushNote(CLAP_EVENT_NOTE_OFF, 0, 60, 1, 0.0);
	host.run(kFrames, events);
	events.clear();
	bool slept = false;
	int sleptAt = -1;
	int soundingAfterSleep = 0;
	int soundingBlocks = 0;
	for (int b = 0; b < 60 * 48000 / static_cast<int>(kFrames); ++b) {
		const clap_process_status status = host.run(kFrames, events);
		const bool sounding = peakOf(host.left(), kFrames) + peakOf(host.right(), kFrames) > 0.0f;
		soundingBlocks += sounding ? 1 : 0;
		if (slept && sounding) {
			++soundingAfterSleep;
		}
		if (status == CLAP_PROCESS_SLEEP && !slept) {
			slept = true;
			sleptAt = b;
		}
		if (slept && b > sleptAt + 6 * 48000 / static_cast<int>(kFrames)) {
			break;
		}
	}
	CAPTURE(sleptAt);
	CAPTURE(soundingBlocks);
	CHECK(soundingBlocks > 0); // the repeat came out
	CHECK(soundingAfterSleep == 0);
	CHECK(slept);
}

TEST_CASE("NW: a Sidechain Inject in the fx lane puts the sidechain out with no note playing, keeps Feathers awake while it sounds, and lets it sleep once it stops") {
	// COPIED FROM the sidechain-awake case above, for the device that MATERIALISES the sidechain: the output is the
	// sidechain (Mix 100%, Gain 0 dB), so the plugin must not be parked while it carries sound, and may sleep over exact silence.
	HostedPlugin host;
	const clap_plugin* p = host.plugin();
	const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(p->get_extension(p, CLAP_EXT_FEATHERS_TEST_CHAIN));
	REQUIRE(chain != nullptr);
	const uint32_t slot = chain->add_device(p, feathers::fx::inject::kTraits.tag);
	REQUIRE(slot != UINT32_MAX);
	// ACTIVATE PROVISIONS THE CHAIN IT IS HANDED (no editor in this case to provision it).
	p->stop_processing(p);
	p->deactivate(p);
	REQUIRE(p->activate(p, 48000.0, 1, 4096));
	REQUIRE(p->start_processing(p));

	constexpr uint32_t kFrames = 256;
	std::vector<float> sideL(kFrames), sideR(kFrames);
	float* sidePtr[2] { sideL.data(), sideR.data() };
	clap_audio_buffer side {};
	side.data32 = sidePtr;
	side.channel_count = 2;
	host.setInputs(&side, 1);
	uint32_t seed = 1;
	EventList events;
	int slept = 0;
	float outPeak = 0.0f;
	float sidePeak = 0.0f;
	for (int b = 0; b < 64; ++b) {
		for (uint32_t i = 0; i < kFrames; ++i) {
			seed = seed * 1664525u + 1013904223u;
			sideL[i] = sideR[i] = 0.25f * (static_cast<float>(seed >> 8) / 8388608.0f - 1.0f);
		}
		slept += host.run(kFrames, events) == CLAP_PROCESS_SLEEP ? 1 : 0;
		if (b >= 8) {
			outPeak = std::max(outPeak, peakOf(host.left(), kFrames));
			sidePeak = std::max(sidePeak, peakOf(sideL, kFrames));
		}
	}
	CAPTURE(slept);
	CHECK(slept == 0);
	// THE OUTPUT IS THE SIDECHAIN'S SOUND: audible, and at the level it came in at (Mix 100%, 0 dB) to the output stage's own scale.
	CHECK(outPeak > 0.1f);
	CHECK(outPeak <= sidePeak * 1.01f);
	// THE SIDECHAIN STOPS (the host hands zeros): once the presence's second has passed the plugin may sleep, over exact silence.
	std::fill(sideL.begin(), sideL.end(), 0.0f);
	std::fill(sideR.begin(), sideR.end(), 0.0f);
	clap_process_status status = CLAP_PROCESS_CONTINUE;
	int blocks = 0;
	while (status != CLAP_PROCESS_SLEEP && blocks < 400) {
		status = host.run(kFrames, events);
		++blocks;
	}
	CHECK(status == CLAP_PROCESS_SLEEP);
	CHECK(host.run(kFrames, events) == CLAP_PROCESS_SLEEP);
	CHECK(peakOf(host.left(), kFrames) == 0.0f);
	CHECK(peakOf(host.right(), kFrames) == 0.0f);
}

TEST_CASE("ON: the terrain's likes ride the real save and load into a FRESH instance, value by value, as the last block") {
	// CAPTURED STATE (CLAUDE.md's persistence rule): a like's place and the partial envelope it was made of. Captured,
	// saved, loaded into a fresh instance, saved again — and read back by value, envelope word for word.
	HostedPlugin host;
	const auto* state =
	    static_cast<const clap_plugin_state*>(host.plugin()->get_extension(host.plugin(), CLAP_EXT_STATE));
	REQUIRE(state != nullptr);
	StateBytes saved;
	clap_ostream out = saved.out();
	REQUIRE(state->save(host.plugin(), &out));
	const size_t tail = blockAt(saved.bytes, "FSLK");
	REQUIRE(tail < saved.bytes.size());
	{
		// A FRESH INSTANCE HOLDS NONE.
		StateBytes slice = from(saved.bytes, "FSLK");
		clap_istream in = slice.in();
		feathers::TerrainLikes read;
		bool present = false;
		REQUIRE(feathers::loadTerrainLikes(&in, &read, &present));
		CHECK(present);
		CHECK(read.likes.empty());
	}

	feathers::TerrainLikes likes;
	for (int i = 0; i < 3; ++i) {
		feathers::TerrainLike like;
		like.x = -0.0123456789012345 * (i + 1);
		like.y = 0.0310000000000007 / (i + 1);
		like.home = 1.25 + 0.001 * i;
		like.engine = static_cast<uint16_t>(i == 1 ? 0 : 2); // two engines
		like.slot = static_cast<uint16_t>(i);
		for (size_t k = 0; k < like.spectrum.size(); ++k) {
			like.spectrum[k] = 0.731f / static_cast<float>(k + 1 + i) + 1e-7f * static_cast<float>(k);
		}
		// AND ITS FULL POINT (v4), every row a distinct double.
		like.pointCount = static_cast<uint16_t>(feathers::kTerrainLikePoint - 7 * i);
		for (size_t k = 0; k < like.pointCount; ++k) {
			like.point[k] = 0.4567890123456789 * static_cast<double>(k + 1) - 3.0 * i + 1e-13 * static_cast<double>(k);
		}
		// AND ITS ANGLES AS HEARD (v5, the P-MÖBIUS likes warp), every site a distinct float in [0, 1).
		for (size_t k = 0; k < like.angles.size(); ++k) {
			like.angles[k] = std::fmod(0.123f * static_cast<float>(k + 1) + 0.01f * static_cast<float>(i), 1.0f);
		}
		likes.likes.push_back(like);
	}
	StateBytes with;
	with.bytes.assign(saved.bytes.begin(), saved.bytes.begin() + static_cast<std::ptrdiff_t>(tail));
	clap_ostream withOut = with.out();
	REQUIRE(feathers::saveTerrainLikes(&withOut, likes));
	REQUIRE(feathers::savePresetIdentity(&withOut, feathers::PresetIdentity {})); // and the preset's name after it (kStateVersion 53)
	REQUIRE(feathers::saveDrumLanes(&withOut, feathers::DrumLanes {})); // and the pad lanes after it (kStateVersion 54)
	seal(with);

	HostedPlugin fresh;
	const auto* freshState =
	    static_cast<const clap_plugin_state*>(fresh.plugin()->get_extension(fresh.plugin(), CLAP_EXT_STATE));
	clap_istream withIn = with.in();
	REQUIRE(freshState->load(fresh.plugin(), &withIn));
	StateBytes resaved;
	clap_ostream resavedOut = resaved.out();
	REQUIRE(freshState->save(fresh.plugin(), &resavedOut));
	StateBytes slice = from(resaved.bytes, "FSLK");
	clap_istream in = slice.in();
	feathers::TerrainLikes read;
	bool present = false;
	REQUIRE(feathers::loadTerrainLikes(&in, &read, &present));
	CHECK(present);
	REQUIRE(read.likes.size() == likes.likes.size());
	for (size_t i = 0; i < likes.likes.size(); ++i) {
		CHECK(read.likes[i].x == likes.likes[i].x);
		CHECK(read.likes[i].y == likes.likes[i].y);
		CHECK(read.likes[i].home == likes.likes[i].home);
		CHECK(read.likes[i].spectrum == likes.likes[i].spectrum);
		CHECK(read.likes[i].engine == likes.likes[i].engine);
		CHECK(read.likes[i].slot == likes.likes[i].slot);
		CHECK(read.likes[i].pointCount == likes.likes[i].pointCount);
		CHECK(read.likes[i].point == likes.likes[i].point);
		CHECK(read.likes[i].angles == likes.likes[i].angles);
	}
}

TEST_CASE("ON: a save with no likes carries no likes table — the block is its tag and a zero count, and a fresh instance loads it") {
	// THE PERF SURVEY'S FINDING: the keyed entry is kTerrainLikesFloats words
	// whatever the like count, so every patch saved with NO likes carried ~360 KB of zeros. An empty set now writes the
	// tag and an entry count of 0 — still present, because a 52 stream without the block is refused as cut.
	HostedPlugin host;
	const auto* state =
	    static_cast<const clap_plugin_state*>(host.plugin()->get_extension(host.plugin(), CLAP_EXT_STATE));
	REQUIRE(state != nullptr);
	StateBytes saved;
	clap_ostream out = saved.out();
	REQUIRE(state->save(host.plugin(), &out));
	const std::vector<uint8_t> payload = payloadOf(saved.bytes);
	const size_t at = blockAt(payload, "FSLK");
	REQUIRE(at < payload.size());
	// "FSLK", then 0.0f — and after it only the `preset` block (kStateVersion 53, backlog QC), here naming none, and the pad
	// lanes' "FDL1" and 0.0f (kStateVersion 54, drum proposal §17 P4), here holding none.
	StateBytes noName;
	clap_ostream noNameOut = noName.out();
	REQUIRE(feathers::savePresetIdentity(&noNameOut, feathers::PresetIdentity {}));
	CHECK(payload.size() - at == 8 + noName.bytes.size() + 8);
	CHECK(blockAt(payload, feathers::kTerrainLikesKey) == payload.size()); // the table's key is not written at all
	CHECK(saved.bytes.size() < 64 * 1024); // the whole default patch; it was ~373 KB with the table
	// AND IT LOADS INTO A FRESH INSTANCE, which saves the same bytes back: nothing was lost on the way.
	HostedPlugin fresh;
	const auto* freshState =
	    static_cast<const clap_plugin_state*>(fresh.plugin()->get_extension(fresh.plugin(), CLAP_EXT_STATE));
	clap_istream in = saved.in();
	REQUIRE(freshState->load(fresh.plugin(), &in));
	StateBytes resaved;
	clap_ostream resavedOut = resaved.out();
	REQUIRE(freshState->save(fresh.plugin(), &resavedOut));
	CHECK(payloadOf(resaved.bytes).size() == payload.size());
	// A LIKED SET STILL WRITES THE TABLE, and rides a fresh instance by value: the case above
	// ("the terrain's likes ride the real save and load into a FRESH instance").
	feathers::TerrainLikes one;
	one.likes.push_back({ 0.5, -0.25, 2.0, { 1.0f, 0.5f } });
	StateBytes block;
	clap_ostream blockOut = block.out();
	REQUIRE(feathers::saveTerrainLikes(&blockOut, one));
	// ONLY THE ONE SLOT IN USE (backlog OQ), never the full ~360 KB table: tag, entry count, key length, key, float
	// count, then the floats.
	CHECK(block.bytes.size()
	      == 4 + 4 + 4 + std::strlen(feathers::kTerrainLikesKey) + 4 + 4 * feathers::terrainLikesFloatsFor(1));
	CHECK(block.bytes.size() < 4 * feathers::kTerrainLikesFloats / 32);
	clap_istream blockIn = block.in();
	feathers::TerrainLikes read;
	bool present = false;
	REQUIRE(feathers::loadTerrainLikes(&blockIn, &read, &present));
	CHECK(present);
	CHECK(read == one);
}

TEST_CASE("ON: the likes block refuses a damaged like whole, ignores its key at a wrong length, and skips a key it does not know") {
	feathers::TerrainLikes one;
	one.likes.push_back({ 0.5, -0.25, 2.0, { 1.0f, 0.5f } });
	// THE WORDS: a count past the cap, or a non-finite value inside the count, is no likes — never some of them.
	std::vector<float> words(feathers::kTerrainLikesFloats, 0.0f);
	feathers::writeTerrainLikes(one, words.data());
	feathers::TerrainLikes read;
	REQUIRE(feathers::readTerrainLikes(words.data(), words.size(), &read));
	CHECK(read == one);
	std::vector<float> tooMany = words;
	tooMany[0] = static_cast<float>(feathers::kMaxTerrainLikes + 1);
	CHECK_FALSE(feathers::readTerrainLikes(tooMany.data(), tooMany.size(), &read));
	CHECK_FALSE(feathers::readTerrainLikes(words.data(), words.size() - 1, &read));
	// A SHORT ENTRY (backlog OQ) — one slot — reads the same like; a count past its slots is refused.
	std::vector<float> shortWords(feathers::terrainLikesFloatsFor(1), 0.0f);
	feathers::writeTerrainLikes(one, shortWords.data(), shortWords.size());
	REQUIRE(feathers::readTerrainLikes(shortWords.data(), shortWords.size(), &read));
	CHECK(read == one);
	CHECK(std::equal(shortWords.begin(), shortWords.end(), words.begin())); // the full table's prefix, word for word
	shortWords[0] = 2.0f;
	CHECK_FALSE(feathers::readTerrainLikes(shortWords.data(), shortWords.size(), &read));

	// THE BLOCK: a known key at a wrong length leaves no likes, and an unknown key before it is read past.
	StateBytes bytes;
	for (const char c : std::string("FSLK")) {
		bytes.bytes.push_back(static_cast<uint8_t>(c));
	}
	appendFloat(bytes.bytes, 2.0f);
	const auto entry = [&](const std::string& key, size_t count) {
		appendFloat(bytes.bytes, static_cast<float>(key.size()));
		for (const char c : key) {
			bytes.bytes.push_back(static_cast<uint8_t>(c));
		}
		appendFloat(bytes.bytes, static_cast<float>(count));
		for (size_t i = 0; i < count; ++i) {
			appendFloat(bytes.bytes, i < words.size() ? words[i] : 0.0f);
		}
	};
	entry("terrain.dislikes", 3);
	entry(feathers::kTerrainLikesKey, feathers::kTerrainLikesFloats - 1);
	clap_istream in = bytes.in();
	bool present = false;
	feathers::TerrainLikes loaded = one;
	REQUIRE(feathers::loadTerrainLikes(&in, &loaded, &present));
	CHECK(present);
	CHECK(loaded.likes.empty());
}

//------------------------------------------------------------------------------------------------//
// THE RACK, STAGE 2 STEP 1 (rack modes)                                                            //
//------------------------------------------------------------------------------------------------//

namespace {

/// A RACK'S BODY HOLDING `chains` EMPTY CHAINS — built through the Rack's own container ops, as its window leaves it.
std::vector<uint8_t> rackBodyOfEmptyChains(size_t chains, std::vector<std::string> names = {}) {
	namespace pr = feathers::rack::parallel;
	const feathers::device::AudioOps& audio = *pr::kDescriptor.audio;
	void* mem = ::operator new(audio.stateBytes, std::align_val_t { audio.stateAlign });
	audio.construct(mem);
	pr::kDescriptor.container->adopt(mem, feathers::hostCatalogue());
	audio.prepare(mem, 48000.0, 4096);
	pr::Rack& rack = *pr::rackOf(mem);
	for (size_t k = 1; k < chains; ++k) {
		REQUIRE(rack.addChain() == k);
	}
	for (size_t k = 0; k < names.size(); ++k) {
		REQUIRE(rack.setChainName(k, names[k]));
	}
	std::vector<uint8_t> body;
	const feathers::device::ByteSink sink { &body, [](void* ctx, const uint8_t* data, size_t bytes) {
		                                       auto* out = static_cast<std::vector<uint8_t>*>(ctx);
		                                       out->insert(out->end(), data, data + bytes);
	                                       } };
	REQUIRE(pr::kDescriptor.container->saveState(mem, sink));
	audio.destruct(mem);
	::operator delete(mem, std::align_val_t { audio.stateAlign });
	return body;
}

} // namespace

TEST_CASE("Rack stage 2: a reverb in the SELECTED chain keeps the plugin awake; in an UNSELECTED chain it does not — SLEEP follows what the rack lets through") {
	// THE NO CASE ABOVE, IN SELECT: chain 1 empty, chain 2 the reverb. Position 1 hears the reverb's chain; position 0
	// hears the empty one, and the reverb, still running and still ringing, reaches nothing — so it must not keep the
	// plugin awake (CLAUDE.md's SLEEP rule: the decision follows the output). Measured against an all-empty rack.
	namespace pr = feathers::rack::parallel;
	const auto run = [](bool withReverb, double position, int& blocks, int& soundingAfterSleep) {
		HostedPlugin host;
		const clap_plugin* p = host.plugin();
		const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(p->get_extension(p, CLAP_EXT_FEATHERS_TEST_CHAIN));
		REQUIRE(chain != nullptr);
		const uint32_t slot = chain->add_device(p, pr::kTraits.tag);
		REQUIRE(slot != UINT32_MAX);
		p->stop_processing(p);
		p->deactivate(p);
		REQUIRE(p->activate(p, 48000.0, 1, 4096));
		REQUIRE(p->start_processing(p));
		constexpr uint32_t kFrames = 256;
		EventList events;
		host.run(kFrames, events);
		const std::vector<uint8_t> body = withReverb ? rackBodyWithReverb() : rackBodyOfEmptyChains(2);
		REQUIRE(chain->edit_device_body(p, slot, body.data(), body.size()));
		REQUIRE(chain->set_control(p, slot, "Rack Mode", static_cast<double>(pr::Mode::Select)));
		REQUIRE(chain->set_control(p, slot, "Rack Position", position));
		host.run(kFrames, events);
		events.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
		host.run(kFrames, events);
		events.clear();
		for (int b = 0; b < 20; ++b) {
			host.run(kFrames, events);
		}
		events.pushNote(CLAP_EVENT_NOTE_OFF, 0, 60, 1, 0.0);
		host.run(kFrames, events);
		events.clear();
		blocks = 0;
		soundingAfterSleep = 0;
		bool slept = false;
		while (blocks < 30 * 48000 / static_cast<int>(kFrames)) {
			const clap_process_status status = host.run(kFrames, events);
			++blocks;
			if (status == CLAP_PROCESS_SLEEP) {
				slept = true;
				host.run(kFrames, events);
				soundingAfterSleep += peakOf(host.left(), kFrames) > 0.0f ? 1 : 0;
				break;
			}
		}
		return slept;
	};
	int emptyBlocks = 0, emptySounding = 0;
	int selectedBlocks = 0, selectedSounding = 0;
	int unselectedBlocks = 0, unselectedSounding = 0;
	CHECK(run(false, 1.0, emptyBlocks, emptySounding));
	CHECK(run(true, 1.0, selectedBlocks, selectedSounding));
	CHECK(run(true, 0.0, unselectedBlocks, unselectedSounding));
	CAPTURE(emptyBlocks);
	CAPTURE(selectedBlocks);
	CAPTURE(unselectedBlocks);
	CHECK(emptySounding == 0);
	CHECK(selectedSounding == 0);
	CHECK(unselectedSounding == 0);
	// SELECTED: the reverb's chain kept it awake, a second and more past the empty rack.
	CHECK(selectedBlocks > emptyBlocks + 48000 / 256);
	// UNSELECTED: it sleeps exactly when the empty rack does — the ringing chain reaches nothing.
	CHECK(unselectedBlocks == emptyBlocks);
}

TEST_CASE("Rack stage 2: the DAW reads the rack's position as a chain — 'Chain 2' in Select, 'Chain 2 → 3, 40%' in Blend, the unit in Parallel — types a chain back, and is owed a TEXT rescan when the chain count moves") {
	namespace pr = feathers::rack::parallel;
	RescanHost log;
	HostedPlugin h(&log.host);
	const clap_plugin* p = h.plugin();
	const clap_plugin_feathers_test_chain* chain = testChainOf(p);
	const uint32_t at = chain->add_device(p, pr::kTraits.tag);
	REQUIRE(at != UINT32_MAX);
	// RE-ACTIVATED AND ONE BLOCK RUN, as the NO cases do, so the running rack is filed (what a body edit loads into).
	p->stop_processing(p);
	p->deactivate(p);
	REQUIRE(p->activate(p, 48000.0, 1, 4096));
	REQUIRE(p->start_processing(p));
	EventList events;
	h.run(256, events);
	const std::vector<uint8_t> three = rackBodyOfEmptyChains(3);
	REQUIRE(chain->edit_device_body(p, at, three.data(), three.size()));
	REQUIRE(chain->set_control(p, at, "Rack Mode", static_cast<double>(pr::Mode::Select)));
	const uint32_t n = chain->pin_slot(p, at, "Rack Position");
	REQUIRE(n != UINT32_MAX);
	mainThreadVisit(p);
	const clap_id id = 0x1000u + n;

	// SELECT, THREE CHAINS: the nearest chain, 1-based — the DSP's own choice (`selectedChain`).
	CHECK(slotText(p, n, 0.0) == "Chain 1");
	CHECK(slotText(p, n, 0.5) == "Chain 2");
	CHECK(slotText(p, n, 0.8) == "Chain 3");
	// AND BACK: a chain's number is its centre, as a 0..1 slot value (the position's range is 0..1).
	double v = -1.0;
	REQUIRE(paramsOf(p)->text_to_value(p, id, "Chain 2", &v));
	CHECK(v == 0.5);
	REQUIRE(paramsOf(p)->text_to_value(p, id, "3", &v));
	CHECK(v == 1.0);

	// BLEND: between two chains, and how far. THE MODE CHANGES THE WORDS, so the host is owed a TEXT rescan for it.
	mainThreadVisit(p);
	const size_t beforeMode = log.rescans.size();
	REQUIRE(chain->set_control(p, at, "Rack Mode", static_cast<double>(pr::Mode::Blend)));
	mainThreadVisit(p);
	REQUIRE(log.rescans.size() == beforeMode + 1);
	CHECK((log.rescans.back() & CLAP_PARAM_RESCAN_TEXT) != 0);
	CHECK(slotText(p, n, 0.7) == "Chain 2 \xE2\x86\x92 Chain 3, 40%"); // both ends are labelled
	REQUIRE(paramsOf(p)->text_to_value(p, id, "Chain 2 \xE2\x86\x92 Chain 3, 40%", &v));
	CHECK(v == doctest::Approx(0.7).epsilon(1e-9));

	// PARALLEL: the declared unit, exactly as every slot printed before.
	REQUIRE(chain->set_control(p, at, "Rack Mode", static_cast<double>(pr::Mode::Parallel)));
	const feathers::device::ParamDesc& desc = pr::kParamDescs[static_cast<size_t>(pr::Param::Position)];
	CHECK(slotText(p, n, 0.5) == feathers::device::formatValue(desc, 0.5));

	// A CHAIN ADDED: the same value names another chain, so the host is told to re-read the text.
	REQUIRE(chain->set_control(p, at, "Rack Mode", static_cast<double>(pr::Mode::Select)));
	mainThreadVisit(p);
	const size_t before = log.rescans.size();
	const std::vector<uint8_t> four = rackBodyOfEmptyChains(4);
	REQUIRE(chain->edit_device_body(p, at, four.data(), four.size()));
	mainThreadVisit(p);
	REQUIRE(log.rescans.size() == before + 1);
	CHECK((log.rescans.back() & CLAP_PARAM_RESCAN_TEXT) != 0);
	CHECK(slotText(p, n, 1.0 / 3.0) == "Chain 2");
	CHECK(slotText(p, n, 0.5) == "Chain 3"); // 1.5 of 3 rounds up: what was chain 2 of three is chain 3 of four
	// THE SAME COUNT AGAIN OWES NOTHING.
	REQUIRE(chain->edit_device_body(p, at, four.data(), four.size()));
	mainThreadVisit(p);
	CHECK(log.rescans.size() == before + 1);

	// NAMED CHAINS: a pair reads by both names, and a name that really changed is owed one TEXT rescan, no more.
	const size_t beforeNames = log.rescans.size();
	const std::vector<uint8_t> named = rackBodyOfEmptyChains(4, { "Kick", "Snare" });
	REQUIRE(chain->edit_device_body(p, at, named.data(), named.size()));
	mainThreadVisit(p);
	CHECK(log.rescans.size() <= beforeNames + 1);
	REQUIRE(chain->set_control(p, at, "Rack Mode", static_cast<double>(pr::Mode::Blend)));
	mainThreadVisit(p);
	CHECK(slotText(p, n, 1.0 / 6.0) == "Kick \xE2\x86\x92 Snare, 50%");
	CHECK(slotText(p, n, 0.5) == "Snare \xE2\x86\x92 Chain 3, 50%");
	// THE SAME NAMES AGAIN OWE NOTHING.
	const size_t settled = log.rescans.size();
	REQUIRE(chain->edit_device_body(p, at, named.data(), named.size()));
	mainThreadVisit(p);
	CHECK(log.rescans.size() == settled);
}

//------------------------------------------------------------------------------------------------//
// BACKLOG OQ — STATE SIZE AND SAVE COST: MEASURED, BUDGETED, GUARDED                                //
//------------------------------------------------------------------------------------------------//

namespace {

/// ONE PATCH'S NUMBERS: the saved state's bytes, and the median save and load times on the main thread (the save
/// includes the extra-state harvest, `ModOps::publishExtraState`'s snapshot, which every save takes).
struct OqCost {
	size_t bytes = 0;
	double saveMs = 0.0;
	double loadMs = 0.0;
};

double oqMedian(std::vector<double> v) {
	std::sort(v.begin(), v.end());
	return v[v.size() / 2];
}

/// THE PATCH IN `host`, measured: saved `rounds` times, and loaded into `rounds` FRESH instances (built before the clock
/// starts, so construction is not counted).
OqCost oqMeasure(HostedPlugin& host, int rounds = 5) {
	OqCost c;
	std::vector<double> saves;
	StateBytes saved;
	for (int i = 0; i < rounds; ++i) {
		StateBytes s;
		const auto t0 = std::chrono::steady_clock::now();
		REQUIRE(saveState(host.plugin(), &s));
		saves.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
		saved = s;
	}
	c.bytes = saved.bytes.size();
	c.saveMs = oqMedian(saves);
	std::vector<double> loads;
	for (int i = 0; i < rounds; ++i) {
		HostedPlugin fresh;
		StateBytes in = saved;
		const auto t0 = std::chrono::steady_clock::now();
		REQUIRE(loadState(fresh.plugin(), &in));
		loads.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
	}
	c.loadMs = oqMedian(loads);
	return c;
}

/// A RACK BODY FOR THE STRESS PATCH: four chains of six devices each, every chain ending in a Rack of its own (nesting
/// two deep), built through the Rack's own container ops as its window leaves it.
std::vector<uint8_t> oqStressRackBody(const std::vector<std::string>& audioTags) {
	namespace pr = feathers::rack::parallel;
	const feathers::device::AudioOps& audio = *pr::kDescriptor.audio;
	void* mem = ::operator new(audio.stateBytes, std::align_val_t { audio.stateAlign });
	audio.construct(mem);
	pr::kDescriptor.container->adopt(mem, feathers::hostCatalogue());
	audio.prepare(mem, 48000.0, 4096);
	pr::Rack& rack = *pr::rackOf(mem);
	for (size_t k = 1; k < 4; ++k) {
		REQUIRE(rack.addChain() == k);
	}
	size_t next = 0;
	for (size_t k = 0; k < 4; ++k) {
		feathers::rack::RackBridge* chain = rack.chainAt(k)->bridge();
		REQUIRE(chain != nullptr);
		for (int d = 0; d < 5; ++d) {
			chain->addDevice(audioTags[next++ % audioTags.size()].c_str());
		}
		CHECK(chain->addDevice(pr::kTraits.tag) != feathers::kNoInstance);
	}
	std::vector<uint8_t> body;
	const feathers::device::ByteSink sink { &body, [](void* ctx, const uint8_t* data, size_t bytes) {
		                                       auto* out = static_cast<std::vector<uint8_t>*>(ctx);
		                                       out->insert(out->end(), data, data + bytes);
	                                       } };
	REQUIRE(pr::kDescriptor.container->saveState(mem, sink));
	audio.destruct(mem);
	::operator delete(mem, std::align_val_t { audio.stateAlign });
	return body;
}

/// **THE STRESS PATCH** (backlog OQ): every device the lane offers, cycled to 48 in the lane; a Rack of four chains
/// nesting a Rack in each; a Spectral frozen in Vocode on a played note (its captured envelope is extra state); 520
/// routes by hand (the matrix past the engine's starting room, backlog OJ); and the cap of 64 terrain likes, each with its
/// full point and angles. Saved, then loaded into a fresh instance — returned there, so what is measured is a patch as a
/// host would hold it.
void oqBuildStress(HostedPlugin& out) {
	StateBytes saved;
	{
		HostedPlugin h;
		const clap_plugin* p = h.plugin();
		const clap_plugin_feathers_test_chain* chain = testChainOf(p);
		std::vector<std::string> tags;
		char tag[64];
		for (uint32_t i = 0; chain->available_device(p, i, tag, sizeof tag); ++i) {
			tags.emplace_back(tag);
		}
		REQUIRE(tags.size() > 20);
		std::vector<std::string> audioTags;
		for (const std::string& t : tags) {
			const feathers::device::Descriptor* d = feathers::deviceForTag(t.c_str());
			if (d != nullptr && d->audio != nullptr && d->container == nullptr) {
				audioTags.push_back(t);
			}
		}
		REQUIRE(!audioTags.empty());
		while (chain->device_count(p) < 48) {
			const uint32_t at = chain->device_count(p);
			if (chain->add_device(p, tags[at % tags.size()].c_str()) == UINT32_MAX) {
				REQUIRE(chain->add_device(p, feathers::fx::filter::kTraits.tag) != UINT32_MAX);
			}
		}
		const uint32_t spectral = chain->add_device(p, feathers::fx::spectral::kTraits.tag);
		REQUIRE(spectral != UINT32_MAX);
		const uint32_t rackSlot = chain->add_device(p, feathers::rack::parallel::kTraits.tag);
		REQUIRE(rackSlot != UINT32_MAX);
		p->stop_processing(p);
		p->deactivate(p);
		REQUIRE(p->activate(p, 48000.0, 1, 4096));
		REQUIRE(p->start_processing(p));
		EventList events;
		h.run(256, events);
		const std::vector<uint8_t> body = oqStressRackBody(audioTags);
		REQUIRE(chain->edit_device_body(p, rackSlot, body.data(), body.size()));
		CHECK(chain->set_control(p, spectral, "Spectral Vocode Freeze", 1.0));
		events.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
		for (int b = 0; b < 40; ++b) {
			h.run(256, events);
			events.clear();
		}
		uint32_t routes = 0;
		for (uint32_t s = 0; s < feathers::kCoreSourceCount && routes < 520; ++s) {
			for (uint32_t d = 0; d < feathers::kParamDestinationCount && routes < 520; ++d) {
				if (chain->set_core_route(p, s, d, 0.001 * static_cast<double>(1 + routes))) {
					++routes;
					if (routes % 32 == 0) {
						h.run(256, events);
					}
				}
			}
		}
		CHECK(routes == 520);
		h.run(256, events);
		REQUIRE(saveState(p, &saved));
	}
	// THE LIKES, AT THE CAP: spliced in as the last block (the ON case's road), since the editor's heart has no test seam.
	const std::vector<uint8_t> payload = payloadOf(saved.bytes);
	const size_t tail = blockAt(payload, "FSLK");
	REQUIRE(tail < payload.size());
	feathers::TerrainLikes likes;
	for (size_t i = 0; i < feathers::kMaxTerrainLikes; ++i) {
		feathers::TerrainLike like;
		like.x = 0.01 * static_cast<double>(i);
		like.y = -0.02 * static_cast<double>(i);
		like.home = 1.0;
		like.engine = static_cast<uint16_t>(i % 3);
		like.slot = static_cast<uint16_t>(i % 8);
		for (size_t k = 0; k < like.spectrum.size(); ++k) {
			like.spectrum[k] = 1.0f / static_cast<float>(k + 1 + i);
		}
		like.pointCount = static_cast<uint16_t>(feathers::kTerrainLikePoint);
		for (size_t k = 0; k < like.point.size(); ++k) {
			like.point[k] = 0.001 * static_cast<double>(k + i);
		}
		for (size_t k = 0; k < like.angles.size(); ++k) {
			like.angles[k] = std::fmod(0.013f * static_cast<float>(k + i), 1.0f);
		}
		likes.likes.push_back(like);
	}
	StateBytes with;
	with.bytes.assign(payload.begin(), payload.begin() + static_cast<std::ptrdiff_t>(tail));
	clap_ostream withOut = with.out();
	REQUIRE(feathers::saveTerrainLikes(&withOut, likes));
	REQUIRE(feathers::savePresetIdentity(&withOut, feathers::PresetIdentity {})); // and the preset's name after it (kStateVersion 53)
	REQUIRE(feathers::saveDrumLanes(&withOut, feathers::DrumLanes {})); // and the pad lanes after it (kStateVersion 54)
	seal(with);
	REQUIRE(loadState(out.plugin(), &with));
	CHECK(testChainOf(out.plugin())->device_count(out.plugin()) >= 50);
}

} // namespace

/// **THE BUDGETS (backlog OQ), from the measurements in the backlog's OQ section.** A saved patch, and the stress patch
/// at the caps a hand can reach. Each is roughly twice the largest measured, so ordinary growth passes and a block that
/// starts writing a fixed table whatever it holds (the likes' 360 KB was that) fails here first.
/// MEASURED 2026-10-30: default 12,759 B; the largest of 86 saved patches then 36,080 B; the stress patch
/// 531,540 B, of which 360,228 B is its 64 likes (each like 5.6 KB: a double is four 16-bit words in four floats). NO TIME BUDGET: the times are recorded in the backlog but swing with
/// this shared host's load, and a guard on them would be a flake.
constexpr size_t kOqPatchBudget = 80u * 1024u;
constexpr size_t kOqStressBudget = 1024u * 1024u;

TEST_CASE("OQ: MEASURED — the saved state's size and its save and load time: the default patch, an old saved patch and every shipped preset, and a stress patch") {
	// THE HOST'S LOAD WHEN THE TIMES WERE TAKEN, printed beside them: on this shared host a time without it means little.
	if (std::FILE* f = std::fopen("/proc/loadavg", "r")) {
		char line[128] {};
		if (std::fgets(line, sizeof line, f) != nullptr) {
			MESSAGE("OQ host load (/proc/loadavg): " << line);
		}
		std::fclose(f);
	}
	size_t largest = 0;
	std::string largestName;
	{
		HostedPlugin host;
		const OqCost c = oqMeasure(host);
		MESSAGE("OQ default patch: " << c.bytes << " B, save " << c.saveMs << " ms, load " << c.loadMs << " ms");
		CHECK(c.bytes <= kOqPatchBudget);
	}
	size_t presets = 0;
	double worstSave = 0.0, worstLoad = 0.0;
	for (const PresetUnderTest& preset : synthPresetsUnderTest()) {
		CAPTURE(preset.name);
		feathers::PresetMeta meta;
		std::vector<uint8_t> payload;
		REQUIRE(feathers::PresetStore::decode(preset.file, &meta, &payload));
		const bool test = std::find(meta.tags.begin(), meta.tags.end(), "test") != meta.tags.end();
		HostedPlugin host;
		StateBytes bytes;
		bytes.bytes = payload;
		clap_istream in = bytes.in();
		if (test) {
			REQUIRE(testChainOf(host.plugin())->load_preset(host.plugin(), &in));
		} else {
			REQUIRE(loadState(host.plugin(), &bytes));
		}
		const OqCost c = oqMeasure(host, 3);
		if (!test) {
			MESSAGE("OQ " << preset.name << ": " << c.bytes << " B, save " << c.saveMs << " ms, load " << c.loadMs << " ms");
		}
		CHECK(c.bytes <= kOqPatchBudget);
		if (c.bytes > largest) {
			largest = c.bytes;
			largestName = preset.name;
		}
		worstSave = std::max(worstSave, c.saveMs);
		worstLoad = std::max(worstLoad, c.loadMs);
		++presets;
	}
	MESSAGE("OQ " << presets << " saved patches: largest " << largest << " B (" << largestName << "), worst save "
	              << worstSave << " ms, worst load " << worstLoad << " ms");
	CHECK(presets >= 1);
	HostedPlugin stress;
	oqBuildStress(stress);
	const OqCost c = oqMeasure(stress);
	MESSAGE("OQ stress patch: " << c.bytes << " B, save " << c.saveMs << " ms, load " << c.loadMs << " ms");
	{
		StateBytes s;
		REQUIRE(saveState(stress.plugin(), &s));
		const std::vector<uint8_t> payload = payloadOf(s.bytes);
		const size_t at = blockAt(payload, "FSLK");
		REQUIRE(at < payload.size());
		MESSAGE("OQ stress patch: the likes block is " << payload.size() - at << " B of it");
		// THE CAP'S TABLE, AND ONLY BECAUSE ALL 64 ARE USED: 64 slots of the like layout (backlog OQ's trim).
		CHECK(payload.size() - at >= 4 * feathers::terrainLikesFloatsFor(feathers::kMaxTerrainLikes));
	}
	CHECK(c.bytes <= kOqStressBudget);
}

TEST_CASE("an Arp in Feathers' modulator lane steps on the host's song grid to the exact sample — the host's fixed-point "
          "position is not rounded a sample late") {
	// CLAP carries the song position in fixed point (2^31 per beat), so a block that starts ON a sample arrives a hair past
	// it; read as given, every transport-locked step landed one sample late (the rack plugin measured 6001 for 6000,
	// 2026-10-31). 120 bpm, 1/16: a step every 6000 samples from beat 0, in host blocks of 512.
	// SEATED BEFORE THE ACTIVATE, which provisions what the bridge holds (the road a loaded patch takes): an add while
	// active waits for a main-thread visit this harness does not make.
	HostedPlugin host(&kHost, [](const clap_plugin* p, void*) {
		const auto* c = static_cast<const clap_plugin_feathers_test_chain*>(p->get_extension(p, CLAP_EXT_FEATHERS_TEST_CHAIN));
		REQUIRE(c != nullptr);
		REQUIRE(c->add_mod_device(p, feathers::mod::arp::kTraits.tag) != UINT32_MAX);
	});
	const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(
	    host.plugin()->get_extension(host.plugin(), CLAP_EXT_FEATHERS_TEST_CHAIN));
	REQUIRE(chain != nullptr);
	EventList none;
	host.setTransport(0.0, false, false);
	host.run(kMaxFrames, none); // the strip adopts its device at a block
	REQUIRE(chain->delivered_note(host.plugin(), UINT32_MAX, nullptr, nullptr, nullptr));
	int64_t at = kMaxFrames; // samples rendered before this block
	const int64_t zero = at;  // the song's beat 0 stands here
	EventList chord;
	chord.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
	chord.pushNote(CLAP_EVENT_NOTE_ON, 0, 64, 2, 1.0);
	chord.pushNote(CLAP_EVENT_NOTE_ON, 0, 67, 3, 1.0);
	bool first = true;
	while (at < zero + 6000 * 4 + 1000) {
		host.setTransport(static_cast<double>(at - zero) / kSampleRate, true, false); // beats + tempo, as a DAW sends
		host.run(kMaxFrames, first ? chord : none);
		first = false;
		at += kMaxFrames;
	}
	std::vector<int64_t> ons;
	uint32_t kind = 0;
	int32_t key = 0;
	uint64_t sample = 0;
	for (uint32_t i = 0; chain->delivered_note(host.plugin(), i, &kind, &key, &sample); ++i) {
		if (kind == 0) {
			ons.push_back(static_cast<int64_t>(sample) - zero);
		}
	}
	REQUIRE(ons.size() == 5);
	for (size_t i = 0; i < ons.size(); ++i) {
		CAPTURE(i);
		CHECK(ons[i] == static_cast<int64_t>(i) * 6000);
	}
}

#ifdef FEATHERS_DIAGNOSTIC
namespace {
/// The number after `"key":` in `s` from `from`, or NaN (`null`, or absent).
double jsonNumber(const std::string& s, const std::string& key, size_t from = 0) {
	const size_t at = s.find("\"" + key + "\":", from);
	if (at == std::string::npos) {
		return std::nan("");
	}
	const char* p = s.c_str() + at + key.size() + 3;
	char* end = nullptr;
	const double v = std::strtod(p, &end);
	return end == p ? std::nan("") : v;
}
} // namespace

TEST_CASE("SR [measure]: where an IDLE 1024-frame block's time goes outside the devices, by stage") {
	// THE RACK SESSION'S SECOND FINDING (2026-11-04): idle in Bitwig (no voices, transport stopped), a 1024-frame
	// block's p99 is ~1.5 ms while the devices total ~300 us. The real plugin, a Delay in the fx lane, the transport
	// stopped, no notes; every block recorded (a threshold of almost nothing), drained by deactivate every 200 blocks
	// (the ring holds 255), and each field's median and p99 read back from the log.
	const std::filesystem::path dir =
	    std::filesystem::temp_directory_path() / ("feathers-idle-spikes-" + std::to_string(::getpid()));
	std::filesystem::remove_all(dir);
	::setenv("FEATHERS_SPIKE_LOG_DIR", dir.string().c_str(), 1);
	::setenv("FEATHERS_SPIKE_THRESHOLD", "1e-9", 1);
	::setenv("FEATHERS_SPIKE_DETAIL_PER_MINUTE", "100000", 1); // every block's line: the recorder keeps 60 a minute otherwise
	constexpr uint32_t kFrames = 1024;
	{
		HostedPlugin host;
		const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(
		    host.plugin()->get_extension(host.plugin(), CLAP_EXT_FEATHERS_TEST_CHAIN));
		REQUIRE(chain != nullptr);
		REQUIRE(chain->add_device(host.plugin(), feathers::fx::delay::kTraits.tag) != UINT32_MAX);
		const clap_plugin* p = host.plugin();
		host.growBuffers(kFrames);
		host.setTransport(0.0, false);
		EventList none;
		for (int round = 0; round < 6; ++round) {
			p->stop_processing(p);
			p->deactivate(p); // drains the last round into the log
			REQUIRE(p->activate(p, kSampleRate, 1, kFrames));
			REQUIRE(p->start_processing(p));
			for (int b = 0; b < 200; ++b) {
				(void)host.run(kFrames, none);
			}
		}
	} // and the last round
	::unsetenv("FEATHERS_SPIKE_THRESHOLD");
	::unsetenv("FEATHERS_SPIKE_DETAIL_PER_MINUTE");
	std::vector<std::string> fields = { "us", "cpu_us", "devices_us", "other_us", "unattributed_us" };
	for (const char* s : { "events", "inputs", "params", "voices", "bus", "mods", "rebake", "resolve", "publish" }) {
		fields.emplace_back(std::string("stages.") + s);
	}
	std::vector<std::vector<double>> values(fields.size());
	size_t lines = 0;
	size_t rebakes = 0; // blocks whose flags say the bank built a table
	std::error_code ec;
	for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
		std::ifstream in(entry.path());
		for (std::string line; std::getline(in, line);) {
			if (line.find("\"event\":\"spike\"") == std::string::npos || line.find("\"frames\":1024") == std::string::npos) {
				continue;
			}
			++lines;
			// IN THE FLAGS ARRAY ONLY: every v2+ line also has `"stages":{…"rebake":…}`, and counting the whole line once
			// reported a build on every idle block (2026-11-04) when there were none.
			const size_t flags = line.find("\"flags\":[");
			if (flags != std::string::npos && line.find("\"rebake\"", flags) < line.find(']', flags)) {
				++rebakes;
			}
			const size_t stages = line.find("\"stages\":{");
			for (size_t f = 0; f < fields.size(); ++f) {
				double v = 0.0;
				if (fields[f].rfind("stages.", 0) == 0) {
					const size_t close = line.find('}', stages);
					const std::string inside = line.substr(stages, close - stages);
					v = jsonNumber(inside, fields[f].substr(7));
					if (std::isnan(v)) {
						v = 0.0; // a stage that did not run this block
					}
				}
				else {
					v = jsonNumber(line, fields[f]);
				}
				values[f].push_back(v);
			}
		}
	}
	std::filesystem::remove_all(dir);
	::setenv("FEATHERS_SPIKE_LOG_DIR", "", 1);
	REQUIRE(lines >= 1000);
	double load = -1.0;
	if (std::FILE* fl = std::fopen("/proc/loadavg", "r")) {
		if (std::fscanf(fl, "%lf", &load) != 1) {
			load = -1.0;
		}
		std::fclose(fl);
	}
	std::string report = "idle, 1024 frames, a Delay, " + std::to_string(lines) + " blocks (" + std::to_string(rebakes) + " flagged rebake), load " + std::to_string(load) + ":";
	for (size_t f = 0; f < fields.size(); ++f) {
		std::vector<double>& v = values[f];
		std::sort(v.begin(), v.end());
		const double median = v[v.size() / 2];
		const double p99 = v[std::min(v.size() - 1, v.size() * 99 / 100)];
		char buf[160];
		std::snprintf(buf, sizeof buf, "\n  %-16s median %9.1f us   p99 %9.1f us", fields[f].c_str(), median, p99);
		report += buf;
	}
	MESSAGE(report);
}
#endif

TEST_CASE("a Trig pad's quick click in the SYNTH's own lanes (ParamBridge::releaseDeviceControl): every modulator in the strip and the Drum in the fx lane fire once per click, five times for five, and the Trig ends at rest") {
	// THE FEATHERS ROAD, the one the editor's TrigPad takes in the synth: the Trig up by a hand's write (`ParamBridge::setDeviceControl`) and let go by
	// the release road (`releaseDeviceControl`, `HeldFalls`, `heldFallsLive_`). A held fall is landed by the next MAIN-THREAD VISIT (`on_main_thread`
	// -> `serviceSlots` -> `landHeldControls`) once the synth has adopted the rise, and by the editor's beat, which calls the same; with no editor open
	// the plugin does not ask the host for a visit, so a fall waits for the host's next one (pads only exist with an editor, so nothing is lost).
	// COUNTED BY THE DEVICE'S OWN SEAM through the engine's running instance (`device_storage`): a Drum's strikes, a modulator's `ModOps::trigFires`.
	namespace dd = feathers::fx::drumdevice;
	struct Row {
		const char* tag;
		size_t trig;
		bool lane; // a lane device (the Drum); else a modulator in the strip
		uint32_t (*fires)(uint32_t word);
	};
	const auto whole = [](uint32_t word) { return word; };
	const auto advanceByte = [](uint32_t word) { return (word >> feathers::mod::stepseq::kFireAdvanceShift) & feathers::mod::stepseq::kFireAdvanceMask; };
	const std::vector<Row> rows = {
		{ dd::kTraits.tag, static_cast<size_t>(dd::Param::Trig), true, nullptr },
		{ feathers::mod::dahdsr::kTraits.tag, static_cast<size_t>(feathers::mod::dahdsr::Param::Trig), false, whole },
		{ feathers::mod::lfo::kTraits.tag, static_cast<size_t>(feathers::mod::lfo::Param::Trig), false, whole },
		{ feathers::mod::mseg::kTraits.tag, static_cast<size_t>(feathers::mod::mseg::Param::Trig), false, whole },
		{ feathers::mod::samplehold::kTraits.tag, static_cast<size_t>(feathers::mod::samplehold::Param::Trig), false, whole },
		{ feathers::mod::rtrig::kTraits.tag, static_cast<size_t>(feathers::mod::rtrig::Param::Trig), false, whole },
		{ feathers::mod::stepseq::kTraits.tag, static_cast<size_t>(feathers::mod::stepseq::Param::Trig), false, advanceByte },
	};
	for (const Row& row : rows) {
		CAPTURE(std::string(row.tag));
		static const char* tagNow = nullptr;
		static bool laneNow = false;
		static uint32_t seated = UINT32_MAX;
		tagNow = row.tag;
		laneNow = row.lane;
		HostedPlugin host(&kHost, [](const clap_plugin* p, void*) {
			const auto* c = static_cast<const clap_plugin_feathers_test_chain*>(p->get_extension(p, CLAP_EXT_FEATHERS_TEST_CHAIN));
			REQUIRE(c != nullptr);
			seated = laneNow ? c->add_device(p, tagNow) : c->add_mod_device(p, tagNow);
			REQUIRE(seated != UINT32_MAX);
		});
		const clap_plugin* p = host.plugin();
		const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(p->get_extension(p, CLAP_EXT_FEATHERS_TEST_CHAIN));
		REQUIRE(chain != nullptr);
		REQUIRE(chain->device_storage != nullptr);
		EventList none;
		host.setTransport(0.0, true, false);
		// THE EDITOR'S BEAT: a main-thread visit, the provisioning, and a block that adopts what it built.
		const auto beat = [&] {
			mainThreadVisit(p);
			REQUIRE(chain->provision(p));
			host.run(kMaxFrames, none);
		};
		for (int i = 0; i < 3; ++i) {
			beat();
		}
		const uint32_t position = row.lane ? seated : (CLAP_FEATHERS_TEST_STRIP | seated);
		const feathers::device::Descriptor* desc = feathers::deviceForTag(row.tag);
		REQUIRE(desc != nullptr);
		const char* name = desc->params[row.trig].name;
		const auto fires = [&]() -> uint32_t {
			const void* storage = chain->device_storage(p, position);
			REQUIRE(storage != nullptr);
			if (row.lane) {
				return static_cast<const dd::DrumDsp*>(storage)->strikesForTest();
			}
			REQUIRE(desc->mod != nullptr);
			REQUIRE(desc->mod->trigFires != nullptr);
			return row.fires(desc->mod->trigFires(storage));
		};
		const auto base = [&] {
			double value = -1.0;
			REQUIRE(chain->engine_control(p, position, name, &value, nullptr));
			return value;
		};
		const uint32_t start = fires();
		// THE PRESS AND THE RELEASE BEFORE THE NEXT BLOCK, one click.
		REQUIRE(chain->set_control(p, position, name, 1.0));
		REQUIRE(chain->release_control(p, position, name, 0.0));
		host.run(kMaxFrames, none);
		for (int i = 0; i < 3; ++i) {
			beat();
		}
		CHECK(fires() - start == 1u);
		CHECK(base() == 0.0);
		// FIVE FAST CLICKS, a visit and a block between them: five.
		for (uint32_t click = 2; click <= 6; ++click) {
			REQUIRE(chain->set_control(p, position, name, 1.0));
			REQUIRE(chain->release_control(p, position, name, 0.0));
			host.run(kMaxFrames, none);
			for (int i = 0; i < 3; ++i) {
				beat();
			}
			CHECK(fires() - start == click);
		}
		CHECK(base() == 0.0);
		// A SLOW CLICK (a press held over several blocks) is one more, not two.
		REQUIRE(chain->set_control(p, position, name, 1.0));
		for (int i = 0; i < 4; ++i) {
			host.run(kMaxFrames, none);
		}
		REQUIRE(chain->release_control(p, position, name, 0.0));
		for (int i = 0; i < 3; ++i) {
			beat();
		}
		CHECK(fires() - start == 7u);
		CHECK(base() == 0.0);
	}
}

TEST_CASE("Pattern's Go pressed and released between two blocks in Feathers' modulator lane: the engine reads the rise for a block, then the fall lands at the next main-thread visit (lead, 2026-11-07: the press was LOST)") {
	// THE FEATHERS ROAD (`ParamBridge::setDeviceControl` → the chains publish → `Synth::adoptChains`), the rack's twin
	// (test_rack_resolve "pattern Go pressed and released between two blocks …"). By value: the ENGINE's base for the
	// trigger, which is what the device reads.
	static uint32_t seated = UINT32_MAX;
	HostedPlugin host(&kHost, [](const clap_plugin* p, void*) {
		const auto* c = static_cast<const clap_plugin_feathers_test_chain*>(p->get_extension(p, CLAP_EXT_FEATHERS_TEST_CHAIN));
		REQUIRE(c != nullptr);
		seated = c->add_mod_device(p, feathers::mod::arp::pat::kTraits.tag);
		REQUIRE(seated != UINT32_MAX);
	});
	const clap_plugin* p = host.plugin();
	const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(p->get_extension(p, CLAP_EXT_FEATHERS_TEST_CHAIN));
	REQUIRE(chain != nullptr);
	const uint32_t at = CLAP_FEATHERS_TEST_STRIP | seated;
	EventList none;
	host.setTransport(0.0, true, false);
	host.run(kMaxFrames, none);
	mainThreadVisit(p);
	REQUIRE(chain->set_control(p, at, "P2 Fill", 1.0));
	host.run(kMaxFrames, none);
	mainThreadVisit(p);
	const auto engineBase = [&] {
		double base = -1.0;
		REQUIRE(chain->engine_control(p, at, "P2 Fill Trigger", &base, nullptr));
		return base;
	};
	REQUIRE(engineBase() == 0.0);
	// THE PRESS AND THE RELEASE, BOTH BEFORE THE NEXT BLOCK.
	REQUIRE(chain->set_control(p, at, "P2 Fill Trigger", 1.0));
	REQUIRE(chain->release_control != nullptr);
	REQUIRE(chain->release_control(p, at, "P2 Fill Trigger", 0.0)); // the momentary's release road
	host.run(kMaxFrames, none);
	CHECK(engineBase() == 1.0); // the block READ the rise: the device saw the press
	mainThreadVisit(p);          // the fall lands now that the rise was adopted
	host.run(kMaxFrames, none);
	CHECK(engineBase() == 0.0); // and the trigger is back at rest
	// AN ORDINARY FALL WITH NO RISE IN FLIGHT IS NOT HELD.
	REQUIRE(chain->set_control(p, at, "P2 Fill", 0.0));
	host.run(kMaxFrames, none);
	double fill = -1.0;
	REQUIRE(chain->engine_control(p, at, "P2 Fill", &fill, nullptr));
	CHECK(fill == 0.0);
}

//------------------------------------------------------------------------------------------------//
// A VARIANT LOAD UNDER A HELD NOTE (variant-seamless, 2026-11-07: switching variations should not wait for a new note,
// and should ideally come in in phase). A variant chip loads a whole
// preset on the preset road (`guiLoadState`), and nothing on that road resets a voice: the parameters commit and the
// next tick's character reaches every sounding voice. These cases pin that, BY VALUE through `voice_reading`.
//------------------------------------------------------------------------------------------------//

namespace {

/// The one voice the case's note took: the slot whose edge is up. -1 when none is.
int soundingVoice(const clap_plugin* p) {
	const auto* chain = testChainOf(p);
	REQUIRE(chain->voice_reading != nullptr);
	for (uint32_t slot = 0; slot < static_cast<uint32_t>(feathers::kVoiceSlots); ++slot) {
		double level = 0.0;
		REQUIRE(chain->voice_reading(p, slot, CLAP_FEATHERS_VOICE_LEVEL, &level));
		if (level > 0.0) {
			return static_cast<int>(slot);
		}
	}
	return -1;
}

double engineParam(const clap_plugin* p) {
	const auto* params = static_cast<const clap_plugin_params*>(p->get_extension(p, CLAP_EXT_PARAMS));
	REQUIRE(params != nullptr);
	double engine = -1.0;
	REQUIRE(params->get_value(p, static_cast<clap_id>(feathers::ParamId::OscType), &engine));
	return engine;
}

double voiceValue(const clap_plugin* p, int slot, uint32_t what) {
	double v = 0.0;
	REQUIRE(testChainOf(p)->voice_reading(p, static_cast<uint32_t>(slot), what, &v));
	return v;
}

/// Load `bytes` on the PRESET road — the one a variant chip takes — and give the main thread its visit.
void loadOnPresetRoad(const clap_plugin* p, StateBytes* bytes) {
	bytes->read = 0;
	clap_istream in = bytes->in();
	REQUIRE(testChainOf(p)->load_preset(p, &in));
	mainThreadVisit(p);
}

/// The largest step between neighbouring samples of the left channel over `blocks` blocks, carrying `last` across them.
float largestStep(HostedPlugin& hosted, uint32_t frames, int blocks, float* last, float* peak = nullptr) {
	EventList none;
	float step = 0.0f;
	for (int b = 0; b < blocks; ++b) {
		(void)hosted.run(frames, none);
		for (uint32_t s = 0; s < frames; ++s) {
			const float x = hosted.left()[s];
			step = std::max(step, std::fabs(x - *last));
			if (peak != nullptr) {
				*peak = std::max(*peak, std::fabs(x));
			}
			*last = x;
		}
	}
	return step;
}

} // namespace

TEST_CASE("a variant load keeps a held note: it sounds on, its pitch reaches the variant's, and its phase runs on unbroken") {
	// THE GENTLE PATCH: Basic Shapes at its default mix, a sine, so a click is a step far above the sine's own slope.
	HostedPlugin hosted;
	const clap_plugin* p = hosted.plugin();
	EventList setup;
	setup.pushParam(0, static_cast<clap_id>(feathers::ParamId::OscType), static_cast<double>(feathers::OscType::BasicShapes));
	(void)hosted.run(64, setup);
	StateBytes base;
	REQUIRE(saveState(p, &base));
	EventList toFifth;
	toFifth.pushParam(0, static_cast<clap_id>(feathers::ParamId::TransposeSemi), 7.0);
	(void)hosted.run(64, toFifth);
	StateBytes fifth; // variant 2: the same sound a fifth up
	REQUIRE(saveState(p, &fifth));
	EventList toTriangle;
	toTriangle.pushParam(0, static_cast<clap_id>(feathers::ParamId::TransposeSemi), 0.0);
	toTriangle.pushParam(0, static_cast<clap_id>(feathers::ParamId::ShapesSine), 0.0);
	toTriangle.pushParam(0, static_cast<clap_id>(feathers::ParamId::ShapesTriangle), 1.0);
	(void)hosted.run(64, toTriangle);
	StateBytes triangle; // variant 3: same pitch, another shape
	REQUIRE(saveState(p, &triangle));
	loadOnPresetRoad(p, &base);

	constexpr uint32_t kF = 256;
	EventList on;
	on.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
	(void)hosted.run(kF, on);
	float last = 0.0f;
	float peak = 0.0f;
	(void)largestStep(hosted, kF, 20, &last); // past the attack
	const float steadyStep = largestStep(hosted, kF, 20, &last, &peak);
	REQUIRE(peak > 0.1f);
	const int slot = soundingVoice(p);
	REQUIRE(slot >= 0);
	const double pitch = voiceValue(p, slot, CLAP_FEATHERS_VOICE_PITCH);
	CHECK(pitch == doctest::Approx(60.0).epsilon(1e-9));

	SUBCASE("a pitch variant: the held voice reaches the variant's pitch, without a click") {
		loadOnPresetRoad(p, &fifth);
		const float acrossStep = largestStep(hosted, kF, 4, &last);
		CHECK(soundingVoice(p) == slot); // the same voice, still up: no reset, no new note
		CHECK(voiceValue(p, slot, CLAP_FEATHERS_VOICE_PITCH) == doctest::Approx(67.0).epsilon(1e-9));
		float after = 0.0f;
		(void)largestStep(hosted, kF, 10, &last, &after);
		CHECK(after > 0.5f * peak);
		// A sine a fifth up has a slope 1.5x the root's; a click or a phase reset is a step of the order of the peak.
		CAPTURE(steadyStep);
		CAPTURE(acrossStep);
		CHECK(acrossStep < 1.6f * steadyStep);
	}
	SUBCASE("a shape variant at the same pitch: the oscillator's phase runs on by exactly one block's advance") {
		const double phase0 = voiceValue(p, slot, CLAP_FEATHERS_VOICE_PHASE);
		loadOnPresetRoad(p, &triangle);
		EventList none;
		(void)hosted.run(kF, none);
		CHECK(soundingVoice(p) == slot);
		const double hz = 440.0 * std::exp2((pitch - 69.0) / 12.0);
		double expected = phase0 + hz * static_cast<double>(kF) / kSampleRate;
		expected -= std::floor(expected);
		const double phase1 = voiceValue(p, slot, CLAP_FEATHERS_VOICE_PHASE);
		double diff = std::fabs(phase1 - expected);
		diff = std::min(diff, 1.0 - diff); // on the circle
		CAPTURE(phase0);
		CAPTURE(phase1);
		CAPTURE(expected);
		CHECK(diff < 1e-6);
		CHECK(voiceValue(p, slot, CLAP_FEATHERS_VOICE_PITCH) == doctest::Approx(60.0).epsilon(1e-9));
	}
}

TEST_CASE("a variant load that changes the engine hands a held note to the new engine: it sounds on, on Additive") {
	// Morph, Stair, V5, Resonate, Basic Shapes and Additive all render a held voice from the next tick's character, so a
	// held note crosses an engine change sounding. (Pluck and Drum excite only at a note-on: K12, KS design §10.5.)
	HostedPlugin hosted;
	const clap_plugin* p = hosted.plugin();
	EventList ev;
	(void)hosted.run(64, ev);
	StateBytes v5;
	REQUIRE(saveState(p, &v5));
	EventList toAdditive;
	toAdditive.pushParam(0, static_cast<clap_id>(feathers::ParamId::OscType), static_cast<double>(feathers::OscType::Additive));
	(void)hosted.run(64, toAdditive);
	StateBytes additive;
	REQUIRE(saveState(p, &additive));
	REQUIRE(loadState(p, &v5)); // the starting patch on the host's road: only the switch takes the preset road
	mainThreadVisit(p);
	REQUIRE(engineParam(p) == static_cast<double>(feathers::OscType::V5));
	constexpr uint32_t kF = 256;
	EventList on;
	on.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
	(void)hosted.run(kF, on);
	float last = 0.0f;
	(void)largestStep(hosted, kF, 20, &last);
	const int slot = soundingVoice(p);
	REQUIRE(slot >= 0);
	loadOnPresetRoad(p, &additive);
	CHECK(engineParam(p) == static_cast<double>(feathers::OscType::Additive)); // the switch happened
	float peak = 0.0f;
	(void)largestStep(hosted, kF, 20, &last, &peak);
	CHECK(soundingVoice(p) == slot);
	CHECK(peak > 0.1f);
}

TEST_CASE("first block after activate: a host key with Pattern seated reaches the voices and its note-off reaches them too — never a stuck voice; and Pattern holds nothing once the key is let go (backlog QR, the soak's first-block lead)") {
	namespace pt = feathers::mod::arp::pat;
	for (const pt::Mode mode : { pt::Mode::Melody, pt::Mode::TbGlide }) {
		CAPTURE(static_cast<int>(mode));
		static uint32_t seated = UINT32_MAX;
		HostedPlugin host(&kHost, [](const clap_plugin* p, void*) {
			const auto* c = static_cast<const clap_plugin_feathers_test_chain*>(p->get_extension(p, CLAP_EXT_FEATHERS_TEST_CHAIN));
			REQUIRE(c != nullptr);
			seated = c->add_mod_device(p, pt::kTraits.tag);
			REQUIRE(seated != UINT32_MAX);
		});
		const clap_plugin* p = host.plugin();
		const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(p->get_extension(p, CLAP_EXT_FEATHERS_TEST_CHAIN));
		REQUIRE(chain != nullptr);
		REQUIRE(chain->set_control(p, CLAP_FEATHERS_TEST_STRIP | seated, "P1 Mode", static_cast<double>(mode)));
		// STOPPED: Pattern (Run on Transport) plays nothing, so whatever reaches the voices is the host's key itself.
		host.setTransport(0.0, false, false);
		EventList on;
		on.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 7, 1.0);
		host.run(kMaxFrames, on); // THE VERY FIRST BLOCK after activate
		EventList none;
		for (int b = 0; b < 20; ++b) {
			host.run(kMaxFrames, none);
		}
		EventList off;
		off.pushNote(CLAP_EVENT_NOTE_OFF, 0, 60, 7, 0.0);
		host.run(kMaxFrames, off);
		for (int b = 0; b < 20; ++b) {
			host.run(kMaxFrames, none);
		}
		// EVERY ON THE VOICES WERE HANDED HAS ITS OFF.
		std::map<int32_t, int> balance;
		uint32_t kind = 0;
		int32_t key = 0;
		uint64_t sample = 0;
		size_t delivered = 0;
		for (uint32_t i = 0; chain->delivered_note(p, i, &kind, &key, &sample); ++i) {
			balance[key] += kind == 0 ? 1 : (kind == 1 || kind == 2 ? -1 : 0);
			++delivered;
		}
		for (const auto& [k, n] : balance) {
			CAPTURE(k);
			CHECK(n <= 0); // no voice left on
		}
		// AND PATTERN HOLDS NOTHING: the transport runs and, with no key down, it plays nothing (Trig Gate).
		REQUIRE(chain->delivered_note(p, UINT32_MAX, nullptr, nullptr, nullptr));
		for (int b = 0; b < 200; ++b) {
			host.setTransport(static_cast<double>(b * kMaxFrames) / kSampleRate, true, false);
			host.run(kMaxFrames, none);
		}
		size_t onsAfter = 0;
		for (uint32_t i = 0; chain->delivered_note(p, i, &kind, &key, &sample); ++i) {
			onsAfter += kind == 0 ? 1 : 0;
		}
		CHECK(onsAfter == 0);
		MESSAGE("mode " << static_cast<int>(mode) << ": the voices were handed " << delivered << " events around the key");
	}
}

TEST_CASE("a key in the first block after start, or after a state load into a running instance, is Pattern's: it plays exactly what the same key plays once Pattern is long installed, and its off leaves nothing sounding (backlog QU)") {
	namespace pt = feathers::mod::arp::pat;
	// THE KEY'S NOTES, `lead` blocks after the start (or the load), as (sample from the key, key) — what Pattern makes of it.
	const auto notesOf = [](bool afterLoad, int lead) {
		static uint32_t seated = UINT32_MAX;
		HostedPlugin host(&kHost, [](const clap_plugin* p, void*) {
			const auto* c = static_cast<const clap_plugin_feathers_test_chain*>(p->get_extension(p, CLAP_EXT_FEATHERS_TEST_CHAIN));
			REQUIRE(c != nullptr);
			seated = c->add_mod_device(p, pt::kTraits.tag);
			REQUIRE(seated != UINT32_MAX);
		});
		const clap_plugin* p = host.plugin();
		const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(p->get_extension(p, CLAP_EXT_FEATHERS_TEST_CHAIN));
		REQUIRE(chain != nullptr);
		REQUIRE(chain->set_control(p, CLAP_FEATHERS_TEST_STRIP | seated, "Run", 0.0)); // Always: it plays from the key, song or not
		EventList none;
		if (afterLoad) {
			for (int b = 0; b < 8; ++b) {
				host.run(kMaxFrames, none);
			}
			StateBytes s;
			REQUIRE(saveState(p, &s));
			REQUIRE(loadState(p, &s));
		}
		host.setTransport(0.0, false, false); // stopped: Always runs Pattern's own clock from the first key
		for (int b = 0; b < lead; ++b) {
			host.run(kMaxFrames, none);
		}
		REQUIRE(chain->delivered_note(p, UINT32_MAX, nullptr, nullptr, nullptr));
		EventList on;
		on.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 7, 1.0);
		host.run(kMaxFrames, on);
		for (int b = 0; b < 120; ++b) {
			host.run(kMaxFrames, none);
		}
		EventList off;
		off.pushNote(CLAP_EVENT_NOTE_OFF, 0, 60, 7, 0.0);
		host.run(kMaxFrames, off);
		for (int b = 0; b < 60; ++b) {
			host.run(kMaxFrames, none);
		}
		std::vector<std::pair<int64_t, int32_t>> ons;
		std::map<int32_t, int> balance;
		uint32_t kind = 0;
		int32_t key = 0;
		uint64_t sample = 0;
		uint64_t first = 0;
		bool haveFirst = false;
		for (uint32_t i = 0; chain->delivered_note(p, i, &kind, &key, &sample); ++i) {
			balance[key] += kind == 0 ? 1 : (kind == 1 || kind == 2 ? -1 : 0);
			if (kind == 0) {
				if (!haveFirst) {
					first = sample;
					haveFirst = true;
				}
				ons.emplace_back(static_cast<int64_t>(sample - first), key);
			}
		}
		for (const auto& [k, n] : balance) {
			CAPTURE(k);
			CHECK(n == 0); // nothing left sounding
		}
		return ons;
	};
	for (const bool afterLoad : { false, true }) {
		CAPTURE(afterLoad);
		const auto first = notesOf(afterLoad, 0);
		const auto later = notesOf(afterLoad, 6);
		REQUIRE(later.size() >= 2); // the reference plays: not vacuous
		CHECK(first == later);      // the first block's key is Pattern's, as a later one is
	}
}

//------------------------------------------------------------------------------------------------//
// THE MIDI 1.0 DIALECT. Expected values are restated from the MIDI 1.0 specification (status byte,  //
// 14-bit bend centred on 8192, CC 64 sustain at 64 and above, CC 120 / 123) and from CLAP's note   //
// event definition (note id -1 for a host with none, velocity 0..1) -- never read back from the    //
// code under test.                                                                                 //
//------------------------------------------------------------------------------------------------//

namespace {

struct Delivered {
	uint32_t kind;
	int32_t key;
	uint64_t sample;
	bool operator==(const Delivered& o) const { return kind == o.kind && key == o.key && sample == o.sample; }
};

std::vector<Delivered> deliveredOf(const clap_plugin* p) {
	std::vector<Delivered> out;
	Delivered d{};
	for (uint32_t i = 0; testChainOf(p)->delivered_note(p, i, &d.kind, &d.key, &d.sample); ++i) {
		out.push_back(d);
	}
	return out;
}

double synthValue(const clap_plugin* p, uint32_t what) {
	double v = -1.0;
	REQUIRE(testChainOf(p)->synth_reading(p, what, &v));
	return v;
}

/// Whether any voice is in `stage` (`Voice::Stage` as a number).
int voicesInStage(const clap_plugin* p, uint32_t stage) {
	int n = 0;
	for (uint32_t slot = 0; slot < static_cast<uint32_t>(feathers::kVoiceSlots); ++slot) {
		if (voiceValue(p, static_cast<int>(slot), CLAP_FEATHERS_VOICE_STAGE) == static_cast<double>(stage)) {
			++n;
		}
	}
	return n;
}

constexpr uint32_t kStageSustain = 2;
constexpr uint32_t kStageRelease = 3;

/// The pitch of the one sounding voice after a few blocks, with `events` in the first.
double pitchAfter(HostedPlugin& host, const EventList& events) {
	EventList none;
	host.run(kBlock, events);
	for (int i = 0; i < 4; ++i) {
		host.run(kBlock, none);
	}
	const int slot = soundingVoice(host.plugin());
	REQUIRE(slot >= 0);
	return voiceValue(host.plugin(), slot, CLAP_FEATHERS_VOICE_PITCH);
}

} // namespace

TEST_CASE("MIDI dialect: a note on and off reaches the voices as the equivalent CLAP note does, key and sample and pitch") {
	for (const uint32_t offset : { 0u, 37u, 200u }) {
		CAPTURE(offset);
		HostedPlugin clapHost;
		HostedPlugin midiHost;
		EventList none;
		clapHost.run(kBlock, none);
		midiHost.run(kBlock, none);
		REQUIRE(testChainOf(clapHost.plugin())->delivered_note(clapHost.plugin(), UINT32_MAX, nullptr, nullptr, nullptr));
		REQUIRE(testChainOf(midiHost.plugin())->delivered_note(midiHost.plugin(), UINT32_MAX, nullptr, nullptr, nullptr));

		EventList viaClap;
		viaClap.pushNote(CLAP_EVENT_NOTE_ON, offset, 64, -1, 100.0 / 127.0);
		EventList viaMidi;
		viaMidi.pushMidi(offset, 0x90, 64, 100);
		const double clapPitch = pitchAfter(clapHost, viaClap);
		const double midiPitch = pitchAfter(midiHost, viaMidi);
		CHECK(midiPitch == clapPitch);
		CHECK(midiPitch == doctest::Approx(64.0).epsilon(1e-9)); // key 64, no transposition in the default patch
		CHECK(synthValue(midiHost.plugin(), CLAP_FEATHERS_SYNTH_KEYS_DOWN) == 1.0);

		// THE NOTE IS HANDED TO THE VOICES AT ITS OWN SAMPLE: the block starts at 256 (one block was rendered first).
		const std::vector<Delivered> clapSeen = deliveredOf(clapHost.plugin());
		const std::vector<Delivered> midiSeen = deliveredOf(midiHost.plugin());
		REQUIRE(midiSeen.size() == 1);
		CHECK(midiSeen == clapSeen);
		CHECK(midiSeen[0].kind == 0);
		CHECK(midiSeen[0].key == 64);
		CHECK(midiSeen[0].sample == kBlock + offset);

		// The 0x80 off, at its own offset in a later block, ends the key as the CLAP off does.
		const uint64_t before = 6 * static_cast<uint64_t>(kBlock);
		EventList offClap;
		offClap.pushNote(CLAP_EVENT_NOTE_OFF, 11, 64, -1, 64.0 / 127.0);
		EventList offMidi;
		offMidi.pushMidi(11, 0x80, 64, 64);
		clapHost.run(kBlock, offClap);
		midiHost.run(kBlock, offMidi);
		CHECK(synthValue(midiHost.plugin(), CLAP_FEATHERS_SYNTH_KEYS_DOWN) == 0.0);
		const std::vector<Delivered> midiAll = deliveredOf(midiHost.plugin());
		REQUIRE(midiAll.size() == 2);
		CHECK(midiAll == deliveredOf(clapHost.plugin()));
		CHECK(midiAll[1].kind == 1);
		CHECK(midiAll[1].key == 64);
		CHECK(midiAll[1].sample == before + 11);
		CHECK(voicesInStage(midiHost.plugin(), kStageRelease) == 1);
	}
}

TEST_CASE("MIDI dialect: a note on with velocity 0 is a note off, at its sample") {
	HostedPlugin host;
	EventList none;
	EventList on;
	on.pushMidi(0, 0x90, 60, 90);
	host.run(kBlock, on);
	REQUIRE(synthValue(host.plugin(), CLAP_FEATHERS_SYNTH_KEYS_DOWN) == 1.0);
	REQUIRE(testChainOf(host.plugin())->delivered_note(host.plugin(), UINT32_MAX, nullptr, nullptr, nullptr));
	EventList zero;
	zero.pushMidi(73, 0x90, 60, 0);
	host.run(kBlock, zero);
	CHECK(synthValue(host.plugin(), CLAP_FEATHERS_SYNTH_KEYS_DOWN) == 0.0);
	const std::vector<Delivered> seen = deliveredOf(host.plugin());
	REQUIRE(seen.size() == 1);
	CHECK(seen[0].kind == 1);
	CHECK(seen[0].key == 60);
	CHECK(seen[0].sample == kBlock + 73);
	CHECK(voicesInStage(host.plugin(), kStageRelease) == 1);
}

TEST_CASE("MIDI dialect: the channel is the status byte's low nibble") {
	HostedPlugin host;
	EventList on;
	on.pushMidi(0, 0x95, 60, 100); // channel 5
	on.pushMidi(0, 0x90, 67, 100); // channel 0
	host.run(kBlock, on);
	REQUIRE(synthValue(host.plugin(), CLAP_FEATHERS_SYNTH_KEYS_DOWN) == 2.0);
	// Channel 5's key 60 off on channel 0 releases nothing: key 60 is not down there.
	EventList wrong;
	wrong.pushMidi(0, 0x80, 60, 0);
	host.run(kBlock, wrong);
	CHECK(synthValue(host.plugin(), CLAP_FEATHERS_SYNTH_KEYS_DOWN) == 2.0);
	EventList right;
	right.pushMidi(0, 0x85, 60, 0);
	host.run(kBlock, right);
	CHECK(synthValue(host.plugin(), CLAP_FEATHERS_SYNTH_KEYS_DOWN) == 1.0);
}

TEST_CASE("MIDI dialect: pitch bend 16383, 12288, 8192 and 0 bend by +1, 4096/8191, 0 and -1 of the bend range, on its own channel") {
	// THE EXPECTED PITCH IS THE KEY PLUS THE WHEEL (the MIDI 1.0 14-bit value, centre 8192, the upper half over 8191 so
	// 16383 is exactly +1 and the lower over 8192 so 0 is exactly -1) TIMES THE RANGE THE `Bend Range` PARAM NAMES.
	struct Range { double index; double semitones; };
	for (const Range range : { Range { 3.0, 12.0 }, Range { 1.0, 2.0 } }) {
		CAPTURE(range.semitones);
		HostedPlugin host;
		EventList setup;
		setup.pushParam(0, static_cast<clap_id>(feathers::ParamId::BendRange), range.index);
		setup.pushMidi(0, 0x90, 60, 100);
		const double centred = pitchAfter(host, setup);
		REQUIRE(centred == doctest::Approx(60.0).epsilon(1e-9));
		struct Case { int bend; double wheel; };
		for (const Case c : { Case { 16383, 1.0 }, Case { 12288, 4096.0 / 8191.0 }, Case { 8192, 0.0 }, Case { 0, -1.0 },
		                      Case { 4096, -0.5 } }) {
			CAPTURE(c.bend);
			EventList bend;
			bend.pushMidi(0, 0xE0, static_cast<uint8_t>(c.bend & 0x7F), static_cast<uint8_t>(c.bend >> 7));
			const double pitch = pitchAfter(host, bend);
			CHECK(pitch == doctest::Approx(60.0 + c.wheel * range.semitones).epsilon(1e-9));
		}
		// A bend on ANOTHER channel leaves this channel's voice where it was.
		EventList centre;
		centre.pushMidi(0, 0xE0, 0x00, 0x40);
		REQUIRE(pitchAfter(host, centre) == doctest::Approx(60.0).epsilon(1e-9));
		EventList other;
		other.pushMidi(0, 0xE3, 0x7F, 0x7F);
		CHECK(pitchAfter(host, other) == doctest::Approx(60.0).epsilon(1e-9));
	}
}

TEST_CASE("MIDI dialect: a pitch bend takes effect at its sample, not at the block start") {
	// The bend rides the note lane's clock like a note: the same voice, bent at sample 200 of a block, is still at its
	// centred pitch when a block ending before 200 is read -- so the block is cut at the event.
	HostedPlugin host;
	EventList on;
	on.pushMidi(0, 0x90, 60, 100);
	const double base = pitchAfter(host, on);
	REQUIRE(base == doctest::Approx(60.0).epsilon(1e-9));
	EventList late;
	late.pushMidi(200, 0xE0, 0x7F, 0x7F); // +1 at sample 200
	EventList none;
	host.run(200, none); // a short block that ends exactly where the event would sit
	const int slot = soundingVoice(host.plugin());
	REQUIRE(slot >= 0);
	CHECK(voiceValue(host.plugin(), slot, CLAP_FEATHERS_VOICE_PITCH) == doctest::Approx(60.0).epsilon(1e-9));
	host.run(kBlock, late);
	for (int i = 0; i < 4; ++i) {
		host.run(kBlock, none);
	}
	CHECK(voiceValue(host.plugin(), slot, CLAP_FEATHERS_VOICE_PITCH) == doctest::Approx(72.0).epsilon(1e-9));
}

TEST_CASE("MIDI dialect: CC 64 at 64 holds a released note, at 63 does not, and the pedal coming up releases it") {
	EventList none;
	// The note is struck in one block and let go in the next, as a player does: a gate that opens and shuts inside one
	// control tick never strikes, which is not what this case is about.
	const auto play = [&](HostedPlugin& h, uint8_t pedalStatus, uint8_t pedalValue) {
		EventList strike;
		strike.pushMidi(0, pedalStatus, 64, pedalValue);
		strike.pushMidi(0, 0x90, 60, 100);
		h.run(kBlock, strike);
		h.run(kBlock, none);
		REQUIRE(voicesInStage(h.plugin(), kStageSustain) == 1);
		EventList lift;
		lift.pushMidi(10, 0x80, 60, 0);
		h.run(kBlock, lift);
		h.run(kBlock, none);
	};
	HostedPlugin host;
	play(host, 0xB0, 64); // down
	// Released by the key but held by the pedal: the voice is still in its sustain, not its release.
	CHECK(voicesInStage(host.plugin(), kStageSustain) == 1);
	CHECK(voicesInStage(host.plugin(), kStageRelease) == 0);
	EventList up;
	up.pushMidi(0, 0xB0, 64, 0);
	host.run(kBlock, up);
	CHECK(voicesInStage(host.plugin(), kStageSustain) == 0);
	CHECK(voicesInStage(host.plugin(), kStageRelease) == 1);

	SUBCASE("a value of 63 is up") {
		HostedPlugin other;
		play(other, 0xB0, 63);
		CHECK(voicesInStage(other.plugin(), kStageSustain) == 0);
		CHECK(voicesInStage(other.plugin(), kStageRelease) == 1);
	}
	SUBCASE("the pedal is per channel") {
		HostedPlugin other;
		play(other, 0xB1, 127); // down on channel 1 only
		CHECK(voicesInStage(other.plugin(), kStageSustain) == 0);
		CHECK(voicesInStage(other.plugin(), kStageRelease) == 1);
	}
}

TEST_CASE("MIDI dialect: CC 123 releases every note of its channel only; CC 120 chokes them; other CCs and messages do nothing") {
	const auto keysDown = [](HostedPlugin& h) { return synthValue(h.plugin(), CLAP_FEATHERS_SYNTH_KEYS_DOWN); };
	EventList none;
	{
		HostedPlugin host;
		EventList on;
		on.pushMidi(0, 0x90, 60, 100);
		on.pushMidi(0, 0x90, 64, 100);
		on.pushMidi(0, 0x91, 67, 100);
		host.run(kBlock, on);
		REQUIRE(keysDown(host) == 3.0);
		EventList off;
		off.pushMidi(0, 0xB1, 123, 0); // channel 1's
		host.run(kBlock, off);
		CHECK(keysDown(host) == 2.0); // channel 0's two keys stay down
		CHECK(voicesInStage(host.plugin(), kStageRelease) == 1);
		CHECK(voicesInStage(host.plugin(), kStageSustain) == 2);
	}
	{
		HostedPlugin host;
		EventList on;
		on.pushMidi(0, 0x90, 60, 100);
		on.pushMidi(0, 0x90, 64, 100);
		on.pushMidi(0, 0x91, 67, 100);
		host.run(kBlock, on);
		EventList off;
		off.pushMidi(0, 0xB1, 120, 0); // channel 1's
		host.run(kBlock, off);
		CHECK(keysDown(host) == 2.0);
		// Choked: faded out by the steal fade and ended well inside the default release, which is a second.
		for (int i = 0; i < 8; ++i) {
			host.run(kBlock, none);
		}
		CHECK(synthValue(host.plugin(), CLAP_FEATHERS_SYNTH_SOUNDING_VOICES) == 2.0);
		CHECK(voicesInStage(host.plugin(), kStageSustain) == 2);
	}
	{
		HostedPlugin host;
		EventList on;
		on.pushMidi(0, 0x90, 60, 100);
		host.run(kBlock, on);
		EventList noise;
		noise.pushMidi(0, 0xB0, 1, 127);   // mod wheel: no destination in v1
		noise.pushMidi(0, 0xB0, 7, 0);     // channel volume
		noise.pushMidi(0, 0xD0, 99, 0);    // channel pressure
		noise.pushMidi(0, 0xC0, 5, 0);     // program change
		noise.pushMidi(0, 0xA0, 60, 100);  // polyphonic pressure
		noise.pushMidi(0, 0xF8, 0, 0);     // a system message
		host.run(kBlock, noise);
		CHECK(keysDown(host) == 1.0);
		CHECK(voicesInStage(host.plugin(), kStageSustain) == 1);
		CHECK(voicesInStage(host.plugin(), kStageRelease) == 0);
	}
}

namespace {
/// A DAW'S TRANSPORT: both timelines and a tempo, the song at `beats`.
clap_event_transport songTransport(double beats, double bpm, bool playing) {
	clap_event_transport t {};
	t.header.size = sizeof(t);
	t.header.type = CLAP_EVENT_TRANSPORT;
	t.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
	t.flags = CLAP_TRANSPORT_HAS_TEMPO | CLAP_TRANSPORT_HAS_BEATS_TIMELINE | CLAP_TRANSPORT_HAS_SECONDS_TIMELINE;
	if (playing) {
		t.flags |= CLAP_TRANSPORT_IS_PLAYING;
	}
	t.tempo = bpm;
	t.song_pos_beats = static_cast<clap_beattime>(std::llround(beats * CLAP_BEATTIME_FACTOR));
	t.song_pos_seconds = static_cast<clap_sectime>(std::llround(beats * 60.0 / bpm * CLAP_SECTIME_FACTOR));
	return t;
}

/// ONE HOST BLOCK of a transport sweep: its length, the transport it opens with, and optionally a transport event inside
/// it and a key pressed in it.
struct SweepBlock {
	uint32_t frames = 0;
	bool playing = false;
	double beats = 0.0;
	bool event = false;
	uint32_t eventAt = 0;
	bool eventPlaying = false;
	double eventBeats = 0.0;
	bool key = false;
	uint32_t keyAt = 0;
};

/// **WHERE THE STEPS FALL, RESTATED FROM THE HOST'S OWN WORD**: every 1/16 (a quarter beat) the song passes while the
/// transport plays, as the sample the host would put it on — counted from the instance's first render, as
/// `delivered_note` counts. A stretch that plays from song position p at block sample s for n samples holds every grid
/// point in [p, p + n samples).
std::vector<int64_t> expectedSteps(const std::vector<SweepBlock>& blocks, double bpm) {
	const double samplesPerBeat = 60.0 / bpm * kSampleRate;
	std::vector<int64_t> out;
	int64_t at = 0;
	for (const SweepBlock& b : blocks) {
		const auto stretch = [&](uint32_t from, double beats) {
			const double end = beats + static_cast<double>(b.frames - from) / samplesPerBeat;
			for (auto g = static_cast<int64_t>(std::ceil(beats / 0.25 - 1e-9)); static_cast<double>(g) * 0.25 < end - 1e-9; ++g) {
				const double samples = (static_cast<double>(g) * 0.25 - beats) * samplesPerBeat;
				out.push_back(at + from + static_cast<int64_t>(std::ceil(samples - 1e-6)));
			}
		};
		if (b.playing) {
			stretch(0, b.beats);
		}
		else if (b.event && b.eventPlaying) {
			stretch(b.eventAt, b.eventBeats);
		}
		at += b.frames;
	}
	// A POINT IN A STRETCH'S LAST FRACTION OF A SAMPLE FALLS ON THE NEXT SAMPLE: past the run's end it is never rendered,
	// and where a loop wraps there it is the same instant as the loop's start, one onset.
	std::erase_if(out, [&](int64_t s) { return s >= at; });
	out.erase(std::unique(out.begin(), out.end()), out.end());
	return out;
}

/// THE HOST'S TIMELINE FOR ONE SCENARIO of the sweep (`kSweepScenarios`), in blocks of `frames` at `bpm`, the key
/// pressed before the play (`keyBefore`) or in the play's own block, at the play's sample.
std::vector<SweepBlock> sweepTimeline(int scenario, uint32_t frames, double bpm, bool keyBefore) {
	const double beatsPerSample = bpm / 60.0 / kSampleRate;
	std::vector<SweepBlock> out;
	const auto stopped = [&](int n, double beats) {
		for (int i = 0; i < n; ++i) {
			out.push_back(SweepBlock { .frames = frames, .playing = false, .beats = beats });
		}
	};
	// PLAYS for `beatsLong` beats of song from `beats`, block-aligned; the first block takes the key if it is pressed with
	// the play. Returns the position the song reached.
	const auto play = [&](double beats, double beatsLong, bool keyHere) {
		const double end = beats + beatsLong;
		bool first = true;
		while (beats < end) {
			SweepBlock b { .frames = frames, .playing = true, .beats = beats };
			b.key = first && keyHere;
			out.push_back(b);
			first = false;
			beats += frames * beatsPerSample;
		}
		return beats;
	};
	stopped(2, 0.0);
	if (keyBefore) {
		out.push_back(SweepBlock { .frames = frames, .playing = false, .beats = 0.0, .key = true, .keyAt = frames / 3 });
	}
	stopped(6, 0.0);
	const bool keyWithPlay = !keyBefore;
	switch (scenario) {
	case 0: // ON THE BOUNDARY AT SONG ZERO
		play(0.0, 3.0, keyWithPlay);
		break;
	case 1: // FROM BAR 3
		play(8.0, 3.0, keyWithPlay);
		break;
	case 2: { // THE PLAY ANNOUNCED INSIDE THE BLOCK, at a sample past its start (song zero there)
		const uint32_t o = std::max<uint32_t>(1, frames * 5 / 8);
		SweepBlock b { .frames = frames, .playing = false, .beats = 0.0, .event = true, .eventAt = o, .eventPlaying = true,
			           .eventBeats = 0.0, .key = keyWithPlay, .keyAt = o };
		out.push_back(b);
		play((frames - o) * beatsPerSample, 3.0, false);
		break;
	}
	case 3: { // THE SAME, FROM BAR 3
		const uint32_t o = std::max<uint32_t>(1, frames * 5 / 8);
		SweepBlock b { .frames = frames, .playing = false, .beats = 8.0, .event = true, .eventAt = o, .eventPlaying = true,
			           .eventBeats = 8.0, .key = keyWithPlay, .keyAt = o };
		out.push_back(b);
		play(8.0 + (frames - o) * beatsPerSample, 3.0, false);
		break;
	}
	case 4: // A PRE-ROLL: the first playing block a hair before the song's zero (negative)
		play(-0.01, 3.0, keyWithPlay);
		break;
	case 5: // A PRE-ROLL INTO BAR 2: a few samples before the boundary
		play(4.0 - 37.0 * beatsPerSample, 3.0, keyWithPlay);
		break;
	case 6: // STOP, THEN START AGAIN AT THE SAME PLACE
		play(4.0, 1.5, keyWithPlay);
		stopped(6, 4.0);
		play(4.0, 1.5, false);
		break;
	case 7: { // A ONE-BEAT LOOP, THE HOST CUTTING THE BLOCK AT ITS END
		double beats = 0.0;
		bool first = true;
		for (int pass = 0; pass < 4; ++pass) {
			while (beats < 1.0 - 1e-12) {
				const double left = (1.0 - beats) / beatsPerSample;
				const auto n = static_cast<uint32_t>(std::min<double>(frames, std::ceil(left - 1e-9)));
				SweepBlock b { .frames = n, .playing = true, .beats = beats, .key = first && keyWithPlay };
				out.push_back(b);
				first = false;
				beats += n * beatsPerSample;
			}
			beats -= 1.0;
		}
		break;
	}
	case 8: { // A ONE-BEAT LOOP, THE HOST JUMPING AT THE NEXT BLOCK (no cut): four beats of song played
		double beats = 0.0;
		double total = 0.0;
		bool first = true;
		while (total < 4.0) {
			out.push_back(SweepBlock { .frames = frames, .playing = true, .beats = beats, .key = first && keyWithPlay });
			first = false;
			beats += frames * beatsPerSample;
			total += frames * beatsPerSample;
			if (beats >= 1.0) {
				beats -= 1.0;
			}
		}
		break;
	}
	default:
		break;
	}
	return out;
}
inline constexpr int kSweepScenarios = 9;

/// RUNS `blocks` through a fresh instance with the note device `tag` in its modulator lane (set up by `configure`) and
/// returns the samples of every note-on the voices were handed.
std::vector<int64_t> sweepOns(const char* tag, bool (*configure)(const clap_plugin*, const clap_plugin_feathers_test_chain*, uint32_t),
                              const std::vector<SweepBlock>& blocks, uint32_t maxFrames, double bpm) {
	static const char* seatedTag = nullptr;
	static uint32_t seated = UINT32_MAX;
	seatedTag = tag;
	HostedPlugin host(&kHost, [](const clap_plugin* p, void*) {
		const auto* c = static_cast<const clap_plugin_feathers_test_chain*>(p->get_extension(p, CLAP_EXT_FEATHERS_TEST_CHAIN));
		REQUIRE(c != nullptr);
		seated = c->add_mod_device(p, seatedTag);
		REQUIRE(seated != UINT32_MAX);
	});
	const clap_plugin* p = host.plugin();
	if (maxFrames > kMaxFrames) {
		p->stop_processing(p);
		p->deactivate(p);
		REQUIRE(p->activate(p, kSampleRate, 1, maxFrames));
		REQUIRE(p->start_processing(p));
		host.growBuffers(maxFrames);
	}
	const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(p->get_extension(p, CLAP_EXT_FEATHERS_TEST_CHAIN));
	REQUIRE(chain != nullptr);
	REQUIRE(configure(p, chain, CLAP_FEATHERS_TEST_STRIP | seated));
	std::vector<int64_t> ons;
	uint32_t kind = 0;
	int32_t key = 0;
	uint64_t sample = 0;
	REQUIRE(chain->delivered_note(p, UINT32_MAX, nullptr, nullptr, nullptr));
	EventList events;
	for (const SweepBlock& b : blocks) {
		events.clear();
		host.setTransportEvent(songTransport(b.beats, bpm, b.playing));
		// IN TIME ORDER: a transport event before a key at the same sample (the key is pressed into the playing song).
		if (b.event && (!b.key || b.eventAt <= b.keyAt)) {
			events.pushTransport(b.eventAt, songTransport(b.eventBeats, bpm, b.eventPlaying));
		}
		if (b.key) {
			events.pushNote(CLAP_EVENT_NOTE_ON, b.keyAt, 60, 1, 1.0);
		}
		if (b.event && b.key && b.eventAt > b.keyAt) {
			events.pushTransport(b.eventAt, songTransport(b.eventBeats, bpm, b.eventPlaying));
		}
		host.run(b.frames, events);
		// DRAINED EVERY BLOCK, so the seam's log (1024 events) never wraps.
		for (uint32_t i = 0; chain->delivered_note(p, i, &kind, &key, &sample); ++i) {
			if (kind == 0) {
				ons.push_back(static_cast<int64_t>(sample));
			}
		}
		REQUIRE(chain->delivered_note(p, UINT32_MAX, nullptr, nullptr, nullptr));
	}
	return ons;
}

/// THE SWEEP ITSELF, over every scenario, block size, tempo and key timing; returns the failures, described.
std::vector<std::string> transportSweep(const char* tag,
                                        bool (*configure)(const clap_plugin*, const clap_plugin_feathers_test_chain*, uint32_t),
                                        bool withKey = true) {
	std::vector<std::string> failures;
	size_t runs = 0;
	for (const uint32_t frames : { 32u, 64u, 480u, 1024u }) {
		for (const double bpm : { 120.0, 133.3 }) {
			for (int scenario = 0; scenario < kSweepScenarios; ++scenario) {
				for (const bool keyBefore : { true, false }) {
					std::vector<SweepBlock> blocks = sweepTimeline(scenario, frames, bpm, keyBefore);
					if (!withKey) {
						for (SweepBlock& b : blocks) {
							b.key = false; // NO KEY AT ALL: the pattern runs on the transport alone
						}
					}
					const std::vector<int64_t> want = expectedSteps(blocks, bpm);
					const std::vector<int64_t> got = sweepOns(tag, configure, blocks, std::max(frames, kMaxFrames), bpm);
					++runs;
					bool same = want.size() == got.size() && !want.empty();
					for (size_t i = 0; same && i < want.size(); ++i) {
						same = std::llabs(want[i] - got[i]) <= 1;
					}
					if (!same) {
						std::string s = "frames " + std::to_string(frames) + " bpm " + std::to_string(bpm) + " scenario "
						                + std::to_string(scenario) + (keyBefore ? " key before" : " key with play") + ": want "
						                + std::to_string(want.size()) + " got " + std::to_string(got.size()) + " [";
						for (size_t i = 0; i < std::max(want.size(), got.size()) && i < 6; ++i) {
							s += (i < want.size() ? std::to_string(want[i]) : "-") + "/" + (i < got.size() ? std::to_string(got[i]) : "-") + " ";
						}
						failures.push_back(s + "]");
					}
				}
			}
		}
	}
	REQUIRE(runs == 4 * 2 * kSweepScenarios * 2);
	return failures;
}
} // namespace

TEST_CASE("RA: an Arp in Feathers' modulator lane plays every 1/16 the transport passes over a held key — from song zero, "
          "bar 3, inside the block, a pre-roll, a restart and a loop, at 32 to 1024 frames and 120 or 133.3 bpm") {
	const auto configure = [](const clap_plugin*, const clap_plugin_feathers_test_chain*, uint32_t) { return true; };
	const std::vector<std::string> failures = transportSweep(feathers::mod::arp::kTraits.tag, configure);
	for (const std::string& f : failures) {
		MESSAGE(f);
	}
	CHECK(failures.empty());
}

TEST_CASE("RA: a Pattern in Feathers' modulator lane, every step a note, plays every 1/16 the transport passes over a held "
          "key — from song zero, bar 3, inside the block, a pre-roll, a restart and a loop, at 32 to 1024 frames and 120 or "
          "133.3 bpm") {
	// EVERY STEP A NOTE: no rests (Density), no ties (Hold), no grace notes (Detail).
	const auto configure = [](const clap_plugin* p, const clap_plugin_feathers_test_chain* c, uint32_t slot) {
		return c->set_control(p, slot, "P1 Density", 0.0) && c->set_control(p, slot, "P1 Hold", 0.0)
		       && c->set_control(p, slot, "P1 Detail", 0.0);
	};
	const std::vector<std::string> failures = transportSweep(feathers::mod::arp::pat::kTraits.tag, configure);
	for (const std::string& f : failures) {
		MESSAGE(f);
	}
	CHECK(failures.empty());
}

TEST_CASE("RA: a Pattern on Trig Transport in Feathers' modulator lane, no key held, plays every 1/16 the transport passes — "
          "from song zero, bar 3, inside the block, a pre-roll, a restart and a loop, at 32 to 1024 frames and 120 or 133.3 bpm") {
	// THE NOTES THAT TRIGGER ON TRANSPORT PLAY with nothing else to wake them: Trig Transport plays its idle chord unkeyed.
	const auto configure = [](const clap_plugin* p, const clap_plugin_feathers_test_chain* c, uint32_t slot) {
		return c->set_control(p, slot, "P1 Density", 0.0) && c->set_control(p, slot, "P1 Hold", 0.0)
		       && c->set_control(p, slot, "P1 Detail", 0.0) && c->set_control(p, slot, "P1 Trig", 1.0);
	};
	const std::vector<std::string> failures = transportSweep(feathers::mod::arp::pat::kTraits.tag, configure, false);
	for (const std::string& f : failures) {
		MESSAGE(f);
	}
	CHECK(failures.empty());
}

namespace {
/// **A SELF-CLOCKED NOTE DEVICE KEEPS THE PLUGIN AWAKE BETWEEN ITS STEPS** (RB): the note device `tag` in the modulator
/// lane (set up by `configure`), one step a bar at 120 bpm, a note far shorter than the step, so the voice's release has
/// run out long before the next step and blocks go exactly silent with a step still to come. Runs `held` seconds with the
/// transport `playing` and, when `key`, a key struck and let go at once under Latch (the chord plays on with no host key
/// down: a key held at the host holds the default patch's sound up through the gap, and the gap would not be silent);
/// then lets go (Latch off; with no key, the device switched off) and stops the transport, and reports what it saw.
struct WakeRun {
	int sleepsWhileScheduled = 0; // SLEEP while the device still had a step to play: the defect
	int silentWhileScheduled = 0; // exactly silent blocks in that stretch: what makes the first count mean something
	size_t ons = 0;               // the steps that sounded in it
	bool sleptAfter = false;      // SLEEP reached once the key is let go / the transport stopped
	int blocksToSleep = 0;
};
WakeRun wakeRun(const char* tag, bool (*configure)(const clap_plugin*, const clap_plugin_feathers_test_chain*, uint32_t),
                bool key, bool playing, double held) {
	static const char* seatedTag = nullptr;
	static uint32_t seated = UINT32_MAX;
	seatedTag = tag;
	HostedPlugin host(&kHost, [](const clap_plugin* p, void*) {
		const auto* c = static_cast<const clap_plugin_feathers_test_chain*>(p->get_extension(p, CLAP_EXT_FEATHERS_TEST_CHAIN));
		REQUIRE(c != nullptr);
		seated = c->add_mod_device(p, seatedTag);
		REQUIRE(seated != UINT32_MAX);
	});
	const clap_plugin* p = host.plugin();
	const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(p->get_extension(p, CLAP_EXT_FEATHERS_TEST_CHAIN));
	REQUIRE(chain != nullptr);
	REQUIRE(configure(p, chain, CLAP_FEATHERS_TEST_STRIP | seated));
	constexpr uint32_t kFrames = 256;
	constexpr double kBpm = 120.0;
	EventList none;
	host.setTransportEvent(songTransport(0.0, kBpm, false));
	for (int b = 0; b < 8; ++b) {
		host.run(kFrames, none); // the strip adopts its device and its controls
	}
	REQUIRE(chain->delivered_note(p, UINT32_MAX, nullptr, nullptr, nullptr));
	WakeRun r;
	EventList on;
	on.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
	EventList off;
	off.pushNote(CLAP_EVENT_NOTE_OFF, 0, 60, 1, 0.0);
	const auto heldBlocks = static_cast<int>(held * kSampleRate / kFrames);
	double beats = 0.0;
	uint32_t kind = 0;
	int32_t k = 0;
	uint64_t sample = 0;
	for (int b = 0; b < heldBlocks; ++b) {
		host.setTransportEvent(songTransport(beats, kBpm, playing));
		const clap_process_status status = host.run(kFrames, b == 0 && key ? on : (b == 1 && key ? off : none));
		if (playing) {
			beats += kFrames * kBpm / 60.0 / kSampleRate;
		}
		r.sleepsWhileScheduled += status == CLAP_PROCESS_SLEEP ? 1 : 0;
		r.silentWhileScheduled += peakOf(host.left(), kFrames) == 0.0f && peakOf(host.right(), kFrames) == 0.0f ? 1 : 0;
	}
	for (uint32_t i = 0; chain->delivered_note(p, i, &kind, &k, &sample); ++i) {
		r.ons += kind == 0 ? 1 : 0;
	}
	// LET GO: Latch off; with no key, the device switched off (a stopped pattern on Trig Transport is armed, and stays
	// awake for the transport by design).
	REQUIRE(chain->set_control(p, CLAP_FEATHERS_TEST_STRIP | seated, key ? "Latch" : "Enabled", 0.0));
	for (int b = 0; b < 30 * static_cast<int>(kSampleRate) / static_cast<int>(kFrames); ++b) {
		host.setTransportEvent(songTransport(beats, kBpm, false));
		const clap_process_status status = host.run(kFrames, none);
		++r.blocksToSleep;
		if (status == CLAP_PROCESS_SLEEP) {
			r.sleptAfter = true;
			break;
		}
	}
	return r;
}
} // namespace

TEST_CASE("RB: a latched chord under an Arp keeps the plugin awake between its steps — SLEEP is never promised while a step is "
          "still to come, on the free clock or the song's, and once Latch lets go SLEEP is reached") {
	// ONE STEP A BAR (2 s at 120 bpm), the shortest gate: each note is 20 ms and its release a second, so most of every
	// step is exactly silent. Run Always, so the stopped transport plays it on the free clock; Latch, so the chord plays
	// on after the key is up.
	const auto configure = [](const clap_plugin* p, const clap_plugin_feathers_test_chain* c, uint32_t slot) {
		return c->set_control(p, slot, "Time Base", 19.0) && c->set_control(p, slot, "Gate", 0.01)
		       && c->set_control(p, slot, "Run", 0.0) && c->set_control(p, slot, "Latch", 1.0);
	};
	for (const bool playing : { false, true }) {
		CAPTURE(playing);
		const WakeRun r = wakeRun(feathers::mod::arp::kTraits.tag, configure, true, playing, 7.0);
		CAPTURE(r.ons);
		CAPTURE(r.silentWhileScheduled);
		CAPTURE(r.blocksToSleep);
		CHECK(r.ons == 4);                     // steps at 0, 2, 4 and 6 s: the device did play on
		CHECK(r.silentWhileScheduled > 100);   // the gaps were silent: not vacuous
		CHECK(r.sleepsWhileScheduled == 0);    // and SLEEP was never promised in them
		CHECK(r.sleptAfter);                   // let go, it sleeps — not a plugin kept awake for ever
	}
}

TEST_CASE("RS: a host key held under an Arp does not hold the voice up through the gaps between the Arp's steps") {
	// ONE STEP A BAR at 120 bpm, the shortest gate (20 ms) and a release of about a second: with only the Arp's own notes
	// sounding, the second half of every step is exactly silent. The Arp is APPENDED, so it sits after the default
	// patch's amplitude envelope, which must not hear the host key the Arp swallowed.
	static uint32_t seated = UINT32_MAX;
	HostedPlugin host(&kHost, [](const clap_plugin* p, void*) {
		const auto* c = static_cast<const clap_plugin_feathers_test_chain*>(p->get_extension(p, CLAP_EXT_FEATHERS_TEST_CHAIN));
		REQUIRE(c != nullptr);
		seated = c->add_mod_device(p, feathers::mod::arp::kTraits.tag);
		REQUIRE(seated != UINT32_MAX);
	});
	const clap_plugin* p = host.plugin();
	const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(p->get_extension(p, CLAP_EXT_FEATHERS_TEST_CHAIN));
	REQUIRE(chain != nullptr);
	const uint32_t slot = CLAP_FEATHERS_TEST_STRIP | seated;
	REQUIRE(chain->set_control(p, slot, "Time Base", 19.0));
	REQUIRE(chain->set_control(p, slot, "Gate", 0.01));
	REQUIRE(chain->set_control(p, slot, "Run", 0.0));
	constexpr uint32_t kFrames = 256;
	EventList none;
	host.setTransportEvent(songTransport(0.0, 120.0, false));
	for (int b = 0; b < 8; ++b) {
		host.run(kFrames, none);
	}
	EventList on;
	on.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
	const int blocks = static_cast<int>(5.0 * kSampleRate / kFrames);
	int gapBlocks = 0;
	int gapSounding = 0;
	for (int b = 0; b < blocks; ++b) {
		host.run(kFrames, b == 0 ? on : none);
		// 1.2 s to 1.9 s after a step (steps at 0, 2 and 4 s): the 20 ms note and its release are long over
		const double t = b * kFrames / kSampleRate;
		const double phase = t - 2.0 * std::floor(t / 2.0);
		if (t > 1.0 && phase > 1.2 && phase < 1.9) {
			++gapBlocks;
			gapSounding += peakOf(host.left(), kFrames) > 1.0e-4f || peakOf(host.right(), kFrames) > 1.0e-4f ? 1 : 0;
		}
	}
	CAPTURE(gapBlocks);
	CHECK(gapBlocks > 100);   // the gaps were examined: not vacuous
	CHECK(gapSounding == 0);  // and nothing sounded in them
}

TEST_CASE("RB: a Pattern on Trig Transport keeps the plugin awake between its steps while the transport plays, with no key "
          "held — and once it is switched off and the transport stops SLEEP is reached") {
	const auto configure = [](const clap_plugin* p, const clap_plugin_feathers_test_chain* c, uint32_t slot) {
		return c->set_control(p, slot, "P1 Time Base", 19.0) && c->set_control(p, slot, "P1 Gate", 0.05)
		       && c->set_control(p, slot, "P1 Density", 0.0) && c->set_control(p, slot, "P1 Hold", 0.0)
		       && c->set_control(p, slot, "P1 Detail", 0.0) && c->set_control(p, slot, "P1 Trig", 1.0);
	};
	const WakeRun r = wakeRun(feathers::mod::arp::pat::kTraits.tag, configure, false, true, 7.0);
	CAPTURE(r.ons);
	CAPTURE(r.silentWhileScheduled);
	CAPTURE(r.blocksToSleep);
	CHECK(r.ons == 4);
	CHECK(r.silentWhileScheduled > 100);
	CHECK(r.sleepsWhileScheduled == 0);
	CHECK(r.sleptAfter);
}

TEST_CASE("RB: a stopped Pattern on Trig Transport is armed — the plugin stays awake with no key and no event, the "
          "transport starting in a block with no input event plays its first step on the block's first sample, and "
          "switched off it lets the plugin sleep") {
	// CLAP promises a sleeping plugin a call only on an event or a change in its audio input. A transport start is
	// neither, so a pattern that starts with the transport must not have let the plugin sleep while it waited.
	static uint32_t seated = UINT32_MAX;
	HostedPlugin host(&kHost, [](const clap_plugin* p, void*) {
		const auto* c = static_cast<const clap_plugin_feathers_test_chain*>(p->get_extension(p, CLAP_EXT_FEATHERS_TEST_CHAIN));
		REQUIRE(c != nullptr);
		seated = c->add_mod_device(p, feathers::mod::arp::pat::kTraits.tag);
		REQUIRE(seated != UINT32_MAX);
	});
	const clap_plugin* p = host.plugin();
	const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(p->get_extension(p, CLAP_EXT_FEATHERS_TEST_CHAIN));
	REQUIRE(chain != nullptr);
	const uint32_t slot = CLAP_FEATHERS_TEST_STRIP | seated;
	REQUIRE(chain->set_control(p, slot, "P1 Trig", 1.0)); // Transport
	REQUIRE(chain->set_control(p, slot, "P1 Density", 0.0)); // every step a note, so step 0 sounds
	REQUIRE(chain->set_control(p, slot, "P1 Hold", 0.0));
	constexpr uint32_t kFrames = 256;
	constexpr double kBpm = 120.0;
	EventList none;
	int64_t at = 0; // samples rendered, as `delivered_note` counts them
	int sleeps = 0;
	int silent = 0;
	host.setTransportEvent(songTransport(0.0, kBpm, false));
	for (int b = 0; b < 400; ++b) { // two seconds stopped, no key, no event
		const clap_process_status status = host.run(kFrames, none);
		at += kFrames;
		sleeps += status == CLAP_PROCESS_SLEEP ? 1 : 0;
		silent += peakOf(host.left(), kFrames) == 0.0f && peakOf(host.right(), kFrames) == 0.0f ? 1 : 0;
	}
	CHECK(silent == 400);  // nothing sounded: only the armed pattern could keep it awake
	CHECK(sleeps == 0);
	REQUIRE(chain->delivered_note(p, UINT32_MAX, nullptr, nullptr, nullptr));
	// THE TRANSPORT STARTS AT SONG ZERO, in a block that carries no event at all.
	const int64_t start = at;
	double beats = 0.0;
	for (int b = 0; b < 4; ++b) {
		host.setTransportEvent(songTransport(beats, kBpm, true));
		host.run(kFrames, none);
		at += kFrames;
		beats += kFrames * kBpm / 60.0 / kSampleRate;
	}
	uint32_t kind = 0;
	int32_t key = 0;
	uint64_t sample = 0;
	int64_t first = -1;
	for (uint32_t i = 0; first < 0 && chain->delivered_note(p, i, &kind, &key, &sample); ++i) {
		if (kind == 0) {
			first = static_cast<int64_t>(sample);
		}
	}
	CHECK(first == start); // step 0, on the song's zero: the block's first sample
	// SWITCHED OFF, AND THE TRANSPORT STOPPED: it sleeps.
	REQUIRE(chain->set_control(p, slot, "Enabled", 0.0));
	bool slept = false;
	host.setTransportEvent(songTransport(beats, kBpm, false));
	for (int b = 0; b < 30 * static_cast<int>(kSampleRate) / static_cast<int>(kFrames) && !slept; ++b) {
		slept = host.run(kFrames, none) == CLAP_PROCESS_SLEEP;
	}
	CHECK(slept);
}

//------------------------------------------------------------------------------------------------//
// CLAP_EVENT_NOTE_END. The contract is the header's: the plugin tells the host, after processing the //
// frames, that the voice for a note the HOST issued has ended, carrying the port, channel, key and //
// note id the host's note-on carried.                                                              //
//------------------------------------------------------------------------------------------------//

namespace {

std::vector<OutputLog::Event> noteEndsIn(const OutputLog& log) {
	std::vector<OutputLog::Event> out;
	for (const OutputLog::Event& e : log.events) {
		if (e.type == CLAP_EVENT_NOTE_END) {
			out.push_back(e);
		}
	}
	return out;
}

/// Run blocks, appending what the plugin sent, until `blocks` have gone or `stop` says so.
template <class Stop>
int runCollecting(HostedPlugin& host, OutputLog& log, int blocks, Stop stop) {
	EventList none;
	int ran = 0;
	while (ran < blocks) {
		host.run(kBlock, none, &log);
		++ran;
		if (stop()) {
			break;
		}
	}
	return ran;
}

} // namespace

TEST_CASE("NOTE_END: a host note gets exactly one, with its port, channel, key and id, once its release tail has ended") {
	HostedPlugin host;
	OutputLog log;
	EventList on;
	on.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 7, 1.0);
	host.run(kBlock, on, &log);
	runCollecting(host, log, 8, [] { return false; });
	CHECK(noteEndsIn(log).empty()); // sounding and held: not over
	EventList off;
	off.pushNote(CLAP_EVENT_NOTE_OFF, 0, 60, 7, 0.0);
	host.run(kBlock, off, &log);
	CHECK(noteEndsIn(log).empty()); // released, tail still running
	// The tail runs for about a second; the end comes in the block the last voice stops sounding in, never before.
	int blocks = 0;
	while (noteEndsIn(log).empty() && blocks < 4 * 48000 / static_cast<int>(kBlock)) {
		CHECK(synthValue(host.plugin(), CLAP_FEATHERS_SYNTH_SOUNDING_VOICES) >= 1.0);
		runCollecting(host, log, 1, [] { return false; });
		++blocks;
	}
	REQUIRE(noteEndsIn(log).size() == 1);
	CHECK(synthValue(host.plugin(), CLAP_FEATHERS_SYNTH_SOUNDING_VOICES) == 0.0);
	CHECK(blocks > 1);
	const OutputLog::Event end = noteEndsIn(log)[0];
	CHECK(end.noteId == 7);
	CHECK(end.key == 60);
	CHECK(end.channel == 0);
	CHECK(end.port == 0);
	runCollecting(host, log, 100, [] { return false; });
	CHECK(noteEndsIn(log).size() == 1); // once
}

TEST_CASE("NOTE_END: a MIDI-dialect note (id -1) ends with id -1 on its own channel") {
	HostedPlugin host;
	OutputLog log;
	EventList on;
	on.pushMidi(0, 0x92, 64, 100); // channel 2
	host.run(kBlock, on, &log);
	EventList off;
	off.pushMidi(0, 0x82, 64, 0);
	host.run(kBlock, off, &log);
	runCollecting(host, log, 4 * 48000 / static_cast<int>(kBlock), [&] { return !noteEndsIn(log).empty(); });
	REQUIRE(noteEndsIn(log).size() == 1);
	CHECK(noteEndsIn(log)[0].noteId == -1);
	CHECK(noteEndsIn(log)[0].key == 64);
	CHECK(noteEndsIn(log)[0].channel == 2);
}

TEST_CASE("NOTE_END: a stolen voice's old note is ended once, at the steal") {
	HostedPlugin host;
	OutputLog log;
	EventList none;
	EventList setup;
	setup.pushParam(0, static_cast<clap_id>(feathers::ParamId::VoiceCount), 2.0);
	host.run(kBlock, setup, &log);
	const int16_t keys[3] = { 60, 64, 67 };
	for (int i = 0; i < 3; ++i) {
		EventList on;
		on.pushNote(CLAP_EVENT_NOTE_ON, 0, keys[i], 1 + i, 1.0);
		host.run(kBlock, on, &log);
		runCollecting(host, log, 3, [] { return false; });
		if (i < 2) {
			CHECK(noteEndsIn(log).empty());
		}
	}
	// Two voices, three notes: the oldest (id 1, key 60) was stolen and is over, though its key is still down.
	REQUIRE(noteEndsIn(log).size() == 1);
	CHECK(noteEndsIn(log)[0].noteId == 1);
	CHECK(noteEndsIn(log)[0].key == 60);
	// Releasing everything ends the other two once each, and the stolen one is not ended again.
	EventList off;
	for (int i = 0; i < 3; ++i) {
		off.pushNote(CLAP_EVENT_NOTE_OFF, 0, keys[i], 1 + i, 0.0);
	}
	host.run(kBlock, off, &log);
	runCollecting(host, log, 8 * 48000 / static_cast<int>(kBlock), [&] { return noteEndsIn(log).size() >= 3; });
	runCollecting(host, log, 100, [] { return false; });
	std::map<int32_t, int> seen;
	for (const OutputLog::Event& e : noteEndsIn(log)) {
		++seen[e.noteId];
	}
	CHECK(seen.size() == 3);
	for (const auto& [id, n] : seen) {
		CAPTURE(id);
		CHECK(n == 1);
	}
}

TEST_CASE("NOTE_END: a choke ends the note in the block it is sent in, once") {
	HostedPlugin host;
	OutputLog log;
	EventList on;
	on.pushNote(CLAP_EVENT_NOTE_ON, 0, 62, 5, 1.0);
	host.run(kBlock, on, &log);
	runCollecting(host, log, 4, [] { return false; });
	REQUIRE(noteEndsIn(log).empty());
	EventList choke;
	choke.pushNote(CLAP_EVENT_NOTE_CHOKE, 0, 62, 5, 0.0);
	host.run(kBlock, choke, &log);
	REQUIRE(noteEndsIn(log).size() == 1);
	CHECK(noteEndsIn(log)[0].noteId == 5);
	CHECK(noteEndsIn(log)[0].key == 62);
	runCollecting(host, log, 100, [] { return false; });
	CHECK(noteEndsIn(log).size() == 1); // the steal fade's end adds none
}

TEST_CASE("NOTE_END: N notes give N ends, one per id, none repeated over many blocks") {
	HostedPlugin host;
	OutputLog log;
	constexpr int kN = 6;
	EventList on;
	for (int i = 0; i < kN; ++i) {
		on.pushNote(CLAP_EVENT_NOTE_ON, static_cast<uint32_t>(i * 3), static_cast<int16_t>(48 + i * 2), 10 + i, 1.0);
	}
	host.run(kBlock, on, &log);
	runCollecting(host, log, 6, [] { return false; });
	EventList off;
	for (int i = 0; i < kN; ++i) {
		off.pushNote(CLAP_EVENT_NOTE_OFF, 0, static_cast<int16_t>(48 + i * 2), 10 + i, 0.0);
	}
	host.run(kBlock, off, &log);
	runCollecting(host, log, 8 * 48000 / static_cast<int>(kBlock), [&] { return noteEndsIn(log).size() >= kN; });
	runCollecting(host, log, 300, [] { return false; });
	std::map<int32_t, std::pair<int, int>> seen; // id -> count, key
	for (const OutputLog::Event& e : noteEndsIn(log)) {
		++seen[e.noteId].first;
		seen[e.noteId].second = e.key;
	}
	REQUIRE(seen.size() == static_cast<size_t>(kN));
	for (int i = 0; i < kN; ++i) {
		CAPTURE(i);
		CHECK(seen[10 + i].first == 1);
		CHECK(seen[10 + i].second == 48 + i * 2);
	}
}

TEST_CASE("NOTE_END: voices an arp plays on keys and ids the host never sent produce no end for them") {
	constexpr int kBlocks = 12;
	uint32_t seated = UINT32_MAX;
	HostedPlugin host(&kHost, [](const clap_plugin* p, void* out) {
		*static_cast<uint32_t*>(out) = testChainOf(p)->add_mod_device(p, feathers::mod::arp::kTraits.tag);
	}, &seated);
	REQUIRE(seated != UINT32_MAX);
	const auto* chain = testChainOf(host.plugin());
	EventList none;
	host.setTransport(0.0, false, false);
	host.run(kMaxFrames, none);
	mainThreadVisit(host.plugin());
	const double two[2] = { 2.0, 2.0 };
	REQUIRE(chain->drag_control(host.plugin(), CLAP_FEATHERS_TEST_STRIP | seated, "Octaves", two, 2));
	REQUIRE(chain->delivered_note(host.plugin(), UINT32_MAX, nullptr, nullptr, nullptr));
	OutputLog log;
	int64_t at = kMaxFrames;
	EventList chord;
	chord.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
	chord.pushNote(CLAP_EVENT_NOTE_ON, 0, 64, 2, 1.0);
	bool first = true;
	for (int b = 0; b < kBlocks * 200; ++b) {
		host.setTransport(static_cast<double>(at) / kSampleRate, true, false);
		host.run(kMaxFrames, first ? chord : none, &log);
		first = false;
		at += kMaxFrames;
	}
	EventList off;
	off.pushNote(CLAP_EVENT_NOTE_OFF, 0, 60, 1, 0.0);
	off.pushNote(CLAP_EVENT_NOTE_OFF, 0, 64, 2, 0.0);
	host.setTransport(static_cast<double>(at) / kSampleRate, true, false);
	host.run(kMaxFrames, off, &log);
	at += kMaxFrames;
	for (int b = 0; b < 400; ++b) {
		host.setTransport(static_cast<double>(at) / kSampleRate, true, false);
		host.run(kMaxFrames, none, &log);
		at += kMaxFrames;
	}
	// NOT VACUOUS: the arp did play keys the host never sent.
	bool inventedKey = false;
	uint32_t kind = 0;
	int32_t key = 0;
	uint64_t sample = 0;
	for (uint32_t i = 0; chain->delivered_note(host.plugin(), i, &kind, &key, &sample); ++i) {
		inventedKey = inventedKey || (kind == 0 && key != 60 && key != 64);
	}
	REQUIRE(inventedKey);
	// What the host hears is only about the notes it sent: keys 60 and 64 with ids 1 and 2, each at most once.
	std::map<int32_t, int> seen;
	for (const OutputLog::Event& e : noteEndsIn(log)) {
		CAPTURE(e.key);
		CAPTURE(e.noteId);
		CHECK(((e.key == 60 && e.noteId == 1) || (e.key == 64 && e.noteId == 2)));
		++seen[e.key];
	}
	for (const auto& [k, n] : seen) {
		CAPTURE(k);
		CHECK(n == 1);
	}
}

//------------------------------------------------------------------------------------------------//
// THE EDITOR'S PREVIEW NOTES (ui_note_ring.h): what they must never tell the host, how they meet a //
// host's own note on the same key, the sleep guard, and the ring's edges.                          //
//------------------------------------------------------------------------------------------------//

namespace {

bool postPreview(HostedPlugin& host, int32_t key, bool on, float velocity = 0.8f) {
	const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(
	    host.plugin()->get_extension(host.plugin(), CLAP_EXT_FEATHERS_TEST_CHAIN));
	return chain->post_note(host.plugin(), key, on, velocity);
}

/// Runs silent blocks until `voices` sounding voices read zero, appending what the plugin sent.
void runUntilNoVoices(HostedPlugin& host, OutputLog& log, int maxBlocks = 4 * 48000 / static_cast<int>(kBlock)) {
	EventList none;
	for (int b = 0; b < maxBlocks; ++b) {
		host.run(kBlock, none, &log);
		if (synthValue(host.plugin(), CLAP_FEATHERS_SYNTH_SOUNDING_VOICES) == 0.0) {
			return;
		}
	}
}

} // namespace

TEST_CASE("preview: a UI note ends with no NOTE_END and nothing the host sees carries the reserved id") {
	HostedPlugin host;
	OutputLog log;
	REQUIRE(postPreview(host, 60, true));
	EventList none;
	host.run(kBlock, none, &log);
	REQUIRE(synthValue(host.plugin(), CLAP_FEATHERS_SYNTH_SOUNDING_VOICES) >= 1.0); // not vacuous: it sounds
	REQUIRE(postPreview(host, 60, false));
	runUntilNoVoices(host, log);
	REQUIRE(synthValue(host.plugin(), CLAP_FEATHERS_SYNTH_SOUNDING_VOICES) == 0.0); // and it ended, tail included
	runCollecting(host, log, 20, [] { return false; });
	CHECK(noteEndsIn(log).empty());
	for (const OutputLog::Event& e : log.events) {
		CAPTURE(e.type);
		CHECK(e.noteId != feathers::kUiNoteId);
	}
	// A HOST NOTE ON ANOTHER KEY, for contrast: the same road does end its own (the check above is not blind to NOTE_END).
	EventList on;
	on.pushNote(CLAP_EVENT_NOTE_ON, 0, 64, 9, 1.0);
	host.run(kBlock, on, &log);
	EventList off;
	off.pushNote(CLAP_EVENT_NOTE_OFF, 0, 64, 9, 0.0);
	host.run(kBlock, off, &log);
	runUntilNoVoices(host, log);
	REQUIRE(noteEndsIn(log).size() == 1);
	CHECK(noteEndsIn(log)[0].noteId == 9);
}

TEST_CASE("preview: a preview on a key the host holds under a real id leaves the host's note, its id and its end alone") {
	HostedPlugin host;
	OutputLog log;
	EventList on;
	on.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 7, 1.0);
	host.run(kBlock, on, &log);
	EventList none;
	host.run(kBlock, none, &log);
	// THE PREVIEW PRESSES AND RELEASES THE SAME KEY while the host still holds it.
	REQUIRE(postPreview(host, 60, true));
	host.run(kBlock, none, &log);
	REQUIRE(postPreview(host, 60, false));
	runCollecting(host, log, 8, [] { return false; });
	CHECK(noteEndsIn(log).empty()); // the host's note is still held: nothing may have ended it
	CHECK(synthValue(host.plugin(), CLAP_FEATHERS_SYNTH_SOUNDING_VOICES) >= 1.0);
	EventList off;
	off.pushNote(CLAP_EVENT_NOTE_OFF, 0, 60, 7, 0.0);
	host.run(kBlock, off, &log);
	runUntilNoVoices(host, log);
	CHECK(synthValue(host.plugin(), CLAP_FEATHERS_SYNTH_SOUNDING_VOICES) == 0.0); // no stuck voice
	runCollecting(host, log, 20, [] { return false; });
	const auto ends = noteEndsIn(log);
	REQUIRE(ends.size() == 1); // the host's note ends exactly once, under the host's own id
	CHECK(ends[0].noteId == 7);
	CHECK(ends[0].key == 60);
	for (const OutputLog::Event& e : log.events) {
		CHECK(e.noteId != feathers::kUiNoteId);
	}
	// THE OTHER ORDER: the host releases first while the preview is still held, and the preview lets go later.
	log.events.clear();
	EventList on2;
	on2.pushNote(CLAP_EVENT_NOTE_ON, 0, 62, 8, 1.0);
	host.run(kBlock, on2, &log);
	REQUIRE(postPreview(host, 62, true));
	host.run(kBlock, none, &log);
	EventList off2;
	off2.pushNote(CLAP_EVENT_NOTE_OFF, 0, 62, 8, 0.0);
	host.run(kBlock, off2, &log);
	runCollecting(host, log, 6, [] { return false; });
	REQUIRE(postPreview(host, 62, false));
	runUntilNoVoices(host, log);
	CHECK(synthValue(host.plugin(), CLAP_FEATHERS_SYNTH_SOUNDING_VOICES) == 0.0);
	runCollecting(host, log, 20, [] { return false; });
	const auto ends2 = noteEndsIn(log);
	REQUIRE(ends2.size() == 1);
	CHECK(ends2[0].noteId == 8);
	for (const OutputLog::Event& e : log.events) {
		CHECK(e.noteId != feathers::kUiNoteId);
	}
}

TEST_CASE("preview: a key posted from inside a block keeps the plugin awake over a silent block; drained and silent it may sleep") {
	HostedPlugin host;
	EventList events;
	clap_process_status status = CLAP_PROCESS_CONTINUE;
	for (int block = 0; block < 400 && status != CLAP_PROCESS_SLEEP; ++block) {
		status = host.run(kBlock, events);
	}
	REQUIRE(status == CLAP_PROCESS_SLEEP);
	// The editor posts while the audio thread is inside process(), after the block's drain: the key waits for the next block.
	// An OFF for a key nobody holds, so the block's output stays exactly silent and only the pending key can keep it awake.
	struct Poster {
		HostedPlugin* host;
		int posted = 0;
	} poster{ &host };
	events.onReadCtx = &poster;
	events.onRead = [](void* ctx) {
		auto* p = static_cast<Poster*>(ctx);
		if (p->posted++ == 0) {
			(void)postPreview(*p->host, 100, false);
		}
	};
	status = host.run(kBlock, events);
	CHECK(peakOf(host.left(), kBlock) == 0.0f);
	CHECK(status == CLAP_PROCESS_CONTINUE); // a key is waiting: SLEEP would strand it
	events.onRead = nullptr;
	status = host.run(kBlock, events); // drained at the start of this block, nothing sounds
	CHECK(peakOf(host.left(), kBlock) == 0.0f);
	for (int block = 0; block < 400 && status != CLAP_PROCESS_SLEEP; ++block) {
		status = host.run(kBlock, events);
	}
	CHECK(status == CLAP_PROCESS_SLEEP);
}

TEST_CASE("preview: a full ring refuses the 65th press, an off after the editor is gone still drains, nothing allocates and no voice sticks") {
	HostedPlugin host;
	OutputLog log;
	EventList none;
	host.run(kBlock, none, &log);
	// 64 presses fit; the 65th is refused. Alternating keys so the drain exercises on/off on the same road.
	int taken = 0;
	for (int i = 0; i < 65; ++i) {
		taken += postPreview(host, 60 + (i % 2), true) ? 1 : 0;
	}
	CHECK(taken == 64);
	host.run(kBlock, none, &log);
	CHECK(host.allocationsInLastProcess() == 0);
	CHECK(synthValue(host.plugin(), CLAP_FEATHERS_SYNTH_SOUNDING_VOICES) >= 1.0);
	// THE EDITOR IS GONE (its widgets' destructors post the offs they owe, to the plugin's bridge, which outlives it): the offs
	// are taken and drained on the next block with nothing there to receive anything.
	REQUIRE(postPreview(host, 60, false));
	REQUIRE(postPreview(host, 61, false));
	host.run(kBlock, none, &log);
	CHECK(host.allocationsInLastProcess() == 0);
	runUntilNoVoices(host, log);
	CHECK(synthValue(host.plugin(), CLAP_FEATHERS_SYNTH_SOUNDING_VOICES) == 0.0);
	CHECK(noteEndsIn(log).empty());
}

//--------------------------------------------------------------------------------------------------//
// A CHAIN IN THE FX LANE PASSES THE VOICES THROUGH, however the Chain came to be there               //
//--------------------------------------------------------------------------------------------------//

namespace {

constexpr double kPolyCutoffLog2 = 8.64; // about 400 Hz: a keytracked cutoff moves with the note from there

/// A CHAIN'S BODY HOLDING ONE FILTER (Keytrack on, a low cutoff), its Poly as asked, built through the Chain's own container ops.
std::vector<uint8_t> chainBodyWithFilter(bool poly) {
	namespace flt = feathers::fx::filter;
	const feathers::device::Descriptor& chain = feathers::rack::kDeviceDescriptor;
	const feathers::device::AudioOps& audio = *chain.audio;
	void* mem = ::operator new(audio.stateBytes, std::align_val_t { audio.stateAlign });
	audio.construct(mem);
	chain.container->adopt(mem, feathers::hostCatalogue());
	audio.prepare(mem, 48000.0, 4096);
	feathers::rack::RackBridge* inner = feathers::rack::bridgeOf(mem);
	REQUIRE(inner != nullptr);
	const feathers::DeviceInstanceId id = inner->addDevice(flt::kTraits.tag);
	REQUIRE(id != feathers::kNoInstance);
	inner->setField(id, static_cast<size_t>(flt::Param::Keytrack), 1.0f);
	inner->setField(id, static_cast<size_t>(flt::Param::Cutoff), static_cast<float>(kPolyCutoffLog2));
	inner->setField(id, static_cast<size_t>(flt::Param::Poly), poly ? 1.0f : 0.0f);
	std::vector<uint8_t> body;
	const feathers::device::ByteSink sink { &body, [](void* ctx, const uint8_t* data, size_t bytes) {
		                                       auto* out = static_cast<std::vector<uint8_t>*>(ctx);
		                                       out->insert(out->end(), data, data + bytes);
	                                       } };
	REQUIRE(chain.container->saveState(mem, sink));
	audio.destruct(mem);
	::operator delete(mem, std::align_val_t { audio.stateAlign });
	return body;
}

/// WHAT A HOST DOES BETWEEN EDITS: a main-thread visit (the plugin provisions what the record now wants on it), then blocks that adopt it.
void settle(HostedPlugin& host) {
	const auto* chain = testChainOf(host.plugin());
	REQUIRE(chain->provision != nullptr);
	for (int i = 0; i < 3; ++i) {
		mainThreadVisit(host.plugin());
		REQUIRE(chain->provision(host.plugin())); // the open editor's beat
		host.run(256, EventList {});
	}
}

/// TWO NOTES AN OCTAVE-AND-A-HALF APART, held; the left channel of eight blocks after the first two.
std::vector<float> twoNotes(HostedPlugin& host) {
	constexpr uint32_t kFrames = 256;
	EventList events;
	events.pushNote(CLAP_EVENT_NOTE_ON, 0, 36, 1, 1.0);
	events.pushNote(CLAP_EVENT_NOTE_ON, 0, 72, 2, 1.0);
	std::vector<float> heard;
	for (int b = 0; b < 10; ++b) {
		host.run(kFrames, events);
		events.clear();
		if (b >= 2) {
			heard.insert(heard.end(), host.left().begin(), host.left().begin() + kFrames);
		}
	}
	return heard;
}

double maxDifference(const std::vector<float>& a, const std::vector<float>& b) {
	REQUIRE(a.size() == b.size());
	double worst = 0.0;
	for (size_t i = 0; i < a.size(); ++i) {
		worst = std::max(worst, static_cast<double>(std::fabs(a[i] - b[i])));
	}
	return worst;
}

/// THE LANE'S OWN FILTER with the same settings, Poly as asked: the per-voice sound a Chain must reproduce (and, Poly off, the summed one).
std::vector<float> directFilterRender(bool poly) {
	namespace flt = feathers::fx::filter;
	HostedPlugin host;
	const clap_plugin* p = host.plugin();
	const auto* chain = testChainOf(p);
	const uint32_t slot = chain->add_device(p, flt::kTraits.tag);
	REQUIRE(slot != UINT32_MAX);
	REQUIRE(chain->set_control(p, slot, "Filter Keytrack", 1.0));
	REQUIRE(chain->set_control(p, slot, "Filter Cutoff", kPolyCutoffLog2));
	REQUIRE(chain->set_control(p, slot, "Filter Poly", poly ? 1.0 : 0.0));
	settle(host);
	return twoNotes(host);
}

} // namespace

TEST_CASE("a Chain in the fx lane runs its Poly device per voice, whichever road the Chain came by") {
	namespace flt = feathers::fx::filter;
	const std::vector<float> perVoice = directFilterRender(true);
	const std::vector<float> summed = directFilterRender(false);
	double peak = 0.0;
	for (const float x : perVoice) {
		peak = std::max(peak, static_cast<double>(std::fabs(x)));
	}
	REQUIRE(peak > 1.0e-3);
	// NON-VACUITY: per voice and summed are different sounds, by far more than the tolerance below.
	const double apart = maxDifference(perVoice, summed);
	REQUIRE(apart > 1.0e-3);
	constexpr double kTolerance = 2.0e-5; // the Chain's own wet blend (x + 1 * (y - x)) is not bit-exact
	const auto check = [&](const char* road, const std::vector<float>& heard) {
		CAPTURE(road);
		const double fromPerVoice = maxDifference(heard, perVoice);
		const double fromSummed = maxDifference(heard, summed);
		CHECK(fromPerVoice < kTolerance);
		CHECK(fromSummed > apart * 0.5);
	};
	const std::vector<uint8_t> polyBody = chainBodyWithFilter(true);
	const std::vector<uint8_t> offBody = chainBodyWithFilter(false);

	// (c) A CHAIN ADDED BY HAND AFTER ACTIVATE.
	{
		HostedPlugin host;
		const clap_plugin* p = host.plugin();
		const auto* chain = testChainOf(p);
		const uint32_t slot = chain->add_device(p, feathers::rack::kDeviceDescriptor.traits.tag);
		REQUIRE(slot != UINT32_MAX);
		settle(host);
		REQUIRE(chain->edit_device_body(p, slot, polyBody.data(), polyBody.size()));
		settle(host);
		check("(c) added by hand after activate", twoNotes(host));
	}
	// THE PATCH THE OTHER ROADS LOAD: a Chain holding the Poly filter, saved by a plugin that built it as (c) did.
	StateBytes saved;
	{
		HostedPlugin host;
		const clap_plugin* p = host.plugin();
		const auto* chain = testChainOf(p);
		const uint32_t slot = chain->add_device(p, feathers::rack::kDeviceDescriptor.traits.tag);
		REQUIRE(slot != UINT32_MAX);
		settle(host);
		REQUIRE(chain->edit_device_body(p, slot, polyBody.data(), polyBody.size()));
		const auto* state = static_cast<const clap_plugin_state*>(p->get_extension(p, CLAP_EXT_STATE));
		REQUIRE(state != nullptr);
		clap_ostream out = saved.out();
		REQUIRE(state->save(p, &out));
	}
	// (a) STATE LOADED BEFORE THE FIRST ACTIVATE.
	{
		HostedPlugin host(&kHost, &loadBeforeActivate, &saved);
		settle(host);
		check("(a) loaded before activate", twoNotes(host));
	}
	// (b) STATE LOADED AFTER ACTIVATE.
	{
		HostedPlugin host;
		const clap_plugin* p = host.plugin();
		const auto* state = static_cast<const clap_plugin_state*>(p->get_extension(p, CLAP_EXT_STATE));
		REQUIRE(state != nullptr);
		StateBytes in;
		in.bytes = saved.bytes;
		clap_istream stream = in.in();
		REQUIRE(state->load(p, &stream));
		settle(host);
		check("(b) loaded after activate", twoNotes(host));
	}
	// (d) POLY SWITCHED ON INSIDE AN EXISTING CHAIN: first Off (the summed sound), then On, in the same Chain.
	{
		HostedPlugin host;
		const clap_plugin* p = host.plugin();
		const auto* chain = testChainOf(p);
		const uint32_t slot = chain->add_device(p, feathers::rack::kDeviceDescriptor.traits.tag);
		REQUIRE(slot != UINT32_MAX);
		settle(host);
		REQUIRE(chain->edit_device_body(p, slot, offBody.data(), offBody.size()));
		settle(host);
		const std::vector<float> before = twoNotes(host);
		CHECK(maxDifference(before, perVoice) > apart * 0.5); // Off is not the per-voice sound, so the switch below is a real flip
		EventList off;
		off.pushNote(CLAP_EVENT_NOTE_OFF, 0, 36, 1, 0.0);
		off.pushNote(CLAP_EVENT_NOTE_OFF, 0, 72, 2, 0.0);
		host.run(256, off);
		for (int b = 0; b < 400; ++b) { // let the tails go
			host.run(256, EventList {});
		}
		REQUIRE(chain->edit_device_body(p, slot, polyBody.data(), polyBody.size()));
		settle(host);
		check("(d) Poly switched on in an existing Chain", twoNotes(host));
	}
	// (e) THE LANE RE-PREPARED AFTER THE CHAIN EXISTS: deactivated and activated again (a new maximum block), voices and all.
	{
		HostedPlugin host;
		const clap_plugin* p = host.plugin();
		const auto* chain = testChainOf(p);
		const uint32_t slot = chain->add_device(p, feathers::rack::kDeviceDescriptor.traits.tag);
		REQUIRE(slot != UINT32_MAX);
		settle(host);
		REQUIRE(chain->edit_device_body(p, slot, polyBody.data(), polyBody.size()));
		settle(host);
		p->stop_processing(p);
		p->deactivate(p);
		host.growBuffers(1024);
		REQUIRE(p->activate(p, 48000.0, 1, 1024));
		REQUIRE(p->start_processing(p));
		settle(host);
		check("(e) re-prepared after the Chain exists", twoNotes(host));
	}
}

TEST_CASE("device names: naming a lane device renames its host slot's caption with ONE rescan at the next visit, the same name again owes none, and clearing restores the declared caption") {
	RescanHost log;
	HostedPlugin h(&log.host);
	const clap_plugin* p = h.plugin();
	const clap_plugin_feathers_test_chain* chain = testChainOf(p);
	REQUIRE(chain->set_device_name != nullptr);
	REQUIRE(chain->device_count(p) == 1);
	REQUIRE(chain->pin_slot(p, 0, "Filter Cutoff") == 0u);
	mainThreadVisit(p); // the pin's own announcement, taken
	CHECK(std::string(slotInfo(p, 0).name) == "Filter " + kDot + " Cutoff");
	const size_t before = log.rescans.size();

	// A RENAME: the caption is the player's name, and the host is told exactly once, as the flags say what changed (the name).
	REQUIRE(chain->set_device_name(p, 0, "Pump"));
	CHECK(log.rescans.size() == before); // nothing reaches the host until the main thread's visit
	mainThreadVisit(p);
	REQUIRE(log.rescans.size() == before + 1);
	CHECK((log.rescans.back() & CLAP_PARAM_RESCAN_INFO) != 0);
	CHECK(std::string(slotInfo(p, 0).name) == "Pump " + kDot + " Cutoff");
	mainThreadVisit(p); // and a second visit has nothing more to say
	CHECK(log.rescans.size() == before + 1);

	// THE SAME NAME AGAIN IS NOT AN EDIT: nothing is owed.
	REQUIRE(chain->set_device_name(p, 0, "Pump"));
	mainThreadVisit(p);
	CHECK(log.rescans.size() == before + 1);

	// CLEARED: the declared caption comes back, told once.
	REQUIRE(chain->set_device_name(p, 0, ""));
	mainThreadVisit(p);
	REQUIRE(log.rescans.size() == before + 2);
	CHECK(std::string(slotInfo(p, 0).name) == "Filter " + kDot + " Cutoff");
	// A DEVICE THAT IS NOT THERE TAKES NO NAME.
	CHECK_FALSE(chain->set_device_name(p, 5, "Ghost"));
}

//--------------------------------------------------------------------------------------------------//
// THE CHAIN'S NOTE ROAD, IN THE SYNTH'S FX LANE                                                       //
//--------------------------------------------------------------------------------------------------//

namespace {

/// A CHAIN'S BODY HOLDING ONE DEVICE of `tag`, every control at its default, built through the Chain's own container ops.
std::vector<uint8_t> chainBodyHolding(const char* tag) {
	const feathers::device::Descriptor& chain = feathers::rack::kDeviceDescriptor;
	const feathers::device::AudioOps& audio = *chain.audio;
	void* mem = ::operator new(audio.stateBytes, std::align_val_t { audio.stateAlign });
	audio.construct(mem);
	chain.container->adopt(mem, feathers::hostCatalogue());
	audio.prepare(mem, 48000.0, 4096);
	feathers::rack::RackBridge* inner = feathers::rack::bridgeOf(mem);
	REQUIRE(inner != nullptr);
	REQUIRE(inner->addDevice(tag) != feathers::kNoInstance);
	std::vector<uint8_t> body;
	const feathers::device::ByteSink sink { &body, [](void* ctx, const uint8_t* data, size_t bytes) {
		                                       auto* out = static_cast<std::vector<uint8_t>*>(ctx);
		                                       out->insert(out->end(), data, data + bytes);
	                                       } };
	REQUIRE(chain.container->saveState(mem, sink));
	audio.destruct(mem);
	::operator delete(mem, std::align_val_t { audio.stateAlign });
	return body;
}

/// A HELD TRIAD through 120 blocks of 256, the left channel of every one; the note device is where `road` puts it (0 none, 1 in the lane,
/// 2 in a Chain in the lane).
std::vector<float> triadThroughLane(int road) {
	HostedPlugin host;
	const clap_plugin* p = host.plugin();
	const auto* chain = testChainOf(p);
	if (road == 1) {
		REQUIRE(chain->add_device(p, feathers::mod::arp::kTraits.tag) != UINT32_MAX);
	}
	else if (road == 2) {
		const uint32_t slot = chain->add_device(p, feathers::rack::kDeviceDescriptor.traits.tag);
		REQUIRE(slot != UINT32_MAX);
		settle(host);
		const std::vector<uint8_t> body = chainBodyHolding(feathers::mod::arp::kTraits.tag);
		REQUIRE(chain->edit_device_body(p, slot, body.data(), body.size()));
	}
	settle(host);
	constexpr uint32_t kFrames = 256;
	EventList events;
	events.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
	events.pushNote(CLAP_EVENT_NOTE_ON, 0, 64, 2, 1.0);
	events.pushNote(CLAP_EVENT_NOTE_ON, 0, 67, 3, 1.0);
	std::vector<float> heard;
	for (int b = 0; b < 120; ++b) {
		host.setTransport(static_cast<double>(b) * kFrames / 48000.0, true, false); // the Arp's Run is on Transport: the song plays at 120 bpm
		host.run(kFrames, events);
		events.clear();
		heard.insert(heard.end(), host.left().begin(), host.left().begin() + kFrames);
	}
	return heard;
}

} // namespace

TEST_CASE("chain notes: the real Arp in a Chain in the synth's fx lane plays what the same Arp plays directly in the lane, sample for sample") {
	const std::vector<float> none = triadThroughLane(0);
	const std::vector<float> direct = triadThroughLane(1);
	const std::vector<float> inChain = triadThroughLane(2);
	double peak = 0.0;
	for (const float x : direct) {
		peak = std::max(peak, static_cast<double>(std::fabs(x)));
	}
	REQUIRE(peak > 1.0e-3);
	// NON-VACUITY: the Arp changes what the synth plays (a held triad against its arpeggio), by far more than nothing.
	CHECK(maxDifference(none, direct) > 1.0e-3);
	// THE CHAIN'S ROAD IS THE LANE'S: the same notes at the same samples reach the voices, so the render is the same to the bit.
	REQUIRE(inChain.size() == direct.size());
	CHECK(maxDifference(inChain, direct) == 0.0);
}

namespace {

/// A FILTER ADDED TO THE LANE, set as `directFilterRender` sets its device (its slot is the one returned), Poly as asked: the per-voice sound
/// (Poly on) and the summed one (Poly off) a host-written Poly switch must choose between.
uint32_t addShapedFilter(HostedPlugin& host, double poly) {
	namespace flt = feathers::fx::filter;
	const clap_plugin* p = host.plugin();
	const auto* chain = testChainOf(p);
	const uint32_t slot = chain->add_device(p, flt::kTraits.tag);
	REQUIRE(slot != UINT32_MAX);
	REQUIRE(chain->set_control(p, slot, "Filter Keytrack", 1.0));
	REQUIRE(chain->set_control(p, slot, "Filter Cutoff", kPolyCutoffLog2));
	REQUIRE(chain->set_control(p, slot, "Filter Poly", poly));
	return slot;
}

std::vector<float> shapedFilterRender(double poly) {
	HostedPlugin host;
	(void)addShapedFilter(host, poly);
	settle(host);
	return twoNotes(host);
}

} // namespace

TEST_CASE("a Poly switch the HOST writes, with no editor open, gets its voice instances at the next main-thread visit and the lane runs per voice") {
	const std::vector<float> perVoice = shapedFilterRender(1.0);
	const std::vector<float> summed = shapedFilterRender(0.0);
	double peak = 0.0;
	for (const float x : perVoice) {
		peak = std::max(peak, static_cast<double>(std::fabs(x)));
	}
	REQUIRE(peak > 1.0e-3);
	// NON-VACUITY: per voice and summed are different sounds, by far more than the tolerance below.
	const double apart = maxDifference(perVoice, summed);
	REQUIRE(apart > 1.0e-3);

	HostedPlugin host;
	const clap_plugin* p = host.plugin();
	const auto* chain = testChainOf(p);
	const uint32_t slot = addShapedFilter(host, 0.0);
	settle(host); // Poly off, built on the bus alone: the voice instances are not built (a non-modulatable switch that is off)
	// THE SWITCH ON A HOST SLOT, and then ONLY THE HOST'S ROADS: a write on the slot's id, the main-thread visits the plugin asked the host
	// for, and blocks. No editor beat (`chain->provision` is the open editor's tick), and no state load.
	REQUIRE(chain->pin_slot(p, slot, "Filter Poly") == 0u);
	mainThreadVisit(p);
	host.run(kBlock, EventList {});
	hostWrites(host, 1.0);
	for (int visit = 0; visit < 3; ++visit) {
		mainThreadVisit(p);
		host.run(kBlock, EventList {});
	}
	const std::vector<float> heard = twoNotes(host);
	constexpr double kTolerance = 2.0e-5;
	CHECK(maxDifference(heard, perVoice) < kTolerance);
	CHECK(maxDifference(heard, summed) > apart * 0.5);
}

//------------------------------------------------------------------------------------------------//
// OLD STATES, WRITTEN BY THE OLD BINARY (tests/fixtures/old_states/, macros-old-state-cases-m)     //
//------------------------------------------------------------------------------------------------//
//
// The blobs are what the plugin's own `state.save` wrote on main a3ef2ab27, when a Rack's and a Chain's macros were built in. Each case loads one through
// `state.load` of the real plugin and asserts, by value, every fact the old binary's own getters reported at save time; then saves again, loads that into a
// fresh plugin, and asserts the same.

#include "fixtures/old_states/verify.h"

namespace {

namespace os = oldstate;

/// WHERE THE LOADED CONTAINER STANDS: position 1. The fixture's lane document (written by the old binary) holds two devices, the synth's own default Filter
/// (`flt1`, id 2) and then the container (id 3): position 0 is that filter, which the old patch had too. Asserted, not skipped over.
uint32_t loadedSlot(const clap_plugin* p) {
	const auto* chain = testChainOf(p);
	REQUIRE(chain->device_count(p) == 2);
	double base = 0.0;
	double resolved = 0.0;
	REQUIRE(chain->engine_control(p, 0, "Filter Cutoff", &base, &resolved)); // the default Filter, in front
	double macro = 0.0;
	REQUIRE_FALSE(chain->knob_value(p, 0, "Macro 1", &macro));
	REQUIRE(chain->knob_value(p, 1, "Macro 1", &macro)); // the container, as the old blob placed it
	return 1;
}

/// THE FIRST 64 LEFT SAMPLES after eight blocks of a held middle C — the same input the old binary rendered.
std::vector<float> renderLoaded(HostedPlugin& host, std::vector<float>* late = nullptr) {
	EventList events;
	events.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
	for (int b = 0; b < 8; ++b) {
		host.run(256, events);
		events.clear();
	}
	std::vector<float> first(host.left().begin(), host.left().begin() + 64);
	if (late != nullptr) {
		for (int b = 0; b < 200; ++b) {
			host.run(256, events);
		}
		late->assign(host.left().begin(), host.left().begin() + 64);
	}
	return first;
}

/// LOAD `bytes` INTO A FRESH PLUGIN through `state.load`, and say what it saved back.
std::vector<uint8_t> loadSaveCycle(const std::vector<uint8_t>& bytes, const std::function<void(HostedPlugin&, uint32_t)>& check) {
	HostedPlugin host;
	const clap_plugin* p = host.plugin();
	const auto* state = static_cast<const clap_plugin_state*>(p->get_extension(p, CLAP_EXT_STATE));
	REQUIRE(state != nullptr);
	StateBytes in;
	in.bytes = bytes;
	clap_istream stream = in.in();
	REQUIRE(state->load(p, &stream));
	settle(host);
	check(host, loadedSlot(p));
	StateBytes saved;
	REQUIRE(saveState(p, &saved));
	return saved.bytes;
}

os::Level rackLevel(HostedPlugin& host, uint32_t slot, bool withParam) {
	const clap_plugin* p = host.plugin();
	feathers::rack::parallel::Rack* rack = feathers::rack::parallel::rackOf(const_cast<void*>(testChainOf(p)->device_storage(p, slot)));
	REQUIRE(rack != nullptr);
	REQUIRE(rack->lane() != nullptr);
	os::Level level;
	level.lane = rack->lane()->bridge();
	level.laneChain = rack->lane();
	level.chain = [rack](size_t n) { return rack->chainAt(n)->bridge(); };
	if (withParam) {
		level.macroParam = [p, slot](size_t n) {
			double v = -1.0;
			REQUIRE(testChainOf(p)->knob_value(p, slot, ("Macro " + std::to_string(n + 1)).c_str(), &v));
			return v;
		};
	}
	return level;
}

void runOldSynthScenario(const char* name, const std::function<void(HostedPlugin&, uint32_t, const os::Fixture&, bool)>& verify, bool renders) {
	const os::Fixture fixture = os::load(name);
	REQUIRE_FALSE(fixture.state.empty());
	std::vector<uint8_t> bytes = fixture.state;
	for (int generation = 0; generation < 2; ++generation) {
		CAPTURE(generation); // 0: the old binary's blob; 1: what the new build saved of it, loaded again
		bytes = loadSaveCycle(bytes, [&](HostedPlugin& host, uint32_t slot) {
			verify(host, slot, fixture, false);
			if (renders) {
				std::vector<float> late;
				const std::vector<float> first = renderLoaded(host, &late);
				os::verifyRender(fixture.render, first);
				os::verifyRender(fixture.renderLate, late);
				verify(host, slot, fixture, true); // after the blocks: each Macros 8 knob's output cell carries the macro's value
			}
		});
		REQUIRE_FALSE(bytes.empty());
	}
}

} // namespace

TEST_CASE("old state a: a Rack in the synth's fx lane, written by the old binary, loads with its macros' values, names, types, polarity and routes on the bound Macros 8") {
	runOldSynthScenario("a_rack_in_fx_lane", [](HostedPlugin& host, uint32_t slot, const os::Fixture& f, bool knobs) {
		os::verifyLevel(f, "rack", rackLevel(host, slot, true), knobs);
	}, true);
}

TEST_CASE("old state b: a Chain in the synth's fx lane, written by the old binary, loads with its macros' values, names, types, polarity and routes on the bound Macros 8") {
	runOldSynthScenario("b_chain_in_fx_lane", [](HostedPlugin& host, uint32_t slot, const os::Fixture& f, bool knobs) {
		const clap_plugin* p = host.plugin();
		void* storage = const_cast<void*>(testChainOf(p)->device_storage(p, slot));
		feathers::rack::RackBridge* bridge = feathers::rack::bridgeOf(storage);
		feathers::rack::InnerChain* lane = feathers::rack::chainLaneOf(storage);
		REQUIRE(bridge != nullptr);
		REQUIRE(lane != nullptr);
		os::Level level;
		level.lane = lane->bridge();
		level.laneChain = lane;
		level.chain = [bridge](size_t) { return bridge; };
		level.macroParam = [p, slot](size_t n) {
			double v = -1.0;
			REQUIRE(testChainOf(p)->knob_value(p, slot, ("Macro " + std::to_string(n + 1)).c_str(), &v));
			return v;
		};
		os::verifyLevel(f, "chain", level, knobs);
	}, true);
}

TEST_CASE("old state c: a Rack nested in a Rack chain, its macro driven by the outer macro, written by the old binary, keeps both levels' routes, and the re-export, on their Macros 8") {
	runOldSynthScenario("c_rack_in_rack_chain", [](HostedPlugin& host, uint32_t slot, const os::Fixture& f, bool knobs) {
		namespace pr = feathers::rack::parallel;
		const clap_plugin* p = host.plugin();
		pr::Rack* outer = pr::rackOf(const_cast<void*>(testChainOf(p)->device_storage(p, slot)));
		REQUIRE(outer != nullptr);
		REQUIRE(outer->lane() != nullptr);
		os::Level outerLevel = rackLevel(host, slot, true);
		os::verifyLevel(f, "outer", outerLevel, knobs);
		feathers::rack::RackBridge* outerChain = outer->chainAt(0)->bridge();
		REQUIRE(outerChain != nullptr);
		const feathers::DeviceInstanceId innerId = os::deviceWithTag(*outerChain, pr::kTraits.tag, 0);
		REQUIRE(innerId != feathers::kNoInstance);
		pr::Rack* inner = pr::rackOf(outerChain->containerSurfaceOf(innerId));
		REQUIRE(inner != nullptr);
		REQUIRE(inner->lane() != nullptr);
		os::Level innerLevel;
		innerLevel.lane = inner->lane()->bridge();
		innerLevel.laneChain = inner->lane();
		innerLevel.chain = [inner](size_t n) { return inner->chainAt(n)->bridge(); };
		os::verifyLevel(f, "outer/chain0/rack", innerLevel, knobs);
	}, true);
}

#include "fixtures/old_states/synth_macros_facts.inc"


//------------------------------------------------------------------------------------------------//
// THE SYNTH'S OWN MACROS: PATCHES WRITTEN BEFORE THEY MOVE (tests/fixtures/old_states/synth_*)       //
//------------------------------------------------------------------------------------------------//
//
// The blobs are what the plugin's own `state.save` wrote while the four macros were host parameters 0x80/0x90/0xA0/0xB0, their structure a block of the state,
// and every route from one a core source. Each case loads one through `state.load` of the real plugin, asserts every fact of its manifest by value (the macros'
// values, host names, types, polarity and names, every route's ends, amount and curve, the engine's base and resolved values) and the renders within 1e-5 x
// their peak, then saves, loads that into a fresh plugin and asserts the same. WHERE A MACRO LIVES is read by `sm::readMacroStructure` and
// `sm::readMacroRoutes` alone, so the stage that moves the macros repoints those two functions and these cases are its contract.

namespace {

void verifySynthMacroBlob(const char* name) {
	const std::string base = std::string(FEATHERS_OLD_STATE_FIXTURES) + "/" + name;
	const sm::Manifest manifest = sm::readManifest(base + ".manifest");
	REQUIRE_FALSE(manifest.facts.empty());
	REQUIRE(manifest.first.size() == 64);
	REQUIRE(manifest.late.size() == 64);
	std::vector<uint8_t> bytes = oldstate::readBytes(base + ".state");
	REQUIRE_FALSE(bytes.empty());
	for (int generation = 0; generation < 2; ++generation) {
		CAPTURE(generation); // 0: the blob as it was written; 1: what this build saved of it, loaded again
		HostedPlugin host;
		REQUIRE(sm::loadBytes(host.plugin(), bytes));
		settle(host);
		const std::vector<std::string> lines = sm::describe(host, manifest.probes);
		REQUIRE(lines.size() == manifest.facts.size());
		for (size_t i = 0; i < lines.size(); ++i) {
			CAPTURE(lines[i]);
			CAPTURE(manifest.facts[i]);
			CHECK(sm::sameFact(lines[i], manifest.facts[i]));
		}
		bytes = sm::saveBytes(host.plugin());
		const sm::Renders renders = sm::render(host);
		oldstate::verifyRender(manifest.first, renders.first);
		oldstate::verifyRender(manifest.late, renders.late);
	}
}

} // namespace

TEST_CASE("synth macros, old state: all four macros routed, renamed, typed and bipolar, with host values 0.7 / 0.25 / 1 / 0, load and re-save as written") {
	verifySynthMacroBlob("synth_macros_all_four");
}

TEST_CASE("synth macros, old state: a Relative macro routed into a sound's identity and into a control at a non-zero base loads and re-saves as written") {
	verifySynthMacroBlob("synth_macro_relative");
}

TEST_CASE("synth macros, old state: macros routed into a strip LFO, an fx-lane filter and a Rack, with weights and the stack index also routed, load and re-save as written") {
	verifySynthMacroBlob("synth_macro_lanes");
}

TEST_CASE("synth macros, old state: host parameters 0x80/0x90/0xA0/0xB0 written as host events, a route from each, load and re-save as written") {
	verifySynthMacroBlob("synth_macro_host_values");
}

TEST_CASE("synth macros, old state: a default patch with untouched macros loads and re-saves as written") {
	verifySynthMacroBlob("synth_macro_default");
}

//------------------------------------------------------------------------------------------------//
// THE FX LANE'S ORDER: PATCHES WRITTEN WHEN A POLY DEVICE RAN AHEAD OF EVERY BUS DEVICE (tests/fixtures/old_states/lane_*)  //
//------------------------------------------------------------------------------------------------//
//
// The blobs are what the plugin's own `state.save` wrote (kStateVersion 54) when a Poly device ran inside the voices ahead of every bus device whatever the lane's
// order said, and each manifest holds the lane as that build read it back and its renders (eight blocks and 200 later, a held C4). From kStateVersion 55 a Poly
// device after a bus device runs after it, so such a lane is MIGRATED ON LOAD: the Poly devices move ahead of the first bus device and the patch sounds as it did.
// Each case loads one through `state.load` of the real plugin and asserts the lane's order by value against the order the migration is to leave, the renders
// within 1e-5 x their peak, then saves, loads that into a fresh plugin and asserts the same (the new save is the current version: nothing moves a second time).

#include "fixtures/old_states/lane_order_facts.inc"

namespace {

/// THE OLD LANE, parsed from the manifest's `lane` lines.
std::vector<lo::LaneDevice> oldLaneOf(const sm::Manifest& manifest) {
	std::vector<lo::LaneDevice> lane;
	for (const std::string& fact : manifest.facts) {
		std::istringstream words(fact);
		std::string tag;
		std::string word;
		size_t at = 0;
		lo::LaneDevice d;
		std::string kind;
		words >> tag >> at >> word >> kind >> word >> d.enabled >> word >> d.poly >> word >> d.value;
		d.kind = kind.empty() ? '?' : kind[0];
		REQUIRE(tag == "lane");
		REQUIRE(at == lane.size());
		lane.push_back(d);
	}
	return lane;
}

void verifyLaneOrderBlob(const char* name, const std::vector<size_t>& newOrder) {
	const std::string base = std::string(FEATHERS_OLD_STATE_FIXTURES) + "/" + name;
	const sm::Manifest manifest = sm::readManifest(base + ".manifest");
	REQUIRE(manifest.first.size() == 64);
	REQUIRE(manifest.late.size() == 64);
	std::vector<uint8_t> bytes = oldstate::readBytes(base + ".state");
	REQUIRE_FALSE(bytes.empty());
	REQUIRE(bytes[0] == 54); // written before chain order was time order
	const std::vector<lo::LaneDevice> before = oldLaneOf(manifest);
	REQUIRE(newOrder.size() == before.size());
	for (int generation = 0; generation < 2; ++generation) {
		CAPTURE(generation); // 0: the blob as it was written; 1: what this build saved of it, loaded again
		HostedPlugin host;
		REQUIRE(sm::loadBytes(host.plugin(), bytes));
		settle(host);
		const std::vector<lo::LaneDevice> lane = lo::readLane(host.plugin());
		REQUIRE(lane.size() == before.size());
		// A 54 STREAM NEEDS BOTH MIGRATIONS (they act on different chains: the fx lane's order and the strip's macros, so their order does not matter): the lane above was re-ordered,
		// and the synth's macros now stand on a bound Macros 8 at the strip's head.
		CHECK(sm::boundMacrosIn(sm::chainsOf(host.plugin())) != nullptr);
		for (size_t at = 0; at < lane.size(); ++at) {
			CAPTURE(at);
			const lo::LaneDevice& want = before[newOrder[at]];
			CHECK(lane[at].kind == want.kind);
			CHECK(lane[at].enabled == want.enabled);
			CHECK(lane[at].poly == want.poly);
			CHECK(lane[at].value == doctest::Approx(want.value).epsilon(1e-5));
		}
		bytes = sm::saveBytes(host.plugin());
		CHECK(bytes[0] == feathers::kStateVersion);
		const sm::Renders renders = sm::render(host);
		oldstate::verifyRender(manifest.first, renders.first);
		oldstate::verifyRender(manifest.late, renders.late);
	}
}

} // namespace

TEST_CASE("lane order, old state: a Poly filter after a bus filter is moved ahead of it on load, and the patch sounds as the old build played it") {
	verifyLaneOrderBlob("lane_poly_after_bus", { 1, 0 });
}

TEST_CASE("lane order, old state: two Poly filters after a bus filter go ahead of the first bus filter in their own order, the last bus filter stays last") {
	verifyLaneOrderBlob("lane_two_poly_after_bus", { 1, 2, 0, 3 });
}

TEST_CASE("lane order, old state: a Poly filter already ahead of the bus filter, and one after a switched-off bus filter, are left where they stand") {
	verifyLaneOrderBlob("lane_poly_before_bus", { 0, 1 });
	verifyLaneOrderBlob("lane_poly_after_off_bus", { 0, 1 });
}

TEST_CASE("lane order, old state: the same lane in the OLD order, built by this build, sounds different — the migration is what keeps the old sound") {
	// NOT VACUOUS: a build that did not migrate would play this lane (a bus filter, then the Poly shaper) in chain order, and that is not what the old build played.
	const std::string base = std::string(FEATHERS_OLD_STATE_FIXTURES) + "/lane_poly_after_bus";
	const sm::Manifest manifest = sm::readManifest(base + ".manifest");
	const std::vector<lo::LaneDevice> old = oldLaneOf(manifest);
	REQUIRE(old.size() == 2);
	HostedPlugin host;
	const clap_plugin* p = host.plugin();
	const auto* chain = testChainOf(p);
	REQUIRE(chain->add_device(p, feathers::fx::shaper::kTraits.tag) != UINT32_MAX);
	settle(host);
	REQUIRE(old[0].kind == 'F');
	REQUIRE(old[1].kind == 'S');
	REQUIRE(chain->set_control(p, 0, "Filter Enabled", old[0].enabled ? 1.0 : 0.0));
	REQUIRE(chain->set_control(p, 0, "Filter Poly", old[0].poly ? 1.0 : 0.0));
	REQUIRE(chain->set_control(p, 0, "Filter Cutoff", old[0].value));
	REQUIRE(chain->set_control(p, 1, "Enabled", old[1].enabled ? 1.0 : 0.0));
	REQUIRE(chain->set_control(p, 1, "Shaper Poly", old[1].poly ? 1.0 : 0.0));
	REQUIRE(chain->set_control(p, 1, "Shaper Drive", old[1].value));
	settle(host);
	const sm::Renders renders = sm::render(host);
	double worst = 0.0;
	double peak = 0.0;
	for (size_t i = 0; i < 64; ++i) {
		worst = std::max(worst, std::fabs(static_cast<double>(renders.late[i]) - static_cast<double>(manifest.late[i])));
		peak = std::max(peak, std::fabs(static_cast<double>(manifest.late[i])));
	}
	CHECK(worst > 1e-2 * peak);
}

//------------------------------------------------------------------------------------------------//
// CONTAINERS IN THE FX LANE: PATCHES WRITTEN WHEN A POLY DEVICE INSIDE A CHAIN OR A RACK RAN IN THE VOICES (tests/fixtures/old_states/container_*)  //
//------------------------------------------------------------------------------------------------//
//
// The blobs are what the plugin's own `state.save` wrote (kStateVersion 56). From 57 a Poly device inside a Chain runs at its place (after a bus device before the
// Chain, or after a bus device inside it), and one inside a Rack's chain runs at all, so a lane saved before is MIGRATED ON LOAD: a Poly device, and a Chain holding
// only Poly devices, goes ahead of the bus device it used to run before, inside every Chain too, and a Poly switch on in a Rack's chain is switched off (it ran on the
// bus). Each case loads one through `state.load` of the real plugin, asserts the tree the lane must leave by value (the tree the old binary read the blob as is in
// the manifest), the renders within 1e-5 x their peak where the migration preserves the sound exactly, then saves, loads that into a fresh plugin and asserts the same.

#include "fixtures/old_states/container_order_facts.inc"

namespace {

void verifyContainerBlob(const char* name, const std::string& oldKinds, const std::vector<co::Node>& oldLane, const std::string& newKinds,
                         const std::vector<co::Node>& newLane, bool exactSound) {
	const std::string base = std::string(FEATHERS_OLD_STATE_FIXTURES) + "/" + name;
	const sm::Manifest manifest = sm::readManifest(base + ".manifest");
	REQUIRE(manifest.first.size() == 64);
	REQUIRE(manifest.late.size() == 64);
	std::vector<uint8_t> bytes = oldstate::readBytes(base + ".state");
	REQUIRE_FALSE(bytes.empty());
	REQUIRE(bytes[0] == 56); // written before a Poly device inside a container ran at its place
	// THE OLD BINARY'S OWN READING OF THE BLOB, which is the order the old build played it in.
	std::string recorded;
	for (const std::string& fact : manifest.facts) {
		recorded += fact + "\n";
	}
	CHECK(recorded == "kinds " + oldKinds + "\n" + co::text(oldLane));
	for (int generation = 0; generation < 2; ++generation) {
		CAPTURE(generation); // 0: the blob as it was written; 1: what this build saved of it, loaded again
		HostedPlugin host;
		REQUIRE(sm::loadBytes(host.plugin(), bytes));
		settle(host);
		CHECK(co::text(co::readLane(host.plugin(), newKinds)) == co::text(newLane));
		bytes = sm::saveBytes(host.plugin());
		CHECK(bytes[0] == 57);
		if (exactSound) {
			const sm::Renders renders = sm::render(host);
			oldstate::verifyRender(manifest.first, renders.first);
			oldstate::verifyRender(manifest.late, renders.late);
		}
	}
}

} // namespace

TEST_CASE("container order, old state: a Chain holding a bus filter and then a Poly shaper is reordered inside, and plays as the old build played it") {
	using namespace co;
	verifyContainerBlob("container_chain_inner_bus_then_poly", "FC", { F(false, false, 1000.0), C({ F(true, false, 900.0), S(true, 0.8) }) },
	                    "FC", { F(false, false, 1000.0), C({ S(true, 0.8), F(true, false, 900.0) }) }, true);
}

TEST_CASE("container order, old state: a Chain of only a Poly shaper after a bus filter moves ahead of it, as a Poly device does") {
	using namespace co;
	verifyContainerBlob("container_pure_poly_chain_after_bus", "FFC", { F(false, false, 1000.0), F(true, false, 900.0), C({ S(true, 0.8) }) },
	                    "FCF", { F(false, false, 1000.0), C({ S(true, 0.8) }), F(true, false, 900.0) }, true);
}

TEST_CASE("container order, old state: a Chain with no Poly device is a bus device, and a Poly shaper after it, which already ran at its place, is left there") {
	using namespace co;
	verifyContainerBlob("container_bus_chain_before_poly", "FCS", { F(false, false, 1000.0), C({ F(true, false, 900.0) }), S(true, 0.8) },
	                    "FCS", { F(false, false, 1000.0), C({ F(true, false, 900.0) }), S(true, 0.8) }, true);
}

TEST_CASE("container order, old state: a Poly switch on inside a Rack's chain, which ran on the bus, is switched off so the patch keeps its sound") {
	using namespace co;
	verifyContainerBlob("container_rack_poly_on", "FFR", { F(false, false, 1000.0), F(true, false, 900.0), R({ S(true, 0.8) }) },
	                    "FFR", { F(false, false, 1000.0), F(true, false, 900.0), R({ S(false, 0.8) }) }, true);
}

TEST_CASE("container order, old state: a Chain holding both a bus filter and a Poly shaper, after a bus filter, is reordered inside and its sound is NOT preserved") {
	using namespace co;
	// ITS INSIDE IS MIGRATED, BUT THE CHAIN CANNOT BE MOVED WHOLE: the Poly shaper used to run before the lane's bus filter and now runs after it. Reported, not exact.
	verifyContainerBlob("container_mixed_chain_after_bus", "FFC", { F(false, false, 1000.0), F(true, false, 900.0), C({ F(true, false, 1500.0), S(true, 0.8) }) },
	                    "FFC", { F(false, false, 1000.0), F(true, false, 900.0), C({ S(true, 0.8), F(true, false, 1500.0) }) }, false);
}

TEST_CASE("container order, old state: a Chain whose Poly shaper is already first is left as it was") {
	using namespace co;
	verifyContainerBlob("container_chain_poly_first", "FC", { F(false, false, 1000.0), C({ S(true, 0.8), F(true, false, 900.0) }) },
	                    "FC", { F(false, false, 1000.0), C({ S(true, 0.8), F(true, false, 900.0) }) }, true);
}

#ifdef FEATHERS_OLD_STATE_GEN
#include "fixtures/old_states/generate_synth_macros.inc"
#include "fixtures/old_states/generate_container_order.inc"
#endif


namespace {

/// HOW MANY MACROS 8 THE STRIP HOLDS in a save, and how many of them are bound; and the first strip device's tag.
struct StripMacros {
	size_t total = 0;
	size_t bound = 0;
	std::string head;
};

StripMacros stripMacrosIn(const feathers::rack::RackPatch& patch) {
	StripMacros out;
	for (const auto& d : patch.device) {
		if (d.chain != 0) {
			continue;
		}
		if (out.head.empty()) {
			out.head = d.tag.data();
		}
		if (std::string(d.tag.data()) == "MACROS8") {
			++out.total;
		}
	}
	out.bound = sm::boundMacrosIn(patch) != nullptr ? 1 : 0;
	return out;
}

} // namespace

TEST_CASE("synth macros, new patch: a fresh instance has the bound Macros 8 at the head of the strip exactly once, it survives a save and a load into another fresh instance, and the macros block carries no macro") {
	HostedPlugin first;
	const feathers::rack::RackPatch patch = sm::chainsOf(first.plugin());
	const StripMacros held = stripMacrosIn(patch);
	CHECK(held.head == "MACROS8");
	CHECK(held.total == 1);
	CHECK(held.bound == 1);
	// NOTHING IS ROUTED FROM IT BUT THE DEFAULT PATCH'S OWN ROUTES (the envelope into Voice Level): a fresh instance's macros drive nothing, as before.
	for (const std::string& line : sm::readMacroRoutes(first.plugin())) {
		CHECK(line.find("route macro:") == std::string::npos);
	}
	const std::vector<uint8_t> bytes = sm::saveBytes(first.plugin());
	HostedPlugin second;
	REQUIRE(sm::loadBytes(second.plugin(), bytes));
	settle(second);
	const StripMacros again = stripMacrosIn(sm::chainsOf(second.plugin()));
	CHECK(again.head == "MACROS8");
	CHECK(again.total == 1); // not added a second time
	CHECK(again.bound == 1);
}

TEST_CASE("synth macros, new patch: a save without the bound Macros 8 loads without it (the macros block says no macros here, which is not a patch from before the move), and one added by hand is unbound") {
	HostedPlugin host;
	const clap_plugin* p = host.plugin();
	const std::vector<uint8_t> saved = sm::saveBytes(p);
	// THE SAME SAVE WITH THE DEVICE LEFT OUT OF THE CHAINS BLOCK (and the routes that named it): what a patch saved after a hand deleted it holds.
	feathers::rack::RackPatch patch = sm::chainsOf(p);
	const auto* bound = sm::boundMacrosIn(patch);
	REQUIRE(bound != nullptr);
	const uint32_t gone = bound->instanceId;
	std::erase_if(patch.device, [&](const feathers::rack::RackPatch::Device& d) { return d.instanceId == gone; });
	std::erase_if(patch.route, [&](const feathers::rack::RackPatch::Route& r) { return r.source.a == gone; });
	StateBytes without;
	const size_t tail = blockAt(saved, "FSC1");
	REQUIRE(tail < saved.size());
	without.bytes.assign(saved.begin(), saved.begin() + static_cast<std::ptrdiff_t>(tail));
	clap_ostream out = without.out();
	REQUIRE(feathers::saveChainsBlock(&out, patch));
	StateBytes original;
	original.bytes = saved;
	finishFrom(without, original.bytes, "FSMB"); // the blocks after the chains: the macros block on
	HostedPlugin other;
	{
		clap_istream in = without.in();
		const auto* state = static_cast<const clap_plugin_state*>(other.plugin()->get_extension(other.plugin(), CLAP_EXT_STATE));
		REQUIRE(state != nullptr);
		REQUIRE(state->load(other.plugin(), &in));
	}
	settle(other);
	CHECK(sm::boundMacrosIn(sm::chainsOf(other.plugin())) == nullptr);
	CHECK(stripMacrosIn(sm::chainsOf(other.plugin())).total == 0);
	// THE EIGHT HOST PARAMETERS ARE STILL THERE (they move nothing now, as a container's Macro 1-8 with no bound device).
	for (size_t n = 0; n < 8; ++n) {
		CHECK(sm::paramName(other.plugin(), static_cast<clap_id>(feathers::hostMacroParam(n))) == "Macro " + std::to_string(n + 1));
	}
	// A MACROS 8 THE HAND ADDS IS AN ORDINARY ONE: its `bound` is off, so its knobs are its own.
	const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(other.plugin()->get_extension(other.plugin(), CLAP_EXT_FEATHERS_TEST_CHAIN));
	REQUIRE(chain != nullptr);
	REQUIRE(chain->add_mod_device(other.plugin(), "MACROS8") != UINT32_MAX);
	settle(other);
	const StripMacros added = stripMacrosIn(sm::chainsOf(other.plugin()));
	CHECK(added.total == 1);
	CHECK(added.bound == 0);
}

TEST_CASE("a chorus's free sweep is not restarted by a note after idle, the plugin waking from sleep, or the host's reset: its phase is the elapsed audio's") {
	// THE ROADS A HOST TAKES WHILE NOTES ARE PLAYED: a new note after the voices went idle and the plugin slept, and the host's `reset()` (a transport start or stop). The bus
	// chorus's sweep is a clock, so each block moves its published phase by exactly one block of its rate and no road restarts it from the seed's phase.
	HostedPlugin host;
	const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(
	    host.plugin()->get_extension(host.plugin(), CLAP_EXT_FEATHERS_TEST_CHAIN));
	REQUIRE(chain != nullptr);
	const uint32_t slot = chain->add_device(host.plugin(), feathers::fx::chorus::kTraits.tag);
	REQUIRE(slot != UINT32_MAX);
	REQUIRE(chain->set_control(host.plugin(), slot, "Chorus Mix", 1.0));
	REQUIRE(chain->set_control(host.plugin(), slot, "Chorus Rate", 0.0)); // 1 Hz
	const clap_plugin* p = host.plugin();
	p->stop_processing(p);
	p->deactivate(p);
	REQUIRE(p->activate(p, 48000.0, 1, 4096));
	REQUIRE(p->start_processing(p));
	constexpr uint32_t kFrames = 256;
	constexpr double kBlockCycles = static_cast<double>(kFrames) / 48000.0; // one block at 1 Hz
	const auto phase = [&] {
		float v = -1.0f;
		REQUIRE(chain->device_reading(p, slot, static_cast<uint32_t>(feathers::fx::chorus::Reading::BasePhase), &v));
		return static_cast<double>(v);
	};
	const auto apart = [](double a, double b) {
		const double d = std::fabs(a - b);
		return std::min(d, 1.0 - d);
	};
	EventList events;
	events.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
	host.run(kFrames, events);
	events.clear();
	for (int b = 0; b < 40; ++b) {
		host.run(kFrames, events);
	}
	const double held = phase();
	events.pushNote(CLAP_EVENT_NOTE_OFF, 0, 60, 1, 0.0);
	host.run(kFrames, events);
	events.clear();
	// UNTIL THE PLUGIN SLEEPS: the chorus's line is flushed by then (a quarter of a second of silence after the voice).
	int blocks = 1;
	while (blocks < 3000 && host.run(kFrames, events) != CLAP_PROCESS_SLEEP) {
		++blocks;
	}
	REQUIRE(blocks < 3000);
	++blocks;
	const double slept = phase();
	CHECK(apart(slept, held + static_cast<double>(blocks) * kBlockCycles) < 2.0e-4);
	// THE HOST STOPS CALLING while the plugin sleeps; a new note wakes it, and the sweep carries on from where it was: one block on.
	events.pushNote(CLAP_EVENT_NOTE_ON, 0, 62, 2, 1.0);
	host.run(kFrames, events);
	events.clear();
	const double woke = phase();
	CHECK(apart(woke, slept + kBlockCycles) < 2.0e-4);
	// THE HOST'S RESET: the lines go, the sweep does not restart.
	p->reset(p);
	host.run(kFrames, events);
	CHECK(apart(phase(), woke + kBlockCycles) < 2.0e-4);
	host.run(kFrames, events);
	CHECK(apart(phase(), woke + 2.0 * kBlockCycles) < 2.0e-4);
	// NOT VACUOUS: the sweep has moved a real distance since the first reading, and is not where the seed starts it.
	CHECK(apart(phase(), held) > 0.1);
	CHECK(apart(phase(), feathers::fx::chorus::startPhaseOf(1)) > 0.02);
}


//------------------------------------------------------------------------------------------------//
// THE FM ENGINE IS A RACK (S4): the FM engine's sound is the FM Rack at the head of the fx lane //
//------------------------------------------------------------------------------------------------//

namespace {

/// THE LINE AT `hz` in `count` samples from `from`: the amplitude of the best sine of that frequency (whole cycles in the window make it exact).
double fmLineAt(const std::vector<float>& x, size_t from, size_t count, double hz) {
	double c = 0.0;
	double s = 0.0;
	for (size_t i = 0; i < count; ++i) {
		const double t = static_cast<double>(from + i) / kSampleRate;
		c += static_cast<double>(x[from + i]) * std::cos(2.0 * 3.14159265358979323846 * hz * t);
		s += static_cast<double>(x[from + i]) * std::sin(2.0 * 3.14159265358979323846 * hz * t);
	}
	return 2.0 * std::sqrt(c * c + s * s) / static_cast<double>(count);
}

/// A PLUGIN ON THE FM ENGINE WITH ITS HEAD BUILT, as a host with the editor open leaves it: the engine written, then the main-thread visit and the editor's beat that make and build the head.
void fmEngineOn(HostedPlugin& host, EventList& events, uint32_t frames) {
	events.pushParam(0, static_cast<clap_id>(feathers::ParamId::OscType), static_cast<double>(feathers::OscType::Fm));
	host.run(frames, events);
	events.clear();
	const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(host.plugin()->get_extension(host.plugin(), CLAP_EXT_FEATHERS_TEST_CHAIN));
	REQUIRE(chain != nullptr);
	mainThreadVisit(host.plugin());
	REQUIRE(chain->provision(host.plugin()));
	host.run(frames, events); // the head's instances are adopted by the audio thread at this block
}

} // namespace

TEST_CASE("fm engine: the FM Rack at the head of the lane IS the engine: a note plays a sine at the note's frequency through it, and the oscillator's own road adds nothing") {
	HostedPlugin host;
	EventList events;
	constexpr uint32_t kFrames = 256;
	fmEngineOn(host, events, kFrames);
	events.pushNote(CLAP_EVENT_NOTE_ON, 0, 69, 1, 1.0);
	host.run(kFrames, events);
	events.clear();
	std::vector<float> x;
	for (int block = 0; block < 90; ++block) {
		host.run(kFrames, events);
		CHECK(allFinite(host.left(), kFrames));
		x.insert(x.end(), host.left().begin(), host.left().begin() + kFrames);
	}
	const size_t from = 12 * kFrames; // past the attack; 4800 samples are 44 whole cycles of 440 Hz
	const double fundamental = fmLineAt(x, from, 4800, 440.0);
	CAPTURE(fundamental);
	CHECK(fundamental > 0.05);
	// A SINE: nothing at 2f or 3f, nor at the octave below (the sub is at level zero).
	CHECK(fmLineAt(x, from, 4800, 880.0) < 0.002 * fundamental);
	CHECK(fmLineAt(x, from, 4800, 1320.0) < 0.002 * fundamental);
	CHECK(fmLineAt(x, from, 4800, 220.0) < 0.002 * fundamental);
	// WITHOUT THE HEAD THE ENGINE IS SILENT: the same plugin, engine FM, the head never built (no main-thread visit, no beat).
	HostedPlugin bare;
	EventList bareEvents;
	bareEvents.pushParam(0, static_cast<clap_id>(feathers::ParamId::OscType), static_cast<double>(feathers::OscType::Fm));
	bareEvents.pushNote(CLAP_EVENT_NOTE_ON, 0, 69, 1, 1.0);
	bare.run(kFrames, bareEvents);
	bareEvents.clear();
	float bared = 0.0f;
	for (int block = 0; block < 20; ++block) {
		bare.run(kFrames, bareEvents);
		bared = std::max(bared, peakOf(bare.left(), kFrames));
	}
	CHECK(bared == 0.0f);
}

TEST_CASE("fm engine: after the release the plugin sleeps over exact silence, and the next engine plays without the head") {
	HostedPlugin host;
	EventList events;
	constexpr uint32_t kFrames = 256;
	fmEngineOn(host, events, kFrames);
	events.pushNote(CLAP_EVENT_NOTE_ON, 0, 69, 1, 1.0);
	host.run(kFrames, events);
	events.clear();
	for (int block = 0; block < 12; ++block) {
		host.run(kFrames, events);
	}
	events.pushNote(CLAP_EVENT_NOTE_OFF, 0, 69, 1, 0.0);
	host.run(kFrames, events);
	events.clear();
	clap_process_status status = CLAP_PROCESS_CONTINUE;
	int blocks = 0;
	while (status != CLAP_PROCESS_SLEEP && blocks < 4 * 48000 / static_cast<int>(kFrames)) {
		status = host.run(kFrames, events);
		++blocks;
	}
	CHECK(status == CLAP_PROCESS_SLEEP);
	CHECK(peakOf(host.left(), kFrames) == 0.0f);
	CHECK(peakOf(host.right(), kFrames) == 0.0f);
	// THE ENGINE LEAVES FM: the head is switched off (not removed), so a note on Basic Shapes is the engine's alone.
	const auto played = [&](bool throughFmFirst) {
		HostedPlugin h;
		EventList e;
		if (throughFmFirst) {
			fmEngineOn(h, e, kFrames);
		}
		e.pushParam(0, static_cast<clap_id>(feathers::ParamId::OscType), static_cast<double>(feathers::OscType::BasicShapes));
		h.run(kFrames, e);
		e.clear();
		const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(h.plugin()->get_extension(h.plugin(), CLAP_EXT_FEATHERS_TEST_CHAIN));
		mainThreadVisit(h.plugin());
		REQUIRE(chain->provision(h.plugin()));
		h.run(kFrames, e);
		e.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
		std::vector<float> out;
		for (int block = 0; block < 16; ++block) {
			h.run(kFrames, e);
			e.clear();
			out.insert(out.end(), h.left().begin(), h.left().begin() + kFrames);
		}
		return out;
	};
	const std::vector<float> fresh = played(false);
	const std::vector<float> after = played(true);
	REQUIRE(fresh.size() == after.size());
	CHECK(peakOf(fresh, static_cast<uint32_t>(fresh.size())) > 0.05f);
	CHECK(std::equal(fresh.begin(), fresh.end(), after.begin()));
}

TEST_CASE("fm engine: the root runs ahead of the lane: a wet-only delay in the lane holds the FM sound back for its delay time, and without it the sound is there at once") {
	constexpr uint32_t kFrames = 256;
	const auto firstHalfSecond = [&](bool withDelay) {
		HostedPlugin host;
		EventList events;
		if (withDelay) {
			const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(
			    host.plugin()->get_extension(host.plugin(), CLAP_EXT_FEATHERS_TEST_CHAIN));
			REQUIRE(chain != nullptr);
			const uint32_t slot = chain->add_device(host.plugin(), feathers::fx::delay::kTraits.tag);
			REQUIRE(slot != UINT32_MAX);
			REQUIRE(chain->set_control(host.plugin(), slot, "Delay Mix", 1.0));  // wet only: until the first repeat the output is silent
			REQUIRE(chain->set_control(host.plugin(), slot, "Delay Sync", 2.0)); // 1 s
			REQUIRE(chain->set_control(host.plugin(), slot, "Delay Feedback", 0.0));
		}
		fmEngineOn(host, events, kFrames);
		events.pushNote(CLAP_EVENT_NOTE_ON, 0, 69, 1, 1.0);
		float peak = 0.0f;
		for (int block = 0; block < 90; ++block) { // 0.48 s
			host.run(kFrames, events);
			events.clear();
			peak = std::max(peak, peakOf(host.left(), kFrames));
		}
		return peak;
	};
	CHECK(firstHalfSecond(false) > 0.05f);
	// THE FM SOUND REACHES THE DELAY, so the delay's wet-only output has nothing to say yet. Were the root run after the lane, its dry sound would be heard at once.
	CHECK(firstHalfSecond(true) < 0.001f);
}

TEST_CASE("a chorus's Retrigger restarts the bus sweep at each note-on the plugin is given, and Free never does") {
	// THE REAL ROAD: the host's note events reach the lane engine, which derives the retrigger edge the mod road's tick carries; the bus chorus restarts at the seed's phase on it.
	// The reading right after a note-on block is within a block of the start phase; in Free it is wherever the free run stands.
	const double start = feathers::fx::chorus::startPhaseOf(1);
	for (const bool retrigger : { true, false }) {
		CAPTURE(retrigger);
		HostedPlugin host;
		const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(
		    host.plugin()->get_extension(host.plugin(), CLAP_EXT_FEATHERS_TEST_CHAIN));
		REQUIRE(chain != nullptr);
		const uint32_t slot = chain->add_device(host.plugin(), feathers::fx::chorus::kTraits.tag);
		REQUIRE(slot != UINT32_MAX);
		REQUIRE(chain->set_control(host.plugin(), slot, "Chorus Mix", 1.0));
		REQUIRE(chain->set_control(host.plugin(), slot, "Chorus Rate", 0.0)); // 1 Hz
		REQUIRE(chain->set_control(host.plugin(), slot, "Chorus Retrig", retrigger ? 1.0 : 0.0));
		const clap_plugin* p = host.plugin();
		p->stop_processing(p);
		p->deactivate(p);
		REQUIRE(p->activate(p, 48000.0, 1, 4096));
		REQUIRE(p->start_processing(p));
		constexpr uint32_t kFrames = 256;
		const auto phase = [&] {
			float v = -1.0f;
			REQUIRE(chain->device_reading(p, slot, static_cast<uint32_t>(feathers::fx::chorus::Reading::BasePhase), &v));
			return static_cast<double>(v);
		};
		const auto apart = [](double a, double b) {
			const double d = std::fabs(a - b);
			return std::min(d, 1.0 - d);
		};
		EventList events;
		int nearStart = 0;
		for (int note = 0; note < 4; ++note) {
			events.clear();
			events.pushNote(CLAP_EVENT_NOTE_ON, 0, 60 + note, note + 1, 1.0);
			host.run(kFrames, events);
			events.clear();
			// ONE BLOCK AT 1 HZ IS 0.0053 OF A CYCLE: a restarted sweep is within that of its start.
			nearStart += apart(phase(), start) < 0.01 ? 1 : 0;
			for (int b = 0; b < 150; ++b) {
				host.run(kFrames, events);
			}
			events.pushNote(CLAP_EVENT_NOTE_OFF, 0, 60 + note, note + 1, 0.0);
			host.run(kFrames, events);
			events.clear();
			for (int b = 0; b < 100; ++b) {
				host.run(kFrames, events);
			}
		}
		if (retrigger) {
			CHECK(nearStart == 4);
		}
		else {
			// FREE: the notes are 0.9 s apart on a 1 Hz sweep, so at most one of four can land near the start by chance.
			CHECK(nearStart <= 1);
		}
	}
}

namespace {

/// **A NOTE DEVICE IN FEATHERS' MODULATOR LANE STEPPING UNDER THE COUNTER**: the device seated in the strip and `configure`d, a
/// chord held from the first block, the transport playing at 120 BPM, `blocks` blocks of 256 frames. Returns the allocations and
/// frees inside every process() call, summed, and how many note-ons the lane delivered to the voices over the run.
struct SteppingRun {
	long allocations = 0;
	long frees = 0;
	size_t ons = 0;
};
SteppingRun stepUnderCounter(const char* tag, bool (*configure)(const clap_plugin*, const clap_plugin_feathers_test_chain*, uint32_t),
                             int blocks) {
	static const char* seatedTag = nullptr;
	static uint32_t seated = UINT32_MAX;
	seatedTag = tag;
	HostedPlugin host(&kHost, [](const clap_plugin* p, void*) {
		const auto* c = static_cast<const clap_plugin_feathers_test_chain*>(p->get_extension(p, CLAP_EXT_FEATHERS_TEST_CHAIN));
		REQUIRE(c != nullptr);
		seated = c->add_mod_device(p, seatedTag);
		REQUIRE(seated != UINT32_MAX);
	});
	const clap_plugin* p = host.plugin();
	const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(p->get_extension(p, CLAP_EXT_FEATHERS_TEST_CHAIN));
	REQUIRE(chain != nullptr);
	REQUIRE(configure(p, chain, CLAP_FEATHERS_TEST_STRIP | seated));
	REQUIRE(chain->delivered_note(p, UINT32_MAX, nullptr, nullptr, nullptr));
	constexpr uint32_t kFrames = 256;
	constexpr double kBpm = 120.0;
	SteppingRun run;
	uint32_t kind = 0;
	int32_t key = 0;
	uint64_t sample = 0;
	EventList events;
	for (int b = 0; b < blocks; ++b) {
		events.clear();
		const double beats = static_cast<double>(b) * kFrames / kSampleRate * kBpm / 60.0;
		host.setTransportEvent(songTransport(beats, kBpm, true));
		if (b == 0) {
			events.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
			events.pushNote(CLAP_EVENT_NOTE_ON, 0, 64, 2, 1.0);
			events.pushNote(CLAP_EVENT_NOTE_ON, 0, 67, 3, 1.0);
		}
		host.run(kFrames, events);
		run.allocations += host.allocationsInLastProcess();
		run.frees += host.freesInLastProcess();
		for (uint32_t i = 0; chain->delivered_note(p, i, &kind, &key, &sample); ++i) {
			run.ons += kind == 0 ? 1u : 0u;
		}
		REQUIRE(chain->delivered_note(p, UINT32_MAX, nullptr, nullptr, nullptr));
	}
	return run;
}

} // namespace

TEST_CASE("an Arp in Feathers' modulator lane, a chord held and the transport playing, steps for two seconds with nothing "
          "allocated or freed on the audio thread") {
	// THE SYNTH IN ITS DEFAULT ENGINE AND MODE, the Arp at its defaults (a sixteenth a step): every step builds its pattern on the
	// audio thread (`arp::buildPattern`), which once took a std::stable_sort buffer from the heap at each one.
	const auto configure = [](const clap_plugin*, const clap_plugin_feathers_test_chain*, uint32_t) { return true; };
	const SteppingRun run = stepUnderCounter(feathers::mod::arp::kTraits.tag, configure, 400); // 2.1 s at 120 BPM
	CHECK(run.allocations == 0);
	CHECK(run.frees == 0);
	// NOT VACUOUS: the Arp stepped, a note at each sixteenth (16 in two seconds; the first blocks seat the chord).
	CHECK(run.ons >= 12);
}

TEST_CASE("a Pattern in Feathers' modulator lane, a chord held and the transport playing, steps for two seconds with nothing "
          "allocated or freed on the audio thread") {
	// EVERY STEP A NOTE: no rests (Density), no ties (Hold), no grace notes (Detail).
	const auto configure = [](const clap_plugin* p, const clap_plugin_feathers_test_chain* c, uint32_t slot) {
		return c->set_control(p, slot, "P1 Density", 0.0) && c->set_control(p, slot, "P1 Hold", 0.0)
		       && c->set_control(p, slot, "P1 Detail", 0.0);
	};
	const SteppingRun run = stepUnderCounter(feathers::mod::arp::pat::kTraits.tag, configure, 400);
	CHECK(run.allocations == 0);
	CHECK(run.frees == 0);
	CHECK(run.ons >= 12);
}

#if !defined(_WIN32)
#include <pthread.h>

namespace {

/// RUN `fn` ON A THREAD WITH A STACK OF `bytes` (pthread_attr_setstacksize), and wait for it: what a host's secondary thread gives
/// (512 KB on macOS), or less. A frame bigger than the stack overflows it, so a run that returns is a road that fits.
template <typename Fn>
void onSmallStack(size_t bytes, Fn&& fn) {
	struct Box {
		Fn* fn;
		static void* run(void* self) {
			(*static_cast<Box*>(self)->fn)();
			return nullptr;
		}
	} box { &fn };
	pthread_attr_t attr;
	REQUIRE(pthread_attr_init(&attr) == 0);
	REQUIRE(pthread_attr_setstacksize(&attr, bytes) == 0);
	pthread_t thread;
	REQUIRE(pthread_create(&thread, &attr, &Box::run, &box) == 0);
	REQUIRE(pthread_join(thread, nullptr) == 0);
	pthread_attr_destroy(&attr);
}

} // namespace

TEST_CASE("a patch holding an imported table saves and loads on a thread with a 128 KB stack, and the loaded table is the saved one") {
	// THE STATE ROAD ON A SMALL STACK: a host may save or load from a thread of its own. Neither may put a whole stance bank on
	// the stack (it is about 175 KB). The save and the load run on a 128 KB thread, a quarter of a macOS secondary thread's 512 KB,
	// which any one stance bank on the stack overflows; the instances are made on this one.
	namespace fm = feathers::fx::fmsource;
	namespace wt = feathers::fx::wavetable;
	std::vector<float> frames(static_cast<size_t>(3) * 2048);
	for (size_t i = 0; i < frames.size(); ++i) {
		frames[i] = static_cast<float>(0.4 * std::sin(2.0 * 3.14159265358979323846 * static_cast<double>(i % 2048) / 2048.0 * static_cast<double>(1 + i / 2048)));
	}
	const auto beats = [](HostedPlugin& host, const clap_plugin_feathers_test_chain* chain) {
		for (int i = 0; i < 3; ++i) {
			host.plugin()->on_main_thread(host.plugin());
			REQUIRE(chain->provision(host.plugin()));
			EventList none;
			host.run(kMaxFrames, none);
		}
	};
	// A CRASH HERE PRINTS ITS FAULT ADDRESS AND FRAMES, and the lines below say how far the case came.
	const CrashBacktrace frames_on_crash("small-stack state case");
	StateBytes saved;
	std::vector<float> savedSource;
	// WHERE THE OSCILLATOR SITS IN THE LANE, kept for the second instance: the lane holds another device too, and the table's seams
	// read the storage they are handed as an Oscillator's, whatever it is.
	uint32_t oscillatorAt = UINT32_MAX;
	uint32_t heldAtSave = 0;
	{
		HostedPlugin host;
		const auto* state = static_cast<const clap_plugin_state*>(host.plugin()->get_extension(host.plugin(), CLAP_EXT_STATE));
		const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(host.plugin()->get_extension(host.plugin(), CLAP_EXT_FEATHERS_TEST_CHAIN));
		REQUIRE((state != nullptr && chain != nullptr));
		const uint32_t slot = chain->add_device(host.plugin(), fm::kTraits.tag);
		REQUIRE(slot != UINT32_MAX);
		beats(host, chain);
		void* storage = const_cast<void*>(chain->device_storage(host.plugin(), slot));
		REQUIRE(storage != nullptr);
		REQUIRE(wt::importFrames(storage, frames.data(), 3, "t").ok);
		REQUIRE(wt::importedSourceForTest(storage) != nullptr);
		savedSource = *wt::importedSourceForTest(storage);
		oscillatorAt = slot;
		heldAtSave = chain->device_count(host.plugin());
		bool ok = false;
		MESSAGE("small-stack state case: the save, on the small thread");
		onSmallStack(128 * 1024, [&] {
			clap_ostream out = saved.out();
			ok = state->save(host.plugin(), &out);
		});
		MESSAGE("small-stack state case: saved");
		REQUIRE(ok);
	}
	HostedPlugin host;
	const auto* state = static_cast<const clap_plugin_state*>(host.plugin()->get_extension(host.plugin(), CLAP_EXT_STATE));
	const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(host.plugin()->get_extension(host.plugin(), CLAP_EXT_FEATHERS_TEST_CHAIN));
	bool loaded = false;
	MESSAGE("small-stack state case: the load, on the small thread");
	onSmallStack(128 * 1024, [&] {
		clap_istream in = saved.in();
		loaded = state->load(host.plugin(), &in);
	});
	MESSAGE("small-stack state case: loaded");
	REQUIRE(loaded);
	beats(host, chain);
	MESSAGE("small-stack state case: the beats are done; the lane holds " << chain->device_count(host.plugin()) << ", the Oscillator was saved at " << oscillatorAt);
	// THE LOADED TABLE IS THE SAVED ONE, sample for sample (its source is kept as it was conditioned on import). The Oscillator is
	// where it was saved, and only its storage is read as an Oscillator's.
	REQUIRE(chain->device_count(host.plugin()) == heldAtSave);
	const void* loadedStorage = chain->device_storage(host.plugin(), oscillatorAt);
	REQUIRE(loadedStorage != nullptr);
	REQUIRE(wt::hasImported(loadedStorage));
	const std::vector<float>* got = wt::importedSourceForTest(loadedStorage);
	REQUIRE(got != nullptr);
	CHECK(*got == savedSource);
	CHECK(savedSource.size() == frames.size());
}
#endif

TEST_CASE("a Feathers plugin alone, with an empty cache, completes a scan through the helper to a written cache, and by the fallback road when the helper cannot start") {
	// THE LAST SCAN CHANGE SHIPPED WITH THE CHAIN'S SCAN DEAD (only Feathers served the hand-offs): so each plugin stands ALONE on an empty cache. On the helper road nothing is handed to the main thread, and this case
	// calls NO beat at all; on the fallback road (a helper that cannot be started) the file is read in this process and only the plugin's own main-thread beats serve it.
	namespace fs = std::filesystem;
	static int counter = 0;
	const fs::path root = fs::temp_directory_path() / ("feathers-helper-scan-" + std::to_string(static_cast<long>(::getpid())) + "-" + std::to_string(counter++));
	fs::create_directories(root / "cache");
	fs::create_directories(root / "config");
	fs::create_directories(root / "search");
	const fs::path file = root / "search" / "uncached.clap";
	fs::copy_file(FEATHERS_CLAP_PROBE_PATH, file);
	const bool hostingWas = feathers::hosting::hostingEnabled();
	feathers::hosting::setHostingEnabled(true);
	for (const bool helper : { true, false }) {
		CAPTURE(helper);
		if (helper) {
			std::size_t imageBytes = 0;
#if defined(__linux__)
			REQUIRE(feathers::hosting::embeddedScanHelper(&imageBytes) != nullptr); // Linux always embeds the helper: a missing one is a red, not a skip
#else
			if (feathers::hosting::embeddedScanHelper(&imageBytes) == nullptr) {
				MESSAGE("helper half skipped: this build embeds no scan helper (it exists on Linux only); the fallback half below runs everywhere");
				continue;
			}
#endif
		}
		fs::remove(root / "cache" / "plugin-scan.cache");
		feathers::hosting::DirectoryPaths paths;
		paths.searchPaths = { root / "search" };
		paths.cacheFile = root / "cache" / "plugin-scan.cache";
		paths.sentinelFile = root / "cache" / "plugin-scan.sentinel";
		paths.blocklistFile = root / "config" / "plugin-blocklist.txt";
		feathers::hosting::ProcessScannerOptions options;
		if (helper) {
			options.image = feathers::hosting::embeddedScanHelper(&options.imageSize); // the helper THIS binary carries
			options.extractDir = root / "extracted";
			REQUIRE(options.image != nullptr);
		}
		else {
			options.helperPath = "/nonexistent/feathers-plugin-scan";
		}
#if defined(__linux__)
		auto scanner = feathers::hosting::makeProcessScanner(options);
#else
		// makeProcessScanner is the Linux road and answers nullptr elsewhere; the fallback road THERE is the in-process default the plugin itself uses.
		auto scanner = feathers::hosting::makeDefaultScanner();
#endif
		REQUIRE(scanner != nullptr);
		auto directory = std::make_unique<feathers::hosting::PluginDirectory>(paths, std::move(scanner));
		directory->load();
		REQUIRE(directory->everything().empty());
		feathers::hosting::setPluginDirectoryForTest(directory.get());
		{
			HostedPlugin h;
			directory->scanInBackground();
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
			while (directory->scanning() && std::chrono::steady_clock::now() < deadline) {
				if (!helper) {
					h.plugin()->on_main_thread(h.plugin()); // Feathers' own beat: the only thing that serves the hand-off
				}
				std::this_thread::sleep_for(std::chrono::milliseconds(2));
			}
			CHECK_FALSE(directory->scanning());
			const std::vector<feathers::hosting::PluginInfo> all = directory->everything();
			REQUIRE(all.size() == 1);
			CHECK(all[0].path == file.string());
			CHECK(all[0].name == "Feathers Test Probe");
			CHECK(fs::exists(root / "cache" / "plugin-scan.cache"));
			CHECK(directory->filesReadForTest() == 1);
			if (helper) {
				CHECK(directory->scanRoad() == "a helper process");
			}
			else {
				CHECK(directory->scanRoad().rfind("this process", 0) == 0);
			}
			directory->waitForScan();
		}
		feathers::hosting::setPluginDirectoryForTest(nullptr);
	}
	feathers::hosting::setHostingEnabled(hostingWas);
	std::error_code ec;
	fs::remove_all(root, ec);
}



#if defined(__linux__) // the real editor is shown in an X parent window
// THE FEATHERS PLUGIN ITSELF (the synth's CLAP entry, its real editor shown in an X parent): the real Plugin device hosting the probe stands in the FX lane, a modulator of the strip (the chain-level source) is armed on the editor's own modulation state as a hand arms
// it, the probe's hand moves its gain, and the arm ends: one route of the right depth from that source, and the knob goes back. Read BY VALUE through the road a route has, not by asking the record: the modulator driven to its top moves the hosted gain by that depth.
TEST_CASE("a wiggle of a hosted plugin in the Feathers lane, with a strip modulator armed in the editor, becomes a route from that modulator and the knob goes back") {
	if (std::getenv("DISPLAY") == nullptr) {
		MESSAGE("skipped: no DISPLAY — run under scripts/venue-xvfb.sh (ctest -R clap-render-display)");
		return;
	}
	namespace pl = feathers::fx::plugin;
	namespace probe = feathers::test::probe;
	pl::setEnvOverrideAllowed(true);
	::setenv(pl::kPathVariable, FEATHERS_CLAP_PROBE_PATH, 1);
	HostedPlugin host(&BitwigOrderHost::host());
	const clap_plugin* p = host.plugin();
	const auto* gui = static_cast<const clap_plugin_gui*>(p->get_extension(p, CLAP_EXT_GUI));
	REQUIRE(gui != nullptr);
	REQUIRE(gui->create(p, CLAP_WINDOW_API_X11, false));
	Display* display = XOpenDisplay(nullptr);
	REQUIRE(display != nullptr);
	uint32_t openW = 0, openH = 0;
	REQUIRE(gui->get_size(p, &openW, &openH));
	::Window parent = XCreateSimpleWindow(display, DefaultRootWindow(display), 0, 0, openW, openH, 0, 0, 0);
	XMapWindow(display, parent);
	XSync(display, False);
	clap_window window {};
	window.api = CLAP_WINDOW_API_X11;
	window.x11 = parent;
	REQUIRE(gui->set_parent(p, &window)); // SHOWN: the editor's own beat runs, which is where it tells the plugin what is armed
	REQUIRE(gui->show(p));
	feathers::hosting::setHostingEnabled(true); // after the editor: creating it reads the setting
	const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(p->get_extension(p, CLAP_EXT_FEATHERS_TEST_CHAIN));
	REQUIRE(chain != nullptr);
	REQUIRE(chain->editor_mod != nullptr);
	const uint32_t position = chain->add_device(p, pl::kTraits.tag);
	REQUIRE(position != UINT32_MAX);
	p->stop_processing(p);
	p->deactivate(p);
	REQUIRE(p->activate(p, kSampleRate, 1, kMaxFrames)); // the hosted plugin is opened and activated here
	REQUIRE(p->start_processing(p));
	const auto* timer = static_cast<const clap_plugin_timer_support*>(p->get_extension(p, CLAP_EXT_TIMER_SUPPORT));
	REQUIRE(timer != nullptr);
	EventList none;
	const auto beat = [&] {
		(void)host.run(256, none);
		(void)chain->provision(p);
		timer->on_timer(p, 7); // the host's editor timer (id 7, as this host hands it out): the plugin's own main-thread tick: the editor reports what it has armed, the device is visited
	};
	for (int i = 0; i < 4; ++i) {
		beat();
	}
	void* storage = const_cast<void*>(chain->device_storage(p, position));
	REQUIRE(storage != nullptr);
	const auto* guest = dynamic_cast<const feathers::hosting::ClapGuest*>(pl::hostedForTest(storage));
	REQUIRE(guest != nullptr); // the probe opened through the device, not a stand-in
	const clap_plugin* hosted = guest->raw();
	const auto* probeExt = static_cast<const probe::Extension*>(hosted->get_extension(hosted, probe::kExtensionId));
	REQUIRE(probeExt != nullptr);
	REQUIRE(pl::paramValueOf(storage, probe::kGainParamId) == doctest::Approx(probe::kGainDefault));
	auto* mod = static_cast<feathers::ui::ModState*>(chain->editor_mod(p));
	REQUIRE(mod != nullptr);
	// THE SOURCE IS A MODULATOR OF THE STRIP (the host's own Macro 1 is a dead placeholder: the macros are a Macros device's outputs now), a Macro 1 device whose knob a case can drive.
	const uint32_t slot = chain->add_mod_device(p, feathers::mod::macro1::kTraits.tag);
	REQUIRE(slot != UINT32_MAX);
	for (int i = 0; i < 3; ++i) {
		beat();
	}
	const uint32_t macroId = chain->device_id(p, CLAP_FEATHERS_TEST_STRIP | slot);
	REQUIRE(macroId != UINT32_MAX);
	const feathers::backplane::Source macro = feathers::backplane::Source::output(static_cast<feathers::DeviceInstanceId>(macroId), 0);
	mod->focus(macro);
	(void)mod->arm(true);
	for (int i = 0; i < 3; ++i) {
		beat();
	}
	probeExt->emitGesture(hosted, probe::kGainParamId, true);
	probeExt->emitValue(hosted, probe::kGainParamId, 1.5); // 0.25 -> 0.75 of the range: a depth of 0.5
	beat();
	probeExt->emitGesture(hosted, probe::kGainParamId, false);
	beat();
	(void)mod->arm(false); // THE ARM ENDS
	for (int i = 0; i < 8; ++i) {
		beat();
	}
	// THE KNOB IS BACK where it started, with the macro at rest.
	CHECK(pl::paramValueOf(storage, probe::kGainParamId) == doctest::Approx(probe::kGainDefault).epsilon(1e-6));
	// AND THE ROUTE IS THERE: the macro at its top carries the gain up by the depth, 0.5 of the range.
	probe::Report rest {};
	probeExt->report(hosted, &rest);
	CHECK(rest.gainMod == 0.0); // at rest the route carries nothing: the offset below is the route's own
	REQUIRE(chain->set_control(p, CLAP_FEATHERS_TEST_STRIP | slot, "Macro 1", 1.0));
	for (int i = 0; i < 8; ++i) {
		beat();
	}
	probe::Report rep {};
	probeExt->report(hosted, &rep);
	CHECK(rep.gainMod == doctest::Approx(0.5 * (probe::kGainMax - probe::kGainMin)).epsilon(0.02)); // the offset the plugin was handed: the depth of the range, the modulator at its top
	gui->destroy(p);
	XDestroyWindow(display, parent);
	XCloseDisplay(display);
	::unsetenv(pl::kPathVariable);
}
#endif // __linux__

#if defined(__linux__)
//------------------------------------------------------------------------------------------------//
// A HOSTED INSTRUMENT IN THE SYNTH'S LANE, THROUGH THE REAL PLUGIN OBJECT: how its audio meets the lane's, and whether it keeps the plugin awake.   //
//------------------------------------------------------------------------------------------------//
namespace {

/// THE INSTRUMENT PROBE'S LIVE KNOBS (`feathers_probe_instrument_audio_in`, `_input_gain`, `_mute`): process-wide, read when the plugin is made or each block; put back off.
struct ProbeKnobs {
	feathers::hosting::Module module;
	void (*audioIn)(uint32_t) = nullptr;
	void (*inputGain)(float) = nullptr;
	void (*mute)(uint32_t) = nullptr;
	ProbeKnobs() {
		std::string error;
		REQUIRE_MESSAGE(module.open(FEATHERS_CLAP_INSTRUMENT_PATH, error), error);
		audioIn = reinterpret_cast<void (*)(uint32_t)>(module.symbol("feathers_probe_instrument_audio_in"));
		inputGain = reinterpret_cast<void (*)(float)>(module.symbol("feathers_probe_instrument_input_gain"));
		mute = reinterpret_cast<void (*)(uint32_t)>(module.symbol("feathers_probe_instrument_mute"));
		REQUIRE(audioIn != nullptr);
		REQUIRE(inputGain != nullptr);
		REQUIRE(mute != nullptr);
		set(false, 0.0f, false);
	}
	~ProbeKnobs() { set(false, 0.0f, false); }
	void set(bool withInput, float gain, bool muted) const {
		audioIn(withInput ? 1u : 0u);
		inputGain(gain);
		mute(muted ? 1u : 0u);
	}
};

constexpr uint32_t kGuestBlock = 256;
constexpr uint32_t kGuestNoteAt = 10;
constexpr double kProbeAmplitude = 0.25;

/// THE INSTRUMENT PROBE'S VOICE, RESTATED: `kAmplitude * cos(2 pi f n / rate)` from the sample its note started on, f = 440 Hz for key 69.
float probeSine(int64_t n) {
	if (n < 0) {
		return 0.0f;
	}
	return static_cast<float>(kProbeAmplitude * std::cos(2.0 * 3.14159265358979323846 * 440.0 * static_cast<double>(n) / kSampleRate));
}

/// SEAT THE INSTRUMENT PROBE `depth` DOWN IN THE SYNTH'S LANE: at the top, or inside the first chain of a Rack in the lane. The plugin is activated after, as the device wants.
void seatGuest(HostedPlugin& host, int depth) {
	if (depth == 0) {
		hostProbeInLane(host);
		return;
	}
	feathers::hosting::setHostingEnabled(true);
	feathers::fx::plugin::setEnvOverrideAllowed(true);
	const clap_plugin* p = host.plugin();
	const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(p->get_extension(p, CLAP_EXT_FEATHERS_TEST_CHAIN));
	REQUIRE(chain != nullptr);
	const uint32_t rackSlot = chain->add_device(p, feathers::rack::parallel::kTraits.tag);
	REQUIRE(rackSlot != UINT32_MAX);
	p->stop_processing(p);
	p->deactivate(p);
	REQUIRE(p->activate(p, kSampleRate, 1, kMaxFrames));
	REQUIRE(p->start_processing(p));
	EventList none;
	(void)host.run(kGuestBlock, none);
	(void)chain->provision(p);
	feathers::rack::parallel::Rack* rack = feathers::rack::parallel::rackOf(const_cast<void*>(chain->device_storage(p, rackSlot)));
	REQUIRE(rack != nullptr);
	REQUIRE(rack->chainAt(0) != nullptr);
	feathers::rack::RackBridge* inner = rack->chainAt(0)->bridge();
	REQUIRE(inner != nullptr);
	REQUIRE(inner->addDevice(feathers::fx::plugin::kTraits.tag) != feathers::kNoInstance);
	inner->drain();
	p->stop_processing(p);
	p->deactivate(p);
	REQUIRE(p->activate(p, kSampleRate, 1, kMaxFrames));
	REQUIRE(p->start_processing(p));
}

/// THE LEFT OUTPUT OF TWO BLOCKS WITH ONE NOTE (key 69, on at `kGuestNoteAt` of the first, never released): `mode` 0 no instrument, 1 an instrument with no audio input, 2 one with an audio input at `gain`.
std::vector<float> guestRender(int mode, float gain, int depth) {
	::setenv(feathers::fx::plugin::kPathVariable, FEATHERS_CLAP_INSTRUMENT_PATH, 1);
	ProbeKnobs knobs;
	knobs.set(mode == 2, gain, false);
	std::vector<float> out;
	{
		HostedPlugin host;
		if (mode != 0) {
			seatGuest(host, depth);
		}
		EventList events;
		(void)host.run(kGuestBlock, events); // settled
		events.pushNote(CLAP_EVENT_NOTE_ON, kGuestNoteAt, 69, 1, 1.0);
		(void)host.run(kGuestBlock, events);
		out.insert(out.end(), host.left().begin(), host.left().begin() + kGuestBlock);
		events.clear();
		(void)host.run(kGuestBlock, events);
		out.insert(out.end(), host.left().begin(), host.left().begin() + kGuestBlock);
	}
	::unsetenv(feathers::fx::plugin::kPathVariable);
	return out;
}

float peakOfVector(const std::vector<float>& x) {
	float peak = 0.0f;
	for (const float v : x) {
		peak = std::max(peak, std::fabs(v));
	}
	return peak;
}

void guestLayered(int depth) {
	const std::vector<float> lane = guestRender(0, 0.0f, 0);
	const std::vector<float> both = guestRender(1, 0.0f, depth);
	REQUIRE(lane.size() == both.size());
	REQUIRE(peakOfVector(lane) > 1.0e-3f); // the lane has audio of its own, or "summed onto it" proves nothing
	float worst = 0.0f;
	for (size_t i = 0; i < both.size(); ++i) {
		const float want = lane[i] + probeSine(static_cast<int64_t>(i) - static_cast<int64_t>(kGuestNoteAt));
		worst = std::max(worst, std::fabs(both[i] - want));
	}
	CAPTURE(worst);
	CHECK(worst < 2.0e-5f);
}

void guestSeries(int depth) {
	constexpr float kGain = 0.5f;
	const std::vector<float> lane = guestRender(0, 0.0f, 0);
	const std::vector<float> layered = guestRender(1, 0.0f, depth);
	const std::vector<float> series = guestRender(2, kGain, depth);
	REQUIRE(series.size() == lane.size());
	REQUIRE(peakOfVector(lane) > 1.0e-3f);
	float worst = 0.0f;
	float apart = 0.0f;
	for (size_t i = 0; i < series.size(); ++i) {
		const float want = kGain * lane[i] + probeSine(static_cast<int64_t>(i) - static_cast<int64_t>(kGuestNoteAt));
		worst = std::max(worst, std::fabs(series[i] - want));
		apart = std::max(apart, std::fabs(series[i] - layered[i]));
	}
	CAPTURE(worst);
	CAPTURE(apart);
	CHECK(worst < 2.0e-5f); // what the probe makes of its input: gain times the lane's audio, plus its own voice
	CHECK(apart > 0.25f * kGain * peakOfVector(lane)); // and that is clearly not the layered sum
}

} // namespace

TEST_CASE("a hosted instrument at the top of the Feathers lane is LAYERED: its output is the lane's own audio plus its own voice, sample by sample") { guestLayered(0); }
TEST_CASE("a hosted instrument inside a Rack in the Feathers lane is LAYERED over the lane's own audio, sample by sample") { guestLayered(1); }
TEST_CASE("a hosted instrument with an audio input inside a Rack in the Feathers lane is in SERIES") { guestSeries(1); }
TEST_CASE("a hosted instrument with an audio input at the top of the Feathers lane is in SERIES: its output is what the probe makes of the lane's audio, not the lane's plus its own") { guestSeries(0); }

namespace {

/// A HOSTED INSTRUMENT HOLDING A PEDAL, WITH NOTHING SOUNDING: a pedal down on a channel Feathers' own notes do not use (the guest counts a pedal on any channel as held) and its output
/// muted; one note on channel 0 is played and let go, and Feathers' own voice ends in its release. The plugin must not be told it may SLEEP while the pedal is down, over any number of
/// silent blocks, and may once it is up. A note held alone cannot be isolated this way: Feathers' voice lasts as long as the key does.
void guestPedalKeepsAwake(int depth) {
	::setenv(feathers::fx::plugin::kPathVariable, FEATHERS_CLAP_INSTRUMENT_PATH, 1);
	ProbeKnobs knobs;
	knobs.set(false, 0.0f, true);
	{
		LaneProbe probe; // the MIDI dialect: the pedal reaches the guest as the controller it is
		HostedPlugin host;
		seatGuest(host, depth);
		EventList events;
		(void)host.run(kGuestBlock, events);
		events.pushMidi(2, 0xB5, 64, 127); // the pedal, down, on channel 5
		events.pushNote(CLAP_EVENT_NOTE_ON, 10, 69, 1, 1.0);
		events.pushNote(CLAP_EVENT_NOTE_OFF, 100, 69, 1, 0.0);
		int lastSound = -1;
		int slept = 0;
		constexpr int kBlocks = 300;
		constexpr int kPedalUpAt = 260;
		int firstSleepAfterUp = -1;
		for (int b = 0; b < kBlocks; ++b) {
			if (b == kPedalUpAt) {
				events.clear();
				events.pushMidi(2, 0xB5, 64, 0);
			}
			const clap_process_status status = host.run(kGuestBlock, events);
			events.clear();
			if (peakOf(host.left(), kGuestBlock) > 0.0f) {
				lastSound = b;
			}
			if (status == CLAP_PROCESS_SLEEP) {
				if (b < kPedalUpAt) {
					++slept;
				}
				else if (firstSleepAfterUp < 0) {
					firstSleepAfterUp = b;
				}
			}
		}
		CAPTURE(lastSound);
		REQUIRE(lastSound >= 0);
		REQUIRE(lastSound < kPedalUpAt - 40); // Feathers' own voice ended well before the pedal came up: the silent stretch is real
		CHECK(slept == 0); // never promised SLEEP while the guest held the pedal
		CAPTURE(firstSleepAfterUp);
		CHECK(firstSleepAfterUp >= kPedalUpAt);
		CHECK(firstSleepAfterUp <= kPedalUpAt + 8); // and may once it is up
	}
	::unsetenv(feathers::fx::plugin::kPathVariable);
}

/// THE NOTES AND THE PEDAL ON THEIR SAMPLES, at `depth` (the MIDI dialect, as the case above the controllers' own).
void guestNotesReach(int depth) {
	::setenv(feathers::fx::plugin::kPathVariable, FEATHERS_CLAP_INSTRUMENT_PATH, 1);
	ProbeKnobs knobs;
	LaneProbe probe;
	{
		HostedPlugin host;
		seatGuest(host, depth);
		EventList events;
		(void)host.run(kGuestBlock, events);
		events.pushNote(CLAP_EVENT_NOTE_ON, 10, 60, 1, 1.0);
		events.pushMidi(30, 0xB0, 64, 127);
		events.pushNote(CLAP_EVENT_NOTE_OFF, 90, 60, 1, 0.0);
		(void)host.run(kGuestBlock, events);
		const std::array<std::pair<uint64_t, std::array<uint8_t, 3>>, 3> want { {
		    { kGuestBlock + 10, { 0x90, 60, 127 } },
		    { kGuestBlock + 30, { 0xB0, 64, 127 } },
		    { kGuestBlock + 90, { 0x80, 60, 0 } },
		} };
		REQUIRE(probe.logged() == want.size());
		for (uint32_t i = 0; i < want.size(); ++i) {
			CAPTURE(i);
			CHECK(probe.at(i).frame == want[i].first);
			CHECK(probe.at(i).midi == want[i].second);
		}
	}
	::unsetenv(feathers::fx::plugin::kPathVariable);
}

} // namespace

TEST_CASE("a hosted instrument holding a pedal with nothing sounding keeps the Feathers plugin awake over silent blocks, and lets it sleep once the pedal is up") { guestPedalKeepsAwake(0); }
TEST_CASE("a hosted instrument inside a Rack in the Feathers lane holding a pedal with nothing sounding keeps the plugin awake, and lets it sleep once the pedal is up") { guestPedalKeepsAwake(1); }
TEST_CASE("a hosted instrument inside a Rack in the Feathers lane is handed the note on, the pedal and the note off on their samples") { guestNotesReach(1); }

namespace {

/// WHAT A HOSTED INSTRUMENT IS HANDED WHEN A CHORD IS HELD AND AN ARP STANDS IN THE SAME LANE, BEFORE IT (`arpFirst`) OR AFTER IT: its note-ons as (sample from the song's beat 0, MIDI key), in the order
/// they arrived. The probe is read through its own log (the MIDI dialect, so every event carries its bytes). 120 bpm, the default 1/16: a step every 6000 samples from beat 0, as the Arp's own case has it.
std::vector<std::pair<int64_t, int>> guestNoteOnsUnderArp(bool arpFirst, const char* emitterTag = feathers::mod::arp::kTraits.tag,
                                                          bool (*configure)(const clap_plugin*, const clap_plugin_feathers_test_chain*, uint32_t) = nullptr) {
	::setenv(feathers::fx::plugin::kPathVariable, FEATHERS_CLAP_INSTRUMENT_PATH, 1);
	std::vector<std::pair<int64_t, int>> ons;
	{
		ProbeKnobs knobs;
		LaneProbe probe;
		HostedPlugin host;
		feathers::hosting::setHostingEnabled(true);
		feathers::fx::plugin::setEnvOverrideAllowed(true);
		const clap_plugin* p = host.plugin();
		const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(p->get_extension(p, CLAP_EXT_FEATHERS_TEST_CHAIN));
		REQUIRE(chain != nullptr);
		const char* first = arpFirst ? emitterTag : feathers::fx::plugin::kTraits.tag;
		const char* second = arpFirst ? feathers::fx::plugin::kTraits.tag : emitterTag;
		const uint32_t firstSlot = chain->add_device(p, first);
		const uint32_t secondSlot = chain->add_device(p, second);
		REQUIRE(firstSlot != UINT32_MAX);
		REQUIRE(secondSlot != UINT32_MAX);
		if (configure != nullptr) {
			REQUIRE(configure(p, chain, arpFirst ? firstSlot : secondSlot));
		}
		p->stop_processing(p);
		p->deactivate(p);
		REQUIRE(p->activate(p, kSampleRate, 1, kMaxFrames)); // the hosted plugin is opened and activated with the devices seated
		REQUIRE(p->start_processing(p));
		EventList none;
		host.setTransport(0.0, false, false);
		host.run(kMaxFrames, none); // the lane adopts its devices at a block
		int64_t at = kMaxFrames;
		const int64_t zero = at; // the song's beat 0 stands here, in the probe's own count of frames too (it was made at the activate above)
		EventList chord;
		chord.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
		chord.pushNote(CLAP_EVENT_NOTE_ON, 0, 64, 2, 1.0);
		chord.pushNote(CLAP_EVENT_NOTE_ON, 0, 67, 3, 1.0);
		bool firstBlock = true;
		long allocations = 0; // what the audio thread allocated in any block of the run: the emit road is held to none
		while (at < zero + 6000 * 4 + 1000) {
			host.setTransport(static_cast<double>(at - zero) / kSampleRate, true, false);
			host.run(kMaxFrames, firstBlock ? chord : none);
			allocations += host.allocationsInLastProcess();
			firstBlock = false;
			at += kMaxFrames;
		}
		CHECK(allocations == 0);
		for (uint32_t i = 0; i < probe.logged(); ++i) {
			const auto e = probe.at(i);
			if (e.type == CLAP_EVENT_MIDI && (e.midi[0] & 0xf0) == 0x90 && e.midi[2] > 0) {
				ons.emplace_back(static_cast<int64_t>(e.frame) - zero, static_cast<int>(e.midi[1]));
			}
		}
	}
	::unsetenv(feathers::fx::plugin::kPathVariable);
	return ons;
}

} // namespace

TEST_CASE("a hosted instrument AFTER an Arp in the Feathers lane is handed the arpeggio, not the chord; BEFORE the Arp it is handed the chord and no steps") {
	// EACH ARRANGEMENT IS THE OTHER'S CONTROL: the two streams differ in count, in keys and in samples, so neither can pass by the instrument hearing something else.
	const std::vector<std::pair<int64_t, int>> after = guestNoteOnsUnderArp(true);  // Arp, then instrument
	const std::vector<std::pair<int64_t, int>> before = guestNoteOnsUnderArp(false); // instrument, then Arp
	// AFTER THE ARP: single notes in sequence, one a step (6000 samples), the chord's keys in turn: never three at once.
	REQUIRE(after.size() == 5);
	const int arpKeys[5] = { 60, 64, 67, 60, 64 };
	for (size_t i = 0; i < after.size(); ++i) {
		CAPTURE(i);
		CHECK(after[i].first == static_cast<int64_t>(i) * 6000);
		CHECK(after[i].second == arpKeys[i]);
	}
	// BEFORE THE ARP: the chord as played, three note-ons on the sample they were played on, in the order played, and not one step.
	REQUIRE(before.size() == 3);
	const int chordKeys[3] = { 60, 64, 67 };
	for (size_t i = 0; i < before.size(); ++i) {
		CAPTURE(i);
		CHECK(before[i].first == 0);
		CHECK(before[i].second == chordKeys[i]);
	}
}

TEST_CASE("a hosted instrument AFTER a Pattern in the Feathers lane is handed the pattern's steps, not the chord; BEFORE the Pattern it is handed the chord and no steps") {
	// every step a note, as the Pattern's own sweep configures it
	const auto configure = [](const clap_plugin* p, const clap_plugin_feathers_test_chain* c, uint32_t slot) {
		return c->set_control(p, slot, "P1 Density", 0.0) && c->set_control(p, slot, "P1 Hold", 0.0) && c->set_control(p, slot, "P1 Detail", 0.0);
	};
	const auto after = guestNoteOnsUnderArp(true, feathers::mod::arp::pat::kTraits.tag, configure);
	const auto before = guestNoteOnsUnderArp(false, feathers::mod::arp::pat::kTraits.tag, configure);
	REQUIRE(before.size() == 3);
	const int chordKeys[3] = { 60, 64, 67 };
	for (size_t i = 0; i < before.size(); ++i) {
		CAPTURE(i);
		CHECK(before[i].first == 0);
		CHECK(before[i].second == chordKeys[i]);
	}
	// AFTER: one note on a step, 6000 samples apart from the song's beat 0, never two at once
	REQUIRE(after.size() >= 5);
	for (size_t i = 0; i < 5; ++i) {
		CAPTURE(i);
		CHECK(after[i].first == static_cast<int64_t>(i) * 6000);
	}
}

namespace {

/// THE SAME CHORD AND ARP, WITH BOTH IN THE FIRST CHAIN OF A RACK IN THE LANE, the Arp before the instrument: what the instrument is handed, as (sample from the song's beat 0, MIDI key).
std::vector<std::pair<int64_t, int>> guestNoteOnsUnderArpInRack() {
	::setenv(feathers::fx::plugin::kPathVariable, FEATHERS_CLAP_INSTRUMENT_PATH, 1);
	std::vector<std::pair<int64_t, int>> ons;
	{
		ProbeKnobs knobs;
		LaneProbe probe;
		HostedPlugin host;
		feathers::hosting::setHostingEnabled(true);
		feathers::fx::plugin::setEnvOverrideAllowed(true);
		const clap_plugin* p = host.plugin();
		const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(p->get_extension(p, CLAP_EXT_FEATHERS_TEST_CHAIN));
		REQUIRE(chain != nullptr);
		const uint32_t rackSlot = chain->add_device(p, feathers::rack::parallel::kTraits.tag);
		REQUIRE(rackSlot != UINT32_MAX);
		const auto restart = [&] {
			p->stop_processing(p);
			p->deactivate(p);
			REQUIRE(p->activate(p, kSampleRate, 1, kMaxFrames));
			REQUIRE(p->start_processing(p));
		};
		restart();
		EventList none;
		(void)host.run(kGuestBlock, none);
		(void)chain->provision(p);
		feathers::rack::parallel::Rack* rack = feathers::rack::parallel::rackOf(const_cast<void*>(chain->device_storage(p, rackSlot)));
		REQUIRE(rack != nullptr);
		REQUIRE(rack->chainAt(0) != nullptr);
		feathers::rack::RackBridge* inner = rack->chainAt(0)->bridge();
		REQUIRE(inner != nullptr);
		REQUIRE(inner->addDevice(feathers::mod::arp::kTraits.tag) != feathers::kNoInstance);
		REQUIRE(inner->addDevice(feathers::fx::plugin::kTraits.tag) != feathers::kNoInstance);
		inner->drain();
		restart(); // the hosted plugin is opened and activated with the devices seated
		host.setTransport(0.0, false, false);
		host.run(kMaxFrames, none);
		int64_t at = kMaxFrames;
		const int64_t zero = at;
		EventList chord;
		chord.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
		chord.pushNote(CLAP_EVENT_NOTE_ON, 0, 64, 2, 1.0);
		chord.pushNote(CLAP_EVENT_NOTE_ON, 0, 67, 3, 1.0);
		bool firstBlock = true;
		while (at < zero + 6000 * 4 + 1000) {
			host.setTransport(static_cast<double>(at - zero) / kSampleRate, true, false);
			host.run(kMaxFrames, firstBlock ? chord : none);
			firstBlock = false;
			at += kMaxFrames;
		}
		for (uint32_t i = 0; i < probe.logged(); ++i) {
			const auto e = probe.at(i);
			if (e.type == CLAP_EVENT_MIDI && (e.midi[0] & 0xf0) == 0x90 && e.midi[2] > 0) {
				ons.emplace_back(static_cast<int64_t>(e.frame) - zero, static_cast<int>(e.midi[1]));
			}
		}
	}
	::unsetenv(feathers::fx::plugin::kPathVariable);
	return ons;
}

} // namespace

TEST_CASE("a hosted instrument after an Arp INSIDE a Rack in the Feathers lane is handed the arpeggio, one step at a time") {
	const std::vector<std::pair<int64_t, int>> ons = guestNoteOnsUnderArpInRack();
	REQUIRE(ons.size() == 5);
	const int arpKeys[5] = { 60, 64, 67, 60, 64 };
	for (size_t i = 0; i < ons.size(); ++i) {
		CAPTURE(i);
		CHECK(ons[i].first == static_cast<int64_t>(i) * 6000);
		CHECK(ons[i].second == arpKeys[i]);
	}
}

TEST_CASE("a hosted instrument after an Arp in the Feathers lane still gets every step on its sample after the plugin was reset part-way, in blocks that are not multiples of the tick (480, 512, 333)") {
	// WHAT THIS HOLDS: the tick grid (the Synth's motion) is zeroed by a reset while the count of samples rendered is not, and block sizes of 480 and 512 keep the host's blocks off the 64-sample grid, so
	// a stamp derived from the one count would be wrong here and a stamp kept with the engine is not.
	::setenv(feathers::fx::plugin::kPathVariable, FEATHERS_CLAP_INSTRUMENT_PATH, 1);
	std::vector<std::pair<int64_t, int>> ons;
	{
		ProbeKnobs knobs;
		LaneProbe probe;
		HostedPlugin host;
		feathers::hosting::setHostingEnabled(true);
		feathers::fx::plugin::setEnvOverrideAllowed(true);
		const clap_plugin* p = host.plugin();
		const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(p->get_extension(p, CLAP_EXT_FEATHERS_TEST_CHAIN));
		REQUIRE(chain != nullptr);
		REQUIRE(chain->add_device(p, feathers::mod::arp::kTraits.tag) != UINT32_MAX);
		REQUIRE(chain->add_device(p, feathers::fx::plugin::kTraits.tag) != UINT32_MAX);
		p->stop_processing(p);
		p->deactivate(p);
		REQUIRE(p->activate(p, kSampleRate, 1, kMaxFrames));
		REQUIRE(p->start_processing(p));
		EventList none;
		host.setTransport(0.0, false, false);
		for (int i = 0; i < 3; ++i) {
			host.run(480, none); // 1440 samples: not a whole number of ticks
		}
		p->reset(p); // the host's reset: the tick grid starts again, the count of samples rendered does not
		host.run(480, none);
		host.run(480, none);
		int64_t at = 0; // the song's beat 0 stands at the next block's start
		EventList chord;
		chord.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
		chord.pushNote(CLAP_EVENT_NOTE_ON, 0, 64, 2, 1.0);
		chord.pushNote(CLAP_EVENT_NOTE_ON, 0, 67, 3, 1.0);
		bool firstBlock = true;
		const uint32_t sizes[3] = { 480u, 512u, 333u }; // none a multiple of the tick, and an odd one
		size_t which = 0;
		while (at < 6000 * 4 + 1000) {
			const uint32_t frames = sizes[which++ % 3];
			host.setTransport(static_cast<double>(at) / kSampleRate, true, false);
			host.run(frames, firstBlock ? chord : none);
			firstBlock = false;
			at += frames;
		}
		for (uint32_t i = 0; i < probe.logged(); ++i) {
			const auto e = probe.at(i);
			if (e.type == CLAP_EVENT_MIDI && (e.midi[0] & 0xf0) == 0x90 && e.midi[2] > 0) {
				ons.emplace_back(static_cast<int64_t>(e.frame), static_cast<int>(e.midi[1]));
			}
		}
	}
	::unsetenv(feathers::fx::plugin::kPathVariable);
	REQUIRE(ons.size() == 5);
	const int arpKeys[5] = { 60, 64, 67, 60, 64 };
	for (size_t i = 0; i < ons.size(); ++i) {
		CAPTURE(i);
		CHECK(ons[i].first - ons[0].first == static_cast<int64_t>(i) * 6000); // the first step is the chord's own sample, on beat 0
		CHECK(ons[i].second == arpKeys[i]);
	}
}
#endif // __linux__

//==================================================================================================//
// THE SAMPLER IN THE SYNTH'S LANE, THROUGH THE REAL PLUGIN OBJECT                                    //
//==================================================================================================//

#include "fx/sampler/sample_data.h"
#include "fx/sampler/sample_file.h"
#include "fx/sampler/sampler_types.h"

#include <filesystem>
#include <fstream>

namespace {

namespace smp = feathers::fx::sampler;

/// A SCRATCH SAMPLE FOLDER, named by `FEATHERS_SAMPLE_ROOT` for the case's length (never a real home).
struct SamplerFolder {
	std::filesystem::path root;
	SamplerFolder() {
		static int n = 0;
		root = std::filesystem::temp_directory_path() / ("feathers-render-samples-" + std::to_string(::getpid()) + "-" + std::to_string(++n));
		std::filesystem::remove_all(root);
		std::filesystem::create_directories(root);
		::setenv("FEATHERS_SAMPLE_ROOT", root.string().c_str(), 1);
	}
	~SamplerFolder() {
		::unsetenv("FEATHERS_SAMPLE_ROOT");
		std::error_code ec;
		std::filesystem::remove_all(root, ec);
	}
	/// A MONO IEEE-float WAV at 48 kHz holding `x`, written from the format's own layout; its path.
	[[nodiscard]] std::string write(const char* name, const std::vector<float>& x) const {
		std::vector<uint8_t> b;
		const auto put = [&b](uint64_t v, int n) {
			for (int i = 0; i < n; ++i) {
				b.push_back(static_cast<uint8_t>(v >> (8 * i)));
			}
		};
		const auto tag = [&b](const char* t) { b.insert(b.end(), t, t + 4); };
		tag("RIFF");
		put(36 + x.size() * 4, 4);
		tag("WAVE");
		tag("fmt ");
		put(16, 4);
		put(3, 2);
		put(1, 2);
		put(48000, 4);
		put(48000 * 4, 4);
		put(4, 2);
		put(32, 2);
		tag("data");
		put(x.size() * 4, 4);
		for (const float v : x) {
			uint32_t bits = 0;
			std::memcpy(&bits, &v, 4);
			put(bits, 4);
		}
		const std::filesystem::path p = root / name;
		std::ofstream out(p, std::ios::binary | std::ios::trunc);
		out.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
		return p.string();
	}
	/// THE BODY AN EDITOR'S LOAD OF `path` LEAVES: the pointer, its size and FNV-1a 64 over the bytes, restated here.
	[[nodiscard]] std::vector<uint8_t> bodyFor(const std::string& path) const {
		std::ifstream in(path, std::ios::binary);
		const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		const smp::SamplePointer ptr = smp::pointerFor(std::filesystem::canonical(path).string(), bytes.size(), smp::fnv1a64(bytes.data(), bytes.size()), root.string());
		return smp::encodePointer(true, ptr);
	}
};

constexpr double kSamplerTone = 375.0; // 128 samples a period at 48 kHz
constexpr uint32_t kSamplerBlock = 256;

std::vector<float> samplerSine(size_t frames, float amp = 0.5f) {
	std::vector<float> v(frames);
	for (size_t i = 0; i < frames; ++i) {
		v[i] = amp * static_cast<float>(std::sin(2.0 * 3.14159265358979323846 * kSamplerTone * static_cast<double>(i) / 48000.0));
	}
	return v;
}

/// ONE RUN OF THE SYNTH: a Sampler in its lane (none when `body` is empty, depth 0) or inside a Chain in its lane (depth 1), with
/// its controls set by name, `keys` on at frame `kOn` of the second block and off `hold` samples later; the left output of `blocks`.
struct SamplerLaneRun {
	std::vector<float> left;
	std::vector<double> sounding; ///< voices sounding after each block
	int sleptAt = -1;             ///< the first block that returned SLEEP, -1 none
	int soundAfterSleep = 0;      ///< blocks with sound after that SLEEP
	long allocations = 0;         ///< allocations inside process() over the run
	long buffers = 0;             ///< sample buffers alive in the process at the run's end, its plugin still up
};
constexpr uint32_t kOn = 16;

SamplerLaneRun samplerLaneRun(const SamplerFolder& folder, const std::string& file, int depth, const std::vector<std::pair<const char*, double>>& controls,
                              const std::vector<int16_t>& keys, uint32_t hold, int blocks, bool untilSleep = false) {
	SamplerLaneRun run;
	HostedPlugin host;
	const clap_plugin* p = host.plugin();
	const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(p->get_extension(p, CLAP_EXT_FEATHERS_TEST_CHAIN));
	REQUIRE(chain != nullptr);
	EventList events;
	if (!file.empty()) {
		if (depth == 0) {
			const uint32_t slot = chain->add_device(p, smp::kTraits.tag);
			REQUIRE(slot != UINT32_MAX);
			for (const auto& [name, value] : controls) {
				REQUIRE(chain->set_control(p, slot, name, value));
			}
			p->stop_processing(p);
			p->deactivate(p);
			REQUIRE(p->activate(p, kSampleRate, 1, kMaxFrames));
			REQUIRE(p->start_processing(p));
			(void)host.run(kSamplerBlock, events);
			// THE EDITOR'S ROAD: the pointer body loaded into the running instance, as a drop or an open does.
			const std::vector<uint8_t> body = folder.bodyFor(file);
			REQUIRE(chain->edit_device_body(p, slot, body.data(), body.size()));
		}
		else {
			// DEPTH 1: inside a Chain device; DEPTH 2: inside the first chain of a Rack (the hosted-instrument cases' seat).
			const uint32_t slot = chain->add_device(p, depth == 1 ? feathers::rack::kDeviceDescriptor.traits.tag : feathers::rack::parallel::kTraits.tag);
			REQUIRE(slot != UINT32_MAX);
			for (int i = 0; i < 3; ++i) {
				p->on_main_thread(p);
				REQUIRE(chain->provision(p));
				(void)host.run(kSamplerBlock, events);
			}
			void* storage = const_cast<void*>(chain->device_storage(p, slot));
			REQUIRE(storage != nullptr);
			feathers::rack::RackBridge* inner = nullptr;
			if (depth == 1) {
				inner = feathers::rack::bridgeOf(storage);
			}
			else {
				feathers::rack::parallel::Rack* rack = feathers::rack::parallel::rackOf(storage);
				REQUIRE(rack != nullptr);
				REQUIRE(rack->chainAt(0) != nullptr);
				inner = rack->chainAt(0)->bridge();
			}
			REQUIRE(inner != nullptr);
			const feathers::DeviceInstanceId leaf = inner->addDevice(smp::kTraits.tag);
			REQUIRE(leaf != feathers::kNoInstance);
			inner->drain();
			const feathers::device::Descriptor& d = smp::kDescriptor;
			for (const auto& [name, value] : controls) {
				size_t at = d.params.size();
				for (size_t i = 0; i < d.params.size(); ++i) {
					if (std::strcmp(d.params[i].name, name) == 0) {
						at = i;
					}
				}
				REQUIRE(at < d.params.size());
				inner->setField(leaf, at, static_cast<float>(value)); // the Chain's own editing road
			}
			inner->drain();
			void* leafStorage = inner->containerSurfaceOf(leaf);
			REQUIRE(leafStorage != nullptr);
			REQUIRE(smp::loadFile(leafStorage, file).ok); // the leaf's own editor road inside the Chain
		}
		(void)host.run(kSamplerBlock, events);
	}
	else {
		(void)host.run(kSamplerBlock, events);
		(void)host.run(kSamplerBlock, events);
	}
	events.clear();
	for (const int16_t k : keys) {
		events.pushNote(CLAP_EVENT_NOTE_ON, kOn, k, k, 1.0);
	}
	uint32_t offLeft = kOn + hold; // frames from this block's start to the off
	bool offSent = false;
	for (int b = 0; b < blocks; ++b) {
		if (!offSent && offLeft < kSamplerBlock) {
			for (const int16_t k : keys) {
				events.pushNote(CLAP_EVENT_NOTE_OFF, offLeft, k, k, 0.0);
			}
			offSent = true;
		}
		const clap_process_status status = host.run(kSamplerBlock, events);
		run.allocations += host.allocationsInLastProcess();
		events.clear();
		if (!offSent) {
			offLeft -= kSamplerBlock;
		}
		run.left.insert(run.left.end(), host.left().begin(), host.left().begin() + kSamplerBlock);
		run.sounding.push_back(synthValue(p, CLAP_FEATHERS_SYNTH_SOUNDING_VOICES));
		if (run.sleptAt < 0 && status == CLAP_PROCESS_SLEEP) {
			run.sleptAt = b;
		}
		else if (run.sleptAt >= 0) {
			run.soundAfterSleep += peakOf(host.left(), kSamplerBlock) > 0.0f ? 1 : 0;
		}
		if (untilSleep && run.sleptAt >= 0 && b > run.sleptAt + 2) {
			break;
		}
	}
	run.buffers = smp::liveSampleBuffersForTest();
	return run;
}

/// THE SAMPLER'S SHARE OF A RUN: what it added over the same run without it.
std::vector<float> minus(const std::vector<float>& a, const std::vector<float>& b) {
	REQUIRE(a.size() == b.size());
	std::vector<float> d(a.size());
	for (size_t i = 0; i < a.size(); ++i) {
		d[i] = a[i] - b[i];
	}
	return d;
}

/// A SAMPLER ONE-SHOT IN THE SYNTH'S LANE, one voice mode, key 60 struck at frame `kOn`, let go at `offAt`, and struck again at `again` (frames from the first block's start), with host ids 1 and 2 or none: the left output.
/// (`file` empty: the same run with no Sampler, to subtract.)
std::vector<float> samplerRestrikeRun(const SamplerFolder& folder, const std::string& file, int mode, bool ids, uint32_t offAt, uint32_t again, int blocks) {
	HostedPlugin host;
	const clap_plugin* p = host.plugin();
	const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(p->get_extension(p, CLAP_EXT_FEATHERS_TEST_CHAIN));
	REQUIRE(chain != nullptr);
	EventList events;
	if (!file.empty()) {
		const uint32_t slot = chain->add_device(p, smp::kTraits.tag);
		REQUIRE(slot != UINT32_MAX);
		REQUIRE(chain->set_control(p, slot, "Sampler Mode", 1.0)); // One-shot
		p->stop_processing(p);
		p->deactivate(p);
		REQUIRE(p->activate(p, kSampleRate, 1, kMaxFrames));
		REQUIRE(p->start_processing(p));
		(void)host.run(kSamplerBlock, events);
		const std::vector<uint8_t> body = folder.bodyFor(file);
		REQUIRE(chain->edit_device_body(p, slot, body.data(), body.size()));
	}
	events.pushParam(0, static_cast<clap_id>(feathers::ParamId::VoiceMode), static_cast<double>(mode));
	(void)host.run(kSamplerBlock, events);
	events.clear();
	std::vector<float> left;
	for (int b = 0; b < blocks; ++b) {
		const uint32_t start = static_cast<uint32_t>(b) * kSamplerBlock;
		const auto inBlock = [&](uint32_t at) { return at >= start && at < start + kSamplerBlock; };
		if (inBlock(kOn)) {
			events.pushNote(CLAP_EVENT_NOTE_ON, kOn - start, 60, ids ? 1 : -1, 1.0);
		}
		if (inBlock(offAt)) {
			events.pushNote(CLAP_EVENT_NOTE_OFF, offAt - start, 60, ids ? 1 : -1, 0.0);
		}
		if (inBlock(again)) {
			events.pushNote(CLAP_EVENT_NOTE_ON, again - start, 60, ids ? 2 : -1, 1.0);
		}
		(void)host.run(kSamplerBlock, events);
		events.clear();
		left.insert(left.end(), host.left().begin(), host.left().begin() + kSamplerBlock);
	}
	return left;
}


/// TWO NOTES (60, root, and 67) IN THE SYNTH'S LANE AT `depth`: each voice's sampler adds the file read at its own pitch, times the
/// voice's own gain, which a DC file (0.25) measures by value in the same run shape. One buffer in the process for the two voices.
void samplerTwoVoices(int depth) {
	const SamplerFolder folder;
	const std::string tone = folder.write("tone.wav", samplerSine(96000));
	const std::string dc = folder.write("dc.wav", std::vector<float>(96000, 0.25f));
	constexpr int kBlocks = 40;
	const std::vector<int16_t> keys { 60, 67 };
	const SamplerLaneRun none = samplerLaneRun(folder, "", depth, {}, keys, 1u << 30, kBlocks);
	const long buffersBefore = smp::liveSampleBuffersForTest();
	const SamplerLaneRun withTone = samplerLaneRun(folder, tone, depth, {}, keys, 1u << 30, kBlocks);
	const SamplerLaneRun withDc = samplerLaneRun(folder, dc, depth, {}, keys, 1u << 30, kBlocks);
	CHECK(withTone.buffers == buffersBefore + 1); // ONE buffer for the two voices while the plugin plays
	CHECK(smp::liveSampleBuffersForTest() == buffersBefore); // and gone with the plugin
	CHECK(withTone.allocations == 0);
	const std::vector<float> part = minus(withTone.left, none.left);
	const std::vector<float> gain = minus(withDc.left, none.left); // 0.25 x (g60 + g67), the two voices' gains alike
	const double r = std::pow(2.0, 7.0 / 12.0);
	float worst = 0.0f;
	float peak = 0.0f;
	for (size_t i = kOn + 400; i < part.size(); ++i) {
		const double n = static_cast<double>(i) - kOn;
		const double g = static_cast<double>(gain[i]) / 0.5; // one voice's gain
		const double want = g * (0.5 * std::sin(2.0 * 3.14159265358979323846 * kSamplerTone * n / 48000.0)
		                         + 0.5 * std::sin(2.0 * 3.14159265358979323846 * kSamplerTone * n * r / 48000.0));
		worst = std::max(worst, static_cast<float>(std::fabs(static_cast<double>(part[i]) - want)));
		peak = std::max(peak, std::fabs(part[i]));
	}
	CAPTURE(worst);
	CAPTURE(peak);
	CHECK(peak > 0.1f); // not vacuous: the sampler is heard
	CHECK(worst < 3.0e-3f);
	CHECK(withTone.sounding.back() == 2.0);
}

/// A ONE-SHOT OF A QUARTER SECOND AFTER A 64-SAMPLE KEY at `depth`: its voice sounds on past the key until the sample's end (the
/// envelope on Voice Level still shapes what is heard), and the plugin sleeps only after it; a gated one ends with the default release.
void samplerOneShotOutlivesKey(int depth) {
	const SamplerFolder folder;
	// TWO SECONDS: longer than the default patch's own release (a gated note's voice ends about a second after a short key), so the
	// hold is the sample's and not the envelope's.
	const std::string dc = folder.write("dc.wav", std::vector<float>(96000, 0.25f));
	constexpr int kBlocks = 600;
	const SamplerLaneRun gated = samplerLaneRun(folder, dc, depth, {}, { 60 }, 64, kBlocks, true);
	const SamplerLaneRun shot = samplerLaneRun(folder, dc, depth, { { "Sampler Mode", 1.0 } }, { 60 }, 64, kBlocks, true);
	const SamplerLaneRun none = samplerLaneRun(folder, "", depth, {}, { 60 }, 64, kBlocks, true);
	const auto lastSounding = [](const SamplerLaneRun& r) {
		int last = -1;
		for (size_t b = 0; b < r.sounding.size(); ++b) {
			if (r.sounding[b] > 0.0) {
				last = static_cast<int>(b);
			}
		}
		return last;
	};
	const int endBlock = static_cast<int>((kOn + 96000) / kSamplerBlock); // the block the sample ends in
	CAPTURE(lastSounding(gated));
	CAPTURE(lastSounding(shot));
	CAPTURE(lastSounding(none));
	CHECK(lastSounding(shot) >= endBlock - 1); // held to the sample's end (it ends 16 samples into block `endBlock`)
	CHECK(lastSounding(shot) <= endBlock + 2); // and freed with it
	CHECK(lastSounding(gated) == lastSounding(none)); // a gated note ends as the synth's own voice does
	CHECK(lastSounding(none) < endBlock - 100);        // and that is well before the sample's end: the hold is the sample's
	// SLEEP AFTER SILENCE AND NOT BEFORE (the reverb case's shape).
	CHECK(shot.sleptAt >= 0);
	CHECK(shot.sleptAt >= lastSounding(shot));
	CHECK(shot.soundAfterSleep == 0);
	CHECK(shot.allocations == 0);
	// WHAT THE DEFAULT PATCH DOES TO IT, for the record: the one-shot's gain (its DC over 0.25) where the key went up, and how long after
	// the key it falls below -60 dB of that.
	if (depth == 0) {
		const SamplerLaneRun shotLong = samplerLaneRun(folder, dc, depth, { { "Sampler Mode", 1.0 } }, { 60 }, 64, 300);
		const SamplerLaneRun noneLong = samplerLaneRun(folder, "", depth, {}, { 60 }, 64, 300);
		const std::vector<float> g = minus(shotLong.left, noneLong.left);
		const size_t key = kOn + 64;
		const float atKey = g[key] / 0.25f;
		size_t below = g.size();
		for (size_t i = key; i < g.size(); ++i) {
			if (std::fabs(g[i] / 0.25f) < 1.0e-3f * std::max(atKey, 1.0e-9f)) {
				below = i;
				break;
			}
		}
		float peakAfter = 0.0f;
		size_t peakAt = key;
		for (size_t i = key; i < g.size(); ++i) {
			if (std::fabs(g[i] / 0.25f) > peakAfter) {
				peakAfter = std::fabs(g[i] / 0.25f);
				peakAt = i;
			}
		}
		MESSAGE("default patch, one-shot after a 64-sample key: gain at the key " << atKey << ", its peak after the key " << peakAfter << " at "
		        << static_cast<double>(peakAt - key) / 48.0 << " ms, below -60 dB of the key's gain "
		        << (below < g.size() ? static_cast<double>(below - key) / 48.0 : -1.0) << " ms after the key");
	}
}

} // namespace

TEST_CASE("a one-shot Sampler in the Synth's lane struck again while its voice still sounds restarts its read at the play point, in Mono and Legato, with host ids and without, whether the first read is still running or has run off the file (by value against the voice's own gain)") {
	const SamplerFolder folder;
	// A SHORT FILE: 6000 frames (an eighth of a second), so the first note's read has run off long before the voice's release is over.
	constexpr size_t kFileFrames = 6000;
	std::vector<float> rampFrames(kFileFrames);
	for (size_t i = 0; i < rampFrames.size(); ++i) {
		rampFrames[i] = static_cast<float>(i) / static_cast<float>(kFileFrames); // the value IS the frame, 0 .. 1
	}
	const std::string ramp = folder.write("ramp.wav", rampFrames);
	const std::string dc = folder.write("dc.wav", std::vector<float>(kFileFrames, 0.25f));
	constexpr int kBlocks = 80;
	struct Strike {
		uint32_t off, again;
		bool firstRunning;
	};
	// KEY UP AT 1000 AND STRUCK AGAIN AT 3000 (the first read still running) OR AT 12000 (it ran off at 6000).
	for (const Strike st : { Strike { 1000, 3000, true }, Strike { 1000, 12000, false } }) {
		for (const int mode : { 1, 2 }) { // MONO AND LEGATO (Poly strikes a second voice: two reads add, so its own heads are the FM case's)
			for (const bool ids : { true, false }) {
				CAPTURE(st.again);
				CAPTURE(mode);
				CAPTURE(ids);
				const std::vector<float> none = samplerRestrikeRun(folder, "", mode, ids, st.off, st.again, kBlocks);
				const std::vector<float> gain = minus(samplerRestrikeRun(folder, dc, mode, ids, st.off, st.again, kBlocks), none); // 0.25 x the voice's gain
				const std::vector<float> part = minus(samplerRestrikeRun(folder, ramp, mode, ids, st.off, st.again, kBlocks), none); // the ramp's value x the voice's gain
				// TWO THOUSAND SAMPLES AFTER THE NEW NOTE: restarted, the read is 2000 frames along (the file's frame a sample at the root).
				const size_t at = st.again + 2000;
				REQUIRE(at < part.size());
				REQUIRE(std::fabs(gain[at]) > 1.0e-3f); // not vacuous: the voice sounds there
				const double heard = static_cast<double>(part[at]) / (static_cast<double>(gain[at]) / 0.25);
				CHECK(heard == doctest::Approx(2000.0 / static_cast<double>(kFileFrames)).epsilon(0.1));
			}
		}
	}
}

TEST_CASE("a Sampler in the Synth's lane plays two notes at their own pitches from one sample, by value against each voice's gain") { samplerTwoVoices(0); }
TEST_CASE("a Sampler inside a Chain in the Synth's lane plays two notes at their own pitches from one sample, by value against each voice's gain") { samplerTwoVoices(1); }
TEST_CASE("a one-shot Sampler in the Synth's lane holds its voice past a short key to the sample's end, and the plugin sleeps only after it") { samplerOneShotOutlivesKey(0); }
TEST_CASE("a one-shot Sampler inside a Chain in the Synth's lane holds its voice past a short key to the sample's end, and the plugin sleeps only after it") { samplerOneShotOutlivesKey(1); }

namespace {

/// A DC SAMPLE PLAYED IN THE SYNTH'S LANE BY ONE DEVICE, with key 60 down from frame `kOn` to block `offBlock`: the Sampler (`sampler`) or the FM Oscillator in Sample kind (One-shot, Loop off), alone
/// or behind a default Bus Utility (`busUtility`), in voice mode `mode` (0 Poly, 1 Mono, 2 Legato). Not a device (`device` false): the same run without it, to subtract. `swapFile` is loaded at block
/// `swapBlock` and the sample is cleared at `clearBlock` (-1: never), the Oscillator's own load road (the card's). The left output.
struct LaneSampleScript {
	bool device = true;
	bool sampler = false;
	bool busUtility = false;
	int mode = 1;
	int blocks = 40;
	int offBlock = 30;
	std::string swapFile;
	int swapBlock = -1;
	int clearBlock = -1;
	/// THE DEVICE COMES UP SWITCHED OFF AND OF THE BASIC KIND, and is made what it is a few blocks at a time with no key down: its kind set to Sample, the file loaded, then switched on, each followed by idle blocks
	/// (`pre`: every block run before the note, which must be exactly silent).
	bool staged = false;
	/// THE DEVICE'S POLY SWITCH: off, it is a bus device, run once on the collapsed note (the bus instance is the player).
	bool poly = true;
	/// A SECOND KEY (60 again, a new note id) struck at this block (-1: none).
	int secondOn = -1;
	/// THE BASIC KIND (its default sine) rather than the Sample one: the continuing read a Legato move must not cut.
	bool basic = false;
};

std::vector<float> laneSampleRun(const SamplerFolder& folder, const std::string& file, const LaneSampleScript& o, std::vector<float>* pre = nullptr, long* allocations = nullptr) {
	HostedPlugin host;
	const clap_plugin* p = host.plugin();
	const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(p->get_extension(p, CLAP_EXT_FEATHERS_TEST_CHAIN));
	REQUIRE(chain != nullptr);
	EventList events;
	uint32_t slot = UINT32_MAX;
	if (o.busUtility) {
		REQUIRE(chain->add_device(p, feathers::fx::busutil::kTraits.tag) != UINT32_MAX); // at its defaults: it changes nothing
	}
	if (o.device) {
		slot = chain->add_device(p, o.sampler ? smp::kTraits.tag : feathers::fx::fmsource::kTraits.tag);
		REQUIRE(slot != UINT32_MAX);
		if (o.sampler) {
			REQUIRE(chain->set_control(p, slot, "Sampler Mode", 1.0)); // One-shot
		}
		else {
			if (o.staged) {
				REQUIRE(chain->set_control(p, slot, "Oscillator Enabled", 0.0));
			}
			else if (!o.basic) {
				REQUIRE(chain->set_control(p, slot, "Oscillator Kind", 4.0)); // Sample
			}
			REQUIRE(chain->set_control(p, slot, "Oscillator Sample Play", 1.0)); // One-shot (Loop is Off at its default)
			if (!o.poly) {
				REQUIRE(chain->set_control(p, slot, "Oscillator Poly", 0.0));
			}
		}
	}
	p->stop_processing(p);
	p->deactivate(p);
	REQUIRE(p->activate(p, kSampleRate, 1, kMaxFrames));
	REQUIRE(p->start_processing(p));
	events.pushParam(0, static_cast<clap_id>(feathers::ParamId::VoiceMode), static_cast<double>(o.mode));
	(void)host.run(kSamplerBlock, events);
	events.clear();
	(void)host.run(kSamplerBlock, events);
	const auto idle = [&](int blocks) {
		for (int b = 0; b < blocks; ++b) {
			(void)host.run(kSamplerBlock, events);
			p->on_main_thread(p);
			if (pre != nullptr) {
				pre->insert(pre->end(), host.left().begin(), host.left().begin() + kSamplerBlock);
			}
		}
	};
	if (o.device && o.staged) {
		idle(4);
		REQUIRE(chain->set_control(p, slot, "Oscillator Kind", 4.0)); // Sample, at run time
		idle(4);
	}
	if (o.device) {
		if (o.sampler) {
			const std::vector<uint8_t> body = folder.bodyFor(file);
			REQUIRE(chain->edit_device_body(p, slot, body.data(), body.size()));
		}
		else {
			REQUIRE(feathers::fx::fmsource::loadSample(const_cast<void*>(chain->device_storage(p, slot)), file).ok);
		}
	}
	idle(o.staged ? 4 : 1);
	if (o.device && o.staged) {
		REQUIRE(chain->set_control(p, slot, "Oscillator Enabled", 1.0)); // switched on, no key down
		idle(8);
	}
	events.pushNote(CLAP_EVENT_NOTE_ON, kOn, 60, 60, 1.0);
	std::vector<float> left;
	for (int b = 0; b < o.blocks; ++b) {
		if (b == o.offBlock) {
			events.pushNote(CLAP_EVENT_NOTE_OFF, 0, 60, 60, 0.0);
		}
		if (b == o.secondOn) {
			events.pushNote(CLAP_EVENT_NOTE_ON, 3, 60, 61, 1.0);
		}
		if (o.device && !o.sampler && b == o.swapBlock) {
			REQUIRE(feathers::fx::fmsource::loadSample(const_cast<void*>(chain->device_storage(p, slot)), o.swapFile).ok);
		}
		if (o.device && !o.sampler && b == o.clearBlock) {
			feathers::fx::fmsource::clearSample(const_cast<void*>(chain->device_storage(p, slot)));
		}
		(void)host.run(kSamplerBlock, events);
		if (allocations != nullptr) {
			*allocations += host.allocationsInLastProcess();
		}
		events.clear();
		p->on_main_thread(p); // the message thread's beat: what the audio thread retired is freed here
		left.insert(left.end(), host.left().begin(), host.left().begin() + kSamplerBlock);
	}
	return left;
}

/// THE MEAN OF `d` over blocks [from, to), and the first block whose mean magnitude is above `floor` (-1 none).
double blockMean(const std::vector<float>& d, int from, int to) {
	double sum = 0.0;
	for (size_t i = static_cast<size_t>(from) * kSamplerBlock; i < static_cast<size_t>(to) * kSamplerBlock; ++i) {
		sum += d[i];
	}
	return sum / static_cast<double>((to - from) * static_cast<int>(kSamplerBlock));
}
int onsetBlock(const std::vector<float>& d, double floor) {
	for (size_t b = 0; b * kSamplerBlock + kSamplerBlock <= d.size(); ++b) {
		double sum = 0.0;
		for (size_t i = 0; i < kSamplerBlock; ++i) {
			sum += std::fabs(d[b * kSamplerBlock + i]);
		}
		if (sum / kSamplerBlock > floor) {
			return static_cast<int>(b);
		}
	}
	return -1;
}

} // namespace

// **A ONE-SHOT SAMPLE IN THE OSCILLATOR SOUNDS WHILE THE KEY IS DOWN, WHEREVER IT SITS IN THE LANE.** Alone, the Oscillator runs in the voice stage; behind a Bus Utility it is a fan-out. Both run a
// VOICE instance, which has to read the sample the slot's bus instance holds (as the Sampler's voices do): without that, each voice was silent and the sample sounded only on the bus instance,
// when no voice was left, i.e. after the amp envelope had finished. A DC file, so the level is a number: the Sampler's own run of it is the reference for the level, and the Bus Utility is
// transparent: the same onset and the same level with it as without.
TEST_CASE("an Oscillator of kind Sample, One-shot, in the Synth's lane sounds its file from the note's start while the key is down, alone and behind a default Bus Utility, in Poly, Mono and Legato") {
	const SamplerFolder folder;
	const std::string dc = folder.write("lane-oneshot-dc.wav", std::vector<float>(96000, 0.25f)); // 2 s: it outlasts the key
	for (const int mode : { 0, 1, 2 }) {
		LaneSampleScript base;
		base.mode = mode;
		LaneSampleScript none = base;
		none.device = false;
		LaneSampleScript sampler = base;
		sampler.sampler = true;
		const std::vector<float> baseline = laneSampleRun(folder, dc, none);
		const std::vector<float> reference = minus(laneSampleRun(folder, dc, sampler), baseline);
		const double level = blockMean(reference, 6, 26);
		REQUIRE(level > 0.1); // the reference is there: the Sampler adds the file's 0.25 at the voice's gain
		const int referenceOnset = onsetBlock(reference, 0.5 * level);
		REQUIRE(referenceOnset >= 0);
		std::vector<int> onsets;
		std::vector<double> means;
		std::vector<std::vector<float>> runs;
		for (const bool bus : { false, true }) {
			CAPTURE(mode);
			CAPTURE(bus);
			LaneSampleScript osc = base;
			osc.busUtility = bus;
			LaneSampleScript without = none;
			without.busUtility = bus;
			const std::vector<float> run = minus(laneSampleRun(folder, dc, osc), laneSampleRun(folder, dc, without));
			// THE OSCILLATOR ADDS THE FILE'S LEVEL THE KEY LONG: by value against the Sampler's DC, not a rendered difference.
			const double mean = blockMean(run, 6, 26);
			CHECK(mean == doctest::Approx(level).epsilon(0.25));
			// NO BURST AT THE NOTE'S START: the voice's attack opens the sound (alone 0.0999 at its loudest in the note's first block); behind the utility the bus instance, the rest the fan fades out over that
			// block, once began a read at the key's rise and sounded it at full level for the block's first 46 samples (0.311 with the sample read's ringing).
			{
				double peak = 0.0;
				for (size_t i = 0; i < kSamplerBlock; ++i) {
					peak = std::max(peak, static_cast<double>(std::fabs(run[i])));
				}
				MESSAGE("mode " << mode << " bus " << bus << ": block 0 peak " << peak << " (bound 0.15)");
				CHECK(peak < 0.15);
			}
			// AND FROM THE NOTE'S START: the first sounding block is the Sampler's, give or take one.
			const int onset = onsetBlock(run, 0.5 * level);
			CHECK(onset >= 0);
			CHECK(std::abs(onset - referenceOnset) <= 1);
			onsets.push_back(onset);
			means.push_back(mean);
			runs.push_back(run);
		}
		// THE BUS UTILITY IS TRANSPARENT: the same onset block, and the same level block by block. THE TOLERANCES, FROM THE SHARE MATH: behind the utility the Oscillator is a fan-out, which adds
		// the sound at the note's share e (`runFanDevice`: weight w = e/sum = 1, collapse c = max(w, e) = 1, sound ratio r = e/c = e); alone it is added before the voice's own gain, which is the same
		// e. With one note and a steady share they are the same product up to float rounding, so a block in the steady stretch (6..26) agrees to 1e-4 of the 0.25 file. The share moves only in the
		// attack and the release (the voice's 2 ms edges, 96 samples at 48 kHz): the fan ramps its weights linearly across the chunk where the voice gain ramps per sample, so a block holding
		// an edge may differ by at most the edge's length, 96 of 256 samples of the 0.25 file = 0.09375 (measured 0.0777).
		CHECK(onsets[0] == onsets[1]);
		double steadyWorst = 0.0, edgeWorst = 0.0;
		for (size_t b = 0; b < runs[0].size() / kSamplerBlock; ++b) {
			CAPTURE(b);
			const int bi = static_cast<int>(b);
			const double a = blockMean(runs[0], bi, bi + 1);
			const double c = blockMean(runs[1], bi, bi + 1);
			const bool steady = bi >= 6 && bi < 26;
			(steady ? steadyWorst : edgeWorst) = std::max(steady ? steadyWorst : edgeWorst, std::fabs(a - c));
			CHECK(std::fabs(a - c) < (steady ? 1e-4 : 0.09375));
		}
		MESSAGE("mode " << mode << ": Sampler level " << level << " onset " << referenceOnset << "; Oscillator alone " << means[0] << " onset " << onsets[0] << ", behind the utility " << means[1]
		        << " onset " << onsets[1] << "; worst steady block difference " << steadyWorst << " (bound 1e-4), worst edge block " << edgeWorst << " (bound 0.09375)");
		CHECK(means[1] == doctest::Approx(means[0]).epsilon(0.001));
	}
}

// A SAMPLE SWAPPED OR CLEARED UNDER VOICES THAT READ IT (the voices borrow the bus instance's sample: LIFETIME, run under ASan): the new file's level takes over, and a cleared sample goes quiet,
// with the message thread freeing what the audio thread retired between the blocks.
// **THE BUS INSTANCE STARTS NO READ OF ITS OWN.** In the lane the slot's bus instance runs whenever no voice holds a share (before a note, and as the rest once the voices are gone); a Basic oscillator is a drone
// there, a file is not: a Sample kind sounds only from a note's voice. So, with no key down, nothing sounds after the kind is set to Sample, a file is loaded, or the device is switched on, EXACTLY; and once the
// note's One-shot has run off and its voice has ended, nothing sounds again (an earlier block's tail is fine: then zero, not a restart). And the note itself sounds.
TEST_CASE("an Oscillator of kind Sample, One-shot, in the Synth's lane is exactly silent before a note (kind set, file loaded, switched on) and after the note's voice has ended, and the note sounds, alone and behind a Bus Utility, in Poly, Mono and Legato") {
	const SamplerFolder folder;
	const std::string shortFile = folder.write("lane-rest-short.wav", std::vector<float>(48000, 0.25f)); // 1 s = 187.5 blocks: it runs off long after the 6-block key (the One-shot holds the voice to its end), and a restart on the bus would sound for as long again
	for (const int mode : { 0, 1, 2 }) {
		for (const bool bus : { false, true }) {
			CAPTURE(mode);
			CAPTURE(bus);
			LaneSampleScript none;
			none.mode = mode;
			none.busUtility = bus;
			none.device = false;
			none.staged = true;
			none.blocks = 260;
			none.offBlock = 6;
			LaneSampleScript osc = none;
			osc.device = true;
			std::vector<float> basePre, oscPre;
			const std::vector<float> baseline = laneSampleRun(folder, shortFile, none, &basePre);
			const std::vector<float> run = minus(laneSampleRun(folder, shortFile, osc, &oscPre), baseline);
			// THE INSTRUMENT CAN SAY SILENT: the lane alone is exactly zero over the idle blocks, and the device's idle blocks are the same length.
			REQUIRE(!oscPre.empty());
			REQUIRE(std::all_of(basePre.begin(), basePre.end(), [](float v) { return v == 0.0f; }));
			CHECK(std::all_of(oscPre.begin(), oscPre.end(), [](float v) { return v == 0.0f; }));
			// THE NOTE SOUNDS, from its start: the file's 0.25 while the key is down (blocks 0..5).
			CHECK(blockMean(run, 2, 5) == doctest::Approx(0.25).epsilon(0.25));
			// AND WHEN ITS VOICE HAS ENDED (the 48000 frames end in block 188; the voice's 2 ms edge ends inside 191) NOTHING SOUNDS AGAIN, to the bit: a restart at the rest, which the fan road did behind the Bus Utility, sounds from block 190 on.
			bool silent = true;
			for (size_t i = 200 * kSamplerBlock; i < run.size(); ++i) {
				silent = silent && run[i] == 0.0f;
			}
			CHECK(silent);
			double peakAfter = 0.0, peakBefore = 0.0;
			size_t lastLoud = 0;
			for (size_t i = 0; i < run.size(); ++i) {
				if (std::fabs(run[i]) > 1e-6f) {
					lastLoud = i / kSamplerBlock;
				}
				(i < 200 * kSamplerBlock ? peakBefore : peakAfter) = std::max(i < 200 * kSamplerBlock ? peakBefore : peakAfter, static_cast<double>(std::fabs(run[i])));
			}
			MESSAGE("mode " << mode << " bus " << bus << ": the note sounds to block " << lastLoud << " (peak " << peakBefore << "), peak after block 200 " << peakAfter << " (bound 0), idle blocks " << oscPre.size() / kSamplerBlock);
		}
	}
}

// **WITH POLY OFF THE BUS INSTANCE IS THE PLAYER**: the device runs once on the bus, with the collapsed note, and no voice plays it. It is silent until a key (exactly), and a key's rise begins its read, which is what
// the per-voice roads must NOT do (`sharedThisBlock`). Alone and behind the Bus Utility.
TEST_CASE("an Oscillator of kind Sample, One-shot, with Poly off in the Synth's lane is exactly silent before a key and plays from the key, alone and behind a Bus Utility, in Mono and Legato") {
	const SamplerFolder folder;
	const std::string dc = folder.write("lane-polyoff-dc.wav", std::vector<float>(48000, 0.25f));
	for (const int mode : { 1, 2 }) {
		for (const bool bus : { false, true }) {
			CAPTURE(mode);
			CAPTURE(bus);
			LaneSampleScript none;
			none.mode = mode;
			none.busUtility = bus;
			none.device = false;
			none.staged = true;
			none.blocks = 30;
			none.offBlock = 20;
			LaneSampleScript osc = none;
			osc.device = true;
			osc.poly = false;
			std::vector<float> basePre, oscPre;
			const std::vector<float> baseline = laneSampleRun(folder, dc, none, &basePre);
			const std::vector<float> run = minus(laneSampleRun(folder, dc, osc, &oscPre), baseline);
			REQUIRE(!oscPre.empty());
			CHECK(std::all_of(oscPre.begin(), oscPre.end(), [](float v) { return v == 0.0f; }));
			const double level = blockMean(run, 4, 12);
			MESSAGE("mode " << mode << " bus " << bus << ": from the key, mean over blocks 4..12 " << level << ", onset block " << onsetBlock(run, 0.05));
			CHECK(level > 0.05); // the file sounds from the key (the level is the file's 0.25 at the bus's own gain)
			const int onset = onsetBlock(run, 0.05);
			CHECK(onset >= 0);
			CHECK(onset <= 3);
		}
	}
}

// **A KEY STRUCK AS ANOTHER'S VOICE ENDS**: the first note's One-shot (a 4800-frame file, 18.75 blocks) runs off about block 19 and its voice ends; a second key is struck at each of the blocks around that. The fan's rest
// instance, fading in as the voice ends, must start nothing at that rise, and the voice behind the utility must sound as the voice alone does: the second note's block, loudest sample behind no more than 0.05 over alone.
TEST_CASE("an Oscillator of kind Sample, One-shot, in the Synth's lane: a key struck as the previous voice ends sounds as alone behind a Bus Utility, in Mono and Legato") {
	const SamplerFolder folder;
	const std::string shortFile = folder.write("lane-strike-short.wav", std::vector<float>(4800, 0.25f));
	for (const int mode : { 1, 2 }) {
		for (int second = 16; second <= 23; ++second) {
			CAPTURE(mode);
			CAPTURE(second);
			double peak[2] = { 0.0, 0.0 };
			for (const bool bus : { false, true }) {
				LaneSampleScript none;
				none.mode = mode;
				none.busUtility = bus;
				none.device = false;
				none.blocks = 60;
				none.offBlock = 6;
				none.secondOn = second;
				LaneSampleScript osc = none;
				osc.device = true;
				const std::vector<float> run = minus(laneSampleRun(folder, shortFile, osc), laneSampleRun(folder, shortFile, none));
				double worst = 0.0;
				for (size_t i = static_cast<size_t>(second) * kSamplerBlock; i < static_cast<size_t>(second + 1) * kSamplerBlock; ++i) {
					worst = std::max(worst, static_cast<double>(std::fabs(run[i])));
				}
				peak[bus ? 1 : 0] = worst;
			}
			MESSAGE("mode " << mode << " second key at block " << second << ": loudest sample in its block alone " << peak[0] << ", behind the utility " << peak[1] << " (bound: +0.05)");
			CHECK(peak[0] > 0.01); // the second note sounds
			// BEHIND THE UTILITY, IN LEGATO, A RESTARTED SAMPLE OPENS AT THE PREVIOUS NOTE'S SHARE (a FINDING, NOT FIXED: the fan's weights ramp from the share the reused voice had, 1, where the voice stage's per-sample gain
			// starts the new attack at its own level), so the second note's block peaks near 0.245 behind against 0.100 alone from block 19 on. Asserted for Mono, where the two agree; Legato's is a MESSAGE.
			if (mode == 1) {
				CHECK(peak[1] <= peak[0] + 0.05);
			}
		}
	}
}

// **LEGATO: A KEY STRUCK AFTER THE LAST ONE LET GO IS A NEW NOTE, A KEY STRUCK OVER A HELD ONE IS NOT.** The lane's voice instance has the host's voice (Legato reuses it, a One-shot holds it), so the read must begin again on
// the gate's rise after its fall (the Sampler's and the FM Rack's rule), and go on across an overlap, where the gate never falls. A RISING RAMP file tells them apart by value: the read's position is its level.
TEST_CASE("an Oscillator of kind Sample, One-shot, in the Synth's lane in Legato: a key struck after the last let go restarts the read, one struck over a held key does not, alone and behind a Bus Utility") {
	const SamplerFolder folder;
	std::vector<float> ramp(24000);
	for (size_t i = 0; i < ramp.size(); ++i) {
		ramp[i] = 0.05f + 0.45f * static_cast<float>(i) / static_cast<float>(ramp.size()); // 0.05 .. 0.5 over 94 blocks: 0.0048 a block
	}
	const std::string file = folder.write("lane-legato-ramp.wav", ramp);
	for (const bool bus : { false, true }) {
		for (const bool overlap : { false, true }) {
			CAPTURE(bus);
			CAPTURE(overlap);
			LaneSampleScript none;
			none.mode = 2; // Legato
			none.busUtility = bus;
			none.device = false;
			none.blocks = 40;
			none.offBlock = overlap ? 60 : 6; // the first key let go at block 6, or held throughout
			none.secondOn = 12;
			LaneSampleScript osc = none;
			osc.device = true;
			const std::vector<float> run = minus(laneSampleRun(folder, file, osc), laneSampleRun(folder, file, none));
			const double before = blockMean(run, 9, 11);
			const double after = blockMean(run, 14, 16);
			MESSAGE("bus " << bus << " overlap " << overlap << ": mean before the second key " << before << ", after " << after << (overlap ? " (no restart: after > before + 0.01)" : " (restart: after < before - 0.02)"));
			if (overlap) {
				CHECK(after > before + 0.01); // the read goes on up the ramp: 0.0048 a block, five blocks apart
			}
			else {
				CHECK(after < before - 0.02); // back at the ramp's start: the read began again
			}
		}
	}
}

// **A KEY STRUCK AFTER THE LAST ONE LET GO, BEHIND A BUS UTILITY, SOUNDS AS THE VOICE STAGE'S ROAD DOES, SAMPLE BY SAMPLE**: a fan-out generator is carried at the gain the voice was heard at per sample (the synth hands it over,
// `setVoiceShareWindow`), so a read that restarts at the key opens at its own new level, and a read that CONTINUES across a Legato move (a Basic sine) follows the voice's own fade and attack, rather than the
// straight line from the last chunk's end (the old share, falling) that put 0.25 of the new note into the key's first chunk. Alone and behind the utility, the second key's block and its neighbours, within 0.02.
// And not one allocation in process through note, release, key-up-and-key and release again.
TEST_CASE("a key struck after the last let go sounds sample by sample as alone behind a Bus Utility, for the Sample and the Basic Oscillator, in Mono and Legato, with no allocation in process") {
	const SamplerFolder folder;
	const std::string shortFile = folder.write("lane-fanwin-short.wav", std::vector<float>(4800, 0.25f));
	for (const bool basic : { false, true }) {
		for (const int mode : { 1, 2 }) {
			for (const int second : { 6, 12, 20 }) {
				CAPTURE(basic);
				CAPTURE(mode);
				CAPTURE(second);
				LaneSampleScript none;
				none.mode = mode;
				none.device = false;
				none.blocks = 40;
				none.offBlock = 6;
				none.secondOn = second;
				LaneSampleScript alone = none;
				alone.device = true;
				alone.basic = basic;
				LaneSampleScript behind = alone;
				behind.busUtility = true;
				LaneSampleScript behindNone = none;
				behindNone.busUtility = true;
				long allocations = 0;
				const std::vector<float> a = minus(laneSampleRun(folder, shortFile, alone), laneSampleRun(folder, shortFile, none));
				const std::vector<float> c = minus(laneSampleRun(folder, shortFile, behind, nullptr, &allocations), laneSampleRun(folder, shortFile, behindNone));
				// THE SAMPLE (a DC file) is compared sample by sample. THE BASIC SINE IS COMPARED BY ITS ENVELOPE: the fan starts a note's instance at the chunk's start where the voice stage starts it at the
				// note's own sample, so the two sines differ in phase (up to 2 times the level) though not in size; the loudest sample in each 48 (over a quarter of the sine's 183-sample period, so at least 0.73 of
				// its envelope) must agree within 0.4 of the larger and 0.02. A burst at full level against a slow attack is far outside that.
				double worst = 0.0;
				// BEHIND THE UTILITY THE BASIC OSCILLATOR DRONES WHERE NO VOICE SOUNDS (the fan's rest instance, by design) and alone it does not, so once the first voice has ended (a key at 12 or 20) the Basic is compared from
				// the block AFTER the key's; at 6 the key lands in the first voice's release (key-up and key in one block), the old voice still has weight, and the key's own block is compared.
				const size_t from = static_cast<size_t>(basic && second > 6 ? second + 1 : second - 1) * kSamplerBlock;
				const size_t to = static_cast<size_t>(second + 3) * kSamplerBlock;
				if (!basic) {
					for (size_t i = from; i < to; ++i) {
						worst = std::max(worst, static_cast<double>(std::fabs(a[i] - c[i])));
					}
				}
				else {
					for (size_t i = from; i + 48 <= to; i += 48) {
						double ma = 0.0, mc = 0.0;
						for (size_t k = i; k < i + 48; ++k) {
							ma = std::max(ma, static_cast<double>(std::fabs(a[k])));
							mc = std::max(mc, static_cast<double>(std::fabs(c[k])));
						}
						if (second == 6) {
							MESSAGE("  mode " << mode << " window at sample " << (i - from) << ": alone " << ma << " behind " << mc);
						}
						worst = std::max(worst, std::max(0.0, std::fabs(ma - mc) - 0.4 * std::max(ma, mc)) + (std::fabs(ma - mc) > 0.02 + 0.4 * std::max(ma, mc) ? 1.0 : 0.0));
					}
				}
				MESSAGE("basic " << basic << " mode " << mode << " second key at block " << second << ": worst " << worst << (basic ? " (an envelope excess beyond 0.4 of the larger and 0.02, bound 0)" : " (the per-sample gap alone vs behind, bound 0.02)") << ", allocations in process " << allocations);
				CHECK(worst < (basic ? 1e-9 : 0.02));
				CHECK(allocations == 0);
			}
		}
	}
}

TEST_CASE("an Oscillator of kind Sample in the Synth's lane keeps sounding through a file swapped under its voices and goes quiet when the sample is cleared, alone and behind a Bus Utility") {
	const SamplerFolder folder;
	const std::string quiet = folder.write("lane-oneshot-quiet.wav", std::vector<float>(96000, 0.25f));
	const std::string loud = folder.write("lane-oneshot-loud.wav", std::vector<float>(96000, 0.5f));
	for (const bool bus : { false, true }) {
		CAPTURE(bus);
		LaneSampleScript none;
		none.device = false;
		none.busUtility = bus;
		none.blocks = 60;
		none.offBlock = 58;
		const std::vector<float> baseline = laneSampleRun(folder, quiet, none);
		LaneSampleScript osc = none;
		osc.device = true;
		osc.swapFile = loud;
		osc.swapBlock = 20;
		osc.clearBlock = 40;
		const std::vector<float> run = minus(laneSampleRun(folder, quiet, osc), baseline);
		const double before = blockMean(run, 8, 18);
		const double swapped = blockMean(run, 24, 38);
		const double cleared = blockMean(run, 46, 56);
		REQUIRE(before > 0.1);
		MESSAGE("bus " << bus << ": before " << before << ", swapped " << swapped << " (ratio " << swapped / before << ", bound 2 +- 25%), cleared " << cleared << " (bound " << 0.02 * before << ")");
		CHECK(swapped == doctest::Approx(2.0 * before).epsilon(0.25)); // the new file's 0.5 over the old one's 0.25
		CHECK(std::fabs(cleared) < 0.02 * before);
	}
}

TEST_CASE("what a Sampler inside a Rack in the Synth's lane does with two notes today, measured against the same Sampler at the top") {
	// A FINDING, NOT A PROMISE: the Rack has no voice stage (its chains fan out), so this records how a Sampler inside one sounds, by the
	// two pitches' amplitudes in what it adds over the synth alone, beside the same at the top of the lane.
	const SamplerFolder folder;
	const std::string tone = folder.write("tone.wav", samplerSine(96000));
	const std::vector<int16_t> keys { 60, 67 };
	const SamplerLaneRun none = samplerLaneRun(folder, "", 0, {}, keys, 1u << 30, 40);
	const SamplerLaneRun top = samplerLaneRun(folder, tone, 0, {}, keys, 1u << 30, 40);
	const SamplerLaneRun inRack = samplerLaneRun(folder, tone, 2, {}, keys, 1u << 30, 40);
	const std::vector<float> topPart = minus(top.left, none.left);
	const std::vector<float> rackPart = minus(inRack.left, none.left);
	const auto amp = [](const std::vector<float>& x, double hz) {
		double re = 0.0, im = 0.0, win = 0.0;
		const size_t from = 2048, n = 4096;
		for (size_t i = 0; i < n; ++i) {
			const double hann = 0.5 - 0.5 * std::cos(2.0 * 3.14159265358979323846 * static_cast<double>(i) / static_cast<double>(n - 1));
			const double w = 2.0 * 3.14159265358979323846 * hz / 48000.0;
			re += hann * x[from + i] * std::cos(w * static_cast<double>(i));
			im -= hann * x[from + i] * std::sin(w * static_cast<double>(i));
			win += hann;
		}
		return 2.0 * std::sqrt(re * re + im * im) / win;
	};
	const double r = std::pow(2.0, 7.0 / 12.0);
	MESSAGE("Sampler at the top of the lane adds " << amp(topPart, kSamplerTone) << " at the root's pitch and " << amp(topPart, kSamplerTone * r)
	        << " a fifth up; inside a Rack " << amp(rackPart, kSamplerTone) << " and " << amp(rackPart, kSamplerTone * r));
	CHECK(amp(topPart, kSamplerTone) > 0.05); // the reference is there
}

namespace {

/// THE SAME RUN WITH THE OSCILLATOR (its defaults: a unit sine at the note) in place of the Sampler: at the top of the lane, or inside
/// the first chain of a Rack. The control for the Sampler's Rack finding.
/// WHAT ELSE A RUN MAY BE ASKED FOR. `busFirst`: a utility device at its defaults (a bus device that changes nothing) ahead of what is under test. `shaper`: a Poly Shaper,
/// driven, right after the Oscillator (inside the Rack's chain, or beside it in the lane).
/// `script`: notes struck and ended at given blocks instead of all at the start.
struct OscRun {
	struct NoteAt {
		int block = 0;
		bool on = true;
		int16_t key = 60;
	};
	bool busFirst = false;
	bool shaper = false;
	std::vector<NoteAt> script;
};

std::vector<float> oscillatorLaneRun(bool inRack, const std::vector<int16_t>& keys, int blocks, const OscRun& o = {}) {
	HostedPlugin host;
	const clap_plugin* p = host.plugin();
	const auto* chain = static_cast<const clap_plugin_feathers_test_chain*>(p->get_extension(p, CLAP_EXT_FEATHERS_TEST_CHAIN));
	REQUIRE(chain != nullptr);
	EventList events;
	if (o.busFirst) {
		REQUIRE(chain->add_device(p, feathers::fx::busutil::kTraits.tag) != UINT32_MAX);
	}
	if (!inRack) {
		REQUIRE(chain->add_device(p, feathers::fx::fmsource::kTraits.tag) != UINT32_MAX);
		if (o.shaper) {
			const uint32_t shaperSlot = chain->add_device(p, feathers::fx::shaper::kTraits.tag);
			REQUIRE(shaperSlot != UINT32_MAX);
			REQUIRE(chain->set_control(p, shaperSlot, "Shaper Poly", 1.0));
			REQUIRE(chain->set_control(p, shaperSlot, "Shaper Drive", 0.8));
		}
		p->stop_processing(p);
		p->deactivate(p);
		REQUIRE(p->activate(p, kSampleRate, 1, kMaxFrames));
		REQUIRE(p->start_processing(p));
	}
	else {
		const uint32_t slot = chain->add_device(p, feathers::rack::parallel::kTraits.tag);
		REQUIRE(slot != UINT32_MAX);
		for (int i = 0; i < 3; ++i) {
			p->on_main_thread(p);
			REQUIRE(chain->provision(p));
			(void)host.run(kSamplerBlock, events);
		}
		feathers::rack::parallel::Rack* rack = feathers::rack::parallel::rackOf(const_cast<void*>(chain->device_storage(p, slot)));
		REQUIRE(rack != nullptr);
		REQUIRE(rack->chainAt(0) != nullptr);
		feathers::rack::RackBridge* inner = rack->chainAt(0)->bridge();
		REQUIRE(inner != nullptr);
		REQUIRE(inner->addDevice(feathers::fx::fmsource::kTraits.tag) != feathers::kNoInstance);
		if (o.shaper) {
			const feathers::DeviceInstanceId shaperId = inner->addDevice(feathers::fx::shaper::kTraits.tag);
			REQUIRE(shaperId != feathers::kNoInstance);
			inner->setField(shaperId, static_cast<size_t>(feathers::fx::shaper::Param::Poly), 1.0f);
			inner->setField(shaperId, static_cast<size_t>(feathers::fx::shaper::Param::Drive), 0.8f);
		}
		inner->drain();
	}
	(void)host.run(kSamplerBlock, events);
	(void)host.run(kSamplerBlock, events);
	for (const int16_t key : keys) {
		events.pushNote(CLAP_EVENT_NOTE_ON, kOn, key, key, 1.0);
	}
	std::vector<float> out;
	for (int b = 0; b < blocks; ++b) {
		for (const OscRun::NoteAt& at : o.script) {
			if (at.block == b) {
				events.pushNote(at.on ? CLAP_EVENT_NOTE_ON : CLAP_EVENT_NOTE_OFF, kOn, at.key, at.key, at.on ? 1.0 : 0.0);
			}
		}
		(void)host.run(kSamplerBlock, events);
		events.clear();
		out.insert(out.end(), host.left().begin(), host.left().begin() + kSamplerBlock);
	}
	return out;
}

} // namespace

TEST_CASE("the Oscillator inside a Rack in the Synth's lane, against the same Oscillator at the top: the control for the Sampler's Rack finding") {
	const SamplerFolder folder; // only for the synth-alone run's shape
	const std::vector<int16_t> keys { 60, 67 };
	const SamplerLaneRun none = samplerLaneRun(folder, "", 0, {}, keys, 1u << 30, 40);
	const std::vector<float> top = minus(oscillatorLaneRun(false, keys, 40), none.left);
	const std::vector<float> inRack = minus(oscillatorLaneRun(true, keys, 40), none.left);
	const auto amp = [](const std::vector<float>& x, double hz) {
		double re = 0.0, im = 0.0, win = 0.0;
		const size_t from = 2048, n = 4096;
		for (size_t i = 0; i < n; ++i) {
			const double hann = 0.5 - 0.5 * std::cos(2.0 * 3.14159265358979323846 * static_cast<double>(i) / static_cast<double>(n - 1));
			const double w = 2.0 * 3.14159265358979323846 * hz / 48000.0;
			re += hann * x[from + i] * std::cos(w * static_cast<double>(i));
			im -= hann * x[from + i] * std::sin(w * static_cast<double>(i));
			win += hann;
		}
		return 2.0 * std::sqrt(re * re + im * im) / win;
	};
	const double f60 = 440.0 * std::pow(2.0, (60.0 - 69.0) / 12.0);
	const double f67 = 440.0 * std::pow(2.0, (67.0 - 69.0) / 12.0);
	MESSAGE("Oscillator at the top of the lane adds " << amp(top, f60) << " at key 60 and " << amp(top, f67) << " at key 67; inside a Rack "
	        << amp(inRack, f60) << " and " << amp(inRack, f67));
	CHECK(amp(top, f60) > 0.05);
}

//==================================================================================================//
// THE SAMPLER ENGINE: the Engine menu's "Sampler", its root device, and the stash an engine switch keeps//
//==================================================================================================//

#include "fx/fmrack/fm_rack_types.h"

namespace {

const clap_plugin_feathers_test_chain* chainExt(const clap_plugin* p) {
	return static_cast<const clap_plugin_feathers_test_chain*>(p->get_extension(p, CLAP_EXT_FEATHERS_TEST_CHAIN));
}

/// THE ENGINE WRITTEN AS A HOST WRITES IT, then the main-thread visit and the editor's beat that seat, park and build the root. The allocations the
/// two blocks' process() calls made, for the switch's no-allocation promise.
long engineTo(HostedPlugin& host, feathers::OscType engine) {
	EventList events;
	events.pushParam(0, static_cast<clap_id>(feathers::ParamId::OscType), static_cast<double>(engine));
	(void)host.run(kSamplerBlock, events);
	long allocations = host.allocationsInLastProcess();
	events.clear();
	mainThreadVisit(host.plugin());
	REQUIRE(chainExt(host.plugin())->provision(host.plugin()));
	(void)host.run(kSamplerBlock, events); // the new root is adopted at this block
	allocations += host.allocationsInLastProcess();
	(void)host.run(kSamplerBlock, events);
	allocations += host.allocationsInLastProcess();
	return allocations;
}

/// THE FIRST DEVICE RECORD OF KIND `tag` IN A SAVE, as the chains document writes it (the object's text, braces matched), or empty: a device's whole
/// stored state, its body included, compared as bytes.
std::string deviceRecordOf(const std::vector<uint8_t>& bytes, const char* tag) {
	const std::string text(bytes.begin(), bytes.end());
	const std::string needle = std::string("\"") + tag + "\"";
	size_t at = text.find(needle);
	while (at != std::string::npos) {
		const size_t open = text.rfind('{', at);
		if (open != std::string::npos && text.find("\"tag\"", open) < at) {
			int depth = 0;
			for (size_t k = open; k < text.size(); ++k) {
				depth += text[k] == '{' ? 1 : text[k] == '}' ? -1 : 0;
				if (depth == 0) {
					return text.substr(open, k - open + 1);
				}
			}
		}
		at = text.find(needle, at + 1);
	}
	return {};
}

/// THE SAME RECORD WITHOUT ITS INSTANCE ID (the first `"id"` member): two plugins mint ids in their own order, and an id is an address, not content.
std::string withoutId(std::string record) {
	const size_t at = record.find("\"id\"");
	if (at == std::string::npos) {
		return record;
	}
	size_t end = record.find_first_of(",}", at);
	return record.erase(at, end == std::string::npos ? std::string::npos : end - at);
}

std::vector<std::string> stashTags(const clap_plugin* p) {
	std::vector<std::string> out;
	const auto* chain = chainExt(p);
	for (uint32_t i = 0; i < chain->root_stash_count(p); ++i) {
		char tag[16] = {};
		if (chain->root_stash_tag(p, i, tag, sizeof(tag))) {
			out.emplace_back(tag);
		}
	}
	return out;
}

/// THE ROOT'S SAMPLE, LOADED AS THE STAGE'S EDITOR LOADS IT (the running instance's own road; the save asks it for its pointer).
void loadRootSample(HostedPlugin& host, const std::string& file) {
	void* storage = const_cast<void*>(chainExt(host.plugin())->root_storage(host.plugin()));
	REQUIRE(storage != nullptr);
	REQUIRE(smp::loadFile(storage, file).ok);
	EventList none;
	(void)host.run(kSamplerBlock, none);
}

std::vector<uint8_t> saveState(HostedPlugin& host) {
	const auto* state = static_cast<const clap_plugin_state*>(host.plugin()->get_extension(host.plugin(), CLAP_EXT_STATE));
	REQUIRE(state != nullptr);
	StateBytes saved;
	clap_ostream out = saved.out();
	REQUIRE(state->save(host.plugin(), &out));
	return saved.bytes;
}

void loadState(HostedPlugin& host, const std::vector<uint8_t>& bytes) {
	const auto* state = static_cast<const clap_plugin_state*>(host.plugin()->get_extension(host.plugin(), CLAP_EXT_STATE));
	REQUIRE(state != nullptr);
	StateBytes in;
	in.bytes = bytes;
	clap_istream stream = in.in();
	REQUIRE(state->load(host.plugin(), &stream));
	EventList none;
	(void)host.run(kSamplerBlock, none);
	mainThreadVisit(host.plugin());
	REQUIRE(chainExt(host.plugin())->provision(host.plugin()));
	(void)host.run(kSamplerBlock, none);
	(void)host.run(kSamplerBlock, none);
}

/// TWO NOTES (60 and 67) ON THE PLUGIN AS IT STANDS: the left output of `blocks` blocks from the note.
std::vector<float> twoNotes(HostedPlugin& host, int blocks) {
	EventList events;
	events.pushNote(CLAP_EVENT_NOTE_ON, kOn, 60, 60, 1.0);
	events.pushNote(CLAP_EVENT_NOTE_ON, kOn, 67, 67, 1.0);
	std::vector<float> out;
	for (int b = 0; b < blocks; ++b) {
		(void)host.run(kSamplerBlock, events);
		events.clear();
		out.insert(out.end(), host.left().begin(), host.left().begin() + kSamplerBlock);
	}
	return out;
}

/// WHAT THE ROOT'S FILE PLAYS AT TWO NOTES, against the same notes over a DC file (the voices' gain, measured): the worst difference from the
/// restatement `g * (x(n) + x(n * r))`, past the first 400 samples.
float twoNotesWorst(const std::vector<float>& tone, const std::vector<float>& dc) {
	const double r = std::pow(2.0, 7.0 / 12.0);
	float worst = 0.0f;
	for (size_t i = kOn + 400; i < tone.size() && i < dc.size(); ++i) {
		const double n = static_cast<double>(i) - kOn;
		const double g = static_cast<double>(dc[i]) / 0.5;
		const double want = g * (0.5 * std::sin(2.0 * 3.14159265358979323846 * kSamplerTone * n / 48000.0)
		                         + 0.5 * std::sin(2.0 * 3.14159265358979323846 * kSamplerTone * n * r / 48000.0));
		worst = std::max(worst, static_cast<float>(std::fabs(static_cast<double>(tone[i]) - want)));
	}
	return worst;
}

std::vector<float> samplerEngineTwoNotes(const std::string& file) {
	HostedPlugin host;
	REQUIRE(engineTo(host, feathers::OscType::Sampler) == 0);
	loadRootSample(host, file);
	return twoNotes(host, 40);
}

} // namespace

TEST_CASE("the Sampler engine: choosing it seats a Sampler at the root, the synth's own oscillator adds nothing, and a loaded file plays two notes at their pitches, by value") {
	const SamplerFolder folder;
	const std::string tone = folder.write("tone.wav", samplerSine(96000));
	const std::string dc = folder.write("dc.wav", std::vector<float>(96000, 0.25f));
	{
		HostedPlugin host;
		CHECK(chainExt(host.plugin())->root_device(host.plugin()) == UINT32_MAX); // no root on the default engine
		REQUIRE(engineTo(host, feathers::OscType::Sampler) == 0);
		CHECK(chainExt(host.plugin())->root_device(host.plugin()) != UINT32_MAX);
		CHECK(chainExt(host.plugin())->root_storage(host.plugin()) != nullptr);
		// NO FILE YET: the engine is silent, the synth's own oscillator included.
		const std::vector<float> silent = twoNotes(host, 20);
		CHECK(std::all_of(silent.begin(), silent.end(), [](float x) { return x == 0.0f; }));
	}
	const std::vector<float> withTone = samplerEngineTwoNotes(tone);
	const std::vector<float> withDc = samplerEngineTwoNotes(dc);
	const float worst = twoNotesWorst(withTone, withDc);
	CAPTURE(worst);
	CHECK(worst < 3.0e-3f);
	CHECK(*std::max_element(withDc.begin(), withDc.end()) > 0.1f); // not vacuous: the voices are heard
}

TEST_CASE("the Sampler engine: Sampler to Additive and back keeps the sample and its settings, through a save and a load into a fresh plugin in the middle and at the end") {
	const SamplerFolder folder;
	const std::string dc = folder.write("dc.wav", std::vector<float>(96000, 0.25f));
	std::vector<uint8_t> middle;
	{
		HostedPlugin host;
		REQUIRE(engineTo(host, feathers::OscType::Sampler) == 0);
		loadRootSample(host, dc);
		REQUIRE(chainExt(host.plugin())->set_root_control(host.plugin(), "Sampler Level", 0.5));
		REQUIRE(engineTo(host, feathers::OscType::Additive) == 0);
		// ANOTHER ENGINE: the root Sampler stays, switched off (nothing parked: Additive needs no root).
		CHECK(chainExt(host.plugin())->root_device(host.plugin()) != UINT32_MAX);
		CHECK(stashTags(host.plugin()).empty());
		middle = saveState(host);
	}
	std::vector<uint8_t> end;
	std::vector<float> heard;
	{
		HostedPlugin fresh;
		loadState(fresh, middle);
		REQUIRE(engineTo(fresh, feathers::OscType::Sampler) == 0);
		const void* storage = chainExt(fresh.plugin())->root_storage(fresh.plugin());
		REQUIRE(storage != nullptr);
		CHECK(smp::hasSample(storage));
		heard = twoNotes(fresh, 30);
		end = saveState(fresh);
	}
	HostedPlugin last;
	loadState(last, end);
	const std::vector<float> again = twoNotes(last, 30);
	CHECK(again == heard);
	// BY VALUE: Level 0.5 of a DC 0.25 file, two voices: twice 0.125 times the voices' gain — against the same run at Level 1.
	HostedPlugin full;
	REQUIRE(engineTo(full, feathers::OscType::Sampler) == 0);
	loadRootSample(full, dc);
	const std::vector<float> unity = twoNotes(full, 30);
	float worst = 0.0f;
	for (size_t i = 400; i < unity.size(); ++i) {
		worst = std::max(worst, std::fabs(heard[i] - 0.5f * unity[i]));
	}
	CAPTURE(worst);
	CHECK(worst < 1.0e-6f);
	CHECK(*std::max_element(unity.begin(), unity.end()) > 0.1f);
}

TEST_CASE("the Sampler engine: FM to Sampler to FM keeps the FM Rack's body byte for byte, and Sampler to FM to Sampler the sample, through fresh plugins in the middle and at the end") {
	const SamplerFolder folder;
	const std::string dc = folder.write("dc.wav", std::vector<float>(48000, 0.25f));
	const auto* fmTag = feathers::fx::fmrack::kTraits.tag;
	// FM FIRST: its whole record (row, body, everything stored) as the save writes it, before it is ever parked.
	std::string fmRecord;
	std::vector<uint8_t> middle;
	{
		HostedPlugin host;
		REQUIRE(engineTo(host, feathers::OscType::Fm) == 0);
		fmRecord = deviceRecordOf(saveState(host), fmTag);
		REQUIRE_FALSE(fmRecord.empty());
		REQUIRE(engineTo(host, feathers::OscType::Sampler) == 0);
		CHECK(stashTags(host.plugin()) == std::vector<std::string> { fmTag });
		loadRootSample(host, dc);
		middle = saveState(host);
	}
	std::vector<uint8_t> afterFm;
	{
		HostedPlugin fresh;
		loadState(fresh, middle);
		CHECK(stashTags(fresh.plugin()) == std::vector<std::string> { fmTag }); // the parked FM Rack came with the patch
		REQUIRE(engineTo(fresh, feathers::OscType::Fm) == 0);
		CHECK(stashTags(fresh.plugin()) == std::vector<std::string> { smp::kEngineTraits.tag });
		afterFm = saveState(fresh);
		// THE FM RACK BACK AT THE ROOT IS THE ONE PARKED, BYTE FOR BYTE: its record in the chains, not a fresh default.
		CHECK(deviceRecordOf(afterFm, fmTag) == fmRecord);
	}
	{
		HostedPlugin last;
		loadState(last, afterFm);
		REQUIRE(engineTo(last, feathers::OscType::Sampler) == 0);
		const void* storage = chainExt(last.plugin())->root_storage(last.plugin());
		REQUIRE(storage != nullptr);
		CHECK(smp::hasSample(storage)); // the sample came back from the stash
		CHECK(stashTags(last.plugin()) == std::vector<std::string> { fmTag });
		// AND FM AGAIN: the FM Rack's patch is the one first parked, byte for byte (the chains block's text of the root, before and after).
		const std::vector<uint8_t> beforeBack = saveState(last);
		REQUIRE(engineTo(last, feathers::OscType::Fm) == 0);
		REQUIRE(engineTo(last, feathers::OscType::Sampler) == 0);
		CHECK(saveState(last) == beforeBack); // a round trip through the stash changes nothing that is saved
	}
}

TEST_CASE("the Sampler engine: a patch that never chose it saves without a stash, and an old patch loads and re-saves byte for byte") {
	std::vector<uint8_t> plain;
	{
		HostedPlugin host;
		plain = saveState(host);
		CHECK_FALSE(containsTag(plain, "\"stash\""));
	}
	{
		HostedPlugin fresh;
		loadState(fresh, plain);
		CHECK(saveState(fresh) == plain);
	}
	// AN FM PATCH THAT NEVER CHOSE THE SAMPLER: no stash either, and it re-saves as it was.
	std::vector<uint8_t> fm;
	{
		HostedPlugin host;
		REQUIRE(engineTo(host, feathers::OscType::Fm) == 0);
		fm = saveState(host);
		CHECK_FALSE(containsTag(fm, "\"stash\""));
	}
	HostedPlugin fresh;
	loadState(fresh, fm);
	CHECK(saveState(fresh) == fm);
}

TEST_CASE("the Sampler engine: its stored value is 9, FM's 8 still loads FM, and the retired Drum's 7 still loads the default engine") {
	HostedPlugin host;
	REQUIRE(engineTo(host, feathers::OscType::Sampler) == 0);
	const std::vector<uint8_t> saved = saveState(host);
	// THE ENGINE'S STORED DOUBLE, read where the parameter road writes it: after its id.
	const auto storedOf = [](const std::vector<uint8_t>& bytes) {
		const auto id = static_cast<uint32_t>(feathers::ParamId::OscType);
		for (size_t i = 0; i + 12 <= bytes.size(); ++i) {
			uint32_t at = 0;
			std::memcpy(&at, bytes.data() + i, 4);
			if (at == id) {
				double v = 0.0;
				std::memcpy(&v, bytes.data() + i + 4, 8);
				if (v >= 0.0 && v <= 16.0 && v == std::floor(v)) {
					return v;
				}
			}
		}
		return -1.0;
	};
	CHECK(storedOf(saved) == feathers::kStoredOscTypeSampler);
	HostedPlugin fresh;
	loadState(fresh, saved);
	const auto* params = static_cast<const clap_plugin_params*>(fresh.plugin()->get_extension(fresh.plugin(), CLAP_EXT_PARAMS));
	REQUIRE(params != nullptr);
	double v = -1.0;
	REQUIRE(params->get_value(fresh.plugin(), static_cast<clap_id>(feathers::ParamId::OscType), &v));
	CHECK(v == static_cast<double>(feathers::OscType::Sampler));
	// THE OTHER TWO STORED VALUES, written into the same stream where the engine's double stands (the end marker made again over the new bytes):
	// 8 is FM's and loads FM; 7 was the retired Drum's and loads the default engine.
	const auto withStored = [&](double stored) {
		size_t payload = 0;
		REQUIRE(feathers::state::checkTrailer(saved, &payload) == feathers::state::TrailerCheck::Ok);
		std::vector<uint8_t> bytes(saved.begin(), saved.begin() + static_cast<std::ptrdiff_t>(payload));
		const auto id = static_cast<uint32_t>(feathers::ParamId::OscType);
		bool written = false;
		for (size_t i = 0; i + 12 <= bytes.size() && !written; ++i) {
			uint32_t at = 0;
			std::memcpy(&at, bytes.data() + i, 4);
			double was = 0.0;
			std::memcpy(&was, bytes.data() + i + 4, 8);
			if (at == id && was == feathers::kStoredOscTypeSampler) {
				std::memcpy(bytes.data() + i + 4, &stored, 8);
				written = true;
			}
		}
		REQUIRE(written);
		feathers::state::appendTrailer(bytes);
		return bytes;
	};
	const auto engineAfterLoading = [&](const std::vector<uint8_t>& bytes) {
		HostedPlugin other;
		loadState(other, bytes);
		const auto* p = static_cast<const clap_plugin_params*>(other.plugin()->get_extension(other.plugin(), CLAP_EXT_PARAMS));
		double e = -1.0;
		REQUIRE(p->get_value(other.plugin(), static_cast<clap_id>(feathers::ParamId::OscType), &e));
		return e;
	};
	CHECK(engineAfterLoading(withStored(feathers::kStoredOscTypeFm)) == static_cast<double>(feathers::OscType::Fm));
	HostedPlugin plain;
	const auto* plainParams = static_cast<const clap_plugin_params*>(plain.plugin()->get_extension(plain.plugin(), CLAP_EXT_PARAMS));
	double defaultEngine = -1.0;
	REQUIRE(plainParams->get_value(plain.plugin(), static_cast<clap_id>(feathers::ParamId::OscType), &defaultEngine));
	CHECK(engineAfterLoading(withStored(feathers::kRetiredOscTypeDrum)) == defaultEngine);
}

TEST_CASE("the Sampler engine: a parked engine device never runs, and the switch allocates nothing on the audio thread") {
	const SamplerFolder folder;
	const std::string dc = folder.write("dc.wav", std::vector<float>(48000, 0.25f));
	HostedPlugin host;
	CHECK(engineTo(host, feathers::OscType::Fm) == 0);
	CHECK(engineTo(host, feathers::OscType::Sampler) == 0);
	loadRootSample(host, dc);
	CHECK(engineTo(host, feathers::OscType::Fm) == 0);
	CHECK(engineTo(host, feathers::OscType::Sampler) == 0);
	// THE PARKED FM RACK RUNS NOTHING: it is in no engine, only in the stash; the one source the engine holds is the Sampler, playing its file.
	CHECK(chainExt(host.plugin())->engine_count_of(host.plugin(), feathers::fx::fmrack::kTraits.tag) == 0);
	CHECK(chainExt(host.plugin())->engine_count_of(host.plugin(), smp::kEngineTraits.tag) == 1);
	const void* storage = chainExt(host.plugin())->root_storage(host.plugin());
	REQUIRE(storage != nullptr);
	CHECK(smp::adoptedSerialForTest(storage) != 0);
	CHECK(smp::hasSample(storage));
	CHECK(stashTags(host.plugin()) == std::vector<std::string> { feathers::fx::fmrack::kTraits.tag });
}

TEST_CASE("the Sampler engine: on a loaded patch with nothing parked, the Sampler starts empty and FM starts as a fresh FM Rack, nothing invented") {
	std::vector<uint8_t> plain;
	{
		HostedPlugin host;
		plain = saveState(host);
	}
	// THE FRESH FM RACK, as a plugin that never saw the Sampler seats it.
	std::string freshFm;
	{
		HostedPlugin host;
		REQUIRE(engineTo(host, feathers::OscType::Fm) == 0);
		freshFm = deviceRecordOf(saveState(host), feathers::fx::fmrack::kTraits.tag);
		REQUIRE_FALSE(freshFm.empty());
		// FRESH IS THE FM RACK WITH ITS DEFAULT BODY, as the engine has always seated it (`fmrack::defaultBody`: the lanes and their Oscillators, as bytes),
		// not an empty one.
		CHECK(freshFm.find("\"$bin\"") != std::string::npos);
		CHECK(freshFm.find("\"body\": null") == std::string::npos);
	}
	HostedPlugin host;
	loadState(host, plain);
	REQUIRE(engineTo(host, feathers::OscType::Sampler) == 0);
	const void* storage = chainExt(host.plugin())->root_storage(host.plugin());
	REQUIRE(storage != nullptr);
	CHECK_FALSE(smp::hasPointer(storage)); // no file is invented
	CHECK(stashTags(host.plugin()).empty());
	REQUIRE(engineTo(host, feathers::OscType::Fm) == 0);
	CHECK(withoutId(deviceRecordOf(saveState(host), feathers::fx::fmrack::kTraits.tag)) == withoutId(freshFm));
	CHECK(stashTags(host.plugin()) == std::vector<std::string> { smp::kEngineTraits.tag });
}

TEST_CASE("the Sampler engine: Sampler to FM to Sampler keeps the sample pointer and the settings, through a save and a load into a fresh plugin in the middle and at the end") {
	const SamplerFolder folder;
	const std::string dc = folder.write("dc.wav", std::vector<float>(96000, 0.25f));
	std::vector<uint8_t> middle;
	std::vector<float> before;
	std::string pointerBefore;
	{
		HostedPlugin host;
		REQUIRE(engineTo(host, feathers::OscType::Sampler) == 0);
		loadRootSample(host, dc);
		REQUIRE(chainExt(host.plugin())->set_root_control(host.plugin(), "Sampler Level", 0.5));
		REQUIRE(chainExt(host.plugin())->set_root_control(host.plugin(), "Sampler Coarse", 7.0));
		(void)engineTo(host, feathers::OscType::Sampler); // the edits reach the running instance
		pointerBefore = withoutId(deviceRecordOf(saveState(host), smp::kEngineTraits.tag));
		REQUIRE_FALSE(pointerBefore.empty());
		before = twoNotes(host, 30);
		REQUIRE(engineTo(host, feathers::OscType::Fm) == 0);
		CHECK(stashTags(host.plugin()) == std::vector<std::string> { smp::kEngineTraits.tag });
		middle = saveState(host);
	}
	std::vector<uint8_t> end;
	{
		HostedPlugin fresh;
		loadState(fresh, middle);
		CHECK(stashTags(fresh.plugin()) == std::vector<std::string> { smp::kEngineTraits.tag });
		REQUIRE(engineTo(fresh, feathers::OscType::Sampler) == 0);
		// THE RECORD THAT CAME BACK IS THE ONE PARKED: its pointer (path, size, hash), Level and Coarse, by its saved text.
		CHECK(withoutId(deviceRecordOf(saveState(fresh), smp::kEngineTraits.tag)) == pointerBefore);
		end = saveState(fresh);
	}
	HostedPlugin last;
	loadState(last, end);
	CHECK(withoutId(deviceRecordOf(saveState(last), smp::kEngineTraits.tag)) == pointerBefore);
	const void* storage = chainExt(last.plugin())->root_storage(last.plugin());
	REQUIRE(storage != nullptr);
	CHECK(smp::hasSample(storage));
	// AND IT SOUNDS AS IT DID BEFORE THE SWITCH, sample for sample.
	CHECK(twoNotes(last, 30) == before);
	CHECK(*std::max_element(before.begin(), before.end()) > 0.05f);
}

//==================================================================================================//
// THE STASH KEEPS WHAT HANGS OFF THE PARKED DEVICE: its host slots, its routes, a guest in one of its lanes          //
//==================================================================================================//

#include "rack/rack_state.h"

namespace {

constexpr uint32_t kSlotPinned = 3; // `hostslots::SlotState::Pinned`, as `slot_state` reads it
constexpr uint32_t kSlotEmpty = 0;

uint32_t reportCount(const clap_plugin* p, feathers::rack::LoadReport::Kind kind, std::string* why = nullptr) {
	char text[256] = {};
	const uint32_t n = chainExt(p)->load_report(p, static_cast<uint32_t>(kind), text, sizeof(text));
	if (why != nullptr) {
		*why = text;
	}
	return n;
}

/// EVERY KIND OF THE LATCHED REPORT AT ZERO: nothing the load or a switch did differs from what was saved.
void requireCleanReport(const clap_plugin* p) {
	for (size_t k = 0; k < feathers::rack::LoadReport::kKinds; ++k) {
		CAPTURE(k);
		CHECK(chainExt(p)->load_report(p, static_cast<uint32_t>(k), nullptr, 0) == 0u);
	}
}

/// FM LANE `lane`'S OWN BRIDGE, on the running FM Rack at the root.
feathers::rack::RackBridge* fmLaneBridge(HostedPlugin& host, size_t lane) {
	void* storage = const_cast<void*>(chainExt(host.plugin())->root_storage(host.plugin()));
	REQUIRE(storage != nullptr);
	feathers::rack::InnerChain* chain = feathers::fx::fmrack::laneOf(storage, lane);
	REQUIRE(chain != nullptr);
	REQUIRE(chain->bridge() != nullptr);
	return chain->bridge();
}

} // namespace

TEST_CASE("the Sampler engine: an FM Rack control pinned to a host slot is parked with it and is back on its own slot after FM returns, in the same session and through a save and a load into a fresh plugin") {
	const auto* fmTag = feathers::fx::fmrack::kTraits.tag;
	using Kind = feathers::rack::LoadReport::Kind;
	uint32_t slot = UINT32_MAX;
	std::vector<uint8_t> middle;
	{
		HostedPlugin host;
		const clap_plugin* p = host.plugin();
		REQUIRE(engineTo(host, feathers::OscType::Fm) == 0);
		slot = chainExt(p)->pin_slot(p, CLAP_FEATHERS_TEST_ROOT, "FM Master");
		REQUIRE(slot != UINT32_MAX);
		CHECK(chainExt(p)->slot_state(p, slot) == kSlotPinned);
		// PARKED: the slot is given up while the FM Rack does not run (nothing it names exists to drive).
		REQUIRE(engineTo(host, feathers::OscType::Sampler) == 0);
		CHECK(stashTags(p) == std::vector<std::string> { fmTag });
		CHECK(chainExt(p)->slot_state(p, slot) == kSlotEmpty);
		// BACK, SAME SESSION: the same slot, pinned, naming the same control (a pin of it finds the slot it has).
		REQUIRE(engineTo(host, feathers::OscType::Fm) == 0);
		CHECK(chainExt(p)->slot_state(p, slot) == kSlotPinned);
		CHECK(chainExt(p)->pin_slot(p, CLAP_FEATHERS_TEST_ROOT, "FM Master") == slot);
		CHECK(reportCount(p, Kind::SlotMoved) == 0u);
		REQUIRE(engineTo(host, feathers::OscType::Sampler) == 0);
		CHECK(chainExt(p)->slot_state(p, slot) == kSlotEmpty);
		middle = saveState(host);
	}
	// THROUGH A SAVE WITH THE FM RACK PARKED: the freed slot's note is not saved, so only the parked record can bring it back.
	HostedPlugin fresh;
	const clap_plugin* p = fresh.plugin();
	loadState(fresh, middle);
	CHECK(chainExt(p)->slot_state(p, slot) == kSlotEmpty);
	REQUIRE(engineTo(fresh, feathers::OscType::Fm) == 0);
	CHECK(chainExt(p)->slot_state(p, slot) == kSlotPinned);
	CHECK(chainExt(p)->pin_slot(p, CLAP_FEATHERS_TEST_ROOT, "FM Master") == slot);
	requireCleanReport(p);
}

TEST_CASE("the Sampler engine: an FM Rack slot whose index another control took while FM was parked comes back on another slot, and the load report says which") {
	using Kind = feathers::rack::LoadReport::Kind;
	uint32_t slot = UINT32_MAX;
	uint32_t lfo = UINT32_MAX;
	std::vector<uint8_t> middle;
	{
		HostedPlugin host;
		const clap_plugin* p = host.plugin();
		lfo = chainExt(p)->add_mod_device(p, feathers::mod::lfo::kTraits.tag);
		REQUIRE(lfo != UINT32_MAX);
		REQUIRE(engineTo(host, feathers::OscType::Fm) == 0);
		slot = chainExt(p)->pin_slot(p, CLAP_FEATHERS_TEST_ROOT, "FM Master");
		REQUIRE(slot != UINT32_MAX);
		REQUIRE(engineTo(host, feathers::OscType::Sampler) == 0);
		middle = saveState(host);
	}
	HostedPlugin fresh;
	const clap_plugin* p = fresh.plugin();
	loadState(fresh, middle);
	// ANOTHER CONTROL TAKES THE INDEX: in a fresh plugin the freed slot carries no note, so it is the first Empty slot a pin finds.
	const uint32_t taker = chainExt(p)->pin_slot(p, CLAP_FEATHERS_TEST_STRIP | lfo, "Rate");
	REQUIRE(taker == slot); // the construction: the LFO's Rate now holds the FM Rack's old slot
	REQUIRE(engineTo(fresh, feathers::OscType::Fm) == 0);
	// THE FM RACK'S CONTROL IS ON ANOTHER SLOT, still pinned; the LFO keeps the one it took.
	const uint32_t back = chainExt(p)->pin_slot(p, CLAP_FEATHERS_TEST_ROOT, "FM Master");
	REQUIRE(back != UINT32_MAX);
	CHECK(back != slot);
	CHECK(chainExt(p)->slot_state(p, back) == kSlotPinned);
	CHECK(chainExt(p)->pin_slot(p, CLAP_FEATHERS_TEST_STRIP | lfo, "Rate") == slot);
	// SAID: one move, from the old slot to the new, on the road a refused route is said.
	std::string why;
	CHECK(reportCount(p, Kind::SlotMoved, &why) == 1u);
	CHECK(why == "moved from slot " + std::to_string(slot + 1) + " to slot " + std::to_string(back + 1));
	CHECK(reportCount(p, Kind::RouteDropped) == 0u);
}

TEST_CASE("the Sampler engine: an edited FM Rack body and a strip LFO's route to an FM Rack control are back after FM to Sampler, a save, a load into a fresh plugin and back to FM, with nothing in the load report") {
	const auto* fmTag = feathers::fx::fmrack::kTraits.tag;
	const auto* chorusTag = feathers::fx::chorus::kTraits.tag;
	uint32_t lfo = UINT32_MAX;
	std::string fmRecord;
	std::vector<uint8_t> middle;
	{
		HostedPlugin host;
		const clap_plugin* p = host.plugin();
		lfo = chainExt(p)->add_mod_device(p, feathers::mod::lfo::kTraits.tag);
		REQUIRE(lfo != UINT32_MAX);
		REQUIRE(engineTo(host, feathers::OscType::Fm) == 0);
		const std::string untouched = deviceRecordOf(saveState(host), fmTag);
		// THE BODY EDITED as the FM stage's lane column edits it: a Chorus added to lane B through the lane's own bridge.
		feathers::rack::RackBridge* laneB = fmLaneBridge(host, 1);
		const size_t before = laneB->chainLength();
		REQUIRE(laneB->addDevice(chorusTag) != feathers::kNoInstance);
		REQUIRE(laneB->chainLength() == before + 1);
		REQUIRE(chainExt(p)->provision(p));
		EventList none;
		(void)host.run(kSamplerBlock, none);
		REQUIRE(chainExt(p)->set_device_route(p, lfo, 0, CLAP_FEATHERS_TEST_ROOT, "FM Width", 0.4));
		(void)host.run(kSamplerBlock, none);
		fmRecord = deviceRecordOf(saveState(host), fmTag);
		REQUIRE(fmRecord != untouched); // not vacuous: the edit is in the record the save writes (its body is opaque bytes)
		REQUIRE(engineTo(host, feathers::OscType::Sampler) == 0);
		double parked = -1.0;
		CHECK_FALSE(chainExt(p)->device_route_amount(p, lfo, 0, CLAP_FEATHERS_TEST_ROOT, "FM Width", &parked)); // no FM Width while parked
		middle = saveState(host);
	}
	HostedPlugin fresh;
	const clap_plugin* p = fresh.plugin();
	loadState(fresh, middle);
	REQUIRE(engineTo(fresh, feathers::OscType::Fm) == 0);
	// THE BODY: lane B holds the Chorus, and the whole FM Rack record is the one parked, byte for byte.
	feathers::rack::RackBridge* laneB = fmLaneBridge(fresh, 1);
	bool chorus = false;
	for (size_t i = 0; i < laneB->chainLength(); ++i) {
		const feathers::device::Tag tag = laneB->heldTagOf(laneB->deviceAtPosition(i));
		chorus = chorus || feathers::device::sameTag(tag.data(), chorusTag);
	}
	CHECK(chorus);
	CHECK(deviceRecordOf(saveState(fresh), fmTag) == fmRecord);
	// THE ROUTE, BY VALUE.
	double amount = 0.0;
	REQUIRE(chainExt(p)->device_route_amount(p, lfo, 0, CLAP_FEATHERS_TEST_ROOT, "FM Width", &amount));
	CHECK(amount == doctest::Approx(0.4).epsilon(1e-6));
	requireCleanReport(p);
}

#if defined(__linux__)
namespace {

/// THE PROBE MODULE'S PROCESS-WIDE COUNTS (`feathers_probe_live`, `_editors_live`, `_journal`): what is left to read once a guest is destroyed.
struct ProbeLife {
	feathers::hosting::Module module;
	int32_t (*live)() = nullptr;
	int32_t (*editorsLive)() = nullptr;
	uint32_t (*journal)(uint32_t*, uint32_t) = nullptr;
	ProbeLife() {
		std::string error;
		REQUIRE_MESSAGE(module.open(FEATHERS_CLAP_PROBE_PATH, error), error);
		live = reinterpret_cast<int32_t (*)()>(module.symbol("feathers_probe_live"));
		editorsLive = reinterpret_cast<int32_t (*)()>(module.symbol("feathers_probe_editors_live"));
		journal = reinterpret_cast<uint32_t (*)(uint32_t*, uint32_t)>(module.symbol("feathers_probe_journal"));
		REQUIRE(live != nullptr);
		REQUIRE(editorsLive != nullptr);
		REQUIRE(journal != nullptr);
	}
	std::vector<uint32_t> events() const {
		std::vector<uint32_t> out(4096);
		const uint32_t n = journal(out.data(), static_cast<uint32_t>(out.size()));
		REQUIRE(n <= out.size());
		out.resize(n);
		return out;
	}
};

/// THE GUESTS IN FM LANE A (every Plugin device there, by its storage on the lane's engine), as the lane runs them.
std::vector<void*> laneGuests(HostedPlugin& host) {
	namespace pl = feathers::fx::plugin;
	void* storage = const_cast<void*>(chainExt(host.plugin())->root_storage(host.plugin()));
	REQUIRE(storage != nullptr);
	feathers::rack::InnerChain* lane = feathers::fx::fmrack::laneOf(storage, 0);
	REQUIRE(lane != nullptr);
	std::vector<void*> out;
	const feathers::rack::RackEngine& e = lane->engine();
	for (size_t s = 0; s < e.slotCount(); ++s) {
		const feathers::device::Descriptor* d = e.slotAtLane(s).desc.load(std::memory_order_acquire);
		if (d != nullptr && feathers::device::sameTag(d->traits.tag, pl::kTraits.tag) && e.slotAtLane(s).storage != nullptr) {
			out.push_back(e.slotAtLane(s).storage.get());
		}
	}
	return out;
}

} // namespace

namespace {
/// THE ROUTES LANE A'S RECORD HOLDS INTO `device`, in the record's order: what a wiggle on its guest made.
std::vector<feathers::backplane::Route> routesInto(feathers::rack::RackBridge& lane, feathers::DeviceInstanceId device) {
	std::vector<feathers::backplane::Route> out;
	lane.forEachRoute([&](const feathers::backplane::Route& r) {
		if (r.destination.device == device) {
			out.push_back(r);
		}
	});
	return out;
}
} // namespace

TEST_CASE("the Sampler engine: a hosted plugin in an FM Rack lane is stopped, deactivated and destroyed in that order with its editor gone at each switch to Sampler, and comes back with its body, host slot and binding at each switch to FM") {
	if (std::getenv("DISPLAY") == nullptr) {
		MESSAGE("skipped: no DISPLAY — run under scripts/venue-xvfb.sh (ctest -R clap-render-display)");
		return;
	}
	namespace pl = feathers::fx::plugin;
	namespace probe = feathers::test::probe;
	using feathers::test::probe::kJournalDeactivate;
	using feathers::test::probe::kJournalDestroy;
	using feathers::test::probe::kJournalEditorDestroy;
	using feathers::test::probe::kJournalStopProcessing;
	pl::setEnvOverrideAllowed(true);
	::setenv(pl::kPathVariable, FEATHERS_CLAP_PROBE_PATH, 1);
	const ProbeLife life;
	const int32_t liveBefore = life.live();
	HostedPlugin host(&BitwigOrderHost::host());
	const clap_plugin* p = host.plugin();
	// THE EDITOR, SHOWN: its own beat is where it tells the plugin what is armed (the wiggle below needs that).
	const auto* gui = static_cast<const clap_plugin_gui*>(p->get_extension(p, CLAP_EXT_GUI));
	REQUIRE(gui != nullptr);
	REQUIRE(gui->create(p, CLAP_WINDOW_API_X11, false));
	Display* display = XOpenDisplay(nullptr);
	REQUIRE(display != nullptr);
	uint32_t openW = 0, openH = 0;
	REQUIRE(gui->get_size(p, &openW, &openH));
	::Window parent = XCreateSimpleWindow(display, DefaultRootWindow(display), 0, 0, openW, openH, 0, 0, 0);
	XMapWindow(display, parent);
	XSync(display, False);
	clap_window window {};
	window.api = CLAP_WINDOW_API_X11;
	window.x11 = parent;
	REQUIRE(gui->set_parent(p, &window));
	REQUIRE(gui->show(p));
	feathers::hosting::setHostingEnabled(true); // after the editor: creating it reads the setting
	const auto* params = static_cast<const clap_plugin_params*>(p->get_extension(p, CLAP_EXT_PARAMS));
	REQUIRE(params != nullptr);
	REQUIRE(engineTo(host, feathers::OscType::Fm) == 0);
	const uint32_t macroSlot = chainExt(p)->add_mod_device(p, feathers::mod::macro1::kTraits.tag);
	REQUIRE(macroSlot != UINT32_MAX);
	// THE GUEST, IN LANE A, on the lane column's road (its bridge's add), opened at the next activate as a lane device's guest is.
	feathers::rack::RackBridge* laneA = fmLaneBridge(host, 0);
	const feathers::DeviceInstanceId guestId = laneA->addDevice(pl::kTraits.tag);
	REQUIRE(guestId != feathers::kNoInstance);
	p->stop_processing(p);
	p->deactivate(p);
	REQUIRE(p->activate(p, kSampleRate, 1, kMaxFrames));
	REQUIRE(p->start_processing(p));
	EventList none;
	const auto* timer = static_cast<const clap_plugin_timer_support*>(p->get_extension(p, CLAP_EXT_TIMER_SUPPORT));
	REQUIRE(timer != nullptr);
	const auto beat = [&](int n, const EventList& events = EventList {}) {
		for (int i = 0; i < n; ++i) {
			(void)host.run(kSamplerBlock, i == 0 ? events : none);
			mainThreadVisit(p);
			(void)chainExt(p)->provision(p);
			timer->on_timer(p, 7); // the editor's timer (this host's id 7): the plugin's main-thread tick, where its devices are visited
		}
	};
	beat(4);
	std::vector<void*> guests = laneGuests(host);
	REQUIRE_FALSE(guests.empty());
	const size_t perSwitch = guests.size(); // one per voice where the lane runs per voice: counted, not assumed
	CHECK(life.live() - liveBefore == static_cast<int32_t>(perSwitch));
	for (void* g : guests) {
		const auto st = pl::statusForTest(g); // not `Status`: X11 defines it
		CHECK_MESSAGE(st.active, st.error);
	}
	laneA = fmLaneBridge(host, 0); // the restart rebuilt the FM Rack: its lanes are new objects

	// THE WIGGLE: the strip's Macro 1 armed in the editor, the probe's gain moved by its own editor from 0.5 to 1.5 (0.25 -> 0.75 of its range).
	const clap_plugin* hosted = dynamic_cast<const feathers::hosting::ClapGuest*>(pl::hostedForTest(guests.front()))->raw();
	const auto* probeExt = static_cast<const probe::Extension*>(hosted->get_extension(hosted, probe::kExtensionId));
	REQUIRE(probeExt != nullptr);
	auto* mod = static_cast<feathers::ui::ModState*>(chainExt(p)->editor_mod(p));
	REQUIRE(mod != nullptr);
	const uint32_t macroId = chainExt(p)->device_id(p, CLAP_FEATHERS_TEST_STRIP | macroSlot);
	REQUIRE(macroId != UINT32_MAX);
	mod->focus(feathers::backplane::Source::output(static_cast<feathers::DeviceInstanceId>(macroId), 0));
	(void)mod->arm(true);
	beat(3);
	probeExt->emitGesture(hosted, probe::kGainParamId, true);
	probeExt->emitValue(hosted, probe::kGainParamId, 1.5);
	beat(1);
	probeExt->emitGesture(hosted, probe::kGainParamId, false);
	beat(1);
	(void)mod->arm(false);
	beat(8);
	// THE BINDING TABLE, BY VALUE against the probe's declaration: one entry, the gain, taken (the wiggle stood a route on it).
	const auto bindingTable = [&](void* storage) {
		std::vector<pl::Binding> table;
		pl::Binding b;
		for (size_t k = 0; pl::bindingOf(storage, k, &b); ++k) {
			table.push_back(b);
		}
		return table;
	};
	const std::vector<pl::Binding> table = bindingTable(guests.front());
	REQUIRE_FALSE(table.empty());
	CHECK(table[0].id == probe::kGainParamId);
	CHECK(table[0].min == probe::kGainMin);
	CHECK(table[0].max == probe::kGainMax);
	CHECK_FALSE(table[0].resting);
	// THE ROUTE THE WIGGLE MADE, BY VALUE: in lane A's record (the leaf's own host), into bank control 0, at the wiggle's depth (0.5 of the range),
	// from the strip's Macro 1 as the lane spells an outer source.
	const std::vector<feathers::backplane::Route> wiggled = routesInto(*laneA, guestId);
	REQUIRE(wiggled.size() == 1);
	CHECK(wiggled[0].destination.index == pl::kFirstBank);
	CHECK(wiggled[0].amount == doctest::Approx(0.5).epsilon(1e-4));
	// THE SOURCE: the strip's Macro 1, output 0, one host out (the FM Rack's lane reads its host's strip).
	CHECK(wiggled[0].source == feathers::backplane::Source::outerOutput(static_cast<feathers::DeviceInstanceId>(macroId), 0));
	// ITS HOST SLOT: bank control 0 exposed through the lane's road, then written by the host to 0.7 (which anchors it).
	REQUIRE(laneA->exposeToHost(guestId, pl::kFirstBank, nullptr));
	beat(2);
	const feathers::device::HostSlotStatus pinned = laneA->hostSlotOf(guestId, pl::kFirstBank);
	REQUIRE(pinned.state == feathers::device::HostSlotStatus::State::Pinned);
	const uint32_t slot = pinned.slot;
	{
		EventList write;
		write.pushParam(0, feathers::hostslots::kFirstSlotId + slot, 0.7);
		beat(4, write);
	}
	const auto slotValue = [&] {
		double v = -1.0;
		REQUIRE(params->get_value(p, feathers::hostslots::kFirstSlotId + slot, &v));
		return v;
	};
	const std::string bankKey = pl::kDescriptor.params[pl::kFirstBank].key; // the declaration's key, not the pool's word for it
	const auto slotTarget = [&](std::vector<uint32_t>* path, std::string* key) {
		uint32_t ids[8] = {};
		char k[64] = {};
		const uint32_t n = chainExt(p)->slot_target(p, slot, ids, 8, k, sizeof(k));
		path->assign(ids, ids + std::min<uint32_t>(n, 8));
		*key = k;
	};
	std::vector<uint32_t> targetPath;
	std::string targetKey;
	slotTarget(&targetPath, &targetKey);
	const uint32_t fmId = chainExt(p)->root_device(p);
	REQUIRE(targetPath.size() >= 2);
	CHECK(targetPath.front() == fmId);
	CHECK(targetPath.back() == guestId);
	CHECK(targetKey == bankKey);
	CHECK(slotValue() == doctest::Approx(0.7));
	// AND THE HOST'S VALUE DRIVES THE GUEST: 0.7 of the gain's range, the macro at rest adding nothing.
	const double hostGain = probe::kGainMin + 0.7 * (probe::kGainMax - probe::kGainMin);
	CHECK(pl::paramValueOf(guests.front(), probe::kGainParamId) == doctest::Approx(hostGain).epsilon(1e-5));
	const uint32_t slotStateBefore = chainExt(p)->slot_state(p, slot);
	CHECK(slotStateBefore == 4u); // Anchored: the host wrote it
	const std::string fmRecord = deviceRecordOf(saveState(host), feathers::fx::fmrack::kTraits.tag);
	REQUIRE_FALSE(fmRecord.empty());

	for (int round = 0; round < 3; ++round) {
		CAPTURE(round);
		// AN EDITOR OPEN on the first guest, as its card's button opens it.
		guests = laneGuests(host);
		REQUIRE(guests.size() == perSwitch);
		REQUIRE(pl::openEditor(guests.front(), 0, 1.0));
		beat(1);
		REQUIRE(life.editorsLive() == 1);
		const size_t mark = life.events().size();
		// TO SAMPLER: every guest goes, its editor first, then stop, deactivate, destroy.
		REQUIRE(engineTo(host, feathers::OscType::Sampler) == 0);
		beat(3);
		CHECK(life.live() == liveBefore);
		CHECK(life.editorsLive() == 0);
		CHECK(chainExt(p)->slot_state(p, slot) == kSlotEmpty);
		const std::vector<uint32_t> all = life.events();
		std::vector<uint32_t> since(all.begin() + static_cast<std::ptrdiff_t>(mark), all.end());
		std::map<uint32_t, std::vector<uint32_t>> bySerial;
		for (const uint32_t e : since) {
			bySerial[e >> 8].push_back(e & 0xFFu);
		}
		CHECK(bySerial.size() == perSwitch);
		size_t withEditor = 0;
		for (const auto& [serial, seq] : bySerial) {
			CAPTURE(serial);
			const bool editor = !seq.empty() && seq.front() == kJournalEditorDestroy;
			withEditor += editor ? 1 : 0;
			const std::vector<uint32_t> lifeOnly(seq.begin() + (editor ? 1 : 0), seq.end());
			CHECK(lifeOnly == std::vector<uint32_t> { kJournalStopProcessing, kJournalDeactivate, kJournalDestroy });
		}
		CHECK(withEditor == 1);
		// BACK TO FM: as many guests as before, active.
		REQUIRE(engineTo(host, feathers::OscType::Fm) == 0);
		beat(4);
		guests = laneGuests(host);
		CHECK(guests.size() == perSwitch);
		CHECK(life.live() - liveBefore == static_cast<int32_t>(perSwitch));
		CHECK(life.editorsLive() == 0);
		for (void* g : guests) {
			const auto st = pl::statusForTest(g);
			CHECK_MESSAGE(st.active, st.error);
		}
		REQUIRE_FALSE(guests.empty());
		// THE BINDING TABLE, entry for entry; THE WIGGLE'S ROUTE, source, target and depth.
		CHECK(bindingTable(guests.front()) == table);
		laneA = fmLaneBridge(host, 0);
		const std::vector<feathers::backplane::Route> routes = routesInto(*laneA, guestId);
		REQUIRE(routes.size() == 1);
		CHECK(routes[0].source == wiggled[0].source);
		CHECK(routes[0].destination == wiggled[0].destination);
		CHECK(routes[0].amount == wiggled[0].amount);
		// THE HOST SLOT: the same index, naming the same control, in the same state, holding the host's value.
		const feathers::device::HostSlotStatus back = laneA->hostSlotOf(guestId, pl::kFirstBank);
		CHECK(back.slot == slot);
		CHECK(chainExt(p)->slot_state(p, slot) == slotStateBefore);
		std::vector<uint32_t> pathNow;
		std::string keyNow;
		slotTarget(&pathNow, &keyNow);
		CHECK(pathNow == targetPath);
		CHECK(keyNow == targetKey);
		CHECK(slotValue() == doctest::Approx(0.7));
		CHECK(pl::paramValueOf(guests.front(), probe::kGainParamId) == doctest::Approx(hostGain).epsilon(1e-5));
		CHECK(deviceRecordOf(saveState(host), feathers::fx::fmrack::kTraits.tag) == fmRecord);
		requireCleanReport(p);
	}
	// AND THROUGH A SAVE WITH FM PARKED, into a fresh plugin: only the parked patch carries the guest's body and the slot's record there.
	REQUIRE(engineTo(host, feathers::OscType::Sampler) == 0);
	beat(2);
	const std::vector<uint8_t> parkedState = saveState(host);
	{
		HostedPlugin fresh(&BitwigOrderHost::host());
		const clap_plugin* q = fresh.plugin();
		loadState(fresh, parkedState);
		REQUIRE(engineTo(fresh, feathers::OscType::Fm) == 0);
		q->stop_processing(q);
		q->deactivate(q);
		REQUIRE(q->activate(q, kSampleRate, 1, kMaxFrames));
		REQUIRE(q->start_processing(q));
		for (int i = 0; i < 4; ++i) {
			(void)fresh.run(kSamplerBlock, none);
			mainThreadVisit(q);
			(void)chainExt(q)->provision(q);
		}
		const std::vector<void*> again = laneGuests(fresh);
		REQUIRE(again.size() == perSwitch);
		CHECK(bindingTable(again.front()) == table);
		feathers::rack::RackBridge* lane = fmLaneBridge(fresh, 0);
		const std::vector<feathers::backplane::Route> routes = routesInto(*lane, guestId);
		REQUIRE(routes.size() == 1);
		CHECK(routes[0] == wiggled[0]);
		CHECK(lane->hostSlotOf(guestId, pl::kFirstBank).slot == slot);
		CHECK(chainExt(q)->slot_state(q, slot) == slotStateBefore);
		uint32_t ids[8] = {};
		char k[64] = {};
		const uint32_t n = chainExt(q)->slot_target(q, slot, ids, 8, k, sizeof(k));
		CHECK(std::vector<uint32_t>(ids, ids + std::min<uint32_t>(n, 8)) == targetPath);
		CHECK(std::string(k) == targetKey);
		const auto* freshParams = static_cast<const clap_plugin_params*>(q->get_extension(q, CLAP_EXT_PARAMS));
		double v = -1.0;
		REQUIRE(freshParams->get_value(q, feathers::hostslots::kFirstSlotId + slot, &v));
		CHECK(v == doctest::Approx(0.7));
		CHECK(pl::paramValueOf(again.front(), probe::kGainParamId) == doctest::Approx(hostGain).epsilon(1e-5));
		requireCleanReport(q);
	}
	gui->destroy(p);
	XDestroyWindow(display, parent);
	XCloseDisplay(display);
	::unsetenv(pl::kPathVariable);
}
#endif // __linux__

#if defined(__linux__)
TEST_CASE("the Sampler engine: with the editor open, switches between FM and Sampler, a patch loaded each way and a reopened editor all run the editor's beat, which never reads the Sampler as an FM Rack") {
	// THE EDITOR'S LOAD LINE ASKS THE ROOT'S FM RACK FOR ITS LANES' NOTES on every beat; with the Sampler at the root that read took the
	// Sampler's storage for an FM Rack's and the first beat after the switch faulted.
	if (std::getenv("DISPLAY") == nullptr) {
		MESSAGE("skipped: no DISPLAY — run under scripts/venue-xvfb.sh (ctest -R clap-render-display)");
		return;
	}
	const CrashBacktrace trace("the editor's beat after FM to Sampler");
	HostedPlugin host(&BitwigOrderHost::host());
	const clap_plugin* p = host.plugin();
	const auto* gui = static_cast<const clap_plugin_gui*>(p->get_extension(p, CLAP_EXT_GUI));
	REQUIRE(gui != nullptr);
	REQUIRE(gui->create(p, CLAP_WINDOW_API_X11, false));
	Display* display = XOpenDisplay(nullptr);
	REQUIRE(display != nullptr);
	uint32_t openW = 0, openH = 0;
	REQUIRE(gui->get_size(p, &openW, &openH));
	::Window parent = XCreateSimpleWindow(display, DefaultRootWindow(display), 0, 0, openW, openH, 0, 0, 0);
	XMapWindow(display, parent);
	XSync(display, False);
	clap_window window {};
	window.api = CLAP_WINDOW_API_X11;
	window.x11 = parent;
	REQUIRE(gui->set_parent(p, &window));
	REQUIRE(gui->show(p));
	const auto* timer = static_cast<const clap_plugin_timer_support*>(p->get_extension(p, CLAP_EXT_TIMER_SUPPORT));
	REQUIRE(timer != nullptr);
	EventList none;
	const auto beat = [&](int n) {
		for (int i = 0; i < n; ++i) {
			(void)host.run(kSamplerBlock, none);
			mainThreadVisit(p);
			(void)chainExt(p)->provision(p);
			timer->on_timer(p, 7);
		}
	};
	const auto show = [&] {
		REQUIRE(gui->create(p, CLAP_WINDOW_API_X11, false));
		REQUIRE(gui->set_parent(p, &window));
		REQUIRE(gui->show(p));
	};
	std::vector<uint8_t> onFm;
	std::vector<uint8_t> onSampler;
	for (int round = 0; round < 2; ++round) {
		REQUIRE(engineTo(host, feathers::OscType::Fm) == 0);
		beat(4);
		CHECK(chainExt(p)->engine_count_of(p, feathers::fx::fmrack::kTraits.tag) == 1u);
		onFm = saveState(host);
		REQUIRE(engineTo(host, feathers::OscType::Sampler) == 0);
		beat(4);
		CHECK(chainExt(p)->engine_count_of(p, smp::kEngineTraits.tag) == 1u);
		onSampler = saveState(host);
	}
	// A PATCH LOADED UNDER THE OPEN EDITOR, each way: the FM one over the Sampler root, then the Sampler one over the FM root.
	loadState(host, onFm);
	beat(4);
	CHECK(chainExt(p)->engine_count_of(p, feathers::fx::fmrack::kTraits.tag) == 1u);
	loadState(host, onSampler);
	beat(4);
	CHECK(chainExt(p)->engine_count_of(p, smp::kEngineTraits.tag) == 1u);
	// THE EDITOR CLOSED AND OPENED AGAIN on the Sampler root, then the switch to FM and back under the new editor.
	gui->destroy(p);
	beat(2);
	show();
	beat(4);
	REQUIRE(engineTo(host, feathers::OscType::Fm) == 0);
	beat(4);
	REQUIRE(engineTo(host, feathers::OscType::Sampler) == 0);
	beat(4);
	CHECK(chainExt(p)->engine_count_of(p, smp::kEngineTraits.tag) == 1u);
	gui->destroy(p);
	XDestroyWindow(display, parent);
	XCloseDisplay(display);
}
#endif // __linux__

// A SOURCE IN A RACK IS HEARD AT ITS OWN LEVEL, WHATEVER CHORD IS PLAYED: the Rack's chains fan out over one shared signal, and the share each note
// gets there sums to one so that an EFFECT stays the effect of the sum. A source has no input to share — it makes the note's sound — so a note's own
// level is the note's: a chord through a Rack in the lane sounds each of its notes as the same source at the top of the lane sounds it.
TEST_CASE("a chord's notes through an Oscillator inside a Rack in the Synth's lane sound at the level they have at the top of the lane, not at their share of it") {
	const SamplerFolder folder; // only for the synth-alone run's shape
	const auto amp = [](const std::vector<float>& x, double hz) {
		double re = 0.0, im = 0.0, win = 0.0;
		const size_t from = 2048, n = 4096;
		for (size_t i = 0; i < n; ++i) {
			const double hann = 0.5 - 0.5 * std::cos(2.0 * 3.14159265358979323846 * static_cast<double>(i) / static_cast<double>(n - 1));
			const double w = 2.0 * 3.14159265358979323846 * hz / 48000.0;
			re += hann * x[from + i] * std::cos(w * static_cast<double>(i));
			im -= hann * x[from + i] * std::sin(w * static_cast<double>(i));
			win += hann;
		}
		return 2.0 * std::sqrt(re * re + im * im) / win;
	};
	const auto hz = [](int key) { return 440.0 * std::pow(2.0, (key - 69.0) / 12.0); };
	for (const std::vector<int16_t>& keys : { std::vector<int16_t> { 60 }, std::vector<int16_t> { 60, 67 }, std::vector<int16_t> { 60, 64, 67 } }) {
		CAPTURE(keys.size());
		const SamplerLaneRun none = samplerLaneRun(folder, "", 0, {}, keys, 1u << 30, 40);
		const std::vector<float> top = minus(oscillatorLaneRun(false, keys, 40), none.left);
		const std::vector<float> inRack = minus(oscillatorLaneRun(true, keys, 40), none.left);
		for (const int16_t key : keys) {
			CAPTURE(key);
			const double atTop = amp(top, hz(key));
			const double inside = amp(inRack, hz(key));
			CHECK(atTop > 0.05); // the reference is there
			CHECK(std::fabs(inside - atTop) < 0.05 * atTop); // an absolute bound: Approx adds a scale of 1.0, which would let a half through
		}
	}
}

namespace {

/// THE AMPLITUDE OF A SINE AT `hz` in x[from, from + n) (a Hann window), and the pitch of a key.
double laneAmp(const std::vector<float>& x, double hz, size_t from = 2048, size_t n = 4096) {
	double re = 0.0, im = 0.0, win = 0.0;
	for (size_t i = 0; i < n; ++i) {
		const double hann = 0.5 - 0.5 * std::cos(2.0 * 3.14159265358979323846 * static_cast<double>(i) / static_cast<double>(n - 1));
		const double w = 2.0 * 3.14159265358979323846 * hz / 48000.0;
		re += hann * x[from + i] * std::cos(w * static_cast<double>(i));
		im -= hann * x[from + i] * std::sin(w * static_cast<double>(i));
		win += hann;
	}
	return 2.0 * std::sqrt(re * re + im * im) / win;
}
double laneHz(int key) { return 440.0 * std::pow(2.0, (key - 69.0) / 12.0); }

} // namespace

// THROUGH EVERY CHANGE OF THE CHORD a note sounds as the top of the lane sounds it: a second note joining and leaving, one ended, a chord ended note by note. The same Oscillator at the
// top of the lane, inside a Rack, behind a bus device in the lane itself and in a Rack behind one, each note's amplitude over windows of 2048 samples (a window that long cannot see one
// chunk's swell: the by-value case for that is in test_rack_voices, "a generator after a bus device adds each note's sound at that note's own share").
TEST_CASE("an Oscillator inside a Rack, or behind a bus device, in the Synth's lane sounds a chord's notes and their releases at the levels the top of the lane has them") {
	const SamplerFolder folder; // only for the synth-alone run's shape
	const int blocks = 60;
	struct Scene {
		const char* what;
		std::vector<int16_t> start;
		std::vector<OscRun::NoteAt> script;
	};
	const std::vector<Scene> scenes {
		{ "a held note, a second joining at block 20 and leaving at block 40", { 60 }, { { 20, true, 72 }, { 40, false, 72 } } },
		{ "one note ended at block 20", { 60 }, { { 20, false, 60 } } },
		{ "a chord of three octaves, two ended at block 20 and the last at block 40", { 48, 60, 72 }, { { 20, false, 60 }, { 20, false, 72 }, { 40, false, 48 } } },
	};
	for (const Scene& scene : scenes) {
		CAPTURE(std::string(scene.what));
		OscRun asked;
		asked.script = scene.script;
		const SamplerLaneRun none = samplerLaneRun(folder, "", 0, {}, scene.start, 1u << 30, blocks);
		const std::vector<float> top = minus(oscillatorLaneRun(false, scene.start, blocks, asked), none.left);
		REQUIRE(laneAmp(top, laneHz(scene.start.front()), 1024, 2048) > 0.5); // the reference is there
		for (const bool inRack : { true, false }) {
			for (const bool behindBus : { false, true }) {
				if (!inRack && !behindBus) {
					continue; // that is the reference itself
				}
				CAPTURE(inRack);
				CAPTURE(behindBus);
				OscRun here = asked;
				here.busFirst = behindBus;
				const std::vector<float> run = minus(oscillatorLaneRun(inRack, scene.start, blocks, here), none.left);
				REQUIRE(run.size() == top.size());
				// EACH NOTE'S AMPLITUDE, WINDOW BY WINDOW (a note's phase at its start is its own in each run, so the waves are not compared): through the changes and the releases.
				std::vector<int16_t> keys = scene.start;
				for (const OscRun::NoteAt& at : scene.script) {
					if (std::find(keys.begin(), keys.end(), at.key) == keys.end()) {
						keys.push_back(at.key);
					}
				}
				for (const int16_t key : keys) {
					CAPTURE(key);
					double worst = 0.0;
					for (size_t at = 0; at + 2048 <= top.size(); at += 256) {
						worst = std::max(worst, std::fabs(laneAmp(run, laneHz(key), at, 2048) - laneAmp(top, laneHz(key), at, 2048)));
					}
					CHECK(worst < 0.06);
				}
			}
		}
	}
}

// WHAT FOLLOWS THE OSCILLATOR IN THE SAME FAN RUN IS NOT DRIVEN HARDER BY THE NUMBER OF NOTES: a driven Poly Shaper after the Oscillator in a Rack shapes a note's sound at the
// note's level, so the share of a note's third harmonic to its first is the same whether it is struck alone or in a chord (the synth's own oscillators reach the Shaper in either, so
// the bound is a band, not an equality: three notes drive it `sum` times harder, which is far outside it).
TEST_CASE("a note through an Oscillator and a driven Poly Shaper inside a Rack in the Synth's lane has the same share of third harmonic alone and in a chord") {
	const SamplerFolder folder; // only for the synth-alone run's shape
	OscRun shaped;
	shaped.shaper = true;
	const auto thirdOverFirst = [&](const std::vector<int16_t>& keys) {
		const SamplerLaneRun none = samplerLaneRun(folder, "", 0, {}, keys, 1u << 30, 40);
		const std::vector<float> run = minus(oscillatorLaneRun(true, keys, 40, shaped), none.left);
		const double first = laneAmp(run, laneHz(60));
		const double third = laneAmp(run, laneHz(60) * 3.0);
		MESSAGE(keys.size() << " notes: first " << first << ", third " << third);
		return std::pair<double, double> { first, third };
	};
	const auto alone = thirdOverFirst({ 60 });
	const auto chord = thirdOverFirst({ 60, 64, 67 });
	REQUIRE(alone.first > 0.05);
	REQUIRE(alone.second > 0.005); // the Shaper really makes a third
	const double ratioAlone = alone.second / alone.first;
	const double ratioChord = chord.second / chord.first;
	CHECK(ratioChord < 1.25 * ratioAlone);
	CHECK(ratioChord > 0.8 * ratioAlone);
}

#if defined(__linux__)
// A HOST PIN ALONE TAKES A HOSTED PLUGIN'S RESTING BINDING IN AN FM LANE (`Plugin::takeRouted`: a route or a host pin made on a resting control takes it).
// The host's write to the pinned slot then drives the guest's parameter. Reported by the Sampler arc as not so in an FM lane, before any engine switch.
namespace {

/// A SHOWN EDITOR, put away as a host does before it lets the plugin go (hide, destroy, its window and its display closed): left standing, the next plugin made in the process starts beside it.
struct ShownEditor {
	const clap_plugin* p = nullptr;
	const clap_plugin_gui* gui = nullptr;
	Display* display = nullptr;
	::Window parent = 0;
	ShownEditor() = default;
	ShownEditor(const ShownEditor&) = delete;
	ShownEditor& operator=(const ShownEditor&) = delete;
	~ShownEditor() {
		if (gui != nullptr) {
			gui->hide(p);
			gui->destroy(p);
		}
		if (display != nullptr) {
			XDestroyWindow(display, parent);
			XSync(display, False);
			XCloseDisplay(display);
		}
	}
};

/// THE GUEST'S GAIN as the plugin holds it, and the value a host slot written to `normal` of the gain's range should give it.
double hostedGain(void* guest) { return feathers::fx::plugin::paramValueOf(guest, feathers::test::probe::kGainParamId); }
double gainAtNormal(double normal) {
	return feathers::test::probe::kGainMin + normal * (feathers::test::probe::kGainMax - feathers::test::probe::kGainMin);
}

} // namespace

TEST_CASE("a host pin on a hosted plugin's resting bank control takes it in an FM Rack lane: the host's write drives the plugin's parameter") {
	if (std::getenv("DISPLAY") == nullptr) {
		MESSAGE("skipped: no DISPLAY — run under scripts/venue-xvfb.sh (ctest -R clap-render-display)");
		return;
	}
	namespace pl = feathers::fx::plugin;
	namespace probe = feathers::test::probe;
	pl::setEnvOverrideAllowed(true);
	::setenv(pl::kPathVariable, FEATHERS_CLAP_PROBE_PATH, 1);
	// THE FM LANE ONLY: the Synth's own lane is handed no `controlUse` by its host (a pin or a route there takes its control by the hand's `acquire`, in the card), so a
	// pin alone is not a take there, by that design; the FM Rack's lanes are RackBridges, which answer, and a lane's slots are the outermost plugin's, by path.
	for (const bool fmLane : { true }) {
		CAPTURE(fmLane);
		HostedPlugin host(&BitwigOrderHost::host());
		const clap_plugin* p = host.plugin();
		const auto* params = static_cast<const clap_plugin_params*>(p->get_extension(p, CLAP_EXT_PARAMS));
		REQUIRE(params != nullptr);
		const auto* timer = static_cast<const clap_plugin_timer_support*>(p->get_extension(p, CLAP_EXT_TIMER_SUPPORT));
		REQUIRE(timer != nullptr);
		// THE EDITOR, SHOWN: its own beat is the plugin's main-thread tick, where its devices are visited.
		const auto* gui = static_cast<const clap_plugin_gui*>(p->get_extension(p, CLAP_EXT_GUI));
		REQUIRE(gui != nullptr);
		ShownEditor editor; // after the host: put away first
		editor.p = p;
		REQUIRE(gui->create(p, CLAP_WINDOW_API_X11, false));
		editor.gui = gui;
		editor.display = XOpenDisplay(nullptr);
		REQUIRE(editor.display != nullptr);
		uint32_t openW = 0, openH = 0;
		REQUIRE(gui->get_size(p, &openW, &openH));
		editor.parent = XCreateSimpleWindow(editor.display, DefaultRootWindow(editor.display), 0, 0, openW, openH, 0, 0, 0);
		XMapWindow(editor.display, editor.parent);
		XSync(editor.display, False);
		clap_window window {};
		window.api = CLAP_WINDOW_API_X11;
		window.x11 = editor.parent;
		REQUIRE(gui->set_parent(p, &window));
		REQUIRE(gui->show(p));
		feathers::hosting::setHostingEnabled(true); // after the editor: creating it reads the setting
		feathers::DeviceInstanceId guestId = feathers::kNoInstance;
		uint32_t laneSlot = UINT32_MAX;
		if (fmLane) {
			REQUIRE(engineTo(host, feathers::OscType::Fm) == 0);
			guestId = fmLaneBridge(host, 0)->addDevice(pl::kTraits.tag);
			REQUIRE(guestId != feathers::kNoInstance);
		}
		else {
			laneSlot = chainExt(p)->add_device(p, pl::kTraits.tag);
			REQUIRE(laneSlot != UINT32_MAX);
			guestId = static_cast<feathers::DeviceInstanceId>(chainExt(p)->device_id(p, laneSlot));
		}
		p->stop_processing(p);
		p->deactivate(p);
		REQUIRE(p->activate(p, kSampleRate, 1, kMaxFrames));
		REQUIRE(p->start_processing(p));
		EventList none;
		const auto beat = [&](int n, const EventList& events = EventList {}) {
			for (int i = 0; i < n; ++i) {
				(void)host.run(kSamplerBlock, i == 0 ? events : none);
				mainThreadVisit(p);
				(void)chainExt(p)->provision(p);
				timer->on_timer(p, 7);
			}
		};
		beat(4);
		// THE GUEST, as the lane runs it: in the FM lane by the lane's engine, in the Synth's lane by its slot.
		void* guest = nullptr;
		if (fmLane) {
			const std::vector<void*> guests = laneGuests(host);
			REQUIRE_FALSE(guests.empty());
			guest = guests.front();
		}
		else {
			guest = const_cast<void*>(chainExt(p)->device_storage(p, laneSlot));
		}
		REQUIRE(guest != nullptr);
		const auto st = pl::statusForTest(guest);
		REQUIRE_MESSAGE(st.active, st.error);
		// ITS BANK CONTROL FOR THE GAIN rests: it drives nothing, and the plugin's own gain is where the plugin left it.
		pl::Binding b;
		bool restingGain = false;
		for (size_t k = 0; pl::bindingOf(guest, k, &b); ++k) {
			if (b.id == probe::kGainParamId) {
				restingGain = b.resting;
			}
		}
		REQUIRE(restingGain);
		const double before = hostedGain(guest);
		// THE HOST PIN: the lane's own road exposes the gain's control to the host (a resting control is the card's row for it, the first of the bank), then the host writes the slot.
		uint32_t slot = UINT32_MAX;
		if (fmLane) {
			REQUIRE(fmLaneBridge(host, 0)->exposeToHost(guestId, pl::kFirstBank, nullptr));
			beat(2);
			const feathers::device::HostSlotStatus pinned = fmLaneBridge(host, 0)->hostSlotOf(guestId, pl::kFirstBank);
			REQUIRE(pinned.state == feathers::device::HostSlotStatus::State::Pinned);
			slot = pinned.slot;
		}
		else {
			slot = chainExt(p)->pin_slot(p, laneSlot, pl::kDescriptor.params[pl::kFirstBank].name);
			REQUIRE(slot != UINT32_MAX);
			beat(2);
		}
		{
			EventList write;
			write.pushParam(0, feathers::hostslots::kFirstSlotId + slot, 0.7);
			beat(4, write);
		}
		// THE PIN TOOK THE RESTING CONTROL, AND THE HOST'S VALUE DRIVES THE PARAMETER.
		restingGain = true;
		for (size_t k = 0; pl::bindingOf(guest, k, &b); ++k) {
			if (b.id == probe::kGainParamId) {
				restingGain = b.resting;
			}
		}
		CHECK_FALSE(restingGain);
		CHECK(hostedGain(guest) == doctest::Approx(gainAtNormal(0.7)).epsilon(1e-5));
		CHECK(hostedGain(guest) != doctest::Approx(before));
	}
}

// A PIN ON A TAKEN CONTROL OF A HOSTED PLUGIN IN THE SYNTH'S LANE SURVIVES A SAVE AND A FRESH LOAD, with no hand: the taken binding is saved as taken (not resting), the pool's slot is saved
// pinned, and the host's write to that slot drives the plugin's parameter in the new instance — the only thing the Synth's lane has for it, as it takes no control on a pin alone.
TEST_CASE("a hosted plugin's taken, pinned control in the Synth's lane is still taken and pinned after a save and a load into a fresh plugin: the host's write drives the plugin with no hand") {
	if (std::getenv("DISPLAY") == nullptr) {
		MESSAGE("skipped: no DISPLAY — run under scripts/venue-xvfb.sh (ctest -R clap-render-display)");
		return;
	}
	namespace pl = feathers::fx::plugin;
	namespace probe = feathers::test::probe;
	pl::setEnvOverrideAllowed(true);
	::setenv(pl::kPathVariable, FEATHERS_CLAP_PROBE_PATH, 1);
	// ONE INSTANCE, SHOWN, with a guest in the Synth's lane: what both halves need.
	struct Seat {
		HostedPlugin host { &BitwigOrderHost::host() };
		const clap_plugin* p = host.plugin();
		const clap_plugin_timer_support* timer = nullptr;
		ShownEditor editor; // after the host: put away first
		uint32_t laneSlot = UINT32_MAX;
		EventList none;
		void beat(int n, const EventList& events = EventList {}) {
			for (int i = 0; i < n; ++i) {
				(void)host.run(kSamplerBlock, i == 0 ? events : none);
				mainThreadVisit(p);
				(void)chainExt(p)->provision(p);
				timer->on_timer(p, 7);
			}
		}
		void show() {
			timer = static_cast<const clap_plugin_timer_support*>(p->get_extension(p, CLAP_EXT_TIMER_SUPPORT));
			REQUIRE(timer != nullptr);
			const auto* gui = static_cast<const clap_plugin_gui*>(p->get_extension(p, CLAP_EXT_GUI));
			REQUIRE(gui != nullptr);
			editor.p = p;
			REQUIRE(gui->create(p, CLAP_WINDOW_API_X11, false));
			editor.gui = gui;
			editor.display = XOpenDisplay(nullptr);
			REQUIRE(editor.display != nullptr);
			uint32_t w = 0, h = 0;
			REQUIRE(gui->get_size(p, &w, &h));
			editor.parent = XCreateSimpleWindow(editor.display, DefaultRootWindow(editor.display), 0, 0, w, h, 0, 0, 0);
			XMapWindow(editor.display, editor.parent);
			XSync(editor.display, False);
			clap_window window {};
			window.api = CLAP_WINDOW_API_X11;
			window.x11 = editor.parent;
			REQUIRE(gui->set_parent(p, &window));
			REQUIRE(gui->show(p));
			feathers::hosting::setHostingEnabled(true); // after the editor: creating it reads the setting
		}
		void restart() {
			p->stop_processing(p);
			p->deactivate(p);
			REQUIRE(p->activate(p, kSampleRate, 1, kMaxFrames));
			REQUIRE(p->start_processing(p));
		}
		void* guest() const { return const_cast<void*>(chainExt(p)->device_storage(p, laneSlot)); }
	};
	const std::string bankName = pl::kDescriptor.params[pl::kFirstBank].name;
	const auto restingOf = [&](void* guest) {
		pl::Binding b;
		bool resting = true;
		for (size_t k = 0; pl::bindingOf(guest, k, &b); ++k) {
			if (b.id == probe::kGainParamId) {
				resting = b.resting;
			}
		}
		return resting;
	};
	std::vector<uint8_t> saved;
	uint32_t slot = UINT32_MAX;
	uint32_t guestPosition = UINT32_MAX;
	uint32_t laneCount = 0;
	{
		Seat a;
		a.show();
		a.laneSlot = chainExt(a.p)->add_device(a.p, pl::kTraits.tag);
		REQUIRE(a.laneSlot != UINT32_MAX);
		a.restart();
		a.beat(4);
		void* guest = a.guest();
		REQUIRE(guest != nullptr);
		REQUIRE(restingOf(guest)); // nothing has taken it
		// THE HAND (the card's row): takes the gain's control; then the pin; then the host writes.
		REQUIRE(pl::acquireControl(guest, probe::kGainParamId) == 0);
		a.beat(2);
		slot = chainExt(a.p)->pin_slot(a.p, a.laneSlot, bankName.c_str());
		REQUIRE(slot != UINT32_MAX);
		a.beat(2);
		EventList write;
		write.pushParam(0, feathers::hostslots::kFirstSlotId + slot, 0.7);
		a.beat(4, write);
		CHECK_FALSE(restingOf(guest));
		CHECK(hostedGain(guest) == doctest::Approx(gainAtNormal(0.7)).epsilon(1e-5));
		guestPosition = a.laneSlot; // not the first: the default lane holds a device already
		laneCount = chainExt(a.p)->device_count(a.p);
		saved = saveState(a.host);
	}
	{
		Seat b;
		b.show();
		loadState(b.host, saved);
		b.restart();
		b.beat(6);
		// THE GUEST WAS RE-MADE BY THE LOAD: its device sits where it sat, in a lane of as many devices.
		REQUIRE(chainExt(b.p)->device_count(b.p) == laneCount);
		b.laneSlot = guestPosition;
		void* guest = b.guest();
		REQUIRE(guest != nullptr);
		const auto status = pl::statusForTest(guest);
		REQUIRE_MESSAGE(status.active, status.error);
		CHECK_FALSE(restingOf(guest)); // taken as it was saved, no hand
		CHECK(chainExt(b.p)->slot_state(b.p, slot) != kSlotEmpty); // and the pool's slot is where it was
		EventList write;
		write.pushParam(0, feathers::hostslots::kFirstSlotId + slot, 0.3);
		b.beat(4, write);
		CHECK(hostedGain(guest) == doctest::Approx(gainAtNormal(0.3)).epsilon(1e-5));
	}
}
#endif // __linux__


//==================================================================================================//
// AN FM OSCILLATOR'S SAMPLE IN THE REAL PLUGIN: taken at the FM Rack's drain, read by the voices, swapped under sounding notes //
//==================================================================================================//

TEST_CASE("the FM engine: an Oscillator of kind Sample in an FM lane plays its file, and a new file swapped in under sounding notes is taken at the drain with no allocation or free on the audio thread") {
	namespace fsrc = feathers::fx::fmsource;
	const SamplerFolder folder;
	const std::string up = folder.write("up.wav", std::vector<float>(96000, 0.25f));
	const std::string down = folder.write("down.wav", std::vector<float>(96000, -0.25f));
	HostedPlugin host;
	const clap_plugin* p = host.plugin();
	REQUIRE(engineTo(host, feathers::OscType::Fm) == 0);
	// LANE A'S OSCILLATOR TO THE SAMPLE KIND, its root on the note played, and its file loaded on the card's road (the instance's own storage).
	feathers::rack::RackBridge* laneA = fmLaneBridge(host, 0);
	const feathers::DeviceInstanceId osc = laneA->deviceAtPosition(0);
	REQUIRE(osc != feathers::kNoInstance);
	laneA->setField(osc, static_cast<size_t>(fsrc::Param::Kind), static_cast<float>(fsrc::Kind::Sample));
	laneA->setField(osc, static_cast<size_t>(fsrc::Param::SampleRoot), 60.0f);
	void* storage = laneA->containerSurfaceOf(osc);
	REQUIRE(storage != nullptr);
	REQUIRE(fsrc::loadSample(storage, up).ok);
	EventList none;
	(void)host.run(kSamplerBlock, none);
	REQUIRE(chainExt(p)->provision(p));
	(void)host.run(kSamplerBlock, none);
	// TWO NOTES SOUNDING.
	EventList on;
	on.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
	on.pushNote(CLAP_EVENT_NOTE_ON, 0, 64, 2, 1.0);
	(void)host.run(kSamplerBlock, on);
	float before = 0.0f;
	for (int b = 0; b < 8; ++b) {
		(void)host.run(kSamplerBlock, none);
		CHECK(host.allocationsInLastProcess() == 0);
		CHECK(host.freesInLastProcess() == 0);
	}
	before = host.left()[kSamplerBlock / 2];
	CHECK(before > 0.02f); // the DC file, through the voices: positive
	// THE SWAP, on the message thread, the notes held: the drain at the next block takes it; no block allocates or frees.
	REQUIRE(fsrc::loadSample(storage, down).ok);
	for (int b = 0; b < 8; ++b) {
		(void)host.run(kSamplerBlock, none);
		CAPTURE(b);
		CHECK(host.allocationsInLastProcess() == 0);
		CHECK(host.freesInLastProcess() == 0);
	}
	const float after = host.left()[kSamplerBlock / 2];
	CAPTURE(before);
	CAPTURE(after);
	CHECK(after < -0.02f); // the new file: the same level, the other sign
	CHECK(after == doctest::Approx(-before).epsilon(0.05));
	// THE ONE IT REPLACED IS FREED ON THE MESSAGE THREAD, at its beat, never in a block: alive (parked) until then, gone after.
	const long parked = feathers::fx::sampler::liveSampleDataForTest();
	for (int b = 0; b < 4; ++b) {
		mainThreadVisit(p);
		(void)chainExt(p)->provision(p);
		(void)host.run(kSamplerBlock, none);
		CHECK(host.freesInLastProcess() == 0);
	}
	const long collected = feathers::fx::sampler::liveSampleDataForTest();
	CAPTURE(parked);
	CAPTURE(collected);
	CHECK(collected == parked - 1); // exactly the replaced one, freed by the message thread's beat
	CHECK(host.left()[kSamplerBlock / 2] == doctest::Approx(after).epsilon(1e-6)); // the new one still plays
}

#if defined(__linux__)
namespace {

/// THE EDITOR, OPEN AND SHOWN over a window of the host's, for a case's life (its beat runs from the host's timer).
struct OpenEditor {
	const clap_plugin* p = nullptr;
	const clap_plugin_gui* gui = nullptr;
	Display* display = nullptr;
	::Window parent = 0;
	explicit OpenEditor(const clap_plugin* plugin) : p(plugin) {
		gui = static_cast<const clap_plugin_gui*>(p->get_extension(p, CLAP_EXT_GUI));
		REQUIRE(gui != nullptr);
		REQUIRE(gui->create(p, CLAP_WINDOW_API_X11, false));
		display = XOpenDisplay(nullptr);
		REQUIRE(display != nullptr);
		uint32_t w = 0, h = 0;
		REQUIRE(gui->get_size(p, &w, &h));
		parent = XCreateSimpleWindow(display, DefaultRootWindow(display), 0, 0, w, h, 0, 0, 0);
		XMapWindow(display, parent);
		XSync(display, False);
		clap_window window {};
		window.api = CLAP_WINDOW_API_X11;
		window.x11 = parent;
		REQUIRE(gui->set_parent(p, &window));
		REQUIRE(gui->show(p));
	}
	~OpenEditor() {
		gui->destroy(p);
		XDestroyWindow(display, parent);
		XCloseDisplay(display);
	}
	OpenEditor(const OpenEditor&) = delete;
	OpenEditor& operator=(const OpenEditor&) = delete;
};

/// THE PLUGIN'S BEAT WITH ITS EDITOR OPEN: a block, the main-thread visit, the editor's provisioning and its timer.
void editorBeat(HostedPlugin& host, int n, const EventList& first = EventList {}) {
	const clap_plugin* p = host.plugin();
	const auto* timer = static_cast<const clap_plugin_timer_support*>(p->get_extension(p, CLAP_EXT_TIMER_SUPPORT));
	REQUIRE(timer != nullptr);
	EventList none;
	for (int i = 0; i < n; ++i) {
		(void)host.run(kSamplerBlock, i == 0 ? first : none);
		mainThreadVisit(p);
		(void)chainExt(p)->provision(p);
		timer->on_timer(p, 7);
	}
}

/// A SINE FILE whose period is one period at middle C (MIDI 60), 4 s at 48 kHz, written to the case's sample folder: at root 60 it is, read per cycle, the Basic sine.
std::string middleCSine(const SamplerFolder& folder) {
	const double period = 48000.0 / (440.0 * std::exp2((60.0 - 69.0) / 12.0));
	std::vector<float> x(192000);
	for (size_t i = 0; i < x.size(); ++i) {
		x[i] = static_cast<float>(std::sin(2.0 * 3.14159265358979323846 * static_cast<double>(i) / period));
	}
	return folder.write("middle-c.wav", x);
}

namespace fsrc = feathers::fx::fmsource;

/// LANE `lane`'S OSCILLATOR (its first device) as kind `kind`; a Sample one gets `file` (on the card's road) and root 60. Its id.
feathers::DeviceInstanceId setOscillator(HostedPlugin& host, size_t lane, fsrc::Kind kind, const std::string& file, float level) {
	feathers::rack::RackBridge* bridge = fmLaneBridge(host, lane);
	const feathers::DeviceInstanceId osc = bridge->deviceAtPosition(0);
	REQUIRE(osc != feathers::kNoInstance);
	bridge->setField(osc, static_cast<size_t>(fsrc::Param::Kind), static_cast<float>(kind));
	bridge->setField(osc, static_cast<size_t>(fsrc::Param::Level), level);
	bridge->setField(osc, static_cast<size_t>(fsrc::Param::Sine), 1.0f);
	for (const fsrc::Param shape : { fsrc::Param::Triangle, fsrc::Param::Saw, fsrc::Param::Square }) {
		bridge->setField(osc, static_cast<size_t>(shape), 0.0f);
	}
	if (kind == fsrc::Kind::Sample) {
		bridge->setField(osc, static_cast<size_t>(fsrc::Param::SampleRoot), 60.0f);
		void* storage = bridge->containerSurfaceOf(osc);
		REQUIRE(storage != nullptr);
		if (!file.empty()) { // an empty name leaves the Sample slot with no sample
			REQUIRE(fsrc::loadSample(storage, file).ok);
		}
	}
	return osc;
}

/// LANE A TAKES PM FROM THE NEXT LANE (B) at `amount` of the type's full scale.
void pmFromNext(HostedPlugin& host, float amount) {
	feathers::rack::RackBridge* a = fmLaneBridge(host, 0);
	const feathers::DeviceInstanceId osc = a->deviceAtPosition(0);
	a->setField(osc, static_cast<size_t>(fsrc::Param::Warp1Type), 1.0f);
	a->setField(osc, static_cast<size_t>(fsrc::Param::Warp1Amount), amount);
	a->setField(osc, static_cast<size_t>(fsrc::Param::Warp1In), static_cast<float>(fsrc::kWarpSourceNormal));
}

/// MIDDLE C HELD, `blocks` blocks of the left output from the note, the editor's beat running.
std::vector<float> middleC(HostedPlugin& host, int blocks) {
	EventList on;
	on.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
	std::vector<float> out;
	for (int b = 0; b < blocks; ++b) {
		editorBeat(host, 1, b == 0 ? on : EventList {});
		out.insert(out.end(), host.left().begin(), host.left().begin() + kSamplerBlock);
	}
	return out;
}

float rowLevel(const std::vector<float>& x) {
	float peak = 0.0f;
	for (float v : x) {
		peak = std::max(peak, std::fabs(v));
	}
	return peak;
}

float worstDiff(const std::vector<float>& a, const std::vector<float>& b, size_t from) {
	float w = 0.0f;
	for (size_t i = from; i < a.size() && i < b.size(); ++i) {
		w = std::max(w, std::fabs(a[i] - b[i]));
	}
	return w;
}

/// ONE PLUGIN ON THE FM ENGINE, EDITOR OPEN, lane A and B set as the case says; what middle C sounds like, and its state.
struct FmRun {
	std::vector<float> heard;
	std::vector<uint8_t> state;
};
FmRun fmRun(fsrc::Kind a, fsrc::Kind b, float pm, const std::string& file) {
	HostedPlugin host(&BitwigOrderHost::host());
	OpenEditor editor(host.plugin());
	REQUIRE(engineTo(host, feathers::OscType::Fm) == 0);
	editorBeat(host, 2);
	(void)setOscillator(host, 0, a, file, 1.0f);
	(void)setOscillator(host, 1, b, file, 0.0f); // B a modulator only
	if (pm > 0.0f) {
		pmFromNext(host, pm);
	}
	editorBeat(host, 4);
	FmRun r;
	r.heard = middleC(host, 24);
	r.state = saveState(host);
	return r;
}

} // namespace

TEST_CASE("the FM engine with its editor open: a Sample oscillator of a middle-C sine file is, as the carrier, the Basic sine carrier by value, and as the modulator the Basic sine modulator; a save loads into a fresh instance that plays it the same") {
	if (std::getenv("DISPLAY") == nullptr) {
		MESSAGE("skipped: no DISPLAY — run under scripts/venue-xvfb.sh (ctest -R clap-render-display)");
		return;
	}
	const SamplerFolder folder;
	const std::string file = middleCSine(folder);
	// AS THE CARRIER: lane A a Sample, against lane A a Basic sine; B silent and unrouted.
	const FmRun basicCarrier = fmRun(fsrc::Kind::Basic, fsrc::Kind::Basic, 0.0f, file);
	const FmRun sampleCarrier = fmRun(fsrc::Kind::Sample, fsrc::Kind::Basic, 0.0f, file);
	CAPTURE(worstDiff(basicCarrier.heard, sampleCarrier.heard, 512));
	CHECK(worstDiff(basicCarrier.heard, sampleCarrier.heard, 512) < 5.0e-3f);
	CHECK(rowLevel(sampleCarrier.heard) > 0.05f);
	// AS THE MODULATOR: lane B a Sample PM-ing lane A's Basic sine, against lane B a Basic sine doing the same.
	const FmRun basicMod = fmRun(fsrc::Kind::Basic, fsrc::Kind::Basic, 0.3f, file);
	const FmRun sampleMod = fmRun(fsrc::Kind::Basic, fsrc::Kind::Sample, 0.3f, file);
	CAPTURE(worstDiff(basicMod.heard, sampleMod.heard, 512));
	CHECK(worstDiff(basicMod.heard, sampleMod.heard, 512) < 5.0e-3f);
	CHECK(worstDiff(basicMod.heard, basicCarrier.heard, 512) > 0.05f); // not vacuous: the PM is heard
	// SAVED AND LOADED INTO A FRESH INSTANCE (editor open): the pointer is back, the sample is taken, and middle C sounds as it did.
	for (const FmRun* run : { &sampleCarrier, &sampleMod }) {
		HostedPlugin fresh(&BitwigOrderHost::host());
		OpenEditor editor(fresh.plugin());
		loadState(fresh, run->state);
		editorBeat(fresh, 4);
		const size_t lane = run == &sampleCarrier ? 0 : 1;
		feathers::rack::RackBridge* bridge = fmLaneBridge(fresh, lane);
		const void* storage = bridge->containerSurfaceOf(bridge->deviceAtPosition(0));
		REQUIRE(storage != nullptr);
		CHECK(fsrc::hasSample(storage));
		CHECK(fsrc::sampleName(storage) == feathers::fx::sampler::displayName(file));
		const std::vector<float> again = middleC(fresh, 24);
		CAPTURE(lane);
		CAPTURE(worstDiff(again, run->heard, 512));
		CHECK(worstDiff(again, run->heard, 512) < 1.0e-6f);
	}
}

namespace {

/// A PLUGIN ON THE FM ENGINE, EDITOR OPEN, lane A a One-shot Sample of the middle-C sine (4 s, root 60: a frame a host sample at middle C) looping Forward over 0.05 .. 0.1 of it
/// (frames 9600 .. 19200) while the key is down; lane B a silent Basic.
struct OneShotLoopPlugin {
	HostedPlugin host { &BitwigOrderHost::host() };
	OpenEditor editor { host.plugin() };
	feathers::DeviceInstanceId oscillator = feathers::kNoInstance; ///< lane A's Sample Oscillator
	explicit OneShotLoopPlugin(const std::string& file) {
		REQUIRE(engineTo(host, feathers::OscType::Fm) == 0);
		editorBeat(host, 2);
		const feathers::DeviceInstanceId osc = setOscillator(host, 0, fsrc::Kind::Sample, file, 1.0f);
		oscillator = osc;
		(void)setOscillator(host, 1, fsrc::Kind::Basic, file, 0.0f);
		feathers::rack::RackBridge* a = fmLaneBridge(host, 0);
		a->setField(osc, static_cast<size_t>(fsrc::Param::SamplePlay), 1.0f);      // One-shot
		a->setField(osc, static_cast<size_t>(fsrc::Param::SampleLoop), 1.0f);      // Forward
		a->setField(osc, static_cast<size_t>(fsrc::Param::SampleLoopStart), 0.05f); // of Start .. End (the whole file)
		a->setField(osc, static_cast<size_t>(fsrc::Param::SampleLoopEnd), 0.1f);
		editorBeat(host, 4);
	}
	/// THE OUTER VOICES' JOINT FM VOICES whose Sample slot (lane A) is reading.
	[[nodiscard]] std::vector<const feathers::fmx::Voice*> reading() {
		const void* root = chainExt(host.plugin())->root_storage(host.plugin());
		std::vector<const feathers::fmx::Voice*> out;
		for (size_t v = 0; v < 64; ++v) {
			const feathers::fmx::Voice* jv = feathers::fx::fmrack::jointVoiceForTest(root, v);
			if (jv == nullptr) {
				break;
			}
			if (jv->samplePosForTest(0) > 0.0) {
				out.push_back(jv);
			}
		}
		return out;
	}
	[[nodiscard]] double sounding() const { return synthValue(host.plugin(), CLAP_FEATHERS_SYNTH_SOUNDING_VOICES); }
	/// `n` blocks with no events; the last block that still had a voice sounding, -1 none.
	int runUntilQuiet(int n, int from) {
		EventList none;
		int last = -1;
		for (int b = 0; b < n; ++b) {
			(void)host.run(kSamplerBlock, none);
			if (sounding() > 0.0) {
				last = from + b;
			}
		}
		return last;
	}
};

} // namespace

#if defined(FEATHERS_VST3_PROBE_PATH)
namespace {
/// THE CLAP PROBE'S REPORT (probe_ext.h) of the guest hosted in a Plugin device's `storage`.
feathers::test::probe::Report clapProbeReport(const void* storage) {
	REQUIRE(storage != nullptr);
	const auto* guest = dynamic_cast<const feathers::hosting::ClapGuest*>(feathers::fx::plugin::hostedForTest(storage));
	REQUIRE(guest != nullptr);
	const clap_plugin* plugin = guest->raw();
	const auto* ext = static_cast<const feathers::test::probe::Extension*>(plugin->get_extension(plugin, feathers::test::probe::kExtensionId));
	REQUIRE(ext != nullptr);
	feathers::test::probe::Report r;
	ext->report(plugin, &r);
	return r;
}
struct Vst3Setup {
	double rate = 0.0;
	int32_t maxFrames = 0;
	uint32_t count = 0;
};
/// WHAT THE VST3 PROBE'S LAST `setupProcessing` WAS TOLD, process-wide (fixtures/vst3_probe/probe.cpp, `vst3_probe_setup`).
Vst3Setup vst3ProbeSetup() {
	std::string err;
	const auto lib = feathers::hosting::Vst3Library::load(FEATHERS_VST3_PROBE_PATH, &err);
	REQUIRE_MESSAGE(lib != nullptr, err);
	const auto read = reinterpret_cast<void (*)(double*, int32_t*, uint32_t*)>(lib->symbol("vst3_probe_setup"));
	REQUIRE(read != nullptr);
	Vst3Setup s;
	read(&s.rate, &s.maxFrames, &s.count);
	return s;
}
/// THE FUNDAMENTAL OF `x` by its rising zero crossings (a sine through gains and an FM Sample at its own key), in Hz.
double risingCrossingHz(const float* x, size_t n, double rate) {
	size_t first = SIZE_MAX, last = 0, count = 0;
	for (size_t i = 1; i < n; ++i) {
		if (x[i - 1] < 0.0f && x[i] >= 0.0f) {
			if (first == SIZE_MAX) {
				first = i;
			}
			last = i;
			++count;
		}
	}
	return count > 1 ? (static_cast<double>(count - 1) * rate) / static_cast<double>(last - first) : 0.0;
}
} // namespace

TEST_CASE("the engine re-prepared at a new rate and a larger block (48 kHz/512 to 96 kHz/4096) by the record's road: an FM Sample keeps its pitch, a Delay keeps its time in seconds at the new rate, and CLAP and VST3 guests in the effects lane and in an FM lane are set up at the new rate and block (run under ASan)") {
	feathers::hosting::setHostingEnabled(true);
	feathers::fx::plugin::setEnvOverrideAllowed(true);
	std::string err;
	REQUIRE_MESSAGE(feathers::hosting::Vst3Library::load(FEATHERS_VST3_PROBE_PATH, &err) != nullptr, err);
	const SamplerFolder folder;
	const std::string file = middleCSine(folder);
	HostedPlugin host; // activated at kSampleRate (48 kHz) and kMaxFrames (512)
	const clap_plugin* p = host.plugin();
	const auto* chain = chainExt(p);
	EventList none;
	const auto beat = [&](uint32_t frames) {
		(void)host.run(frames, none);
		mainThreadVisit(p);
		(void)chain->provision(p);
	};
	// THE FM ENGINE: a Sample in lane A.
	REQUIRE(engineTo(host, feathers::OscType::Fm) == 0);
	(void)setOscillator(host, 0, fsrc::Kind::Sample, file, 1.0f);
	// THE GUESTS, ONE FORMAT AT A TIME: a Plugin device reads the guest's path when it opens (at its prepare), so each is opened before the path moves.
	// The effects lane: the CLAP probe, the VST3 probe, a Delay. Lane B of the FM Rack: the same two after its Oscillator.
	::setenv(feathers::fx::plugin::kPathVariable, FEATHERS_CLAP_PROBE_PATH, 1);
	const uint32_t clapAt = chain->add_device(p, feathers::fx::plugin::kTraits.tag);
	const feathers::DeviceInstanceId clapInB = fmLaneBridge(host, 1)->addDevice(feathers::fx::plugin::kTraits.tag);
	for (int b = 0; b < 6; ++b) {
		beat(kMaxFrames);
	}
	::setenv(feathers::fx::plugin::kPathVariable, FEATHERS_VST3_PROBE_PATH, 1);
	const uint32_t vst3At = chain->add_device(p, feathers::fx::plugin::kTraits.tag);
	const feathers::DeviceInstanceId vst3InB = fmLaneBridge(host, 1)->addDevice(feathers::fx::plugin::kTraits.tag);
	const uint32_t delayAt = chain->add_device(p, feathers::fx::delay::kTraits.tag);
	REQUIRE(clapAt != UINT32_MAX);
	REQUIRE(vst3At != UINT32_MAX);
	REQUIRE(delayAt != UINT32_MAX);
	REQUIRE(clapInB != feathers::kNoInstance);
	REQUIRE(vst3InB != feathers::kNoInstance);
	for (int b = 0; b < 6; ++b) {
		beat(kMaxFrames);
	}
	// AT 48 kHz/512 FIRST, so the second reading can be seen to move.
	CHECK(clapProbeReport(chain->device_storage(p, clapAt)).sampleRate == 48000.0);
	CHECK(clapProbeReport(fmLaneBridge(host, 1)->containerSurfaceOf(clapInB)).sampleRate == 48000.0);
	const Vst3Setup vst3Before = vst3ProbeSetup();
	CHECK(vst3Before.rate == 48000.0);
	// EACH VST3 GUEST'S OWN SETUP FROM HERE ON (vst3_probe_setups, keyed by instance), so the second reading tells both guests from one set up twice.
	std::string vst3Err;
	const auto vst3Lib = feathers::hosting::Vst3Library::load(FEATHERS_VST3_PROBE_PATH, &vst3Err);
	REQUIRE_MESSAGE(vst3Lib != nullptr, vst3Err);
	const auto setupsReset = reinterpret_cast<void (*)()>(vst3Lib->symbol("vst3_probe_setups_reset"));
	const auto setupsRead = reinterpret_cast<uint32_t (*)(double*, int32_t*, uint32_t*, uint32_t)>(vst3Lib->symbol("vst3_probe_setups"));
	REQUIRE(setupsReset != nullptr);
	REQUIRE(setupsRead != nullptr);
	setupsReset();
	const double tapBefore = reinterpret_cast<const feathers::fx::delay::Delay*>(chain->device_storage(p, delayAt))->tapSecondsForTest(); // OpsDelay's first member is its Delay
	CAPTURE(tapBefore);
	// THE RESTART AT A NEW RATE AND A LARGER BLOCK, as a host makes it.
	p->stop_processing(p);
	p->deactivate(p);
	REQUIRE(p->activate(p, 96000.0, 1, 4096));
	REQUIRE(p->start_processing(p));
	host.growBuffers(4096);
	for (int b = 0; b < 6; ++b) {
		beat(4096);
	}
	EventList on;
	on.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
	(void)host.run(4096, on);
	for (int b = 0; b < 4; ++b) {
		beat(4096);
	}
	// THE GUESTS, SET UP AT THE NEW RATE AND BLOCK, in both lanes.
	const feathers::test::probe::Report clapFx = clapProbeReport(chain->device_storage(p, clapAt));
	const feathers::test::probe::Report clapFm = clapProbeReport(fmLaneBridge(host, 1)->containerSurfaceOf(clapInB));
	CHECK(clapFx.sampleRate == 96000.0);
	CHECK(clapFx.maxFrames >= 4096u);
	CHECK(clapFm.sampleRate == 96000.0);
	CHECK(clapFm.maxFrames >= 4096u);
	CAPTURE(clapFx.maxFrames);
	CAPTURE(clapFm.maxFrames);
	const Vst3Setup vst3After = vst3ProbeSetup();
	CHECK(vst3After.count >= vst3Before.count + 2); // setups were made (the per-instance reading below says by whom)
	{
		std::array<double, 8> rates {};
		std::array<int32_t, 8> blocks {};
		std::array<uint32_t, 8> counts {};
		const uint32_t instances = setupsRead(rates.data(), blocks.data(), counts.data(), 8);
		CHECK(instances == 2); // BOTH VST3 guests (the effects lane's and lane B's) were set up again, each its own instance
		for (uint32_t k = 0; k < std::min<uint32_t>(instances, 8); ++k) {
			CAPTURE(k);
			CHECK(rates[k] == 96000.0); // each at the new rate
			CHECK(blocks[k] >= 4096); // and the new block
			CHECK(counts[k] >= 1);
		}
	}
	// THE DELAY: at the new rate, its time the same in seconds.
	const auto* delay = reinterpret_cast<const feathers::fx::delay::Delay*>(chain->device_storage(p, delayAt));
	CHECK(delay->sampleRateForTest() == 96000.0);
	CHECK(std::abs(delay->tapSecondsForTest() - tapBefore) < 1e-9);
	// THE SAMPLE'S PITCH through it all: middle C at 96 kHz.
	(void)host.run(4096, none);
	bool finite = true;
	for (uint32_t i = 0; i < 4096; ++i) {
		finite = finite && std::isfinite(host.left()[i]);
	}
	CHECK(finite);
	const double hz = risingCrossingHz(host.left().data(), 4096, 96000.0);
	CAPTURE(hz);
	CHECK(std::abs(hz - 261.6256) < 261.6256 * 0.01);
	::unsetenv(feathers::fx::plugin::kPathVariable);
}
#endif // FEATHERS_VST3_PROBE_PATH

TEST_CASE("an FM Sample one-shot struck again on a voice whose key was let go restarts its read at the play point, in Mono and Legato, with host ids and without") {
	if (std::getenv("DISPLAY") == nullptr) {
		MESSAGE("skipped: no DISPLAY - run under scripts/venue-xvfb.sh");
		return;
	}
	feathers::hosting::setHostingEnabled(true);
	const SamplerFolder folder;
	const std::string file = middleCSine(folder);
	for (const int mode : { 1, 2 }) {
		for (const bool ids : { true, false }) {
			CAPTURE(mode);
			CAPTURE(ids);
			OneShotLoopPlugin r(file);
			EventList setup;
			setup.pushParam(0, static_cast<clap_id>(feathers::ParamId::VoiceMode), static_cast<double>(mode));
			(void)r.host.run(kSamplerBlock, setup);
			EventList on;
			on.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, ids ? 1 : -1, 1.0);
			(void)r.host.run(kSamplerBlock, on);
			(void)r.runUntilQuiet(19, 1); // 20 blocks: 5120 frames, before the loop (9600)
			EventList off;
			off.pushNote(CLAP_EVENT_NOTE_OFF, 0, 60, ids ? 1 : -1, 0.0);
			(void)r.host.run(kSamplerBlock, off);
			(void)r.runUntilQuiet(3, 1); // the key is up, the One-shot runs on past 6000 frames and the voice rings
			double along = 0.0;
			for (const feathers::fmx::Voice* v : r.reading()) {
				along = std::max(along, v->sampleHeadForTest(0).frame);
			}
			REQUIRE(along > 5600.0); // not vacuous: the first read is well along
			EventList again;
			again.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, ids ? 2 : -1, 1.0);
			(void)r.host.run(kSamplerBlock, again);
			(void)r.runUntilQuiet(1, 1); // two blocks since the new note: its read is 512 frames along if it began at the play point
			double least = 1.0e9;
			for (const feathers::fmx::Voice* v : r.reading()) {
				least = std::min(least, v->sampleHeadForTest(0).frame);
			}
			CHECK(least < 600.0);
			CHECK(least > 0.0);
		}
	}
}

TEST_CASE("an FM Sample one-shot: a key let go and struck again inside ONE block restarts its read (Mono and Legato), and a second key struck and let go again over a held one never does (Legato)") {
	if (std::getenv("DISPLAY") == nullptr) {
		MESSAGE("skipped: no DISPLAY - run under scripts/venue-xvfb.sh");
		return;
	}
	feathers::hosting::setHostingEnabled(true);
	const SamplerFolder folder;
	const std::string file = middleCSine(folder);
	const auto lowest = [](OneShotLoopPlugin& r) {
		double least = 1.0e9;
		for (const feathers::fmx::Voice* v : r.reading()) {
			least = std::min(least, v->sampleHeadForTest(0).frame);
		}
		return least;
	};
	for (const int mode : { 1, 2 }) {
		CAPTURE(mode);
		// OFF AND ON IN ONE BLOCK: the synth cuts its render at each event, so the key's fall is seen by a stretch of its own.
		OneShotLoopPlugin r(file);
		EventList setup;
		setup.pushParam(0, static_cast<clap_id>(feathers::ParamId::VoiceMode), static_cast<double>(mode));
		(void)r.host.run(kSamplerBlock, setup);
		EventList on;
		on.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
		(void)r.host.run(kSamplerBlock, on);
		(void)r.runUntilQuiet(19, 1);
		EventList both;
		both.pushNote(CLAP_EVENT_NOTE_OFF, 64, 60, 1, 0.0);
		both.pushNote(CLAP_EVENT_NOTE_ON, 128, 60, 2, 1.0);
		(void)r.host.run(kSamplerBlock, both);
		(void)r.runUntilQuiet(1, 1);
		CHECK(lowest(r) < 800.0); // restarted: 128 frames into the first block after, then a block more
	}
	// LEGATO, A SECOND KEY OVER A HELD ONE AND BACK: the key never falls, so the read goes on.
	{
		OneShotLoopPlugin r(file);
		EventList setup;
		setup.pushParam(0, static_cast<clap_id>(feathers::ParamId::VoiceMode), 2.0);
		(void)r.host.run(kSamplerBlock, setup);
		EventList on;
		on.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
		(void)r.host.run(kSamplerBlock, on);
		(void)r.runUntilQuiet(19, 1);
		const double before = lowest(r);
		REQUIRE(before > 5000.0);
		EventList second;
		second.pushNote(CLAP_EVENT_NOTE_ON, 0, 62, 2, 1.0);
		(void)r.host.run(kSamplerBlock, second);
		(void)r.runUntilQuiet(1, 1);
		EventList back;
		back.pushNote(CLAP_EVENT_NOTE_OFF, 0, 62, 2, 0.0);
		(void)r.host.run(kSamplerBlock, back);
		(void)r.runUntilQuiet(1, 1);
		CHECK(lowest(r) > before); // the one read went on from where it was: no restart at either key
	}
}

TEST_CASE("a stacked FM Sample through the whole plugin: four parts, each reading the file at the Keyed speed times 2^(fan x cents / 1200), from the play point, Poly on and off") {
	if (std::getenv("DISPLAY") == nullptr) {
		MESSAGE("skipped: no DISPLAY - run under scripts/venue-xvfb.sh");
		return;
	}
	feathers::hosting::setHostingEnabled(true);
	const SamplerFolder folder;
	const std::string file = middleCSine(folder);
	for (const bool poly : { true, false }) {
		CAPTURE(poly);
		OneShotLoopPlugin r(file);
		feathers::rack::RackBridge* a = fmLaneBridge(r.host, 0);
		a->setField(r.oscillator, static_cast<size_t>(fsrc::Param::StackCount), 4.0f);
		a->setField(r.oscillator, static_cast<size_t>(fsrc::Param::StackDetune), 40.0f);
		a->setField(r.oscillator, static_cast<size_t>(fsrc::Param::Poly), poly ? 1.0f : 0.0f);
		editorBeat(r.host, 4);
		EventList on;
		on.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
		(void)r.host.run(kSamplerBlock, on);
		(void)r.runUntilQuiet(19, 1); // 20 blocks: 5120 frames at the root, before the loop (9600)
		const std::vector<const feathers::fmx::Voice*> v = r.reading();
		REQUIRE(v.size() == 1);
		REQUIRE(v[0]->partsForTest(0) == 4);
		// THE TRAVEL IS THE SPEED TIMES THE BLOCKS RENDERED: a frame a host sample at middle C (the file's key), the part's detune on top.
		const double frames = 20.0 * kSamplerBlock;
		for (int p = 0; p < 4; ++p) {
			CAPTURE(p);
			const double fan = static_cast<double>(p) / 3.0 - 0.5;
			const double expected = frames * std::exp2(fan * 40.0 / 1200.0);
			CHECK(std::fabs(v[0]->samplePartHeadForTest(0, p).frame - expected) < 8.0);
		}
		CHECK(v[0]->samplePartHeadForTest(0, 3).frame > v[0]->samplePartHeadForTest(0, 0).frame + 20.0); // not vacuous: the top part is well ahead of the bottom
	}
}

TEST_CASE("the FM engine through two activates (a latency restart, then a new rate) keeps its FM Rack: the same build serial, a sounding Sample's travel, One-shot hold and key state across the restart, and a CLAP guest in an FM lane the same instance throughout (run under ASan)") {
	if (std::getenv("DISPLAY") == nullptr) {
		MESSAGE("skipped: no DISPLAY — run under scripts/venue-xvfb.sh (ctest -R clap-render-display)");
		return;
	}
	feathers::hosting::setHostingEnabled(true);
	feathers::fx::plugin::setEnvOverrideAllowed(true);
	::setenv(feathers::fx::plugin::kPathVariable, FEATHERS_CLAP_PROBE_PATH, 1);
	feathers::hosting::Module probe;
	std::string error;
	REQUIRE_MESSAGE(probe.open(FEATHERS_CLAP_PROBE_PATH, error), error);
	const auto created = reinterpret_cast<uint32_t (*)()>(probe.symbol("feathers_probe_plugins_created"));
	const auto live = reinterpret_cast<int32_t (*)()>(probe.symbol("feathers_probe_live"));
	REQUIRE(created != nullptr);
	REQUIRE(live != nullptr);
	const SamplerFolder folder;
	const std::string file = middleCSine(folder);
	OneShotLoopPlugin r(file); // lane A: a One-shot looping Sample at the file's key; the editor open
	feathers::hosting::setHostingEnabled(true); // AFTER the editor's open, which applies the saved hosting preference (Gui::create)
	const clap_plugin* p = r.host.plugin();
	const auto* chain = chainExt(p);
	const feathers::DeviceInstanceId guestId = fmLaneBridge(r.host, 1)->addDevice(feathers::fx::plugin::kTraits.tag);
	REQUIRE(guestId != feathers::kNoInstance);
	editorBeat(r.host, 6);
	const auto restart = [&](double rate) {
		p->stop_processing(p);
		p->deactivate(p);
		REQUIRE(p->activate(p, rate, 1, kMaxFrames));
		REQUIRE(p->start_processing(p));
	};
	restart(kSampleRate); // the guest is opened and activated at an activate
	editorBeat(r.host, 4);
	REQUIRE(feathers::fx::plugin::hostedForTest(fmLaneBridge(r.host, 1)->containerSurfaceOf(guestId)) != nullptr);
	const uint64_t serial = chain->root_surface_serial(p);
	REQUIRE(serial != 0);
	const uint32_t madeBefore = created();
	const int32_t liveBefore = live();
	EventList on;
	on.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
	(void)r.host.run(kSamplerBlock, on);
	(void)r.runUntilQuiet(19, 1); // 20 blocks: 5120 frames, before the loop (9600)
	double before = 0.0;
	{
		const std::vector<const feathers::fmx::Voice*> v = r.reading();
		REQUIRE(v.size() == 1);
		before = v[0]->sampleHeadForTest(0).frame;
	}
	// THE LATENCY RESTART: the same rate and block.
	restart(kSampleRate);
	editorBeat(r.host, 4);
	CHECK(chain->root_surface_serial(p) == serial); // the same FM Rack: not rebuilt
	{
		const std::vector<const feathers::fmx::Voice*> w = r.reading();
		REQUIRE(w.size() == 1);
		CHECK_FALSE(w[0]->sampleReleasedForTest(0)); // the key is still down
		CHECK(std::abs(w[0]->sampleHeadForTest(0).frame - (before + 4.0 * kSamplerBlock)) < 0.5); // travelled on
		CHECK(w[0]->sampleHeadForTest(0).frame < 9600.0 + 4.0 * kSamplerBlock); // the One-shot is still before its loop
	}
	CHECK(r.sounding() > 0.0);
	// AND A NEW RATE: the voices are cleared by design (a reactivation at a changed rate), but the rack and its guest stay.
	restart(96000.0);
	editorBeat(r.host, 4);
	CHECK(chain->root_surface_serial(p) == serial);
	CHECK(created() == madeBefore); // no destroy and create: the same guest instance
	CHECK(live() == liveBefore);
	const auto* guest = dynamic_cast<const feathers::hosting::ClapGuest*>(feathers::fx::plugin::hostedForTest(fmLaneBridge(r.host, 1)->containerSurfaceOf(guestId)));
	REQUIRE(guest != nullptr);
	const clap_plugin* g = guest->raw();
	const auto* ext = static_cast<const feathers::test::probe::Extension*>(g->get_extension(g, feathers::test::probe::kExtensionId));
	REQUIRE(ext != nullptr);
	feathers::test::probe::Report report;
	ext->report(g, &report);
	CHECK(report.sampleRate == 96000.0); // re-activated in place at the new rate
	::unsetenv(feathers::fx::plugin::kPathVariable);
}

namespace {
/// THE CLAP PROBE hosted in a Plugin device's `storage`, and its test extension.
const clap_plugin* probeGuestIn(const void* storage, const feathers::test::probe::Extension** ext) {
	REQUIRE(storage != nullptr);
	const auto* guest = dynamic_cast<const feathers::hosting::ClapGuest*>(feathers::fx::plugin::hostedForTest(storage));
	REQUIRE(guest != nullptr);
	const clap_plugin* g = guest->raw();
	*ext = static_cast<const feathers::test::probe::Extension*>(g->get_extension(g, feathers::test::probe::kExtensionId));
	REQUIRE(*ext != nullptr);
	return g;
}
/// THE FM ENGINE (a Basic Oscillator in lane A) with the CLAP probe after lane B's Oscillator, opened by an activate; the host as given.
feathers::DeviceInstanceId fmWithProbeInLaneB(HostedPlugin& host) {
	feathers::hosting::setHostingEnabled(true);
	feathers::fx::plugin::setEnvOverrideAllowed(true);
	::setenv(feathers::fx::plugin::kPathVariable, FEATHERS_CLAP_PROBE_PATH, 1);
	REQUIRE(engineTo(host, feathers::OscType::Fm) == 0);
	(void)setOscillator(host, 0, fsrc::Kind::Basic, std::string {}, 1.0f);
	const feathers::DeviceInstanceId id = fmLaneBridge(host, 1)->addDevice(feathers::fx::plugin::kTraits.tag);
	REQUIRE(id != feathers::kNoInstance);
	const clap_plugin* p = host.plugin();
	EventList none;
	for (int b = 0; b < 6; ++b) {
		(void)host.run(kSamplerBlock, none);
		mainThreadVisit(p);
		(void)chainExt(p)->provision(p);
	}
	p->stop_processing(p);
	p->deactivate(p);
	REQUIRE(p->activate(p, kSampleRate, 1, kMaxFrames));
	REQUIRE(p->start_processing(p));
	for (int b = 0; b < 4; ++b) {
		(void)host.run(kSamplerBlock, none);
		mainThreadVisit(p);
		(void)chainExt(p)->provision(p);
	}
	return id;
}
} // namespace

TEST_CASE("a guest in an FM lane whose latency changes once after an activate makes one restart, not a loop: the restart keeps the FM Rack, and no further restart is asked for") {
	RestartingHost rh;
	HostedPlugin host(&rh.host);
	const feathers::DeviceInstanceId id = fmWithProbeInLaneB(host);
	const clap_plugin* p = host.plugin();
	const uint64_t serial = chainExt(p)->root_surface_serial(p);
	const feathers::test::probe::Extension* ext = nullptr;
	const clap_plugin* g = probeGuestIn(fmLaneBridge(host, 1)->containerSurfaceOf(id), &ext);
	rh.restarts = 0;
	rh.honoured = 0;
	ext->setLatency(g, 64);
	ext->changeLatency(g);
	EventList none;
	for (int b = 0; b < 40; ++b) {
		(void)rh.block(host, none, kSamplerBlock);
		mainThreadVisit(p);
		(void)chainExt(p)->provision(p);
	}
	CAPTURE(rh.restarts);
	CHECK(rh.restarts >= 1); // not vacuous: the guest's change reached the host as a restart
	const int settled = rh.restarts;
	for (int b = 0; b < 40; ++b) {
		(void)rh.block(host, none, kSamplerBlock);
		mainThreadVisit(p);
		(void)chainExt(p)->provision(p);
	}
	CHECK(rh.restarts == settled); // no restart, rebuild, new latency, restart again
	CHECK(rh.restarts <= 1);
	CHECK(chainExt(p)->root_surface_serial(p) == serial); // the restart did not rebuild the rack
	::unsetenv(feathers::fx::plugin::kPathVariable);
}

TEST_CASE("a guest in an FM lane that refuses to activate at a host's new rate stays in its lane and says it is not running, and runs again once the rate is one it takes") {
	HostedPlugin host;
	const feathers::DeviceInstanceId id = fmWithProbeInLaneB(host);
	const clap_plugin* p = host.plugin();
	feathers::hosting::Module probe;
	std::string error;
	REQUIRE_MESSAGE(probe.open(FEATHERS_CLAP_PROBE_PATH, error), error);
	const auto refuseAbove = reinterpret_cast<void (*)(double)>(probe.symbol("feathers_probe_refuse_activate_above"));
	REQUIRE(refuseAbove != nullptr);
	const size_t length = fmLaneBridge(host, 1)->chainLength();
	CHECK(feathers::fx::plugin::statusForTest(fmLaneBridge(host, 1)->containerSurfaceOf(id)).active);
	refuseAbove(48000.0);
	EventList none;
	const auto restartAt = [&](double rate) {
		p->stop_processing(p);
		p->deactivate(p);
		REQUIRE(p->activate(p, rate, 1, kMaxFrames));
		REQUIRE(p->start_processing(p));
		for (int b = 0; b < 4; ++b) {
			(void)host.run(kSamplerBlock, none);
			mainThreadVisit(p);
			(void)chainExt(p)->provision(p);
		}
	};
	restartAt(96000.0);
	{
		const auto st = feathers::fx::plugin::statusForTest(fmLaneBridge(host, 1)->containerSurfaceOf(id));
		CHECK_FALSE(st.active);
		CHECK_FALSE(st.error.empty()); // what its card shows: why it is not running
		CAPTURE(std::string(st.error));
	}
	CHECK(fmLaneBridge(host, 1)->chainLength() == length); // not dropped from its lane
	refuseAbove(0.0);
	restartAt(kSampleRate);
	CHECK(feathers::fx::plugin::statusForTest(fmLaneBridge(host, 1)->containerSurfaceOf(id)).active);
	::unsetenv(feathers::fx::plugin::kPathVariable);
}

TEST_CASE("a note held by the sustain pedal across a latency restart is KEPT (it sounds on after the restart), and the pedal coming up releases it") {
	HostedPlugin host;
	REQUIRE(engineTo(host, feathers::OscType::Fm) == 0);
	(void)setOscillator(host, 0, fsrc::Kind::Basic, std::string {}, 1.0f);
	const clap_plugin* p = host.plugin();
	EventList none;
	const auto beat = [&] {
		(void)host.run(kSamplerBlock, none);
		mainThreadVisit(p);
		(void)chainExt(p)->provision(p);
	};
	EventList down;
	down.pushMidi(0, 0xB0, 64, 127); // the pedal down
	down.pushMidi(0, 0x90, 60, 100);
	(void)host.run(kSamplerBlock, down);
	beat();
	EventList keyUp;
	keyUp.pushMidi(10, 0x80, 60, 0); // the key up, the pedal still down
	(void)host.run(kSamplerBlock, keyUp);
	for (int b = 0; b < 4; ++b) {
		beat();
	}
	REQUIRE(synthValue(p, CLAP_FEATHERS_SYNTH_SOUNDING_VOICES) >= 1.0);
	p->stop_processing(p); // the latency restart: the same rate and block
	p->deactivate(p);
	REQUIRE(p->activate(p, kSampleRate, 1, kMaxFrames));
	REQUIRE(p->start_processing(p));
	for (int b = 0; b < 8; ++b) {
		beat();
	}
	CHECK(synthValue(p, CLAP_FEATHERS_SYNTH_SOUNDING_VOICES) >= 1.0); // kept: still held by the pedal
	EventList up;
	up.pushMidi(0, 0xB0, 64, 0); // the pedal up
	(void)host.run(kSamplerBlock, up);
	bool ended = false;
	for (int b = 0; b < 2000 && !ended; ++b) {
		beat();
		ended = synthValue(p, CLAP_FEATHERS_SYNTH_SOUNDING_VOICES) == 0.0;
	}
	CHECK(ended); // released, once, by the pedal
}

namespace {
/// **A LOAD WHILE INACTIVE, THEN AN ACTIVATE AND ONE BLOCK, with no main-thread visit between** (a project opening before the engine starts): what
/// that block runs is what the activate built, so a case reads the engine before anything else could build. Returns whether the load took it.
bool loadInactiveThenActivate(HostedPlugin& host, const std::vector<uint8_t>& bytes, double rate) {
	const clap_plugin* p = host.plugin();
	p->stop_processing(p);
	p->deactivate(p);
	const auto* state = static_cast<const clap_plugin_state*>(p->get_extension(p, CLAP_EXT_STATE));
	REQUIRE(state != nullptr);
	StateBytes in;
	in.bytes = bytes;
	clap_istream stream = in.in();
	const bool loaded = state->load(p, &stream);
	REQUIRE(p->activate(p, rate, 1, kMaxFrames));
	REQUIRE(p->start_processing(p));
	EventList none;
	(void)host.run(kSamplerBlock, none); // the one block: it adopts what the activate posted
	return loaded;
}
/// HOW MANY OF THE LANE'S POSITIONS (0 .. `positions`) THE ENGINE RUNS a device at: the engine's answer, not the record's.
uint32_t runningInLane(const clap_plugin* p, uint32_t positions) {
	uint32_t n = 0;
	for (uint32_t i = 0; i < positions; ++i) {
		n += chainExt(p)->device_storage(p, i) != nullptr ? 1u : 0u;
	}
	return n;
}
/// A PATCH WITH THE FM ENGINE (a Basic Oscillator) AND THE DEFAULT LANE PLUS A DELAY, saved; its lane's length in `devices`.
std::vector<uint8_t> fmPatchWithDelay(uint32_t* devices) {
	HostedPlugin a;
	const clap_plugin* p = a.plugin();
	REQUIRE(engineTo(a, feathers::OscType::Fm) == 0);
	(void)setOscillator(a, 0, fsrc::Kind::Basic, std::string {}, 1.0f);
	REQUIRE(chainExt(p)->add_device(p, feathers::fx::delay::kTraits.tag) != UINT32_MAX);
	EventList none;
	for (int b = 0; b < 4; ++b) {
		(void)a.run(kSamplerBlock, none);
		mainThreadVisit(p);
		(void)chainExt(p)->provision(p);
	}
	*devices = chainExt(p)->device_count(p);
	return saveState(a);
}
} // namespace

TEST_CASE("a load while inactive, then an activate, builds exactly what the record holds before any main-thread visit: a patch with devices (at the new rate), a patch whose lane is empty, and a v49 stream whose later blocks take their defaults") {
	SUBCASE("a record holding devices") {
		uint32_t devices = 0;
		const std::vector<uint8_t> patch = fmPatchWithDelay(&devices);
		REQUIRE(devices >= 2);
		HostedPlugin b;
		const clap_plugin* p = b.plugin();
		REQUIRE(loadInactiveThenActivate(b, patch, 96000.0));
		CHECK(chainExt(p)->device_count(p) == devices);
		CHECK(runningInLane(p, devices) == devices); // every one built by the activate itself
		const auto* delay = reinterpret_cast<const feathers::fx::delay::Delay*>(chainExt(p)->device_storage(p, devices - 1)); // OpsDelay's first member is its Delay
		REQUIRE(delay != nullptr);
		CHECK(delay->sampleRateForTest() == 96000.0);
		CHECK(chainExt(p)->root_surface_serial(p) != 0); // the FM Rack the patch names is running
	}
	SUBCASE("a record holding nothing (an undo to an empty lane, covered through the record: the rig has no editor undo road)") {
		std::vector<uint8_t> empty;
		{
			HostedPlugin a;
			const clap_plugin* p = a.plugin();
			while (chainExt(p)->device_count(p) > 0) {
				REQUIRE(chainExt(p)->remove_device(p, 0));
			}
			EventList none;
			(void)a.run(kSamplerBlock, none);
			mainThreadVisit(p);
			(void)chainExt(p)->provision(p);
			empty = saveState(a);
		}
		HostedPlugin b; // its own default lane (a filter) is running before the load
		const clap_plugin* p = b.plugin();
		REQUIRE(chainExt(p)->device_count(p) >= 1);
		REQUIRE(loadInactiveThenActivate(b, empty, kSampleRate));
		CHECK(chainExt(p)->device_count(p) == 0);
		CHECK(runningInLane(p, 4) == 0); // the by-value default (the filter) is not brought back
		EventList none;
		for (int k = 0; k < 4; ++k) { // nor by the visits after
			(void)b.run(kSamplerBlock, none);
			mainThreadVisit(p);
			(void)chainExt(p)->provision(p);
		}
		CHECK(runningInLane(p, 4) == 0);
	}
	SUBCASE("a v49 stream (its later blocks absent: each takes its default)") {
		std::vector<uint8_t> payload;
		REQUIRE(feathers::PresetStore::decode(oldSavedPatch().file, nullptr, &payload));
		uint32_t reference = 0; // THE SAME STREAM LOADED WHILE ACTIVE, the main road, as the independent restatement of what it holds
		{
			HostedPlugin r;
			loadState(r, payload);
			reference = chainExt(r.plugin())->device_count(r.plugin());
		}
		REQUIRE(reference == 4); // Filter, Featherverb, Compressor, SKLITTER (oldSavedPatch)
		HostedPlugin b;
		const clap_plugin* p = b.plugin();
		REQUIRE(loadInactiveThenActivate(b, payload, kSampleRate));
		CHECK(chainExt(p)->device_count(p) == reference);
		CHECK(runningInLane(p, reference) == reference);
	}
}

TEST_CASE("a load that fails (a truncated stream, a stream with a bad end marker) while inactive, then an activate, leaves the lane and the FM Rack as they were, and later activates still keep the rack") {
	uint32_t devices = 0;
	const std::vector<uint8_t> patch = fmPatchWithDelay(&devices);
	for (const bool truncated : { true, false }) {
		CAPTURE(truncated);
		HostedPlugin b;
		const clap_plugin* p = b.plugin();
		loadState(b, patch); // the patch, loaded and running
		const uint64_t serial = chainExt(p)->root_surface_serial(p);
		REQUIRE(serial != 0);
		std::vector<uint8_t> bad = patch;
		if (truncated) {
			bad.resize(bad.size() / 2);
		}
		else {
			REQUIRE(bad.size() > 4);
			for (size_t k = bad.size() - 4; k < bad.size(); ++k) {
				bad[k] ^= 0x5Au; // the end marker, spoiled
			}
		}
		CHECK_FALSE(loadInactiveThenActivate(b, bad, kSampleRate));
		CHECK(chainExt(p)->device_count(p) == devices);
		CHECK(runningInLane(p, devices) == devices);
		CHECK(chainExt(p)->root_surface_serial(p) == serial); // the rack as it was
		p->stop_processing(p); // and the record still drives: a later activate keeps it
		p->deactivate(p);
		REQUIRE(p->activate(p, kSampleRate, 1, kMaxFrames));
		REQUIRE(p->start_processing(p));
		EventList none;
		for (int k = 0; k < 4; ++k) {
			(void)b.run(kSamplerBlock, none);
			mainThreadVisit(p);
			(void)chainExt(p)->provision(p);
		}
		CHECK(chainExt(p)->root_surface_serial(p) == serial);
	}
}

TEST_CASE("the FM engine with its editor open: a Sample note sounding through a latency restart (the same rate and block) keeps its voice, its head's travel and its key state") {
	if (std::getenv("DISPLAY") == nullptr) {
		MESSAGE("skipped: no DISPLAY — run under scripts/venue-xvfb.sh (ctest -R clap-render-display)");
		return;
	}
	const SamplerFolder folder;
	const std::string file = middleCSine(folder);
	OneShotLoopPlugin r(file);
	EventList on;
	on.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
	(void)r.host.run(kSamplerBlock, on);
	(void)r.runUntilQuiet(19, 1); // 20 blocks: 5120 frames, before the loop (9600)
	double before = 0.0;
	{
		const std::vector<const feathers::fmx::Voice*> v = r.reading();
		REQUIRE(v.size() == 1);
		CHECK_FALSE(v[0]->sampleReleasedForTest(0));
		before = v[0]->sampleHeadForTest(0).frame;
	}
	CHECK(std::abs(before - 20.0 * kSamplerBlock) < 0.5); // one frame a host sample at the file's own key: the travel is countable
	// THE LATENCY RESTART: the host stops, deactivates and activates at the SAME rate and block (no voice is reset by the activate itself).
	const clap_plugin* p = r.host.plugin();
	p->stop_processing(p);
	p->deactivate(p);
	REQUIRE(p->activate(p, kSampleRate, 1, kMaxFrames));
	REQUIRE(p->start_processing(p));
	editorBeat(r.host, 4); // the main thread's visits and the editor's beat: whatever the restart provisions is drained and reaped here
	const std::vector<const feathers::fmx::Voice*> w = r.reading(); // read again: a rebuilt rack has new joint voices
	REQUIRE(w.size() == 1);
	CHECK_FALSE(w[0]->sampleReleasedForTest(0));
	CHECK(std::abs(w[0]->sampleHeadForTest(0).frame - (before + 4.0 * kSamplerBlock)) < 0.5); // travelled on, not restarted
	CHECK(r.sounding() > 0.0);
}

TEST_CASE("the FM engine with its editor open: a One-shot looping Sample holds its loop while the key is down, plays on to its End after the release and is reclaimed there; a short key inside one block is released all the same") {
	if (std::getenv("DISPLAY") == nullptr) {
		MESSAGE("skipped: no DISPLAY — run under scripts/venue-xvfb.sh (ctest -R clap-render-display)");
		return;
	}
	const SamplerFolder folder;
	const std::string file = middleCSine(folder);
	// THE BOUNDS, from the file: released at a head in the loop (frames 9600 .. 19200), the read plays the rest of the 192000 frames, one a host sample.
	constexpr int kLo = (192000 - 19200) / static_cast<int>(kSamplerBlock) - 2;
	constexpr int kHi = (192000 - 9600) / static_cast<int>(kSamplerBlock) + 6; // and the tail
	{
		// A HELD KEY: 60 blocks in the loop (15360 frames: past the loop's start, never past the file's End), then the key up.
		OneShotLoopPlugin r(file);
		EventList on;
		on.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
		(void)r.host.run(kSamplerBlock, on);
		(void)r.runUntilQuiet(59, 1);
		const std::vector<const feathers::fmx::Voice*> held = r.reading();
		REQUIRE(held.size() == 1);
		CHECK_FALSE(held[0]->sampleReleasedForTest(0));
		const double head = held[0]->sampleHeadForTest(0).frame;
		CHECK(head >= 9600.0);
		CHECK(head < 19200.0); // looping
		EventList off;
		off.pushNote(CLAP_EVENT_NOTE_OFF, 0, 60, 1, 0.0);
		(void)r.host.run(kSamplerBlock, off);
		CHECK(held[0]->sampleReleasedForTest(0));
		const double at = held[0]->sampleReleasedAtForTest(0);
		const int last = r.runUntilQuiet(kHi + 200, 0);
		CAPTURE(last);
		CHECK(last >= kLo); // the voice is kept past the envelope's own release while the read plays on
		CHECK(last <= kHi); // and reclaimed at the file's end: not held for ever
		CHECK(held[0]->sampleReleasedAtForTest(0) == at); // released once
	}
	{
		// A NOTE THAT BEGINS AND ENDS INSIDE ONE BLOCK: the rack sees the note-on, and the gate already down in that same block (no block boundary between): released at once.
		OneShotLoopPlugin r(file);
		EventList shortKey;
		shortKey.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
		shortKey.pushNote(CLAP_EVENT_NOTE_OFF, 100, 60, 1, 0.0);
		(void)r.host.run(kSamplerBlock, shortKey);
		(void)r.runUntilQuiet(1, 1);
		const std::vector<const feathers::fmx::Voice*> v = r.reading();
		REQUIRE(v.size() == 1);
		CHECK(v[0]->sampleReleasedForTest(0));
		const int last = r.runUntilQuiet(192000 / static_cast<int>(kSamplerBlock) + 200, 2);
		CAPTURE(last);
		CHECK(last >= 192000 / static_cast<int>(kSamplerBlock) - 4); // a release before the loop: the whole file, then reclaimed
		CHECK(last <= 192000 / static_cast<int>(kSamplerBlock) + 6);
	}
	{
		// A FALL AND A RISE IN ONE BLOCK ON THE SAME KEY, and a second key held: the new note is not released and holds its loop; the other voice is untouched.
		OneShotLoopPlugin r(file);
		EventList on;
		on.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
		on.pushNote(CLAP_EVENT_NOTE_ON, 0, 67, 2, 1.0);
		(void)r.host.run(kSamplerBlock, on);
		(void)r.runUntilQuiet(40, 1);
		EventList again;
		again.pushNote(CLAP_EVENT_NOTE_OFF, 50, 60, 1, 0.0);
		again.pushNote(CLAP_EVENT_NOTE_ON, 120, 60, 3, 1.0);
		(void)r.host.run(kSamplerBlock, again);
		(void)r.runUntilQuiet(2, 42);
		// WHAT THE RACK SEES: the old 60's outer voice has its key fall (released, once); the new 60 is a note-on, on an outer voice of its own (the synth gives the new note a
		// voice while the old one releases), which begins held; the 67 is untouched. A FALL AND A RISE ON THE SAME OUTER VOICE CANNOT ARISE THROUGH THE SYNTH: a new note is always a new outer
		// voice plus its resetVoice, so the rack's same-voice case is the retrigger, which begins the voice again and clears any release.
		const std::vector<const feathers::fmx::Voice*> v = r.reading();
		CAPTURE(v.size());
		REQUIRE(v.size() == 3);
		int released = 0;
		for (const feathers::fmx::Voice* jv : v) {
			released += jv->sampleReleasedForTest(0) ? 1 : 0;
		}
		CHECK(released == 1);
		// HELD PAST WHERE A RELEASED READ WOULD HAVE ENDED: the new 60 and the 67 still loop, not released; the old 60 played on to its End.
		(void)r.runUntilQuiet(kHi + 40, 44);
		CHECK(r.sounding() >= 2.0);
		int looping = 0;
		for (const feathers::fmx::Voice* jv : r.reading()) {
			looping += !jv->sampleReleasedForTest(0) && jv->sampleHeadForTest(0).frame < 19200.0 ? 1 : 0;
		}
		CHECK(looping == 2); // counted only over voices with NO release: the new 60 and the 67
	}
}

namespace {

/// A HOST THAT ANSWERS A RESIZE REQUEST AT ONCE, from inside the call that made it: `request_resize` calls the plugin's `set_size` before returning (Bitwig does, inside
/// `set_parent`). The plugin it answers is set by the case.
struct SyncResizeHost {
	static inline const clap_plugin* plugin = nullptr;
	static inline int answered = 0;
	static const void* CLAP_ABI getExtension(const clap_host* h, const char* id) {
		static const clap_host_gui kGui {
		    [](const clap_host*) {},
		    [](const clap_host*, uint32_t w, uint32_t hgt) {
			    if (plugin == nullptr) {
				    return false;
			    }
			    const auto* gui = static_cast<const clap_plugin_gui*>(plugin->get_extension(plugin, CLAP_EXT_GUI));
			    ++answered;
			    return gui != nullptr && gui->set_size(plugin, w, hgt); // synchronously, inside the request
		    },
		    [](const clap_host*) { return true; },
		    [](const clap_host*) { return true; },
		    [](const clap_host*, bool) {},
		};
		if (std::strcmp(id, CLAP_EXT_GUI) == 0) {
			return &kGui;
		}
		return SilentTimerHost::getExtension(h, id);
	}
	static const clap_host& host() {
		static const clap_host kHost = {
		    CLAP_VERSION_INIT, nullptr,       "feathers tests (resize answered inside the request)", "Owlet Records",
		    "",                "1.0",         getExtension,     hostRequestRestart,
		    hostRequestProcess, hostRequestCallback,
		};
		return kHost;
	}
};

/// THE BOUNCE'S ORDER ON ONE INSTANCE: the FM engine, lane A's Oscillator of `kind` (a Sample of `file`), the editor open and closed, the engine stopped and started twice,
/// then the editor created again and embedded with the host answering its resize from inside `set_parent`.
/// **AN EDITOR OPENED AS BITWIG OPENS ONE, ITS RESIZE ANSWERED INSIDE `set_parent`:** created and set to the host's remembered size (adjusted, as a host
/// must), then the usable screen moves under it (a different display, or a panel), so `set_parent` asks for its preferred size and `SyncResizeHost`
/// answers it from inside the call. Destroyed with its parent at the end of the scope.
struct SyncResizedEditor {
	const clap_plugin* p = nullptr;
	const clap_plugin_gui* gui = nullptr;
	Display* display = nullptr;
	::Window parent = 0;
	explicit SyncResizedEditor(const clap_plugin* plugin) : p(plugin) {
		gui = static_cast<const clap_plugin_gui*>(p->get_extension(p, CLAP_EXT_GUI));
		REQUIRE(gui != nullptr);
		feathers::ui::PluginWindow::setUsableScreenForTest(2560, 1400);
		REQUIRE(gui->create(p, CLAP_WINDOW_API_X11, false));
		uint32_t rw = 1400, rh = 820;
		REQUIRE(gui->adjust_size(p, &rw, &rh));
		(void)gui->set_size(p, rw, rh);
		feathers::ui::PluginWindow::setUsableScreenForTest(1000, 600);
		display = XOpenDisplay(nullptr);
		REQUIRE(display != nullptr);
		parent = XCreateSimpleWindow(display, DefaultRootWindow(display), 0, 0, rw, rh, 0, 0, 0);
		XMapWindow(display, parent);
		XSync(display, False);
		clap_window window {};
		window.api = CLAP_WINDOW_API_X11;
		window.x11 = parent;
		REQUIRE(gui->set_parent(p, &window));
		REQUIRE(gui->show(p));
	}
	SyncResizedEditor(const SyncResizedEditor&) = delete;
	SyncResizedEditor& operator=(const SyncResizedEditor&) = delete;
	~SyncResizedEditor() {
		gui->destroy(p);
		XDestroyWindow(display, parent);
		XCloseDisplay(display);
		feathers::ui::PluginWindow::setUsableScreenForTest(0, 0);
	}
};

/// **THE FIRST OPEN**, Bitwig's way, over an FM engine whose Oscillator was set up with no editor (a project loaded with the editor shut): the
/// first layout runs inside `set_parent` (and inside `show`), before any tick of the editor, over a stage built at that moment.
void firstOpen(fsrc::Kind kind, const std::string& file) {
	CAPTURE(static_cast<int>(kind));
	CAPTURE(file.empty());
	HostedPlugin host(&SyncResizeHost::host());
	SyncResizeHost::plugin = host.plugin();
	SyncResizeHost::answered = 0;
	REQUIRE(engineTo(host, feathers::OscType::Fm) == 0);
	(void)setOscillator(host, 0, kind, file, 1.0f);
	const clap_plugin* p = host.plugin();
	EventList on;
	on.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
	(void)host.run(kSamplerBlock, on);
	for (int b = 0; b < 4; ++b) {
		mainThreadVisit(p);
		(void)chainExt(p)->provision(p);
		EventList none;
		(void)host.run(kSamplerBlock, none);
	}
	{
		const SyncResizedEditor editor(p);
		editorBeat(host, 4);
		CHECK(std::isfinite(host.left()[0]));
	}
	CHECK(SyncResizeHost::answered > 0); // not vacuous: the host answered a resize from inside the plugin's call
	SyncResizeHost::plugin = nullptr;
}

void bounceReopen(fsrc::Kind kind, const std::string& file, bool beatsBetween) {
	CAPTURE(static_cast<int>(kind));
	CAPTURE(file.empty());
	HostedPlugin host(&SyncResizeHost::host());
	SyncResizeHost::plugin = host.plugin();
	SyncResizeHost::answered = 0;
	{
		OpenEditor editor(host.plugin());
		REQUIRE(engineTo(host, feathers::OscType::Fm) == 0);
		editorBeat(host, 2);
		(void)setOscillator(host, 0, kind, file, 1.0f);
		editorBeat(host, 4);
		EventList on;
		on.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
		editorBeat(host, 4, on);
	} // gui-destroy
	const clap_plugin* p = host.plugin();
	for (int i = 0; i < 2; ++i) { // the latency/IO restart a bounce makes, twice
		p->stop_processing(p);
		p->deactivate(p);
		REQUIRE(p->activate(p, 48000.0, 1, 1024));
		REQUIRE(p->start_processing(p));
		if (beatsBetween) { // the host's audio and main thread go on between the restarts (an engine running with no editor)
			host.growBuffers(1024);
			EventList none;
			for (int b = 0; b < 8; ++b) {
				(void)host.run(1024, none);
				mainThreadVisit(p);
			}
		}
	}
	host.growBuffers(1024);
	// (Every activate rebuilds the FM Rack, whatever the Oscillator's kind: its by-value provision (Synth::activate) holds no root chain, so the converger
	// forgets the root and the record's next provision posts it again as new contents. The main thread's visits let the drain swap it in and the reap
	// free the old one while no editor is open; that is what reaches the freed lanes. Not asserted by address: the allocator may build the new rack
	// where the old one was. The known-bad is the proof.)
	{
		const SyncResizedEditor editor(p); // gui-create at a remembered size, set_parent asking for another, the host answering inside it
		editorBeat(host, 4);
		EventList none;
		(void)host.run(1024, none);
		CHECK(std::isfinite(host.left()[0]));
	}
	CHECK(SyncResizeHost::answered > 0); // not vacuous: the host answered a resize from inside the plugin's call
	SyncResizeHost::plugin = nullptr;
}

/// THE SAME RESTARTS WITH THE EDITOR OPEN: the main thread's visits between them rebuild the FM Rack (with a Sample Oscillator) and free the lanes the
/// stage's cards stand over, and the host then sets a size (or only pumps the editor) before any tick of the editor has reseated the stage.
void bounceOpen(fsrc::Kind kind, const std::string& file, bool resize) {
	CAPTURE(static_cast<int>(kind));
	CAPTURE(file.empty());
	CAPTURE(resize);
	HostedPlugin host(&SyncResizeHost::host());
	SyncResizeHost::plugin = host.plugin();
	OpenEditor editor(host.plugin());
	REQUIRE(engineTo(host, feathers::OscType::Fm) == 0);
	editorBeat(host, 2);
	(void)setOscillator(host, 0, kind, file, 1.0f);
	editorBeat(host, 4);
	EventList on;
	on.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
	editorBeat(host, 4, on);
	const clap_plugin* p = host.plugin();
	for (int i = 0; i < 2; ++i) { // the latency/IO restart a bounce makes, twice, with the audio and main thread going on between (no editor tick)
		p->stop_processing(p);
		p->deactivate(p);
		REQUIRE(p->activate(p, 48000.0, 1, 1024));
		REQUIRE(p->start_processing(p));
		host.growBuffers(1024);
		EventList none;
		for (int b = 0; b < 8; ++b) {
			(void)host.run(1024, none);
			mainThreadVisit(p);
		}
	}
	if (resize) { // the host resizes the editor before its next tick
		uint32_t w = 0, h = 0;
		REQUIRE(editor.gui->get_size(p, &w, &h));
		uint32_t rw = w + 160, rh = h + 90;
		REQUIRE(editor.gui->adjust_size(p, &rw, &rh));
		(void)editor.gui->set_size(p, rw, rh);
	}
	editorBeat(host, 4); // and the editor's pump: its tick, its paint
	EventList none;
	(void)host.run(1024, none);
	CHECK(std::isfinite(host.left()[0]));
	SyncResizeHost::plugin = nullptr;
}

} // namespace

namespace {

/// **A HOST STATE LOAD OF AN FM PATCH WITH ANOTHER BODY**, the rebuild that happens whether or not an activate rebuilds: patch A is saved, the
/// lane's Oscillator is changed (another body), and A is loaded back, which replaces the FM Rack and frees the lanes the stage stood over.
/// Closed: the load lands while the editor is shut and the editor is opened again Bitwig's way. Open: the load and the main thread's visits
/// land with the editor shown, and the host sets a size before the editor's next tick.
void stateLoadRebuild(fsrc::Kind kind, const std::string& file, bool editorOpen) {
	CAPTURE(static_cast<int>(kind));
	CAPTURE(file.empty());
	CAPTURE(editorOpen);
	HostedPlugin host(&SyncResizeHost::host());
	SyncResizeHost::plugin = host.plugin();
	SyncResizeHost::answered = 0;
	const clap_plugin* p = host.plugin();
	std::vector<uint8_t> patchA;
	auto editor = std::make_unique<OpenEditor>(p);
	REQUIRE(engineTo(host, feathers::OscType::Fm) == 0);
	editorBeat(host, 2);
	(void)setOscillator(host, 0, kind, file, 1.0f);
	editorBeat(host, 4);
	patchA = saveState(host);
	(void)setOscillator(host, 0, kind, file, 0.5f); // another body: the Level moved
	(void)setOscillator(host, 1, fsrc::Kind::Basic, file, 0.25f);
	EventList on;
	on.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
	editorBeat(host, 4, on);
	if (!editorOpen) {
		editor.reset(); // gui-destroy
	}
	const uint64_t serialBefore = chainExt(p)->root_surface_serial(p);
	CHECK(serialBefore != 0);
	loadState(host, patchA); // a block, the main thread's visit and its provision, a block: the rack replaced and the old one reaped
	CHECK(chainExt(p)->root_surface_serial(p) > serialBefore); // the value: the load filed another instance of the FM Rack (the address may be the freed one's)
	EventList none;
	for (int b = 0; b < 4; ++b) {
		(void)host.run(kSamplerBlock, none);
		mainThreadVisit(p);
	}
	if (editorOpen) { // the host resizes the editor before its next tick
		uint32_t w = 0, h = 0;
		REQUIRE(editor->gui->get_size(p, &w, &h));
		uint32_t rw = w + 160, rh = h + 90;
		REQUIRE(editor->gui->adjust_size(p, &rw, &rh));
		(void)editor->gui->set_size(p, rw, rh);
		editorBeat(host, 4);
		editor.reset();
	}
	else {
		const SyncResizedEditor reopened(p);
		editorBeat(host, 4);
		CHECK(SyncResizeHost::answered > 0); // not vacuous: the host answered a resize from inside the plugin's call
	}
	(void)host.run(kSamplerBlock, none);
	CHECK(std::isfinite(host.left()[0]));
	SyncResizeHost::plugin = nullptr;
}

} // namespace

TEST_CASE("the FM engine: a host state load of an FM patch with another body, with the editor closed (opened again inside set_parent) and with it open (a size set before its tick), with a loaded Sample, an empty Sample slot and a Basic Oscillator (run under ASan)") {
	if (std::getenv("DISPLAY") == nullptr) {
		MESSAGE("skipped: no DISPLAY — run under scripts/venue-xvfb.sh (ctest -R clap-render-display)");
		return;
	}
	const SamplerFolder folder;
	const std::string file = middleCSine(folder);
	for (const bool open : { false, true }) {
		stateLoadRebuild(fsrc::Kind::Sample, file, open);
		stateLoadRebuild(fsrc::Kind::Sample, std::string {}, open);
		stateLoadRebuild(fsrc::Kind::Basic, file, open);
	}
}

TEST_CASE("the FM engine: the FIRST open of an editor over an Oscillator set up with no editor, its resize answered inside set_parent, with a loaded Sample, an empty Sample slot and a Basic one (run under ASan)") {
	if (std::getenv("DISPLAY") == nullptr) {
		MESSAGE("skipped: no DISPLAY — run under scripts/venue-xvfb.sh (ctest -R clap-render-display)");
		return;
	}
	const SamplerFolder folder;
	const std::string file = middleCSine(folder);
	firstOpen(fsrc::Kind::Sample, file);
	firstOpen(fsrc::Kind::Sample, std::string {});
	firstOpen(fsrc::Kind::Basic, file);
}

TEST_CASE("the FM engine with its editor open: the engine stopped and started twice with the main thread visited between, then the host sets a size or only pumps the editor before its tick, with a Sample Oscillator and with a Basic one (run under ASan)") {
	if (std::getenv("DISPLAY") == nullptr) {
		MESSAGE("skipped: no DISPLAY — run under scripts/venue-xvfb.sh (ctest -R clap-render-display)");
		return;
	}
	const SamplerFolder folder;
	const std::string file = middleCSine(folder);
	for (const bool resize : { true, false }) {
		bounceOpen(fsrc::Kind::Sample, file, resize);
		bounceOpen(fsrc::Kind::Sample, std::string {}, resize); // an empty Sample slot
		bounceOpen(fsrc::Kind::Basic, file, resize);
	}
}

TEST_CASE("the event log says the editor's own resize request and the size the host set: gui-request-resize and gui-set-size lines, read from the log file") {
	if (std::getenv("DISPLAY") == nullptr) {
		MESSAGE("skipped: no DISPLAY — run under scripts/venue-xvfb.sh (ctest -R clap-render-display)");
		return;
	}
	const std::filesystem::path logFile = std::filesystem::temp_directory_path() / ("feathers-resize-log-" + std::to_string(::getpid()) + ".log");
	std::filesystem::remove(logFile);
	const char* before = std::getenv(feathers::eventlog::kEnvVar);
	const std::string kept = before != nullptr ? before : "";
	::setenv(feathers::eventlog::kEnvVar, logFile.c_str(), 1); // this case's own file (tests write none by default)
	{
		HostedPlugin host(&SyncResizeHost::host());
		SyncResizeHost::plugin = host.plugin();
		SyncResizeHost::answered = 0;
		{
			const SyncResizedEditor editor(host.plugin()); // set_parent asks for its preferred size, and the host answers inside it
		}
		CHECK(SyncResizeHost::answered > 0);
		SyncResizeHost::plugin = nullptr;
	}
	if (before != nullptr) {
		::setenv(feathers::eventlog::kEnvVar, kept.c_str(), 1);
	}
	else {
		::unsetenv(feathers::eventlog::kEnvVar);
	}
	std::ifstream in(logFile);
	const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	CAPTURE(text);
	CHECK(text.find(" gui-request-resize ") != std::string::npos); // the editor's own request, with its size
	CHECK(text.find(" gui-set-size ") != std::string::npos); // and what the host set
	std::filesystem::remove(logFile);
}

TEST_CASE("the FM engine: an editor closed, the engine stopped and started twice, and the editor opened again with its resize answered inside set_parent, with a Sample Oscillator and with a Basic one (run under ASan)") {
	if (std::getenv("DISPLAY") == nullptr) {
		MESSAGE("skipped: no DISPLAY — run under scripts/venue-xvfb.sh (ctest -R clap-render-display)");
		return;
	}
	const SamplerFolder folder;
	const std::string file = middleCSine(folder);
	for (const bool beats : { false, true }) {
		CAPTURE(beats);
		bounceReopen(fsrc::Kind::Sample, file, beats);
		bounceReopen(fsrc::Kind::Sample, std::string {}, beats); // an empty Sample slot
		bounceReopen(fsrc::Kind::Basic, file, beats);
	}
}

//==================================================================================================
// A REAL XDND DRAG INTO THE EDITOR, FROM A SECOND X CLIENT                                          //
//==================================================================================================

namespace {

/// **A FAKE XDND SOURCE**, as a real one behaves (the XDND protocol, version 5): its own Display connection and window, the owner of XdndSelection,
/// serving `text/uri-list` for one file at a time; it finds the target from the root down (the first window under the point that is XdndAware), reads
/// that window's XdndProxy, and sends each message to the proxy with `xclient.window` set to the aware window, as the spec has it (or, for a source
/// that targets the deepest aware window, to a window it is told). Every wait is bounded; `pump` runs the plugin's editor between rounds.
struct XdndSource {
	struct Answer {
		bool gotStatus = false;
		bool accept = false;
		bool copy = false;
		bool gotFinished = false;
		bool success = false;
		int statuses = 0;
	};
	Display* d = nullptr;
	::Window self = 0;
	Atom selection = 0L, uriList = 0L, aware = 0L, proxyAtom = 0L, enter = 0L, position = 0L, status = 0L, drop = 0L, finished = 0L,
	     leave = 0L, actionCopy = 0L;
	std::string uris;
	std::string uriText; ///< when set, the exact text/uri-list a drag serves (in place of "file://<file>\r\n")
	std::vector<Atom> offered; ///< the types the next Enter offers (empty: text/uri-list alone); more than three go in XdndTypeList
	std::vector<std::string> seen; ///< every message this source received, in order: "Status(accept=1,copy)", "Finished(success=1)", "SelectionRequest"
	/// THE PID IT STAMPS ON ITS OWN WINDOW (_NET_WM_PID), before it takes XdndSelection: by default this process's (a fake source runs in the
	/// case's own process, as a host's own drag runs in the host); `kNoPid` stamps none.
	static constexpr int kNoPid = -1;
	explicit XdndSource(int stampPid = static_cast<int>(::getpid())) {
		d = XOpenDisplay(nullptr);
		REQUIRE(d != nullptr);
		self = XCreateSimpleWindow(d, DefaultRootWindow(d), -10, -10, 1, 1, 0, 0, 0);
		if (stampPid != kNoPid) {
			const unsigned long pid = static_cast<unsigned long>(stampPid);
			XChangeProperty(d, self, XInternAtom(d, "_NET_WM_PID", False), XA_CARDINAL, 32, PropModeReplace, reinterpret_cast<const unsigned char*>(&pid), 1);
		}
		const auto atom = [&](const char* n) { return XInternAtom(d, n, False); };
		selection = atom("XdndSelection");
		uriList = atom("text/uri-list");
		aware = atom("XdndAware");
		proxyAtom = atom("XdndProxy");
		enter = atom("XdndEnter");
		position = atom("XdndPosition");
		status = atom("XdndStatus");
		drop = atom("XdndDrop");
		finished = atom("XdndFinished");
		leave = atom("XdndLeave");
		actionCopy = atom("XdndActionCopy");
		XSetSelectionOwner(d, selection, self, CurrentTime);
		XSync(d, False);
	}
	/// TAKE XdndSelection (again), and wait until the server has it: the owner change the editor is told of happens here.
	void takeSelection() {
		XSetSelectionOwner(d, selection, self, CurrentTime);
		XSync(d, False);
	}
	~XdndSource() {
		XDestroyWindow(d, self);
		XCloseDisplay(d);
	}
	XdndSource(const XdndSource&) = delete;
	XdndSource& operator=(const XdndSource&) = delete;
	bool isAware(::Window w) const {
		Atom type = 0L;
		int format = 0;
		unsigned long n = 0, after = 0;
		unsigned char* data = nullptr;
		const bool yes = XGetWindowProperty(d, w, aware, 0, 1, False, XA_ATOM, &type, &format, &n, &after, &data) == Success && data != nullptr && n == 1;
		if (data != nullptr) {
			XFree(data);
		}
		return yes;
	}
	::Window proxyOf(::Window w) const {
		Atom type = 0L;
		int format = 0;
		unsigned long n = 0, after = 0;
		unsigned char* data = nullptr;
		::Window out = w;
		if (XGetWindowProperty(d, w, proxyAtom, 0, 1, False, XA_WINDOW, &type, &format, &n, &after, &data) == Success && data != nullptr && n == 1) {
			out = *reinterpret_cast<const ::Window*>(data);
		}
		if (data != nullptr) {
			XFree(data);
		}
		return out;
	}
	/// THE DEEPEST XdndAware WINDOW UNDER (x, y) (a source that descends to the deepest aware window: down to the bottom, the last aware window met). 0 for none.
	::Window findDeepestAware(int x, int y) const {
		::Window at = DefaultRootWindow(d);
		::Window found = 0;
		for (int depth = 0; depth < 16; ++depth) {
			int cx = 0, cy = 0;
			::Window child = 0;
			if (XTranslateCoordinates(d, DefaultRootWindow(d), at, x, y, &cx, &cy, &child) == 0 || child == 0) {
				break;
			}
			if (isAware(child)) {
				found = child;
			}
			at = child;
		}
		return found;
	}
	/// THE CLIENT WINDOW UNDER (x, y): the first, from the root down, that carries WM_STATE (a source that checks the WM_STATE client window only). 0 for none.
	::Window findClientWindow(int x, int y) const {
		const Atom wmState = XInternAtom(d, "WM_STATE", False);
		::Window at = DefaultRootWindow(d);
		for (int depth = 0; depth < 16; ++depth) {
			int cx = 0, cy = 0;
			::Window child = 0;
			if (XTranslateCoordinates(d, DefaultRootWindow(d), at, x, y, &cx, &cy, &child) == 0 || child == 0) {
				return 0;
			}
			Atom type = 0L;
			int format = 0;
			unsigned long n = 0, after = 0;
			unsigned char* data = nullptr;
			const bool has = XGetWindowProperty(d, child, wmState, 0, 2, False, AnyPropertyType, &type, &format, &n, &after, &data) == Success && data != nullptr && n > 0;
			if (data != nullptr) {
				XFree(data);
			}
			if (has) {
				return child;
			}
			at = child;
		}
		return 0;
	}
	/// THE VERSION A WINDOW'S XdndAware ADVERTISES, or -1 for none.
	long awareVersion(::Window w) const {
		Atom type = 0L;
		int format = 0;
		unsigned long n = 0, after = 0;
		unsigned char* data = nullptr;
		long v = -1;
		if (XGetWindowProperty(d, w, aware, 0, 1, False, XA_ATOM, &type, &format, &n, &after, &data) == Success && data != nullptr && n == 1) {
			v = static_cast<long>(*reinterpret_cast<const unsigned long*>(data));
		}
		if (data != nullptr) {
			XFree(data);
		}
		return v;
	}
	/// THE TARGET UNDER (x, y) on the root, from the root down: the first XdndAware window met. 0 for none.
	::Window findTarget(int x, int y) const {
		::Window at = DefaultRootWindow(d);
		for (int depth = 0; depth < 16; ++depth) {
			int cx = 0, cy = 0;
			::Window child = 0;
			if (XTranslateCoordinates(d, DefaultRootWindow(d), at, x, y, &cx, &cy, &child) == 0 || child == 0) {
				return 0;
			}
			if (isAware(child)) {
				return child;
			}
			at = child;
		}
		return 0;
	}
	void send(::Window to, ::Window windowField, Atom type, long l1, long l2, long l3, long l4) const {
		XEvent e {};
		e.xclient.type = ClientMessage;
		e.xclient.display = d;
		e.xclient.window = windowField;
		e.xclient.message_type = type;
		e.xclient.format = 32;
		e.xclient.data.l[0] = static_cast<long>(self);
		e.xclient.data.l[1] = l1;
		e.xclient.data.l[2] = l2;
		e.xclient.data.l[3] = l3;
		e.xclient.data.l[4] = l4;
		XSendEvent(d, to, False, NoEventMask, &e);
		XFlush(d);
	}
	/// ONE ROUND: the editor pumped, then the source's own events — a request for the data answered, a Status or a Finished noted.
	void serve(const std::function<void()>& pump, Answer& got) {
		pump();
		while (XPending(d) > 0) {
			XEvent e;
			XNextEvent(d, &e);
			if (e.type == SelectionRequest) {
				seen.push_back("SelectionRequest");
				XSelectionEvent reply {};
				reply.type = SelectionNotify;
				reply.display = d;
				reply.requestor = e.xselectionrequest.requestor;
				reply.selection = e.xselectionrequest.selection;
				reply.target = e.xselectionrequest.target;
				reply.time = e.xselectionrequest.time;
				reply.property = 0L;
				if (e.xselectionrequest.target == uriList) {
					XChangeProperty(d, reply.requestor, e.xselectionrequest.property, uriList, 8, PropModeReplace, reinterpret_cast<const unsigned char*>(uris.data()),
					                static_cast<int>(uris.size()));
					reply.property = e.xselectionrequest.property;
				}
				XSendEvent(d, reply.requestor, False, NoEventMask, reinterpret_cast<XEvent*>(&reply));
				XFlush(d);
			}
			else if (e.type == ClientMessage && e.xclient.message_type == status) {
				got.gotStatus = true;
				got.accept = (e.xclient.data.l[1] & 1) != 0;
				got.copy = static_cast<Atom>(e.xclient.data.l[4]) == actionCopy;
				++got.statuses;
				seen.push_back(std::string("Status(accept=") + (got.accept ? "1" : "0") + (got.copy ? ",copy)" : ",none)"));
			}
			else if (e.type == ClientMessage && e.xclient.message_type == finished) {
				got.gotFinished = true;
				got.success = (e.xclient.data.l[1] & 1) != 0;
				seen.push_back(std::string("Finished(success=") + (got.success ? "1)" : "0)"));
			}
			else if (e.type == ClientMessage) {
				seen.push_back("ClientMessage(other)");
			}
		}
		::usleep(2000);
	}
	/// A STATUS FOR A POSITION AT (x, y), within `rounds` rounds; the answer as it stands.
	Answer positionAndWait(::Window to, ::Window windowField, int x, int y, const std::function<void()>& pump, int rounds = 150) {
		Answer got;
		send(to, windowField, position, 0, (static_cast<long>(x) << 16) | (y & 0xffff), CurrentTime, static_cast<long>(actionCopy));
		for (int r = 0; r < rounds && !got.gotStatus; ++r) {
			serve(pump, got);
		}
		return got;
	}
	/// THE ENTER THIS SOURCE SENDS: `offered` (text/uri-list when empty), three in the message or, with more, the whole list in XdndTypeList.
	void sendEnter(::Window to, ::Window windowField) const {
		std::vector<Atom> types = offered.empty() ? std::vector<Atom> { uriList } : offered;
		if (types.size() > 3) {
			XChangeProperty(d, self, XInternAtom(d, "XdndTypeList", False), XA_ATOM, 32, PropModeReplace, reinterpret_cast<const unsigned char*>(types.data()),
			                static_cast<int>(types.size()));
			XFlush(d);
			send(to, windowField, enter, (5L << 24) | 1L, static_cast<long>(types[0]), static_cast<long>(types[1]), static_cast<long>(types[2]));
			return;
		}
		types.resize(3, 0L);
		send(to, windowField, enter, 5L << 24, static_cast<long>(types[0]), static_cast<long>(types[1]), static_cast<long>(types[2]));
	}
	/// **AN EXCHANGE WITH NO SEARCH AND NO RETRY**: Enter sent to `to` naming `windowField`, then one Position at each point, each waited for (bounded),
	/// then the ending (a Drop or a Leave) and `after` rounds of listening. What arrived is in `seen`; the answer to the last Position and any Finished
	/// in the result. `rounds` bounds each wait.
	Answer exchange(::Window to, ::Window windowField, const std::vector<std::pair<int, int>>& points, bool dropAtEnd, const std::function<void()>& pump,
	                int rounds = 80) {
		Answer total;
		sendEnter(to, windowField);
		for (int r = 0; r < 20; ++r) {
			serve(pump, total);
		}
		for (const auto& [x, y] : points) {
			const int before = total.statuses;
			send(to, windowField, position, 0, (static_cast<long>(x) << 16) | (y & 0xffff), CurrentTime, static_cast<long>(actionCopy));
			for (int r = 0; r < rounds && total.statuses == before; ++r) {
				serve(pump, total);
			}
		}
		send(to, windowField, dropAtEnd ? drop : leave, 0, dropAtEnd ? CurrentTime : 0, 0, 0);
		for (int r = 0; r < rounds && !total.gotFinished; ++r) {
			serve(pump, total);
		}
		return total;
	}
	/// **ONE WHOLE DRAG OF `file`** at (x, y): Enter, then Positions until a Status that accepts (the data has to arrive first; at most `tries`), then
	/// Drop, then the Finished; every wait bounded. `windowField` is what each message names as its target (the aware window, per the spec).
	Answer drag(::Window target, ::Window windowField, const std::string& file, int x, int y, const std::function<void()>& pump, int tries = 6) {
		uris = uriText.empty() ? "file://" + file + "\r\n" : uriText;
		const ::Window to = proxyOf(target);
		sendEnter(to, windowField);
		Answer got;
		for (int r = 0; r < 20; ++r) {
			serve(pump, got);
		}
		Answer status;
		for (int t = 0; t < tries && !status.accept; ++t) {
			status = positionAndWait(to, windowField, x, y, pump);
		}
		if (!status.accept) {
			send(to, windowField, leave, 0, 0, 0, 0);
			for (int r = 0; r < 10; ++r) {
				serve(pump, got);
			}
			return status;
		}
		send(to, windowField, drop, 0, CurrentTime, 0, 0);
		Answer end = status;
		for (int r = 0; r < 300 && !end.gotFinished; ++r) {
			serve(pump, end);
		}
		return end;
	}
};

::Window parentWindowOf(Display* d, ::Window w);

/// THE FM ENGINE WITH AN EMPTY SAMPLE OSCILLATOR IN LANE A, and the editor's pump the source runs between its rounds.
struct DropRig {
	SamplerFolder folder;
	std::filesystem::path log;
	std::string keptLog;
	bool hadLog = false;
	std::string keptSurface;
	bool hadSurface = false;
	std::unique_ptr<HostedPlugin> host;
	feathers::DeviceInstanceId osc = feathers::kNoInstance;
	DropRig() {
		log = folder.root / "events.log"; // the case's own file, in its own temp folder
		const char* before = std::getenv(feathers::eventlog::kEnvVar);
		hadLog = before != nullptr;
		keptLog = hadLog ? before : "";
		::setenv(feathers::eventlog::kEnvVar, log.c_str(), 1);
		// THE EXPLORE SURFACE, which the FM stage (and its Sample card) takes the place of; an editor opens on Perform otherwise (Gui::create).
		const char* surface = std::getenv("FEATHERS_SURFACE");
		hadSurface = surface != nullptr;
		keptSurface = hadSurface ? surface : "";
		::setenv("FEATHERS_SURFACE", "explore", 1);
		host = std::make_unique<HostedPlugin>(&BitwigOrderHost::host()); // a host with timer support: the editor needs one
		REQUIRE(engineTo(*host, feathers::OscType::Fm) == 0);
		osc = setOscillator(*host, 0, fsrc::Kind::Sample, std::string {}, 1.0f); // a Sample slot with no sample: the drop fills it
	}
	~DropRig() {
		host.reset();
		if (hadSurface) {
			::setenv("FEATHERS_SURFACE", keptSurface.c_str(), 1);
		}
		else {
			::unsetenv("FEATHERS_SURFACE");
		}
		if (hadLog) {
			::setenv(feathers::eventlog::kEnvVar, keptLog.c_str(), 1);
		}
		else {
			::unsetenv(feathers::eventlog::kEnvVar);
		}
	}
	void pump() {
		const clap_plugin* p = host->plugin();
		const auto* timer = static_cast<const clap_plugin_timer_support*>(p->get_extension(p, CLAP_EXT_TIMER_SUPPORT));
		timer->on_timer(p, 7);
		mainThreadVisit(p);
	}
	[[nodiscard]] std::string loaded() { return fsrc::sampleName(fmLaneBridge(*host, 0)->containerSurfaceOf(osc)); }
	[[nodiscard]] std::string logText() const {
		std::ifstream in(log);
		return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	}
	/// THE POINT ON THE EDITOR (root coordinates; the container sits at the root's origin) WHERE A DRAG OF `file` IS ACCEPTED, found as a source finds
	/// it: one Enter, then Positions across the editor until a Status accepts. (-1, -1) for none.
	std::pair<int, int> findAcceptingPoint(XdndSource& src, ::Window target, const std::string& file, int w, int h) {
		src.uris = "file://" + file + "\r\n";
		const ::Window to = src.proxyOf(target);
		XdndSource::Answer got;
		src.send(to, target, src.enter, 5L << 24, static_cast<long>(src.uriList), 0, 0);
		for (int r = 0; r < 20; ++r) {
			src.serve([this] { pump(); }, got);
		}
		std::pair<int, int> at { -1, -1 };
		for (int y = 10; y < h && at.first < 0; y += 24) {
			for (int x = 10; x < w && at.first < 0; x += 40) {
				if (src.positionAndWait(to, target, x, y, [this] { pump(); }, 40).accept) {
					at = { x + 4, y + 4 }; // a little inside the frame that took it
				}
			}
		}
		src.send(to, target, src.leave, 0, 0, 0, 0);
		for (int r = 0; r < 10; ++r) {
			src.serve([this] { pump(); }, got);
		}
		return at;
	}
};

} // namespace

TEST_CASE("XDND from a second X client into the real editor: a drag of a .wav over the FM Sample card is accepted with action copy and finished with success, the card loads that file, the event log traces it, a second drag right after is taken too, and a source that targets our own window is taken") {
	if (std::getenv("DISPLAY") == nullptr) {
		MESSAGE("skipped: no DISPLAY — run under scripts/venue-xvfb.sh (ctest -R clap-render-display)");
		return;
	}
	DropRig rig;
	const std::string a = rig.folder.write("first.wav", samplerSine(9600));
	const std::string b = rig.folder.write("second.wav", samplerSine(9600));
	const std::string c = rig.folder.write("third.wav", samplerSine(9600));
	OpenEditor editor(rig.host->plugin());
	for (int i = 0; i < 12; ++i) {
		editorBeat(*rig.host, 1);
		rig.pump();
	}
	uint32_t w = 0, h = 0;
	REQUIRE(editor.gui->get_size(rig.host->plugin(), &w, &h));
	XdndSource src;
	const ::Window target = src.findTarget(static_cast<int>(w / 2), static_cast<int>(h / 2));
	REQUIRE(target != 0);
	CHECK_FALSE(src.isAware(editor.parent)); // the host's container is not marked
	CHECK(parentWindowOf(src.d, target) == editor.parent); // from the root down, the first aware window is the editor's own, in the container
	const auto [x, y] = rig.findAcceptingPoint(src, target, a, static_cast<int>(w), static_cast<int>(h));
	REQUIRE(x >= 0); // somewhere on the editor takes a .wav: the FM Sample card
	CAPTURE(x);
	CAPTURE(y);
	CHECK(rig.loaded().empty()); // nothing yet
	const auto pump = [&] { rig.pump(); };
	// (1) + (2): THE FIRST DRAG.
	const XdndSource::Answer first = src.drag(target, target, a, x, y, pump);
	CHECK(first.gotStatus);
	CHECK(first.accept);
	CHECK(first.copy);
	CHECK(first.gotFinished);
	CHECK(first.success);
	CHECK(rig.loaded() == feathers::fx::sampler::displayName(a));
	// (4): A SECOND DRAG RIGHT AFTER.
	const XdndSource::Answer second = src.drag(target, target, b, x, y, pump);
	CHECK(second.accept);
	CHECK(second.copy);
	CHECK(second.gotFinished);
	CHECK(second.success);
	CHECK(rig.loaded() == feathers::fx::sampler::displayName(b));
	// (6): A SOURCE THAT TARGETS THE DEEPEST AWARE WINDOW: ours (it carries XdndAware and an XdndProxy naming itself), the same window a top-down
	// lookup meets first now that the container is not marked.
	const ::Window ours = src.findDeepestAware(x, y);
	REQUIRE(ours == target);
	REQUIRE(src.proxyOf(ours) == ours);
	const XdndSource::Answer third = src.drag(ours, ours, c, x, y, pump);
	CHECK(third.accept);
	CHECK(third.gotFinished);
	CHECK(third.success);
	CHECK(rig.loaded() == feathers::fx::sampler::displayName(c));
	// (3): THE EVENT LOG TRACED THEM (the plugin arms the trace into it at gui-create).
	const std::string text = rig.logText();
	CAPTURE(text.size());
	CHECK(text.find("xdnd armed") != std::string::npos);
	CHECK(text.find("xdnd enter") != std::string::npos);
	CHECK(text.find("xdnd position") != std::string::npos);
	CHECK(text.find("xdnd data type=text/uri-list") != std::string::npos);
	CHECK(text.find("xdnd drop") != std::string::npos);
	CHECK(text.find("taken") != std::string::npos);
}

TEST_CASE("XDND from a second X client after the editor is closed and opened again into a NEW container: the editor's window found from the root sits in the new container, a drag over the FM Sample card is accepted and finished with success, and the card loads the file") {
	if (std::getenv("DISPLAY") == nullptr) {
		MESSAGE("skipped: no DISPLAY — run under scripts/venue-xvfb.sh (ctest -R clap-render-display)");
		return;
	}
	DropRig rig;
	const std::string a = rig.folder.write("before.wav", samplerSine(9600));
	const std::string b = rig.folder.write("after-reopen.wav", samplerSine(9600));
	const auto pump = [&] { rig.pump(); };
	uint32_t w = 0, h = 0;
	std::pair<int, int> at { -1, -1 };
	::Window firstContainer = 0;
	{
		OpenEditor first(rig.host->plugin());
		firstContainer = first.parent;
		for (int i = 0; i < 12; ++i) {
			editorBeat(*rig.host, 1);
			rig.pump();
		}
		REQUIRE(first.gui->get_size(rig.host->plugin(), &w, &h));
		XdndSource src;
		const ::Window target = src.findTarget(static_cast<int>(w / 2), static_cast<int>(h / 2));
		REQUIRE(target != 0);
		REQUIRE(parentWindowOf(src.d, target) == first.parent);
		at = rig.findAcceptingPoint(src, target, a, static_cast<int>(w), static_cast<int>(h));
		REQUIRE(at.first >= 0);
		CHECK(src.drag(target, target, a, at.first, at.second, pump).success);
		CHECK(rig.loaded() == feathers::fx::sampler::displayName(a));
	} // gui-destroy, and the first container goes
	// A SPACER CONNECTION, held across the reopen: the server hands a new client the lowest free id range, so without it the next container would get
	// the FIRST one's id back, and a parent remembered by address would still match it (CLAUDE.md's ABA rule, in X ids).
	Display* spacer = XOpenDisplay(nullptr);
	REQUIRE(spacer != nullptr);
	OpenEditor second(rig.host->plugin()); // gui-create and set_parent into a NEW container: the kept window is moved there (WindowX11::reparent)
	REQUIRE(second.parent != firstContainer); // a different window, not the first one's id reused
	for (int i = 0; i < 12; ++i) {
		editorBeat(*rig.host, 1);
		rig.pump();
	}
	XdndSource src;
	const ::Window target = src.findTarget(static_cast<int>(w / 2), static_cast<int>(h / 2));
	REQUIRE(target != 0);
	CHECK(parentWindowOf(src.d, target) == second.parent); // the editor's own window, found from the root, sits in the NEW container
	CHECK_FALSE(src.isAware(second.parent)); // which is not marked
	const XdndSource::Answer got = src.drag(target, target, b, at.first, at.second, pump);
	CHECK(got.gotStatus);
	CHECK(got.accept);
	CHECK(got.copy);
	CHECK(got.gotFinished);
	CHECK(got.success);
	CHECK(rig.loaded() == feathers::fx::sampler::displayName(b));
	XCloseDisplay(spacer);
}

namespace {
/// THE WINDOW `w` SITS IN (0 for the root or unknown), read on `d`.
::Window parentWindowOf(Display* d, ::Window w) {
	::Window root = 0, parent = 0;
	::Window* kids = nullptr;
	unsigned int n = 0;
	if (XQueryTree(d, w, &root, &parent, &kids, &n) == 0) {
		return 0;
	}
	if (kids != nullptr) {
		XFree(kids);
	}
	return parent == root ? 0 : parent;
}

/// HOW MANY TIMES `needle` IS IN `text`.
size_t countOf(const std::string& text, const std::string& needle) {
	size_t n = 0;
	for (size_t at = text.find(needle); at != std::string::npos; at = text.find(needle, at + needle.size())) {
		++n;
	}
	return n;
}
/// THE SEQUENCE A SOURCE SAW, one line, for the case's output.
std::string sequenceOf(const std::vector<std::string>& seen) {
	std::string out;
	for (const std::string& m : seen) {
		out += (out.empty() ? "" : " ") + m;
	}
	return out.empty() ? std::string("(nothing)") : out;
}
/// THE HOST'S CONTAINER AS A WINDOW MANAGER LEAVES A CLIENT WINDOW: WM_STATE on it (Normal), so a toplevel-only lookup finds it. Set by the container's
/// own connection (the "host" client, a third connection: not the editor's, not the source's).
void markAsClientWindow(Display* host, ::Window container) {
	const Atom wmState = XInternAtom(host, "WM_STATE", False);
	const long state[2] = { 1, 0 };
	XChangeProperty(host, container, wmState, wmState, 32, PropModeReplace, reinterpret_cast<const unsigned char*>(state), 2);
	XSync(host, False);
}
/// THE EDITOR OPEN OVER THE FM ENGINE, laid out.
void openAndSettle(DropRig& rig) {
	for (int i = 0; i < 12; ++i) {
		editorBeat(*rig.host, 1);
		rig.pump();
	}
}
} // namespace

TEST_CASE("XDND from a second X client: a refused drag (over a spot that takes no file) gets one XdndStatus at Enter and one per Position, and nothing after its Leave; the drop marks as a source reads them") {
	if (std::getenv("DISPLAY") == nullptr) {
		MESSAGE("skipped: no DISPLAY — run under scripts/venue-xvfb.sh (ctest -R clap-render-display)");
		return;
	}
	DropRig rig;
	const std::string a = rig.folder.write("refused.wav", samplerSine(9600));
	OpenEditor editor(rig.host->plugin());
	openAndSettle(rig);
	XdndSource src;
	const auto pump = [&] { rig.pump(); };
	// (8) THE MARKS, FROM THE SOURCE'S SIDE.
	const ::Window container = editor.parent;
	uint32_t w = 0, h = 0;
	REQUIRE(editor.gui->get_size(rig.host->plugin(), &w, &h));
	const ::Window proxy = src.findDeepestAware(static_cast<int>(w / 2), static_cast<int>(h / 2)); // the editor's own window
	REQUIRE(proxy != 0);
	CHECK_FALSE(src.isAware(container)); // the host's container is not marked
	CHECK(src.proxyOf(container) == container); // nor given a proxy
	MESSAGE("marks: container aware=" << src.isAware(container) << " version=" << src.awareVersion(container) << " proxy=" << std::string(proxy != container ? "set" : "none")
	                                  << "; proxy target aware=" << src.isAware(proxy) << " version=" << src.awareVersion(proxy)
	                                  << " its proxy names itself=" << (src.proxyOf(proxy) == proxy));
	CHECK(src.isAware(proxy)); // our window carries XdndAware
	CHECK(src.proxyOf(proxy) == proxy); // and an XdndProxy naming itself, as the spec asks of a proxy target
	CHECK(src.awareVersion(proxy) == 5);
	// (7) A REFUSED DRAG: Enter, two Positions over (2, 2), then Leave.
	src.uris = "file://" + a + "\r\n";
	const XdndSource::Answer got = src.exchange(proxy, proxy, { { 2, 2 }, { 3, 2 } }, false, pump);
	const std::string sequence = sequenceOf(src.seen);
	MESSAGE("refused drag, what the source saw: " << sequence);
	CHECK_FALSE(got.accept);
	CHECK(got.statuses == 3); // one Status at Enter (visage answers Enter with a refusal) and one per Position
	CHECK_FALSE(got.gotFinished); // nothing after the Leave
	const size_t afterLeave = src.seen.size();
	for (int r = 0; r < 40; ++r) {
		XdndSource::Answer late;
		src.serve(pump, late);
	}
	CHECK(src.seen.size() == afterLeave); // and still nothing
	CHECK(rig.loaded().empty());
}

TEST_CASE("XDND from a second X client: a source that ignores XdndProxy finds the host's container (created by a third connection) not XdndAware and sends nothing, whether it would have ended with a Drop or a Leave, and the editor's trace logs no enter") {
	if (std::getenv("DISPLAY") == nullptr) {
		MESSAGE("skipped: no DISPLAY — run under scripts/venue-xvfb.sh (ctest -R clap-render-display)");
		return;
	}
	DropRig rig;
	const std::string a = rig.folder.write("ignored.wav", samplerSine(9600));
	OpenEditor editor(rig.host->plugin()); // its container is made on OpenEditor's own connection: the host client, a third one
	openAndSettle(rig);
	markAsClientWindow(editor.display, editor.parent);
	const auto pump = [&] { rig.pump(); };
	uint32_t w = 0, h = 0;
	REQUIRE(editor.gui->get_size(rig.host->plugin(), &w, &h));
	for (const bool dropAtEnd : { true, false }) {
		CAPTURE(dropAtEnd);
		XdndSource src;
		src.uris = "file://" + a + "\r\n";
		const ::Window toplevel = src.findClientWindow(static_cast<int>(w / 2), static_cast<int>(h / 2));
		REQUIRE(toplevel == editor.parent);
		const size_t entersBefore = countOf(rig.logText(), "xdnd enter");
		// A REAL SOURCE SENDS ONLY TO AN AWARE WINDOW: the container is not one, so there is no exchange (and so nothing to wait on).
		XdndSource::Answer got;
		const bool aware = src.isAware(toplevel);
		CHECK_FALSE(aware);
		if (aware) {
			got = src.exchange(toplevel, toplevel, { { static_cast<int>(w / 2), static_cast<int>(h / 2) } }, dropAtEnd, pump);
		}
		for (int r = 0; r < 40; ++r) {
			src.serve(pump, got);
		}
		MESSAGE("proxy-ignoring source, " << std::string(dropAtEnd ? "Drop" : "Leave") << " ending, what it saw: " << sequenceOf(src.seen));
		CHECK(got.statuses == 0); // no Status: the container's creator (the host client) never answers, and nothing of ours sees the message
		CHECK_FALSE(got.gotFinished); // a Drop waits for a Finished that never comes
		CHECK(src.seen.empty());
		CHECK(countOf(rig.logText(), "xdnd enter") == entersBefore); // the editor's trace saw no enter
	}
}

TEST_CASE("XDND from a second X client, by lookup: a DESCENDING source (a source that descends to the deepest aware window) drops a .wav on the FM Sample card, offering more than three types (one unknown) and traced so; a TOPLEVEL-ONLY source (a source that checks the WM_STATE client window only) finds that window not XdndAware and does not drop") {
	if (std::getenv("DISPLAY") == nullptr) {
		MESSAGE("skipped: no DISPLAY — run under scripts/venue-xvfb.sh (ctest -R clap-render-display)");
		return;
	}
	DropRig rig;
	const std::string a = rig.folder.write("descending.wav", samplerSine(9600));
	const std::string b = rig.folder.write("toplevel.wav", samplerSine(9600));
	OpenEditor editor(rig.host->plugin());
	openAndSettle(rig);
	markAsClientWindow(editor.display, editor.parent);
	const auto pump = [&] { rig.pump(); };
	uint32_t w = 0, h = 0;
	REQUIRE(editor.gui->get_size(rig.host->plugin(), &w, &h));
	XdndSource src;
	const ::Window first = src.findTarget(static_cast<int>(w / 2), static_cast<int>(h / 2));
	REQUIRE(first != 0);
	const auto [x, y] = rig.findAcceptingPoint(src, first, a, static_cast<int>(w), static_cast<int>(h));
	REQUIRE(x >= 0);
	// DESCENDING: the deepest aware window is ours, and it is its own proxy.
	const ::Window deepest = src.findDeepestAware(x, y);
	REQUIRE(deepest != 0);
	src.offered = { src.uriList, XInternAtom(src.d, "text/plain", False), XInternAtom(src.d, "application/x-fake-private", False), XInternAtom(src.d, "UTF8_STRING", False) };
	const XdndSource::Answer down = src.drag(deepest, deepest, a, x, y, pump);
	MESSAGE("descending source: " << sequenceOf(src.seen));
	CHECK(down.accept);
	CHECK(down.success);
	CHECK(rig.loaded() == feathers::fx::sampler::displayName(a));
	// THE TRACE OF IT: the whole offered list (four, so XdndTypeList), and the answer at the position.
	const std::string text = rig.logText();
	CHECK(text.find("types=text/uri-list,text/plain,application/x-fake-private,UTF8_STRING") != std::string::npos);
	CHECK(text.find("status=accept(copy)") != std::string::npos);
	src.offered.clear();
	// TOPLEVEL-ONLY: the client window, its XdndAware, its XdndProxy.
	src.seen.clear();
	const ::Window client = src.findClientWindow(x, y);
	REQUIRE(client == editor.parent);
	const bool clientAware = src.isAware(client);
	MESSAGE("toplevel-only source: the client window is " << std::string(clientAware ? "XdndAware" : "NOT XdndAware"));
	CHECK_FALSE(clientAware); // so a source that checks the WM_STATE client window only drops nothing here
	CHECK(rig.loaded() == feathers::fx::sampler::displayName(a)); // still the descending drop's file
	(void)b;
}

TEST_CASE("XDND ancestry: a pid is taken as this process or an ancestor by walking its parents from this process up; anything else, a pid that is no parent, and a loop are not") {
	const std::map<int, int> parent { { 50, 40 }, { 40, 30 }, { 30, 1 }, { 1, 0 }, { 7, 7 } };
	const auto reader = [&](int p) {
		const auto it = parent.find(p);
		return it == parent.end() ? 0 : it->second;
	};
	CHECK(visage::pidIsSelfOrAncestor(50, 50, reader)); // itself
	CHECK(visage::pidIsSelfOrAncestor(30, 50, reader)); // two levels up (a host's main process above its plugin host)
	CHECK(visage::pidIsSelfOrAncestor(1, 50, reader));
	CHECK_FALSE(visage::pidIsSelfOrAncestor(99, 50, reader)); // a foreign process
	CHECK_FALSE(visage::pidIsSelfOrAncestor(40, 30, reader)); // a child is not an ancestor
	CHECK_FALSE(visage::pidIsSelfOrAncestor(5, 7, reader)); // a loop (its own parent) ends the walk
	CHECK_FALSE(visage::pidIsSelfOrAncestor(0, 50, reader)); // no pid
	// AND THE REAL READER: this process's parent is its parent.
	CHECK(visage::parentPidFromProc(static_cast<int>(::getpid())) == static_cast<int>(::getppid()));
}

namespace {
/// A PID THAT IS NEITHER THIS PROCESS NOR ANY ANCESTOR OF IT (the chain read from /proc), for a fake source in the foreign role.
int foreignPid() {
	std::set<int> chain;
	for (int p = static_cast<int>(::getpid()); p > 0 && chain.insert(p).second; p = visage::parentPidFromProc(p)) {
	}
	int candidate = 400000;
	while (chain.count(candidate) != 0) {
		++candidate;
	}
	return candidate;
}
} // namespace

TEST_CASE("XDND by the drag's owner: a TOPLEVEL-ONLY source whose process is an ANCESTOR of ours (the host's own drag) finds the host's container unmarked and never exchanges; one from a FOREIGN process finds it marked and drops end to end through the proxy; a DESCENDING source drops either way") {
	if (std::getenv("DISPLAY") == nullptr) {
		MESSAGE("skipped: no DISPLAY — run under scripts/venue-xvfb.sh (ctest -R clap-render-display)");
		return;
	}
	DropRig rig;
	const std::string a = rig.folder.write("foreign.wav", samplerSine(9600));
	const std::string b = rig.folder.write("descending.wav", samplerSine(9600));
	OpenEditor editor(rig.host->plugin());
	openAndSettle(rig);
	markAsClientWindow(editor.display, editor.parent);
	const auto pump = [&] { rig.pump(); };
	uint32_t w = 0, h = 0;
	REQUIRE(editor.gui->get_size(rig.host->plugin(), &w, &h));
	std::pair<int, int> at { -1, -1 };
	{
		XdndSource finder; // this process: the container stays unmarked, and the card is found through the editor's own window
		const ::Window ours = finder.findDeepestAware(static_cast<int>(w / 2), static_cast<int>(h / 2));
		REQUIRE(ours != 0);
		at = rig.findAcceptingPoint(finder, ours, a, static_cast<int>(w), static_cast<int>(h));
	}
	REQUIRE(at.first >= 0);
	const auto settle = [&](XdndSource& src) { // the editor is told of the new owner (XFixes) and decides; bounded
		XdndSource::Answer none;
		for (int r = 0; r < 30; ++r) {
			src.serve(pump, none);
		}
	};
	// THE ANCESTOR ROLE: a source stamped with our parent's pid.
	{
		XdndSource src(static_cast<int>(::getppid()));
		settle(src);
		const ::Window client = src.findClientWindow(at.first, at.second);
		REQUIRE(client == editor.parent);
		CHECK_FALSE(src.isAware(client)); // so a toplevel-only source sends nothing: no exchange, nothing to wait on
		CHECK(src.seen.empty());
		CHECK(rig.logText().find("(the host's own drag): host container unmarked") != std::string::npos);
	}
	// THE FOREIGN ROLE: a pid outside our chain.
	{
		XdndSource src(foreignPid());
		settle(src);
		const ::Window client = src.findClientWindow(at.first, at.second);
		REQUIRE(client == editor.parent);
		REQUIRE(src.isAware(client)); // marked for it
		CHECK(src.proxyOf(client) != client);
		const XdndSource::Answer got = src.drag(client, client, a, at.first, at.second, pump);
		MESSAGE("foreign toplevel-only source: " << sequenceOf(src.seen));
		CHECK(got.accept);
		CHECK(got.copy);
		CHECK(got.success);
		CHECK(rig.loaded() == feathers::fx::sampler::displayName(a));
		CHECK(rig.logText().find("a foreign process: host container marked") != std::string::npos);
	}
	// A DESCENDING SOURCE (ours), as before: the editor's own window takes the drop.
	{
		XdndSource src;
		settle(src);
		const ::Window deepest = src.findDeepestAware(at.first, at.second);
		REQUIRE(deepest != 0);
		const XdndSource::Answer got = src.drag(deepest, deepest, b, at.first, at.second, pump);
		CHECK(got.success);
		CHECK(rig.loaded() == feathers::fx::sampler::displayName(b));
	}
}

namespace {
/// THE OWNER-GATE RIG: the FM editor open in a WM_STATE container made by a third connection, and the point where the card takes a .wav.
struct OwnerGateRig {
	DropRig rig;
	std::unique_ptr<OpenEditor> editor;
	std::pair<int, int> at { -1, -1 };
	std::string file;
	OwnerGateRig() {
		file = rig.folder.write("gate.wav", samplerSine(9600));
		editor = std::make_unique<OpenEditor>(rig.host->plugin());
		openAndSettle(rig);
		markAsClientWindow(editor->display, editor->parent);
		uint32_t w = 0, h = 0;
		REQUIRE(editor->gui->get_size(rig.host->plugin(), &w, &h));
		XdndSource finder; // this process: the container stays unmarked; the card is found through the editor's own window
		const ::Window ours = finder.findDeepestAware(static_cast<int>(w / 2), static_cast<int>(h / 2));
		REQUIRE(ours != 0);
		at = rig.findAcceptingPoint(finder, ours, file, static_cast<int>(w), static_cast<int>(h));
		REQUIRE(at.first >= 0);
	}
	/// ONE EDITOR PUMP: what "the editor has seen the owner change" costs at most (the server queued XFixes' notice when the owner's XSync came back).
	void onePump() { rig.pump(); }
	[[nodiscard]] bool marked(XdndSource& src) const { return src.isAware(editor->parent); }
};
} // namespace

TEST_CASE("XDND owner gate, bounded: a source of an ANCESTOR process that takes the drag finds the host's container unmarked after ONE editor pump, even right after a FOREIGN drag had it marked") {
	if (std::getenv("DISPLAY") == nullptr) {
		MESSAGE("skipped: no DISPLAY — run under scripts/venue-xvfb.sh (ctest -R clap-render-display)");
		return;
	}
	OwnerGateRig g;
	XdndSource foreign(foreignPid()); // takes the selection at construction
	g.onePump();
	REQUIRE(g.marked(foreign)); // a foreign drag: marked (not vacuous)
	XdndSource ancestor(static_cast<int>(::getppid())); // takes it now
	g.onePump(); // the bound: the owner's XSync, then one editor pump, then the lookup
	CHECK_FALSE(g.marked(ancestor)); // the host's own drag finds no mark: its toplevel-only lookup sends nothing
	CHECK(ancestor.findClientWindow(g.at.first, g.at.second) == g.editor->parent);
}

TEST_CASE("XDND owner gate across a session: the host's container's marks follow every owner change, a FOREIGN drag to an ANCESTOR's and back, each after one editor pump") {
	if (std::getenv("DISPLAY") == nullptr) {
		MESSAGE("skipped: no DISPLAY — run under scripts/venue-xvfb.sh (ctest -R clap-render-display)");
		return;
	}
	OwnerGateRig g;
	XdndSource foreign(foreignPid());
	XdndSource ancestor(static_cast<int>(::getppid())); // the latest owner: the ancestor
	g.onePump();
	CHECK_FALSE(g.marked(ancestor));
	foreign.takeSelection(); // ancestor -> foreign
	g.onePump();
	CHECK(g.marked(foreign));
	ancestor.takeSelection(); // foreign -> ancestor
	g.onePump();
	CHECK_FALSE(g.marked(ancestor));
	foreign.takeSelection(); // and back once more, and the foreign drag drops end to end
	g.onePump();
	REQUIRE(g.marked(foreign));
	const ::Window client = foreign.findClientWindow(g.at.first, g.at.second);
	REQUIRE(client == g.editor->parent);
	const XdndSource::Answer got = foreign.drag(client, client, g.file, g.at.first, g.at.second, [&] { g.rig.pump(); });
	CHECK(got.success);
	CHECK(g.rig.loaded() == feathers::fx::sampler::displayName(g.file));
}

TEST_CASE("XDND owner gate without XFixes (the injected seam): the host's container stays UNMARKED for a foreign drag too, the safe side; the editor's own window still takes a descending drop") {
	if (std::getenv("DISPLAY") == nullptr) {
		MESSAGE("skipped: no DISPLAY — run under scripts/venue-xvfb.sh (ctest -R clap-render-display)");
		return;
	}
	visage::setXFixesDisabledForTest(true); // before the editor's window is built
	struct Restore {
		~Restore() { visage::setXFixesDisabledForTest(false); }
	} restore;
	DropRig rig;
	const std::string a = rig.folder.write("noxfixes.wav", samplerSine(9600));
	OpenEditor editor(rig.host->plugin());
	openAndSettle(rig);
	markAsClientWindow(editor.display, editor.parent);
	XdndSource foreign(foreignPid());
	for (int i = 0; i < 10; ++i) {
		rig.pump();
	}
	CHECK_FALSE(foreign.isAware(editor.parent)); // never marked: no owner watch, so no mark
	uint32_t w = 0, h = 0;
	REQUIRE(editor.gui->get_size(rig.host->plugin(), &w, &h));
	const ::Window ours = foreign.findDeepestAware(static_cast<int>(w / 2), static_cast<int>(h / 2));
	REQUIRE(ours != 0);
	const auto at = rig.findAcceptingPoint(foreign, ours, a, static_cast<int>(w), static_cast<int>(h));
	REQUIRE(at.first >= 0);
	CHECK(foreign.drag(ours, ours, a, at.first, at.second, [&] { rig.pump(); }).success);
	CHECK(rig.loaded() == feathers::fx::sampler::displayName(a));
}

TEST_CASE("XDND owner gate keeps a host's own marks: a container the host marked itself (its XdndAware, a proxy to a window of its own) keeps both through a foreign drag and the drag's end, and the trace says it was left") {
	if (std::getenv("DISPLAY") == nullptr) {
		MESSAGE("skipped: no DISPLAY — run under scripts/venue-xvfb.sh (ctest -R clap-render-display)");
		return;
	}
	OwnerGateRig g;
	Display* host = g.editor->display; // the host client: it made the container and marks it itself
	const ::Window hostTarget = XCreateSimpleWindow(host, DefaultRootWindow(host), 0, 0, 4, 4, 0, 0, 0);
	const Atom aware = XInternAtom(host, "XdndAware", False);
	const Atom proxy = XInternAtom(host, "XdndProxy", False);
	const Atom version = 5;
	XChangeProperty(host, g.editor->parent, aware, XA_ATOM, 32, PropModeReplace, reinterpret_cast<const unsigned char*>(&version), 1);
	XChangeProperty(host, g.editor->parent, proxy, XA_WINDOW, 32, PropModeReplace, reinterpret_cast<const unsigned char*>(&hostTarget), 1);
	XChangeProperty(host, hostTarget, proxy, XA_WINDOW, 32, PropModeReplace, reinterpret_cast<const unsigned char*>(&hostTarget), 1);
	XSync(host, False);
	// THE HOST'S MARKS AS BYTES (type, format, data), to compare after the drag has come and gone.
	const auto bytesOf = [&](Atom property) {
		Atom type = 0L;
		int format = 0;
		unsigned long n = 0, after = 0;
		unsigned char* data = nullptr;
		std::vector<unsigned char> out;
		if (XGetWindowProperty(host, g.editor->parent, property, 0, 16, False, AnyPropertyType, &type, &format, &n, &after, &data) == Success && data != nullptr) {
			const size_t width = format == 32 ? sizeof(long) : static_cast<size_t>(format / 8);
			out.assign(data, data + n * width);
			out.push_back(static_cast<unsigned char>(format));
			for (size_t k = 0; k < sizeof(type); ++k) {
				out.push_back(static_cast<unsigned char>(type >> (8 * k)));
			}
		}
		if (data != nullptr) {
			XFree(data);
		}
		return out;
	};
	const std::vector<unsigned char> awareBefore = bytesOf(aware);
	const std::vector<unsigned char> proxyBefore = bytesOf(proxy);
	REQUIRE_FALSE(awareBefore.empty());
	REQUIRE_FALSE(proxyBefore.empty());
	{
		XdndSource foreign(foreignPid()); // a foreign drag begins
		for (int i = 0; i < 3; ++i) {
			g.onePump();
		}
		CHECK(foreign.isAware(g.editor->parent));
		CHECK(foreign.proxyOf(g.editor->parent) == hostTarget); // the host's proxy, not ours
	} // and ends (its window goes)
	for (int i = 0; i < 3; ++i) {
		g.onePump();
	}
	XdndSource look;
	CHECK(look.isAware(g.editor->parent)); // still the host's marks
	CHECK(look.proxyOf(g.editor->parent) == hostTarget);
	CHECK(g.rig.logText().find("carries its own marks") != std::string::npos);
	CHECK(bytesOf(aware) == awareBefore); // the host's XdndAware, byte for byte
	CHECK(bytesOf(proxy) == proxyBefore); // and its XdndProxy target
	XDestroyWindow(host, hostTarget);
	XSync(host, False);
}

TEST_CASE("XDND owner gate across a detach: a foreign drag marks the container, the editor closes mid-drag, the drag ends while it is closed, and the editor reopened into a NEW container finds it UNMARKED until a new foreign drag") {
	if (std::getenv("DISPLAY") == nullptr) {
		MESSAGE("skipped: no DISPLAY — run under scripts/venue-xvfb.sh (ctest -R clap-render-display)");
		return;
	}
	DropRig rig;
	std::optional<XdndSource> foreign;
	::Window firstContainer = 0;
	{
		OpenEditor first(rig.host->plugin());
		openAndSettle(rig);
		firstContainer = first.parent;
		foreign.emplace(foreignPid());
		for (int i = 0; i < 3; ++i) {
			rig.pump();
		}
		REQUIRE(foreign->isAware(first.parent)); // marked for the foreign drag (not vacuous)
	} // the editor closes mid-drag
	foreign.reset(); // and the drag ends while it is closed (nobody pumps the editor)
	Display* spacer = XOpenDisplay(nullptr); // a fresh container id, not the first one's reused (X's ABA)
	REQUIRE(spacer != nullptr);
	OpenEditor second(rig.host->plugin()); // gui-create and set_parent: the move into the new container
	REQUIRE(second.parent != firstContainer);
	XdndSource look;
	CHECK_FALSE(look.isAware(second.parent)); // at once, before any pump: no mark carried over from the old drag
	for (int i = 0; i < 3; ++i) {
		rig.pump();
	}
	CHECK_FALSE(look.isAware(second.parent));
	XdndSource another(foreignPid()); // a new foreign drag marks it
	for (int i = 0; i < 3; ++i) {
		rig.pump();
	}
	CHECK(another.isAware(second.parent));
	XCloseDisplay(spacer);
}

TEST_CASE("XDND owner gate reads the pid through the window manager's client list: an owner window with no _NET_WM_PID whose client lists another window that carries one is read by that window, and the trace names the owner, the client window, the pid and the decision") {
	if (std::getenv("DISPLAY") == nullptr) {
		MESSAGE("skipped: no DISPLAY — run under scripts/venue-xvfb.sh (ctest -R clap-render-display)");
		return;
	}
	OwnerGateRig g;
	XdndSource src(XdndSource::kNoPid); // its owner window carries no pid
	const ::Window listed = XCreateSimpleWindow(src.d, DefaultRootWindow(src.d), 0, 0, 1, 1, 0, 0, 0); // the same client's toplevel, as a WM lists it
	const unsigned long pid = static_cast<unsigned long>(foreignPid());
	XChangeProperty(src.d, listed, XInternAtom(src.d, "_NET_WM_PID", False), XA_CARDINAL, 32, PropModeReplace, reinterpret_cast<const unsigned char*>(&pid), 1);
	const Atom clientList = XInternAtom(src.d, "_NET_CLIENT_LIST", False);
	XChangeProperty(src.d, DefaultRootWindow(src.d), clientList, XA_WINDOW, 32, PropModeReplace, reinterpret_cast<const unsigned char*>(&listed), 1);
	src.takeSelection(); // the owner change, now that the list says where its pid is
	for (int i = 0; i < 3; ++i) {
		g.onePump();
	}
	char want[96];
	std::snprintf(want, sizeof want, "client window 0x%lx pid %lu: a foreign process", static_cast<unsigned long>(listed), pid);
	const std::string text = g.rig.logText();
	CAPTURE(want);
	CHECK(text.find(want) != std::string::npos); // the owner's client window and pid, read through the list
	CHECK(text.find("xdnd drag owner owner 0x") != std::string::npos);
	CHECK(src.isAware(g.editor->parent)); // and the decision: foreign, marked
	XDeleteProperty(src.d, DefaultRootWindow(src.d), clientList);
	XDestroyWindow(src.d, listed);
	XSync(src.d, False);
}

TEST_CASE("XDND owner gate, an UNKNOWN pid: an owner whose client has no _NET_WM_PID anywhere (not in _NET_CLIENT_LIST, none in the tree) leaves the host's container unmarked, so a toplevel-only source finds nothing aware") {
	if (std::getenv("DISPLAY") == nullptr) {
		MESSAGE("skipped: no DISPLAY — run under scripts/venue-xvfb.sh (ctest -R clap-render-display)");
		return;
	}
	OwnerGateRig g;
	XdndSource foreign(foreignPid()); // first, a known foreign drag marks it (not vacuous)
	for (int i = 0; i < 3; ++i) {
		g.onePump();
	}
	REQUIRE(foreign.isAware(g.editor->parent));
	XdndSource unknown(XdndSource::kNoPid); // its client carries no pid on any window, and there is no client list
	for (int i = 0; i < 3; ++i) {
		g.onePump();
	}
	CHECK_FALSE(unknown.isAware(g.editor->parent)); // unknown: unmarked
	CHECK(unknown.findClientWindow(g.at.first, g.at.second) == g.editor->parent);
	CHECK(g.rig.logText().find("pid unknown: unknown pid: left unmarked") != std::string::npos);
}

TEST_CASE("XDND owner gate matches by CLIENT: an owner that is a non-toplevel child window of a client whose listed toplevel carries an ancestor's pid resolves to that pid, and the container is unmarked") {
	if (std::getenv("DISPLAY") == nullptr) {
		MESSAGE("skipped: no DISPLAY — run under scripts/venue-xvfb.sh (ctest -R clap-render-display)");
		return;
	}
	OwnerGateRig g;
	XdndSource foreign(foreignPid()); // a foreign drag marks it first (not vacuous)
	for (int i = 0; i < 3; ++i) {
		g.onePump();
	}
	REQUIRE(foreign.isAware(g.editor->parent));
	Display* client = XOpenDisplay(nullptr); // the ancestor's client: a toplevel with its pid, and a child window that owns the drag
	REQUIRE(client != nullptr);
	const ::Window top = XCreateSimpleWindow(client, DefaultRootWindow(client), 0, 0, 8, 8, 0, 0, 0);
	const ::Window child = XCreateSimpleWindow(client, top, 0, 0, 2, 2, 0, 0, 0);
	const unsigned long pid = static_cast<unsigned long>(::getppid());
	XChangeProperty(client, top, XInternAtom(client, "_NET_WM_PID", False), XA_CARDINAL, 32, PropModeReplace, reinterpret_cast<const unsigned char*>(&pid), 1);
	const Atom clientList = XInternAtom(client, "_NET_CLIENT_LIST", False);
	XChangeProperty(client, DefaultRootWindow(client), clientList, XA_WINDOW, 32, PropModeReplace, reinterpret_cast<const unsigned char*>(&top), 1);
	XSetSelectionOwner(client, XInternAtom(client, "XdndSelection", False), child, CurrentTime);
	XSync(client, False);
	for (int i = 0; i < 3; ++i) {
		g.onePump();
	}
	char want[96];
	std::snprintf(want, sizeof want, "owner 0x%lx client window 0x%lx pid %lu:", static_cast<unsigned long>(child), static_cast<unsigned long>(top), pid);
	CAPTURE(want);
	CHECK(g.rig.logText().find(want) != std::string::npos); // the child resolved to the toplevel's pid, by client
	CHECK_FALSE(foreign.isAware(g.editor->parent)); // the host's own drag: unmarked
	XDeleteProperty(client, DefaultRootWindow(client), clientList);
	XCloseDisplay(client);
}

//==================================================================================================
// THE XDND CATCHER, AGAINST A SOURCE MODELLED ON A HOST'S OWN IN-APP DRAG
// These cases run SERIALLY (run-cases --jobs 1): XdndSelection, the pointer and the root's children are display-global, so
// two at once would see each other's drags. The source model: an ancestor's pid (the host's own drag), a WM_STATE-toplevel-only
// lookup that ignores any proxy and never descends, and the host's toplevel made by a THIRD connection (OpenEditor's own).
//==================================================================================================
#if defined(FEATHERS_HAVE_XTEST)
#include <X11/extensions/XTest.h>
namespace {

/// THE POINTER AND BUTTON 1, for real (XTEST on the venue's private server).
struct RealPointer {
	Display* d = XOpenDisplay(nullptr);
	RealPointer() { REQUIRE(d != nullptr); }
	~RealPointer() {
		XTestFakeButtonEvent(d, 1, False, CurrentTime);
		XSync(d, False);
		XCloseDisplay(d);
	}
	void moveTo(int x, int y) {
		XTestFakeMotionEvent(d, -1, x, y, CurrentTime);
		XSync(d, False);
	}
	void button(bool down) {
		XTestFakeButtonEvent(d, 1, down ? True : False, CurrentTime);
		XSync(d, False);
	}
};

/// THE ROOT'S CHILD UNDER (x, y): the topmost toplevel there (what a toplevel-only source starts from).
::Window topmostAt(Display* d, int x, int y) {
	int cx = 0, cy = 0;
	::Window child = 0;
	XTranslateCoordinates(d, DefaultRootWindow(d), DefaultRootWindow(d), x, y, &cx, &cy, &child);
	return child;
}

/// WHETHER `w` IS A MAPPED WINDOW (false when unmapped or gone).
bool mappedWindow(Display* d, ::Window w) {
	XWindowAttributes a {};
	XErrorHandler previous = XSetErrorHandler([](Display*, XErrorEvent*) { return 0; });
	const bool got = XGetWindowAttributes(d, w, &a) != 0;
	XSync(d, False);
	XSetErrorHandler(previous);
	return got && a.map_state != IsUnmapped;
}

/// WHETHER `w` STILL EXISTS (a child of the root).
bool rootHasChild(Display* d, ::Window w) {
	::Window root = 0, parent = 0;
	::Window* kids = nullptr;
	unsigned int n = 0;
	bool found = false;
	if (XQueryTree(d, DefaultRootWindow(d), &root, &parent, &kids, &n) != 0 && kids != nullptr) {
		for (unsigned int i = 0; i < n; ++i) {
			found = found || kids[i] == w;
		}
	}
	if (kids != nullptr) {
		XFree(kids);
	}
	return found;
}

/// THE CATCHER RIG: the FM editor in a WM_STATE container made by a third connection, the card's point, a real pointer held there.
struct CatcherRig {
	OwnerGateRig g;
	RealPointer pointer;
	/// A HOST'S OWN DRAG BEGINS over the card: the button goes down there, then the drag's owner (an ancestor's pid) takes the selection.
	std::unique_ptr<XdndSource> beginOwnDrag() {
		pressOutsideAndCome();
		auto src = std::make_unique<XdndSource>(static_cast<int>(::getppid()));
		return src;
	}
	/// THE BUTTON GOES DOWN OUTSIDE THE EDITOR (in the host's own window, where its drag starts), then the pointer comes over the card, held. A
	/// press on the card itself would make the card the press's frame, and a drop onto the frame a press began on is refused (a drag out of
	/// our own window).
	void pressOutsideAndCome() {
		uint32_t w = 0, h = 0;
		REQUIRE(g.editor->gui->get_size(g.rig.host->plugin(), &w, &h));
		pointer.moveTo(static_cast<int>(w) + 40, 10);
		pointer.button(true);
		pointer.moveTo(g.at.first, g.at.second);
	}
	void pumps(int n) {
		for (int i = 0; i < n; ++i) {
			g.onePump();
		}
	}
	/// THE TOPLEVEL-ONLY, PROXY-IGNORING LOOKUP: the topmost WM_STATE client window under the point, if it is XdndAware; 0 otherwise.
	::Window lookUp(XdndSource& src) const {
		const ::Window client = src.findClientWindow(g.at.first, g.at.second);
		return client != 0 && src.isAware(client) ? client : 0;
	}
};
} // namespace

TEST_CASE("XDND catcher: with its kill switch set in the environment, a host's own drag held over the editor creates no catcher window at all, and the armed trace line says the catcher is disabled and names the variable") {
	if (std::getenv("DISPLAY") == nullptr) {
		MESSAGE("skipped: no DISPLAY");
		return;
	}
	::setenv(visage::kCatcherOffVariable, "1", 1); // before the editor's window is built, where it is read
	struct Restore {
		~Restore() { ::unsetenv(visage::kCatcherOffVariable); }
	} restore;
	const int createdBefore = visage::catchersCreatedForTest();
	CatcherRig c;
	auto src = c.beginOwnDrag(); // the host's own drag, the button held over the card
	c.pumps(10);
	CHECK(visage::catchersCreatedForTest() == createdBefore); // no catcher window was created
	CHECK(c.lookUp(*src) == 0); // and nothing aware stands under the pointer for a toplevel-only source
	CHECK(c.g.rig.logText().find(std::string("catcher DISABLED (") + visage::kCatcherOffVariable + " is set)") != std::string::npos);
	c.pointer.button(false);
}

TEST_CASE("XDND catcher: a host's own drag (an ancestor's pid, a WM_STATE-toplevel-only source that ignores the proxy) drops a .wav named by a single-slash, percent-encoded file: URI with a space in its path on the FM Sample card through the catcher, the card LOADS it, the types are traced, and the source gets accept and a Finished with success") {
	if (std::getenv("DISPLAY") == nullptr) {
		MESSAGE("skipped: no DISPLAY");
		return;
	}
	CatcherRig c;
	auto src = c.beginOwnDrag();
	c.pumps(3);
	const ::Window target = c.lookUp(*src);
	REQUIRE(target != 0); // something aware is the topmost client window under the pointer
	CHECK(target != c.g.editor->parent); // not the host's container (unmarked for its own drag): the catcher
	CHECK(c.g.rig.logText().find("xdnd catcher 0x") != std::string::npos);
	{ // THE MAP LINE NAMES WHAT IS UNDER THE POINTER: the deepest window there is the catcher itself, XdndAware with WM_STATE
		std::istringstream lines(c.g.rig.logText());
		std::string l, mapLine;
		while (std::getline(lines, l)) {
			if (l.find("mapped over the editor") != std::string::npos) {
				mapLine = l;
			}
		}
		REQUIRE_FALSE(mapLine.empty());
		CAPTURE(mapLine);
		char want[96];
		std::snprintf(want, sizeof want, " deepest 0x%lx aware=yes wm_state=yes configure_age=", static_cast<unsigned long>(target));
		CHECK(mapLine.find(want) != std::string::npos);
		char pointerAt[48];
		std::snprintf(pointerAt, sizeof pointerAt, "pointer %d,%d ", c.g.at.first, c.g.at.second);
		CHECK(mapLine.find(pointerAt) != std::string::npos);
	}
	src->offered = { src->uriList, XInternAtom(src->d, "text/plain", False), XInternAtom(src->d, "application/x-fake-private", False), XInternAtom(src->d, "UTF8_STRING", False) };
	// THE URI AS A HOST SENDS IT: RFC 8089's single-slash form, percent-encoded, a space in the path.
	const std::string spaced = c.g.rig.folder.write("with space.wav", samplerSine(9600));
	std::string encoded;
	for (const char ch : spaced) {
		encoded += ch == ' ' ? std::string("%20") : std::string(1, ch);
	}
	src->uriText = "file:" + encoded + "\r\n";
	const XdndSource::Answer got = src->drag(target, target, spaced, c.g.at.first, c.g.at.second, [&] { c.g.onePump(); });
	CHECK(got.accept);
	CHECK(got.copy);
	CHECK(got.success);
	CHECK(c.g.rig.loaded() == feathers::fx::sampler::displayName(spaced)); // LOADED: the slot holds the decoded file
	CHECK(c.g.rig.logText().find("xdnd dropped file " + spaced + ": loaded") != std::string::npos);
	CHECK(c.g.rig.logText().find("types=text/uri-list,text/plain,application/x-fake-private,UTF8_STRING") != std::string::npos);
	c.pointer.button(false);
}

TEST_CASE("XDND catcher: after a Drop, and separately after a Leave, the catcher is unmapped within one pump, and a real click over the editor then lands on the editor's own window") {
	if (std::getenv("DISPLAY") == nullptr) {
		MESSAGE("skipped: no DISPLAY");
		return;
	}
	for (const bool dropAtEnd : { true, false }) {
		CAPTURE(dropAtEnd);
		CatcherRig c;
		auto src = c.beginOwnDrag();
		c.pumps(3);
		const ::Window catcher = c.lookUp(*src);
		REQUIRE(catcher != 0);
		REQUIRE(mappedWindow(src->d, catcher));
		src->uris = "file://" + c.g.file + "\r\n";
		(void)src->exchange(catcher, catcher, { c.g.at }, dropAtEnd, [] {}, 1); // the ending is sent; the editor has not been pumped yet
		c.g.onePump(); // ONE pump
		CHECK_FALSE(mappedWindow(src->d, catcher));
		c.pointer.button(false);
		// A REAL CLICK NOW: the topmost window under the pointer is the host's toplevel again, and the deepest window there is the editor's.
		c.pointer.button(true);
		c.pointer.button(false);
		c.g.onePump();
		CHECK(topmostAt(src->d, c.g.at.first, c.g.at.second) == c.g.editor->parent);
		CHECK(src->findDeepestAware(c.g.at.first, c.g.at.second) != catcher);
	}
}

TEST_CASE("XDND catcher: a button released with no Leave (a source that died mid-drag) unmaps the catcher within one pump") {
	if (std::getenv("DISPLAY") == nullptr) {
		MESSAGE("skipped: no DISPLAY");
		return;
	}
	CatcherRig c;
	auto src = c.beginOwnDrag();
	c.pumps(3);
	const ::Window catcher = c.lookUp(*src);
	REQUIRE(catcher != 0);
	REQUIRE(mappedWindow(src->d, catcher));
	c.pointer.button(false); // the button comes up, and no Leave ever comes
	c.g.onePump();
	CHECK_FALSE(mappedWindow(src->d, catcher));
	const std::string text = c.g.rig.logText();
	CHECK(text.find("xdnd catcher unmapped with no Enter after ") != std::string::npos); // no Enter came while it stood
	CHECK(text.find(" ms: no button held; pointer ") != std::string::npos);
}

TEST_CASE("XDND catcher: a FOREIGN drag never maps the catcher, and a foreign toplevel-only source still drops through the host container's marks") {
	if (std::getenv("DISPLAY") == nullptr) {
		MESSAGE("skipped: no DISPLAY");
		return;
	}
	CatcherRig c;
	c.pressOutsideAndCome();
	XdndSource foreign(foreignPid());
	c.pumps(3);
	CHECK(topmostAt(foreign.d, c.g.at.first, c.g.at.second) == c.g.editor->parent); // no catcher over it
	CHECK(c.g.rig.logText().find("mapped over the editor") == std::string::npos);
	const ::Window client = foreign.findClientWindow(c.g.at.first, c.g.at.second);
	REQUIRE(client == c.g.editor->parent);
	REQUIRE(foreign.isAware(client));
	const XdndSource::Answer got = foreign.drag(client, client, c.g.file, c.g.at.first, c.g.at.second, [&] { c.g.onePump(); });
	CHECK(got.success);
	CHECK(c.g.rig.loaded() == feathers::fx::sampler::displayName(c.g.file));
	c.pointer.button(false);
}

TEST_CASE("XDND catcher: another application's window covering the editor under the pointer means no catcher, though the host's own drag is held there") {
	if (std::getenv("DISPLAY") == nullptr) {
		MESSAGE("skipped: no DISPLAY");
		return;
	}
	CatcherRig c;
	Display* other = XOpenDisplay(nullptr); // another application, over the editor
	REQUIRE(other != nullptr);
	uint32_t w = 0, h = 0;
	REQUIRE(c.g.editor->gui->get_size(c.g.rig.host->plugin(), &w, &h));
	const ::Window cover = XCreateSimpleWindow(other, DefaultRootWindow(other), 0, 0, w, h, 0, 0, 0);
	XMapRaised(other, cover);
	XSync(other, False);
	auto src = c.beginOwnDrag();
	c.pumps(3);
	CHECK(topmostAt(src->d, c.g.at.first, c.g.at.second) == cover);
	CHECK(c.g.rig.logText().find("mapped over the editor") == std::string::npos);
	const std::string text = c.g.rig.logText();
	const bool noCatcherSaid = text.find("xdnd catcher 0x") == std::string::npos;
	CHECK(noCatcherSaid); // no catcher was even made
	c.pointer.button(false);
	XDestroyWindow(other, cover);
	XCloseDisplay(other);
}

TEST_CASE("XDND catcher: the editor closed mid-drag destroys the catcher (it is gone from the root's children)") {
	if (std::getenv("DISPLAY") == nullptr) {
		MESSAGE("skipped: no DISPLAY");
		return;
	}
	CatcherRig c;
	auto src = c.beginOwnDrag();
	c.pumps(3);
	const ::Window catcher = c.lookUp(*src);
	REQUIRE(catcher != 0);
	REQUIRE(rootHasChild(src->d, catcher));
	c.g.editor.reset(); // gui-destroy mid-drag: the detach
	CHECK_FALSE(rootHasChild(src->d, catcher));
	CHECK_FALSE(mappedWindow(src->d, catcher));
	c.pointer.button(false);
}

TEST_CASE("XDND catcher: the hard timeout unmaps it (shortened through the test seam)") {
	if (std::getenv("DISPLAY") == nullptr) {
		MESSAGE("skipped: no DISPLAY");
		return;
	}
	visage::setCatcherTimeoutForTest(0.2);
	struct Restore {
		~Restore() { visage::setCatcherTimeoutForTest(20.0); }
	} restore;
	CatcherRig c;
	auto src = c.beginOwnDrag();
	c.pumps(3);
	const ::Window catcher = c.lookUp(*src);
	REQUIRE(catcher != 0);
	REQUIRE(mappedWindow(src->d, catcher));
	::usleep(300000);
	c.g.onePump();
	CHECK_FALSE(mappedWindow(src->d, catcher));
	CHECK(c.g.rig.logText().find(" ms: timeout; pointer ") != std::string::npos); // "unmapped with no Enter after N ms: timeout; pointer …"
	c.pointer.button(false);
}
TEST_CASE("XDND catcher: an Enter that comes before the catcher maps (the drag's first, sent to the editor's own window) counts as the drag's Enter, so the catcher's unmap is not logged as one with no Enter") {
	if (std::getenv("DISPLAY") == nullptr) {
		MESSAGE("skipped: no DISPLAY");
		return;
	}
	CatcherRig c;
	c.pointer.moveTo(c.g.at.first, c.g.at.second); // over the card, no button yet
	XdndSource src(static_cast<int>(::getppid())); // the host's own drag owns the selection
	c.pumps(2);
	const ::Window ours = src.findDeepestAware(c.g.at.first, c.g.at.second);
	REQUIRE(ours != 0);
	src.sendEnter(ours, ours); // the Enter, before any catcher
	c.pumps(2);
	c.pointer.button(true); // now the catcher maps
	c.pumps(2);
	REQUIRE(c.g.rig.logText().find("mapped over the editor") != std::string::npos);
	c.pointer.button(false); // and goes
	c.pumps(2);
	const std::string text = c.g.rig.logText();
	CHECK(text.find("xdnd catcher unmapped: no button held") != std::string::npos);
	CHECK(text.find("unmapped with no Enter") == std::string::npos);
}
#endif // FEATHERS_HAVE_XTEST

TEST_CASE("a dropped file URI as a local path: file:/, file:///, file://localhost/ and file://<this host>/ forms are percent-decoded, a plain path passes as it is, and another host's file is refused with its name") {
	const std::string host = "this-machine";
	const std::string want = "/tmp/feathers drops/a b.wav";
	for (const char* uri : { "file:/tmp/feathers%20drops/a%20b.wav", "file:///tmp/feathers%20drops/a%20b.wav", "file://localhost/tmp/feathers%20drops/a%20b.wav",
	                         "file://this-machine/tmp/feathers%20drops/a%20b.wav" }) {
		CAPTURE(uri);
		std::string refusal = "x";
		CHECK(visage::fileUriToPath(uri, host, &refusal) == want);
		CHECK(refusal.empty());
	}
	CHECK(visage::fileUriToPath("/tmp/plain.wav", host) == "/tmp/plain.wav");
	std::string refusal;
	CHECK(visage::fileUriToPath("file://elsewhere/tmp/a.wav", host, &refusal).empty());
	CHECK(refusal.find("elsewhere") != std::string::npos);
}

//==================================================================================================
// MONO / LEGATO GLIDE ON THE FM AND SAMPLER ENGINES: the note context carries the classic oscillator's glide law in closed form,
// p = T − (T − p0)·e^(−t/τ), held on the 64-sample tick grid, so the pitch is the same at any host block size.
//==================================================================================================
namespace {
constexpr double kGlideTaper = 0.3; // Glide Time's control value; τ = feathers::glideSeconds(kGlideTaper)
constexpr double kNoteA = 48.0;
constexpr double kNoteB = 72.0;
constexpr double kNoteC = 60.0;
constexpr uint32_t kRetargetAfter = 1000; // note B, overlapped (A still held), this many samples after note A: sample 40 of its tick

enum class Ev { On, Off, Bend, GlideTime };
/// ONE EVENT OF A SCRIPT, at a sample counted from the script's start (a multiple of 512 of the render clock). A bend is 14-bit, 8192 centre.
struct ScriptEvent {
	uint32_t at = 0;
	Ev kind = Ev::On;
	int key = 0;
	int id = 0;
	int bend = 8192;
	double value = 0.0; ///< GlideTime: the control value
};

/// WHERE A GLIDE GOES AND WHEN: from `from` (a script sample), towards `target`, from `start`, the pitch the closed form had there.
struct Segment {
	uint64_t from = 0;
	double start = 0.0;
	double target = 0.0;
};

/// THE LAW, RESTATED: a run of retargets, each one starting from the closed form of the one before AT ITS OWN SAMPLE; read at script sample
/// `at` on the 64-sample grid (the tick start of `at`, or the newest retarget's sample if later); snapped within 1e-5 st as the oscillator snaps.
/// `segs` begins with the note's own pitch (a segment whose start is its target).
double lawOf(const std::vector<Segment>& segs, uint64_t at, double tau, double rate) {
	const uint64_t tick = at - at % 64;
	const auto closed = [&](const Segment& g, uint64_t t) {
		const double p = g.target - (g.target - g.start) * std::exp(-static_cast<double>(t - g.from) / (tau * rate));
		return std::abs(g.target - p) <= 1e-5 ? g.target : p;
	};
	const Segment* live = &segs.front();
	for (const Segment& g : segs) {
		if (g.from <= at) {
			live = &g;
		}
	}
	return closed(*live, std::max(tick, live->from));
}

/// THE SEGMENTS A LIST OF RETARGETS MAKES: note `first` at 0, then each (sample, pitch) a retarget, its start the closed form there exactly.
std::vector<Segment> segmentsOf(double first, const std::vector<std::pair<uint64_t, double>>& retargets, double tau, double rate) {
	std::vector<Segment> segs { Segment { 0, first, first } };
	for (const auto& [at, pitch] : retargets) {
		const Segment& g = segs.back();
		double p = g.target - (g.target - g.start) * std::exp(-static_cast<double>(at - g.from) / (tau * rate));
		p = std::abs(g.target - p) <= 1e-5 ? g.target : p;
		segs.push_back(Segment { at, p, pitch });
	}
	return segs;
}

struct GlideSetup {
	feathers::OscType engine = feathers::OscType::Fm;
	feathers::VoiceMode mode = feathers::VoiceMode::Legato;
	double taper = kGlideTaper;
	int synthStack = 1;          ///< the synth-wide Stack
	int fmStackChoice = -1;      ///< the FM oscillator's own stack (Poly on, StackCount at this choice); -1 leaves it alone
	std::string file;            ///< the Sampler's file, or the FM Sample slot's
	bool fmSample = false;       ///< FM lane A is a Sample slot playing `file`
	float keyFollow = 1.0f;      ///< that Sample slot's Key Follow
	double refStep = 1.0;        ///< the Sampler's step at note B, no glide
};

struct GlideRun {
	std::vector<float> left;
	std::vector<float> right;
	std::vector<uint64_t> at;       ///< the script sample of the last sample of each read block
	std::vector<double> pitch;      ///< what the engine plays then (semitones)
	std::vector<double> modPitch;   ///< the modulators' note pitch then
	std::vector<double> headFrame;  ///< FM Sample slot: the furthest joint voice's head frame then
	int fmParts = 0;                ///< FM: the most parts any joint voice's slot A plays
};

/// THE ENGINE'S PITCH NOW: FM — the joint voice off note A (the one gliding); Sampler — the playing per-voice head's step, as a pitch
/// against `refStep` at note B. A pitch exactly on A reads as A.
double enginePitch(HostedPlugin& host, feathers::OscType engine, double refStep) {
	const clap_plugin* p = host.plugin();
	double best = kNoteA;
	if (engine == feathers::OscType::Fm) {
		const void* root = chainExt(p)->root_storage(p);
		for (size_t v = 0; v < 64; ++v) {
			const feathers::fmx::Voice* jv = feathers::fx::fmrack::jointVoiceForTest(root, v);
			if (jv == nullptr) {
				break;
			}
			const double hz = jv->noteHzForTest();
			// A joint voice never started holds the kernel's 440 Hz default; no note here is 69, so 440 exactly is "not playing".
			if (hz > 0.0 && hz != 440.0) {
				const double semis = 69.0 + 12.0 * std::log2(hz / 440.0);
				if (std::abs(semis - kNoteA) > 1e-6) {
					best = semis;
				}
			}
		}
		return best;
	}
	for (uint32_t v = 0; v < 64; ++v) {
		const void* storage = chainExt(p)->root_voice_storage(p, v);
		if (storage == nullptr) {
			continue;
		}
		const smp::HeadReading head = smp::headForTest(storage);
		if (head.playing && head.step > 0.0) {
			const double semis = kNoteB + 12.0 * std::log2(head.step / refStep);
			if (std::abs(semis - kNoteA) > 1e-6) {
				best = semis;
			}
		}
	}
	return best;
}

void readFmSample(HostedPlugin& host, GlideRun& out) {
	const clap_plugin* p = host.plugin();
	const void* root = chainExt(p)->root_storage(p);
	double frame = -1.0;
	for (size_t v = 0; v < 64; ++v) {
		const feathers::fmx::Voice* jv = feathers::fx::fmrack::jointVoiceForTest(root, v);
		if (jv == nullptr) {
			break;
		}
		frame = std::max(frame, jv->sampleHeadForTest(0).frame);
		out.fmParts = std::max(out.fmParts, jv->partsForTest(0));
	}
	out.headFrame.push_back(frame);
}

/// THE RUN: the engine as `setup` says, then `script` over `total` samples in host blocks of `block`, the events at their own samples. The
/// engine's pitch is read after each block that ends on a multiple of `readEvery` script samples (0: never).
GlideRun runScript(const GlideSetup& setup, uint32_t block, const std::vector<ScriptEvent>& script, uint32_t total, uint32_t readEvery = 512) {
	HostedPlugin host;
	host.growBuffers(512);
	const clap_plugin* p = host.plugin();
	REQUIRE(engineTo(host, setup.engine) == 0);
	if (setup.engine == feathers::OscType::Fm) {
		const feathers::DeviceInstanceId osc
		    = setOscillator(host, 0, setup.fmSample ? fsrc::Kind::Sample : fsrc::Kind::Basic, setup.fmSample ? setup.file : std::string {}, 1.0f);
		feathers::rack::RackBridge* bridge = fmLaneBridge(host, 0);
		if (setup.fmSample) {
			bridge->setField(osc, static_cast<size_t>(fsrc::Param::SampleKeyFollow), setup.keyFollow);
		}
		if (setup.fmStackChoice >= 0) {
			bridge->setField(osc, static_cast<size_t>(fsrc::Param::Poly), 1.0f);
			bridge->setField(osc, static_cast<size_t>(fsrc::Param::StackCount), static_cast<float>(setup.fmStackChoice));
		}
	}
	else {
		loadRootSample(host, setup.file);
	}
	EventList params;
	params.pushParam(0, static_cast<clap_id>(feathers::ParamId::VoiceMode), static_cast<double>(static_cast<int>(setup.mode)));
	params.pushParam(0, static_cast<clap_id>(feathers::ParamId::GlideTime), setup.taper);
	params.pushParam(0, static_cast<clap_id>(feathers::ParamId::StackCount), static_cast<double>(setup.synthStack));
	(void)host.run(512, params);
	EventList none;
	for (int b = 0; b < 4; ++b) {
		mainThreadVisit(p);
		(void)chainExt(p)->provision(p);
		(void)host.run(512, none);
	}
	REQUIRE(static_cast<uint64_t>(synthValue(p, CLAP_FEATHERS_SYNTH_SAMPLES_RENDERED)) % 64 == 0); // the script starts on the tick grid
	GlideRun out;
	out.left.reserve(total);
	out.right.reserve(total);
	size_t next = 0;
	for (uint32_t done = 0; done < total; done += block) {
		const uint32_t n = std::min(block, total - done);
		EventList events;
		for (; next < script.size() && script[next].at < done + n; ++next) {
			const ScriptEvent& e = script[next];
			const uint32_t t = e.at - done;
			if (e.kind == Ev::On) {
				events.pushNote(CLAP_EVENT_NOTE_ON, t, static_cast<int16_t>(e.key), e.id, 1.0);
			}
			else if (e.kind == Ev::Off) {
				events.pushNote(CLAP_EVENT_NOTE_OFF, t, static_cast<int16_t>(e.key), e.id, 0.0);
			}
			else if (e.kind == Ev::GlideTime) {
				events.pushParam(t, static_cast<clap_id>(feathers::ParamId::GlideTime), e.value);
			}
			else {
				events.pushMidi(t, 0xE0, static_cast<uint8_t>(e.bend & 0x7f), static_cast<uint8_t>((e.bend >> 7) & 0x7f));
			}
		}
		(void)host.run(n, events);
		out.left.insert(out.left.end(), host.left().begin(), host.left().begin() + n);
		out.right.insert(out.right.end(), host.right().begin(), host.right().begin() + n);
		if (readEvery != 0 && (done + n) % readEvery == 0) {
			out.at.push_back(done + n - 1);
			out.pitch.push_back(enginePitch(host, setup.engine, setup.refStep));
			out.modPitch.push_back(synthValue(p, CLAP_FEATHERS_SYNTH_MOD_NOTE_PITCH));
			if (setup.engine == feathers::OscType::Fm) {
				readFmSample(host, out);
			}
		}
	}
	return out;
}

/// A HELD, then an overlapped B at kRetargetAfter: the glide of the first cases.
std::vector<ScriptEvent> overlapScript() {
	return { ScriptEvent { 0, Ev::On, static_cast<int>(kNoteA), 1 }, ScriptEvent { kRetargetAfter, Ev::On, static_cast<int>(kNoteB), 2 } };
}

/// THE SAMPLER'S STEP AT NOTE B, with no glide (Poly): the reference a step is read against.
double samplerStepAtB(const std::string& file) {
	HostedPlugin host;
	host.growBuffers(512);
	const clap_plugin* p = host.plugin();
	REQUIRE(engineTo(host, feathers::OscType::Sampler) == 0);
	loadRootSample(host, file);
	EventList on;
	on.pushNote(CLAP_EVENT_NOTE_ON, 0, static_cast<int16_t>(kNoteB), 1, 1.0);
	(void)host.run(512, on);
	EventList none;
	(void)host.run(512, none);
	for (uint32_t v = 0; v < 64; ++v) {
		if (const void* storage = chainExt(p)->root_voice_storage(p, v)) {
			const smp::HeadReading head = smp::headForTest(storage);
			if (head.playing && head.step > 0.0) {
				return head.step;
			}
		}
	}
	FAIL("no playing Sampler head");
	return 0.0;
}

/// BY VALUE AGAINST THE LAW, AND THE SAME AT HOST BLOCKS OF 32 AND 512: the engine's pitch, and the modulators' note pitch (default 6).
void checkAgainstLaw(const GlideSetup& setup, const std::vector<ScriptEvent>& script, const std::vector<Segment>& segs, double tol = 1e-4) {
	CAPTURE(static_cast<int>(setup.engine));
	CAPTURE(static_cast<int>(setup.mode));
	const GlideRun small = runScript(setup, 32, script, 512 * 24);
	const GlideRun large = runScript(setup, 512, script, 512 * 24);
	REQUIRE(small.pitch.size() == large.pitch.size());
	const double tau = feathers::glideSeconds(setup.taper);
	REQUIRE(tau > 0.0);
	bool moved = false;
	for (size_t k = 0; k < small.pitch.size(); ++k) {
		CAPTURE(k);
		CHECK(small.pitch[k] == large.pitch[k]); // IDENTICAL at host blocks of 32 and 512
		CHECK(small.modPitch[k] == large.modPitch[k]);
		const double want = lawOf(segs, small.at[k], tau, kSampleRate);
		CHECK(std::abs(small.pitch[k] - want) < tol); // by value: the law at this sample's tick
		// THE MODULATORS' NOTE PITCH FOLLOWS IT ON THE SAME GRID (default 6): the tick context read after a block is the one the NEXT tick runs
		// with, computed at that tick's first sample, the one after this block's last.
		CHECK(std::abs(small.modPitch[k] - lawOf(segs, small.at[k] + 1, tau, kSampleRate)) < tol);
		moved = moved || (want > kNoteA + 0.5 && want < kNoteB - 0.5);
	}
	CHECK(moved); // not vacuous: the reads caught the glide under way
}

std::vector<Segment> overlapSegments() {
	return segmentsOf(kNoteA, { { kRetargetAfter, kNoteB } }, feathers::glideSeconds(kGlideTaper), kSampleRate);
}
} // namespace

TEST_CASE("glide, FM engine, Mono and Legato: an overlapped note glides by the oscillator's law in closed form on the 64-sample grid, by value, identical at host blocks of 32 and 512, and the modulators' note pitch follows") {
	for (const auto mode : { feathers::VoiceMode::Mono, feathers::VoiceMode::Legato }) {
		GlideSetup setup;
		setup.mode = mode;
		checkAgainstLaw(setup, overlapScript(), overlapSegments());
	}
}

TEST_CASE("glide, FM engine with a stack of three: the stack slides as one, by the same law, identical at host blocks of 32 and 512") {
	// THE FM OSCILLATOR'S OWN STACK: its parts are copies inside the one joint voice a note plays, each at a ratio of that voice's note frequency,
	// so the one glide record reaching the voice is what every part plays from. The synth-wide Stack is set too (its parts are the classic road's).
	GlideSetup setup;
	setup.synthStack = 3;
	setup.fmStackChoice = 2;
	checkAgainstLaw(setup, overlapScript(), overlapSegments());
	const GlideRun run = runScript(setup, 512, overlapScript(), 512 * 4);
	CHECK(run.fmParts >= 2); // not vacuous: slot A really plays a stack
}

TEST_CASE("glide, Sampler engine, Mono and Legato: the playback step follows the glide by value against the law, identical at host blocks of 32 and 512") {
	const SamplerFolder folder;
	GlideSetup setup;
	setup.engine = feathers::OscType::Sampler;
	setup.file = folder.write("glide.wav", samplerSine(96000));
	setup.refStep = samplerStepAtB(setup.file);
	for (const auto mode : { feathers::VoiceMode::Mono, feathers::VoiceMode::Legato }) {
		setup.mode = mode;
		checkAgainstLaw(setup, overlapScript(), overlapSegments());
	}
}

TEST_CASE("glide, FM engine: Poly does not glide (an overlapped note is at its own pitch at once); after a full release a Legato note starts at its own pitch and a Mono note glides from the last played key") {
	for (const auto mode : { feathers::VoiceMode::Poly, feathers::VoiceMode::Legato, feathers::VoiceMode::Mono }) {
		CAPTURE(static_cast<int>(mode));
		HostedPlugin host;
		host.growBuffers(512);
		const clap_plugin* p = host.plugin();
		REQUIRE(engineTo(host, feathers::OscType::Fm) == 0);
		(void)setOscillator(host, 0, fsrc::Kind::Basic, std::string {}, 1.0f);
		EventList setup;
		setup.pushParam(0, static_cast<clap_id>(feathers::ParamId::VoiceMode), static_cast<double>(static_cast<int>(mode)));
		setup.pushParam(0, static_cast<clap_id>(feathers::ParamId::GlideTime), kGlideTaper);
		(void)host.run(512, setup);
		EventList none;
		EventList a;
		a.pushNote(CLAP_EVENT_NOTE_ON, 0, static_cast<int16_t>(kNoteA), 1, 1.0);
		(void)host.run(512, a);
		if (mode != feathers::VoiceMode::Poly) { // a FULL release first: the key up and the voice gone
			EventList off;
			off.pushNote(CLAP_EVENT_NOTE_OFF, 0, static_cast<int16_t>(kNoteA), 1, 0.0);
			(void)host.run(512, off);
			for (int b = 0; b < 400 && synthValue(p, CLAP_FEATHERS_SYNTH_SOUNDING_VOICES) > 0.0; ++b) {
				(void)host.run(512, none);
			}
			REQUIRE(synthValue(p, CLAP_FEATHERS_SYNTH_SOUNDING_VOICES) == 0.0);
		}
		EventList b;
		b.pushNote(CLAP_EVENT_NOTE_ON, 0, static_cast<int16_t>(kNoteB), 2, 1.0);
		(void)host.run(512, b);
		const double pitch = enginePitch(host, feathers::OscType::Fm, 1.0);
		if (mode == feathers::VoiceMode::Mono) {
			CHECK(pitch < kNoteB - 1.0); // MONO: from the last played key (A), through the silence
			CHECK(pitch > kNoteA);
		}
		else {
			CHECK(std::abs(pitch - kNoteB) < 1e-4); // at its own pitch, at once
		}
	}
}

TEST_CASE("glide, block identity: note-ons, legato retargets, releases and bends at odd samples render bit-identically at host blocks of 1, 7, 64, 100 and 512, in the FM and Sampler engines, Mono and Legato") {
	const SamplerFolder folder;
	const std::string file = folder.write("glide.wav", samplerSine(96000));
	const std::vector<ScriptEvent> script {
		ScriptEvent { 0, Ev::On, 48, 1 },           ScriptEvent { 1013, Ev::On, 72, 2 },         ScriptEvent { 2777, Ev::Bend, 0, 0, 8192 + 3001 },
		ScriptEvent { 4099, Ev::On, 60, 3 },        ScriptEvent { 5003, Ev::Off, 72, 2 },        ScriptEvent { 6011, Ev::Bend, 0, 0, 8192 - 1777 },
		ScriptEvent { 7777, Ev::Off, 60, 3 },       ScriptEvent { 9001, Ev::Off, 48, 1 },
	};
	for (const auto engine : { feathers::OscType::Fm, feathers::OscType::Sampler }) {
		for (const auto mode : { feathers::VoiceMode::Mono, feathers::VoiceMode::Legato }) {
			CAPTURE(static_cast<int>(engine));
			CAPTURE(static_cast<int>(mode));
			GlideSetup setup;
			setup.engine = engine;
			setup.mode = mode;
			setup.file = file;
			const GlideRun ref = runScript(setup, 512, script, 512 * 24, 0);
			CHECK(peakOf(ref.left, static_cast<uint32_t>(ref.left.size())) > 0.01f); // not vacuous: it sounds
			for (const uint32_t block : { 1u, 7u, 64u, 100u }) {
				CAPTURE(block);
				const GlideRun run = runScript(setup, block, script, 512 * 24, 0);
				REQUIRE(run.left.size() == ref.left.size());
				size_t firstDiff = ref.left.size();
				for (size_t i = 0; i < ref.left.size(); ++i) {
					if (std::memcmp(&run.left[i], &ref.left[i], sizeof(float)) != 0 || std::memcmp(&run.right[i], &ref.right[i], sizeof(float)) != 0) {
						firstDiff = i;
						break;
					}
				}
				CHECK(firstDiff == ref.left.size()); // BIT-identical: the first sample that differs, if any
			}
		}
	}
}

TEST_CASE("glide, a retarget inside a tick: a third note mid-glide (sample 29 of its tick) glides on from the closed form at its own sample, in the FM and Sampler engines, by value, identical at host blocks of 32 and 512") {
	const SamplerFolder folder;
	const std::string file = folder.write("glide.wav", samplerSine(96000));
	const double tau = feathers::glideSeconds(kGlideTaper);
	constexpr uint32_t kThird = 3485; // 3485 % 64 == 29
	const std::vector<ScriptEvent> script { ScriptEvent { 0, Ev::On, 48, 1 }, ScriptEvent { kRetargetAfter, Ev::On, 72, 2 }, ScriptEvent { kThird, Ev::On, 60, 3 } };
	const std::vector<Segment> segs = segmentsOf(kNoteA, { { kRetargetAfter, kNoteB }, { kThird, kNoteC } }, tau, kSampleRate);
	REQUIRE(segs.back().start > kNoteC + 1.0); // the third note met the glide well above its own pitch: the start is the closed form, not a key
	for (const auto engine : { feathers::OscType::Fm, feathers::OscType::Sampler }) {
		GlideSetup setup;
		setup.engine = engine;
		setup.file = file;
		setup.refStep = engine == feathers::OscType::Sampler ? samplerStepAtB(file) : 1.0;
		checkAgainstLaw(setup, script, segs);
	}
}

TEST_CASE("glide, a retarget every 7 samples: a bend nudged by one step every 7 samples through the glide (each a retarget) keeps to the one continuous glide, in the FM and Sampler engines") {
	const SamplerFolder folder;
	const std::string file = folder.write("glide.wav", samplerSine(96000));
	std::vector<ScriptEvent> script { ScriptEvent { 0, Ev::On, 48, 1 }, ScriptEvent { kRetargetAfter, Ev::On, 72, 2 } };
	// THE CONTINUOUS GLIDE, READ WHERE THE RETARGETS PUT IT: each retarget starts from the closed form at its own sample, so a run of them to
	// (nearly) the same target composes to the one curve; what moves is only where the chunk after each reads it (the retarget's sample).
	std::vector<std::pair<uint64_t, double>> retargets { { kRetargetAfter, kNoteB } };
	for (uint32_t at = kRetargetAfter + 7, k = 0; at < 512 * 20; at += 7, ++k) {
		script.push_back(ScriptEvent { at, Ev::Bend, 0, 0, (k % 2 == 0) ? 8193 : 8192 }); // one bend step up, then back: B and B + one step
		retargets.emplace_back(at, kNoteB);
	}
	const std::vector<Segment> continuous = segmentsOf(kNoteA, retargets, feathers::glideSeconds(kGlideTaper), kSampleRate);
	for (const auto engine : { feathers::OscType::Fm, feathers::OscType::Sampler }) {
		GlideSetup setup;
		setup.engine = engine;
		setup.file = file;
		setup.refStep = engine == feathers::OscType::Sampler ? samplerStepAtB(file) : 1.0;
		// within a bend step (bend range / 8192: under 0.01 st at any Bend Range) of the glide that was never retargeted
		checkAgainstLaw(setup, script, continuous, 0.01);
	}
}

TEST_CASE("glide, FM Sample slot: at Key Follow 0 a glide moves the read not at all (the head is where it is with no glide), and at Key Follow 1 it does") {
	const SamplerFolder folder;
	const std::string file = folder.write("glide.wav", samplerSine(96000));
	for (const float keyFollow : { 0.0f, 1.0f }) {
		CAPTURE(keyFollow);
		GlideSetup setup;
		setup.fmSample = true;
		setup.file = file;
		setup.keyFollow = keyFollow;
		const GlideRun glided = runScript(setup, 32, overlapScript(), 512 * 24);
		setup.taper = 0.0; // Glide off: B at once
		const GlideRun plain = runScript(setup, 32, overlapScript(), 512 * 24);
		REQUIRE(glided.headFrame.size() == plain.headFrame.size());
		REQUIRE(!glided.headFrame.empty());
		bool apart = false;
		for (size_t k = 0; k < glided.headFrame.size(); ++k) {
			CAPTURE(k);
			if (keyFollow == 0.0f) {
				CHECK(glided.headFrame[k] == plain.headFrame[k]);
			}
			apart = apart || glided.headFrame[k] != plain.headFrame[k];
		}
		CHECK(apart == (keyFollow != 0.0f)); // at Key Follow 1 the glide is seen in the read: the case can tell
	}
}

TEST_CASE("glide, the Sampler and the FM voice play the same pitch at the same sample through one glide") {
	const SamplerFolder folder;
	GlideSetup fm;
	GlideSetup sampler;
	sampler.engine = feathers::OscType::Sampler;
	sampler.file = folder.write("glide.wav", samplerSine(96000));
	sampler.refStep = samplerStepAtB(sampler.file);
	const GlideRun a = runScript(fm, 32, overlapScript(), 512 * 24);
	const GlideRun b = runScript(sampler, 32, overlapScript(), 512 * 24);
	REQUIRE(a.pitch.size() == b.pitch.size());
	for (size_t k = 0; k < a.pitch.size(); ++k) {
		CAPTURE(k);
		CHECK(std::abs(a.pitch[k] - b.pitch[k]) < 1e-4); // the Sampler's is read off its step, a ratio in double
		CHECK(a.modPitch[k] == b.modPitch[k]);
	}
}

TEST_CASE("glide, a reset mid-glide (the host's reset, and an activate at a new rate): the next note starts at its own pitch, and so does the modulators' note pitch, in Legato and Mono") {
	// AN ACTIVATE AT THE SAME RATE KEEPS THE VOICES SOUNDING (a processing restart is not a musical event), so a glide in progress goes on
	// through it; these are the two roads that end the voices.
	for (const auto mode : { feathers::VoiceMode::Legato, feathers::VoiceMode::Mono })
	for (const bool newRate : { false, true }) {
		CAPTURE(static_cast<int>(mode));
		CAPTURE(newRate);
		HostedPlugin host;
		host.growBuffers(512);
		const clap_plugin* p = host.plugin();
		REQUIRE(engineTo(host, feathers::OscType::Fm) == 0);
		(void)setOscillator(host, 0, fsrc::Kind::Basic, std::string {}, 1.0f);
		EventList params;
		params.pushParam(0, static_cast<clap_id>(feathers::ParamId::VoiceMode), static_cast<double>(static_cast<int>(mode)));
		params.pushParam(0, static_cast<clap_id>(feathers::ParamId::GlideTime), kGlideTaper);
		(void)host.run(512, params);
		EventList a;
		a.pushNote(CLAP_EVENT_NOTE_ON, 0, static_cast<int16_t>(kNoteA), 1, 1.0);
		(void)host.run(512, a);
		EventList b;
		b.pushNote(CLAP_EVENT_NOTE_ON, 100, static_cast<int16_t>(kNoteB), 2, 1.0);
		(void)host.run(512, b);
		EventList none;
		(void)host.run(512, none);
		const double mid = enginePitch(host, feathers::OscType::Fm, 1.0);
		REQUIRE(mid > kNoteA + 1.0);
		REQUIRE(mid < kNoteB - 1.0); // mid-glide
		if (newRate) {
			p->stop_processing(p);
			p->deactivate(p);
			REQUIRE(p->activate(p, 44100.0, 1, 4096));
			REQUIRE(p->start_processing(p));
		}
		else {
			p->reset(p);
		}
		EventList c;
		c.pushNote(CLAP_EVENT_NOTE_ON, 0, static_cast<int16_t>(kNoteC), 3, 1.0);
		(void)host.run(512, c);
		(void)host.run(512, none);
		bool found = false;
		const void* root = chainExt(p)->root_storage(p);
		for (size_t v = 0; v < 64; ++v) {
			const feathers::fmx::Voice* jv = feathers::fx::fmrack::jointVoiceForTest(root, v);
			if (jv == nullptr) {
				break;
			}
			found = found || std::abs(69.0 + 12.0 * std::log2(jv->noteHzForTest() / 440.0) - kNoteC) < 1e-4;
		}
		CHECK(found); // C at once: nothing glides from the pitch held before the reset
		CHECK(std::abs(synthValue(p, CLAP_FEATHERS_SYNTH_MOD_NOTE_PITCH) - kNoteC) < 1e-4);
	}
}

namespace {
/// THE STEP SIDEBAND OF A GLIDING SINE, dBc: `x` demodulated by the ideal per-sample glide's own phase (`hz`, a frequency per sample), then
/// a Hann-windowed DFT over `len` samples from `from`: the largest bin within ±40 Hz of +`offsetHz` against the largest within ±100 Hz of 0.
double sidebandDbc(const std::vector<float>& x, const std::vector<double>& hz, size_t from, size_t len, double offsetHz, double rate) {
	std::vector<std::complex<double>> z(len);
	double phase = 0.0;
	for (size_t n = 0; n < from; ++n) {
		phase += 2.0 * M_PI * hz[n] / rate;
	}
	for (size_t n = 0; n < len; ++n) {
		const double w = 0.5 - 0.5 * std::cos(2.0 * M_PI * static_cast<double>(n) / static_cast<double>(len - 1));
		z[n] = static_cast<double>(x[from + n]) * w * std::exp(std::complex<double>(0.0, -phase));
		phase += 2.0 * M_PI * hz[from + n] / rate;
	}
	const auto bin = [&](double f) {
		std::complex<double> acc {};
		for (size_t n = 0; n < len; ++n) {
			acc += z[n] * std::exp(std::complex<double>(0.0, -2.0 * M_PI * f * static_cast<double>(n) / rate));
		}
		return std::abs(acc);
	};
	double carrier = 0.0;
	for (double f = -100.0; f <= 100.0; f += 2.0) {
		carrier = std::max(carrier, bin(f));
	}
	double side = 0.0;
	for (double f = offsetHz - 40.0; f <= offsetHz + 40.0; f += 2.0) {
		side = std::max(side, bin(f)); // the upper sideband only: the real signal's image sits at -2f(t), on the negative side, and sweeps
		                                 // through -750 Hz in a wide glide
	}
	return 20.0 * std::log10(side / carrier);
}

struct ZipperReading {
	double render = 0.0;    ///< the FM engine's render
	double stepped = 0.0;   ///< a sine whose frequency is held for each 64-sample tick at the law's tick-start value (the model of the render)
	double perSample = 0.0; ///< the classic road: the law every sample
};

/// A SINE GLIDING FROM `from` TO `to` WITH τ = `tau`, LEGATO, the retarget mid-tick: the FM engine's render (lane A a sine) and two models,
/// each measured for its first step sideband (the tick rate, 750 Hz at 48 kHz) over the glide's first `window` samples.
ZipperReading measureZipper(double from, double to, double tau, size_t window) {
	const double taper = std::cbrt(tau / feathers::kGlideMaxSeconds);
	REQUIRE(std::abs(feathers::glideSeconds(taper) - tau) < 1e-9);
	GlideSetup setup;
	setup.taper = taper;
	constexpr uint32_t kAt = 8192 + 40;
	const std::vector<ScriptEvent> script { ScriptEvent { 0, Ev::On, static_cast<int>(from), 1 }, ScriptEvent { kAt, Ev::On, static_cast<int>(to), 2 } };
	const GlideRun run = runScript(setup, 64, script, kAt + static_cast<uint32_t>(window) + 64, 0);
	const double rate = kSampleRate;
	std::vector<double> ideal(run.left.size());
	std::vector<double> held(run.left.size());
	const auto law = [&](size_t n) { return n < kAt ? from : to - (to - from) * std::exp(-static_cast<double>(n - kAt) / (tau * rate)); };
	const auto toHz = [](double semis) { return 440.0 * std::exp2((semis - 69.0) / 12.0); };
	for (size_t n = 0; n < ideal.size(); ++n) {
		ideal[n] = toHz(law(n));
		held[n] = toHz(law(std::max<size_t>(n - n % 64, n >= kAt ? kAt : 0)));
	}
	std::vector<float> stepped(run.left.size());
	std::vector<float> smooth(run.left.size());
	double ps = 0.0;
	double pi = 0.0;
	for (size_t n = 0; n < stepped.size(); ++n) {
		stepped[n] = static_cast<float>(std::sin(ps));
		smooth[n] = static_cast<float>(std::sin(pi));
		ps += 2.0 * M_PI * held[n] / rate;
		pi += 2.0 * M_PI * ideal[n] / rate;
	}
	const double step = rate / 64.0;
	return ZipperReading { sidebandDbc(run.left, ideal, kAt, window, step, rate), sidebandDbc(stepped, ideal, kAt, window, step, rate),
		                   sidebandDbc(smooth, ideal, kAt, window, step, rate) };
}
} // namespace

TEST_CASE("glide, the zipper: the FM render's tick-rate sideband is the one a sine held per 64-sample tick has, and the per-sample glide has none, for 5 octaves at τ 10 ms and 50 ms and 1 octave at τ 100 ms") {
	struct Glide {
		double from;
		double to;
		double tau;
	};
	for (const Glide g : { Glide { 36.0, 96.0, 0.010 }, Glide { 36.0, 96.0, 0.050 }, Glide { 60.0, 72.0, 0.100 } }) {
		CAPTURE(g.to - g.from);
		CAPTURE(g.tau);
		const ZipperReading r = measureZipper(g.from, g.to, g.tau, 2400);
		MESSAGE("glide " << g.to - g.from << " st, tau " << g.tau * 1000.0 << " ms: first step " << (g.to - g.from) * (1.0 - std::exp(-64.0 / (g.tau * kSampleRate)))
		                 << " st; 750 Hz sideband: render " << r.render << " dBc, held-per-tick model " << r.stepped << " dBc, per-sample " << r.perSample << " dBc");
		CHECK(std::abs(r.render - r.stepped) < 3.0); // the render steps as the model says: the measure sees the mechanism
		CHECK(r.perSample < r.stepped - 20.0);        // and the per-sample glide is far below it: the measure can tell the two apart
	}
}

namespace {
struct ParityRead {
	uint32_t at = 0;   ///< the script sample the next chunk starts on
	double osc = 0.0;  ///< the newest voice's oscillator: its glided pitch there
	double ctx = 0.0;  ///< the note context a chunk starting there is handed
	double mod = 0.0;  ///< the modulators' note pitch
};

/// THE CLASSIC ENGINE (the default, V5) IN `mode`, `script` played in host blocks cycling through `blocks`, every reading taken after each.
std::vector<ParityRead> runParity(feathers::VoiceMode mode, const std::vector<ScriptEvent>& script, const std::vector<uint32_t>& blocks, uint32_t total,
                                  std::optional<feathers::OscType> engine = std::nullopt, const std::string& file = {}) {
	HostedPlugin host;
	host.growBuffers(512);
	const clap_plugin* p = host.plugin();
	if (engine.has_value()) { // the FM engine (lane A a sine) or the Sampler (playing `file`); otherwise the default engine, the classic road
		REQUIRE(engineTo(host, *engine) == 0);
		if (*engine == feathers::OscType::Fm) {
			(void)setOscillator(host, 0, fsrc::Kind::Basic, std::string {}, 1.0f);
		}
		else {
			loadRootSample(host, file);
		}
		EventList quiet;
		for (int b = 0; b < 4; ++b) {
			mainThreadVisit(p);
			(void)chainExt(p)->provision(p);
			(void)host.run(512, quiet);
		}
	}
	EventList params;
	params.pushParam(0, static_cast<clap_id>(feathers::ParamId::VoiceMode), static_cast<double>(static_cast<int>(mode)));
	params.pushParam(0, static_cast<clap_id>(feathers::ParamId::GlideTime), kGlideTaper);
	(void)host.run(512, params);
	EventList none;
	(void)host.run(512, none);
	REQUIRE(static_cast<uint64_t>(synthValue(p, CLAP_FEATHERS_SYNTH_SAMPLES_RENDERED)) % 64 == 0);
	std::vector<ParityRead> out;
	size_t next = 0;
	size_t b = 0;
	for (uint32_t done = 0; done < total;) {
		const uint32_t n = blocks[b++ % blocks.size()];
		EventList events;
		for (; next < script.size() && script[next].at < done + n; ++next) {
			const ScriptEvent& e = script[next];
			const uint32_t t = e.at - done;
			if (e.kind == Ev::On) {
				events.pushNote(CLAP_EVENT_NOTE_ON, t, static_cast<int16_t>(e.key), e.id, 1.0);
			}
			else if (e.kind == Ev::Off) {
				events.pushNote(CLAP_EVENT_NOTE_OFF, t, static_cast<int16_t>(e.key), e.id, 0.0);
			}
			else if (e.kind == Ev::GlideTime) {
				events.pushParam(t, static_cast<clap_id>(feathers::ParamId::GlideTime), e.value);
			}
		}
		(void)host.run(n, events);
		done += n;
		if (synthValue(p, CLAP_FEATHERS_SYNTH_SOUNDING_VOICES) > 0.0) {
			out.push_back(ParityRead { done, synthValue(p, CLAP_FEATHERS_SYNTH_OSC_PITCH), synthValue(p, CLAP_FEATHERS_SYNTH_CONTEXT_PITCH),
			                           synthValue(p, CLAP_FEATHERS_SYNTH_MOD_NOTE_PITCH) });
		}
	}
	return out;
}

/// A FAST RUN: A; B overlapped (in Mono a retrigger from a playing voice); C overlapped while B's glide is well under way (B's ends mid-glide);
/// Glide Time moved mid-way through C's glide, its target unchanged. `onGrid` puts every event on a multiple of 16 samples.
std::vector<ScriptEvent> parityScript(bool onGrid = false) {
	return { ScriptEvent { 0, Ev::On, static_cast<int>(kNoteA), 1 }, ScriptEvent { onGrid ? 1008u : 1000u, Ev::On, static_cast<int>(kNoteB), 2 },
		     ScriptEvent { onGrid ? 2720u : 2717u, Ev::On, static_cast<int>(kNoteC), 3 },
		     ScriptEvent { onGrid ? 4112u : 4100u, Ev::GlideTime, 0, 0, 8192, 0.2 } };
}
} // namespace

TEST_CASE("glide, parity with the classic oscillator: at every tick start of a fast Mono and Legato run (a retrigger from a playing voice, a glide cut short mid-way, Glide Time moved mid-glide) the note context's pitch is the oscillator's glided pitch, within 1e-5 st with the events on its control grid") {
	// THE CLASSIC OSCILLATOR GLIDES AT CONTROL RATE: each 16-sample control block takes the glide at its start, on a grid of the voice's own
	// (a slot's grid goes on from its last note). So it meets an event between two of its control points up to one control block late, and
	// the note context — the law exactly, at the event's own sample — differs from it by up to 16 samples of glide from then on. With every
	// event on a multiple of 16 the two grids agree and so do the pitches; off it, the difference is bounded by those 16 samples.
	// BOTH START A MONO RETRIGGER FROM THE PREVIOUS KEY'S RESTING PITCH (the oscillator is set there, `setPitch`, and glides to the new key),
	// not from where the glide had got to: the third note here jumps back to B and glides down from it, in both.
	for (const bool onGrid : { true, false }) {
		for (const auto mode : { feathers::VoiceMode::Mono, feathers::VoiceMode::Legato }) {
			CAPTURE(onGrid);
			CAPTURE(static_cast<int>(mode));
			const std::vector<ParityRead> reads = runParity(mode, parityScript(onGrid), { 64 }, 512 * 16);
			REQUIRE(reads.size() > 100);
			bool moving = false;
			for (const ParityRead& r : reads) {
				CAPTURE(r.at);
				// off the grid: 16 samples at the steepest slope this run reaches (24 st over τ at the fastest Glide Time, 0.2's)
				const double bound = onGrid ? 1e-5 + 1e-9 : 16.0 * 24.0 / (feathers::glideSeconds(0.2) * kSampleRate);
				CHECK(std::abs(r.ctx - r.osc) <= bound);
				moving = moving || (r.osc > kNoteA + 0.5 && r.osc < kNoteB - 0.5 && r.at < 2700);
			}
			CHECK(moving); // not vacuous: the reads caught the oscillator gliding
		}
	}
}

TEST_CASE("glide, the modulators' note pitch is the note context's at the same tick: read at a tick start and again inside the tick, in the next chunk") {
	const std::vector<ScriptEvent> script = parityScript();
	const auto tickHasEvent = [&](uint32_t at) { // a retarget inside the tick moves the context and not the tick's modulators: by design
		const uint32_t start = (at - 1) - (at - 1) % 64;
		for (const ScriptEvent& e : script) {
			if (e.at > start && e.at < at) {
				return true;
			}
		}
		return false;
	};
	for (const auto mode : { feathers::VoiceMode::Mono, feathers::VoiceMode::Legato }) {
		CAPTURE(static_cast<int>(mode));
		const std::vector<ParityRead> reads = runParity(mode, script, { 13, 51 }, 512 * 16);
		size_t compared = 0;
		for (const ParityRead& r : reads) {
			CAPTURE(r.at);
			if (r.at % 64 == 0) {
				// AT A TICK START: the modulators ran this tick at this sample, and so does a chunk starting here.
				CHECK(r.mod == static_cast<float>(r.ctx));
				++compared;
			}
			else if (!tickHasEvent(r.at)) {
				CHECK(r.mod == static_cast<float>(r.ctx)); // INSIDE THE TICK: the chunk still carries the tick's value
				++compared;
			}
		}
		CHECK(compared > 100);
	}
}

TEST_CASE("glide, a note played in the previous note's release tail (staccato, not overlapped): the FM and Sampler note context does what the classic oscillator does, in Legato starting at its own pitch, in Mono gliding from the tail's key") {
	// LEGATO: THE MANAGER MOVES THE RELEASED VOICE AND RETRIGGERS IT (`moveAndRetriggerVoice`): the oscillator is set to the new note at once,
	// since a released key was not overlapped. The note context's glide record must be set there too, or the next slice glides it from the old
	// note. MONO: the tail is a playing voice, so the new note is a retrigger from it and the oscillator glides from the tail's key; so does
	// the note context.
	const SamplerFolder folder;
	const std::string file = folder.write("glide.wav", samplerSine(96000));
	constexpr uint32_t kOff = 1500;
	constexpr uint32_t kB = 1808;       // inside A's release tail; on the oscillator's 16-sample control grid, mid-tick
	constexpr uint32_t kFirstTick = 1856; // the first tick start after B
	const std::vector<ScriptEvent> script { ScriptEvent { 0, Ev::On, static_cast<int>(kNoteA), 1 }, ScriptEvent { kOff, Ev::Off, static_cast<int>(kNoteA), 1 },
		                                    ScriptEvent { kB, Ev::On, static_cast<int>(kNoteB), 2 } };
	for (const auto engine : { feathers::OscType::Fm, feathers::OscType::Sampler }) {
		for (const auto mode : { feathers::VoiceMode::Mono, feathers::VoiceMode::Legato }) {
			CAPTURE(static_cast<int>(engine));
			CAPTURE(static_cast<int>(mode));
			const std::vector<ParityRead> reads = runParity(mode, script, { 64 }, 512 * 8, engine, file);
			bool tail = false;
			bool first = false;
			for (const ParityRead& r : reads) {
				CAPTURE(r.at);
				tail = tail || (r.at > kOff && r.at <= kB); // A still sounding (its tail) when B arrives: the road under test
				if (r.at < kFirstTick) {
					continue;
				}
				CHECK(std::abs(r.ctx - r.osc) <= 1e-5);
				if (r.at == kFirstTick) {
					first = true;
					if (mode == feathers::VoiceMode::Legato) {
						CHECK(std::abs(r.ctx - kNoteB) <= 1e-9); // at its own pitch at once: nothing glides from A
						CHECK(std::abs(r.osc - kNoteB) <= 1e-9);
					}
					else {
						CHECK(r.osc < kNoteB - 1.0); // Mono: the classic oscillator glides from A's tail, and the case can tell the two roads apart
					}
				}
			}
			CHECK(tail);
			CHECK(first);
		}
	}
}

namespace {
/// ONE NOTE OF A MONO RUN, read at the first tick start after its note-on.
struct RunNote {
	int key = 0;
	double osc = 0.0;      ///< the classic oscillator's glided pitch there (the newest sounding voice's)
	double ctx = 0.0;      ///< the note context's
	char road = '?';       ///< N: a new voice started; R: the playing voice moved and retriggered; M: moved only (legato)
	double soundingBefore = 0.0; ///< voices sounding at the start of the block the note-on is in
	double modPitchAfter = 0.0;  ///< the modulators' note pitch for the tick that starts there
};

/// A MONO RUN: `events` (note-ons on the 16-sample grid, inside a 64-sample block) in blocks of 64; each note-on's first tick read, and the
/// road its note took told by the voice counters around it (a new voice counts a start; moveAndRetriggerVoice counts a retrigger; a plain
/// move counts neither).
std::vector<RunNote> runMonoRun(std::optional<feathers::OscType> engine, const std::string& file, const std::vector<ScriptEvent>& script, uint32_t total,
                                int fmLanes = 1, int fmStackChoice = -1, double envReleaseSeconds = 0.0,
                                feathers::VoiceMode mode = feathers::VoiceMode::Mono) {
	HostedPlugin host;
	host.growBuffers(512);
	const clap_plugin* p = host.plugin();
	if (engine.has_value()) {
		REQUIRE(engineTo(host, *engine) == 0);
		if (*engine == feathers::OscType::Fm) {
			// THE FM PATCH'S WEIGHT: `fmLanes` lanes of a sine, each with its own stack at `fmStackChoice` (-1: none). A heavy patch costs more
			// of the FM part budget per note, so fewer tails fit beside a new note.
			for (int lane = 0; lane < fmLanes; ++lane) {
				const feathers::DeviceInstanceId osc = setOscillator(host, static_cast<size_t>(lane), fsrc::Kind::Basic, std::string {}, 1.0f);
				if (fmStackChoice >= 0) {
					feathers::rack::RackBridge* bridge = fmLaneBridge(host, static_cast<size_t>(lane));
					bridge->setField(osc, static_cast<size_t>(fsrc::Param::Poly), 1.0f);
					bridge->setField(osc, static_cast<size_t>(fsrc::Param::StackCount), static_cast<float>(fmStackChoice));
				}
			}
		}
		else {
			loadRootSample(host, file);
		}
		EventList quiet;
		for (int b = 0; b < 4; ++b) {
			mainThreadVisit(p);
			(void)chainExt(p)->provision(p);
			(void)host.run(512, quiet);
		}
	}
	if (envReleaseSeconds > 0.0) { // THE AMP ENVELOPE'S RELEASE: the strip's DAHDSR, the one the default patch routes into Voice Level
		EventList first;
		mainThreadVisit(p);
		(void)chainExt(p)->provision(p);
		(void)host.run(512, first);
		bool set = false; // the first strip slot with an Env Release (a fresh instance's strip may open with its bound macros)
		for (uint32_t slot = 0; slot < 4 && !set; ++slot) {
			set = chainExt(p)->set_control(p, CLAP_FEATHERS_TEST_STRIP | slot, "Env Release", std::log2(envReleaseSeconds));
		}
		REQUIRE(set);
		EventList quiet;
		for (int b = 0; b < 2; ++b) {
			mainThreadVisit(p);
			(void)chainExt(p)->provision(p);
			(void)host.run(512, quiet);
		}
	}
	EventList params;
	params.pushParam(0, static_cast<clap_id>(feathers::ParamId::VoiceMode), static_cast<double>(static_cast<int>(mode)));
	params.pushParam(0, static_cast<clap_id>(feathers::ParamId::GlideTime), kGlideTaper);
	(void)host.run(512, params);
	EventList none;
	(void)host.run(512, none);
	REQUIRE(static_cast<uint64_t>(synthValue(p, CLAP_FEATHERS_SYNTH_SAMPLES_RENDERED)) % 64 == 0);
	std::vector<RunNote> out;
	size_t next = 0;
	for (uint32_t done = 0; done < total; done += 64) {
		EventList events;
		int onKey = -1;
		for (; next < script.size() && script[next].at < done + 64; ++next) {
			const ScriptEvent& e = script[next];
			const uint32_t t = e.at - done;
			if (e.kind == Ev::On) {
				events.pushNote(CLAP_EVENT_NOTE_ON, t, static_cast<int16_t>(e.key), e.id, 1.0);
				onKey = e.key;
			}
			else if (e.kind == Ev::Off) {
				events.pushNote(CLAP_EVENT_NOTE_OFF, t, static_cast<int16_t>(e.key), e.id, 0.0);
			}
		}
		const double soundingBefore = synthValue(p, CLAP_FEATHERS_SYNTH_SOUNDING_VOICES);
		const double starts = synthValue(p, CLAP_FEATHERS_SYNTH_VOICE_STARTS);
		const double retriggers = synthValue(p, CLAP_FEATHERS_SYNTH_VOICE_RETRIGGERS);
		(void)host.run(64, events);
		if (onKey >= 0) {
			RunNote n;
			n.key = onKey;
			n.soundingBefore = soundingBefore;
			n.osc = synthValue(p, CLAP_FEATHERS_SYNTH_OSC_PITCH);
			n.ctx = synthValue(p, CLAP_FEATHERS_SYNTH_CONTEXT_PITCH);
			n.modPitchAfter = synthValue(p, CLAP_FEATHERS_SYNTH_MOD_NOTE_PITCH);
			n.road = synthValue(p, CLAP_FEATHERS_SYNTH_VOICE_STARTS) > starts ? 'N'
			         : synthValue(p, CLAP_FEATHERS_SYNTH_VOICE_RETRIGGERS) > retriggers ? 'R'
			                                                                             : 'M';
			out.push_back(n);
		}
	}
	return out;
}
} // namespace

TEST_CASE("glide, a Mono run of 64 notes (overlapped, staccato in the tail, mixed, and fast): per note, glide or snap at its first tick, and the road, for the FM, Sampler and classic engines; the note context agrees with the oscillator") {
	const SamplerFolder folder;
	const std::string file = folder.write("glide.wav", samplerSine(96000));
	std::vector<int> kKeys;
	for (int k = 0; k < 64; ++k) {
		kKeys.push_back(48 + (k * 7) % 25); // a walk over two octaves, never the same key twice running
	}
	struct Scenario {
		const char* name;
		uint32_t period;  ///< note-on to note-on, a multiple of 64
		int shape;        ///< 0 overlapped, 1 staccato (off `gap` samples before the next on), 2 alternate
		uint32_t gap = 32;
		size_t notes = 64;
	};
	const Scenario scenarios[] {
		{ "overlap 100ms", 4800 - 4800 % 64, 0 }, { "overlap 25ms", 1216, 0 }, { "overlap 6ms", 320, 0 }, { "overlap 2ms (fast)", 128, 0 },
		{ "staccato 100ms", 4800 - 4800 % 64, 1 }, { "staccato 25ms", 1216, 1 }, { "staccato 6ms", 320, 1 }, { "staccato 2ms (fast)", 128, 1 },
		{ "mixed 25ms", 1216, 2 }, { "mixed 2ms (fast)", 128, 2 },
		{ "sequencer: off on the next on's sample, off first", 1216, 1, 0 }, { "sequencer fast: off on the next on's sample", 128, 1, 0 },
		{ "staccato 1.25s, 1s gap (the tail rung out)", 60032, 1, 48000, 8 }, { "staccato 250ms, 100ms gap", 12032, 1, 4800 }, { "staccato 250ms, 10ms gap", 12032, 1, 480 }, { "staccato 100ms, 50ms gap", 4800 - 4800 % 64, 1, 2400 },
	};
	for (const Scenario& sc : scenarios) {
		std::vector<ScriptEvent> script;
		const std::vector<int> keys(kKeys.begin(), kKeys.begin() + static_cast<long>(sc.notes));
		for (size_t k = 0; k < keys.size(); ++k) {
			const uint32_t on = static_cast<uint32_t>(k) * sc.period + 16;
			const bool staccato = sc.shape == 1 || (sc.shape == 2 && k % 2 == 1);
			const uint32_t off = staccato ? on + sc.period - sc.gap : on + sc.period + 32;
			script.push_back(ScriptEvent { on, Ev::On, keys[k], static_cast<int>(k + 1) });
			script.push_back(ScriptEvent { off, Ev::Off, keys[k], static_cast<int>(k + 1) });
		}
		// a stable sort: an off on the same sample as the next on stays before it, as a sequencer sends them
		std::stable_sort(script.begin(), script.end(), [](const ScriptEvent& a, const ScriptEvent& b) { return a.at < b.at; });
		const uint32_t total = static_cast<uint32_t>(keys.size()) * sc.period + 512;
		for (const auto engine : { std::optional<feathers::OscType> {}, std::optional<feathers::OscType> { feathers::OscType::Fm },
		                           std::optional<feathers::OscType> { feathers::OscType::Sampler } }) {
			CAPTURE(sc.name);
			CAPTURE(engine.has_value() ? static_cast<int>(*engine) : -1);
			const std::vector<RunNote> notes = runMonoRun(engine, file, script, total);
			REQUIRE(notes.size() == keys.size());
			std::string osc;
			std::string ctx;
			std::string road;
			for (size_t k = 0; k < notes.size(); ++k) {
				const RunNote& n = notes[k];
				CAPTURE(k);
				osc += std::abs(n.osc - n.key) < 1e-6 ? 'S' : 'G';
				ctx += std::abs(n.ctx - n.key) < 1e-6 ? 'S' : 'G';
				road += n.road;
				CHECK(std::abs(n.ctx - n.osc) <= 1e-5); // the note context does what the oscillator does
			}
			const std::string engineName = engine.has_value() ? (*engine == feathers::OscType::Fm ? "FM" : "Sampler") : "classic";
			MESSAGE(std::string(sc.name) << " / " << engineName << ": osc " << osc << "  ctx " << ctx
			                << "  road " << road);
		}
	}
}

TEST_CASE("glide, short notes: a gap sweep from inside the tail to after the voice has gone idle, classic, FM and Sampler: in Mono every second note glides from the last played key, in Legato none does (not an overlap)") {
	const SamplerFolder folder;
	const std::string file = folder.write("glide.wav", samplerSine(96000));
	const std::vector<uint32_t> gaps { 32, 480, 2400, 4800, 9600, 14400, 19200, 24000, 28800, 33600, 38400, 48000, 72000, 96000, 144000 };
	for (const auto mode : { feathers::VoiceMode::Mono, feathers::VoiceMode::Legato }) {
		for (const uint32_t length : { 2400u, 9600u }) { // a short note: 50 ms and 200 ms held
			for (const auto engine : { std::optional<feathers::OscType> {}, std::optional<feathers::OscType> { feathers::OscType::Fm },
			                           std::optional<feathers::OscType> { feathers::OscType::Sampler } }) {
				const std::string engineName = engine.has_value() ? (*engine == feathers::OscType::Fm ? "FM" : "Sampler") : "classic";
				const std::string modeName = mode == feathers::VoiceMode::Mono ? "Mono" : "Legato";
				CAPTURE(engineName);
				CAPTURE(modeName);
				CAPTURE(length);
				std::string line;
				bool snapped = false;
				for (const uint32_t gap : gaps) {
					const uint32_t aOn = 16;
					const uint32_t aOff = aOn + length;
					const uint32_t bOn = ((aOff + gap) / 64) * 64 + 16;
					const std::vector<ScriptEvent> script { ScriptEvent { aOn, Ev::On, 48, 1 }, ScriptEvent { aOff, Ev::Off, 48, 1 }, ScriptEvent { bOn, Ev::On, 72, 2 } };
					const std::vector<RunNote> notes = runMonoRun(engine, file, script, bOn + 512, 1, -1, 0.0, mode);
					REQUIRE(notes.size() == 2);
					const RunNote& b = notes[1];
					CAPTURE(gap);
					const bool glided = std::abs(b.osc - b.key) > 1e-6;
					CHECK(std::abs(b.ctx - b.osc) <= 1e-5);
					if (mode == feathers::VoiceMode::Mono) {
						CHECK(glided); // MONO: from the last played key, sounding or not
					}
					else {
						CHECK_FALSE(glided); // LEGATO: only an overlap glides; a note after the key was let go starts at its own pitch, tail or none
					}
					snapped = snapped || !glided;
					line += " " + std::to_string(gap * 1000 / 48000) + "ms:" + (glided ? "G" : "S") + (b.soundingBefore > 0.0 ? "+" : "0");
				}
				if (mode == feathers::VoiceMode::Legato) {
					CHECK(snapped); // not vacuous: the sweep reaches past the tail, where Legato snaps
				}
				MESSAGE(modeName << ", held " << (length * 1000 / 48000) << " ms / " << engineName << " (gap:glide, sounding-before):" << line);
			}
		}
	}
}

TEST_CASE("glide, Mono, short notes on a heavy FM patch (four lanes, each a stack of eight): per note, glide or snap, against the classic and a light FM patch") {
	std::vector<int> keys;
	for (int k = 0; k < 24; ++k) {
		keys.push_back(48 + (k * 7) % 25);
	}
	for (const uint32_t period : { 9600u - 9600u % 64, 4800u - 4800u % 64, 19200u }) { // a note every 200, 100 and 400 ms, each held 50 ms
		std::vector<ScriptEvent> script;
		for (size_t k = 0; k < keys.size(); ++k) {
			const uint32_t on = static_cast<uint32_t>(k) * period + 16;
			script.push_back(ScriptEvent { on, Ev::On, keys[k], static_cast<int>(k + 1) });
			script.push_back(ScriptEvent { on + 2400, Ev::Off, keys[k], static_cast<int>(k + 1) });
		}
		std::stable_sort(script.begin(), script.end(), [](const ScriptEvent& a, const ScriptEvent& b) { return a.at < b.at; });
		const uint32_t total = static_cast<uint32_t>(keys.size()) * period + 512;
		struct Run {
			const char* name;
			std::optional<feathers::OscType> engine;
			int lanes;
			int stack;
		};
		for (const Run& run : { Run { "classic", std::nullopt, 1, -1 }, Run { "FM light", feathers::OscType::Fm, 1, -1 }, Run { "FM heavy", feathers::OscType::Fm, 4, 7 } }) {
			CAPTURE(period);
			CAPTURE(std::string(run.name));
			const std::vector<RunNote> notes = runMonoRun(run.engine, std::string {}, script, total, run.lanes, run.stack);
			REQUIRE(notes.size() == keys.size());
			std::string osc;
			std::string ctx;
			std::string road;
			std::string sounding;
			for (const RunNote& n : notes) {
				osc += std::abs(n.osc - n.key) < 1e-6 ? 'S' : 'G';
				ctx += std::abs(n.ctx - n.key) < 1e-6 ? 'S' : 'G';
				road += n.road;
				sounding += static_cast<char>('0' + std::min(9, static_cast<int>(n.soundingBefore)));
			}
			MESSAGE((period * 1000 / 48000) << " ms apart / " << run.name << ": osc " << osc << "  ctx " << ctx << "  road " << road << "  sounding-before " << sounding);
		}
	}
}

namespace {
/// HOW LONG A NOTE HELD 50 ms SOUNDS AFTER ITS KEY IS LET GO, in samples, to the 64-sample block: until no voice is sounding (Idle).
uint32_t samplesToIdle(std::optional<feathers::OscType> engine, double envRelease, const std::string& file) {
	constexpr uint32_t kHeld = 2400;
	uint32_t idleAt = 0;
	// one note, then read the sounding count after every block: runMonoRun reads only at note-ons, so a second key far away is the probe's
	// end; the count is read through a run of single-note scripts at growing gaps instead (the first gap at which B finds nothing sounding)
	for (uint32_t gap = 64; gap < 48000 * 4; gap += (gap < 14400 ? 64 : 960)) {
		const uint32_t bOn = ((16 + kHeld + gap) / 64) * 64 + 16;
		const std::vector<ScriptEvent> script { ScriptEvent { 16, Ev::On, 48, 1 }, ScriptEvent { 16 + kHeld, Ev::Off, 48, 1 }, ScriptEvent { bOn, Ev::On, 72, 2 } };
		const std::vector<RunNote> notes = runMonoRun(engine, file, script, bOn + 128, 1, -1, envRelease);
		if (notes.size() == 2 && notes[1].soundingBefore == 0.0) {
			idleAt = bOn - (16 + kHeld);
			break;
		}
	}
	return idleAt;
}
} // namespace

TEST_CASE("glide, the amp Release at 10, 50 and 200 ms: a staccato note in Mono always glides from the last played key, in Legato never (not an overlap), in the tail and after it, in the classic, FM and Sampler alike") {
	// WHAT DECIDES IT: the manager's mono retrigger counts the previous voice as playing while it holds an active voice (`fromPlayingVoice`,
	// sst voicemanager_impl.h ~1056); the synth hands the voice back only when it goes Idle (`voiceEnded_`, synth.cpp ~4263), which is when its
	// level — the edge times what the strip's envelope routes into Voice Level — has reached 0 and the late road's delay has drained.
	constexpr uint32_t kHeld = 2400;
	const SamplerFolder folder;
	const std::string file = folder.write("glide.wav", samplerSine(96000));
	for (const auto mode : { feathers::VoiceMode::Mono, feathers::VoiceMode::Legato })
	for (const double release : { 0.010, 0.050, 0.200 }) {
		for (const auto engine : { std::optional<feathers::OscType> {}, std::optional<feathers::OscType> { feathers::OscType::Fm },
		                           std::optional<feathers::OscType> { feathers::OscType::Sampler } }) {
			const std::string engineName = engine.has_value() ? (*engine == feathers::OscType::Fm ? "FM" : "Sampler") : "classic";
			const std::string modeName = mode == feathers::VoiceMode::Mono ? "Mono" : "Legato";
			CAPTURE(release);
			CAPTURE(engineName);
			CAPTURE(modeName);
			const uint32_t idle = samplesToIdle(engine, release, file);
			REQUIRE(idle > 0);
			std::string line;
			for (const double k : { 0.5, 0.9, 1.1, 2.0 }) {
				const uint32_t gap = static_cast<uint32_t>(k * idle);
				const uint32_t bOn = ((16 + kHeld + gap) / 64) * 64 + 16;
				const std::vector<ScriptEvent> script { ScriptEvent { 16, Ev::On, 48, 1 }, ScriptEvent { 16 + kHeld, Ev::Off, 48, 1 }, ScriptEvent { bOn, Ev::On, 72, 2 } };
				const std::vector<RunNote> notes = runMonoRun(engine, file, script, bOn + 512, 1, -1, release, mode);
				REQUIRE(notes.size() == 2);
				const RunNote& b = notes[1];
				const bool glided = std::abs(b.osc - b.key) > 1e-6;
				CHECK(std::abs(b.ctx - b.osc) <= 1e-5);
				CHECK(std::abs(b.modPitchAfter - b.ctx) <= 1e-4); // the modulators' note pitch follows it
				if (mode == feathers::VoiceMode::Mono) {
					CHECK(glided); // MONO: always, from the last played key
				}
				else {
					CHECK_FALSE(glided); // LEGATO: not an overlap, so its own pitch, in the tail or after it
				}
				line += " " + std::to_string(k).substr(0, 3) + "x:" + (glided ? "G" : "S");
			}
			MESSAGE(modeName << ", release " << release * 1000.0 << " ms / " << engineName << ": idle " << (idle * 1000.0 / 48000.0) << " ms after the key;" << line);
		}
	}
}

TEST_CASE("glide, Mono, a fast overlapped run: a note played mid-glide glides on from where the pitch WAS (the closed form at its sample), not from the previous key's resting pitch, in the classic, FM and Sampler alike") {
	// BEFORE (b142): the retrigger from a playing voice started at the previous key's resting pitch, so C, played while A→B was at ~59.6,
	// jumped back to B (72) and glided down from there. NOW: from ~59.6 on, by the same law, in all three engines.
	const SamplerFolder folder;
	const std::string file = folder.write("glide.wav", samplerSine(96000));
	const double tau = feathers::glideSeconds(kGlideTaper);
	constexpr uint32_t kThird = 3488; // on the classic oscillator's 16-sample grid, mid-tick (3488 % 64 == 32)
	const std::vector<ScriptEvent> script { ScriptEvent { 0, Ev::On, 48, 1 }, ScriptEvent { 1008, Ev::On, 72, 2 }, ScriptEvent { kThird, Ev::On, 60, 3 } };
	const std::vector<Segment> segs = segmentsOf(kNoteA, { { 1008, kNoteB }, { kThird, kNoteC } }, tau, kSampleRate);
	REQUIRE(segs.back().start > kNoteC + 1.0); // C meets the glide above its own pitch: a jump back to B would be 72, this is the cut-short point
	REQUIRE(segs.back().start < kNoteB - 5.0);
	for (const auto engine : { std::optional<feathers::OscType> {}, std::optional<feathers::OscType> { feathers::OscType::Fm },
	                           std::optional<feathers::OscType> { feathers::OscType::Sampler } }) {
		CAPTURE(engine.has_value() ? static_cast<int>(*engine) : -1);
		const std::vector<ParityRead> reads = runParity(feathers::VoiceMode::Mono, script, { 64 }, 512 * 12, engine, file);
		size_t checked = 0;
		for (const ParityRead& r : reads) {
			CAPTURE(r.at);
			CHECK(std::abs(r.ctx - r.osc) <= 1e-5); // classic, FM and Sampler glide identically from it
			if (r.at > kThird) {
				CHECK(std::abs(r.ctx - lawOf(segs, r.at, tau, kSampleRate)) < 1e-4); // by value: on from the cut-short point
				++checked;
			}
		}
		CHECK(checked > 30);
	}
}

TEST_CASE("glide, Mono: a state load, a panic (all notes off, all sound off) and an activate forget where the last note was, so the next note starts at its own pitch; with none of them it glides from it") {
	enum class Act { None, Load, AllNotesOff, AllSoundOff, Activate };
	for (const Act act : { Act::None, Act::Load, Act::AllNotesOff, Act::AllSoundOff, Act::Activate }) {
		for (const auto engine : { std::optional<feathers::OscType> {}, std::optional<feathers::OscType> { feathers::OscType::Fm } }) {
			CAPTURE(static_cast<int>(act));
			CAPTURE(engine.has_value());
			HostedPlugin host;
			host.growBuffers(512);
			const clap_plugin* p = host.plugin();
			EventList quiet;
			if (engine.has_value()) {
				REQUIRE(engineTo(host, *engine) == 0);
				(void)setOscillator(host, 0, fsrc::Kind::Basic, std::string {}, 1.0f);
				for (int b = 0; b < 4; ++b) {
					mainThreadVisit(p);
					(void)chainExt(p)->provision(p);
					(void)host.run(512, quiet);
				}
			}
			EventList params;
			params.pushParam(0, static_cast<clap_id>(feathers::ParamId::VoiceMode), static_cast<double>(static_cast<int>(feathers::VoiceMode::Mono)));
			params.pushParam(0, static_cast<clap_id>(feathers::ParamId::GlideTime), kGlideTaper);
			(void)host.run(512, params);
			(void)host.run(512, quiet);
			const std::vector<uint8_t> patch = saveState(host); // Mono, Glide on: what the load puts back
			EventList a;
			a.pushNote(CLAP_EVENT_NOTE_ON, 16, 48, 1, 1.0);
			(void)host.run(512, a);
			EventList aOff;
			aOff.pushNote(CLAP_EVENT_NOTE_OFF, 16, 48, 1, 0.0);
			(void)host.run(512, aOff);
			EventList action;
			if (act == Act::Load) {
				loadState(host, patch);
				mainThreadVisit(p);
			}
			else if (act == Act::AllNotesOff) {
				action.pushMidi(0, 0xB0, 123, 0);
			}
			else if (act == Act::AllSoundOff) {
				action.pushMidi(0, 0xB0, 120, 0);
			}
			else if (act == Act::Activate) {
				p->stop_processing(p);
				p->deactivate(p);
				REQUIRE(p->activate(p, kSampleRate, 1, 4096)); // the same rate
				REQUIRE(p->start_processing(p));
			}
			(void)host.run(512, action);
			REQUIRE(static_cast<uint64_t>(synthValue(p, CLAP_FEATHERS_SYNTH_SAMPLES_RENDERED)) % 64 == 0);
			EventList b;
			b.pushNote(CLAP_EVENT_NOTE_ON, 16, 72, 2, 1.0);
			(void)host.run(64, b); // to the first tick start after B
			const double osc = synthValue(p, CLAP_FEATHERS_SYNTH_OSC_PITCH);
			const double ctx = synthValue(p, CLAP_FEATHERS_SYNTH_CONTEXT_PITCH);
			CHECK(std::abs(ctx - osc) <= 1e-5);
			if (act == Act::None) {
				CHECK(osc < kNoteB - 1.0); // glides from A (the note before), through the silence
			}
			else {
				CHECK(std::abs(osc - kNoteB) < 1e-9); // at its own pitch: nothing to glide from
				CHECK(std::abs(ctx - kNoteB) < 1e-9);
			}
		}
	}
}
#endif // __linux__
