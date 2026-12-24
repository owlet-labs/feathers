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

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"
#include "sigpipe_trace.h"

#include "clap_probe/probe_ext.h"
#include "device/tick_window.h"
#include "fx/plugin/plugin_body.h"
#include "fx/delay/delay_lanes.h"
#include "fx/delay/delay_types.h"
#include "fx/fmrack/fm_rack_types.h"
#include "fx/plugin/plugin_types.h"
#include "hosting/clap_guest.h"
#include "hosting/declared.h"
#include "fx/plugin/declared_device.h"
#include "plugin/device_registry.h"
#include "hosting/hosting_prefs.h"
#include "hosting/module.h"
#include "hosting/plugin_directory.h"
#include "hosting/silence_gate.h"
#include "plugin/editor_lanes.h"
#include "plugin/gui_bridge.h"
#include "plugin/synth.h"
#include "hostslots/slot_pool.h"
#include "plugin/chain_preset.h"
#include "plugin/device_preset.h"
#include "plugin/editor_prefs.h"
#include "plugin/ui/card_factory.h"
#include "plugin/ui/device_control.h"
#include "plugin/ui/knob.h"
#include "plugin/ui/knob_list.h"
#include "plugin/ui/mod_route_menu.h"
#include "plugin/ui/per_sound_mark.h"
#include "plugin/ui/edit_history.h"
#include "plugin/ui/plugin_card.h"
#include "plugin/ui/theme.h"
#include "plugin/ui/plugin_folders.h"
#include "plugin/ui/plugin_offer.h"
#include "plugin/ui/settings_screen.h"
#if defined(FEATHERS_VST3_PROBE_PATH)
#include "hosting/vst3_module.h"
#endif
#include "rack/scene_table.h"
#include "rack/inner_chain.h"
#include "rack/rack_axes.h"
#include "rack/rack_bridge.h"
#include "rack/rack_device.h"
#include "rack/parallel_rack.h"
#include "rack/rack_engine.h"
#include "rack/site_chains.h"
#include "rack/slot_owner.h"
#include "backplane/routing.h"
#include "backplane/route_reach.h"

#include <algorithm>
#include <array>
#include <set>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <limits>
#include <mutex>
#if !defined(_WIN32)
#include <sys/wait.h>
#include <unistd.h>
#endif
#include <cmath>
#include <cstring>
#include <filesystem>
#include <map>
#include <cstdio>
#include <fstream>
#include <new>
#include <cstdlib>
#include <numbers>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

/// Which controls hear their right ear, under a name Xlib's macro of the same spelling leaves alone.
using EarControls = feathers::device::ControlMask;
#include "test_heap.h"

namespace {
/// THIS THREAD'S ALLOCATIONS WHILE A CASE COUNTS THEM: what a block run from it takes from the heap.
thread_local bool gCountAllocations = false;
thread_local size_t gAllocations = 0;
void* countedAlloc(std::size_t n) {
	gAllocations += gCountAllocations ? 1u : 0u;
	void* p = feathers::test::heapAlloc(n);
	if (p == nullptr) {
		throw std::bad_alloc();
	}
	return p;
}
} // namespace

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmismatched-new-delete"
void* operator new(std::size_t n) { return countedAlloc(n); }
void* operator new[](std::size_t n) { return countedAlloc(n); }
void operator delete(void* p) noexcept { feathers::test::heapFree(p); }
void operator delete[](void* p) noexcept { feathers::test::heapFree(p); }
void operator delete(void* p, std::size_t) noexcept { feathers::test::heapFree(p); }
void operator delete[](void* p, std::size_t) noexcept { feathers::test::heapFree(p); }
#include "nothrow_new_forwarding.h"
#pragma GCC diagnostic pop

#if defined(__linux__)
#include <chrono>
#include <thread>
#include <X11/Xlib.h> // after the headers above: its macros (None, Status, Bool) collide with theirs
#include <X11/keysym.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
// THE MACROS XLIB LEAVES BEHIND would rewrite this file's own names (`Status`, `None`, `Bool`, `True`, `False`): the types stay, the macros go.
#undef Status
#undef None
#undef Bool
#undef True
#undef False
#endif

#ifndef FEATHERS_CLAP_PROBE_PATH
#error "the build gives this test the path of the probe .clap (tests/CMakeLists.txt)"
#endif

// **A HOSTED CLAP PLUGIN, AGAINST A PROBE WHOSE CONTRACT IS ITS OWN DECLARATION.** The probe (`tests/fixtures/clap_probe`)
// is a stereo gain, parameter 7, default 0.5, range 0..2, built as a real .clap module and opened through `clap_entry`.
// Every expected value below is read from `probe_ext.h`, the probe's declaration, never from the code that hosts it. Its
// test extension reports what the PLUGIN saw (call counts, the thread of each call, frames per call), so a host that
// skips or moves a call cannot hide it.

using namespace feathers;
namespace probe = feathers::test::probe;

namespace {

/// THE DEVICE MAY BE POINTED AT A PLUGIN FILE BY THE ENVIRONMENT IN THESE TESTS (a release build would not allow it): the identity cases switch it off for their scope.
const bool kEnvOverrideOn = (fx::plugin::setEnvOverrideAllowed(true), true);
/// HOSTING IS OFF BY DEFAULT IN THE PRODUCT; these cases are about hosting, so they switch it on once (the cases about the preference set it as they need).
const bool kHostingOn = (hosting::setHostingEnabled(true), true);

const std::string kProbePath = FEATHERS_CLAP_PROBE_PATH;

void setGuestPath(const std::string& path) {
#if defined(_WIN32)
	_putenv_s(fx::plugin::kPathVariable, path.c_str());
#else
	setenv(fx::plugin::kPathVariable, path.c_str(), 1);
#endif
}

probe::Report reportOf(const clap_plugin* plugin) {
	REQUIRE(plugin != nullptr);
	const auto* ext = static_cast<const probe::Extension*>(plugin->get_extension(plugin, probe::kExtensionId));
	REQUIRE(ext != nullptr);
	probe::Report r;
	ext->report(plugin, &r);
	return r;
}

constexpr double kRate = 48000.0;

} // namespace

// SCENES' PER-SOUND EDITING IS SWITCHED OFF IN THE PRODUCT (`rack/scene_table.h`); the cases in this file that test the dormant code run with the switch on, and the cases
// that say what the product does with it off (an ordinary base edit, no offset, a saved member ignored) turn it off for their own length.
static const feathers::rack::ScenesOnForTest kScenesOnForThisBinary { true };

TEST_CASE("the probe loads and scales a buffer by its default gain") {
	std::string error;
	std::unique_ptr<hosting::ClapGuest> guest = hosting::ClapGuest::open(kProbePath, {}, {}, error);
	REQUIRE_MESSAGE(guest != nullptr, error);
	REQUIRE(error.empty());
	REQUIRE(guest->activate(kRate, 256));

	std::array<float, 100> l {};
	std::array<float, 100> r {};
	for (size_t i = 0; i < l.size(); ++i) {
		l[i] = 0.01f * static_cast<float>(i) - 0.3f;
		r[i] = 0.7f - 0.005f * static_cast<float>(i);
	}
	const auto inL = l;
	const auto inR = r;
	REQUIRE(guest->processStereo(l.data(), r.data(), static_cast<int>(l.size())));

	// THE PROBE'S DECLARED DEFAULT, per sample, on both channels.
	const float gain = static_cast<float>(probe::kGainDefault);
	for (size_t i = 0; i < l.size(); ++i) {
		CAPTURE(i);
		CHECK(l[i] == doctest::Approx(gain * inL[i]).epsilon(1e-6));
		CHECK(r[i] == doctest::Approx(gain * inR[i]).epsilon(1e-6));
	}
	// AND THE PLUGIN SAW THE LIFECYCLE IN ORDER: one activate told the rate and the longest call, one start, one answered process.
	const probe::Report rep = reportOf(guest->raw());
	CHECK(rep.init == 1);
	CHECK(rep.activate == 1);
	CHECK(rep.sampleRate == kRate);
	CHECK(rep.maxFrames == 256);
	CHECK(rep.startProcessing == 1);
	CHECK(rep.process == 1);
	CHECK(rep.processRefused == 0);
	CHECK(rep.frames[0] == 100);
	// NON-VACUOUS: the output is not the input.
	CHECK(l[99] != doctest::Approx(inL[99]));
}

TEST_CASE("a file that is not a plugin is refused with a reason, and nothing is left loaded") {
	std::string error;
	CHECK(hosting::ClapGuest::open("/nonexistent/none.clap", {}, {}, error) == nullptr);
	CHECK(!error.empty());
	CHECK(hosting::openHostedPlugin("/nonexistent/none.clap").plugin == nullptr);
}

namespace {

/// A MODULATOR WHOSE EVERY READING IS KNOWN: tick `n` (from 0) publishes `((n % 7) + 1) / 8`, and logs it as it does, so a test restates the plugin's
/// expected `param_mod` from the source's own numbers and not from anything the device computed.
std::vector<float>& rampLog() {
	static std::vector<float> log;
	return log;
}
struct Ramp {
	float value = 0.0f;
};
constexpr device::SourceDesc kRampSources[] = { { .key = "ramp", .name = "Test Ramp" } };
constexpr device::ModOps kRampOps {
	.stateBytes = sizeof(Ramp),
	.stateAlign = alignof(Ramp),
	.construct = [](void* s) { new (s) Ramp {}; },
	.destruct = [](void* s) { static_cast<Ramp*>(s)->~Ramp(); },
	.prepare = [](void*, double) {},
	.reset = [](void*) {},
	.setFields = [](void*, const float*, size_t) {},
	.blockSamples = 64,
	.tick =
	    [](void* s, const device::ModTickContext&) {
		    std::vector<float>& log = rampLog();
		    static_cast<Ramp*>(s)->value = static_cast<float>(log.size() % 7 + 1) / 8.0f;
		    log.push_back(static_cast<Ramp*>(s)->value);
	    },
	.outputAt = [](const void* s, size_t) { return static_cast<const Ramp*>(s)->value; },
	.playhead = nullptr,
};
const device::Descriptor kRampDesc {
	.traits = { .tag = "TRMP", .name = "Test Ramp", .hasCard = false, .hasExpanded = false, .perVoiceControl = -1 },
	.params = {},
	.outputs = kRampSources,
	.mod = &kRampOps,
};

/// A CHAIN READY TO RUN holding the hosted Plugin device. The catalogue knows that one device, as it is in the build.
/// A MODULATOR THAT PUBLISHES 1.0, always: a route's offset is then its amount times the destination's span, and nothing else.
constexpr device::SourceDesc kConstSources[] = { { .key = "one", .name = "Test One" } };
constexpr device::ModOps kConstOps {
	.stateBytes = sizeof(Ramp),
	.stateAlign = alignof(Ramp),
	.construct = [](void* s) { new (s) Ramp {}; },
	.destruct = [](void* s) { static_cast<Ramp*>(s)->~Ramp(); },
	.prepare = [](void*, double) {},
	.reset = [](void*) {},
	.setFields = [](void*, const float*, size_t) {},
	.blockSamples = 64,
	.tick = [](void*, const device::ModTickContext&) {},
	.outputAt = [](const void*, size_t) { return 1.0f; },
	.playhead = nullptr,
};
const device::Descriptor kConstDesc {
	.traits = { .tag = "TCNS", .name = "Test One", .hasCard = false, .hasExpanded = false, .perVoiceControl = -1 },
	.params = {},
	.outputs = kConstSources,
	.mod = &kConstOps,
};

/// THE SAME CONSTANT FROM A SOURCE THAT DECLARES ITSELF BIPOLAR (fixed: no switch), so a route from it reaches both ways.
constexpr device::SourceDesc kBipolarSources[] = { { .key = "both", .name = "Test Both", .bipolar = true } };
const device::Descriptor kBipolarDesc {
	.traits = { .tag = "TBIP", .name = "Test Both", .hasCard = false, .hasExpanded = false, .perVoiceControl = -1 },
	.params = {},
	.outputs = kBipolarSources,
	.mod = &kConstOps,
};

/// A MODULATOR WHOSE ONE OUTPUT IS ALWAYS AN EAR PAIR: 1.0 to the left, and to the right what a case says (0.25).
float gPairRight = 0.25f;
constexpr device::SourceDesc kPairSources[] = { { .key = "ears", .name = "Test Ears", .pairAlways = true } };
const device::ModOps kPairOps = [] {
	device::ModOps o = kConstOps;
	o.outputPairAt = [](const void*, size_t) { return device::EarPair { 1.0f, gPairRight }; };
	return o;
}();
const device::Descriptor kPairDesc {
	.traits = { .tag = "TEAR", .name = "Test Ears", .hasCard = false, .hasExpanded = false, .perVoiceControl = -1 },
	.params = {},
	.outputs = kPairSources,
	.mod = &kPairOps,
};

const device::Descriptor* findPlugin(void*, const char* tag) {
	if (device::sameTag(tag, kPairDesc.traits.tag)) {
		return &kPairDesc;
	}
	if (device::sameTag(tag, kBipolarDesc.traits.tag)) {
		return &kBipolarDesc;
	}
	if (device::sameTag(tag, kConstDesc.traits.tag)) {
		return &kConstDesc;
	}
	if (device::sameTag(tag, kRampDesc.traits.tag)) {
		return &kRampDesc;
	}
	if (device::sameTag(tag, fx::plugin::kDescriptor.traits.tag)) {
		return &fx::plugin::kDescriptor;
	}
	return fx::plugin::declared::find(tag); // a device made from a plugin's declaration, where one has been learnt
}
const device::Catalogue kPluginCatalogue { nullptr, &findPlugin };

size_t seatPlugin(rack::InnerChain& chain) {
	rack::RackBridge* b = chain.bridge();
	REQUIRE(b != nullptr);
	const DeviceInstanceId id = b->addDevice(fx::plugin::kDescriptor.traits.tag);
	REQUIRE(id != kNoInstance);
	b->drain();
	const size_t lane = chain.engine().slotOf(id);
	REQUIRE(lane != rack::RackEngine::kNoSlot);
	return lane;
}

void* storageIn(rack::InnerChain& chain, size_t lane) { return chain.engine().slotAtLane(lane).storage.get(); }

const hosting::ClapGuest* guestIn(rack::InnerChain& chain, size_t lane) {
	return dynamic_cast<const hosting::ClapGuest*>(fx::plugin::hostedForTest(storageIn(chain, lane)));
}

/// `blocks` blocks of a 440 Hz sine, `frames` long each, through the chain on a thread of its own (the audio thread's
/// stand-in), appended to `out`. Returns that thread's number, as the probe numbers threads.
uint64_t runOnAudioThread(rack::InnerChain& chain, int blocks, int frames, std::vector<float>& in, std::vector<float>& out, double amplitude = 0.8) {
	uint64_t id = 0;
	std::thread audio([&] {
		id = probe::thisThread();
		for (int b = 0; b < blocks; ++b) {
			std::vector<float> l(static_cast<size_t>(frames));
			for (int i = 0; i < frames; ++i) {
				const double t = static_cast<double>(b * frames + i) / kRate;
				l[static_cast<size_t>(i)] = static_cast<float>(amplitude * std::sin(2.0 * std::numbers::pi * 440.0 * t));
			}
			in.insert(in.end(), l.begin(), l.end());
			std::vector<float> r = l;
			chain.process(l.data(), r.data(), frames);
			out.insert(out.end(), l.begin(), l.end());
		}
	});
	audio.join();
	return id;
}

} // namespace

TEST_CASE("a rack with the probe after a sine outputs half the sine") {
	setGuestPath(kProbePath);
	const uint64_t mainThread = probe::thisThread();
	std::vector<float> in;
	std::vector<float> out;
	uint64_t audioThread = 0;
	constexpr int kBlocks = 4;
	constexpr int kFrames = 512;
	{
		rack::InnerChain chain { rack::kRackAxes };
		chain.prepare(kRate, 4096);
		chain.adopt(kPluginCatalogue);
		const size_t lane = seatPlugin(chain);
		REQUIRE(fx::plugin::statusForTest(storageIn(chain, lane)).active);

		audioThread = runOnAudioThread(chain, kBlocks, kFrames, in, out);
		REQUIRE(in.size() == static_cast<size_t>(kBlocks * kFrames));
		REQUIRE(out.size() == in.size());

		// THE VALUES: every sample is the probe's declared default gain times the input.
		const float gain = static_cast<float>(probe::kGainDefault);
		size_t wrong = 0;
		for (size_t i = 0; i < in.size(); ++i) {
			if (std::fabs(out[i] - gain * in[i]) > 1e-6f) {
				++wrong;
			}
		}
		CHECK(wrong == 0);
		// NON-VACUOUS: the sine is loud enough that dry and half differ at the crest.
		CHECK(std::fabs(in[30]) > 0.5f);
		CHECK(std::fabs(out[30] - in[30]) > 0.2f);

		// THE PROBE'S OWN COUNTS: one process call per tick-window piece, none longer than the window, none refused.
		const hosting::ClapGuest* guest = guestIn(chain, lane);
		REQUIRE(guest != nullptr);
		const probe::Report rep = reportOf(guest->raw());
		const uint32_t pieces = static_cast<uint32_t>(kBlocks * kFrames / device::kTickWindow);
		CHECK(rep.process == pieces);
		CHECK(rep.processRefused == 0);
		REQUIRE(rep.logged == pieces);
		for (uint32_t i = 0; i < rep.logged; ++i) {
			CHECK(rep.frames[i] == static_cast<uint32_t>(device::kTickWindow));
		}

		// THE THREADS: activated on this (the main) thread, processed only on the audio thread.
		REQUIRE(audioThread != mainThread);
		CHECK(rep.activate == 1);
		CHECK(rep.activateThread == mainThread);
		for (uint32_t i = 0; i < rep.logged; ++i) {
			CHECK(rep.processThread[i] == audioThread);
		}
	}
}

TEST_CASE("a missing plugin file leaves the device passing audio through dry, and says why") {
	setGuestPath("/nonexistent/feathers-no-such-plugin.clap");
	rack::InnerChain chain { rack::kRackAxes };
	chain.prepare(kRate, 4096);
	chain.adopt(kPluginCatalogue);
	const size_t lane = seatPlugin(chain);

	const fx::plugin::Status status = fx::plugin::statusForTest(storageIn(chain, lane));
	CHECK(!status.active);
	CHECK(!status.error.empty());
	CHECK(fx::plugin::hostedForTest(storageIn(chain, lane)) == nullptr);

	std::vector<float> in;
	std::vector<float> out;
	runOnAudioThread(chain, 2, 128, in, out);
	REQUIRE(out.size() == in.size());
	size_t changed = 0;
	for (size_t i = 0; i < in.size(); ++i) {
		changed += out[i] != in[i] ? 1 : 0;
	}
	// DRY IS THE SAME BITS, not "close": nothing touched the signal.
	CHECK(changed == 0);
}

TEST_CASE("an unset path variable is the same: dry, with a reason") {
#if defined(_WIN32)
	_putenv_s(fx::plugin::kPathVariable, "");
#else
	unsetenv(fx::plugin::kPathVariable);
#endif
	rack::InnerChain chain { rack::kRackAxes };
	chain.prepare(kRate, 4096);
	chain.adopt(kPluginCatalogue);
	const size_t lane = seatPlugin(chain);
	const fx::plugin::Status status = fx::plugin::statusForTest(storageIn(chain, lane));
	CHECK(!status.active);
	CHECK(!status.error.empty());
	std::vector<float> in;
	std::vector<float> out;
	runOnAudioThread(chain, 1, 128, in, out);
	CHECK(out == in);
}

//================================================================================================//
// THE DEVICE'S BODY — which plugin, from where, and what it saved                                 //
//================================================================================================//

namespace {

std::vector<uint8_t> saveChain(const rack::InnerChain& chain) {
	std::vector<uint8_t> body;
	const device::ByteSink sink { &body, [](void* ctx, const uint8_t* d, size_t n) {
		                             auto* out = static_cast<std::vector<uint8_t>*>(ctx);
		                             out->insert(out->end(), d, d + n);
	                             } };
	REQUIRE(chain.saveState(sink));
	return body;
}

void unsetGuestPath() {
#if defined(_WIN32)
	_putenv_s(fx::plugin::kPathVariable, "");
#else
	unsetenv(fx::plugin::kPathVariable);
#endif
}

/// THE FIRST DEVICE OF A CHAIN, by position.
size_t firstLane(const rack::InnerChain& chain) {
	REQUIRE(chain.engine().chainLength(0) == 1);
	return chain.engine().deviceAtPosition(0);
}

const clap_plugin* rawIn(rack::InnerChain& chain, size_t lane) {
	const hosting::ClapGuest* g = guestIn(chain, lane);
	REQUIRE(g != nullptr);
	return g->raw();
}

void setProbeCounter(const clap_plugin* plugin, uint32_t value) {
	const auto* ext = static_cast<const probe::Extension*>(plugin->get_extension(plugin, probe::kExtensionId));
	REQUIRE(ext != nullptr);
	ext->setCounter(plugin, value);
}


} // namespace

TEST_CASE("the probe's state survives save/load into a fresh rack") {
	constexpr uint32_t kCounter = 4242;
	const uint64_t mainThread = probe::thisThread();
	std::vector<uint8_t> body;
	{
		setGuestPath(kProbePath);
		rack::InnerChain chain { rack::kRackAxes };
		chain.prepare(kRate, 4096);
		chain.adopt(kPluginCatalogue);
		const size_t lane = seatPlugin(chain);
		setProbeCounter(rawIn(chain, lane), kCounter);
		body = saveChain(chain);
		// THE SAVE ASKED THE PLUGIN, on the main thread (never the audio thread).
		const probe::Report rep = reportOf(rawIn(chain, lane));
		CHECK(rep.stateSaves == 1);
		CHECK(rep.stateSaveThread == mainThread);
	}
	REQUIRE(!body.empty());

	// A FRESH RACK: the plugin comes from the file the environment names, its state from the body.
	setGuestPath(kProbePath);
	rack::InnerChain fresh { rack::kRackAxes };
	fresh.prepare(kRate, 4096);
	fresh.adopt(kPluginCatalogue);
	REQUIRE(fresh.loadState(body.data(), body.size()));
	const size_t lane = firstLane(fresh);
	REQUIRE(fx::plugin::statusForTest(storageIn(fresh, lane)).active);
	const probe::Report rep = reportOf(rawIn(fresh, lane));
	// THE COUNTER, BY VALUE, and one load of it on the main thread.
	CHECK(rep.counter == kCounter);
	CHECK(rep.stateLoads == 1);
	CHECK(rep.stateLoadThread == mainThread);
	// AND IT IS THE PLUGIN, RUNNING: half the sine.
	std::vector<float> in;
	std::vector<float> out;
	runOnAudioThread(fresh, 1, 128, in, out);
	REQUIRE(out.size() == in.size());
	CHECK(out[30] == doctest::Approx(static_cast<float>(probe::kGainDefault) * in[30]).epsilon(1e-6));

	// NON-VACUOUS: a rack that was never loaded has the probe's own fresh counter, not this one.
	setGuestPath(kProbePath);
	rack::InnerChain blank { rack::kRackAxes };
	blank.prepare(kRate, 4096);
	blank.adopt(kPluginCatalogue);
	const size_t blankLane = seatPlugin(blank);
	CHECK(reportOf(rawIn(blank, blankLane)).counter != kCounter);
}


// A PLUGIN WHOSE STATE SAVE FAILS (the probe's `feathers_probe_state_save_fails`): one made this session has no stored body, so it is written as its identity without state and reloads as the same plugin at its defaults; one loaded from
// a body has a stored copy, which the save carries byte for byte, never an identity-only body written over it.
namespace {

struct SaveFails {
	hosting::Module module;
	void (*fails)(uint32_t) = nullptr;
	SaveFails() {
		std::string error;
		REQUIRE_MESSAGE(module.open(kProbePath, error), error);
		fails = reinterpret_cast<void (*)(uint32_t)>(module.symbol("feathers_probe_state_save_fails"));
		REQUIRE(fails != nullptr);
	}
	~SaveFails() { fails(0); }
};

} // namespace

TEST_CASE("a plugin made this session whose state save fails is saved as its identity without state, and reloads as the same plugin at its defaults") {
	constexpr uint32_t kCounter = 4242;
	SaveFails probe;
	setGuestPath(kProbePath);
	std::vector<uint8_t> body;
	{
		rack::InnerChain chain { rack::kRackAxes };
		chain.prepare(kRate, 4096);
		chain.adopt(kPluginCatalogue);
		const size_t lane = seatPlugin(chain);
		setProbeCounter(rawIn(chain, lane), kCounter);
		probe.fails(1);
		body = saveChain(chain); // the whole save works: the plugin's body is its identity
		// AND THE DEVICE'S OWN SAVER SAYS SO: true, with bytes (a bridge may hold an earlier body for it and mask the difference above).
		std::vector<uint8_t> direct;
		const device::ByteSink into { &direct, [](void* ctx, const uint8_t* d, size_t n) {
			                             auto* out = static_cast<std::vector<uint8_t>*>(ctx);
			                             out->insert(out->end(), d, d + n);
		                             } };
		CHECK(fx::plugin::kDescriptor.bodySaver()(storageIn(chain, lane), into));
		CHECK_FALSE(direct.empty());
		probe.fails(0);
	}
	REQUIRE(!body.empty());
	setGuestPath(kProbePath);
	rack::InnerChain fresh { rack::kRackAxes };
	fresh.prepare(kRate, 4096);
	fresh.adopt(kPluginCatalogue);
	REQUIRE(fresh.loadState(body.data(), body.size()));
	const size_t lane = firstLane(fresh);
	REQUIRE(fx::plugin::statusForTest(storageIn(fresh, lane)).active); // the same plugin, running
	setGuestPath(kProbePath);
	rack::InnerChain blank { rack::kRackAxes };
	blank.prepare(kRate, 4096);
	blank.adopt(kPluginCatalogue);
	const size_t blankLane = seatPlugin(blank);
	const uint32_t defaultCounter = reportOf(rawIn(blank, blankLane)).counter;
	CHECK(defaultCounter != kCounter);
	CHECK(reportOf(rawIn(fresh, lane)).counter == defaultCounter); // at its defaults: the state it could not save is not there
}

TEST_CASE("a plugin loaded from a body whose state save fails is saved from its stored body, byte for byte, never an identity-only body written over it") {
	constexpr uint32_t kCounter = 4242;
	SaveFails probe;
	setGuestPath(kProbePath);
	std::vector<uint8_t> good;
	{
		rack::InnerChain chain { rack::kRackAxes };
		chain.prepare(kRate, 4096);
		chain.adopt(kPluginCatalogue);
		const size_t lane = seatPlugin(chain);
		setProbeCounter(rawIn(chain, lane), kCounter);
		good = saveChain(chain);
	}
	setGuestPath(kProbePath);
	rack::InnerChain loaded { rack::kRackAxes };
	loaded.prepare(kRate, 4096);
	loaded.adopt(kPluginCatalogue);
	REQUIRE(loaded.loadState(good.data(), good.size()));
	probe.fails(1);
	const std::vector<uint8_t> again = saveChain(loaded);
	// THE DEVICE'S OWN SAVER REFUSES (false): the stored copy, not an identity-only body, is what the host writes.
	std::vector<uint8_t> direct;
	const device::ByteSink into { &direct, [](void* ctx, const uint8_t* d, size_t n) {
		                             auto* out = static_cast<std::vector<uint8_t>*>(ctx);
		                             out->insert(out->end(), d, d + n);
	                             } };
	CHECK_FALSE(fx::plugin::kDescriptor.bodySaver()(storageIn(loaded, firstLane(loaded)), into));
	probe.fails(0);
	CHECK(again == good); // the stored body, as it came
	// AND IT STILL HOLDS THE STATE: reloaded, the counter is the one that was saved.
	setGuestPath(kProbePath);
	rack::InnerChain fresh { rack::kRackAxes };
	fresh.prepare(kRate, 4096);
	fresh.adopt(kPluginCatalogue);
	REQUIRE(fresh.loadState(again.data(), again.size()));
	CHECK(reportOf(rawIn(fresh, firstLane(fresh))).counter == kCounter);
}

namespace {

/// A DEVICE INSTANCE ON ITS OWN, driven through the descriptor's own tables and nothing else: the storage the engine would hold, its body
/// loaded and saved through `BodyOps`, its blocks run through `AudioOps`. A plugin the body names can then be gone without any
/// rack keeping a library mapped under its name.
class DeviceBox {
public:
	DeviceBox() {
		const device::AudioOps& ops = fx::plugin::kAudioOps;
		storage_ = ::operator new(ops.stateBytes, std::align_val_t(ops.stateAlign));
		ops.construct(storage_);
		ops.prepare(storage_, kRate, 4096);
	}
	~DeviceBox() {
		fx::plugin::kAudioOps.destruct(storage_);
		::operator delete(storage_, std::align_val_t(fx::plugin::kAudioOps.stateAlign));
	}
	DeviceBox(const DeviceBox&) = delete;
	DeviceBox& operator=(const DeviceBox&) = delete;

	[[nodiscard]] bool load(const std::vector<uint8_t>& body) { return fx::plugin::kBodyOps.loadState(storage_, body.data(), body.size()); }
	[[nodiscard]] std::vector<uint8_t> save() const {
		std::vector<uint8_t> out;
		const device::ByteSink sink { &out, [](void* ctx, const uint8_t* d, size_t n) {
			                             auto* v = static_cast<std::vector<uint8_t>*>(ctx);
			                             v->insert(v->end(), d, d + n);
		                             } };
		REQUIRE(fx::plugin::kBodyOps.saveState(storage_, sink));
		return out;
	}
	void process(float* l, float* r, int frames) { fx::plugin::kAudioOps.processStereo(storage_, l, r, frames); }
	[[nodiscard]] fx::plugin::Status status() const { return fx::plugin::statusForTest(storage_); }
	[[nodiscard]] void* storage() { return storage_; }
	/// OPEN THE PLUGIN AGAIN, now that the host's services are in place (a plugin made before them was lent roads that had nowhere to go).
	void setServices(const device::LeafServices& s) { services_ = s; }
	void reopen() {
		fx::plugin::kAudioOps.destruct(storage_);
		fx::plugin::kAudioOps.construct(storage_);
		fx::plugin::kAudioOps.setHost(storage_, services_);
		fx::plugin::kAudioOps.prepare(storage_, kRate, 4096);
	}
	device::LeafServices services_ {};
	[[nodiscard]] const clap_plugin* raw() const {
		const auto* g = dynamic_cast<const hosting::ClapGuest*>(fx::plugin::hostedForTest(storage_));
		return g != nullptr ? g->raw() : nullptr;
	}

private:
	void* storage_ = nullptr;
};

} // namespace

TEST_CASE("a missing plugin's body re-saves byte-identical and the device passes dry") {
	constexpr uint32_t kCounter = 777;
	unsetGuestPath();
	// A GENUINE BLOB: what the probe itself saves with its counter at 777, in a body that names a file that is not there.
	std::vector<uint8_t> blob;
	{
		std::string error;
		std::unique_ptr<hosting::ClapGuest> guest = hosting::ClapGuest::open(kProbePath, {}, {}, error);
		REQUIRE_MESSAGE(guest != nullptr, error);
		setProbeCounter(guest->raw(), kCounter);
		REQUIRE(guest->saveState(blob));
	}
	REQUIRE(!blob.empty());
	fx::plugin::Body named;
	named.format = fx::plugin::kFormatClap;
	named.id = probe::kPluginId;
	named.path = "/nonexistent/feathers-gone-plugin.clap";
	named.blob = blob;
	std::vector<uint8_t> body;
	REQUIRE(fx::plugin::encodeBody(named, &body));

	DeviceBox device;
	REQUIRE(device.load(body));
	const fx::plugin::Status status = device.status();
	CHECK(!status.active);
	CHECK(status.missing);
	CHECK(status.error.find(probe::kPluginId) != std::string_view::npos);
	CHECK(device.raw() == nullptr);

	// DRY: the same bits through the device's own block call.
	std::array<float, 128> l {};
	for (size_t i = 0; i < l.size(); ++i) {
		l[i] = 0.01f * static_cast<float>(i) - 0.5f;
	}
	std::array<float, 128> r = l;
	const auto inL = l;
	device.process(l.data(), r.data(), static_cast<int>(l.size()));
	CHECK(l == inL);
	CHECK(r == inL);

	// AND THE SAVE IS THE BODY IT WAS GIVEN, BYTE FOR BYTE — the blob with it.
	CHECK(device.save() == body);

	// NON-VACUOUS: the same body with the environment naming the plugin's file loads it, restores the counter, and now halves the signal.
	// (the body's path is never opened: the environment names the file)
	setGuestPath(kProbePath);
	std::vector<uint8_t> present;
	REQUIRE(fx::plugin::encodeBody(named, &present));
	DeviceBox back;
	REQUIRE(back.load(present));
	REQUIRE(back.status().active);
	CHECK(!back.status().missing);
	CHECK(reportOf(back.raw()).counter == kCounter);
	std::array<float, 128> l2 = inL;
	std::array<float, 128> r2 = inL;
	back.process(l2.data(), r2.data(), static_cast<int>(l2.size()));
	CHECK(l2[100] == doctest::Approx(static_cast<float>(probe::kGainDefault) * inL[100]).epsilon(1e-6));
	// AND A BODY IT CANNOT READ WHOLE IS REFUSED, the device left as it was.
	DeviceBox refuses;
	CHECK_FALSE(refuses.load(std::vector<uint8_t>(present.begin(), present.begin() + 5)));
	CHECK_FALSE(refuses.status().missing);
}

/// WHETHER THIS PROCESS HAS A FILE MAPPED, by its path (Linux: /proc/self/maps; elsewhere the question is not asked).
bool mapped(const std::string& path) {
#if defined(__linux__)
	std::ifstream maps("/proc/self/maps");
	std::string line;
	while (std::getline(maps, line)) {
		if (line.find(path) != std::string::npos) {
			return true;
		}
	}
#else
	(void)path;
#endif
	return false;
}

TEST_CASE("a patch's path is never opened: the plugin comes only from the file the environment names") {
	// A REAL, LOADABLE PROBE at the path the body names. Were that path ever opened, this process would map it (and the probe
	// would run its entry), so "never mapped" is the probe's zero calls, read from the process and not from our own code.
	const std::string bait = (std::filesystem::temp_directory_path() / "feathers_patch_named_probe.clap").string();
	std::filesystem::copy_file(kProbePath, bait, std::filesystem::copy_options::overwrite_existing);
	REQUIRE(!mapped(bait));
	fx::plugin::Body named;
	named.format = fx::plugin::kFormatClap;
	named.id = probe::kPluginId;
	named.path = bait;
	named.blob = { 'F', 'P', 'R', 'B', 9, 0, 0, 0 };
	std::vector<uint8_t> body;
	REQUIRE(fx::plugin::encodeBody(named, &body));

	SUBCASE("the variable is unset") {
		unsetGuestPath();
		DeviceBox device;
		REQUIRE(device.load(body));
		CHECK(!device.status().active);
		CHECK(device.status().missing);
		CHECK(device.status().error.find(probe::kPluginId) != std::string_view::npos);
		CHECK(device.status().error.find(bait) != std::string_view::npos); // saved from, said for diagnosis
		CHECK(device.raw() == nullptr);
		CHECK(!mapped(bait));
		CHECK(device.save() == body);
	}
	SUBCASE("the variable names a real plugin file that lacks the id") {
		// A LOADABLE plugin whose factory offers another id; the probe that DOES have the body's id sits at the body's path.
		setGuestPath(FEATHERS_CLAP_OTHER_PATH);
		DeviceBox device;
		REQUIRE(device.load(body));
		CHECK(!device.status().active);
		CHECK(device.status().missing);
		CHECK(device.status().error.find(probe::kPluginId) != std::string_view::npos);
		CHECK(device.status().error.find(FEATHERS_CLAP_OTHER_PATH) != std::string::npos); // where it looked
		CHECK(device.raw() == nullptr);
		CHECK(!mapped(bait));
		CHECK(device.save() == body);
	}
	std::error_code ec;
	std::filesystem::remove(bait, ec);
}


//================================================================================================//
// THE BANK — bases to the plugin, the plugin's own moves back, touch-to-assign                    //
//================================================================================================//

namespace {

constexpr size_t kBound = fx::plugin::kBoundControl;
constexpr size_t kBank0 = fx::plugin::kFirstBank;
constexpr size_t kEnableControl = fx::plugin::kEnableControl;

/// THE GAIN PARAMETER'S BINDING as the probe declares it.
fx::plugin::Binding gainBinding() {
	fx::plugin::Binding b;
	b.id = probe::kGainParamId;
	b.name = "Gain";
	b.min = probe::kGainMin;
	b.max = probe::kGainMax;
	return b;
}

DeviceInstanceId idIn(rack::InnerChain& chain, size_t lane) { return chain.engine().slotAtLane(lane).id; }

/// ONE BLOCK THROUGH THE CHAIN (its drain first: bases and the record meet the audio there).
void runBlock(rack::InnerChain& chain, int frames = 64) {
	std::vector<float> in;
	std::vector<float> out;
	runOnAudioThread(chain, 1, frames, in, out);
}

void service(rack::InnerChain& chain, size_t lane) { fx::plugin::kAudioOps.service(storageIn(chain, lane)); }

void emitValue(const clap_plugin* plugin, clap_id id, double value) {
	const auto* ext = static_cast<const probe::Extension*>(plugin->get_extension(plugin, probe::kExtensionId));
	REQUIRE(ext != nullptr);
	ext->emitValue(plugin, id, value);
}

void emitGesture(const clap_plugin* plugin, clap_id id, bool begin) {
	const auto* ext = static_cast<const probe::Extension*>(plugin->get_extension(plugin, probe::kExtensionId));
	REQUIRE(ext != nullptr);
	ext->emitGesture(plugin, id, begin);
}

/// THE PLUGIN'S WINDOW'S WHOLE GESTURE (begin, the state's value, end), sent by the flush it asks for.
void touchFromWindow(const clap_plugin* plugin, clap_id id) {
	const auto* ext = static_cast<const probe::Extension*>(plugin->get_extension(plugin, probe::kExtensionId));
	REQUIRE(ext != nullptr);
	ext->touchFromGui(plugin, id);
}

} // namespace

TEST_CASE("a base on a bound control reaches the probe as the parameter's own value at time 0") {
	setGuestPath(kProbePath);
	fx::plugin::Body named;
	named.format = fx::plugin::kFormatClap;
	named.id = probe::kPluginId;
	named.path = kProbePath;
	named.bindings = { gainBinding() };
	std::vector<uint8_t> body;
	REQUIRE(fx::plugin::encodeBody(named, &body));

	DeviceBox device;
	REQUIRE(device.load(body));
	REQUIRE(device.status().active);
	CHECK(device.status().boundCount == 1);
	const auto runWith = [&](float base) {
		std::array<float, fx::plugin::kBankSize + 1> row {};
		row[kBound] = 1.0f;
		row[kBank0] = base;
		fx::plugin::kAudioOps.setBase(device.storage(), row.data(), row.size());
		std::array<float, 64> l {};
		l.fill(1.0f);
		std::array<float, 64> r = l;
		device.process(l.data(), r.data(), 64);
		return l[10];
	};
	// BASE 0.25 OF A 0..2 PARAMETER IS 0.5, in the plugin's units, handed at time 0 of the block.
	const float first = runWith(0.25f);
	probe::Report rep = reportOf(device.raw());
	REQUIRE(rep.valueEvents == 1);
	CHECK(rep.events[0].type == CLAP_EVENT_PARAM_VALUE);
	CHECK(rep.events[0].paramId == probe::kGainParamId);
	CHECK(rep.events[0].time == 0);
	CHECK(rep.events[0].value == doctest::Approx(0.25 * (probe::kGainMax - probe::kGainMin) + probe::kGainMin));
	CHECK(first == doctest::Approx(0.5f));
	// AND THE SAME BASE AGAIN IS NOT SENT AGAIN; A NEW ONE IS (0.75 of 0..2 is 1.5, which the plugin then applies).
	(void)runWith(0.25f);
	CHECK(reportOf(device.raw()).valueEvents == 1);
	const float second = runWith(0.75f);
	rep = reportOf(device.raw());
	REQUIRE(rep.valueEvents == 2);
	CHECK(rep.events[1].value == doctest::Approx(1.5));
	CHECK(second == doctest::Approx(1.5f));
}

TEST_CASE("a parameter move by the plugin itself becomes our base, and is not echoed back") {
	setGuestPath(kProbePath);
	rack::InnerChain chain { rack::kRackAxes };
	chain.prepare(kRate, 4096);
	chain.adopt(kPluginCatalogue);
	const size_t lane = seatPlugin(chain);
	const DeviceInstanceId id = idIn(chain, lane);
	const clap_plugin* plugin = rawIn(chain, lane);
	rack::RackBridge* bridge = chain.bridge();

	// THE GAIN TAKES CONTROL 0: the plugin holds 0.5 of 0..2, so the control takes 0.25 and nothing is sent.
	REQUIRE(fx::plugin::acquireControl(storageIn(chain, lane), probe::kGainParamId) == 0);
	emitGesture(plugin, probe::kGainParamId, true);
	runBlock(chain);
	// ASKING FOR A VISIT: the audio thread's touch asked the host for a beat.
	CHECK(bridge->takeLeafRequests().callback);
	service(chain, lane);
	bridge->drain();
	fx::plugin::Binding bound;
	REQUIRE(fx::plugin::bindingOf(storageIn(chain, lane), 0, &bound));
	CHECK(bound.id == probe::kGainParamId);
	CHECK_FALSE(bound.resting);
	// THE OTHER PARAMETER IS GIVEN THE NEXT CONTROL, resting.
	CHECK(bridge->fieldAt(id, kBound) == 2.0f);
	fx::plugin::Binding other;
	REQUIRE(fx::plugin::bindingOf(storageIn(chain, lane), 1, &other));
	CHECK(other.id == probe::kModeParamId);
	CHECK(other.resting);
	CHECK(bridge->fieldAt(id, kBank0) == doctest::Approx(0.25f));
	runBlock(chain);

	// THE PLUGIN'S OWN GUI MOVES THE GAIN TO 1.5: our control follows, to 0.75 of its range.
	emitValue(plugin, probe::kGainParamId, 1.5);
	runBlock(chain);
	service(chain, lane);
	bridge->drain();
	CHECK(bridge->fieldAt(id, kBank0) == doctest::Approx(0.75f));
	runBlock(chain);
	runBlock(chain);

	// NOTHING WAS SENT BACK: the probe was handed no parameter value at all, and still holds the 1.5 it moved to.
	probe::Report rep = reportOf(plugin);
	CHECK(rep.valueEvents == 0);
	CHECK(rep.gain == 1.5);

	// NON-VACUOUS: a hand's edit of the control IS sent (0.5 of 0..2 is 1.0).
	bridge->setField(id, kBank0, 0.5f);
	runBlock(chain);
	rep = reportOf(plugin);
	REQUIRE(rep.valueEvents == 1);
	CHECK(rep.events[0].paramId == probe::kGainParamId);
	CHECK(rep.events[0].value == doctest::Approx(1.0));
}


// A MEASUREMENT, NOT A CHECK: run with FEATHERS_BENCH set. One hosted plugin of some 240 listed parameters: the time of a 512-frame block (eight pieces) with
// its bank controls idle and with each routed from a source that moves every piece, the time of one message-thread beat, and the bytes of its saved body.
TEST_CASE("bench: a hosted plugin's block and beat with bank controls idle and routed") {
	if (std::getenv("FEATHERS_BENCH") == nullptr) {
		return;
	}
	hosting::Module module;
	std::string error;
	REQUIRE_MESSAGE(module.open(kProbePath, error), error);
	const auto say = reinterpret_cast<void (*)(uint32_t)>(module.symbol("feathers_probe_extra_params"));
	REQUIRE(say != nullptr);
	say(298);
	struct Run {
		size_t taken;
		bool routed;
	};
	for (const Run run : { Run { 0, false }, Run { 16, false }, Run { 16, true }, Run { 240, false }, Run { 240, true } }) {
		if (run.taken > fx::plugin::kBankSize) {
			continue;
		}
		setGuestPath(kProbePath);
		rack::InnerChain chain { rack::kRackAxes };
		chain.prepare(kRate, 4096);
		chain.adopt(kPluginCatalogue);
		const size_t lane = seatPlugin(chain);
		const DeviceInstanceId id = idIn(chain, lane);
		const DeviceInstanceId ramp = chain.bridge()->addDevice(kRampDesc.traits.tag);
		REQUIRE(ramp != kNoInstance);
		chain.bridge()->drain();
		void* storage = storageIn(chain, lane);
		service(chain, lane);
		size_t taken = 0;
		size_t routed = 0;
		for (uint32_t i = 0; taken < run.taken && i < 298; ++i) {
			if (i % 10 == 3 || i % 10 == 5) {
				continue;
			}
			const int k = fx::plugin::acquireControl(storage, probe::kExtraParamId + i);
			REQUIRE(k >= 0);
			++taken;
			if (run.routed) {
				const backplane::Destination dst = backplane::Destination::control(id, fx::plugin::kFirstBank + static_cast<size_t>(k));
				chain.bridge()->setRouteAmount(backplane::Source::output(ramp, 0), dst, 0.3f);
				routed += chain.bridge()->routeAmount(backplane::Source::output(ramp, 0), dst) != 0.0f ? 1u : 0u;
			}
		}
		for (int i = 0; i < 20; ++i) {
			service(chain, lane);
			chain.bridge()->drain();
			runBlock(chain, 512);
		}
		std::vector<float> in;
		std::vector<float> out;
		double block = 1e18;
		for (int round = 0; round < 7; ++round) {
			const auto from = std::chrono::steady_clock::now();
			runOnAudioThread(chain, 600, 512, in, out);
			block = std::min(block, std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - from).count() / 600.0);
		}
		// THE SPLIT, from this thread: the engine's pieces alone, and the publish of the editor's mirror alone.
		double engineOnly = 1e18;
		double publishOnly = 1e18;
		std::vector<float> a(64, 0.1f);
		std::vector<float> c(64, 0.1f);
		for (int round = 0; round < 7; ++round) {
			auto from = std::chrono::steady_clock::now();
			for (int i = 0; i < 4800; ++i) {
				chain.engine().processStereo(a.data(), c.data(), 64, backplane::unknownBlock());
			}
			engineOnly = std::min(engineOnly, std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - from).count() / 600.0);
			from = std::chrono::steady_clock::now();
			for (int i = 0; i < 600; ++i) {
				chain.bridge()->publish(chain.engine());
			}
			publishOnly = std::min(publishOnly, std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - from).count() / 600.0);
		}
		MESSAGE("  of which, taken " << taken << " routed " << routed << ": eight engine pieces " << engineOnly << " ns, publish " << publishOnly << " ns");
		double beat = 1e18;
		for (int round = 0; round < 7; ++round) {
			const auto from = std::chrono::steady_clock::now();
			for (int i = 0; i < 50; ++i) {
				service(chain, lane);
			}
			beat = std::min(beat, std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - from).count() / 50.0);
		}
		std::vector<uint8_t> body;
		const device::ByteSink sink { &body, [](void* to, const uint8_t* data, size_t n) { static_cast<std::vector<uint8_t>*>(to)->assign(data, data + n); } };
		(void)fx::plugin::kBodyOps.saveState(storage, sink);
		MESSAGE("bank " << fx::plugin::kBankSize << " taken " << taken << " routed " << routed << ": block " << block << " ns, beat " << beat << " ns, body " << body.size() << " bytes");
	}
	say(0);
}
TEST_CASE("every parameter is given a control as the plugin arrives and the control rests until it is asked for and one parameter never takes two") {
	setGuestPath(kProbePath);
	rack::InnerChain chain { rack::kRackAxes };
	chain.prepare(kRate, 4096);
	chain.adopt(kPluginCatalogue);
	const size_t lane = seatPlugin(chain);
	const DeviceInstanceId id = idIn(chain, lane);
	const clap_plugin* plugin = rawIn(chain, lane);
	void* storage = storageIn(chain, lane);
	const auto beat = [&] {
		runBlock(chain);
		service(chain, lane);
		chain.bridge()->drain();
	};
	// A TOUCH IN THE PLUGIN IS THE LAST TOUCHED, and takes nothing.
	CHECK(fx::plugin::faceInfo(storage).lastTouched == -1);
	emitGesture(plugin, probe::kModeParamId, true);
	emitGesture(plugin, probe::kModeParamId, false);
	beat();
	CHECK(fx::plugin::faceInfo(storage).lastTouched == probe::kModeParamId);
	CHECK(fx::plugin::faceInfo(storage).touches == 1u);
	// BOTH HAVE A CONTROL, in the plugin's order, as it declares them; both rest, and a resting control is answered as none.
	CHECK(fx::plugin::statusForTest(storage).boundCount == 2);
	CHECK(chain.bridge()->fieldAt(id, kBound) == 2.0f);
	fx::plugin::Binding got;
	REQUIRE(fx::plugin::bindingOf(storage, 0, &got));
	CHECK(got.id == probe::kGainParamId);
	CHECK(got.resting);
	REQUIRE(fx::plugin::bindingOf(storage, 1, &got));
	CHECK(got.id == probe::kModeParamId);
	CHECK(got.resting);
	CHECK(got.name == "Mode");
	CHECK(got.stepped);
	CHECK(got.min == probe::kModeMin);
	CHECK(got.max == probe::kModeMax);
	// THIS PLUGIN BEGINS GESTURES: a value it moves by itself afterwards is not a hand.
	emitValue(plugin, probe::kGainParamId, 1.5);
	beat();
	CHECK(fx::plugin::faceInfo(storage).lastTouched == probe::kModeParamId);
	// ASKED FOR: the stepped Mode's own control is taken.
	CHECK(fx::plugin::controlOf(storage, probe::kModeParamId) == -1);
	REQUIRE(fx::plugin::acquireControl(storage, probe::kModeParamId) == 1);
	chain.bridge()->drain();
	CHECK(fx::plugin::controlOf(storage, probe::kModeParamId) == 1);
	REQUIRE(fx::plugin::bindingOf(storage, 1, &got));
	CHECK_FALSE(got.resting);
	REQUIRE(fx::plugin::bindingOf(storage, 0, &got));
	CHECK(got.resting);
	// ONE PARAMETER, ONE CONTROL.
	CHECK(fx::plugin::acquireControl(storage, probe::kModeParamId) == 1);
	CHECK(fx::plugin::acquireControl(storage, probe::kGainParamId) == 0);
	CHECK(fx::plugin::statusForTest(storage).boundCount == 2);
	// A PARAMETER THE PLUGIN DOES NOT HAVE takes none, and is not called a full bank.
	CHECK(fx::plugin::acquireControl(storage, 999u) == -1);
	CHECK(fx::plugin::faceInfo(storage).refusals == 0u);
	// A HAND IN THE LIST is a touch too.
	fx::plugin::noteTouched(storage, probe::kGainParamId);
	CHECK(fx::plugin::faceInfo(storage).lastTouched == probe::kGainParamId);
}

TEST_CASE("a resting control shows the value just written to its parameter before the plugin has applied it, and the plugin's own once it has") {
	setGuestPath(kProbePath);
	rack::InnerChain chain { rack::kRackAxes };
	chain.prepare(kRate, 4096);
	chain.adopt(kPluginCatalogue);
	const size_t lane = seatPlugin(chain);
	const DeviceInstanceId id = idIn(chain, lane);
	void* storage = storageIn(chain, lane);
	service(chain, lane);
	chain.bridge()->drain();
	fx::plugin::Binding gain;
	REQUIRE(fx::plugin::bindingOf(storage, 0, &gain));
	REQUIRE(gain.id == probe::kGainParamId);
	REQUIRE(gain.resting);
	const double written = gain.min + 0.75 * (gain.max - gain.min);
	const float resting = chain.bridge()->fieldAt(id, fx::plugin::kFirstBank + 0);
	REQUIRE(resting != static_cast<float>(0.75)); // the plugin's own value is somewhere else, so the write can be told from it
	// WRITTEN, NOT YET APPLIED (no block has run): the row shows what was written, restated here from the range.
	fx::plugin::setParamValue(storage, probe::kGainParamId, written);
	service(chain, lane);
	chain.bridge()->drain();
	CHECK(chain.bridge()->fieldAt(id, fx::plugin::kFirstBank + 0) == doctest::Approx(0.75).epsilon(1e-6));
	// APPLIED: the plugin holds it, and the row still does.
	runBlock(chain);
	service(chain, lane);
	chain.bridge()->drain();
	CHECK(chain.bridge()->fieldAt(id, fx::plugin::kFirstBank + 0) == doctest::Approx(0.75).epsilon(1e-6));
}

TEST_CASE("the list is the plugin's automatable parameters it does not hide in its own order and a parameter nothing stands on is set directly") {
	setGuestPath(kProbePath);
	rack::InnerChain chain { rack::kRackAxes };
	chain.prepare(kRate, 4096);
	chain.adopt(kPluginCatalogue);
	const size_t lane = seatPlugin(chain);
	void* storage = storageIn(chain, lane);
	const clap_plugin* plugin = rawIn(chain, lane);
	REQUIRE(fx::plugin::paramCount(storage) == 2);
	CHECK(fx::plugin::paramRow(storage, 0)->id == probe::kGainParamId);
	CHECK(fx::plugin::paramRow(storage, 0)->name == "Gain");
	CHECK(fx::plugin::paramRow(storage, 0)->modulatable);
	CHECK(fx::plugin::paramRow(storage, 1)->id == probe::kModeParamId);
	CHECK(fx::plugin::paramRow(storage, 1)->modulatable); // not flagged, and automatable: a route reaches it by its value
	CHECK(fx::plugin::paramRow(storage, 2) == nullptr);
	CHECK(fx::plugin::paramValueOf(storage, probe::kGainParamId) == probe::kGainDefault);
	// SET DIRECTLY: read back as written at once, then handed to the plugin by its next block, in its own units, with no control taken.
	fx::plugin::setParamValue(storage, probe::kGainParamId, 1.25);
	CHECK(fx::plugin::paramValueOf(storage, probe::kGainParamId) == 1.25);
	CHECK(reportOf(plugin).gain == probe::kGainDefault);
	runBlock(chain);
	CHECK(reportOf(plugin).gain == 1.25);
	CHECK(fx::plugin::paramValueOf(storage, probe::kGainParamId) == 1.25);
	CHECK(fx::plugin::statusForTest(storage).boundCount == 0);
	// THE PLUGIN'S OWN WORDS for a value (the probe prints three decimals).
	CHECK(fx::plugin::paramTextOf(storage, probe::kGainParamId, 1.25) == "1.250");
	// A RENAME IS A NEW LIST.
	const uint32_t generation = fx::plugin::listGeneration(storage);
	static_cast<const probe::Extension*>(plugin->get_extension(plugin, probe::kExtensionId))->renameGain(plugin, "Level");
	service(chain, lane);
	CHECK(fx::plugin::listGeneration(storage) > generation);
	CHECK(fx::plugin::paramRow(storage, 0)->name == "Level");
}





TEST_CASE("the bindings survive save and load, and the control's base reaches the new instance's plugin") {
	setGuestPath(kProbePath);
	std::vector<uint8_t> body;
	{
		rack::InnerChain chain { rack::kRackAxes };
		chain.prepare(kRate, 4096);
		chain.adopt(kPluginCatalogue);
		const size_t lane = seatPlugin(chain);
		const DeviceInstanceId id = idIn(chain, lane);
		REQUIRE(fx::plugin::acquireControl(storageIn(chain, lane), probe::kModeParamId) == 0);
		chain.bridge()->drain();
		fx::plugin::Binding got;
		REQUIRE(fx::plugin::bindingOf(storageIn(chain, lane), 0, &got));
		// THE CONTROL SET TO 2 OF 0..3.
		chain.bridge()->setField(id, kBank0, 2.0f / 3.0f);
		chain.bridge()->drain();
		body = saveChain(chain);
	}
	rack::InnerChain fresh { rack::kRackAxes };
	fresh.prepare(kRate, 4096);
	fresh.adopt(kPluginCatalogue);
	REQUIRE(fresh.loadState(body.data(), body.size()));
	const size_t lane = firstLane(fresh);
	void* storage = storageIn(fresh, lane);
	fx::plugin::Binding got;
	REQUIRE(fx::plugin::bindingOf(storage, 0, &got));
	CHECK(got.id == probe::kModeParamId);
	CHECK(got.name == "Mode");
	CHECK(got.max == probe::kModeMax);
	CHECK_FALSE(fx::plugin::bindingOf(storage, 1, &got));
	service(fresh, lane);
	CHECK(fresh.bridge()->fieldAt(idIn(fresh, lane), kBound) == 2.0f); // the other parameter is given the next
	// OUR ROW WINS: the first block hands the new plugin the Mode the control says, 2, at time 0.
	runBlock(fresh);
	const probe::Report rep = reportOf(rawIn(fresh, lane));
	REQUIRE(rep.valueEvents >= 1);
	CHECK(rep.events[0].paramId == probe::kModeParamId);
	CHECK(rep.events[0].time == 0);
	CHECK(rep.events[0].value == 2.0);
	CHECK(rep.mode == 2.0);
}

namespace {
/// examples/guest-demo built with the opt-in (and without it), where it was built.
#ifdef FEATHERS_GUEST_DEMO_PATH
constexpr const char* kDemoGuest = FEATHERS_GUEST_DEMO_PATH;
#else
constexpr const char* kDemoGuest = nullptr;
#endif

} // namespace

//================================================================================================//
// MODULATION — param_mod, never the value                                                         //
//================================================================================================//

namespace {

const probe::Extension* probeOf(const clap_plugin* plugin) {
	const auto* ext = static_cast<const probe::Extension*>(plugin->get_extension(plugin, probe::kExtensionId));
	REQUIRE(ext != nullptr);
	return ext;
}

/// A CHAIN WITH THE PLUGIN AND THE RAMP, the plugin's control 0 bound to the gain by touch (the plugin holds 0.5 of 0..2, so the control is 0.25).
struct ModRig {
	rack::InnerChain chain { rack::kRackAxes };
	size_t lane = 0;
	size_t rampLane = 0;
	DeviceInstanceId id = kNoInstance;
	DeviceInstanceId ramp = kNoInstance;
	const clap_plugin* plugin = nullptr;
	void* storage = nullptr;

	ModRig() {
		setGuestPath(kProbePath);
		rampLog().clear();
		chain.prepare(kRate, 4096);
		chain.adopt(kPluginCatalogue);
		lane = seatPlugin(chain);
		id = idIn(chain, lane);
		ramp = chain.bridge()->addDevice(kRampDesc.traits.tag);
		REQUIRE(ramp != kNoInstance);
		chain.bridge()->drain();
		plugin = rawIn(chain, lane);
		storage = storageIn(chain, lane);
	}
	/// PARAMETER `param` TAKES ITS CONTROL (the `control`th free one), as a route dragged onto its row makes it.
	void bind(size_t control, clap_id param) {
		REQUIRE(fx::plugin::acquireControl(storage, param) == static_cast<int>(control));
		runBlock(chain);
		service(chain, lane);
		chain.bridge()->drain();
		runBlock(chain);
	}
	[[nodiscard]] backplane::Source source() const { return backplane::Source::output(ramp, 0); }
	[[nodiscard]] backplane::Destination control(size_t bankControl) const { return backplane::Destination::control(id, kBank0 + bankControl); }
};

} // namespace

TEST_CASE("a route onto a bound control reaches the plugin as param_mod per piece, in its units, and the value stream is unchanged") {
	ModRig rig;
	rig.bind(0, probe::kGainParamId);
	rack::RackBridge* bridge = rig.chain.bridge();
	REQUIRE(bridge->fieldAt(rig.id, kBank0) == doctest::Approx(0.25f));
	const probe::Report before = reportOf(rig.plugin);
	REQUIRE(before.valueEvents == 0);
	REQUIRE(before.modEvents == 0);

	bridge->setRouteAmount(rig.source(), rig.control(0), 0.5f);
	REQUIRE(bridge->routeAmount(rig.source(), rig.control(0)) == 0.5f);
	bridge->drain();
	// THE ENGINE HANDS A DEVICE THE SOURCE'S READING FROM THE TICK BEFORE (as it does every device): the first piece sees what was published before this run.
	REQUIRE(!rampLog().empty());
	const float carried = rampLog().back();
	rampLog().clear();
	runBlock(rig.chain, 512); // eight pieces
	const probe::Report rep = reportOf(rig.plugin);
	REQUIRE(rampLog().size() == 8);

	// PER PIECE: amount 0.5 x the source's reading x the parameter's span (2.0), handed at time 0, as `param_mod` and never as a value.
	REQUIRE(rep.modEvents == 8);
	REQUIRE(rep.eventCount == 8);
	for (size_t i = 0; i < 8; ++i) {
		CAPTURE(i);
		CHECK(rep.events[i].type == CLAP_EVENT_PARAM_MOD);
		CHECK(rep.events[i].paramId == probe::kGainParamId);
		CHECK(rep.events[i].time == 0);
		const double reading = i == 0 ? static_cast<double>(carried) : static_cast<double>(rampLog()[i - 1]);
		CHECK(rep.events[i].value == doctest::Approx(0.5 * reading * (probe::kGainMax - probe::kGainMin)).epsilon(1e-5));
	}
	// THE VALUE STREAM IS UNCHANGED: no `param_value` was handed over, and the plugin's own value is still the 0.5 it held.
	CHECK(rep.valueEvents == 0);
	CHECK(rep.gain == 0.5);
	// AND WHAT THE PLUGIN PLAYS IS ITS VALUE PLUS THE OFFSET: its last offset is the last piece's.
	CHECK(rep.gainMod == doctest::Approx(0.5 * static_cast<double>(rampLog()[6]) * 2.0).epsilon(1e-5));

	// REMOVING THE ROUTE SENDS ONE OFFSET OF 0, and then nothing more.
	bridge->setRouteAmount(rig.source(), rig.control(0), 0.0f);
	bridge->drain();
	runBlock(rig.chain, 512);
	const probe::Report gone = reportOf(rig.plugin);
	REQUIRE(gone.modEvents == 9);
	CHECK(gone.events[8].type == CLAP_EVENT_PARAM_MOD);
	CHECK(gone.events[8].paramId == probe::kGainParamId);
	CHECK(gone.events[8].value == 0.0);
	CHECK(gone.gainMod == 0.0);
	runBlock(rig.chain, 512);
	CHECK(reportOf(rig.plugin).modEvents == 9);
	CHECK(reportOf(rig.plugin).valueEvents == 0);
}

TEST_CASE("a route onto a control bound to a parameter the plugin does not let a host modulate is refused, with a reason, and the plugin sees no param_mod") {
	ModRig rig;
	rig.bind(0, probe::kModeParamId); // not flagged modulatable, and automatable: a route reaches it by its value
	probeOf(rig.plugin)->reuseGain(rig.plugin, probe::kGainParamId, "Gain", 0.0, 2.0, 0.5, CLAP_PARAM_IS_AUTOMATABLE | CLAP_PARAM_IS_HIDDEN);
	service(rig.chain, rig.lane);
	rig.bind(1, probe::kGainParamId);
	rack::RackBridge* bridge = rig.chain.bridge();
	REQUIRE(bridge->fieldAt(rig.id, kBound) == 2.0f);

	// THE MODULATABLE ONE TAKES A ROUTE; THE OTHER REFUSES, and says why.
	CHECK(bridge->mayRoute(rig.source(), rig.control(0)));
	CHECK(bridge->routeRefusalOf(rig.control(0)) == nullptr);
	CHECK_FALSE(bridge->mayRoute(rig.source(), rig.control(1)));
	const char* why = bridge->routeRefusalOf(rig.control(1));
	REQUIRE(why != nullptr);
	CHECK(std::string(why).find("does not allow") != std::string::npos);
	bridge->setRouteAmount(rig.source(), rig.control(1), 0.5f);
	CHECK(bridge->routeAmount(rig.source(), rig.control(1)) == 0.0f);

	// A CONTROL BOUND TO NOTHING TAKES NO ROUTE EITHER, and the reason says so.
	CHECK_FALSE(bridge->mayRoute(rig.source(), rig.control(2)));
	const char* none = bridge->routeRefusalOf(rig.control(2));
	REQUIRE(none != nullptr);
	CHECK(std::string(none).find("bound to no parameter") != std::string::npos);
	bridge->setRouteAmount(rig.source(), rig.control(2), 0.5f);
	CHECK(bridge->routeAmount(rig.source(), rig.control(2)) == 0.0f);

	runBlock(rig.chain, 512);
	const probe::Report rep = reportOf(rig.plugin);
	CHECK(rep.modEvents == 0);
	CHECK(rep.modeMod == 0.0);
}

//------------------------------------------------------------------------------------------------//
// THE VALUE ROAD: a parameter the plugin lets a host automate and not modulate                    //
//------------------------------------------------------------------------------------------------//

namespace {

constexpr uint32_t kOnlyAutomatable = CLAP_PARAM_IS_AUTOMATABLE;

/// THE GAIN AS A PARAMETER THAT IS NOT FLAGGED MODULATABLE (0..2, held at 0.5, so its control is 0.25), bound on control 0, with a route of `amount` from the ramp.
struct ValueRig : ModRig {
	explicit ValueRig(float amount, double echo = -1.0) {
		probeOf(plugin)->reuseGain(plugin, probe::kGainParamId, "Gain", 0.0, 2.0, 0.5, kOnlyAutomatable);
		beat();
		probeOf(plugin)->echo(plugin, echo);
		bind(0, probe::kGainParamId);
		REQUIRE(chain.bridge()->fieldAt(id, kBank0) == 0.25f);
		REQUIRE(chain.bridge()->mayRoute(source(), control(0)));
		route(amount);
	}
	void route(float amount) {
		chain.bridge()->setRouteAmount(source(), control(0), amount);
		chain.bridge()->drain();
	}
	void beat() {
		service(chain, lane);
		chain.bridge()->drain();
	}
	/// One piece, then the main thread's beat. Returns the reading the piece's route used.
	float piece() {
		const float carried = rampLog().empty() ? 0.0f : rampLog().back();
		runBlock(chain, 64);
		beat();
		return carried;
	}
	[[nodiscard]] float base() { return chain.bridge()->fieldAt(id, kBank0); }
	[[nodiscard]] probe::Report said() { return reportOf(plugin); }
	/// The plain value of a control at `base` with the route's offset over a span.
	[[nodiscard]] static double summed(float base, float amount, float reading, double lo = 0.0, double hi = 2.0) {
		return lo + static_cast<double>(std::clamp(base + amount * reading, 0.0f, 1.0f)) * (hi - lo);
	}
};

} // namespace

TEST_CASE("a route on a parameter the plugin does not flag modulatable reaches it as base plus offset once a piece and gives it exactly the base when it goes") {
	ValueRig rig(0.5f);
	rig.piece();
	for (int i = 0; i < 6; ++i) {
		CAPTURE(i);
		const uint32_t before = rig.said().valueEvents;
		const float reading = rig.piece();
		CHECK(rig.said().valueEvents - before <= 1);
		CHECK(rig.said().gain == doctest::Approx(ValueRig::summed(0.25f, 0.5f, reading)).epsilon(1e-6));
	}
	CHECK(rig.said().modEvents == 0);
	CHECK(rig.base() == 0.25f); // never the modulated value
	// REMOVED: the base itself, once, and nothing after it.
	rig.route(0.0f);
	const uint32_t before = rig.said().valueEvents;
	rig.piece();
	CHECK(rig.said().gain == 0.5);
	CHECK(rig.said().valueEvents == before + 1);
	rig.piece();
	rig.piece();
	CHECK(rig.said().valueEvents == before + 1);
	// A BASE THE HOST MOVES (automation, a pin, our own knob) moves what is sent, with the offset on top.
	rig.route(0.25f);
	rig.chain.bridge()->setField(rig.id, kBank0, 0.5f);
	rig.chain.bridge()->drain();
	rig.piece();
	const float reading = rig.piece();
	CHECK(rig.said().gain == doctest::Approx(ValueRig::summed(0.5f, 0.25f, reading)).epsilon(1e-6));
}

TEST_CASE("a stepped parameter takes the sum at its steps within its range and is sent nothing while the sum stays on one step") {
	ModRig rig;
	rig.bind(0, probe::kModeParamId);
	rack::RackBridge* bridge = rig.chain.bridge();
	bridge->setField(rig.id, kBank0, 1.0f / 3.0f); // the step 1 of 0..3
	bridge->drain();
	runBlock(rig.chain, 64);
	REQUIRE(reportOf(rig.plugin).mode == 1.0);
	// A DEPTH TOO SMALL TO LEAVE THE STEP: nothing more is sent however the source moves.
	REQUIRE(bridge->mayRoute(rig.source(), rig.control(0)));
	bridge->setRouteAmount(rig.source(), rig.control(0), 0.05f);
	bridge->drain();
	const uint32_t quiet = reportOf(rig.plugin).valueEvents;
	runBlock(rig.chain, 640);
	CHECK(reportOf(rig.plugin).valueEvents == quiet);
	// A FULL DEPTH: whole steps only, never past the last one.
	bridge->setRouteAmount(rig.source(), rig.control(0), 1.0f);
	bridge->drain();
	bool moved = false;
	for (int i = 0; i < 24; ++i) {
		const float reading = rampLog().back();
		runBlock(rig.chain, 64);
		const double mode = reportOf(rig.plugin).mode;
		CHECK(mode == std::round(std::clamp(1.0f / 3.0f + reading, 0.0f, 1.0f) * 3.0f));
		moved = moved || mode != 1.0;
	}
	CHECK(moved);
	CHECK(reportOf(rig.plugin).modEvents == 0);
}

TEST_CASE("what a hand does in the plugin's window becomes the base with the offset still on top and our own values echoed back never do") {
	for (const double quantum : { 0.0, 2.0 / 127.0 }) { // echoed as given and rounded to coarse steps
		CAPTURE(quantum);
		ValueRig rig(0.3f, quantum);
		for (int i = 0; i < 12; ++i) {
			rig.piece();
		}
		CHECK(rig.base() == 0.25f);
		// A GESTURE: nothing is sent over the hand, its value is the base, and the offset goes back on at the end.
		emitGesture(rig.plugin, probe::kGainParamId, true);
		rig.piece();
		const uint32_t held = rig.said().valueEvents;
		emitValue(rig.plugin, probe::kGainParamId, 1.2);
		rig.piece();
		rig.piece();
		CHECK(rig.said().valueEvents == held);
		CHECK(rig.base() == doctest::Approx(0.6f));
		emitGesture(rig.plugin, probe::kGainParamId, false);
		rig.piece();
		float reading = rig.piece();
		CHECK(rig.said().valueEvents > held);
		CHECK(rig.said().gain == doctest::Approx(ValueRig::summed(rig.base(), 0.3f, reading)).epsilon(1e-6));
		CHECK(rig.base() == doctest::Approx(0.6f));
		// WITHOUT A GESTURE (a plugin that never begins one): a value that is none of ours is a hand's.
		emitValue(rig.plugin, probe::kGainParamId, 1.9);
		rig.piece();
		rig.piece();
		CHECK(rig.base() == doctest::Approx(0.95f));
		reading = rig.piece();
		CHECK(rig.said().gain == doctest::Approx(ValueRig::summed(0.95f, 0.3f, reading)).epsilon(1e-6));
	}
}

TEST_CASE("a saved rack holds the base of a modulated parameter and the loaded plugin is given it with the route over it") {
	std::vector<uint8_t> body;
	DeviceInstanceId id = kNoInstance;
	{
		ValueRig rig(0.5f, 0.0);
		for (int i = 0; i < 8; ++i) {
			rig.piece();
		}
		REQUIRE(rig.said().gain != 0.5); // the plugin holds a modulated value now
		id = rig.id;
		body = saveChain(rig.chain);
	}
	rack::InnerChain fresh { rack::kRackAxes };
	fresh.prepare(kRate, 4096);
	fresh.adopt(kPluginCatalogue);
	REQUIRE(fresh.loadState(body.data(), body.size()));
	CHECK(fresh.bridge()->fieldAt(id, kBank0) == 0.25f);
}

TEST_CASE("a parameter slot the plugin gives another meaning keeps its route and takes the plugin's new value as its base and is never given the old one") {
	ValueRig rig(0.3f);
	for (int i = 0; i < 4; ++i) {
		rig.piece();
	}
	// VALUES ALONE MOVED (a preset loaded inside the plugin, said by a rescan): the value it holds is the base, the route stays on top.
	probeOf(rig.plugin)->reuseGain(rig.plugin, probe::kGainParamId, "Gain", 0.0, 2.0, 1.5, kOnlyAutomatable);
	rig.beat();
	CHECK(rig.base() == doctest::Approx(0.75f));
	rig.piece();
	const float after = rig.piece();
	CHECK(rig.said().gain == doctest::Approx(ValueRig::summed(0.75f, 0.3f, after)).epsilon(1e-6));
	// ANOTHER PARAMETER IN THE SLOT: new name, new range, its own value. The plugin processes before the main thread has read it: nothing of ours goes in.
	probeOf(rig.plugin)->reuseGain(rig.plugin, probe::kGainParamId, "Shape", -10.0, 10.0, 4.0, kOnlyAutomatable);
	const uint32_t before = rig.said().valueEvents;
	runBlock(rig.chain, 64);
	CHECK(rig.said().valueEvents == before);
	CHECK(rig.said().gain == 4.0);
	rig.beat();
	CHECK(rig.base() == doctest::Approx(0.7f)); // (4 + 10) / 20
	fx::plugin::Binding got;
	REQUIRE(fx::plugin::bindingOf(rig.storage, 0, &got));
	CHECK(got.name == "Shape");
	CHECK(rig.chain.bridge()->routeAmount(rig.source(), rig.control(0)) == 0.3f);
	for (int i = 0; i < 6; ++i) {
		const float reading = rig.piece();
		CHECK(rig.said().gain >= 4.0 - 1e-5); // never a value made from the old base, which would lie far below
		if (i > 0) {
			CHECK(rig.said().gain == doctest::Approx(ValueRig::summed(rig.base(), 0.3f, reading, -10.0, 10.0)).epsilon(1e-5));
		}
	}
	CHECK(rig.base() == doctest::Approx(0.7f));
}

TEST_CASE("a route on a parameter that stops being automated or goes away stands and sends nothing and is listed as unavailable until it returns") {
	ValueRig rig(0.3f);
	rig.piece();
	const auto listed = [&]() -> const fx::plugin::ParamRow* {
		for (size_t i = 0; i < fx::plugin::paramCount(rig.storage); ++i) {
			if (fx::plugin::paramRow(rig.storage, i)->id == probe::kGainParamId) {
				return fx::plugin::paramRow(rig.storage, i);
			}
		}
		return nullptr;
	};
	REQUIRE(listed() != nullptr);
	CHECK_FALSE(listed()->unavailable);
	for (const bool gone : { false, true }) {
		CAPTURE(gone);
		probeOf(rig.plugin)->reuseGain(rig.plugin, gone ? 4242u : probe::kGainParamId, "Gain", 0.0, 2.0, 0.8, gone ? kOnlyAutomatable : 0u);
		rig.beat();
		const uint32_t before = rig.said().valueEvents;
		for (int i = 0; i < 4; ++i) {
			rig.piece();
		}
		CHECK(rig.said().valueEvents == before);
		CHECK(rig.said().modEvents == 0);
		CHECK(rig.chain.bridge()->routeAmount(rig.source(), rig.control(0)) == 0.3f);
		REQUIRE(listed() != nullptr);
		CHECK(listed()->unavailable);
		CHECK_FALSE(listed()->modulatable);
		// IT RETURNS, holding 1.0: that is the base, and the route runs again.
		probeOf(rig.plugin)->reuseGain(rig.plugin, probe::kGainParamId, "Gain", 0.0, 2.0, 1.0, kOnlyAutomatable);
		rig.beat();
		CHECK(rig.base() == doctest::Approx(0.5f));
		rig.piece();
		const float reading = rig.piece();
		CHECK(rig.said().gain == doctest::Approx(ValueRig::summed(0.5f, 0.3f, reading)).epsilon(1e-6));
		CHECK_FALSE(listed()->unavailable);
	}
	// A ROUTE TAKEN AWAY WHILE IT IS QUIET takes the row with it.
	probeOf(rig.plugin)->reuseGain(rig.plugin, probe::kGainParamId, "Gain", 0.0, 2.0, 0.8, 0u);
	rig.beat();
	REQUIRE(listed() != nullptr);
	rig.route(0.0f);
	rig.beat();
	CHECK(listed() == nullptr);
}

TEST_CASE("a parameter hidden or written by the plugin alone takes no route") {
	for (const uint32_t flags : { kOnlyAutomatable | CLAP_PARAM_IS_HIDDEN, kOnlyAutomatable | CLAP_PARAM_IS_READONLY, 0u }) {
		CAPTURE(flags);
		ModRig rig;
		probeOf(rig.plugin)->reuseGain(rig.plugin, probe::kGainParamId, "Gain", 0.0, 2.0, 0.5, flags);
		service(rig.chain, rig.lane);
		rig.bind(0, probe::kGainParamId);
		CHECK_FALSE(rig.chain.bridge()->mayRoute(rig.source(), rig.control(0)));
		const char* why = rig.chain.bridge()->routeRefusalOf(rig.control(0));
		REQUIRE(why != nullptr);
		CHECK(std::string(why).find("does not allow") != std::string::npos);
	}
}

TEST_CASE("a route on a parameter's control is what stands on it and the control keeps its parameter when the route goes") {
	ModRig rig;
	rack::RackBridge* bridge = rig.chain.bridge();
	REQUIRE(fx::plugin::acquireControl(rig.storage, probe::kGainParamId) == 0);
	// THE AMOUNT AS A HAND DRAGS IT, at once on the control just taken (the row already says it is bound).
	bridge->setRouteAmount(rig.source(), rig.control(0), 0.5f);
	bridge->drain();
	REQUIRE(bridge->routeAmount(rig.source(), rig.control(0)) == 0.5f);
	CHECK(fx::plugin::useOfControl(rig.storage, 0) == device::kControlRouted);
	bridge->setRouteAmount(rig.source(), rig.control(0), 0.0f);
	bridge->drain();
	CHECK(fx::plugin::useOfControl(rig.storage, 0) == 0u);
	fx::plugin::Binding got;
	REQUIRE(fx::plugin::bindingOf(rig.storage, 0, &got));
	CHECK(got.id == probe::kGainParamId);
}



TEST_CASE("a binding that changes under a route leaves no offset on the parameter it left and the route reaches the new one by its own road") {
	ModRig rig;
	rig.bind(0, probe::kGainParamId);
	rack::RackBridge* bridge = rig.chain.bridge();
	bridge->setRouteAmount(rig.source(), rig.control(0), 0.5f);
	bridge->drain();
	runBlock(rig.chain, 512);
	REQUIRE(reportOf(rig.plugin).gainMod != 0.0);

	// CONTROL 0 BECOMES THE MODE'S (a body that says so): the gain is handed an offset of 0, and the route moves the Mode by its value, never as an offset.
	fx::plugin::Body body;
	body.format = fx::plugin::kFormatClap;
	body.id = probe::kPluginId;
	fx::plugin::Binding mode;
	mode.id = probe::kModeParamId;
	body.bindings = { mode };
	std::vector<uint8_t> bytes;
	REQUIRE(fx::plugin::encodeBody(body, &bytes));
	REQUIRE(fx::plugin::kBodyOps.loadState(rig.storage, bytes.data(), bytes.size()));
	runBlock(rig.chain);
	service(rig.chain, rig.lane);
	bridge->drain();
	runBlock(rig.chain, 256);
	fx::plugin::Binding now;
	REQUIRE(fx::plugin::bindingOf(rig.storage, 0, &now));
	CHECK(now.id == probe::kModeParamId);
	const probe::Report rep = reportOf(rig.plugin);
	CHECK(rep.gainMod == 0.0);
	CHECK(rep.modeMod == 0.0);
	CHECK(bridge->routeAmount(rig.source(), rig.control(0)) == 0.5f);
	// AND NOTHING WAS HANDED TO THE MODE AS AN OFFSET, only the zero to the gain.
	bool modeModded = false;
	for (uint32_t i = 0; i < std::min(rep.eventCount, probe::kMaxLoggedEvents); ++i) {
		modeModded = modeModded || (rep.events[i].type == CLAP_EVENT_PARAM_MOD && rep.events[i].paramId == probe::kModeParamId);
	}
	CHECK_FALSE(modeModded);
}

TEST_CASE("the plugin is told which parameters are mapped and which a route is moving") {
	ModRig rig;
	rig.bind(0, probe::kGainParamId);
	rack::RackBridge* bridge = rig.chain.bridge();
	service(rig.chain, rig.lane);
	// A CONTROL WITH NOTHING ON IT maps nothing.
	CHECK_FALSE(reportOf(rig.plugin).indication[0].seen);

	// A ROUTE ON IT: mapped, under our name and colour, and told it is being driven.
	bridge->setRouteAmount(rig.source(), rig.control(0), 0.5f);
	bridge->drain();
	runBlock(rig.chain, 512);
	service(rig.chain, rig.lane);
	const probe::Report rep = reportOf(rig.plugin);
	REQUIRE(rep.indication[0].seen);
	CHECK(rep.indication[0].mapped);
	CHECK(std::string(rep.indication[0].label) == "Feathers");
	CHECK(rep.indication[0].red == 0x2A);
	CHECK(rep.indication[0].green == 0xB7);
	CHECK(rep.indication[0].blue == 0xA8);
	CHECK(rep.indication[0].automation == CLAP_PARAM_INDICATION_AUTOMATION_PLAYING);
	CHECK_FALSE(rep.indication[1].seen);

	// THE ROUTE GONE AND QUIET FOR A WHILE: back to none.
	bridge->setRouteAmount(rig.source(), rig.control(0), 0.0f);
	bridge->drain();
	for (int i = 0; i < 40; ++i) {
		runBlock(rig.chain, 4096);
	}
	service(rig.chain, rig.lane);
	CHECK(reportOf(rig.plugin).indication[0].automation == CLAP_PARAM_INDICATION_AUTOMATION_NONE);
	CHECK_FALSE(reportOf(rig.plugin).indication[0].mapped);
}

//================================================================================================//
// PARAM-MOD-DISPLAY: WHAT THE PLUGIN'S OWN EDITOR READS OF OUR MODULATION                         //
//================================================================================================//

namespace {

const probe::Extension& modProbe(const clap_plugin* plugin) {
	const auto* ext = static_cast<const probe::Extension*>(plugin->get_extension(plugin, probe::kExtensionId));
	REQUIRE(ext != nullptr);
	return *ext;
}

/// THE PLUGIN ASKS, as its editor would, and the test reads back what IT read (the probe's record), for the gain [0] or the mode [1].
probe::ModRead modReadOf(const clap_plugin* plugin, clap_id id) {
	REQUIRE(modProbe(plugin).queryModDisplay(plugin, id));
	return reportOf(plugin).modRead[id == probe::kModeParamId ? 1 : 0];
}

uint64_t generationOf(const clap_plugin* plugin) {
	REQUIRE(modProbe(plugin).queryModDisplay(plugin, probe::kGainParamId));
	return reportOf(plugin).modGeneration;
}

constexpr uint32_t kMapped = OPTIN_PARAM_MOD_DISPLAY_MAPPED;
constexpr uint32_t kModulated = OPTIN_PARAM_MOD_DISPLAY_MODULATED;
constexpr uint32_t kAssigning = OPTIN_PARAM_MOD_DISPLAY_ASSIGNING;
constexpr uint32_t kAssignable = OPTIN_PARAM_MOD_DISPLAY_ASSIGNABLE;

/// THE MOD RIG WITH A BIPOLAR SOURCE BESIDE THE RAMP. The reach comes from the chain's bridge, which owns the routes, through the device's host services:
/// no card is lent anything.
struct DisplayRig : ModRig {
	DeviceInstanceId both = kNoInstance;
	DisplayRig() {
		both = chain.bridge()->addDevice(kBipolarDesc.traits.tag);
		REQUIRE(both != kNoInstance);
		chain.bridge()->drain();
	}
	[[nodiscard]] backplane::Source bipolar() const { return backplane::Source::output(both, 0); }
};

} // namespace

TEST_CASE("param-mod-display: the reach the plugin reads is each route's amount times its source's swing times the parameter's span, summed") {
	DisplayRig rig;
	rig.bind(0, probe::kGainParamId);
	rack::RackBridge* bridge = rig.chain.bridge();
	constexpr double kSpan = probe::kGainMax - probe::kGainMin;

	// THE GAIN HAS CONTROL 0 AND NOTHING STANDS ON IT: not published as the host's, and no reach. The mode, unbound, is nothing at all.
	probe::ModRead gain = modReadOf(rig.plugin, probe::kGainParamId);
	REQUIRE(gain.extension);
	REQUIRE(gain.answered);
	CHECK(gain.size == sizeof(optin_param_mod_display));
	CHECK(gain.flags == 0u);
	CHECK(gain.hostControl == -1);
	CHECK(gain.reachLo == 0.0);
	CHECK(gain.reachHi == 0.0);
	const probe::ModRead mode = modReadOf(rig.plugin, probe::kModeParamId);
	CHECK(mode.answered);
	CHECK(mode.flags == 0u);
	CHECK(mode.hostControl == -1);

	// A UNIPOLAR ROUTE OF 0.25: from the base up by 0.25 of the span, never down.
	bridge->setRouteAmount(rig.source(), rig.control(0), 0.25f);
	fx::plugin::publishModDisplay(rig.storage);
	gain = modReadOf(rig.plugin, probe::kGainParamId);
	CHECK(gain.flags == (kMapped | kModulated));
	CHECK(gain.reachLo == 0.0);
	CHECK(gain.reachHi == doctest::Approx(0.25 * 1.0 * kSpan));
	// THE SAME REACH AS FRACTIONS OF THE GAIN'S DECLARED RANGE: the route's amount itself, here.
	CHECK(gain.reachLoNorm == 0.0);
	CHECK(gain.reachHiNorm == doctest::Approx(0.25));

	// AND A BIPOLAR ROUTE OF 0.125 BESIDE IT: both ways by 0.125 of the span, added to the first.
	bridge->setRouteAmount(rig.bipolar(), rig.control(0), 0.125f);
	fx::plugin::publishModDisplay(rig.storage);
	gain = modReadOf(rig.plugin, probe::kGainParamId);
	CHECK(gain.reachLo == doctest::Approx(-0.125 * kSpan));
	CHECK(gain.reachHi == doctest::Approx((0.25 + 0.125) * kSpan));
	CHECK(gain.reachLoNorm == doctest::Approx(-0.125));
	CHECK(gain.reachHiNorm == doctest::Approx(0.375));
	// AND READ WITH THE MODE IN ONE `get_many`: the same record, and the mode's beside it.
	REQUIRE(modProbe(rig.plugin).queryModDisplayMany(rig.plugin));
	const probe::Report many = reportOf(rig.plugin);
	CHECK(many.modRead[0].flags == gain.flags);
	CHECK(many.modRead[0].reachLo == gain.reachLo);
	CHECK(many.modRead[0].reachHiNorm == gain.reachHiNorm);
	CHECK(many.modRead[0].hostControl == -1); // reserved: the host's own numbering is not given
	CHECK(many.modRead[1].flags == 0u);
	CHECK(many.modRead[1].hostControl == -1);
	CHECK(many.modRead[0].size == sizeof(optin_param_mod_display));

	// THE BIPOLAR ROUTE THROUGH "POS HALF": its source can now only add, so the low end returns to 0 and the high end keeps both routes.
	REQUIRE(bridge->setRouteTransfer(rig.bipolar(), rig.control(0), device::Transfer::Pos));
	fx::plugin::publishModDisplay(rig.storage);
	gain = modReadOf(rig.plugin, probe::kGainParamId);
	CHECK(gain.reachLo == 0.0);
	CHECK(gain.reachHi == doctest::Approx((0.25 + 0.125) * kSpan));

	// THE SAME RECORD READ FROM ANOTHER THREAD (an editor's own): the same values, and the read ran there.
	probe::ModRead other;
	std::thread gui([&] { other = modReadOf(rig.plugin, probe::kGainParamId); });
	gui.join();
	CHECK(other.thread != probe::thisThread());
	CHECK(other.reachHi == gain.reachHi);
	CHECK(other.flags == gain.flags);

	// THE HOST'S COLOURS: its mapping teal, and the glow's colour for the ring and the glow (the default until a card sets it).
	const probe::Report rep = reportOf(rig.plugin);
	REQUIRE(rep.colorsRead);
	CHECK(rep.mappedRgb[0] == 0x2A);
	CHECK(rep.mappedRgb[1] == 0xB7);
	CHECK(rep.mappedRgb[2] == 0xA8);
	CHECK(rep.armedRgb[0] == 0x7C);
	CHECK(rep.armedRgb[1] == 0x86);
	CHECK(rep.armedRgb[2] == 0xE8);
	CHECK(rep.modulatedRgb[2] == 0xE8);

	// BOTH ROUTES GONE: the reach is 0 again.
	bridge->setRouteAmount(rig.source(), rig.control(0), 0.0f);
	bridge->setRouteAmount(rig.bipolar(), rig.control(0), 0.0f);
	fx::plugin::publishModDisplay(rig.storage);
	gain = modReadOf(rig.plugin, probe::kGainParamId);
	CHECK(gain.flags == 0u);
	CHECK(gain.reachHi == 0.0);
}

TEST_CASE("param-mod-display: our host modulates non-destructively, so the optional base and live offset are reported invalid") {
	DisplayRig rig;
	rig.bind(0, probe::kGainParamId);
	rig.chain.bridge()->setRouteAmount(rig.source(), rig.control(0), 0.25f);
	rig.chain.bridge()->drain();
	runBlock(rig.chain, 512); // a live offset exists now (param_mod is moving the gain)
	fx::plugin::publishModDisplay(rig.storage);
	const probe::ModRead gain = modReadOf(rig.plugin, probe::kGainParamId);
	REQUIRE(gain.answered);
	CHECK(gain.flags == (kMapped | kModulated)); // the record is live, and still
	CHECK(gain.valueFlags == 0u);
	CHECK(gain.base == 0.0);
	CHECK(gain.liveOffset == 0.0);
	CHECK(gain.size == sizeof(optin_param_mod_display));
}

TEST_CASE("param-mod-display: while an assign is held every parameter says assigning and one a pick would take says assignable") {
	DisplayRig rig;

	// NOT ASSIGNING: no flag anywhere.
	CHECK(modReadOf(rig.plugin, probe::kGainParamId).flags == 0u);
	CHECK(modReadOf(rig.plugin, probe::kModeParamId).flags == 0u);

	// HELD: everything says assigning; the gain (flagged modulatable) and the mode (automatable only, reached by its value) may be picked; a parameter the
	// plugin does not list may not; nothing is an armed target.
	std::shared_ptr<void> assign = fx::plugin::holdAssign(rig.storage);
	CHECK(modReadOf(rig.plugin, probe::kGainParamId).flags == (kAssigning | kAssignable));
	CHECK(modReadOf(rig.plugin, probe::kModeParamId).flags == (kAssigning | kAssignable));
	CHECK(modReadOf(rig.plugin, 987654u).flags == kAssigning);

	// ITS CONTROL TAKEN AND NOTHING YET ON IT: still a pick, and not published as the host's.
	rig.bind(0, probe::kGainParamId);
	CHECK(modReadOf(rig.plugin, probe::kGainParamId).flags == (kAssigning | kAssignable));
	CHECK(modReadOf(rig.plugin, probe::kGainParamId).hostControl == -1);

	// A ROUTE STANDS ON IT: mapped to control 0, and no longer a pick.
	rig.chain.bridge()->setRouteAmount(rig.source(), rig.control(0), 0.25f);
	fx::plugin::publishModDisplay(rig.storage);
	CHECK(modReadOf(rig.plugin, probe::kGainParamId).flags == (kMapped | kModulated | kAssigning));
	CHECK(modReadOf(rig.plugin, probe::kGainParamId).hostControl == -1);

	// LET GO: back to the quiet flags.
	assign.reset();
	CHECK(modReadOf(rig.plugin, probe::kGainParamId).flags == (kMapped | kModulated));
	CHECK(modReadOf(rig.plugin, probe::kModeParamId).flags == 0u);
}

TEST_CASE("param-mod-display: the generation moves when, and only when, something the editor draws changed") {
	DisplayRig rig;
	rig.bind(0, probe::kGainParamId);
	rack::RackBridge* bridge = rig.chain.bridge();
	const uint64_t g0 = generationOf(rig.plugin);
	CHECK(g0 != 0u);

	// NOTHING DRAWN CHANGED: publishing, servicing and running audio leave it.
	fx::plugin::publishModDisplay(rig.storage);
	fx::plugin::publishModDisplay(rig.storage);
	service(rig.chain, rig.lane);
	runBlock(rig.chain, 512);
	CHECK(generationOf(rig.plugin) == g0);
	// THE RECORD CARRIES THE GENERATION IT WAS READ AT.
	CHECK(modReadOf(rig.plugin, probe::kGainParamId).generation == g0);

	// A ROUTE: it moves, once.
	bridge->setRouteAmount(rig.source(), rig.control(0), 0.25f);
	fx::plugin::publishModDisplay(rig.storage);
	const uint64_t g1 = generationOf(rig.plugin);
	CHECK(g1 > g0);
	fx::plugin::publishModDisplay(rig.storage);
	runBlock(rig.chain, 512);
	service(rig.chain, rig.lane);
	CHECK(generationOf(rig.plugin) == g1);

	// THE ROUTE'S AMOUNT CHANGED: the reach is new.
	bridge->setRouteAmount(rig.source(), rig.control(0), 0.5f);
	fx::plugin::publishModDisplay(rig.storage);
	const uint64_t g2 = generationOf(rig.plugin);
	CHECK(g2 > g1);

	// THE SAME GLOW COLOUR AGAIN: nothing; A NEW ONE: it moves.
	fx::plugin::setEditorGlowColor(rig.storage, 0x7C86E8);
	CHECK(generationOf(rig.plugin) == g2);
	fx::plugin::setEditorGlowColor(rig.storage, 0x112233);
	const uint64_t g3 = generationOf(rig.plugin);
	CHECK(g3 > g2);
	CHECK(reportOf(rig.plugin).modulatedRgb[0] == 0x11);

	// AN ASSIGN HELD AND LET GO: each moves it; a second hold beside the first does not.
	std::shared_ptr<void> assign = fx::plugin::holdAssign(rig.storage);
	const uint64_t g4 = generationOf(rig.plugin);
	CHECK(g4 > g3);
	std::shared_ptr<void> second = fx::plugin::holdAssign(rig.storage);
	CHECK(generationOf(rig.plugin) == g4);
	assign.reset();
	CHECK(generationOf(rig.plugin) == g4);
	second.reset();
	CHECK(generationOf(rig.plugin) > g4);
}

TEST_CASE("param-mod-display: a click while assigning picks the parameter which takes its control and is the last touched while a click at other times does nothing") {
	DisplayRig rig;
	const probe::Extension& ext = modProbe(rig.plugin);

	// NOT ASSIGNING: refused, and after the beat nothing is bound or touched.
	CHECK(ext.assignClick(rig.plugin, probe::kGainParamId) == 0);
	CHECK(ext.assignClick(rig.plugin, probe::kModeParamId) == 0);
	service(rig.chain, rig.lane);
	CHECK(fx::plugin::controlOf(rig.storage, probe::kGainParamId) == -1); // both rest: given a control and taken by nobody
	CHECK(fx::plugin::controlOf(rig.storage, probe::kModeParamId) == -1);
	CHECK(fx::plugin::faceInfo(rig.storage).lastTouched == -1);

	// ASSIGNING: a click on the gain is TAKEN (the plugin starts no edit while the host is assigning), and on the main thread's beat the gain's control is taken.
	std::shared_ptr<void> assign = fx::plugin::holdAssign(rig.storage);
	CHECK(ext.assignClick(rig.plugin, probe::kGainParamId) == 1);
	CHECK(fx::plugin::controlOf(rig.storage, probe::kGainParamId) == -1);
	service(rig.chain, rig.lane);
	fx::plugin::Binding got;
	REQUIRE(fx::plugin::bindingOf(rig.storage, 0, &got));
	CHECK(fx::plugin::controlOf(rig.storage, probe::kGainParamId) == 0);
	CHECK(got.id == probe::kGainParamId);
	CHECK(got.min == probe::kGainMin);
	CHECK(got.max == probe::kGainMax);
	CHECK(fx::plugin::faceInfo(rig.storage).lastTouched == static_cast<int64_t>(probe::kGainParamId));
	// AGAIN: one parameter never takes two.
	CHECK(ext.assignClick(rig.plugin, probe::kGainParamId) == 1);
	service(rig.chain, rig.lane);
	CHECK(fx::plugin::controlOf(rig.storage, probe::kGainParamId) == 0);
	CHECK(fx::plugin::controlOf(rig.storage, probe::kModeParamId) == -1);
	// THE MODE, NOT FLAGGED MODULATABLE AND AUTOMATABLE, takes its control: a route reaches it by its value.
	CHECK(ext.assignClick(rig.plugin, probe::kModeParamId) == 1);
	service(rig.chain, rig.lane);
	CHECK(fx::plugin::statusForTest(rig.storage).boundCount == 2);
	CHECK(fx::plugin::faceInfo(rig.storage).lastTouched == static_cast<int64_t>(probe::kModeParamId));
	// AND NO VALUE WAS EDITED.
	CHECK(reportOf(rig.plugin).gain == 0.5);
	CHECK(reportOf(rig.plugin).mode == probe::kModeDefault);
	assign.reset();
	CHECK(ext.assignClick(rig.plugin, probe::kGainParamId) == 0);
	CHECK(reportOf(rig.plugin).assignClicks == 6);
	CHECK(reportOf(rig.plugin).assignTaken == 3);
}

//================================================================================================//
// THE SERVICES TABLE GROWS AT THE END                                                              //
//================================================================================================//

namespace {

struct ServiceTally {
	int callbacks = 0;
	int restarts = 0;
	int dirty = 0;
	std::vector<std::pair<size_t, float>> writes;
};

device::LeafServices talliedServices(ServiceTally* tally, uint32_t size) {
	device::LeafServices s;
	s.host = tally;
	s.self = 7;
	s.setOwnField = [](void* h, DeviceInstanceId, size_t control, float value) { static_cast<ServiceTally*>(h)->writes.emplace_back(control, value); };
	s.markDirty = [](void* h, DeviceInstanceId) { ++static_cast<ServiceTally*>(h)->dirty; };
	s.requestCallback = [](void* h, DeviceInstanceId) { ++static_cast<ServiceTally*>(h)->callbacks; };
	s.requestRestart = [](void* h, DeviceInstanceId) { ++static_cast<ServiceTally*>(h)->restarts; };
	s.size = size;
	return s;
}


template <typename F>
uint32_t offsetOf(F device::LeafServices::*member) {
	const device::LeafServices probeTable;
	return static_cast<uint32_t>(reinterpret_cast<const char*>(&(probeTable.*member)) - reinterpret_cast<const char*>(&probeTable));
}

/// A DEVICE HANDED `services`, TOUCHED BY THE PLUGIN WHILE ARMED: the block asks for a callback, the beat binds and writes its controls.
void touchAndService(const device::LeafServices& services) {
	setGuestPath(kProbePath);
	DeviceBox device;
	fx::plugin::kAudioOps.setHost(device.storage(), services);
	(void)fx::plugin::acquireControl(device.storage(), probe::kGainParamId);
	emitGesture(device.raw(), probe::kGainParamId, true);
	std::array<float, 64> l {};
	std::array<float, 64> r {};
	device.process(l.data(), r.data(), 64);
	fx::plugin::kAudioOps.service(device.storage());
	fx::plugin::Binding got;
	// THE DEVICE WORKS WHATEVER THE TABLE: the parameter still takes its control.
	CHECK(fx::plugin::bindingOf(device.storage(), 0, &got));
	CHECK(got.id == probe::kGainParamId);
}

} // namespace

// THE WIGGLE (wiggle-to-assign), through the device's own beat: a host that says a source is armed, a plugin whose own editor (emitGesture / emitValue) is moved by a hand, and a host that makes the route.
namespace {
struct AssignHost {
	device::AssignState state {};
	struct Made {
		uint64_t source;
		size_t control;
		float depth;
	};
	std::vector<Made> routes;
	std::vector<std::pair<size_t, float>> writes;
	bool accept = true;
	uint32_t use = 0; // what stands on every control (a pin, an automation)
};

device::LeafServices assignServices(AssignHost* h) {
	device::LeafServices s;
	s.host = h;
	s.self = 7;
	s.setOwnField = [](void* p, DeviceInstanceId, size_t control, float value) { static_cast<AssignHost*>(p)->writes.emplace_back(control, value); };
	s.markDirty = [](void*, DeviceInstanceId) {};
	s.controlUse = [](void* p, DeviceInstanceId, size_t) { return static_cast<AssignHost*>(p)->use; };
	s.assignState = [](void* p, DeviceInstanceId, device::AssignState* out) {
		*out = static_cast<AssignHost*>(p)->state;
		return true;
	};
	s.assignRoute = [](void* p, DeviceInstanceId, uint64_t source, size_t control, float depth) {
		auto* h = static_cast<AssignHost*>(p);
		if (!h->accept) {
			return false;
		}
		h->routes.push_back({ source, control, depth });
		return true;
	};
	s.size = sizeof(device::LeafServices);
	return s;
}

/// ONE BEAT: a block (what the plugin did leaves it), then the device's service.
void beatOf(DeviceBox& device) {
	std::array<float, 64> l {};
	std::array<float, 64> r {};
	device.process(l.data(), r.data(), 64);
	fx::plugin::kAudioOps.service(device.storage());
}

struct ProbePath {
	explicit ProbePath(const std::string& path) { setGuestPath(path); }
};
struct WiggleRig {
	AssignHost host;
	ProbePath path; // before the device: it opens the plugin as it is made
	DeviceBox device;
	explicit WiggleRig(const std::string& guest = kProbePath) : path(guest) {
		fx::plugin::kAudioOps.setHost(device.storage(), assignServices(&host));
		beatOf(device);
	}
	/// ASSIGNING BEGINS with source 5 armed (a beat that primes what each parameter holds).
	void arm(uint64_t source = 5) {
		host.state.source = source;
		beatOf(device);
	}
	[[nodiscard]] double gain() { return fx::plugin::paramValueOf(device.storage(), probe::kGainParamId); }
};
} // namespace

TEST_CASE("a wiggle in the plugin's own editor while a source is armed becomes one route of its displacement when assigning ends, and the knob goes back") {
	WiggleRig rig;
	REQUIRE(rig.gain() == doctest::Approx(probe::kGainDefault));
	rig.arm();
	emitGesture(rig.device.raw(), probe::kGainParamId, true);
	emitValue(rig.device.raw(), probe::kGainParamId, 1.5);
	beatOf(rig.device);
	emitGesture(rig.device.raw(), probe::kGainParamId, false);
	beatOf(rig.device);
	CHECK(rig.host.routes.empty()); // still assigning
	rig.host.state.source = 0;
	beatOf(rig.device);
	REQUIRE(rig.host.routes.size() == 1);
	CHECK(rig.host.routes[0].source == 5);
	const int k = fx::plugin::controlOf(rig.device.storage(), probe::kGainParamId);
	REQUIRE(k >= 0);
	CHECK(rig.host.routes[0].control == fx::plugin::kFirstBank + static_cast<size_t>(k));
	// (1.5 - 0.5) of a range of 2.0
	CHECK(rig.host.routes[0].depth == doctest::Approx(0.5f).epsilon(1e-6));
	beatOf(rig.device);
	CHECK(rig.gain() == doctest::Approx(probe::kGainDefault).epsilon(1e-6)); // the knob is back
	CHECK(rig.host.writes.back().second == doctest::Approx(0.25f).epsilon(1e-6)); // and the control's base with it
}

// NOBODY IS PROCESSING THE PLUGIN (the DAW's engine stopped, the device asleep): what its own window did comes through the main thread's flush after `kFlushAfter`, and the wiggle is the same.
TEST_CASE("a wiggle made while no block runs reaches the device through the flush: one route, and the knob goes back") {
	WiggleRig rig;
	rig.arm();
	const auto idle = [&] { // no block: only the main thread's beat, after the time the flush waits
		std::this_thread::sleep_for(std::chrono::milliseconds(130));
		fx::plugin::kAudioOps.service(rig.device.storage());
	};
	emitValue(rig.device.raw(), probe::kGainParamId, 1.5); // the plugin's own state; its window's gesture is sent whole by the flush it asks for
	touchFromWindow(rig.device.raw(), probe::kGainParamId);
	idle();
	idle();
	CHECK(rig.host.routes.empty()); // still assigning
	rig.host.state.source = 0;
	idle();
	REQUIRE(rig.host.routes.size() == 1);
	CHECK(rig.host.routes[0].depth == doctest::Approx(0.5f).epsilon(1e-6));
	idle();
	idle();
	CHECK(rig.gain() == doctest::Approx(probe::kGainDefault).epsilon(1e-6));
}

TEST_CASE("a wiggle down is a negative depth, and a source switch finishes the old source's wiggles and starts the new one's") {
	WiggleRig rig;
	rig.arm(5);
	emitGesture(rig.device.raw(), probe::kGainParamId, true);
	emitValue(rig.device.raw(), probe::kGainParamId, 0.1);
	beatOf(rig.device);
	emitGesture(rig.device.raw(), probe::kGainParamId, false);
	beatOf(rig.device);
	rig.host.state.source = 6; // another source armed: the wiggle so far belongs to the first
	beatOf(rig.device);
	REQUIRE(rig.host.routes.size() == 1);
	CHECK(rig.host.routes[0].source == 5);
	CHECK(rig.host.routes[0].depth == doctest::Approx(-0.2f).epsilon(1e-6));
	beatOf(rig.device);
	REQUIRE(rig.gain() == doctest::Approx(probe::kGainDefault).epsilon(1e-6));
	emitGesture(rig.device.raw(), probe::kGainParamId, true);
	emitValue(rig.device.raw(), probe::kGainParamId, 1.0);
	beatOf(rig.device);
	emitGesture(rig.device.raw(), probe::kGainParamId, false);
	beatOf(rig.device);
	rig.host.state.source = 0;
	beatOf(rig.device);
	REQUIRE(rig.host.routes.size() == 2);
	CHECK(rig.host.routes[1].source == 6);
	CHECK(rig.host.routes[1].depth == doctest::Approx(0.25f).epsilon(1e-6));
}

TEST_CASE("Escape ends assigning like any other exit: the wiggle becomes a route and the knob goes back") {
	WiggleRig rig;
	rig.arm();
	emitGesture(rig.device.raw(), probe::kGainParamId, true);
	emitValue(rig.device.raw(), probe::kGainParamId, 1.5);
	beatOf(rig.device);
	emitGesture(rig.device.raw(), probe::kGainParamId, false);
	beatOf(rig.device);
	rig.host.state.source = 0;
	rig.host.state.cancels = 1; // the host's Escape
	beatOf(rig.device);
	beatOf(rig.device);
	REQUIRE(rig.host.routes.size() == 1);
	CHECK(rig.host.routes[0].depth == doctest::Approx(0.5f).epsilon(1e-6));
	CHECK(rig.gain() == doctest::Approx(probe::kGainDefault).epsilon(1e-6));
}

TEST_CASE("a nudge under one percent, a stepped parameter and a parameter the DAW automates are no wiggle") {
	{
		WiggleRig rig;
		rig.arm();
		emitGesture(rig.device.raw(), probe::kGainParamId, true);
		emitValue(rig.device.raw(), probe::kGainParamId, 0.51); // 0.5% of the range
		beatOf(rig.device);
		emitGesture(rig.device.raw(), probe::kGainParamId, false);
		beatOf(rig.device);
		rig.host.state.source = 0;
		beatOf(rig.device);
		CHECK(rig.host.routes.empty());
		CHECK(rig.gain() == doctest::Approx(0.51).epsilon(1e-6)); // left where the hand left it
	}
	{
		WiggleRig rig;
		rig.arm();
		emitGesture(rig.device.raw(), probe::kModeParamId, true);
		emitValue(rig.device.raw(), probe::kModeParamId, 3.0);
		beatOf(rig.device);
		emitGesture(rig.device.raw(), probe::kModeParamId, false);
		beatOf(rig.device);
		rig.host.state.source = 0;
		beatOf(rig.device);
		CHECK(rig.host.routes.empty());
	}
	{
		WiggleRig rig;
		(void)fx::plugin::acquireControl(rig.device.storage(), probe::kGainParamId);
		rig.host.use = device::kControlHostAutomated;
		rig.arm();
		emitGesture(rig.device.raw(), probe::kGainParamId, true);
		emitValue(rig.device.raw(), probe::kGainParamId, 1.5);
		beatOf(rig.device);
		emitGesture(rig.device.raw(), probe::kGainParamId, false);
		beatOf(rig.device);
		rig.host.state.source = 0;
		beatOf(rig.device);
		CHECK(rig.host.routes.empty());
	}
}

TEST_CASE("a plugin that sends no gestures: the change over the echo is the hand's, and the knob goes back once the value holds still") {
	WiggleRig rig;
	rig.arm();
	emitValue(rig.device.raw(), probe::kGainParamId, 1.5);
	rig.host.state.source = 0; // the hand moved it and assigning ended in the one beat
	beatOf(rig.device);
	REQUIRE(rig.host.routes.size() == 1);
	CHECK(rig.host.routes[0].depth == doctest::Approx(0.5f).epsilon(1e-6));
	CHECK(rig.gain() == doctest::Approx(1.5).epsilon(1e-6)); // not still yet
	beatOf(rig.device);
	beatOf(rig.device);
	CHECK(rig.gain() == doctest::Approx(probe::kGainDefault).epsilon(1e-6));
}

namespace {
/// THE PROBE LISTS `n` FURTHER PARAMETERS (ids 1000 + i, 0..1, default 0.25) while this stands.
struct ExtraParams {
	hosting::Module module;
	void (*say)(uint32_t) = nullptr;
	explicit ExtraParams(uint32_t n) {
		std::string error;
		REQUIRE_MESSAGE(module.open(kProbePath, error), error);
		say = reinterpret_cast<void (*)(uint32_t)>(module.symbol("feathers_probe_extra_params"));
		REQUIRE(say != nullptr);
		say(n);
	}
	~ExtraParams() { say(0); }
};
} // namespace

TEST_CASE("a parameter the plugin's own editor reads the host's record of (the opt-in's) is its own to assign, and is not wiggle-assigned; one it does not read is") {
	ExtraParams extra(2);
	WiggleRig rig;
	const auto* ext = static_cast<const probe::Extension*>(rig.device.raw()->get_extension(rig.device.raw(), probe::kExtensionId));
	REQUIRE(ext != nullptr);
	REQUIRE(ext->queryModDisplay(rig.device.raw(), probe::kGainParamId)); // the editor draws the gain's modulation: it is aware of it
	rig.arm();
	for (const clap_id id : { probe::kGainParamId, probe::kExtraParamId }) {
		emitGesture(rig.device.raw(), id, true);
		emitValue(rig.device.raw(), id, id == probe::kGainParamId ? 1.5 : 0.75);
		beatOf(rig.device);
		emitGesture(rig.device.raw(), id, false);
		beatOf(rig.device);
	}
	rig.host.state.source = 0;
	beatOf(rig.device);
	REQUIRE(rig.host.routes.size() == 1); // the extra one only
	const int k = fx::plugin::controlOf(rig.device.storage(), probe::kExtraParamId);
	REQUIRE(k >= 0);
	CHECK(rig.host.routes[0].control == fx::plugin::kFirstBank + static_cast<size_t>(k));
	CHECK(rig.host.routes[0].depth == doctest::Approx(0.5f).epsilon(1e-6));
}

TEST_CASE("more than eight parameters moving in one beat with no gesture is a preset load: no route; eight are wiggles") {
	for (const size_t moved : { size_t { 9 }, size_t { 8 } }) {
		CAPTURE(moved);
		ExtraParams extra(12);
		WiggleRig rig;
		rig.arm();
		size_t n = 0;
		for (uint32_t i = 0; i < 12 && n < moved; ++i) {
			if (i % 10 == 3 || i % 10 == 5) {
				continue; // the probe hides or does not automate these
			}
			emitValue(rig.device.raw(), probe::kExtraParamId + i, 0.9);
			++n;
		}
		REQUIRE(n == moved);
		beatOf(rig.device);
		rig.host.state.source = 0;
		beatOf(rig.device);
		CHECK(rig.host.routes.size() == (moved > 8 ? 0u : moved));
	}
}

TEST_CASE("the hand still on the knob when assigning ends: the route is made at once, and the knob goes back when the gesture ends") {
	WiggleRig rig;
	rig.arm();
	emitGesture(rig.device.raw(), probe::kGainParamId, true);
	emitValue(rig.device.raw(), probe::kGainParamId, 1.5);
	beatOf(rig.device);
	rig.host.state.source = 0;
	beatOf(rig.device);
	REQUIRE(rig.host.routes.size() == 1);
	CHECK(rig.host.routes[0].depth == doctest::Approx(0.5f).epsilon(1e-6));
	beatOf(rig.device);
	beatOf(rig.device);
	CHECK(rig.gain() == doctest::Approx(1.5).epsilon(1e-6)); // the hand is down: nothing is put back under it
	emitGesture(rig.device.raw(), probe::kGainParamId, false);
	beatOf(rig.device);
	beatOf(rig.device);
	CHECK(rig.gain() == doctest::Approx(probe::kGainDefault).epsilon(1e-6));
	CHECK(rig.host.routes.size() == 1);
}

TEST_CASE("a refused route leaves the knob where the hand left it") {
	WiggleRig rig;
	rig.host.accept = false;
	rig.arm();
	emitGesture(rig.device.raw(), probe::kGainParamId, true);
	emitValue(rig.device.raw(), probe::kGainParamId, 1.5);
	beatOf(rig.device);
	emitGesture(rig.device.raw(), probe::kGainParamId, false);
	beatOf(rig.device);
	rig.host.state.source = 0;
	beatOf(rig.device);
	beatOf(rig.device);
	CHECK(rig.host.routes.empty());
	CHECK(rig.gain() == doctest::Approx(1.5).epsilon(1e-6));
}

TEST_CASE("a host handing a shorter services table leaves the device working, with the entries beyond it absent") {
	// THE SDK'S OWN RULE, first: an entry is offered only inside `size` and non-null, and `taken` copies no more than was written.
	const uint32_t beforeRestart = offsetOf(&device::LeafServices::requestRestart);
	const uint32_t beforeCallback = offsetOf(&device::LeafServices::requestCallback);
	ServiceTally probeTally;
	const device::LeafServices cutAtRestart = device::LeafServices::taken(talliedServices(&probeTally, beforeRestart));
	CHECK(cutAtRestart.offers(&device::LeafServices::requestCallback));
	CHECK(cutAtRestart.offers(&device::LeafServices::setOwnField));
	CHECK_FALSE(cutAtRestart.offers(&device::LeafServices::requestRestart));
	CHECK(cutAtRestart.requestRestart == nullptr);
	CHECK(device::LeafServices::taken(talliedServices(&probeTally, sizeof(device::LeafServices))).offers(&device::LeafServices::requestRestart));

	SUBCASE("cut before requestRestart: everything the device uses is there") {
		ServiceTally tally;
		touchAndService(talliedServices(&tally, beforeRestart));
		CHECK(tally.callbacks == 1); // the audio thread's touch asked for a visit
		CHECK(tally.restarts == 0);
		CHECK(!tally.writes.empty()); // the beat wrote the control it bound, and the mirrors
	}
	SUBCASE("cut before requestCallback: the device asks for no visit, and still binds and writes") {
		ServiceTally tally;
		touchAndService(talliedServices(&tally, beforeCallback));
		CHECK(tally.callbacks == 0);
		CHECK(tally.restarts == 0);
		CHECK(!tally.writes.empty());
	}
	SUBCASE("a table of nothing but its size: no entry is read, and the device still works") {
		ServiceTally tally;
		touchAndService(talliedServices(&tally, sizeof(uint32_t)));
		CHECK(tally.callbacks == 0);
		CHECK(tally.writes.empty());
		CHECK(tally.dirty == 0);
	}
}

//================================================================================================//
// THE MAIN-THREAD ROADS — request_callback, thread-check, state.mark_dirty, timers, descriptors    //
//================================================================================================//

namespace {

const probe::Extension& probeExt(const clap_plugin* plugin) {
	const auto* ext = static_cast<const probe::Extension*>(plugin->get_extension(plugin, probe::kExtensionId));
	REQUIRE(ext != nullptr);
	return *ext;
}

/// THE OUTER HOST'S TIMER AND DESCRIPTOR ROADS, as a test host: it hands out ids and remembers what was asked.
struct OuterRoads {
	std::vector<std::pair<uint32_t, uint32_t>> timers; // outer id, period
	std::vector<uint32_t> timersGone;
	std::vector<std::pair<int, uint32_t>> fds;
	std::vector<int> fdsGone;
	uint32_t next = 100;
	std::atomic<int> processAsked { 0 };
	std::atomic<int> callbackAsked { 0 };

	rack::Converger::OuterTimerHooks hooks() {
		rack::Converger::OuterTimerHooks h;
		h.ctx = this;
		h.registerTimer = [](void* c, uint32_t period, uint32_t* id) {
			auto* self = static_cast<OuterRoads*>(c);
			*id = self->next++;
			self->timers.emplace_back(*id, period);
			return true;
		};
		h.unregisterTimer = [](void* c, uint32_t id) { static_cast<OuterRoads*>(c)->timersGone.push_back(id); };
		h.registerFd = [](void* c, int fd, uint32_t flags) {
			static_cast<OuterRoads*>(c)->fds.emplace_back(fd, flags);
			return true;
		};
		h.unregisterFd = [](void* c, int fd) { static_cast<OuterRoads*>(c)->fdsGone.push_back(fd); };
		h.requestProcess = [](void* c) { ++static_cast<OuterRoads*>(c)->processAsked; };
		h.requestCallback = [](void* c) { ++static_cast<OuterRoads*>(c)->callbackAsked; };
		return h;
	}
};

} // namespace

//================================================================================================//
// A PLUGIN IN A RACK IN A RACK: THE HOST'S ROADS REACH IT AT ANY DEPTH                             //
//================================================================================================//

namespace {

const device::Descriptor* findNested(void* ctx, const char* tag) {
	if (const device::Descriptor* d = findPlugin(ctx, tag); d != nullptr) {
		return d;
	}
	if (device::sameTag(tag, rack::kDeviceDescriptor.traits.tag)) {
		return &rack::kDeviceDescriptor;
	}
	if (device::sameTag(tag, fx::delay::kDescriptor.traits.tag)) {
		return &fx::delay::kDescriptor;
	}
	return device::sameTag(tag, rack::parallel::kDescriptor.traits.tag) ? &rack::parallel::kDescriptor : nullptr;
}
const device::Catalogue kNestedCatalogue { nullptr, &findNested };

/// A CHAIN AS THE HOST HOLDS IT, then a rack in it, a second container in that one, and the plugin in the second: two containers between the plugin and the host.
struct NestedRig {
	OuterRoads outer; // outlives the chain, so what it was told as the chain went can be read after
	rack::InnerChain chain { rack::kRackAxes };
	DeviceInstanceId first = kNoInstance;
	rack::RackBridge* middle = nullptr;
	DeviceInstanceId second = kNoInstance;
	rack::RackBridge* inner = nullptr;
	DeviceInstanceId plugin = kNoInstance;
	void* storage = nullptr;

	explicit NestedRig(bool parallelInside = false) {
		setGuestPath(kProbePath);
		chain.prepare(kRate, 4096);
		chain.adopt(kNestedCatalogue);
		chain.bridge()->setOuterTimerHooks(outer.hooks());
		first = chain.bridge()->addDevice(rack::kDeviceDescriptor.traits.tag);
		REQUIRE(first != kNoInstance);
		chain.bridge()->drain();
		middle = rack::bridgeOf(chain.bridge()->containerSurfaceOf(first));
		REQUIRE(middle != nullptr);
		second = middle->addDevice(parallelInside ? rack::parallel::kDescriptor.traits.tag : rack::kDeviceDescriptor.traits.tag);
		REQUIRE(second != kNoInstance);
		middle->drain();
		void* surface = middle->containerSurfaceOf(second);
		REQUIRE(surface != nullptr);
		inner = parallelInside ? static_cast<rack::parallel::Rack*>(surface)->chainAt(0)->bridge() : rack::bridgeOf(surface);
		REQUIRE(inner != nullptr);
		plugin = inner->addDevice(fx::plugin::kDescriptor.traits.tag);
		REQUIRE(plugin != kNoInstance);
		inner->drain();
		storage = inner->containerSurfaceOf(plugin);
		REQUIRE(storage != nullptr);
		REQUIRE(fx::plugin::statusForTest(storage).active);
	}
	[[nodiscard]] const clap_plugin* raw() const {
		const auto* guest = dynamic_cast<const hosting::ClapGuest*>(fx::plugin::hostedForTest(storage));
		REQUIRE(guest != nullptr);
		return guest->raw();
	}
	/// THE HOST'S BEAT, all the way down.
	void beat() {
		(void)chain.bridge()->service();
		chain.bridge()->drain();
	}
};

} // namespace

TEST_CASE("a plugin two containers down wakes the host when it asks to be processed and asks it for a visit") {
	for (const bool parallelInside : { false, true }) {
		CAPTURE(parallelInside);
		NestedRig rig(parallelInside);
		const int asked = rig.outer.processAsked.load();
		const int visits = rig.outer.callbackAsked.load();
		probeExt(rig.raw()).touchFromGui(rig.raw(), probe::kGainParamId);
		CHECK(rig.outer.processAsked.load() == asked + 1);
		CHECK(rig.outer.callbackAsked.load() > visits);
	}
}

TEST_CASE("a timer a plugin two containers down registers reaches the host and its firing reaches the plugin") {
	for (const bool parallelInside : { false, true }) {
		CAPTURE(parallelInside);
		NestedRig rig(parallelInside);
		const size_t before = rig.outer.timers.size();
		REQUIRE(probeExt(rig.raw()).registerTimer(rig.raw(), 50) != 0u);
		REQUIRE(rig.outer.timers.size() == before + 1);
		const uint32_t outerId = rig.outer.timers.back().first;
		CHECK(rig.outer.timers.back().second == 50);
		const uint32_t fired = reportOf(rig.raw()).timerFires;
		REQUIRE(rig.chain.bridge()->onOuterTimer(outerId));
		CHECK(reportOf(rig.raw()).timerFires == fired + 1);
		CHECK_FALSE(rig.chain.bridge()->onOuterTimer(outerId + 1000));
		// THE OUTER CONTAINER REMOVED: what was registered through it is given back, and the host's late firing reaches nothing.
		rig.chain.bridge()->removeDevice(rig.first);
		rig.beat();
		CHECK(std::count(rig.outer.timersGone.begin(), rig.outer.timersGone.end(), outerId) == 1);
		CHECK_FALSE(rig.chain.bridge()->onOuterTimer(outerId));
	}
}

#if !defined(_WIN32) // a pipe's end as the descriptor
TEST_CASE("a descriptor a plugin two containers down watches reaches the host and a restart it asks for reaches the top") {
	NestedRig rig;
	int ends[2] = { -1, -1 };
	REQUIRE(::pipe(ends) == 0);
	REQUIRE(probeExt(rig.raw()).registerFd(rig.raw(), ends[0]));
	CHECK(std::count_if(rig.outer.fds.begin(), rig.outer.fds.end(), [&](const auto& f) { return f.first == ends[0]; }) == 1);
	const uint32_t ready = reportOf(rig.raw()).fdFires;
	REQUIRE(rig.chain.bridge()->onOuterFd(ends[0], 1u));
	CHECK(reportOf(rig.raw()).fdFires == ready + 1);
	CHECK(reportOf(rig.raw()).lastFd == ends[0]);
	(void)rig.chain.bridge()->takeLeafRequests();
	probeExt(rig.raw()).setLatency(rig.raw(), 128);
	probeExt(rig.raw()).changeLatency(rig.raw());
	fx::plugin::kAudioOps.service(rig.storage);
	CHECK(rig.chain.bridge()->takeLeafRequests().restart);
	::close(ends[0]);
	::close(ends[1]);
}
#endif

TEST_CASE("a plugin in a device's site two containers down has the host's roads and gives them back when the site's device goes") {
	NestedRig rig;
	REQUIRE(rig.middle->openSite(rig.second));
	rig.beat();
	rig.beat();
	auto* site = static_cast<rack::SiteChains*>(rig.middle->containerSurfaceOf(siteKeyOf(rig.second)));
	REQUIRE(site != nullptr);
	rack::RackBridge* pre = site->pre().bridge();
	REQUIRE(pre != nullptr);
	const DeviceInstanceId id = pre->addDevice(fx::plugin::kDescriptor.traits.tag);
	REQUIRE(id != kNoInstance);
	pre->drain();
	void* storage = pre->containerSurfaceOf(id);
	REQUIRE(storage != nullptr);
	const auto* guest = dynamic_cast<const hosting::ClapGuest*>(fx::plugin::hostedForTest(storage));
	REQUIRE(guest != nullptr);
	const clap_plugin* plugin = guest->raw();
	const size_t before = rig.outer.timers.size();
	REQUIRE(probeExt(plugin).registerTimer(plugin, 40) != 0u);
	REQUIRE(rig.outer.timers.size() == before + 1);
	const uint32_t outerId = rig.outer.timers.back().first;
	REQUIRE(rig.chain.bridge()->onOuterTimer(outerId));
	CHECK(reportOf(plugin).timerFires == 1u);
	rig.middle->removeDevice(rig.second);
	rig.beat();
	CHECK(std::count(rig.outer.timersGone.begin(), rig.outer.timersGone.end(), outerId) == 1);
	CHECK_FALSE(rig.chain.bridge()->onOuterTimer(outerId));
}

TEST_CASE("a plugin in a Delay's feedback lane built after the Delay was seated has the host's roads") {
	NestedRig rig;
	const DeviceInstanceId delay = rig.middle->addDevice(fx::delay::kDescriptor.traits.tag);
	REQUIRE(delay != kNoInstance);
	rig.middle->drain();
	// THE LANE IS BUILT ONLY NOW: it takes the roads its holder was handed before it existed.
	rack::InnerChain* lane = fx::delay::ensureFeedbackLane(rig.middle->containerSurfaceOf(delay));
	REQUIRE(lane != nullptr);
	rack::RackBridge* bridge = lane->bridge();
	REQUIRE(bridge != nullptr);
	const DeviceInstanceId id = bridge->addDevice(fx::plugin::kDescriptor.traits.tag);
	REQUIRE(id != kNoInstance);
	bridge->drain();
	const auto* guest = dynamic_cast<const hosting::ClapGuest*>(fx::plugin::hostedForTest(bridge->containerSurfaceOf(id)));
	REQUIRE(guest != nullptr);
	const clap_plugin* plugin = guest->raw();
	const size_t before = rig.outer.timers.size();
	REQUIRE(probeExt(plugin).registerTimer(plugin, 30) != 0u);
	REQUIRE(rig.outer.timers.size() == before + 1);
	REQUIRE(rig.chain.bridge()->onOuterTimer(rig.outer.timers.back().first));
	CHECK(reportOf(plugin).timerFires == 1u);
}

TEST_CASE("every registered container and the site pass the host's leaf roads inward") {
	size_t containers = 0;
	for (const device::Descriptor& d : feathers::kDevices) {
		if (d.container != nullptr) {
			++containers;
			CAPTURE(d.traits.tag);
			CHECK(d.container->setLeafHost != nullptr);
		}
	}
	CHECK(containers >= 6);
	CHECK(rack::siteContainerOps().setLeafHost != nullptr);
}

TEST_CASE("a request_callback from the plugin's audio thread runs exactly one on_main_thread, on the main thread") {
	const uint64_t mainThread = probe::thisThread();
	setGuestPath(kProbePath);
	rack::InnerChain chain { rack::kRackAxes };
	chain.prepare(kRate, 4096);
	chain.adopt(kPluginCatalogue);
	const size_t lane = seatPlugin(chain);
	const clap_plugin* plugin = rawIn(chain, lane);
	REQUIRE(reportOf(plugin).activateIsMain); // thread-check, asked in `activate`

	probeExt(plugin).askCallbackInProcess(plugin);
	runBlock(chain); // the plugin asks, from inside `process`, on the audio thread
	probe::Report rep = reportOf(plugin);
	CHECK(rep.processIsAudio);
	CHECK_FALSE(rep.processIsMain);
	// NOT RUN WHERE IT WAS ASKED: the plugin has not been called back yet, and the host was asked for a visit.
	CHECK(rep.onMainThreadCalls == 0);
	CHECK(chain.bridge()->takeLeafRequests().callback);

	// THE HOST'S VISIT: one call, on this (the main) thread, where the plugin is told it is the main thread and not the audio thread.
	service(chain, lane);
	rep = reportOf(plugin);
	CHECK(rep.onMainThreadCalls == 1);
	CHECK(rep.onMainThreadThread == mainThread);
	CHECK(rep.mainCallIsMain);
	CHECK_FALSE(rep.mainCallIsAudio);
	// ONCE PER REQUEST: another visit with nothing asked calls nothing.
	service(chain, lane);
	CHECK(reportOf(plugin).onMainThreadCalls == 1);
}

TEST_CASE("a plugin's state.mark_dirty reaches the host as a dirty patch, on the main thread's beat") {
	setGuestPath(kProbePath);
	ServiceTally tally;
	DeviceBox device;
	device.setServices(talliedServices(&tally, sizeof(device::LeafServices)));
	// THE DEVICE LENT ITS ROADS AT OPEN, BEFORE THE HOST'S SERVICES ARRIVED: reopen so the plugin is created with them in place.
	device.reopen();
	probeExt(device.raw()).markDirty(device.raw());
	CHECK(tally.dirty == 0); // asked, and a beat requested; not yet told
	CHECK(tally.callbacks >= 1);
	fx::plugin::kAudioOps.service(device.storage());
	CHECK(tally.dirty == 1);
	fx::plugin::kAudioOps.service(device.storage());
	CHECK(tally.dirty == 1);
}

TEST_CASE("a plugin's timer and descriptor are registered with the outer host and fire through it, on the main thread") {
	const uint64_t mainThread = probe::thisThread();
	setGuestPath(kProbePath);
	OuterRoads outer;
	{
		rack::InnerChain chain { rack::kRackAxes };
		chain.prepare(kRate, 4096);
		chain.adopt(kPluginCatalogue);
		chain.bridge()->setOuterTimerHooks(outer.hooks());
		const size_t lane = seatPlugin(chain);
		const clap_plugin* plugin = rawIn(chain, lane);
		rack::RackBridge* bridge = chain.bridge();

		// THE PLUGIN ASKS FOR A 25 ms TIMER: the outer host is asked for one, and the plugin is given an id of its own.
		const uint32_t id = probeExt(plugin).registerTimer(plugin, 25);
		REQUIRE(id != 0);
		REQUIRE(outer.timers.size() == 1);
		CHECK(outer.timers[0].second == 25);
		const uint32_t outerId = outer.timers[0].first;
		// THE OUTER HOST'S TIMER FIRES: the plugin's `on_timer` runs with ITS id, on this thread; an id that is nobody's is not ours.
		CHECK(bridge->onOuterTimer(outerId));
		CHECK_FALSE(bridge->onOuterTimer(outerId + 1000));
		probe::Report rep = reportOf(plugin);
		CHECK(rep.timerFires == 1);
		CHECK(rep.lastTimerId == id);
		CHECK(rep.timerThread == mainThread);

#if defined(_WIN32)
		// NO DESCRIPTORS ON WINDOWS: CLAP defines posix-fd-support for POSIX hosts, and ours offers none there.
		CHECK_FALSE(probeExt(plugin).registerFd(plugin, 42));
		CHECK(outer.fds.empty());
#else
		// A DESCRIPTOR, THE SAME WAY.
		REQUIRE(probeExt(plugin).registerFd(plugin, 42));
		REQUIRE(outer.fds.size() == 1);
		CHECK(outer.fds[0].first == 42);
		CHECK(outer.fds[0].second == 1u); // readable
		CHECK(bridge->onOuterFd(42, 1u));
		CHECK_FALSE(bridge->onOuterFd(43, 1u));
		rep = reportOf(plugin);
		CHECK(rep.fdFires == 1);
		CHECK(rep.lastFd == 42);
		CHECK(rep.fdThread == mainThread);
#endif
		CHECK(outer.timersGone.empty());
	}
	// THE DEVICE GONE, WHAT IT REGISTERED IS GIVEN BACK to the outer host.
	REQUIRE(outer.timersGone.size() == 1);
	CHECK(outer.timersGone[0] == outer.timers[0].first);
#if !defined(_WIN32)
	REQUIRE(outer.fdsGone.size() == 1);
	CHECK(outer.fdsGone[0] == 42);
#endif
}

//================================================================================================//
// A PLUGIN NOBODY IS PROCESSING IS STILL HEARD                                                    //
//================================================================================================//

namespace {

/// A CHAIN WITH THE PROBE AND THE OUTER HOST'S ROADS, nothing processing it unless a case runs a block.
struct IdleRig {
	OuterRoads outer;
	rack::InnerChain chain { rack::kRackAxes };
	size_t lane = 0;
	DeviceInstanceId id = kNoInstance;
	const clap_plugin* plugin = nullptr;
	void* storage = nullptr;

	IdleRig() {
		setGuestPath(kProbePath);
		chain.prepare(kRate, 4096);
		chain.adopt(kPluginCatalogue);
		chain.bridge()->setOuterTimerHooks(outer.hooks());
		lane = seatPlugin(chain);
		id = idIn(chain, lane);
		plugin = rawIn(chain, lane);
		storage = storageIn(chain, lane);
		runBlock(chain);
		visit();
		outer.processAsked = 0;
	}
	void visit() {
		service(chain, lane);
		chain.bridge()->drain();
	}
	/// THE HOST'S TIMERS FIRE, as its loop would fire them.
	void fireTimers() {
		const auto timers = outer.timers;
		for (const auto& [timer, period] : timers) {
			if (std::find(outer.timersGone.begin(), outer.timersGone.end(), timer) == outer.timersGone.end()) {
				(void)chain.bridge()->onOuterTimer(timer);
			}
		}
		chain.bridge()->drain();
	}
};

} // namespace

TEST_CASE("a touch made while nothing is processing asks the DAW to process once and the block that follows delivers it") {
	IdleRig rig;
	probeExt(rig.plugin).touchFromGui(rig.plugin, probe::kModeParamId);
	probeExt(rig.plugin).touchFromGui(rig.plugin, probe::kModeParamId);
	rig.visit();
	// ASKED ONCE, however often the plugin asked; and nothing has arrived, because nothing has run.
	CHECK(rig.outer.processAsked == 1);
	CHECK(fx::plugin::faceInfo(rig.storage).lastTouched == -1);
	CHECK(reportOf(rig.plugin).flushes == 0);
	runBlock(rig.chain);
	rig.visit();
	CHECK(fx::plugin::faceInfo(rig.storage).lastTouched == probe::kModeParamId);
	CHECK(rig.outer.processAsked == 1);
	// ANSWERED: the next ask is a new one.
	probeExt(rig.plugin).touchFromGui(rig.plugin, probe::kGainParamId);
	CHECK(rig.outer.processAsked == 2);
}

TEST_CASE("a plugin that asks to be processed from inside every block is not passed on to the DAW") {
	IdleRig rig;
	probeExt(rig.plugin).askProcessEveryBlock(rig.plugin, true);
	for (int i = 0; i < 5; ++i) {
		runBlock(rig.chain);
		rig.visit();
	}
	CHECK(rig.outer.processAsked == 0);
	// NOT VACUOUS: the same plugin asking from outside its block is heard.
	probeExt(rig.plugin).touchFromGui(rig.plugin, probe::kModeParamId);
	CHECK(rig.outer.processAsked == 1);
}

TEST_CASE("a touch reaches a plugin that no block ever comes to by a flush on the main thread whether switched off or not") {
	for (const bool switchedOff : { false, true }) {
		CAPTURE(switchedOff);
		IdleRig rig;
		if (switchedOff) {
			rig.chain.bridge()->setField(rig.id, kEnableControl, 0.0f);
			rig.chain.bridge()->drain();
			for (int i = 0; i < 8; ++i) {
				runBlock(rig.chain);
			}
			rig.visit();
		}
		const uint32_t processed = reportOf(rig.plugin).process;
		rig.outer.processAsked = 0;
		probeExt(rig.plugin).touchFromGui(rig.plugin, probe::kModeParamId);
		rig.visit();
		// THE DAW IS GIVEN ITS CHANCE FIRST.
		CHECK(reportOf(rig.plugin).flushes == 0);
		CHECK(fx::plugin::faceInfo(rig.storage).lastTouched == -1);
		REQUIRE_FALSE(rig.outer.timers.empty()); // what brings the main thread back
		std::this_thread::sleep_for(std::chrono::milliseconds(150));
		rig.fireTimers();
		const probe::Report rep = reportOf(rig.plugin);
		CHECK(rep.flushes == 1);
		CHECK(rep.flushThread == probe::thisThread());
		CHECK(rep.flushIsAudio); // the thread that flushes is the plugin's audio thread for the call
		CHECK(rep.process == processed);
		CHECK(fx::plugin::faceInfo(rig.storage).lastTouched == probe::kModeParamId);
		CHECK(rig.outer.timersGone.size() == rig.outer.timers.size()); // the timer is given back once answered
	}
}

TEST_CASE("a held assign is safe to drop after the device it was held on has gone") {
	setGuestPath(kProbePath);
	std::shared_ptr<void> hold;
	{
		DeviceBox device;
		hold = fx::plugin::holdAssign(device.storage());
	}
	hold.reset(); // a lifetime case: the sanitizer gate is what sees a touch of the freed device
	CHECK(hold == nullptr);
}

TEST_CASE("a plugin that never begins a gesture says a parameter was touched with a value alone") {
	IdleRig rig;
	emitValue(rig.plugin, probe::kGainParamId, 1.5);
	runBlock(rig.chain);
	rig.visit();
	CHECK(fx::plugin::faceInfo(rig.storage).lastTouched == probe::kGainParamId);
}



//================================================================================================//
// THE PLUGIN'S OWN EDITOR — in our frame, the assign glow, touch-to-assign by a click in it       //
//================================================================================================//

#ifdef FEATHERS_GUEST_DEMO_PATH
namespace {

/// The seven numbers the demo saves, in its own order: rate, depth, tone, drive, mix, shape, spread.
std::array<double, 7> demoState(const clap_plugin* plugin) {
	std::vector<uint8_t> bytes;
	const clap_ostream into { &bytes, [](const clap_ostream* s, const void* data, uint64_t size) -> int64_t {
		                          auto* to = static_cast<std::vector<uint8_t>*>(s->ctx);
		                          const auto* at = static_cast<const uint8_t*>(data);
		                          to->insert(to->end(), at, at + size);
		                          return static_cast<int64_t>(size);
		                      } };
	const auto* state = static_cast<const clap_plugin_state*>(plugin->get_extension(plugin, CLAP_EXT_STATE));
	REQUIRE(state != nullptr);
	REQUIRE(state->save(plugin, &into));
	std::array<double, 7> out {};
	REQUIRE(bytes.size() == sizeof(out));
	std::memcpy(out.data(), bytes.data(), sizeof(out));
	return out;
}

} // namespace
#endif

#if defined(__linux__)

namespace {

/// ONE EDITOR CASE AT A TIME ON A DISPLAY. A case run per process in parallel (`run-cases.sh --jobs`) shares the display, every frame opens at the same place, and a
/// pixel of a covered window reads back as 0. The turn is a lock file named after the display and the user, held until the case ends (or its process dies).
struct DisplayTurn {
	int fd = -1;
	explicit DisplayTurn(const char* display) {
		std::string name = "feathers-editor-turn-" + std::to_string(::getuid()) + "-";
		for (const char* c = display; *c != '\0'; ++c) {
			name += std::isalnum(static_cast<unsigned char>(*c)) != 0 ? *c : '_';
		}
		fd = ::open((std::filesystem::temp_directory_path() / name).c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0600);
		while (fd >= 0 && ::flock(fd, LOCK_EX) != 0 && errno == EINTR) {
		}
	}
	~DisplayTurn() {
		if (fd >= 0) {
			::close(fd);
		}
	}
	DisplayTurn(const DisplayTurn&) = delete;
	DisplayTurn& operator=(const DisplayTurn&) = delete;
};

/// THE TEST'S OWN X CONNECTION, to click and press keys in other windows, or null when there is no display (the cases then say so and stand aside:
/// they run under the private display, `clap-guest-display`).
struct XClient {
	std::unique_ptr<DisplayTurn> turn; // taken before the first window, given back after the last (members outlive the rig declared after us)
	Display* display = nullptr;
	XClient() {
		if (const char* name = std::getenv("DISPLAY"); name != nullptr) {
			turn = std::make_unique<DisplayTurn>(name);
		}
		// A DISPLAY THAT IS NAMED BUT NOT YET ANSWERING is waited for; only a process with none named stands aside.
		for (int i = 0; i < 100 && display == nullptr && std::getenv("DISPLAY") != nullptr; ++i) {
			display = XOpenDisplay(nullptr);
			if (display == nullptr) {
				std::this_thread::sleep_for(std::chrono::milliseconds(20));
			}
		}
	}
	~XClient() {
		if (display != nullptr) {
			XCloseDisplay(display);
		}
	}
	XClient(const XClient&) = delete;
	XClient& operator=(const XClient&) = delete;

	/// A BUTTON PRESS DELIVERED TO `window`, as a click anywhere in it.
	void click(uint64_t window) const {
		XEvent e {};
		e.xbutton.type = ButtonPress;
		e.xbutton.display = display;
		e.xbutton.window = static_cast<Window>(window);
		e.xbutton.root = DefaultRootWindow(display);
		e.xbutton.x = 10;
		e.xbutton.y = 10;
		e.xbutton.button = Button1;
		e.xbutton.same_screen = 1;
		XSendEvent(display, static_cast<Window>(window), 0, ButtonPressMask, &e);
		XSync(display, 0);
	}
	/// ESCAPE PRESSED IN `window`.
	void escape(uint64_t window) const {
		XEvent e {};
		e.xkey.type = KeyPress;
		e.xkey.display = display;
		e.xkey.window = static_cast<Window>(window);
		e.xkey.root = DefaultRootWindow(display);
		e.xkey.keycode = XKeysymToKeycode(display, XK_Escape);
		e.xkey.same_screen = 1;
		XSendEvent(display, static_cast<Window>(window), 0, KeyPressMask, &e);
		XSync(display, 0);
	}
};

#define REQUIRE_DISPLAY(x) \
	if ((x).display == nullptr && std::getenv("DISPLAY") != nullptr) { \
		FAIL("a display is named and does not answer"); \
	} \
	if ((x).display == nullptr) { \
		MESSAGE("no display: the editor cases run under the private display (clap-guest-display)"); \
		return; \
	}

/// A CHAIN WITH THE PLUGIN, the outer host's roads in place, and the pump a DAW's loop would be: every descriptor the plugin and our frame registered, offered to the host.
struct EditorRig {
#if defined(__linux__)
	// A TOLERANT HANDLER HIDES WHAT USED TO DIE LOUDLY: the plain frame answers X errors while it stands (plugin_frame.cpp), so every case with a rig is strict by reading the count: no X error was ignored while
	// the rig lived. The rigs of OUTSIDE plugins whose toolkit makes a harmless refused request on a display with no window manager (a JUCE editor's BadAtom) install their own handler first (ToleratesBadAtom, in
	// their cases), which the frame never replaces, so the frame sees none of it and the count they are held to is the same zero.
	uint64_t xErrorsAtStart = hosting::plainFrameXErrorsSeen();
#endif
	OuterRoads outer;
	rack::InnerChain chain { rack::kRackAxes };
	size_t lane = 0;
	DeviceInstanceId id = kNoInstance;
	const clap_plugin* plugin = nullptr;
	void* storage = nullptr;

	/// The plugin in the Plugin device, or (`declaredId` given) as the device made from its own declaration.
	explicit EditorRig(const std::string& path = kProbePath, const char* declaredId = nullptr) {
		setGuestPath(path);
		chain.prepare(kRate, 4096);
		chain.adopt(kPluginCatalogue);
		chain.bridge()->setOuterTimerHooks(outer.hooks());
		if (declaredId != nullptr) {
			feathers::fx::plugin::declared::forgetAllForTest();
			std::vector<uint8_t> body;
			const std::string tag = feathers::fx::plugin::declared::arrivalFor(declaredId, declaredId, path.c_str(), &body);
			REQUIRE_FALSE(tag.empty());
			id = chain.bridge()->addDeviceWithBody(tag.c_str(), body.data(), body.size());
			REQUIRE(id != kNoInstance);
			chain.bridge()->drain();
			lane = chain.engine().slotOf(id);
			REQUIRE(lane != rack::RackEngine::kNoSlot);
		}
		else {
			lane = seatPlugin(chain);
		}
		id = idIn(chain, lane);
		plugin = rawIn(chain, lane);
		storage = storageIn(chain, lane);
	}
#if defined(__linux__)
	~EditorRig() {
		fx::plugin::closeEditor(storage); // its window goes while the rig still stands, so what closing it provokes is counted too
		CHECK(hosting::plainFrameXErrorsSeen() == xErrorsAtStart);
	}
	EditorRig(const EditorRig&) = delete;
	EditorRig& operator=(const EditorRig&) = delete;
#endif
	void pump() {
		for (int round = 0; round < 3; ++round) {
			const auto fds = outer.fds; // the list may grow while it is served
			for (const auto& [fd, flags] : fds) {
				(void)chain.bridge()->onOuterFd(fd, flags);
			}
		}
	}
	[[nodiscard]] const hosting::PluginFrame* frame() const { return fx::plugin::frameForTest(storage); }
	/// THE PIXEL OF THE FRAME `want`s, tried for a moment: the plugin paints on a connection of its own, and the server answers in its own time.
	[[nodiscard]] bool pixelBecomes(int x, int y, uint32_t want) {
		for (int i = 0; i < 200; ++i) {
			pump();
			uint32_t got = 0;
			if (frame() != nullptr && frame()->pixelAt(x, y, &got) && got == want) {
				return true;
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
		}
		return false;
	}
};

} // namespace

TEST_CASE("the probe's colour appears inside our frame at the expected rectangle, at both scales") {
	XClient x;
	REQUIRE_DISPLAY(x);
	for (const double scale : { 1.0, 1.75 }) {
		CAPTURE(scale);
		EditorRig rig;
		REQUIRE(fx::plugin::editorInfo(rig.storage).available);
		REQUIRE(fx::plugin::openEditor(rig.storage, 0, scale));
		REQUIRE(rig.frame() != nullptr);
		// THE SIZE THE PLUGIN REPORTED (its declared size at the scale it was given) plus our margin all round.
		const uint32_t w = static_cast<uint32_t>(probe::kGuiWidth * scale + 0.5);
		const uint32_t h = static_cast<uint32_t>(probe::kGuiHeight * scale + 0.5);
		const hosting::PluginFrame::Rect r = rig.frame()->contentRect();
		const int m = rig.frame()->margin();
		CHECK(r.x == m);
		CHECK(r.y == m);
		CHECK(r.width == static_cast<int>(w));
		CHECK(r.height == static_cast<int>(h));
		CHECK(m == static_cast<int>(std::ceil(6.0 * scale)));
		const probe::Report rep = reportOf(rig.plugin);
		CHECK(rep.guiCreates == 1);
		CHECK(rep.guiScale == scale);
		CHECK(rep.guiWidth == w);
		CHECK(rep.guiHeight == h);
		CHECK(rep.guiParent == rig.frame()->contentWindow());
		CHECK(rep.guiShown);
		// THE PROBE'S COLOUR FILLS THE RECTANGLE: at its corners and its middle; our margin, outside it, is not that colour.
		CHECK(rig.pixelBecomes(r.x, r.y, probe::kGuiColor));
		CHECK(rig.pixelBecomes(r.x + r.width - 1, r.y + r.height - 1, probe::kGuiColor));
		CHECK(rig.pixelBecomes(r.x + r.width / 2, r.y + r.height / 2, probe::kGuiColor));
		uint32_t outside = 0;
		REQUIRE(rig.frame()->pixelAt(m / 2 + 1, r.y + r.height / 2, &outside));
		CHECK(outside != probe::kGuiColor);
		fx::plugin::closeEditor(rig.storage);
	}
}

namespace {
/// WHETHER A TOP-LEVEL WINDOW OF THIS ID STILL EXISTS on the display (the root's children): the frame's window, asked by someone with a connection of their own.
bool topLevelExists(Display* display, uint64_t window) {
	Window root = 0;
	Window parent = 0;
	Window* children = nullptr;
	unsigned count = 0;
	if (XQueryTree(display, DefaultRootWindow(display), &root, &parent, &children, &count) == 0) {
		return false;
	}
	bool found = false;
	for (unsigned i = 0; i < count; ++i) {
		found = found || static_cast<uint64_t>(children[i]) == window;
	}
	if (children != nullptr) {
		XFree(children);
	}
	return found;
}
} // namespace

TEST_CASE("the editor opens, closes and reopens cleanly, and removing the device with it open leaves nothing standing") {
	XClient x;
	REQUIRE_DISPLAY(x);
	const clap_plugin* reader = nullptr;
	std::string error;
	std::unique_ptr<hosting::ClapGuest> guest = hosting::ClapGuest::open(kProbePath, {}, {}, error);
	REQUIRE(guest != nullptr);
	reader = guest->raw();
	const auto& ext = probeExt(reader);
	const uint32_t violationsBefore = ext.guiOrderViolations();
	const uint32_t destroyedBefore = ext.guiDestroyedTotal();
	{
		EditorRig rig;
		// OPEN, CLOSE, REOPEN: each open is one editor, each close is one destroy, with the plugin still active.
		REQUIRE(fx::plugin::openEditor(rig.storage, 0, 1.0));
		CHECK(fx::plugin::editorInfo(rig.storage).open);
		CHECK(reportOf(rig.plugin).guiCreates == 1);
		fx::plugin::closeEditor(rig.storage);
		CHECK_FALSE(fx::plugin::editorInfo(rig.storage).open);
		CHECK(rig.frame() == nullptr);
		CHECK(reportOf(rig.plugin).guiDestroys == 1);
		CHECK(fx::plugin::openEditor(rig.storage, 0, 1.0));
		CHECK(reportOf(rig.plugin).guiCreates == 2);
		CHECK(rig.pixelBecomes(rig.frame()->contentRect().x, rig.frame()->contentRect().y, probe::kGuiColor));
		// A SECOND OPEN OF AN OPEN EDITOR IS THE SAME EDITOR.
		CHECK(fx::plugin::openEditor(rig.storage, 0, 1.0));
		CHECK(reportOf(rig.plugin).guiCreates == 2);
		// AND NOW THE DEVICE GOES, with the editor open: removed from the chain, the chain let go.
		const uint64_t window = rig.frame()->windowId();
		REQUIRE_FALSE(rig.outer.fds.empty());
		rig.chain.bridge()->removeDevice(rig.id);
		rig.chain.bridge()->drain();
		runBlock(rig.chain);
		runBlock(rig.chain);
		// THE EDITOR WENT WITH THE DEVICE, NOT WITH THE CHAIN: its window is gone and everything registered for it was given back while the chain still lives
		// (the case below asks the same of more beats; these are the checks that used to be `fdsGone.size() >= 0`, which no state could fail).
		CHECK_FALSE(topLevelExists(x.display, window));
		CHECK(ext.guiDestroyedTotal() == destroyedBefore + 2);
		CHECK(rig.outer.fdsGone.size() == rig.outer.fds.size());
		CHECK(rig.outer.timersGone.size() == rig.outer.timers.size());
	}
	// EVERYTHING WE REGISTERED WITH THE OUTER HOST HAS BEEN GIVEN BACK, and the editors were destroyed in order: while their plugin was active, none left over.
	CHECK(ext.guiDestroyedTotal() == destroyedBefore + 2);
	CHECK(ext.guiOrderViolations() == violationsBefore);
}


TEST_CASE("removing the device with its editor open closes the editor and gives back everything it registered while the chain lives") {
	XClient x;
	REQUIRE_DISPLAY(x);
	EditorRig rig;
	const probe::Extension& ext = probeExt(rig.plugin); // the probe's static table: valid after the instance is gone
	const uint32_t destroyedBefore = ext.guiDestroyedTotal();
	const uint32_t violationsBefore = ext.guiOrderViolations();
	REQUIRE(fx::plugin::openEditor(rig.storage, 0, 1.0));
	REQUIRE(rig.frame() != nullptr);
	const uint64_t window = rig.frame()->windowId();
	CHECK(topLevelExists(x.display, window));
	REQUIRE_FALSE(rig.outer.fds.empty()); // the frame's connection, and what the plugin's own editor registered

	// THE DEVICE GOES, the chain lives on: one drain and a few blocks and drains, the host's ordinary beat after an edit.
	rig.chain.bridge()->removeDevice(rig.id);
	for (int i = 0; i < 4; ++i) {
		rig.chain.bridge()->drain();
		runBlock(rig.chain);
	}
	for (int i = 0; i < 4; ++i) {
		rig.chain.bridge()->drain();
	}
	// THE USER IS NEVER LEFT WITH A WINDOW FOR A DEVICE THAT IS GONE: the editor was destroyed, the frame window with it, and the connection and every timer given back to the outer host.
	CHECK(ext.guiDestroyedTotal() == destroyedBefore + 1);
	CHECK_FALSE(topLevelExists(x.display, window));
	CHECK(rig.outer.fdsGone.size() == rig.outer.fds.size());
	CHECK(rig.outer.timersGone.size() == rig.outer.timers.size());
	CHECK(ext.guiOrderViolations() == violationsBefore); // the plugin's editor went before the plugin was deactivated
}

TEST_CASE("removing the device with a timer registered and no editor open gives the timer back while the chain lives") {
	EditorRig rig;
	const uint32_t id = probeExt(rig.plugin).registerTimer(rig.plugin, 25);
	REQUIRE(id != 0);
	REQUIRE(rig.outer.timers.size() == 1);
	REQUIRE(rig.outer.timersGone.empty());
	rig.chain.bridge()->removeDevice(rig.id);
	rig.chain.bridge()->drain();
	runBlock(rig.chain);
	CHECK(rig.outer.timersGone.size() == 1);
	CHECK(rig.outer.timersGone[0] == rig.outer.timers[0].first);
}

TEST_CASE("replacing the device's body with another plugin id while its editor is open closes the editor") {
	XClient x;
	REQUIRE_DISPLAY(x);
	EditorRig rig;
	const probe::Extension& ext = probeExt(rig.plugin);
	const uint32_t destroyedBefore = ext.guiDestroyedTotal();
	REQUIRE(fx::plugin::openEditor(rig.storage, 0, 1.0));
	const uint64_t window = rig.frame()->windowId();
	const size_t fdsBefore = rig.outer.fds.size();
	REQUIRE(fdsBefore > 0);
	// THE BODY NOW NAMES A PLUGIN NO FILE OFFERS: the instance drops its plugin (editor first) and becomes the placeholder.
	fx::plugin::Body other;
	other.format = fx::plugin::kFormatClap;
	other.id = "test.feathers.nobody.has.this";
	std::vector<uint8_t> otherBytes;
	REQUIRE(fx::plugin::encodeBody(other, &otherBytes));
	REQUIRE(fx::plugin::kBodyOps.loadState(rig.storage, otherBytes.data(), otherBytes.size()));
	CHECK_FALSE(fx::plugin::editorInfo(rig.storage).open);
	CHECK_FALSE(topLevelExists(x.display, window));
	CHECK(ext.guiDestroyedTotal() == destroyedBefore + 1);
	CHECK(rig.outer.fdsGone.size() == fdsBefore);
}

TEST_CASE("turning third-party hosting off leaves an open editor alone and removing the device then closes it") {
	XClient x;
	REQUIRE_DISPLAY(x);
	EditorRig rig;
	const probe::Extension& ext = probeExt(rig.plugin);
	const uint32_t destroyedBefore = ext.guiDestroyedTotal();
	REQUIRE(fx::plugin::openEditor(rig.storage, 0, 1.0));
	// THE SWITCH STOPS OFFERING; a plugin already loaded stays loaded (the settings line says so), its open editor with it.
	hosting::setHostingEnabled(false);
	CHECK(fx::plugin::editorInfo(rig.storage).open);
	CHECK(fx::plugin::statusForTest(rig.storage).active);
	CHECK(ext.guiDestroyedTotal() == destroyedBefore);
	hosting::setHostingEnabled(true);
	rig.chain.bridge()->removeDevice(rig.id);
	CHECK(ext.guiDestroyedTotal() == destroyedBefore + 1);
}

TEST_CASE("undoing a removal rebuilds the device from its body: a new instance, active, with its editor closed") {
	XClient x;
	REQUIRE_DISPLAY(x);
	EditorRig rig;
	const probe::Extension& ext = probeExt(rig.plugin);
	const uint32_t destroyedBefore = ext.guiDestroyedTotal();
	setProbeCounter(rig.plugin, 4242);
	REQUIRE(fx::plugin::openEditor(rig.storage, 0, 1.0));
	const rack::RackPatch before = rig.chain.bridge()->patch(); // what the undo step holds
	rig.chain.bridge()->removeDevice(rig.id);
	CHECK(ext.guiDestroyedTotal() == destroyedBefore + 1);
	(void)rig.chain.bridge()->loadPatch(before); // the undo: the device comes back under its id from the saved body
	rig.chain.bridge()->drain();
	runBlock(rig.chain);
	const size_t lane = 0;
	void* storage = storageIn(rig.chain, lane);
	REQUIRE(storage != nullptr);
	CHECK(fx::plugin::statusForTest(storage).active);
	CHECK_FALSE(fx::plugin::editorInfo(storage).open);
	CHECK(reportOf(rawIn(rig.chain, lane)).counter == 4242); // its state came back with it
	CHECK(storage != rig.storage); // not the old instance (which is gone)
}

TEST_CASE("a click in the plugin's editor is the touched parameter and the frame glows exactly while an assign runs") {
	XClient x;
	REQUIRE_DISPLAY(x);
	EditorRig rig;
	REQUIRE(fx::plugin::openEditor(rig.storage, 0, 1.0));
	const hosting::PluginFrame* frame = rig.frame();
	REQUIRE(frame != nullptr);
	const int m = frame->margin();
	const hosting::PluginFrame::Rect r = frame->contentRect();
	REQUIRE(rig.pixelBecomes(r.x, r.y, probe::kGuiColor));
	const auto marginPixel = [&](uint32_t* rgb) { return frame->pixelAt(m / 2 + 1, r.y + r.height / 2, rgb); };
	constexpr uint32_t kQuietRgb = 0x20232e;
	constexpr uint32_t kGlowRgb = 0x7C86E8; // the device's default assign colour (the card sets the host's own)
	uint32_t pixel = 0;

	// QUIET: no assign, no glow.
	CHECK_FALSE(frame->glow());
	REQUIRE(marginPixel(&pixel));
	CHECK(pixel == kQuietRgb);
	// A CLICK: the plugin touches its stepped Mode.
	x.click(probeExt(rig.plugin).guiWindow(rig.plugin));
	rig.pump();
	runBlock(rig.chain);
	service(rig.chain, rig.lane);
	CHECK(fx::plugin::faceInfo(rig.storage).lastTouched == probe::kModeParamId);
	CHECK(fx::plugin::controlOf(rig.storage, probe::kModeParamId) == -1); // a click takes no control
	CHECK(reportOf(rig.plugin).guiClicks == 1);

	// AN ASSIGN RUNS: the margin is the glow's colour.
	std::shared_ptr<void> assign = fx::plugin::holdAssign(rig.storage);
	CHECK(frame->glow());
	REQUIRE(marginPixel(&pixel));
	CHECK(pixel == kGlowRgb);

	// AND IT ENDS, the glow with it.
	assign.reset();
	CHECK_FALSE(frame->glow());
	REQUIRE(marginPixel(&pixel));
	CHECK(pixel == kQuietRgb);
}



TEST_CASE("the plugin frame is transient for the host's top-level window and not for the child it was opened over") {
	XClient x;
	REQUIRE_DISPLAY(x);
	const Window root = DefaultRootWindow(x.display);
	// A HOST AS A MANAGER LEAVES IT: the manager's frame, the host's top-level in it (marked WM_STATE), a child, and the editor's window in that.
	const Window decoration = XCreateSimpleWindow(x.display, root, 0, 0, 600, 400, 0, 0, 0);
	const Window top = XCreateSimpleWindow(x.display, decoration, 0, 0, 600, 400, 0, 0, 0);
	const Window holder = XCreateSimpleWindow(x.display, top, 0, 0, 500, 300, 0, 0, 0);
	const Window editor = XCreateSimpleWindow(x.display, holder, 0, 0, 500, 300, 0, 0, 0);
	const Atom managed = XInternAtom(x.display, "WM_STATE", 0);
	const long state[2] = { 1, 0 };
	XChangeProperty(x.display, top, managed, managed, 32, PropModeReplace, reinterpret_cast<const unsigned char*>(state), 2);
	XSync(x.display, 0);
	EditorRig rig;
	const auto transientOf = [&](Window over) -> Window {
		REQUIRE(fx::plugin::openEditor(rig.storage, static_cast<uint64_t>(over), 1.0));
		Window named = 0;
		(void)XGetTransientForHint(x.display, static_cast<Window>(rig.frame()->windowId()), &named);
		fx::plugin::closeEditor(rig.storage);
		return named;
	};
	CHECK(transientOf(editor) == top);
	CHECK(transientOf(top) == top);
	// NO MANAGER'S MARK ANYWHERE: the window just under the root.
	XDeleteProperty(x.display, top, managed);
	XSync(x.display, 0);
	CHECK(transientOf(editor) == decoration);
	XDestroyWindow(x.display, decoration);
}

TEST_CASE("param-mod-display: with the editor open and no card anywhere, a route edited on the bridge reaches the editor on the device's own timer") {
	XClient x;
	REQUIRE_DISPLAY(x);
	EditorRig rig;
	// THE GAIN TAKES CONTROL 0, as a route about to be made on it does.
	REQUIRE(fx::plugin::acquireControl(rig.storage, probe::kGainParamId) == 0);
	service(rig.chain, rig.lane);
	const DeviceInstanceId one = rig.chain.bridge()->addDevice(kConstDesc.traits.tag);
	REQUIRE(one != kNoInstance);
	rig.chain.bridge()->drain();
	REQUIRE(fx::plugin::openEditor(rig.storage, 0, 1.0));
	const size_t timersBefore = rig.outer.timers.size();
	REQUIRE(timersBefore >= 1); // the device's display timer, registered with the outer host while the editor is open
	const probe::ModRead before = modReadOf(rig.plugin, probe::kGainParamId);
	CHECK(before.flags == 0u); // nothing stands on the control yet
	CHECK(before.reachHi == 0.0);

	// A ROUTE EDITED ON THE BRIDGE, and nothing else: no card, no publish, no service beat. Only the outer host's timers fire.
	rig.chain.bridge()->setRouteAmount(backplane::Source::output(one, 0), backplane::Destination::control(rig.id, kBank0), 0.25f);
	CHECK(modReadOf(rig.plugin, probe::kGainParamId).reachHi == 0.0); // not yet: nothing has published
	for (const auto& [outerId, period] : rig.outer.timers) {
		(void)period;
		(void)rig.chain.bridge()->onOuterTimer(outerId);
	}
	const probe::ModRead after = modReadOf(rig.plugin, probe::kGainParamId);
	CHECK(after.flags == (kMapped | kModulated));
	CHECK(after.reachLo == 0.0);
	CHECK(after.reachHi == doctest::Approx(0.25 * (probe::kGainMax - probe::kGainMin)));
	CHECK(after.generation > before.generation);

	// CLOSED: the timer is given back; and nothing else of ours stays registered.
	const uint32_t displayTimer = rig.outer.timers.back().first;
	fx::plugin::closeEditor(rig.storage);
	CHECK(std::count(rig.outer.timersGone.begin(), rig.outer.timersGone.end(), displayTimer) == 1);

}

TEST_CASE("param-mod-display: the editor's publish timer is given back when the chain holding the device is torn down with the editor open") {
	XClient x;
	REQUIRE_DISPLAY(x);
	OuterRoads outer; // outlives the chain, so what it was told as the chain went can be read after
	uint32_t timer = 0;
	{
		setGuestPath(kProbePath);
		rack::InnerChain chain { rack::kRackAxes };
		chain.prepare(kRate, 4096);
		chain.adopt(kPluginCatalogue);
		chain.bridge()->setOuterTimerHooks(outer.hooks());
		const size_t lane = seatPlugin(chain);
		void* storage = storageIn(chain, lane);
		const size_t before = outer.timers.size();
		REQUIRE(fx::plugin::openEditor(storage, 0, 1.0));
		REQUIRE(outer.timers.size() == before + 1);
		timer = outer.timers.back().first;
		CHECK(std::count(outer.timersGone.begin(), outer.timersGone.end(), timer) == 0);
	}
	CHECK(std::count(outer.timersGone.begin(), outer.timersGone.end(), timer) == 1);
}

TEST_CASE("removing the outer container closes the editor of a plugin two containers down on that visit") {
	XClient x;
	REQUIRE_DISPLAY(x);
	for (const bool parallelInside : { false, true }) {
		CAPTURE(parallelInside);
		NestedRig rig(parallelInside);
		REQUIRE(fx::plugin::openEditor(rig.storage, 0, 1.0));
		REQUIRE(fx::plugin::editorInfo(rig.storage).open);
		REQUIRE(rig.outer.fds.size() >= 1); // the frame's own descriptor reached the host
		REQUIRE(rig.outer.fdsGone.empty());
		// NO BLOCK RUNS, so the instance is not yet freed: what closes the editor is the roads being taken back.
		rig.chain.bridge()->removeDevice(rig.first);
		(void)rig.chain.bridge()->service();
		CHECK_FALSE(fx::plugin::editorInfo(rig.storage).open);
		CHECK(rig.outer.fdsGone.size() == rig.outer.fds.size());
	}
}

TEST_CASE("removing the chain that holds a plugin's rack closes the plugin's editor at once and gives back its descriptor") {
	XClient x;
	REQUIRE_DISPLAY(x);
	NestedRig rig(true);
	auto* parallel = static_cast<rack::parallel::Rack*>(rig.middle->containerSurfaceOf(rig.second));
	REQUIRE(parallel != nullptr);
	REQUIRE(fx::plugin::openEditor(rig.storage, 0, 1.0));
	REQUIRE(rig.outer.fds.size() >= 1); // the frame's, and the editor's own
	REQUIRE(rig.outer.fdsGone.empty());
	REQUIRE(parallel->removeChain(0));
	CHECK_FALSE(fx::plugin::editorInfo(rig.storage).open);
	CHECK(rig.outer.fdsGone.size() == rig.outer.fds.size()); // every one given back
}

TEST_CASE("Escape in the frame ends the glow, and a request from the plugin to resize its editor resizes the frame") {
	XClient x;
	REQUIRE_DISPLAY(x);
	EditorRig rig;
	REQUIRE(fx::plugin::openEditor(rig.storage, 0, 1.0));
	const hosting::PluginFrame* frame = rig.frame();
	REQUIRE(frame != nullptr);
	const std::shared_ptr<void> assign = fx::plugin::holdAssign(rig.storage);
	CHECK(frame->glow());
	x.escape(frame->windowId());
	rig.pump();
	fx::plugin::kAudioOps.service(rig.storage); // the beat pumps the frame, as the host's loop would
	CHECK(fx::plugin::faceInfo(rig.storage).escapes == 1u); // the card ends the editor's assign on this
	CHECK_FALSE(frame->glow());

	REQUIRE(probeExt(rig.plugin).guiRequestResize(rig.plugin, 400, 300));
	const hosting::PluginFrame::Rect r = frame->contentRect();
	CHECK(r.width == 400);
	CHECK(r.height == 300);
	const probe::Report rep = reportOf(rig.plugin);
	CHECK(rep.guiWidth == 400);
	CHECK(rep.guiHeight == 300);
	CHECK(rig.pixelBecomes(r.x + 399, r.y + 299, probe::kGuiColor));
}


// A PICTURE OF THE FRAMED EDITOR, when FEATHERS_PLUGIN_SHOT_DIR names a directory: the probe's editor in our frame, quiet and armed, at both scales (the X server's own
// capture of the frame window, so it shows what a screen shows). Not an assertion: the venue for LOOKING.
TEST_CASE("The framed editor is photographed at scale 1 and 1.75 when asked") {
	const char* dir = std::getenv("FEATHERS_PLUGIN_SHOT_DIR");
	XClient x;
	if (dir == nullptr || x.display == nullptr) {
		return;
	}
	for (const double scale : { 1.0, 1.75 }) {
		EditorRig rig;
		REQUIRE(fx::plugin::openEditor(rig.storage, 0, scale));
		const hosting::PluginFrame::Rect r = rig.frame()->contentRect();
		REQUIRE(rig.pixelBecomes(r.x, r.y, probe::kGuiColor));
		for (const bool armed : { false, true }) {
			const std::shared_ptr<void> assign = armed ? fx::plugin::holdAssign(rig.storage) : nullptr;
			rig.pump();
			XSync(x.display, 0);
			char path[512];
			std::snprintf(path, sizeof(path), "%s/plugin-frame-%s-%.2f.png", dir, armed ? "armed" : "quiet", scale);
			char command[1024];
			std::snprintf(command, sizeof(command), "import -window 0x%lx '%s'", static_cast<unsigned long>(rig.frame()->windowId()), path);
			MESSAGE(command << " -> " << std::system(command));
		}
		fx::plugin::closeEditor(rig.storage);
	}
}
//================================================================================================//
// PARAM-MOD-DISPLAY END TO END: a real plugin's own editor reads what we publish, and its dial picks //
//================================================================================================//

namespace {

/// A REAL GUEST BUILT WITH THE DRAFT EXTENSION'S GUEST SIDE, named by the environment (a local build: these cases stand aside without it). Its
/// parameter ids are its framework's: the 31-bit hash of the parameter's string id. Its dial's centre is in the editor's own pixels at scale 1.
struct ModDisplayGuest {
	const char* pathVariable;
	const char* shot;
	const char* bindParam;
	const char* otherParam;
	double dialX;
	double dialY;
	uint32_t width;
	uint32_t height;
};
constexpr ModDisplayGuest kModDisplayGuests[] = {
	{ "FEATHERS_MODDISPLAY_GUEST_A", "demo", "rate", "depth", 90.0, 130.0, 560, 320 }, // examples/guest-demo unless the variable names another
	{ "FEATHERS_MODDISPLAY_GUEST_B", "b", "release", "attack", 211.5, 340.0, 500, 600 },
};

uint32_t frameworkParamHash(const char* id) {
	uint32_t h = 0;
	for (const char* c = id; *c != 0; ++c) {
		h = h * 31u + static_cast<uint8_t>(*c);
	}
	return h & ~(1u << 31);
}

/// WHAT THE GUEST'S DIAL READ, from a log (`read id=.. flags=.. lo=.. hi=.. control=..`: our watch's for the demo, a third party's guest's own): the last
/// line for `id` in the file, or false.
struct GuestRead {
	uint32_t flags = 0;
	double lo = 0.0;
	double hi = 0.0;
	int control = -2;
	/// The base and the live offset, where the log has them (the demo's).
	double base = 0.0;
	double live = 0.0;
};
bool lastReadOf(const std::string& log, uint32_t id, GuestRead* out) {
	std::ifstream in(log);
	std::string line;
	bool found = false;
	const std::string key = "read id=" + std::to_string(id) + " ";
	while (std::getline(in, line)) {
		if (line.rfind(key, 0) != 0) {
			continue;
		}
		GuestRead r;
		if (std::sscanf(line.c_str() + key.size(), "flags=%u lo=%lf hi=%lf control=%d base=%lf live=%lf", &r.flags, &r.lo, &r.hi, &r.control, &r.base, &r.live) >= 4) {
			*out = r;
			found = true;
		}
	}
	return found;
}
/// WHAT THE DEMO'S EDITOR IS ANSWERED, watched on our side and appended to `log` as `lastReadOf` reads it: a record when it differs from the last one that
/// parameter was given, and each press we take. Set before the editor opens.
void watchGuest(void* storage, const std::string& log) {
	auto last = std::make_shared<std::map<uint32_t, std::string>>();
	const auto append = [log](const std::string& line) { std::ofstream(log, std::ios::app) << line << '\n'; };
	fx::plugin::EditorWatch watch;
	watch.read = [last, append](uint32_t id, const optin_param_mod_display& d) {
		char line[224];
		std::snprintf(line, sizeof(line), "read id=%u flags=%u lo=%.9g hi=%.9g control=%d base=%.9g live=%.9g", id, d.flags, d.reach_lo, d.reach_hi,
		              d.host_control, d.base, d.live_offset);
		if ((*last)[id] != line) {
			(*last)[id] = line;
			append(line);
		}
	};
	watch.taken = [append](uint32_t id) { append("click id=" + std::to_string(id) + " taken=true"); };
	fx::plugin::watchEditorForTest(storage, std::move(watch));
}
bool logHas(const std::string& log, const std::string& text) {
	std::ifstream in(log);
	std::string line;
	while (std::getline(in, line)) {
		if (line == text) {
			return true;
		}
	}
	return false;
}

/// THE GUEST'S OWN WINDOW: the one child of our frame's content window.
Window guestWindowIn(Display* d, uint64_t content) {
	Window root = 0;
	Window parent = 0;
	Window* children = nullptr;
	unsigned int n = 0;
	Window found = 0;
	if (XQueryTree(d, static_cast<Window>(content), &root, &parent, &children, &n) != 0 && n > 0) {
		found = children[n - 1];
	}
	if (children != nullptr) {
		XFree(children);
	}
	return found;
}

/// A POINTER MOVED TO (x, y) IN `w`, THEN A LEFT PRESS AND RELEASE THERE, as a hand's click.
void clickAt(Display* d, Window w, int x, int y) {
	XEvent e {};
	e.xmotion.type = MotionNotify;
	e.xmotion.display = d;
	e.xmotion.window = w;
	e.xmotion.root = DefaultRootWindow(d);
	e.xmotion.x = x;
	e.xmotion.y = y;
	e.xmotion.same_screen = 1;
	XSendEvent(d, w, 0, PointerMotionMask, &e);
	XSync(d, 0);
	std::this_thread::sleep_for(std::chrono::milliseconds(50));
	XEvent b {};
	b.xbutton.type = ButtonPress;
	b.xbutton.display = d;
	b.xbutton.window = w;
	b.xbutton.root = DefaultRootWindow(d);
	b.xbutton.x = x;
	b.xbutton.y = y;
	b.xbutton.button = Button1;
	b.xbutton.same_screen = 1;
	XSendEvent(d, w, 0, ButtonPressMask, &b);
	XSync(d, 0);
	std::this_thread::sleep_for(std::chrono::milliseconds(30));
	b.xbutton.type = ButtonRelease;
	XSendEvent(d, w, 0, ButtonReleaseMask, &b);
	XSync(d, 0);
}

std::string sha256Of(const std::string& path) {
	const std::string command = "sha256sum '" + path + "'";
	std::string out;
	if (FILE* p = popen(command.c_str(), "r"); p != nullptr) {
		char buf[128] = {};
		if (std::fgets(buf, sizeof(buf), p) != nullptr) {
			out = std::string(buf).substr(0, 64);
		}
		pclose(p);
	}
	return out;
}

} // namespace

TEST_CASE("param-mod-display end to end: a real guest's editor reads our reach and assign state, and a click on its dial while assigning picks that parameter") {
	XClient x;
	REQUIRE_DISPLAY(x);
	const char* shots = std::getenv("FEATHERS_PLUGIN_SHOT_DIR");
	const char* logEnv = std::getenv("TRACT_HOST_MOD_LOG");
	int ran = 0;
	const std::string demoLog = (std::filesystem::temp_directory_path() / ("feathers-guest-demo-" + std::to_string(::getpid()) + ".log")).string();
	for (const ModDisplayGuest& g : kModDisplayGuests) {
		const char* named = std::getenv(g.pathVariable);
		const bool demo = named == nullptr && std::strcmp(g.shot, "demo") == 0;
		const char* path = demo ? kDemoGuest : named;
		if (path == nullptr || (!demo && logEnv == nullptr)) {
			MESSAGE("SKIPPED ", g.pathVariable, ": set it to a guest built with the guest side, and TRACT_HOST_MOD_LOG to its log");
			continue;
		}
		const std::string log = demo ? demoLog : std::string(logEnv);
		const uint32_t bindId = frameworkParamHash(g.bindParam);
		const uint32_t otherId = frameworkParamHash(g.otherParam);
		// THE DEMO RUNS TWICE: in the Plugin device, and as the device made from its own declaration (level 3), whose controls are the routes' destinations.
		for (const auto& [scale, declared] : { std::pair { 1.0, false }, { 1.75, false }, { 1.0, true }, { 1.75, true } }) {
			if (declared && !demo) {
				continue;
			}
			CAPTURE(g.pathVariable);
			CAPTURE(scale);
			CAPTURE(declared);
			++ran;
			EditorRig rig(path, declared ? "com.example.guest-demo" : nullptr);
			REQUIRE_MESSAGE(fx::plugin::statusForTest(rig.storage).active, fx::plugin::statusForTest(rig.storage).error);
			const DeviceInstanceId one = rig.chain.bridge()->addDevice(kConstDesc.traits.tag);
			REQUIRE(one != kNoInstance);
			rig.chain.bridge()->drain();
			std::ofstream(log, std::ios::trunc).close();
			if (demo) {
				watchGuest(rig.storage, log);
			}

			REQUIRE(fx::plugin::openEditor(rig.storage, 0, scale));
			auto* hosted = const_cast<hosting::HostedPlugin*>(fx::plugin::hostedForTest(rig.storage));
			if (scale != 1.0 && hosted->guiCanResize()) {
				uint32_t w = static_cast<uint32_t>(g.width * scale + 0.5);
				uint32_t h = static_cast<uint32_t>(g.height * scale + 0.5);
				REQUIRE(hosted->guiSetSize(&w, &h));
				const_cast<hosting::PluginFrame*>(rig.frame())->setContentSize(w, h);
			}
			const Window guest = guestWindowIn(x.display, rig.frame()->contentWindow());
			REQUIRE(guest != 0);
			// WAIT FOR THE GUEST'S DIALS TO READ A RECORD THAT SATISFIES `want` (they read once a frame), pumping our side as a host's loop would.
			const auto waitRead = [&](uint32_t id, const auto& want) {
				GuestRead r;
				for (int i = 0; i < 300; ++i) {
					rig.pump();
					service(rig.chain, rig.lane);
					if (lastReadOf(log, id, &r) && want(r)) {
						return r;
					}
					std::this_thread::sleep_for(std::chrono::milliseconds(10));
				}
				return r;
			};
			std::map<std::string, std::string> hashes;
			const auto shoot = [&](const char* state) {
				if (shots == nullptr) {
					return;
				}
				std::this_thread::sleep_for(std::chrono::milliseconds(150)); // two of the guest's frames after the read
				// THE GUEST'S OWN WINDOW, not our frame (whose margin glows while armed), so two states differ only by what the guest drew.
				char windowHex[32];
				std::snprintf(windowHex, sizeof(windowHex), "%lx", static_cast<unsigned long>(guest));
				char file[512];
				std::snprintf(file, sizeof(file), "%s/moddisplay-%s%s-%s-%.2f.png", shots, g.shot, declared ? "-declared" : "", state, scale);
				const std::string cmd = std::string("import -window 0x") + windowHex + " '" + file + "'";
				CHECK(std::system(cmd.c_str()) == 0);
				// THE SAME STATE PHOTOGRAPHED TWICE IS THE SAME FRAME: the venue is awake and nothing in it moves.
				const std::string again = std::string(file) + ".again.png";
				std::this_thread::sleep_for(std::chrono::milliseconds(100));
				CHECK(std::system((std::string("import -window 0x") + windowHex + " '" + again + "'").c_str()) == 0);
				hashes[state] = sha256Of(file);
				CHECK(hashes[state].size() == 64);
				CHECK(sha256Of(again) == hashes[state]);
				std::remove(again.c_str());
				MESSAGE(file, " sha256 ", hashes[state]);
			};

			// AT REST: the guest's dial read a quiet record (nothing maps it, no one is assigning).
			GuestRead r = waitRead(bindId, [](const GuestRead&) { return true; });
			CHECK(r.flags == 0u);
			CHECK(r.control == -1);
			CHECK(r.hi == 0.0);
			shoot("rest");

			// ASSIGNING: every dial says so, and the ones nothing stands on may be picked.
			std::shared_ptr<void> assign = fx::plugin::holdAssign(rig.storage);
			r = waitRead(bindId, [](const GuestRead& v) { return (v.flags & OPTIN_PARAM_MOD_DISPLAY_ASSIGNING) != 0u; });
			CHECK(r.flags == (OPTIN_PARAM_MOD_DISPLAY_ASSIGNING | OPTIN_PARAM_MOD_DISPLAY_ASSIGNABLE));
			CHECK(waitRead(otherId, [](const GuestRead& v) { return v.flags != 0u; }).flags
			      == (OPTIN_PARAM_MOD_DISPLAY_ASSIGNING | OPTIN_PARAM_MOD_DISPLAY_ASSIGNABLE));
			shoot("assigning");

			// A CLICK ON THE DIAL WHILE ASSIGNING: the guest sends it as its pick, we take it, and the parameter takes control 0.
			clickAt(x.display, guest, static_cast<int>(g.dialX * scale), static_cast<int>(g.dialY * scale));
			// THE CONTROL A ROUTE LANDS ON, its span in the parameter's units, and what the last touched then is: bank control 0, taken by the pick; or the
			// declared control of that key, which needs nothing taken.
			size_t target = kBank0;
			double span = 0.0;
			int64_t touched = static_cast<int64_t>(bindId);
			// NO AUDIO RUNS IN THESE CASES, so the guest's meters stay still and a photograph differs only by what we published.
			for (int i = 0; i < 300 && fx::plugin::faceInfo(rig.storage).lastTouched < 0; ++i) {
				rig.pump();
				service(rig.chain, rig.lane);
				std::this_thread::sleep_for(std::chrono::milliseconds(10));
			}
			if (declared) {
				const device::Descriptor& d = *rig.chain.engine().slotAtLane(rig.lane).desc.load();
				target = d.params.size();
				for (size_t k = 0; k < d.params.size(); ++k) {
					if (std::string(d.params[k].key) == g.bindParam) {
						target = k;
						span = static_cast<double>(d.params[k].max) - static_cast<double>(d.params[k].min);
					}
				}
				REQUIRE(target < d.params.size());
				touched = static_cast<int64_t>(target);
			}
			else {
				fx::plugin::Binding got;
				REQUIRE(fx::plugin::bindingOf(rig.storage, 0, &got));
				CHECK(got.id == bindId);
				span = got.max - got.min;
			}
			CHECK(fx::plugin::faceInfo(rig.storage).lastTouched == touched);
			CHECK(logHas(log, "click id=" + std::to_string(bindId) + " taken=true"));
			assign.reset();

			// A ROUTE OF A QUARTER OF THE RANGE FROM A UNIPOLAR SOURCE: the guest reads a reach of 0 .. a quarter of the parameter's range, mapped to the
			// control the route stands on. (An amount is a fraction of its destination's range, a bank control's or a declared control's alike.)
			rig.chain.bridge()->setRouteAmount(backplane::Source::output(one, 0), backplane::Destination::control(rig.id, target), 0.25f);
			// NOTHING TELLS THE DEVICE OF THE ROUTE: its own beats (here the service a host loop runs; the timer case pins the timer alone) publish the reach the bridge answers.
			r = waitRead(bindId, [](const GuestRead& v) { return (v.flags & OPTIN_PARAM_MOD_DISPLAY_MODULATED) != 0u; });
			CHECK(r.flags == (OPTIN_PARAM_MOD_DISPLAY_MAPPED | OPTIN_PARAM_MOD_DISPLAY_MODULATED));
			CHECK(r.lo == 0.0);
			CHECK(r.hi == doctest::Approx(0.25 * span));
			CHECK(r.control == -1); // reserved: the host's own numbering is not given
			shoot("route");

			// ASSIGNING AGAIN: the routed dial says so beside its mapping, and is no pick.
			assign = fx::plugin::holdAssign(rig.storage);
			r = waitRead(bindId, [](const GuestRead& v) { return (v.flags & OPTIN_PARAM_MOD_DISPLAY_ASSIGNING) != 0u; });
			CHECK(r.flags == (OPTIN_PARAM_MOD_DISPLAY_MAPPED | OPTIN_PARAM_MOD_DISPLAY_MODULATED | OPTIN_PARAM_MOD_DISPLAY_ASSIGNING));
			shoot("assigning-routed");
			if (shots != nullptr) {
				CHECK(hashes["rest"] != hashes["assigning"]); // the guest's glow
				CHECK(hashes["rest"] != hashes["route"]);     // the reach ring
			}
			assign.reset();
			fx::plugin::closeEditor(rig.storage);
		}
	}
	MESSAGE("guest runs: ", ran);
}

#if defined(FEATHERS_GUEST_DEMO_PATH)
TEST_CASE("param-mod-display end to end: the demo's editor is told what a route adds now to a control it draws whether it runs in the Plugin device or as its own device") {
	XClient x;
	REQUIRE_DISPLAY(x);
	const uint32_t rate = frameworkParamHash("rate");
	for (const bool declared : { false, true }) {
		CAPTURE(declared);
		std::mutex lock;
		optin_param_mod_display seen {};
		EditorRig rig(kDemoGuest, declared ? "com.example.guest-demo" : nullptr);
		const DeviceInstanceId one = rig.chain.bridge()->addDevice(kConstDesc.traits.tag);
		REQUIRE(one != kNoInstance);
		rig.chain.bridge()->drain();
		const auto beat = [&] {
			runBlock(rig.chain, 64);
			rig.pump();
			service(rig.chain, rig.lane);
			rig.chain.bridge()->drain();
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
		};
		size_t control = 0;
		if (declared) {
			const device::Descriptor& d = *rig.chain.engine().slotAtLane(rig.chain.engine().slotOf(rig.id)).desc.load();
			while (control < d.params.size() && std::string(d.params[control].key) != "rate") {
				++control;
			}
			REQUIRE(control < d.params.size());
		}
		else {
			REQUIRE(fx::plugin::acquireControl(rig.storage, rate) == 0);
			beat();
			control = kBank0;
		}
		const backplane::Source from = backplane::Source::output(one, 0);
		const backplane::Destination onto = backplane::Destination::control(rig.id, control);
		rig.chain.bridge()->setRouteAmount(from, onto, 0.25f);
		rig.chain.bridge()->drain();
		fx::plugin::EditorWatch watch;
		watch.read = [&](uint32_t id, const optin_param_mod_display& d) {
			if (id == rate) {
				const std::lock_guard<std::mutex> held(lock);
				seen = d;
			}
		};
		fx::plugin::watchEditorForTest(rig.storage, watch);
		REQUIRE(fx::plugin::openEditor(rig.storage, 0, 1.0));
		const auto waitFor = [&](const auto& want) {
			optin_param_mod_display now {};
			for (int i = 0; i < 300; ++i) {
				beat();
				{
					const std::lock_guard<std::mutex> held(lock);
					now = seen;
				}
				if (want(now)) {
					break;
				}
			}
			return now;
		};
		// WHAT THE DEMO'S DOT IS DRAWN FROM: the offset now, a quarter of the rate's 0.1 .. 20 from a source standing at 1. The Plugin device, which moves
		// the value, gives the base beside it; the declared device gives the offset alone, the plugin's own value being the base.
		const optin_param_mod_display routed = waitFor([](const optin_param_mod_display& d) { return d.live_offset != 0.0; });
		CHECK((routed.value_flags & OPTIN_PARAM_MOD_DISPLAY_HAS_LIVE_OFFSET) != 0u);
		CHECK(routed.live_offset == doctest::Approx(0.25 * (20.0 - 0.1)).epsilon(1e-5));
		CHECK(((routed.value_flags & OPTIN_PARAM_MOD_DISPLAY_HAS_BASE) != 0u) == !declared);
		// THE ROUTE GONE, nothing is added.
		rig.chain.bridge()->setRouteAmount(from, onto, 0.0f);
		rig.chain.bridge()->drain();
		const optin_param_mod_display gone = waitFor([](const optin_param_mod_display& d) { return d.live_offset == 0.0 && d.reach_hi == 0.0; });
		CHECK(gone.live_offset == 0.0);
		CHECK(gone.reach_hi == 0.0);
		fx::plugin::closeEditor(rig.storage);
		fx::plugin::watchEditorForTest(rig.storage, {});
	}
}

TEST_CASE("param-mod-display end to end: a drag on a dial in the guest's own editor during an assign is the host's with its travel and moves no value and is the guest's again without one") {
	XClient x;
	REQUIRE_DISPLAY(x);
	const std::string log = (std::filesystem::temp_directory_path() / ("feathers-guest-assign-" + std::to_string(::getpid()) + ".log")).string();
	const uint32_t rate = frameworkParamHash("rate");
	EditorRig rig(kDemoGuest);
	std::ofstream(log, std::ios::trunc).close();
	watchGuest(rig.storage, log);
	REQUIRE(fx::plugin::openEditor(rig.storage, 0, 1.0));
	const Window guest = guestWindowIn(x.display, rig.frame()->contentWindow());
	REQUIRE(guest != 0);
	const auto beat = [&] {
		runBlock(rig.chain, 64);
		rig.pump();
		service(rig.chain, rig.lane);
		rig.chain.bridge()->drain();
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
	};
	const auto send = [&](int type, long mask, int y, unsigned state) {
		XEvent e {};
		e.xbutton.type = type;
		e.xbutton.display = x.display;
		e.xbutton.window = guest;
		e.xbutton.root = DefaultRootWindow(x.display);
		e.xbutton.x = 90;
		e.xbutton.y = y;
		e.xbutton.state = state;
		e.xbutton.button = type == MotionNotify ? 0u : static_cast<unsigned>(Button1);
		e.xbutton.same_screen = 1;
		XSendEvent(x.display, guest, 0, mask, &e);
		XSync(x.display, 0);
	};
	const auto* params = static_cast<const clap_plugin_params*>(rig.plugin->get_extension(rig.plugin, CLAP_EXT_PARAMS));
	REQUIRE(params != nullptr);
	const auto value = [&] {
		double v = 0.0;
		REQUIRE(params->get_value(rig.plugin, rate, &v));
		return v;
	};
	std::shared_ptr<void> assign = fx::plugin::holdAssign(rig.storage);
	for (int i = 0; i < 40; ++i) {
		beat();
	}
	const int self = 0; // this test, as the holder of the assign
	std::vector<fx::plugin::AssignDrag> got;
	const auto collect = [&](size_t want) {
		for (int i = 0; i < 300 && got.size() < want; ++i) {
			beat();
			for (const fx::plugin::AssignDrag& d : fx::plugin::takeAssignDrags(rig.storage, &self)) {
				got.push_back(d);
			}
		}
		return got.size() >= want;
	};
	send(ButtonPress, ButtonPressMask, 130, 0u);
	REQUIRE(collect(1));
	send(MotionNotify, ButtonMotionMask, 109, Button1Mask); // 21 pixels up: 0.3 at 70 to the range
	REQUIRE(collect(2));
	send(ButtonRelease, ButtonReleaseMask, 109, Button1Mask);
	REQUIRE(collect(3));
	CHECK(got[0].phase == OPTIN_PMD_DRAG_BEGIN);
	CHECK(got[1].phase == OPTIN_PMD_DRAG_MOVE);
	CHECK(got[1].travel == doctest::Approx(0.3).epsilon(1e-4));
	CHECK(got[2].phase == OPTIN_PMD_DRAG_END);
	CHECK(got[0].field == kBank0);
	CHECK(value() == 2.0);
	// WITHOUT AN ASSIGN the same drag is the guest's own: its value moves and the host hears no drag.
	assign.reset();
	for (int i = 0; i < 40; ++i) {
		beat();
	}
	send(ButtonPress, ButtonPressMask, 130, 0u);
	send(MotionNotify, ButtonMotionMask, 100, Button1Mask);
	send(ButtonRelease, ButtonReleaseMask, 100, Button1Mask);
	for (int i = 0; i < 100 && value() == 2.0; ++i) {
		beat();
	}
	CHECK(value() == doctest::Approx(2.0 + 30.0 / 150.0 * 19.9).epsilon(1e-4));
	CHECK(fx::plugin::takeAssignDrags(rig.storage, &self).empty());
	fx::plugin::closeEditor(rig.storage);
}

TEST_CASE("param-mod-display end to end: a hand on a routed dial in the guest's own editor moves the base it draws, with a route that holds still and one that moves") {
	XClient x;
	REQUIRE_DISPLAY(x);
	const std::string log = (std::filesystem::temp_directory_path() / ("feathers-guest-drag-" + std::to_string(::getpid()) + ".log")).string();
	const uint32_t rate = frameworkParamHash("rate");
	for (const bool moving : { false, true }) {
		CAPTURE(moving);
		rampLog().clear();
		EditorRig rig(kDemoGuest);
		const DeviceInstanceId source = rig.chain.bridge()->addDevice(moving ? kRampDesc.traits.tag : kConstDesc.traits.tag);
		REQUIRE(source != kNoInstance);
		rig.chain.bridge()->drain();
		std::ofstream(log, std::ios::trunc).close();
		const auto beat = [&] {
			runBlock(rig.chain, 64);
			rig.pump();
			service(rig.chain, rig.lane);
			rig.chain.bridge()->drain();
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
		};
		REQUIRE(fx::plugin::acquireControl(rig.storage, rate) == 0);
		beat();
		const backplane::Source from = backplane::Source::output(source, 0);
		const backplane::Destination onto = backplane::Destination::control(rig.id, kBank0);
		rig.chain.bridge()->setRouteAmount(from, onto, 0.25f);
		rig.chain.bridge()->drain();
		watchGuest(rig.storage, log);
		REQUIRE(fx::plugin::openEditor(rig.storage, 0, 1.0));
		const Window guest = guestWindowIn(x.display, rig.frame()->contentWindow());
		REQUIRE(guest != 0);
		// WHAT THE GUEST'S RATE DIAL READS ONCE ITS BASE IS NEAR `want`, beats running.
		const auto reads = [&](double want) {
			GuestRead r;
			for (int i = 0; i < 400; ++i) {
				beat();
				if (lastReadOf(log, rate, &r) && std::abs(r.base - want) < 0.02) {
					break;
				}
			}
			return r.base;
		};
		REQUIRE(reads(2.0) == doctest::Approx(2.0).epsilon(0.005)); // the demo's Rate: 0.1 .. 20, born at 2
		const auto send = [&](int type, long mask, int y, unsigned state) {
			XEvent e {};
			e.xbutton.type = type; // a motion's fields lie as a button's do, but for the last
			e.xbutton.display = x.display;
			e.xbutton.window = guest;
			e.xbutton.root = DefaultRootWindow(x.display);
			e.xbutton.x = 90;
			e.xbutton.y = y;
			e.xbutton.state = state;
			e.xbutton.button = type == MotionNotify ? 0u : static_cast<unsigned>(Button1);
			e.xbutton.same_screen = 1;
			XSendEvent(x.display, guest, 0, mask, &e);
			XSync(x.display, 0);
		};
		// THE DIAL TAKES A SPAN PER 150 PIXELS: 45 up is 0.3 of the range.
		send(ButtonPress, ButtonPressMask, 130, 0u);
		send(MotionNotify, ButtonMotionMask, 85, Button1Mask);
		const double up = 2.0 + 0.3 * 19.9;
		CHECK(reads(up) == doctest::Approx(up).epsilon(0.001)); // WHILE THE HAND IS ON IT
		CHECK(rig.chain.bridge()->fieldAt(rig.id, kBank0) == doctest::Approx((up - 0.1) / 19.9).epsilon(0.001));
		// THE ROUTE GOES ON SOUNDING under the hand: each block the plugin holds the hand's base with that block's offset on it, the base standing.
		const auto* params = static_cast<const clap_plugin_params*>(rig.plugin->get_extension(rig.plugin, CLAP_EXT_PARAMS));
		REQUIRE(params != nullptr);
		const auto sounds = [&](double base) {
			std::set<int64_t> heard;
			for (int i = 0; i < 12; ++i) {
				const float reading = rampLog().empty() ? 0.0f : rampLog().back();
				beat();
				double held = 0.0;
				REQUIRE(params->get_value(rig.plugin, rate, &held));
				const double normal = std::clamp((base - 0.1) / 19.9 + 0.25 * static_cast<double>(reading), 0.0, 1.0);
				CAPTURE(i);
				CHECK(held == doctest::Approx(0.1 + normal * 19.9).epsilon(0.001));
				heard.insert(std::llround(held * 1000.0));
				GuestRead r;
				REQUIRE(lastReadOf(log, rate, &r));
				CHECK(r.base == doctest::Approx(base).epsilon(0.001));
			}
			CHECK(heard.size() > 3); // it moved
		};
		if (moving) {
			sounds(up);
		}
		// SHORT STEPS BACK DOWN, a pixel at a time.
		for (int y = 86; y <= 100; ++y) {
			send(MotionNotify, ButtonMotionMask, y, Button1Mask);
			beat();
		}
		const double back = 2.0 + 0.2 * 19.9;
		CHECK(reads(back) == doctest::Approx(back).epsilon(0.001));
		send(ButtonRelease, ButtonReleaseMask, 100, Button1Mask);
		for (int i = 0; i < 30; ++i) {
			beat();
		}
		CHECK(reads(back) == doctest::Approx(back).epsilon(0.001)); // AND AFTER IT
		CHECK(rig.chain.bridge()->fieldAt(rig.id, kBank0) == doctest::Approx((back - 0.1) / 19.9).epsilon(0.001));
		CHECK(rig.chain.bridge()->routeAmount(from, onto) == 0.25f);
		if (moving) {
			sounds(back); // no drift once the hand is gone
		}
		fx::plugin::closeEditor(rig.storage);
	}
}

TEST_CASE("param-mod-display end to end: the demo's editor works its Shape which is no parameter by its key as its own device and in the Plugin device keeps it and says its state changed") {
	XClient x;
	REQUIRE_DISPLAY(x);
	// SHAPE'S CHOICE in the editor's logical units runs 346 .. 518 across and 218 .. 246 down, its fourth cell (Saw) at the right.
	constexpr int kSawX = 497;
	constexpr int kTriX = 409; // its second cell, 389 .. 432
	constexpr int kShapeY = 232;
	for (const bool declared : { true, false }) {
		CAPTURE(declared);
		std::mutex lock;
		optin_param_mod_display seen {};
		ServiceTally tally;
		EditorRig rig(kDemoGuest, declared ? "com.example.guest-demo" : nullptr);
		const DeviceInstanceId one = rig.chain.bridge()->addDevice(kConstDesc.traits.tag);
		REQUIRE(one != kNoInstance);
		rig.chain.bridge()->drain();
		const auto beat = [&] {
			runBlock(rig.chain, 64);
			rig.pump();
			service(rig.chain, rig.lane);
			rig.chain.bridge()->drain();
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
		};
		const auto until = [&](const auto& done) {
			for (int i = 0; i < 300 && !done(); ++i) {
				beat();
			}
			return done();
		};
		if (!declared) {
			fx::plugin::kAudioOps.setHost(rig.storage, talliedServices(&tally, sizeof(device::LeafServices)));
		}
		fx::plugin::EditorWatch watch;
		watch.readControl = [&](const char* key, const optin_param_mod_display& d) {
			if (std::strcmp(key, "shape") == 0) {
				const std::lock_guard<std::mutex> held(lock);
				seen = d;
			}
		};
		fx::plugin::watchEditorForTest(rig.storage, watch);
		REQUIRE(fx::plugin::openEditor(rig.storage, 0, 1.0));
		const Window guest = guestWindowIn(x.display, rig.frame()->contentWindow());
		REQUIRE(guest != 0);
		const auto press = [&](int px) {
			for (const int type : { ButtonPress, ButtonRelease }) {
				XEvent e {};
				e.xbutton.type = type;
				e.xbutton.display = x.display;
				e.xbutton.window = guest;
				e.xbutton.root = DefaultRootWindow(x.display);
				e.xbutton.x = px;
				e.xbutton.y = kShapeY;
				e.xbutton.state = type == ButtonRelease ? static_cast<unsigned>(Button1Mask) : 0u;
				e.xbutton.button = static_cast<unsigned>(Button1);
				e.xbutton.same_screen = 1;
				XSendEvent(x.display, guest, 0, type == ButtonPress ? ButtonPressMask : ButtonReleaseMask, &e);
				XSync(x.display, 0);
			}
		};
		if (declared) {
			const device::Descriptor& d = *rig.chain.engine().slotAtLane(rig.chain.engine().slotOf(rig.id)).desc.load();
			size_t shape = 0;
			while (shape < d.params.size() && std::string(d.params[shape].key) != "shape") {
				++shape;
			}
			REQUIRE(shape < d.params.size());
			const backplane::Source from = backplane::Source::output(one, 0);
			const backplane::Destination onto = backplane::Destination::control(rig.id, shape);
			rig.chain.bridge()->setRouteAmount(from, onto, 0.25f);
			rig.chain.bridge()->drain();
			// THE EDITOR ASKS BY THE KEY: a quarter of Shape's 0 .. 3 from a source standing at 1 is three quarters of a step, which a choice sounds as one whole
			// step; and no base.
			const auto read = [&] {
				const std::lock_guard<std::mutex> held(lock);
				return seen;
			};
			REQUIRE(until([&] { return read().live_offset != 0.0; }));
			CHECK(read().live_offset == 1.0);
			CHECK((read().flags & OPTIN_PARAM_MOD_DISPLAY_MAPPED) != 0u);
			CHECK((read().value_flags & OPTIN_PARAM_MOD_DISPLAY_HAS_BASE) == 0u);
			rig.chain.bridge()->setRouteAmount(from, onto, 0.0f);
			rig.chain.bridge()->drain();
			CHECK(rig.chain.bridge()->fieldAt(rig.id, shape) == 0.0f);
			// A CLICK ON ITS SAW CELL is the row's new value and one step for the card to record.
			press(kSawX);
			REQUIRE(until([&] { return rig.chain.bridge()->fieldAt(rig.id, shape) != 0.0f; }));
			for (int i = 0; i < 10; ++i) {
				beat();
			}
			CHECK(rig.chain.bridge()->fieldAt(rig.id, shape) == 3.0f);
			const std::vector<fx::plugin::HandStep> steps = fx::plugin::takeHandSteps(rig.storage);
			REQUIRE(steps.size() == 1);
			CHECK(steps[0].field == shape);
			CHECK(steps[0].before == 0.0f);
			CHECK(steps[0].after == 3.0f);
			// WHILE THE HOST ASSIGNS, the same press is the host's, on that control, and moves nothing.
			std::shared_ptr<void> assign = fx::plugin::holdAssign(rig.storage);
			for (int i = 0; i < 40; ++i) {
				beat();
			}
			const int self = 0; // this test, as the holder of the assign
			std::vector<fx::plugin::AssignDrag> got;
			press(360);
			REQUIRE(until([&] {
				for (const fx::plugin::AssignDrag& g : fx::plugin::takeAssignDrags(rig.storage, &self)) {
					got.push_back(g);
				}
				return got.size() >= 2;
			}));
			CHECK(got.front().phase == OPTIN_PMD_DRAG_BEGIN);
			CHECK(got.front().field == shape);
			CHECK(got.back().phase == OPTIN_PMD_DRAG_END);
			CHECK(rig.chain.bridge()->fieldAt(rig.id, shape) == 3.0f);
		}
		else {
			// IT IS NO ROW OF THE PLUGIN DEVICE: six parameters, and the plugin's own state holds Shape.
			REQUIRE(until([&] { return fx::plugin::paramCount(rig.storage) == 6u; }));
			CHECK(demoState(rig.plugin)[5] == 0.0);
			CHECK(tally.dirty == 0);
			press(kSawX);
			REQUIRE(until([&] { return tally.dirty > 0; }));
			CHECK(tally.dirty == 1);
			CHECK(demoState(rig.plugin)[5] == 3.0);
			// A CLICK ON A CELL BETWEEN THE ENDS: the cell's own value, which the end cell (clamped) would not tell from a wrong divisor.
			press(kTriX);
			REQUIRE(until([&] { return tally.dirty > 1; }));
			CHECK(demoState(rig.plugin)[5] == 1.0);
		}
		fx::plugin::closeEditor(rig.storage);
		fx::plugin::watchEditorForTest(rig.storage, {});
	}
}
#endif

#endif // __linux__
TEST_CASE("the body reads what it wrote and refuses what it cannot read whole") {
	fx::plugin::Body in;
	in.format = fx::plugin::kFormatClap;
	in.id = "some.plugin";
	in.path = "/some/where.clap";
	in.blob = { 1, 2, 3, 0, 255 };
	std::vector<uint8_t> bytes;
	REQUIRE(fx::plugin::encodeBody(in, &bytes));
	fx::plugin::Body out;
	REQUIRE(fx::plugin::parseBody(bytes.data(), bytes.size(), &out));
	CHECK(out.format == in.format);
	CHECK(out.id == in.id);
	CHECK(out.path == in.path);
	CHECK(out.blob == in.blob);
	// EVERY PROPER PREFIX IS REFUSED, and so are trailing bytes and an unknown version.
	for (size_t n = 0; n < bytes.size(); ++n) {
		fx::plugin::Body scratch;
		CHECK_FALSE(fx::plugin::parseBody(bytes.data(), n, &scratch));
	}
	std::vector<uint8_t> longer = bytes;
	longer.push_back(0);
	CHECK_FALSE(fx::plugin::parseBody(longer.data(), longer.size(), &out));
	std::vector<uint8_t> other = bytes;
	other[0] = static_cast<uint8_t>(fx::plugin::kBodyVersion + 1);
	CHECK_FALSE(fx::plugin::parseBody(other.data(), other.size(), &out));
}

//================================================================================================//
// A PLUGIN THAT IS NOT OURS — Diopser (nih-plug), built by cmake/ExampleGuest.cmake               //
//================================================================================================//

// **WHAT DIOPSER'S OWN CONTRACT SAYS, and the only things asserted of it.** Diopser is a bank of all-pass filters (a
// phase rotator): an all-pass filter passes every frequency at unit gain and only turns its phase, so for a steady sine
// the output has the same energy as the input whatever the stage count, frequency or resonance. Its Filter Stages
// parameter (an integer, 0..MAX_NUM_FILTERS) defaults to 0 in the plugin's source, so at the default there is no filter
// at all and the output is the input. Nothing below is computed by our hosting code.

namespace {

#ifdef FEATHERS_EXAMPLE_GUEST_DIOPSER_PATH
constexpr bool kHaveDiopser = true;
const std::string kDiopserPath = FEATHERS_EXAMPLE_GUEST_DIOPSER_PATH;
#else
constexpr bool kHaveDiopser = false;
const std::string kDiopserPath;
#endif

double energy(const float* x, size_t n) {
	double e = 0.0;
	for (size_t i = 0; i < n; ++i) {
		e += static_cast<double>(x[i]) * static_cast<double>(x[i]);
	}
	return e;
}

struct DiopserParam {
	clap_param_info info {};
};

std::vector<DiopserParam> diopserParams(const clap_plugin* plugin) {
	std::vector<DiopserParam> all;
	const auto* ext = static_cast<const clap_plugin_params*>(plugin->get_extension(plugin, CLAP_EXT_PARAMS));
	REQUIRE(ext != nullptr);
	const uint32_t n = ext->count(plugin);
	for (uint32_t i = 0; i < n; ++i) {
		DiopserParam p;
		REQUIRE(ext->get_info(plugin, i, &p.info));
		all.push_back(p);
	}
	return all;
}

/// ONE PARAMETER-VALUE EVENT, delivered through the plugin's own `params.flush` (the main-thread road for a plugin that is
/// not processing), which is how a host sets a value before the first block.
void flushValue(const clap_plugin* plugin, clap_id id, double value) {
	const auto* ext = static_cast<const clap_plugin_params*>(plugin->get_extension(plugin, CLAP_EXT_PARAMS));
	REQUIRE(ext != nullptr);
	clap_event_param_value ev {};
	ev.header.size = sizeof(ev);
	ev.header.time = 0;
	ev.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
	ev.header.type = CLAP_EVENT_PARAM_VALUE;
	ev.header.flags = 0;
	ev.param_id = id;
	ev.cookie = nullptr;
	ev.note_id = -1;
	ev.port_index = -1;
	ev.channel = -1;
	ev.key = -1;
	ev.value = value;
	clap_input_events in {};
	in.ctx = &ev;
	in.size = [](const clap_input_events*) -> uint32_t { return 1; };
	in.get = [](const clap_input_events* list, uint32_t) -> const clap_event_header_t* {
		return &static_cast<const clap_event_param_value*>(list->ctx)->header;
	};
	clap_output_events out {};
	out.ctx = nullptr;
	out.try_push = [](const clap_output_events*, const clap_event_header_t*) -> bool { return true; };
	ext->flush(plugin, &in, &out);
}

} // namespace

TEST_CASE("Diopser through the Plugin device: finite, audible, and its energy is the input's at the default stage count") {
	if (!kHaveDiopser) {
		MESSAGE("SKIPPED: the example guest was not built (configure with -DFEATHERS_EXAMPLE_GUEST=ON and a Rust nightly)");
		return;
	}
	setGuestPath(kDiopserPath);
	rack::InnerChain chain { rack::kRackAxes };
	chain.prepare(kRate, 4096);
	chain.adopt(kPluginCatalogue);
	const size_t lane = seatPlugin(chain);
	const fx::plugin::Status status = fx::plugin::statusForTest(storageIn(chain, lane));
	REQUIRE_MESSAGE(status.active, status.error);

	std::vector<float> in;
	std::vector<float> out;
	runOnAudioThread(chain, 16, 512, in, out);
	REQUIRE(in.size() == 16 * 512);
	REQUIRE(out.size() == in.size());
	for (const float v : out) {
		REQUIRE(std::isfinite(v));
	}
	const double eIn = energy(in.data(), in.size());
	const double eOut = energy(out.data(), out.size());
	// NOT SILENT: the sine is 0.8 peak, so its energy is about 0.32 per sample.
	CHECK(eOut > 0.1 * eIn);
	// AN ALL-PASS BANK KEEPS ENERGY (and at the default of zero stages there is no filter): the ratio is 1.
	CAPTURE(eOut / eIn);
	MESSAGE("default stages: output/input energy ratio ", eOut / eIn);
	CHECK(std::fabs(eOut / eIn - 1.0) < 1e-3);
}

TEST_CASE("Diopser with its filter stages raised turns the phase and keeps the energy") {
	if (!kHaveDiopser) {
		MESSAGE("SKIPPED: the example guest was not built (configure with -DFEATHERS_EXAMPLE_GUEST=ON and a Rust nightly)");
		return;
	}
	std::string error;
	std::unique_ptr<hosting::ClapGuest> guest = hosting::ClapGuest::open(kDiopserPath, {}, {}, error);
	REQUIRE_MESSAGE(guest != nullptr, error);
	const std::vector<DiopserParam> params = diopserParams(guest->raw());

	// THE PARAMETER SET, as the plugin declares it: how many, and which can be modulated (the host-side modulation road
	// a later milestone would offer). Recorded in the log so a change in a new Diopser shows.
	size_t modulatable = 0;
	clap_id stages = CLAP_INVALID_ID;
	for (const DiopserParam& p : params) {
		const bool mod = (p.info.flags & CLAP_PARAM_IS_MODULATABLE) != 0;
		modulatable += mod ? 1 : 0;
		MESSAGE("param ", p.info.id, " '", p.info.name, "' default ", p.info.default_value, " range ", p.info.min_value, "..",
			p.info.max_value, " stepped ", ((p.info.flags & CLAP_PARAM_IS_STEPPED) != 0), " modulatable ", mod);
		if (std::string(p.info.name) == "Filter Stages") {
			stages = p.info.id;
			CHECK(p.info.default_value == 0.0);
			CHECK((p.info.flags & CLAP_PARAM_IS_STEPPED) != 0);
		}
	}
	MESSAGE("Diopser declares ", params.size(), " parameters, ", modulatable, " flagged modulatable");
	REQUIRE(stages != CLAP_INVALID_ID);

	REQUIRE(guest->activate(kRate, 512));
	constexpr double kStages = 24.0;
	flushValue(guest->raw(), stages, kStages);

	// A 3200 Hz sine is exactly 15 samples a period at 48 kHz, so a window of whole periods has no edge term. (MEASURED:
	// with the plugin's default frequency, spread and resonance the stages turn 3.2 kHz far more than 200 or 480 Hz.)
	constexpr size_t kPeriod = 15;
	constexpr size_t kBlock = 480;
	constexpr size_t kBlocks = 240;
	std::vector<float> in;
	std::vector<float> out;
	for (size_t b = 0; b < kBlocks; ++b) {
		std::vector<float> l(kBlock);
		for (size_t i = 0; i < kBlock; ++i) {
			const size_t n = b * kBlock + i;
			l[i] = static_cast<float>(0.5 * std::sin(2.0 * std::numbers::pi * static_cast<double>(n % kPeriod) / static_cast<double>(kPeriod)));
		}
		in.insert(in.end(), l.begin(), l.end());
		std::vector<float> r = l;
		REQUIRE(guest->processStereo(l.data(), r.data(), static_cast<int>(kBlock)));
		out.insert(out.end(), l.begin(), l.end());
	}
	for (const float v : out) {
		REQUIRE(std::isfinite(v));
	}
	// THE SETTLED HALF (the filters ring in from rest): energy ratio, and how far the waveform moved.
	const size_t from = in.size() / 2;
	const size_t n = in.size() - from;
	const double ratio = energy(out.data() + from, n) / energy(in.data() + from, n);
	double diff = 0.0;
	for (size_t i = from; i < in.size(); ++i) {
		const double d = static_cast<double>(out[i]) - static_cast<double>(in[i]);
		diff += d * d;
	}
	CAPTURE(ratio);
	MESSAGE("24 stages, 3.2 kHz: settled energy ratio ", ratio, ", waveform difference / input energy ", diff / energy(in.data() + from, n));
	CAPTURE(diff / energy(in.data() + from, n));
	CHECK(std::fabs(ratio - 1.0) < 1e-2);
	// NON-VACUOUS: the stage count took, because the waveform is not the input (24 stages rotate 3.2 kHz by a lot).
	CHECK(diff > 0.1 * energy(in.data() + from, n));
}

//================================================================================================//
// A FILE THAT HOLDS SEVERAL PLUGINS — the environment's id picks one                              //
//================================================================================================//

namespace {

/// SETS FEATHERS_GUEST_ID FOR ITS SCOPE and clears it after, so no later case sees it.
struct GuestIdScope {
	explicit GuestIdScope(const char* id) {
#if defined(_WIN32)
		_putenv_s(fx::plugin::kIdVariable, id);
#else
		if (*id == '\0') {
			unsetenv(fx::plugin::kIdVariable);
		}
		else {
			setenv(fx::plugin::kIdVariable, id, 1);
		}
#endif
	}
	~GuestIdScope() {
#if defined(_WIN32)
		_putenv_s(fx::plugin::kIdVariable, "");
#else
		unsetenv(fx::plugin::kIdVariable);
#endif
	}
};

/// THE ID OF THE PLUGIN THE DEVICE ENDED UP HOLDING, as the PLUGIN's own descriptor says it (not what the host recorded).
std::string idOfHeld(rack::InnerChain& chain, size_t lane) {
	const clap_plugin* p = rawIn(chain, lane);
	return p->desc != nullptr && p->desc->id != nullptr ? p->desc->id : "";
}

} // namespace

TEST_CASE("FEATHERS_GUEST_ID picks the plugin of a two-plugin file; unset takes the first; an unknown id leaves the device dry with a reason") {
	setGuestPath(FEATHERS_CLAP_PAIR_PATH);
	{
		GuestIdScope none("");
		rack::InnerChain chain { rack::kRackAxes };
		chain.prepare(kRate, 4096);
		chain.adopt(kPluginCatalogue);
		const size_t lane = seatPlugin(chain);
		REQUIRE(fx::plugin::statusForTest(storageIn(chain, lane)).active);
		CHECK(idOfHeld(chain, lane) == probe::kPluginId);
	}
	{
		GuestIdScope second("test.feathers.probe.second");
		rack::InnerChain chain { rack::kRackAxes };
		chain.prepare(kRate, 4096);
		chain.adopt(kPluginCatalogue);
		const size_t lane = seatPlugin(chain);
		REQUIRE(fx::plugin::statusForTest(storageIn(chain, lane)).active);
		CHECK(idOfHeld(chain, lane) == "test.feathers.probe.second");
		// AND IT PROCESSES: the second plugin is the same gain.
		std::vector<float> in;
		std::vector<float> out;
		runOnAudioThread(chain, 1, 128, in, out);
		CHECK(std::fabs(out[30] - static_cast<float>(probe::kGainDefault) * in[30]) < 1e-6f);
	}
	{
		GuestIdScope unknown("test.feathers.nothing.here");
		rack::InnerChain chain { rack::kRackAxes };
		chain.prepare(kRate, 4096);
		chain.adopt(kPluginCatalogue);
		const size_t lane = seatPlugin(chain);
		const fx::plugin::Status status = fx::plugin::statusForTest(storageIn(chain, lane));
		CHECK(!status.active);
		CHECK(status.error.find("test.feathers.nothing.here") != std::string::npos);
		std::vector<float> in;
		std::vector<float> out;
		runOnAudioThread(chain, 1, 128, in, out);
		CHECK(out == in);
	}
}


//================================================================================================//
// WHAT REAL PLUGINS NEED OF A HOST: ports, the transport, latency                                  //
//================================================================================================//

TEST_CASE("a plugin's sidechain input is fed silence and its auxiliary output has room, and a one-port plugin is given exactly one") {
	// THE PAIR FILE'S PLUGINS (probe.cpp) DECLARE TWO INPUT PORTS (main, sidechain) AND TWO OUTPUT PORTS (main, aux), as Conduit's Ring Modulator reads its sidechain unconditionally.
	setGuestPath(FEATHERS_CLAP_PAIR_PATH);
	{
		GuestIdScope none("");
		rack::InnerChain chain { rack::kRackAxes };
		chain.prepare(kRate, 4096);
		chain.adopt(kPluginCatalogue);
		const size_t lane = seatPlugin(chain);
		REQUIRE(fx::plugin::statusForTest(storageIn(chain, lane)).active);
		std::vector<float> in;
		std::vector<float> out;
		runOnAudioThread(chain, 2, 128, in, out);
		const probe::Report rep = reportOf(rawIn(chain, lane));
		CHECK(rep.lastInputPorts == 2);
		CHECK(rep.sidechainChannels == 2);
		CHECK(rep.sidechainValid); // every channel of it a real buffer
		CHECK(rep.sidechainPeak == 0.0f); // and silent
		CHECK(rep.auxOutputChannels == 2);
		CHECK(rep.auxValid); // room to write the whole block, discarded
		// THE MAIN PORT IS STILL THE SIGNAL: half the input, the probe's declared gain.
		REQUIRE(out.size() == in.size());
		CHECK(out[30] == doctest::Approx(static_cast<float>(probe::kGainDefault) * in[30]).epsilon(1e-6));
	}
	// A ONE-PORT PLUGIN is given exactly one each way.
	setGuestPath(kProbePath);
	rack::InnerChain single { rack::kRackAxes };
	single.prepare(kRate, 4096);
	single.adopt(kPluginCatalogue);
	const size_t lane = seatPlugin(single);
	runBlock(single);
	const probe::Report rep = reportOf(rawIn(single, lane));
	CHECK(rep.lastInputPorts == 1);
	CHECK(rep.auxOutputChannels == 0);
}

TEST_CASE("the plugin is handed the host's transport on every block, by value: tempo, signature, position in beats and seconds, and the playing, recording and loop flags") {
	setGuestPath(kProbePath);
	rack::InnerChain chain { rack::kRackAxes };
	chain.prepare(kRate, 4096);
	chain.adopt(kPluginCatalogue);
	const size_t lane = seatPlugin(chain);
	const clap_plugin* plugin = rawIn(chain, lane);

	// A HOST AT 120 BPM, 3/4, on beat 8.5 (4.25 s), playing and looping, not recording — one 64-frame piece, so what the plugin saw is the piece's start.
	device::TransportClock clock = device::TransportClock::fromSecondsPerBeat(0.5);
	clock.songPositionBeats = 8.5;
	clock.songPositionSeconds = 4.25;
	clock.playing = true;
	clock.looping = true;
	clock.timeSignatureNumerator = 3;
	clock.timeSignatureDenominator = 4;
	chain.setTransportClock(clock);
	runBlock(chain, 64);
	probe::Report rep = reportOf(plugin);
	REQUIRE(rep.transportSeen);
	// THE FLAGS THE CLAP SPEC DEFINES, the transport's own contract (clap/events.h), not our code's: each part present because the host gave it.
	constexpr uint32_t kWant = CLAP_TRANSPORT_HAS_TEMPO | CLAP_TRANSPORT_HAS_BEATS_TIMELINE | CLAP_TRANSPORT_HAS_SECONDS_TIMELINE
	                           | CLAP_TRANSPORT_HAS_TIME_SIGNATURE | CLAP_TRANSPORT_IS_PLAYING | CLAP_TRANSPORT_IS_LOOP_ACTIVE;
	CHECK(rep.transportFlags == kWant);
	CHECK(rep.transportTempo == doctest::Approx(120.0));
	CHECK(rep.transportBeats == doctest::Approx(8.5));
	CHECK(rep.transportSeconds == doctest::Approx(4.25));
	CHECK(rep.sigNum == 3);
	CHECK(rep.sigDen == 4);
	// THE BAR: three beats long, the song in its third (bar 2 from zero), which began on beat 6.
	CHECK(rep.barNumber == 2);
	CHECK(rep.barStartBeats == doctest::Approx(6.0));

	// THE NEXT PIECE OF A PLAYING TRANSPORT HAS MOVED ON by the 64 samples it took, in both timelines (the engine advances the clock a piece at a time).
	runBlock(chain, 128); // two pieces; the report is the second's
	rep = reportOf(plugin);
	CHECK(rep.transportSeconds == doctest::Approx(4.25 + 64.0 / kRate).epsilon(1e-7));
	CHECK(rep.transportBeats == doctest::Approx(8.5 + 64.0 / kRate / 0.5).epsilon(1e-7));

	// RECORDING AND A STOPPED TRANSPORT, and a host that gave no tempo and no signature: those flags are absent, never garbage.
	device::TransportClock bare = device::TransportClock::unknown();
	bare.recording = true;
	chain.setTransportClock(bare);
	runBlock(chain, 64);
	rep = reportOf(plugin);
	REQUIRE(rep.transportSeen); // a transport is handed even when the host knows nothing
	CHECK(rep.transportFlags == CLAP_TRANSPORT_IS_RECORDING);
	CHECK(rep.transportTempo == 0.0);
	CHECK(rep.sigNum == 0);
}

TEST_CASE("the device reports the plugin's latency to the chain, and a latency the plugin changes takes the restart road") {
	setGuestPath(kProbePath);
	rack::InnerChain chain { rack::kRackAxes };
	chain.prepare(kRate, 4096);
	chain.adopt(kPluginCatalogue);
	const size_t lane = seatPlugin(chain);
	const clap_plugin* plugin = rawIn(chain, lane);
	void* storage = storageIn(chain, lane);
	const auto reported = [&] { return fx::plugin::kAudioOps.latencySamples(storage, nullptr, 0, kRate); };
	CHECK(reported() == 0);
	CHECK(chain.engine().latencySamples(kRate) == 0);

	// THE PLUGIN'S LATENCY MOVES AND IT SAYS SO (`latency.changed`): the device passes it to the host as a restart, and does not change what it reports mid-flight.
	probeExt(plugin).setLatency(plugin, 480);
	probeExt(plugin).changeLatency(plugin);
	CHECK(chain.bridge()->takeLeafRequests().restart);
	CHECK(reported() == 0);
	// THE HOST DEACTIVATES AND ACTIVATES (a re-prepare): the plugin is asked again, and the chain's total follows.
	chain.prepare(kRate, 4096);
	CHECK(reported() == 480);
	CHECK(chain.engine().latencySamples(kRate) == 480);
}
TEST_CASE("a plugin's tail decides whether the device holds a tail: finite until it has passed, infinite always, none never") {
	setGuestPath(kProbePath);
	rack::InnerChain chain { rack::kRackAxes };
	chain.prepare(kRate, 4096);
	chain.adopt(kPluginCatalogue);
	const size_t lane = seatPlugin(chain);
	const clap_plugin* plugin = rawIn(chain, lane);
	void* storage = storageIn(chain, lane);
	constexpr int kFrames = 256;
	const auto block = [&](bool sound) {
		std::vector<float> l(kFrames, sound ? 0.5f : 0.0f);
		std::vector<float> r = l;
		chain.process(l.data(), r.data(), kFrames);
	};
	const auto holds = [&] { return fx::plugin::kAudioOps.holdsTail(storage); };

	// NO TAIL EXTENSION: judged by its output alone, so nothing is held, sound or not.
	probeExt(plugin).setTail(plugin, 0, false);
	block(true);
	CHECK_FALSE(holds());
	CHECK_FALSE(chain.engine().holdsTail());

	// A FINITE TAIL OF 1000 SAMPLES: held after sound, and until 1000 samples after the input stopped (a block is 256), then not.
	probeExt(plugin).setTail(plugin, 1000, true);
	block(true);
	CHECK(holds());
	CHECK(chain.engine().holdsTail()); // what the host asks before it may sleep
	block(false); // 256 since the input
	block(false); // 512
	block(false); // 768
	CHECK(holds());
	block(false); // 1024: past the tail
	CHECK_FALSE(holds());
	CHECK_FALSE(chain.engine().holdsTail());
	// NEW SOUND STARTS IT AGAIN.
	block(true);
	CHECK(holds());

	// AN INFINITE TAIL (CLAP's 0xFFFFFFFF) NEVER FINISHES: held through a minute of silence, with no timeout.
	probeExt(plugin).setTail(plugin, 0xFFFFFFFFu, true);
	for (int i = 0; i < 60 * 48000 / kFrames; ++i) {
		block(false);
	}
	CHECK(holds());
	CHECK(chain.engine().holdsTail());

	// AND BEFORE ANY SOUND HAS EVER BEEN HEARD: an infinite tail is held from the start, not only once the input has been quiet for less than a number.
	rack::InnerChain fresh { rack::kRackAxes };
	fresh.prepare(kRate, 4096);
	fresh.adopt(kPluginCatalogue);
	const size_t freshLane = seatPlugin(fresh);
	probeExt(rawIn(fresh, freshLane)).setTail(rawIn(fresh, freshLane), 0xFFFFFFFFu, true);
	std::vector<float> l(kFrames, 0.0f);
	std::vector<float> r = l;
	fresh.process(l.data(), r.data(), kFrames);
	CHECK(fx::plugin::kAudioOps.holdsTail(storageIn(fresh, freshLane)));
}

TEST_CASE("a late latency reaches the chain through the restart road and loses neither state nor binding nor route and does not loop") {
	ModRig rig;
	rig.bind(0, probe::kGainParamId);
	rack::RackBridge* bridge = rig.chain.bridge();
	bridge->setRouteAmount(rig.source(), rig.control(0), 0.5f);
	bridge->drain();
	setProbeCounter(rig.plugin, 77);
	runBlock(rig.chain, 512);
	const auto reported = [&] { return fx::plugin::kAudioOps.latencySamples(rig.storage, nullptr, 0, kRate); };
	CHECK(reported() == 0);
	REQUIRE(bridge->fieldAt(rig.id, kBound) == 2.0f);

	// THE PLUGIN SAYS 240, AFTER ITS FIRST BLOCK: a restart is asked for, and what the chain was told does not move mid-flight.
	probeExt(rig.plugin).setLatency(rig.plugin, 240);
	probeExt(rig.plugin).changeLatency(rig.plugin);
	CHECK(bridge->takeLeafRequests().restart);
	CHECK(reported() == 0);
	// THE HOST'S RESTART (deactivate, activate): the chain's total follows.
	rig.chain.prepare(kRate, 4096);
	CHECK(reported() == 240);
	CHECK(rig.chain.engine().latencySamples(kRate) == 240);
	// NOTHING THE USER MADE IS LOST: the same plugin instance with its state, the control still bound, the route still standing and still reaching it.
	CHECK(rawIn(rig.chain, rig.lane) == rig.plugin);
	CHECK(reportOf(rig.plugin).counter == 77);
	CHECK(bridge->fieldAt(rig.id, kBound) == 2.0f);
	CHECK(bridge->routeAmount(rig.source(), rig.control(0)) == 0.5f);
	const uint32_t modsBefore = reportOf(rig.plugin).modEvents;
	runBlock(rig.chain, 512);
	CHECK(reportOf(rig.plugin).modEvents > modsBefore);

	// AND THE PLUGIN REPORTS THE SAME LATENCY AGAIN AFTER THE RESTART IT CAUSED (real plugins do): no second restart, however often.
	for (int i = 0; i < 3; ++i) {
		probeExt(rig.plugin).changeLatency(rig.plugin);
		CHECK_FALSE(bridge->takeLeafRequests().restart);
	}
	// A DIFFERENT NUMBER IS A CHANGE AGAIN.
	probeExt(rig.plugin).setLatency(rig.plugin, 287);
	probeExt(rig.plugin).changeLatency(rig.plugin);
	CHECK(bridge->takeLeafRequests().restart);
	rig.chain.prepare(kRate, 4096);
	CHECK(reported() == 287);
}



//================================================================================================//
// THE SCAN: plugins found by listing their factories, crashes isolated, loaded by identity        //
//================================================================================================//

namespace {

/// A DESK OF ITS OWN: search directories, a cache and a config directory under a scratch root, so a scan touches nothing of the user's.
struct Desk {
	std::filesystem::path root;
	Desk() {
		static int counter = 0;
		root = std::filesystem::temp_directory_path() / ("feathers-m7-" + std::to_string(static_cast<long>(::getpid())) + "-" + std::to_string(counter++));
		std::filesystem::create_directories(root / "cache");
		std::filesystem::create_directories(root / "config");
	}
	~Desk() {
		hosting::setPluginDirectoryForTest(nullptr);
		std::error_code ec;
		std::filesystem::remove_all(root, ec);
	}
	Desk(const Desk&) = delete;
	Desk& operator=(const Desk&) = delete;

	[[nodiscard]] std::filesystem::path search(int index = 0) {
		const std::filesystem::path dir = root / ("search" + std::to_string(index));
		std::filesystem::create_directories(dir);
		return dir;
	}
	[[nodiscard]] hosting::DirectoryPaths paths(std::vector<std::filesystem::path> searches) const {
		hosting::DirectoryPaths p;
		p.searchPaths = std::move(searches);
		p.cacheFile = root / "cache" / "plugin-scan.cache";
		p.sentinelFile = root / "cache" / "plugin-scan.sentinel";
		p.blocklistFile = root / "config" / "plugin-blocklist.txt";
		return p;
	}
};

std::string placeProbe(const std::string& from, const std::filesystem::path& to) {
	std::filesystem::copy_file(from, to, std::filesystem::copy_options::overwrite_existing);
	return to.string();
}

/// A PLUGIN FILE THIS PROCESS HAS LOADED, TAKEN AWAY: removed, or on Windows (which holds a loaded file, so it can only be renamed) moved to a name no scan reads.
void takeAway(const std::filesystem::path& file) {
#if defined(_WIN32)
	std::filesystem::rename(file, std::filesystem::path(file).concat(".gone"));
#else
	std::filesystem::remove(file);
#endif
}

/// THE IN-PROCESS SCANNER, COUNTED: it remembers every file it was asked to read, and answers a stubbed file without opening it (so a case may retry a file that
/// would end the process).
class CountingScanner final : public hosting::FileScanner {
public:
	std::vector<std::string> asked;
	std::set<std::string> stubbed;
	/// RUN AS THE SCANNER IS ASKED ABOUT A FILE (on the scan's thread, outside the directory's lock): where a case acts "while the scan runs".
	std::function<void(const std::string&)> onAsk;
	bool scan(const std::string& path, std::vector<hosting::PluginInfo>* out, std::string* error) override {
		asked.push_back(path);
		if (onAsk) {
			onAsk(path);
		}
		if (stubbed.contains(path)) {
			*error = "stubbed";
			return false;
		}
		return inner_->scan(path, out, error);
	}
	[[nodiscard]] size_t askedAbout(const std::string& path) const { return static_cast<size_t>(std::count(asked.begin(), asked.end(), path)); }

private:
	std::unique_ptr<hosting::FileScanner> inner_ = hosting::makeInProcessScanner();
};

struct Directory {
	std::unique_ptr<hosting::PluginDirectory> directory;
	CountingScanner* scanner = nullptr;
	Directory(Desk& desk, std::vector<std::filesystem::path> searches) {
		auto counting = std::make_unique<CountingScanner>();
		scanner = counting.get();
		directory = std::make_unique<hosting::PluginDirectory>(desk.paths(std::move(searches)), std::move(counting));
		directory->load();
	}
};

/// A PROBE MODULE'S COUNTERS, read from the loaded image (a module is never unmapped, so a second open of the same path is the same image).
uint32_t probeCounter(const std::string& path, const char* symbol) {
	hosting::Module module;
	std::string error;
	REQUIRE_MESSAGE(module.open(path, error), error);
	const auto fn = reinterpret_cast<uint32_t (*)()>(module.symbol(symbol));
	REQUIRE(fn != nullptr);
	return fn();
}

/// THE ENVIRONMENT'S ROAD TO A PLUGIN FILE SWITCHED OFF for a scope: only a scanned file can then be loaded, as in a release build.
struct ScanOnly {
	ScanOnly() {
		fx::plugin::setEnvOverrideAllowed(false);
		unsetGuestPath();
	}
	~ScanOnly() { fx::plugin::setEnvOverrideAllowed(true); }
};

std::vector<uint8_t> bodyNaming(const char* id, const std::string& path) {
	fx::plugin::Body body;
	body.format = fx::plugin::kFormatClap;
	body.id = id;
	body.path = path;
	std::vector<uint8_t> bytes;
	REQUIRE(fx::plugin::encodeBody(body, &bytes));
	return bytes;
}

} // namespace

TEST_CASE("a scan lists a plugin file's descriptors without ever creating the plugin") {
	Desk desk;
	const std::string file = placeProbe(kProbePath, desk.search() / "good.clap");
	Directory d(desk, { desk.search() });
	const uint32_t created = probeCounter(file, "feathers_probe_plugins_created");
	d.directory->scan();
	const std::vector<hosting::PluginInfo> all = d.directory->everything();
	REQUIRE(all.size() == 1);
	// THE PROBE'S OWN DECLARATION (probe.cpp): id, name, vendor, version, and its audio-effect feature.
	CHECK(all[0].id == probe::kPluginId);
	CHECK(all[0].name == "Feathers Test Probe");
	CHECK(all[0].vendor == "Owlet Records");
	CHECK(all[0].version == "1.0");
	CHECK(all[0].path == file);
	CHECK(std::find(all[0].features.begin(), all[0].features.end(), std::string(CLAP_PLUGIN_FEATURE_AUDIO_EFFECT)) != all[0].features.end());
	CHECK(all[0].supported);
	CHECK(d.directory->offered().size() == 1);
	// THE FILE WAS OPENED (its entry initialised) AND NO PLUGIN WAS MADE FROM IT.
	CHECK(probeCounter(file, "feathers_probe_plugins_created") == created);
	CHECK(probeCounter(file, "feathers_probe_entry_inits") >= 1);
	// OUR OWN PLUGIN FILES ARE NEVER READ, by name: a file called feathers.clap is skipped.
	placeProbe(kProbePath, desk.search() / "feathers.clap");
	const size_t before = d.scanner->asked.size();
	d.directory->scan(true);
	CHECK(d.scanner->askedAbout((desk.search() / "feathers.clap").string()) == 0);
	CHECK(d.scanner->asked.size() == before + 1);
}

/// A STAND-IN FOR THE MAIN THREAD while the case's own thread watches a scan whose reader is held (a gated scanner): a plugin's file is opened only in `service()`, so
/// something must serve, and it must not be the thread that is waiting on the gate.
struct MainThreadStandIn {
	std::atomic<bool> stop { false };
	std::thread thread;
	explicit MainThreadStandIn(hosting::PluginDirectory& directory)
	    : thread([this, &directory] {
		      while (!stop.load()) {
			      if (!directory.service()) {
				      std::this_thread::sleep_for(std::chrono::milliseconds(1));
			      }
		      }
	      }) {}
	~MainThreadStandIn() {
		stop.store(true);
		thread.join();
	}
	MainThreadStandIn(const MainThreadStandIn&) = delete;
	MainThreadStandIn& operator=(const MainThreadStandIn&) = delete;
};

TEST_CASE("a scan opens a plugin file on the main thread, never on its own thread, one file per visit") {
	// THE RULE: the scan thread walks and decides; a plugin's `dlopen` + `clap_entry.init` (on Linux with Xlib asked for threads and a connection opened) run in `service()`, the main thread's visit.
	// A pack of third-party plugins deadlocked the editor's open when their first read ran on the scan thread while the main thread was bringing up the window.
	Desk desk;
	const int kFiles = std::getenv("FEATHERS_SCAN_BEAT_FILES") != nullptr ? std::atoi(std::getenv("FEATHERS_SCAN_BEAT_FILES")) : 3; // a number of files to time the beats of, by hand
	std::vector<std::string> files;
	for (int i = 0; i < kFiles; ++i) {
		files.push_back(placeProbe(FEATHERS_CLAP_THREAD_PATH, desk.search() / ("thread" + std::to_string(i) + ".clap")));
	}
	const auto inits = [&] { // every copy is an image of its own
		uint32_t n = 0;
		for (const std::string& f : files) {
			n += probeCounter(f, "feathers_probe_entry_inits");
		}
		return n;
	};
	hosting::setHostingEnabled(true);
	hosting::PluginDirectory directory(desk.paths({ desk.search() }), hosting::makeInProcessScanner());
	directory.load();
	const uint32_t start = inits();
	directory.scanInBackground();
	// NOTHING RUNS WHILE NO MAIN THREAD VISITS: the scan thread has decided and is waiting; no plugin code ran.
	std::this_thread::sleep_for(std::chrono::milliseconds(300));
	CHECK(inits() == start);
	CHECK(directory.scanProgress().running);
	// ONE FILE PER VISIT, on this thread.
	size_t served = 0;
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(90);
	double longest = 0;
	double total = 0;
	while (served < static_cast<size_t>(kFiles) && std::chrono::steady_clock::now() < deadline) {
		const auto beat = std::chrono::steady_clock::now();
		if (directory.service()) {
			const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - beat).count();
			longest = std::max(longest, ms);
			total += ms;
			++served;
			CHECK(inits() <= start + served); // at most one more file read per visit
		}
		else {
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
	}
	CHECK(served == static_cast<size_t>(kFiles));
	MESSAGE(kFiles, " files: ", total, " ms of main-thread time in all, the longest beat ", longest, " ms");
	directory.waitForScan();
	CHECK(directory.scanFinished());
	CHECK(directory.everything().size() >= 1);
	CHECK(inits() == start + kFiles);
	for (const std::string& f : files) {
		hosting::Module module;
		std::string error;
		REQUIRE_MESSAGE(module.open(f, error), error);
		const auto thread = reinterpret_cast<uint64_t (*)()>(module.symbol("feathers_probe_entry_thread"));
		REQUIRE(thread != nullptr);
		CHECK(thread() == probe::currentThreadToken()); // the init ran on THIS thread
	}
}

TEST_CASE("the cache is used for an unchanged file and dropped when its mtime changes") {
	Desk desk;
	const std::string file = placeProbe(kProbePath, desk.search() / "cached.clap");
	const auto entryInits = [&] { return probeCounter(file, "feathers_probe_entry_inits"); };
	const uint32_t start = entryInits();
	{
		Directory d(desk, { desk.search() });
		d.directory->scan();
		CHECK(entryInits() == start + 1); // read once
		d.directory->scan();
		CHECK(entryInits() == start + 1); // unchanged: the cache answers
		CHECK(d.scanner->askedAbout(file) == 1);
	}
	{
		// A NEW START (a new directory over the same cache file): the cache is read from disk, and the file is still not opened.
		Directory d(desk, { desk.search() });
		CHECK(d.directory->everything().size() == 1); // from the cache, before any scan
		d.directory->scan();
		CHECK(entryInits() == start + 1);
		CHECK(d.scanner->askedAbout(file) == 0);
		// THE FILE CHANGES (its mtime moves): it is read again.
		std::filesystem::last_write_time(file, std::filesystem::last_write_time(file) + std::chrono::seconds(5));
		d.directory->scan();
		CHECK(d.scanner->askedAbout(file) == 1);
		// AND A USER'S RESCAN READS EVERYTHING AGAIN.
		d.directory->scan(true);
		CHECK(d.scanner->askedAbout(file) == 2);
#if !defined(__APPLE__)
		// THE FILE'S OWN COUNT AGREES where a file keeps its image: macOS maps one whose time moved as a new image, and that one counts from zero.
		CHECK(entryInits() == start + 3);
#endif
	}
}

#if !defined(_WIN32)
TEST_CASE("a plugin file that ends the process is blocklisted by path and mtime on the next start, and a good plugin beside it is still listed") {
	Desk desk;
	const std::filesystem::path dir = desk.search();
	const std::string crash = placeProbe(FEATHERS_CLAP_ABORT_PATH, dir / "crash.clap"); // sorts before good.clap: it is read first
	const std::string good = placeProbe(kProbePath, dir / "good.clap");
	const int64_t mtime = static_cast<int64_t>(std::filesystem::last_write_time(crash).time_since_epoch().count());

	// A CHILD PROCESS SCANS THE DIRECTORY AND DIES IN THE CRASHING FILE'S ENTRY, leaving its sentinel behind.
	const std::string command = std::string("'") + FEATHERS_SCAN_CHILD_PATH + "' '" + dir.string() + "' '" + (desk.root / "cache").string() + "' '"
	                            + (desk.root / "config").string() + "' > /dev/null 2>&1";
	const int status = std::system(command.c_str());
	CHECK(status != 0); // it died (the shell may report a signal as 128 + n)
	CHECK(std::filesystem::exists(desk.root / "cache" / "plugin-scan.sentinel"));

	// THE NEXT START: the sentinel names the file; it is blocklisted by path and mtime, with the reason, and the sentinel is gone.
	Directory next(desk, { dir });
	const std::vector<hosting::BlockedFile> blocked = next.directory->blocked();
	REQUIRE(blocked.size() == 1);
	CHECK(blocked[0].path == crash);
	CHECK(blocked[0].mtime == mtime);
	CHECK(blocked[0].reason.find("crashed") != std::string::npos);
	CHECK_FALSE(std::filesystem::exists(desk.root / "cache" / "plugin-scan.sentinel"));
	// THE SCAN THAT FOLLOWS NEVER OPENS IT, and the good plugin beside it is listed.
	next.directory->scan();
	CHECK(next.scanner->askedAbout(crash) == 0);
	CHECK(next.scanner->askedAbout(good) == 1);
	REQUIRE(next.directory->offered().size() == 1);
	CHECK(next.directory->offered()[0].id == probe::kPluginId);
	// THE BLOCKLIST IS KEPT (a later start still has it), and a changed file is tried again.
	Directory later(desk, { dir });
	CHECK(later.directory->blocked().size() == 1);
	later.scanner->stubbed.insert(crash); // answered without opening: this case is not about dying twice
	std::filesystem::last_write_time(crash, std::filesystem::last_write_time(crash) + std::chrono::seconds(5));
	later.directory->scan();
	CHECK(later.scanner->askedAbout(crash) == 1);
	CHECK(later.directory->blocked().empty());
	// A USER'S "RETRY": a blocked file taken off the list is read by the next scan.
	later.directory->unblock(crash); // nothing left to clear: no harm
	CHECK(later.directory->blocked().empty());
}
#endif

TEST_CASE("the device renders the same samples at any host block size: an unloaded plugin is an exact dry wire and a loaded one is the plugin's gain, to the bit") {
	std::vector<float> reference;
	for (const bool loaded : { false, true }) {
		if (loaded) {
			setGuestPath(kProbePath);
		}
		else {
			unsetGuestPath();
		}
		std::vector<float> first;
		for (const int block : { 32, 100, 250, 1000 }) { // all divide 4000, so every size renders the same 4000 samples
			rack::InnerChain chain { rack::kRackAxes };
			chain.prepare(kRate, 4096);
			chain.adopt(kPluginCatalogue);
			(void)seatPlugin(chain);
			std::vector<float> in;
			std::vector<float> out;
			runOnAudioThread(chain, 4000 / block, block, in, out);
			REQUIRE(out.size() == in.size());
			if (!loaded) {
				CHECK(out == in); // nothing to host: dry, exactly
			}
			else {
				for (size_t i = 0; i < in.size(); ++i) {
					REQUIRE(out[i] == static_cast<float>(static_cast<double>(in[i]) * probe::kGainDefault));
				}
			}
			if (first.empty()) {
				first = out;
			}
			CHECK(out == first); // and the same at every block size
		}
	}
}

TEST_CASE("a disabled hosted plugin passes the input dry delayed by the plugin's latency and is not processed - and re-enabling resumes it") {
	setGuestPath(kProbePath);
	rack::InnerChain chain { rack::kRackAxes };
	chain.prepare(kRate, 4096);
	chain.adopt(kPluginCatalogue);
	const size_t lane = seatPlugin(chain);
	const DeviceInstanceId id = idIn(chain, lane);
	const clap_plugin* plugin = rawIn(chain, lane);
	constexpr uint32_t kLatency = 64;
	probeExt(plugin).setLatency(plugin, kLatency);
	probeExt(plugin).changeLatency(plugin);
	chain.prepare(kRate, 4096); // the host's restart: the chain learns the latency
	REQUIRE(chain.engine().latencySamples(kRate) == kLatency);
	rack::RackBridge* bridge = chain.bridge();
	// A SINE THAT CONTINUES ACROSS SEGMENTS, so a segment's output can be compared with the input before it.
	std::vector<float> in;
	std::vector<float> out;
	size_t at = 0;
	const auto run = [&](int blocks) {
		std::thread audio([&] {
			for (int b = 0; b < blocks; ++b) {
				std::vector<float> l(512);
				for (size_t i = 0; i < l.size(); ++i) {
					l[i] = static_cast<float>(0.7 * std::sin(2.0 * std::numbers::pi * 440.0 * static_cast<double>(at + i) / kRate));
				}
				at += l.size();
				in.insert(in.end(), l.begin(), l.end());
				std::vector<float> r = l;
				chain.process(l.data(), r.data(), 512);
				out.insert(out.end(), l.begin(), l.end());
			}
		});
		audio.join();
	};
	run(4);
	const uint32_t processedOn = reportOf(plugin).process;
	REQUIRE(processedOn > 0);

	// DISABLED: the plugin's enable is the row's, as every device's; the engine fades to the dry, parks the device, and hands on the dry delayed by the latency.
	bridge->setField(id, kEnableControl, 0.0f);
	bridge->drain();
	run(8);
	const size_t settled = out.size();
	const uint32_t processedAtPark = reportOf(plugin).process;
	run(4);
	CHECK(reportOf(plugin).process == processedAtPark); // no process call reached the plugin while it was off
	for (size_t i = settled; i < out.size(); ++i) {
		REQUIRE(out[i] == in[i - kLatency]); // the exact dry, late by what the plugin reports: the chain's alignment holds
	}

	// RE-ENABLED: it runs again (after a reset) and plays its gain.
	bridge->setField(id, kEnableControl, 1.0f);
	bridge->drain();
	run(8);
	CHECK(reportOf(plugin).process > processedAtPark);
	const size_t tail = out.size() - 256;
	for (size_t i = tail; i < out.size(); ++i) {
		CHECK(out[i] == doctest::Approx(static_cast<float>(probe::kGainDefault) * in[i]).epsilon(1e-5));
	}
	// THE ENABLE IS SAVED WITH THE DEVICE'S ROW and loaded with it.
	bridge->setField(id, kEnableControl, 0.0f);
	const rack::RackPatch saved = bridge->patch();
	rack::InnerChain fresh { rack::kRackAxes };
	fresh.prepare(kRate, 4096);
	fresh.adopt(kPluginCatalogue);
	(void)fresh.bridge()->loadPatch(saved);
	const DeviceInstanceId freshId = fresh.bridge()->deviceAtPosition(0);
	REQUIRE(freshId != kNoInstance);
	CHECK(fresh.bridge()->fieldAt(freshId, kEnableControl) == 0.0f);
}

TEST_CASE("a .clap bundle directory is one plugin file: found by its bundle path and loaded through its executable") {
	ScanOnly scanOnly;
	Desk desk;
	// A BUNDLE AS macOS BUILDS ONE: Contents/Info.plist naming the executable, Contents/MacOS/<it>. (The executable here is the probe, which this platform can load.)
	const std::filesystem::path bundle = desk.search() / "Bundled.clap";
	std::filesystem::create_directories(bundle / "Contents" / "MacOS");
	std::ofstream(bundle / "Contents" / "Info.plist") << "<?xml version=\"1.0\"?><plist><dict><key>CFBundleName</key><string>x</string><key>CFBundleExecutable</key><string>RealName</string></dict></plist>";
	const std::string exe = placeProbe(kProbePath, bundle / "Contents" / "MacOS" / "RealName");
	CHECK(hosting::resolveModuleFile(bundle.string()) == exe);
	CHECK(hosting::resolveModuleFile(exe) == exe); // a plain file is itself
	Directory d(desk, { desk.search() });
	d.directory->scan();
	REQUIRE(d.directory->offered().size() == 1);
	CHECK(d.directory->offered()[0].path == bundle.string()); // named by the bundle, not by what is inside it
	CHECK(d.scanner->askedAbout(bundle.string()) == 1);
	hosting::setPluginDirectoryForTest(d.directory.get());
	DeviceBox device;
	REQUIRE(device.load(bodyNaming(probe::kPluginId, "")));
	CHECK_MESSAGE(device.status().active, device.status().error);
	// WITHOUT THE PLIST KEY THE BUNDLE'S OWN NAME IS THE EXECUTABLE'S; with no such file there is nothing to load.
	const std::filesystem::path plain = desk.search(1) / "Plain.clap";
	std::filesystem::create_directories(plain / "Contents" / "MacOS");
	CHECK(hosting::resolveModuleFile(plain.string()).empty());
	const std::string named = placeProbe(kProbePath, plain / "Contents" / "MacOS" / "Plain");
	CHECK(hosting::resolveModuleFile(plain.string()) == named);
}

TEST_CASE("CLAP_PATH is split on the platform's separator and its folders are searched after the standard ones") {
#if defined(_WIN32)
	const char sep = ';';
#else
	const char sep = ':';
#endif
	const char* before = std::getenv("CLAP_PATH");
	const std::string saved = before != nullptr ? before : "";
	const std::string extra = std::string("/one/clap") + sep + "/two/clap" + sep + sep; // an empty entry is ignored
	::setenv("CLAP_PATH", extra.c_str(), 1);
	const std::vector<std::filesystem::path> paths = hosting::clapSearchPaths();
	if (before != nullptr) {
		::setenv("CLAP_PATH", saved.c_str(), 1);
	}
	else {
		::unsetenv("CLAP_PATH");
	}
	REQUIRE(paths.size() >= 2);
	CHECK(paths[paths.size() - 2] == std::filesystem::path("/one/clap"));
	CHECK(paths.back() == std::filesystem::path("/two/clap"));
	// THE STANDARD FOLDERS PER OS come first: Linux ~/.clap and /usr/lib/clap, macOS /Library/Audio/Plug-Ins/CLAP and the user's, Windows %COMMONPROGRAMFILES%\CLAP and %LOCALAPPDATA%\Programs\Common\CLAP.
	CHECK(paths.size() > 2);
}

TEST_CASE("a sentinel left by a scan that died blocklists its file at the next start, on every platform") {
	// THE CRASH SENTINEL NEEDS NO fork AND NO SIGNAL: it is a file written before a plugin file is opened. A process that died leaves it; this writes what such a process leaves.
	Desk desk;
	const std::string crashed = placeProbe(kProbePath, desk.search() / "crashed.clap");
	const int64_t mtime = static_cast<int64_t>(std::filesystem::last_write_time(crashed).time_since_epoch().count());
	const hosting::DirectoryPaths paths = desk.paths({ desk.search() });
	std::filesystem::create_directories(paths.sentinelFile.parent_path());
	std::ofstream(paths.sentinelFile) << crashed << '\t' << mtime << "\t2\n"; // the format of a sentinel written while the plugin's code runs (generation 2)
	Directory d(desk, { desk.search() });
	REQUIRE(d.directory->blocked().size() == 1);
	CHECK(d.directory->blocked()[0].path == crashed);
	CHECK(d.directory->blocked()[0].reason.find("crashed") != std::string::npos);
	CHECK_FALSE(std::filesystem::exists(paths.sentinelFile));
	d.directory->scan();
	CHECK(d.scanner->askedAbout(crashed) == 0); // never opened again until it changes
}

TEST_CASE("an older build's sentinel and crash entries are retried once; a user's own block stays; a scan waiting for the main thread leaves no sentinel") {
	constexpr const char* kDeadScanReason = "the process ended while this file was being scanned (it most likely crashed)";
	// THE OLD BUILD WROTE THE SENTINEL BEFORE THE HAND-OFF, so a host that ended while the scan waited named a file nothing had opened; four such files were blocklisted on one machine.
	Desk desk;
	const char* names[] = { "hd.clap", "gated.clap", "lincoln.clap", "nap.clap" };
	std::vector<std::string> four;
	for (const char* n : names) {
		four.push_back(placeProbe(kProbePath, desk.search() / n));
	}
	const std::string mine = placeProbe(kProbePath, desk.search() / "mine.clap");
	const std::string fresh = placeProbe(kProbePath, desk.search() / "fresh.clap");
	const auto mtimeOf = [](const std::string& f) { return static_cast<int64_t>(std::filesystem::last_write_time(f).time_since_epoch().count()); };
	const hosting::DirectoryPaths paths = desk.paths({ desk.search() });
	std::filesystem::create_directories(paths.blocklistFile.parent_path());
	std::filesystem::create_directories(paths.sentinelFile.parent_path());
	{
		std::ofstream out(paths.blocklistFile);
		for (const std::string& f : four) {
			out << "block\t" << f << '\t' << mtimeOf(f) << '\t' << kDeadScanReason << '\n'; // no generation: an older build's
		}
		out << "block\t" << mine << '\t' << mtimeOf(mine) << "\tthe user said so\n"; // a user's own block, also without one
		out << "block\t" << fresh << '\t' << mtimeOf(fresh) << '\t' << kDeadScanReason << "\t2\n"; // a true crash of this build
	}
	std::ofstream(paths.sentinelFile) << four[0] << '\t' << mtimeOf(four[0]) << '\n'; // an older build's sentinel
	{
		Directory d(desk, { desk.search() });
		const std::vector<hosting::BlockedFile> blocked = d.directory->blocked();
		REQUIRE(blocked.size() == 2);
		CHECK(d.directory->blockedReasonFor(mine) == "the user said so");
		CHECK(d.directory->blockedReasonFor(fresh) == kDeadScanReason);
		for (const std::string& f : four) {
			CHECK(d.directory->blockedReasonFor(f).empty());
		}
		CHECK_FALSE(std::filesystem::exists(paths.sentinelFile)); // consumed, and it blocklisted nothing
		d.directory->scan();
		for (const std::string& f : four) {
			CHECK(d.scanner->askedAbout(f) == 1); // retried
		}
		CHECK(d.scanner->askedAbout(mine) == 0);
		CHECK(d.scanner->askedAbout(fresh) == 0);
	}
#if defined(__linux__)
	// A SCAN THAT ONLY WAITS FOR THE MAIN THREAD NAMES NOTHING: the sentinel exists from the open to the end of it, on the thread that opens.
	std::filesystem::remove(paths.blocklistFile);
	std::filesystem::remove(paths.cacheFile);
	hosting::setHostingEnabled(true);
	Directory d(desk, { desk.search() });
	std::atomic<int> seen { 0 };
	std::atomic<int> named { 0 };
	d.scanner->onAsk = [&](const std::string& path) {
		++seen;
		std::ifstream in(paths.sentinelFile);
		std::string line;
		std::getline(in, line);
		if (line.rfind(path + "\t", 0) == 0) {
			++named;
		}
	};
	d.directory->scanInBackground();
	std::this_thread::sleep_for(std::chrono::milliseconds(300));
	CHECK_FALSE(std::filesystem::exists(paths.sentinelFile)); // waiting: no plugin code has run, and nothing is named
	CHECK(seen.load() == 0);
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
	while (d.directory->scanProgress().running && std::chrono::steady_clock::now() < deadline) {
		if (!d.directory->service()) {
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
	}
	d.directory->waitForScan();
	CHECK(seen.load() == 6);
	CHECK(named.load() == 6); // each open ran inside the sentinel
	CHECK_FALSE(std::filesystem::exists(paths.sentinelFile)); // and it is gone once the open ends
#endif
}

TEST_CASE("a clean scan leaves no sentinel behind, so the next start blocklists nothing and still lists the plugin") {
	Desk desk;
	const std::filesystem::path dir = desk.search();
	placeProbe(kProbePath, dir / "good.clap");
	{
		Directory d(desk, { dir });
		d.directory->scan();
		CHECK_FALSE(std::filesystem::exists(desk.root / "cache" / "plugin-scan.sentinel"));
	}
	Directory next(desk, { dir });
	CHECK(next.directory->blocked().empty());
	CHECK(next.directory->offered().size() == 1);
}

TEST_CASE("a body naming an id the scan found loads that plugin, from the file the scan found, whatever path the body carries") {
	ScanOnly scanOnly;
	Desk desk;
	const std::string file = placeProbe(kProbePath, desk.search() / "found.clap");
	Directory d(desk, { desk.search() });
	d.directory->scan();
	hosting::setPluginDirectoryForTest(d.directory.get());

	DeviceBox device;
	REQUIRE(device.load(bodyNaming(probe::kPluginId, "/nowhere/at/all.clap"))); // the saved path is a hint, here a wrong one
	REQUIRE(device.status().active);
	CHECK_FALSE(device.status().missing);
	const auto* guest = dynamic_cast<const hosting::ClapGuest*>(fx::plugin::hostedForTest(device.storage()));
	REQUIRE(guest != nullptr);
	CHECK(guest->path() == file);
	CHECK(guest->pluginId() == probe::kPluginId);
}

TEST_CASE("when several files offer an id, the first search path wins, then the path bytewise") {
	ScanOnly scanOnly;
	Desk desk;
	// B holds a.clap; A holds z.clap and y.clap. The search paths are listed A then B: A's files come first whatever their names, y before z.
	const std::string inB = placeProbe(kProbePath, desk.search(1) / "a.clap");
	const std::string inAz = placeProbe(kProbePath, desk.search(0) / "z.clap");
	const std::string inAy = placeProbe(kProbePath, desk.search(0) / "y.clap");
	Directory d(desk, { desk.search(0), desk.search(1) });
	d.directory->scan();
	const std::vector<std::string> order = d.directory->filesOffering(probe::kPluginId);
	REQUIRE(order.size() == 3);
	CHECK(order[0] == inAy);
	CHECK(order[1] == inAz);
	CHECK(order[2] == inB);
	CHECK(d.directory->offered().size() == 1); // one row per id, from the first file
	CHECK(d.directory->offered()[0].path == inAy);
	hosting::setPluginDirectoryForTest(d.directory.get());
	DeviceBox device;
	REQUIRE(device.load(bodyNaming(probe::kPluginId, "")));
	const auto* guest = dynamic_cast<const hosting::ClapGuest*>(fx::plugin::hostedForTest(device.storage()));
	REQUIRE(guest != nullptr);
	CHECK(guest->path() == inAy);
}

TEST_CASE("a body naming an id no scanned file offers is the placeholder, with the reason, and keeps its bytes") {
	ScanOnly scanOnly;
	Desk desk;
	placeProbe(kProbePath, desk.search() / "found.clap");
	Directory d(desk, { desk.search() });
	d.directory->scan();
	hosting::setPluginDirectoryForTest(d.directory.get());
	DeviceBox device;
	const std::vector<uint8_t> body = bodyNaming("test.feathers.nobody.has.this", "/somewhere.clap");
	REQUIRE(device.load(body));
	const fx::plugin::Status status = device.status();
	CHECK_FALSE(status.active);
	CHECK(status.missing);
	CHECK(status.error.find("test.feathers.nobody.has.this") != std::string_view::npos);
	CHECK(status.error.find("no plugin file the scan found offers it") != std::string_view::npos);
	CHECK(device.save() == body);
}

TEST_CASE("a body's path outside the search paths is never opened, even when it holds a valid plugin with that id") {
	ScanOnly scanOnly;
	Desk desk;
	placeProbe(kProbePath, desk.search() / "inside.clap"); // a scan finds this one only, and it does not offer the id asked for below
	const std::string outside = placeProbe(FEATHERS_CLAP_OTHER_PATH, desk.root / "outside-the-search-paths.clap");
	Directory d(desk, { desk.search() });
	d.directory->scan();
	hosting::setPluginDirectoryForTest(d.directory.get());
	// THE OUTSIDE FILE HOLDS "test.feathers.probe.other" AND IS A VALID PLUGIN; the body names it by id and carries its path.
	DeviceBox device;
	REQUIRE(device.load(bodyNaming("test.feathers.probe.other", outside)));
	CHECK_FALSE(device.status().active);
	CHECK(device.status().missing);
	CHECK(device.status().error.find(outside) != std::string_view::npos); // said, as the path it was saved from
	CHECK(device.raw() == nullptr);
#if defined(__linux__)
	CHECK_FALSE(mapped(outside)); // this process never opened it
#endif
}

TEST_CASE("third-party plugins off: nothing is scanned and no plugin file is opened") {
	ScanOnly scanOnly;
	Desk desk;
	const std::string file = placeProbe(kProbePath, desk.search() / "found.clap");
	Directory d(desk, { desk.search() });
	hosting::setPluginDirectoryForTest(d.directory.get());
	hosting::setHostingEnabled(false);
	hosting::applyHostingPreference(false);
	d.directory->scanInBackground(); // the product's road
	d.directory->rescan();
	d.directory->waitForScan();
	hosting::setHostingEnabled(true);
	CHECK(d.scanner->asked.empty());
	CHECK(d.directory->everything().empty());
	CHECK(ui::currentPluginOffer().empty());
#if defined(__linux__)
	CHECK_FALSE(mapped(file)); // the file was never opened
#endif
	// AND THE PLUGIN'S ENTRY WAS NEVER INITIALISED (read from the image, which this read maps).
	CHECK(probeCounter(file, "feathers_probe_entry_inits") == 0);
}

TEST_CASE("turning third-party plugins on starts the scan and offers what it found") {
	ScanOnly scanOnly;
	Desk desk;
	const std::string file = placeProbe(kProbePath, desk.search() / "found.clap");
	Directory d(desk, { desk.search() });
	hosting::setPluginDirectoryForTest(d.directory.get());
	hosting::setHostingEnabled(false);
	const char* before = std::getenv("FEATHERS_NO_PLUGIN_SCAN");
	const std::string saved = before != nullptr ? before : "";
	::unsetenv("FEATHERS_NO_PLUGIN_SCAN"); // the sandbox sets it; this case is about the scan the switch starts
	hosting::switchHosting(true);
	d.directory->waitForScan();
	if (before != nullptr) {
		::setenv("FEATHERS_NO_PLUGIN_SCAN", saved.c_str(), 1);
	}
	CHECK(d.scanner->askedAbout(file) == 1);
	REQUIRE(ui::currentPluginOffer().plugins.size() == 1);
	// AND TURNING IT OFF STOPS OFFERING AT ONCE.
	hosting::switchHosting(false);
	CHECK(ui::currentPluginOffer().empty());
	hosting::setHostingEnabled(true);
}

TEST_CASE("a patch holding a hosted plugin loaded while hosting is off is the placeholder and re-saves byte for byte") {
	ScanOnly scanOnly;
	Desk desk;
	placeProbe(kProbePath, desk.search() / "found.clap");
	Directory d(desk, { desk.search() });
	d.directory->scan();
	hosting::setPluginDirectoryForTest(d.directory.get());
	fx::plugin::Body body;
	body.format = fx::plugin::kFormatClap;
	body.id = probe::kPluginId;
	body.path = "/was/here.clap";
	body.blob = { 1, 2, 3, 4, 5 };
	fx::plugin::Binding b;
	b.id = probe::kGainParamId;
	body.bindings = { b };
	std::vector<uint8_t> bytes;
	REQUIRE(fx::plugin::encodeBody(body, &bytes));
	hosting::setHostingEnabled(false);
	{
		DeviceBox device;
		REQUIRE(device.load(bytes));
		CHECK_FALSE(device.status().active);
		CHECK(device.status().missing);
		CHECK(device.status().error.find("turned off") != std::string_view::npos);
		CHECK(device.save() == bytes);
	}
	hosting::setHostingEnabled(true);
	// ON AGAIN: the same bytes load the plugin.
	DeviceBox on;
	REQUIRE(on.load(bytes));
	CHECK_MESSAGE(on.status().active, on.status().error);
}

TEST_CASE("the preference off: a scanned plugin is not loaded, and the device says why") {
	ScanOnly scanOnly;
	Desk desk;
	placeProbe(kProbePath, desk.search() / "found.clap");
	Directory d(desk, { desk.search() });
	d.directory->scan();
	hosting::setPluginDirectoryForTest(d.directory.get());
	hosting::setHostingEnabled(false);
	DeviceBox device;
	const bool took = device.load(bodyNaming(probe::kPluginId, ""));
	hosting::setHostingEnabled(true);
	REQUIRE(took);
	CHECK_FALSE(device.status().active);
	CHECK(device.status().error.find("turned off") != std::string_view::npos);
	CHECK(device.status().error.find("Settings") != std::string_view::npos); // and says where to turn it on
}

namespace {

constexpr const char* kOtherId = "test.feathers.probe.other";   // probe.cpp's second build
[[maybe_unused]] constexpr const char* kSecondId = "test.feathers.probe.second"; // the pair file's second plugin
constexpr const char* kDeadScanReason = "the process ended while this file was being scanned (it most likely crashed)";

/// WHAT A SCAN THAT DIED LEAVES: the sentinel naming the file it was reading, by path and mtime.
void leaveSentinel(const Desk& desk, const std::string& file) {
	std::ofstream(desk.root / "cache" / "plugin-scan.sentinel", std::ios::trunc)
	    << file << '\t' << static_cast<int64_t>(std::filesystem::last_write_time(file).time_since_epoch().count()) << "\t2\n";
}

std::set<std::string> idsFrom(const hosting::PluginDirectory& directory, const std::string& path) {
	std::set<std::string> ids;
	for (const hosting::PluginInfo& p : directory.everything()) {
		if (p.path == path) {
			ids.insert(p.id);
		}
	}
	return ids;
}

/// A DEVICE'S OUTPUT FOR A CONSTANT 1.0: the probe's default gain is 0.5, a placeholder passes it dry.
float outputForOne(DeviceBox& device) {
	std::array<float, 64> l;
	std::array<float, 64> r;
	l.fill(1.0f);
	r.fill(1.0f);
	device.process(l.data(), r.data(), static_cast<int>(l.size()));
	CHECK(l.back() == r.back());
	return l.back();
}

std::string guestPathOf(DeviceBox& device) {
	const auto* guest = dynamic_cast<const hosting::ClapGuest*>(fx::plugin::hostedForTest(device.storage()));
	return guest != nullptr ? guest->path() : std::string {};
}

/// A SCAN HELD AT ONE FILE until the case lets it go.
struct Gate {
	std::mutex mutex;
	std::condition_variable moved;
	bool reached = false;
	bool open = false;
	void holdHere() {
		std::unique_lock lock(mutex);
		reached = true;
		moved.notify_all();
		moved.wait(lock, [this] { return open; });
	}
	[[nodiscard]] bool waitUntilReached() {
		std::unique_lock lock(mutex);
		return moved.wait_for(lock, std::chrono::seconds(30), [this] { return reached; });
	}
	void release() {
		std::lock_guard lock(mutex);
		open = true;
		moved.notify_all();
	}
};

void clickCentre(ui::SettingsScreen& screen, const visage::Bounds& b) {
	visage::MouseEvent e;
	e.position = { b.x() + b.width() * 0.5f, b.y() + b.height() * 0.5f };
	screen.mouseDown(e);
}

} // namespace

TEST_CASE("a blocklisted plugin file is never loaded by id: not from a patch - not from a menu pick - not after a rescan race - and the device says why and where to clear it") {
	ScanOnly scanOnly;
	Desk desk;
	const std::string file = placeProbe(kProbePath, desk.search() / "found.clap");
	Directory d(desk, { desk.search() });
	d.directory->scan();
	hosting::setPluginDirectoryForTest(d.directory.get());
	REQUIRE(d.directory->offered().size() == 1);
	// THE MENU WAS OPENED WITH THE PLUGIN OFFERED; THEN THE FILE IS BLOCKLISTED: the pick races it.
	const ui::PluginOffer offered = ui::currentPluginOffer();
	REQUIRE(offered.plugins.size() == 1);
	const std::filesystem::path cacheFile = desk.root / "cache" / "plugin-scan.cache";
	std::string staleCache;
	{
		std::ifstream in(cacheFile);
		std::stringstream ss;
		ss << in.rdbuf();
		staleCache = ss.str(); // the cache as it stood when the file was still a plugin
	}
	REQUIRE_FALSE(staleCache.empty());
	const uint32_t inits = probeCounter(file, "feathers_probe_entry_inits");
	const uint32_t created = probeCounter(file, "feathers_probe_plugins_created");
	d.directory->block(file, "it took the process down");
	CHECK(ui::currentPluginOffer().plugins.empty());             // nothing is offered any more (a Retry row for the file remains)
	CHECK(d.directory->filesOffering(probe::kPluginId).empty()); // and nothing is loadable by id
	const std::vector<uint8_t> bytes = ui::pluginBodyFor(offered.plugins[0]); // the pick that was already on its way (path hint = the blocklisted file)
	{
		DeviceBox device;
		REQUIRE(device.load(bytes));
		CHECK_FALSE(device.status().active);
		CHECK(device.status().missing);
		CHECK(device.status().error.find("its file is on the plugin blocklist (it took the process down); clear it with Retry on the Plugin Locations page in Settings") != std::string_view::npos);
		// THE PLACEHOLDER'S FACE: that it is blocked, which file, why, and where to clear it.
		const fx::plugin::FaceInfo face = fx::plugin::faceInfo(device.storage());
		CHECK(face.status == std::string("plugin blocked: ") + probe::kPluginId);
		CHECK(face.notice == "found.clap: it took the process down. Clear it in Settings, Plugin Locations.");
		CHECK(outputForOne(device) == 1.0f); // dry
		CHECK(device.save() == bytes);       // the body is kept
	}
	CHECK(d.scanner->askedAbout(file) == 1); // read once by the scan before it was blocklisted, never again
	// A CACHE OLDER THAN THE BLOCKLIST (another instance wrote it): the cache still lists the file, the blocklist names it: the next start does not offer or load it either.
	std::ofstream(cacheFile, std::ios::trunc) << staleCache;
	{
		Directory later(desk, { desk.search() });
		CHECK(later.directory->blocked().size() == 1);
		CHECK(later.directory->offered().empty());
		CHECK(later.directory->everything().empty());
		CHECK(later.directory->filesOffering(probe::kPluginId).empty());
		REQUIRE(later.directory->folders().size() == 1);
		CHECK(later.directory->folders()[0].plugins == 0);
		hosting::setPluginDirectoryForTest(later.directory.get());
		DeviceBox device;
		REQUIRE(device.load(bytes));
		CHECK_FALSE(device.status().active);
		CHECK(device.save() == bytes);
		// THE FILE WAS NOT TOUCHED BY EITHER LOAD: no entry initialised, no plugin made.
		CHECK(probeCounter(file, "feathers_probe_entry_inits") == inits);
		CHECK(probeCounter(file, "feathers_probe_plugins_created") == created);
		// TAKEN OFF THE LIST, THE OLD CACHE'S WORD IS NOT ENOUGH: it is offered again once a scan has read it.
		REQUIRE(later.directory->unblock(file));
		CHECK(later.directory->filesOffering(probe::kPluginId).empty());
		later.directory->scan();
		CHECK(later.scanner->askedAbout(file) == 1);
	}
	// CLEARING THE ENTRY AND SCANNING BRINGS IT BACK.
	hosting::setPluginDirectoryForTest(d.directory.get());
	REQUIRE(d.directory->unblock(file));
	d.directory->scan();
	REQUIRE(d.directory->filesOffering(probe::kPluginId).size() == 1);
	DeviceBox again;
	REQUIRE(again.load(bytes));
	CHECK_MESSAGE(again.status().active, again.status().error);
	CHECK(fx::plugin::faceInfo(again.storage()).notice.empty());
}

TEST_CASE("a file blocklisted while a scan runs is neither offered nor loaded when the scan ends") {
	ScanOnly scanOnly;
	Desk desk;
	const std::string a = placeProbe(kProbePath, desk.search() / "a.clap");
	const std::string b = placeProbe(FEATHERS_CLAP_OTHER_PATH, desk.search() / "b.clap");
	Directory d(desk, { desk.search() });
	hosting::setPluginDirectoryForTest(d.directory.get());
	// a.clap HAS BEEN READ AND IS WAITING TO BE LISTED when it is blocklisted, as the scan reaches b.clap.
	d.scanner->onAsk = [&](const std::string& path) {
		if (path == b) {
			d.directory->block(a, "blocklisted mid-scan");
		}
	};
	d.directory->scan();
	CHECK(d.directory->filesOffering(probe::kPluginId).empty());
	CHECK(idsFrom(*d.directory, a).empty());
	CHECK(idsFrom(*d.directory, b) == std::set<std::string> { kOtherId });
	CHECK(ui::currentPluginOffer().plugins.size() == 1);
	DeviceBox device;
	REQUIRE(device.load(bodyNaming(probe::kPluginId, a)));
	CHECK_FALSE(device.status().active);
	CHECK(device.status().error.find("blocklisted mid-scan") != std::string_view::npos);
}

TEST_CASE("a blocklisted file is never read again by a start, a scan or a rescan: only retry or clear all reads it") {
	Desk desk;
	const std::string bad = placeProbe(kProbePath, desk.search() / "bad.clap");
	const std::string worse = placeProbe(FEATHERS_CLAP_OTHER_PATH, desk.search() / "worse.clap");
	const std::string good = placeProbe(FEATHERS_CLAP_PAIR_PATH, desk.search() / "good.clap");
	{
		Directory first(desk, { desk.search() });
		first.directory->scan();
	}
	leaveSentinel(desk, bad);
	Directory d(desk, { desk.search() });
	d.directory->block(worse, "a second one");
	d.directory->scan();
	d.directory->scan(true);
	d.directory->rescan();
	d.directory->waitForScan();
	CHECK(d.scanner->askedAbout(bad) == 0);
	CHECK(d.scanner->askedAbout(worse) == 0);
	CHECK(d.scanner->askedAbout(good) == 2); // the two forced scans: the case's scans did run
	{
		Directory later(desk, { desk.search() });
		later.directory->scan(true);
		CHECK(later.scanner->askedAbout(bad) == 0);
		CHECK(later.scanner->askedAbout(worse) == 0);
		CHECK(later.directory->blocked().size() == 2);
	}
	// RETRY: that file alone is read, and nothing already listed is read again.
	REQUIRE(d.directory->retry(bad));
	d.directory->waitForScan();
	CHECK(d.scanner->askedAbout(bad) == 1);
	CHECK(d.scanner->askedAbout(worse) == 0);
	CHECK(d.scanner->askedAbout(good) == 2);
	CHECK(d.directory->blocked().size() == 1);
	CHECK(idsFrom(*d.directory, bad) == std::set<std::string> { probe::kPluginId });
	CHECK_FALSE(d.directory->retry(bad)); // not on the list
	// CLEAR ALL reads what is on the list.
	d.directory->block(bad, "again");
	REQUIRE(d.directory->blocked().size() == 2);
	d.directory->clearBlocked();
	d.directory->waitForScan();
	CHECK(d.directory->blocked().empty());
	CHECK(d.scanner->askedAbout(worse) == 1);
	CHECK(d.scanner->askedAbout(bad) == 2);
	CHECK(d.scanner->askedAbout(good) == 2);
}

namespace {
/// A SCANNER THAT WAITS on the test between files, so the scan can be looked at while it runs.
class GatedScanner final : public hosting::FileScanner {
public:
	std::mutex m;
	std::condition_variable cv;
	size_t allowed = 0;
	size_t started = 0;
	bool scan(const std::string&, std::vector<hosting::PluginInfo>*, std::string* error) override {
		std::unique_lock lock(m);
		++started;
		cv.notify_all();
		cv.wait(lock, [&] { return started <= allowed; });
		*error = "not a plugin";
		return false;
	}
	void waitFor(size_t n) {
		std::unique_lock lock(m);
		cv.wait_for(lock, std::chrono::seconds(30), [&] { return started >= n; });
	}
	void allow(size_t n) {
		{
			std::lock_guard lock(m);
			allowed = n;
		}
		cv.notify_all();
	}
};
} // namespace

TEST_CASE("a scan of many files reports how far it has got and the status line says so") {
	Desk desk;
	for (int i = 0; i < 3; ++i) {
		std::ofstream(desk.search() / ("f" + std::to_string(i) + ".clap")) << "x";
	}
	auto gated = std::make_unique<GatedScanner>();
	GatedScanner* gate = gated.get();
	hosting::PluginDirectory directory(desk.paths({ desk.search() }), std::move(gated));
	directory.load();
	CHECK_FALSE(directory.scanProgress().running);
	CHECK_FALSE(directory.scanFinished());
	CHECK(directory.statusLine().empty());
	std::thread scanner([&] { directory.scan(); });
	gate->waitFor(1); // the first file is being read: 0 of 3 done
	CHECK(directory.scanProgress().running);
	CHECK(directory.scanProgress().total == 3);
	CHECK(directory.scanProgress().done == 0);
	CHECK(directory.statusLine() == "Scanning plugins: 0 of 3 files");
	gate->allow(1); // the first finishes; the second starts and waits
	gate->waitFor(2);
	CHECK(directory.scanProgress().done == 1);
	CHECK(directory.statusLine() == "Scanning plugins: 1 of 3 files");
	gate->allow(3);
	scanner.join();
	CHECK_FALSE(directory.scanProgress().running);
	CHECK(directory.scanProgress().done == 3);
	CHECK(directory.scanFinished());
	CHECK(directory.statusLine().empty());
}

namespace {
/// A SCANNER THAT READS IN THIS PROCESS AND SAYS WHICH ROAD IT TAKES, as the helper scanner does.
class RoadScanner final : public hosting::FileScanner {
public:
	explicit RoadScanner(std::string road) : inner_(hosting::makeInProcessScanner()), road_(std::move(road)) {}
	bool scan(const std::string& path, std::vector<hosting::PluginInfo>* out, std::string* error) override { return inner_->scan(path, out, error); }
	std::string road() const override { return road_; }

private:
	std::unique_ptr<hosting::FileScanner> inner_;
	std::string road_;
};
} // namespace

TEST_CASE("the locations page's status line says which road the files were read by, when there is one to say") {
	Desk desk;
	placeProbe(kProbePath, desk.search() / "a.clap");
	hosting::PluginDirectory directory(desk.paths({ desk.search() }), std::make_unique<RoadScanner>("a helper process"));
	directory.load();
	hosting::setPluginDirectoryForTest(&directory);
	directory.scan();
	CHECK(ui::SettingsScreen::locationStatusLine() == "Scan finished: 1 plugin in 1 file. Files read by a helper process.");
	hosting::setPluginDirectoryForTest(nullptr);
}

TEST_CASE("the locations page's status line is the scan's progress while it runs and then what it found, and the page is told to redraw as it moves") {
	Desk desk;
	const std::string a = placeProbe(kProbePath, desk.search() / "a.clap");
	const std::string b = placeProbe(FEATHERS_CLAP_OTHER_PATH, desk.search() / "b.clap");
	placeProbe(FEATHERS_CLAP_PAIR_PATH, desk.search() / "c.clap"); // two plugins
	Directory d(desk, { desk.search() });
	hosting::setPluginDirectoryForTest(d.directory.get());
	CHECK(ui::SettingsScreen::locationStatusLine() == ui::SettingsScreen::kLocationsIntroText);
	d.directory->scan();
	CHECK(ui::SettingsScreen::locationStatusLine() == "Scan finished: 4 plugins in 3 files.");
	d.directory->block(a, "no");
	CHECK(ui::SettingsScreen::locationStatusLine() == "Scan finished: 3 plugins in 2 files; 1 file blocked.");

	// THE PRODUCT'S ROAD, in the background, with the page up: it is told to redraw when the scan moves and when it ends, and not otherwise.
	ui::SettingsScreen screen;
	screen.setBounds(0, 0, 900, 700);
	screen.showLocations(true);
	CHECK(screen.pollScanStatus()); // first asked
	CHECK_FALSE(screen.pollScanStatus());
	Gate gate;
	MainThreadStandIn mainThread(*d.directory);
	d.scanner->onAsk = [&](const std::string& path) {
		if (path == b) {
			gate.holdHere();
		}
	};
	d.directory->rescan();
	CHECK(d.directory->scanProgress().running); // at once, before the thread has got anywhere
	REQUIRE(gate.waitUntilReached());
	CHECK(ui::SettingsScreen::locationStatusLine() == "Scanning plugins: 1 of 3 files"); // a.clap, blocked, is counted and passed over
	CHECK(screen.pollScanStatus());
	CHECK_FALSE(screen.pollScanStatus());
	gate.release();
	d.directory->waitForScan();
	CHECK(screen.pollScanStatus());
	CHECK(ui::SettingsScreen::locationStatusLine() == "Scan finished: 3 plugins in 2 files; 1 file blocked.");
}

TEST_CASE("a scan asked for while one runs follows it: a file added meanwhile is listed") {
	Desk desk;
	const std::string a = placeProbe(kProbePath, desk.search() / "a.clap");
	Directory d(desk, { desk.search() });
	Gate gate;
	MainThreadStandIn mainThread(*d.directory);
	d.scanner->onAsk = [&](const std::string& path) {
		if (path == a) {
			gate.holdHere();
		}
	};
	d.directory->scanInBackground();
	REQUIRE(gate.waitUntilReached());
	const std::string late = placeProbe(FEATHERS_CLAP_OTHER_PATH, desk.search() / "late.clap"); // after the folders were listed
	d.directory->scanInBackground();
	gate.release();
	d.directory->waitForScan();
	CHECK(d.scanner->askedAbout(late) == 1);
	CHECK(d.scanner->askedAbout(a) == 1);
	CHECK(idsFrom(*d.directory, late) == std::set<std::string> { kOtherId });
	CHECK_FALSE(d.directory->scanProgress().running);
	CHECK_FALSE(d.directory->scanning());
}

TEST_CASE("after a scan that died the locations page names the blocked file and why: retry reads that file alone, and clear all empties the list") {
	Desk desk;
	const std::string crash = placeProbe(kProbePath, desk.search() / "crash.clap");
	const std::string other = placeProbe(FEATHERS_CLAP_OTHER_PATH, desk.search() / "other.clap");
	leaveSentinel(desk, crash);
	Directory d(desk, { desk.search() });
	hosting::setPluginDirectoryForTest(d.directory.get());
	ui::SettingsScreen screen;
	screen.setBounds(0, 0, 900, 700);
	screen.showLocations(true);
	std::vector<ui::SettingsScreen::BlockedRow> rows = ui::SettingsScreen::blockedRows();
	REQUIRE(rows.size() == 1);
	CHECK(rows[0].path == crash);
	CHECK(rows[0].title == "crash.clap  in " + desk.search().string());
	CHECK(rows[0].reason == kDeadScanReason);
	// THE BLOCKED FILE SITS ABOVE THE FOLDERS, its RETRY inside its row, and CLEAR ALL beside RESCAN without touching BACK.
	CHECK(screen.locationRowBounds(0).y() >= screen.locationBlockedBounds(0).bottom());
	CHECK(screen.locationRetryBounds(0).y() >= screen.locationBlockedBounds(0).y());
	CHECK(screen.locationRetryBounds(0).bottom() <= screen.locationBlockedBounds(0).bottom());
	CHECK(screen.locationClearBounds().x() >= screen.locationRescanBounds().right());
	CHECK(screen.locationClearBounds().right() <= screen.locationBackBounds().x());

	d.directory->block(other, "a second one");
	rows = ui::SettingsScreen::blockedRows();
	REQUIRE(rows.size() == 2);
	CHECK(rows[1].path == other);
	CHECK(screen.locationRowBounds(0).y() >= screen.locationBlockedBounds(1).bottom());
	clickCentre(screen, screen.locationRetryBounds(0));
	d.directory->waitForScan();
	CHECK(d.scanner->askedAbout(crash) == 1);
	CHECK(d.scanner->askedAbout(other) == 0);
	rows = ui::SettingsScreen::blockedRows();
	REQUIRE(rows.size() == 1);
	CHECK(rows[0].path == other);
	CHECK(screen.locationsPageShown());
	CHECK_FALSE(screen.retryBlocked(1));
	clickCentre(screen, screen.locationClearBounds());
	d.directory->waitForScan();
	CHECK(ui::SettingsScreen::blockedRows().empty());
	CHECK(d.scanner->askedAbout(other) == 1);
	CHECK(d.scanner->askedAbout(crash) == 1);
	// WITH NOTHING BLOCKED THERE IS NO SUCH BUTTON: its place takes no click.
	clickCentre(screen, screen.locationClearBounds());
	d.directory->waitForScan();
	CHECK(d.scanner->asked.size() == 2);
}

TEST_CASE("a rescan while a hosted plugin runs lists the added, changed and removed files, and loads the changed file's new plugin") {
	ScanOnly scanOnly;
	Desk desk;
	const std::string running = placeProbe(kProbePath, desk.search() / "running.clap");
	const std::string changing = placeProbe(FEATHERS_CLAP_OTHER_PATH, desk.search() / "changing.clap");
	const std::string added = (desk.search() / "added.clap").string();
	Directory d(desk, { desk.search() });
	hosting::setPluginDirectoryForTest(d.directory.get());
	d.directory->scan();
	DeviceBox device;
	REQUIRE(device.load(bodyNaming(probe::kPluginId, "")));
	REQUIRE(guestPathOf(device) == running);
	const hosting::HostedPlugin* const instance = fx::plugin::hostedForTest(device.storage());
	CHECK(outputForOne(device) == 0.5f);
	{
		DeviceBox old; // the file about to change has been loaded in this process
		REQUIRE(old.load(bodyNaming(kOtherId, "")));
		REQUIRE(guestPathOf(old) == changing);
	}

	// AN UPDATE REPLACES changing.clap (another file takes its name, with a later mtime), and added.clap appears.
	const std::filesystem::file_time_type before = std::filesystem::last_write_time(changing);
	const std::string staged = placeProbe(FEATHERS_CLAP_PAIR_PATH, desk.search() / "changing.new");
	std::filesystem::last_write_time(staged, before + std::chrono::seconds(5));
#if defined(_WIN32)
	std::filesystem::rename(changing, changing + ".replaced"); // a loaded file cannot be written over there
#endif
	std::filesystem::rename(staged, changing);
	placeProbe(FEATHERS_CLAP_OTHER_PATH, added);
	d.directory->rescan();
	d.directory->waitForScan();
	CHECK(idsFrom(*d.directory, running) == std::set<std::string> { probe::kPluginId });
	CHECK(idsFrom(*d.directory, added) == std::set<std::string> { kOtherId });
#if defined(_WIN32)
	// A MAPPED FILE ANSWERS FOR ITS PATH UNTIL THE PROCESS ENDS THERE: the updated one keeps what was read from the image held, and is read at the next start.
	CHECK(idsFrom(*d.directory, changing) == std::set<std::string> { kOtherId });
	CHECK(d.directory->filesOffering(kOtherId) == std::vector<std::string> { added, changing });
#else
	CHECK(idsFrom(*d.directory, changing) == std::set<std::string> { probe::kPluginId, kSecondId });
	CHECK(d.directory->filesOffering(kOtherId) == std::vector<std::string> { added });
	{
		DeviceBox fresh;
		REQUIRE(fresh.load(bodyNaming(kSecondId, "")));
		REQUIRE_MESSAGE(fresh.status().active, fresh.status().error);
		CHECK(guestPathOf(fresh) == changing);
		CHECK(fx::plugin::hostedForTest(fresh.storage())->pluginId() == kSecondId);
	}

#endif

	// added.clap IS TAKEN AWAY: gone from the listing.
	takeAway(added);
	d.directory->rescan();
	d.directory->waitForScan();
	CHECK(idsFrom(*d.directory, added).empty());
#if !defined(_WIN32)
	// AND NOTHING ELSE OFFERS ITS PLUGIN: a body naming it is the placeholder.
	CHECK(d.directory->filesOffering(kOtherId).empty());
	DeviceBox gone;
	REQUIRE(gone.load(bodyNaming(kOtherId, added)));
	CHECK(gone.status().error.find("no plugin file the scan found offers it") != std::string_view::npos);
#endif

	// THE RUNNING PLUGIN WAS NOT DISTURBED: the same instance, still processing at its gain.
	CHECK(fx::plugin::hostedForTest(device.storage()) == instance);
	CHECK(device.status().active);
	CHECK(outputForOne(device) == 0.5f);
}

TEST_CASE("a scanned plugin added by the fx lane's own road (add the device, then file its body) is that plugin once the lane is provisioned, and it processes audio") {
	ScanOnly scanOnly;
	Desk desk;
	placeProbe(kProbePath, desk.search() / "found.clap");
	Directory d(desk, { desk.search() });
	d.directory->scan();
	hosting::setPluginDirectoryForTest(d.directory.get());
	const ui::PluginOffer offer = ui::currentPluginOffer();
	REQUIRE(offer.plugins.size() == 1);

	ParamSet params;
	Synth synth { params };
	ParamBridge bridge;
	synth.activate(kRate, 4096);
	synth.setCatalogue(hostCatalogue());
	std::vector<float> l(100, 0.0f);
	std::vector<float> r(100, 0.0f);
	const auto blocks = [&](int n) {
		for (int i = 0; i < n; ++i) {
			(void)publishEditorLanes(bridge, params, synth);
			(void)synth.provisionDevices(bridge.chainState(), bridge.publishedChains().sequence(), &bridge.fxBodies());
			synth.render(l.data(), r.data(), 100);
		}
	};
	// THE ORDER THE LANE'S PICK USES (`FxLane::addMenuForTest`): the device is added, and in the same call its body is filed; nothing provisions in between (the lane's
	// pick and the provisioning are both on the main thread), so the device is first built from the body. A body filed AFTER a provision would not be loaded: that is the bad order.
	const size_t slot = bridge.addFxDevice(fx::plugin::kTraits.tag);
	REQUIRE(slot < kMaxFxSlots);
	const DeviceInstanceId made = bridge.fxDeviceAt(slot);
	const std::vector<uint8_t> body = ui::pluginBodyFor(offer.plugins[0]);
	REQUIRE(bridge.fxBodies().store(made, body.data(), body.size()));
	bridge.refresh();
	blocks(2);
	synth.noteOn(0, 60, 1, 1.0);
	blocks(20);

	const rack::RackEngine& e = synth.laneForTest().engineForTest();
	void* storage = e.slotAtLane(e.slotOf(made)).storage.get();
	REQUIRE(storage != nullptr);
	const fx::plugin::Status status = fx::plugin::statusForTest(storage);
	CHECK_MESSAGE(status.active, status.error);
	CHECK_FALSE(status.missing);
	const auto* guest = dynamic_cast<const hosting::ClapGuest*>(fx::plugin::hostedForTest(storage));
	REQUIRE(guest != nullptr);
	CHECK(guest->pluginId() == probe::kPluginId);
	// IT PROCESSED: the probe counts the pieces it was handed.
	CHECK(reportOf(guest->raw()).process > 0);
}

TEST_CASE("a folder the user added is scanned like the standard ones: its plugin is found and loadable by id - a folder not listed is not looked in - and a missing folder is reported") {
	ScanOnly scanOnly;
	Desk desk;
	const std::filesystem::path standard = desk.search(0);
	const std::filesystem::path mine = desk.search(1);
	const std::filesystem::path unlisted = desk.search(2);
	const std::filesystem::path missing = desk.root / "no-such-folder";
	const std::string inMine = placeProbe(kProbePath, mine / "mine.clap");
	placeProbe(FEATHERS_CLAP_OTHER_PATH, unlisted / "unlisted.clap"); // a valid plugin, in a folder nobody listed
	Directory d(desk, { standard });
	d.directory->setUserFolders({ mine, missing });
	d.directory->scan();

	// ITS PLUGIN IS FOUND, from the user's folder, and a device naming the id loads it.
	REQUIRE(d.directory->offered().size() == 1);
	CHECK(d.directory->offered()[0].id == probe::kPluginId);
	CHECK(d.directory->filesOffering(probe::kPluginId) == std::vector<std::string> { inMine });
	hosting::setPluginDirectoryForTest(d.directory.get());
	{
		DeviceBox device;
		REQUIRE(device.load(bodyNaming(probe::kPluginId, "")));
		CHECK_MESSAGE(device.status().active, device.status().error);
	}
	// A FOLDER THAT IS NOT LISTED IS NOT LOOKED IN: its valid plugin is neither offered nor loadable, whatever path a body carries.
	CHECK(d.directory->filesOffering("test.feathers.probe.other").empty());
	CHECK(d.scanner->askedAbout((unlisted / "unlisted.clap").string()) == 0);
	{
		DeviceBox device;
		REQUIRE(device.load(bodyNaming("test.feathers.probe.other", (unlisted / "unlisted.clap").string())));
		CHECK_FALSE(device.status().active);
		CHECK(device.status().missing);
	}
	// THE FOLDERS AS THE PAGE LISTS THEM: standard first, then the user's; the missing one is said to be missing, not dropped.
	const std::vector<hosting::PluginDirectory::FolderInfo> folders = d.directory->folders();
	REQUIRE(folders.size() == 3);
	CHECK_FALSE(folders[0].user);
	CHECK(folders[0].exists);
	CHECK(folders[0].plugins == 0);
	CHECK(folders[1].user);
	CHECK(folders[1].path == mine);
	CHECK(folders[1].exists);
	CHECK(folders[1].readable);
	CHECK(folders[1].plugins == 1);
	CHECK(folders[2].path == missing);
	CHECK_FALSE(folders[2].exists);

	// TAKING THE FOLDER AWAY: nothing it held is offered or loaded from that moment, and a rescan forgets the files.
	d.directory->setUserFolders({ missing });
	CHECK(d.directory->offered().empty());
	CHECK(d.directory->filesOffering(probe::kPluginId).empty());
	{
		DeviceBox device;
		REQUIRE(device.load(bodyNaming(probe::kPluginId, "")));
		CHECK_FALSE(device.status().active);
		CHECK(device.status().missing);
	}
	d.directory->scan(true);
	CHECK(d.directory->everything().empty());
	CHECK(d.directory->folders().size() == 2);
}

TEST_CASE("the user's plugin folders survive a restart in the editor's preferences - and are in neither a patch nor a preset") {
	Desk desk;
	const char* before = std::getenv("XDG_CONFIG_HOME");
	const std::string saved = before != nullptr ? before : "";
	::setenv("XDG_CONFIG_HOME", (desk.root / "config").string().c_str(), 1);
	const std::vector<std::filesystem::path> folders { "/music/plugins one", "/music/odd#name\\two" };
	{
		EditorPrefs prefs;
		prefs.load();
		ui::storePluginFolders(prefs, folders);
	}
	{
		EditorPrefs fresh; // a new process: nothing but the file
		fresh.load();
		CHECK(ui::pluginFoldersIn(fresh) == folders);
		// AND HANDED TO THE DIRECTORY AT START.
		Directory d(desk, { desk.search(0) });
		hosting::setPluginDirectoryForTest(d.directory.get());
		ui::applyPluginFolders(fresh);
		CHECK(d.directory->userFolders() == folders);
	}
	if (before != nullptr) {
		::setenv("XDG_CONFIG_HOME", saved.c_str(), 1);
	}
	else {
		::unsetenv("XDG_CONFIG_HOME");
	}
}

//================================================================================================//
// HOST SLOTS ON A HOSTED PLUGIN'S CONTROLS                                                        //
//================================================================================================//

namespace {

/// THE STANDALONE RACK OWNING ITS POOL (`RackBridge::HostSlots::OwnPool`) holding a Plugin device built from a body that names the probe with its gain parameter bound to the bank's
/// first control. The plugin is found by the scan, as in a release build.
struct SlotRig {
	rack::RackEngine engine;
	std::unique_ptr<rack::RackBridge> top;
	std::vector<float> l = std::vector<float>(64, 0.0f);
	std::vector<float> r = std::vector<float>(64, 0.0f);
	DeviceInstanceId dev = kNoInstance;

	explicit SlotRig(bool bound = true, device::Catalogue catalogue = kPluginCatalogue) : engine(rack::kRackAxes, catalogue) {
		engine.prepare(kRate, 4096);
		top = std::make_unique<rack::RackBridge>(engine, nullptr, rack::RackBridge::HostSlots::OwnPool);
		fx::plugin::Body body;
		body.format = fx::plugin::kFormatClap;
		body.id = probe::kPluginId;
		if (bound) {
			fx::plugin::Binding b;
			b.id = probe::kGainParamId;
			body.bindings = { b };
		}
		std::vector<uint8_t> bytes;
		REQUIRE(fx::plugin::encodeBody(body, &bytes));
		dev = top->addDeviceWithBody(fx::plugin::kTraits.tag, bytes.data(), bytes.size());
		REQUIRE(dev != kNoInstance);
		settle();
	}
	void* storage() { return engine.slotAtLane(engine.slotOf(dev)).storage.get(); }
	const clap_plugin* plugin() {
		const auto* g = dynamic_cast<const hosting::ClapGuest*>(fx::plugin::hostedForTest(storage()));
		REQUIRE(g != nullptr);
		return g->raw();
	}
	void block() {
		top->drain();
		std::fill(l.begin(), l.end(), 0.1f);
		std::fill(r.begin(), r.end(), 0.1f);
		engine.processStereo(l.data(), r.data(), 64, backplane::unknownBlock());
		top->publish(engine);
	}
	/// THE HOST'S BEAT: the device's own message-thread service, then the pool's visit.
	void visit() {
		fx::plugin::kAudioOps.service(storage());
		(void)top->serviceHostSlots();
	}
	void settle() {
		for (int i = 0; i < 3; ++i) {
			block();
			visit();
		}
	}
	rack::SlotOwner& owner() { return *top->hostSlots(); }
};

/// WHAT THE DAW IS TOLD A SLOT IS CALLED: the pool's own label for it.
std::string slotLabel(SlotRig& rig, uint32_t slot) { return rig.owner().pool().target(slot).label; }

} // namespace

TEST_CASE("a touch on a bound bank control gives it a host slot named for the plugin's parameter") {
	ScanOnly scanOnly;
	Desk desk;
	placeProbe(kProbePath, desk.search() / "found.clap");
	Directory d(desk, { desk.search() });
	d.directory->scan();
	hosting::setPluginDirectoryForTest(d.directory.get());
	SlotRig rig;
	CHECK(rig.top->hostSlotOf(rig.dev, kBank0).state == device::HostSlotStatus::State::Unslotted);
	rig.top->touchControl(rig.dev, kBank0);
	const device::HostSlotStatus status = rig.top->hostSlotOf(rig.dev, kBank0);
	REQUIRE(status.state == device::HostSlotStatus::State::Recent);
	// THE DAW READS "<plugin name>: <parameter name>", with nothing in front: no device name, never the bank's "A01".
	CHECK(slotLabel(rig, status.slot) == "Feathers Test Probe: Gain");
	CHECK(rig.owner().pool().target(status.slot).key == "a01");
	CHECK(rig.owner().pool().target(status.slot).tag == std::string(fx::plugin::kTraits.tag));
}

TEST_CASE("a route's destination names a bound plugin control by the plugin's own parameter name, the text the card and the DAW show; an unbound control keeps the bank's name; the position stays") {
	ScanOnly scanOnly;
	Desk desk;
	placeProbe(kProbePath, desk.search() / "found.clap");
	Directory d(desk, { desk.search() });
	d.directory->scan();
	hosting::setPluginDirectoryForTest(d.directory.get());
	SlotRig rig;
	const std::string unbound = rig.top->destinationName(backplane::Destination::control(rig.dev, kBank0 + 5)); // control 5 is bound to nothing
	REQUIRE(unbound.rfind("Plugin A06", 0) == 0);
	const std::string tail = unbound.substr(std::string("Plugin A06").size()); // whatever the bridge adds for the device's place
	const std::string bound = rig.top->destinationName(backplane::Destination::control(rig.dev, kBank0));
	CHECK(bound == "Gain" + tail);
	// the card's own text for the row is the same string
	const fx::plugin::ParamRow* row = fx::plugin::paramRow(rig.storage(), 0);
	REQUIRE(row != nullptr);
	CHECK(bound == row->name + tail);
}

TEST_CASE("an unbound bank control takes no host slot and says why") {
	ScanOnly scanOnly;
	Desk desk;
	placeProbe(kProbePath, desk.search() / "found.clap");
	Directory d(desk, { desk.search() });
	d.directory->scan();
	hosting::setPluginDirectoryForTest(d.directory.get());
	SlotRig rig;
	const uint64_t generation = rig.owner().pool().generation();
	rig.top->touchControl(rig.dev, kBank0 + 5); // control 5 is bound to nothing
	const device::HostSlotStatus status = rig.top->hostSlotOf(rig.dev, kBank0 + 5);
	CHECK_FALSE(status.slotted());
	CHECK_FALSE(status.canExpose);
	std::string displaced;
	CHECK_FALSE(rig.top->exposeToHost(rig.dev, kBank0 + 5, &displaced));
	CHECK(rig.owner().pool().generation() == generation);
	// THE REFUSAL IS THE DEVICE'S, from its row, with a reason.
	const char* why = rig.top->recordForTest().slotRefusalOf(rig.dev, kBank0 + 5);
	REQUIRE(why != nullptr);
	CHECK(std::string(why).find("bound to no parameter") != std::string::npos);
	// AND THE BOUND ONE IS NOT REFUSED.
	CHECK(rig.top->recordForTest().slotRefusalOf(rig.dev, kBank0) == nullptr);
}

TEST_CASE("a DAW write to the slot moves the base and reaches the plugin as param_value in its units") {
	ScanOnly scanOnly;
	Desk desk;
	placeProbe(kProbePath, desk.search() / "found.clap");
	Directory d(desk, { desk.search() });
	d.directory->scan();
	hosting::setPluginDirectoryForTest(d.directory.get());
	SlotRig rig;
	std::string displaced;
	REQUIRE(rig.top->exposeToHost(rig.dev, kBank0, &displaced));
	rig.settle();
	const device::HostSlotStatus status = rig.top->hostSlotOf(rig.dev, kBank0);
	REQUIRE(status.state == device::HostSlotStatus::State::Pinned);
	const probe::Report before = reportOf(rig.plugin());
	// THE HOST'S AUTOMATION: normalised 0.15 on the slot. The control spans 0..1 over the plugin's 0..2, so the plugin hears 0.3.
	REQUIRE(rig.owner().onHostValue(status.slot, 0.15));
	rig.block();
	rig.visit();
	rig.block();
	const probe::Report after = reportOf(rig.plugin());
	CHECK(after.gain == doctest::Approx(0.15 * (probe::kGainMax - probe::kGainMin) + probe::kGainMin).epsilon(1e-6));
	CHECK(after.valueEvents > before.valueEvents);
	CHECK(rig.top->fieldAt(rig.dev, kBank0) == doctest::Approx(0.15f));
}

TEST_CASE("the caption a host reads follows a rebinding and the plugin's own rename and the pool's generation moves") {
	ScanOnly scanOnly;
	Desk desk;
	placeProbe(kProbePath, desk.search() / "found.clap");
	Directory d(desk, { desk.search() });
	d.directory->scan();
	hosting::setPluginDirectoryForTest(d.directory.get());
	SlotRig rig;
	std::string displaced;
	REQUIRE(rig.top->exposeToHost(rig.dev, kBank0, &displaced));
	const uint32_t slot = rig.top->hostSlotOf(rig.dev, kBank0).slot;
	CHECK(slotLabel(rig, slot) == "Feathers Test Probe: Gain");

	// THE PLUGIN RENAMES THE PARAMETER AND SAYS SO (`params.rescan`): the beat reads it again and the slot is renamed.
	uint64_t generation = rig.owner().pool().generation();
	probeExt(rig.plugin()).renameGain(rig.plugin(), "Level");
	rig.visit();
	CHECK(slotLabel(rig, slot) == "Feathers Test Probe: Level");
	CHECK(rig.owner().pool().generation() > generation);

	// THE CONTROL IS BOUND TO ANOTHER PARAMETER (the body names the stepped Mode): the same slot is now called for it.
	generation = rig.owner().pool().generation();
	fx::plugin::Body body;
	body.format = fx::plugin::kFormatClap;
	body.id = probe::kPluginId;
	fx::plugin::Binding b;
	b.id = probe::kModeParamId;
	body.bindings = { b };
	std::vector<uint8_t> bytes;
	REQUIRE(fx::plugin::encodeBody(body, &bytes));
	REQUIRE(fx::plugin::kBodyOps.loadState(rig.storage(), bytes.data(), bytes.size()));
	rig.visit();
	CHECK(slotLabel(rig, slot) == "Feathers Test Probe: Mode");
	CHECK(rig.owner().pool().generation() > generation);
}

TEST_CASE("two devices of one plugin number their slot names by position and a player's name for a device wins") {
	ScanOnly scanOnly;
	Desk desk;
	placeProbe(kProbePath, desk.search() / "found.clap");
	Directory d(desk, { desk.search() });
	d.directory->scan();
	hosting::setPluginDirectoryForTest(d.directory.get());
	SlotRig rig;
	std::string displaced;
	REQUIRE(rig.top->exposeToHost(rig.dev, kBank0, &displaced));
	const uint32_t first = rig.top->hostSlotOf(rig.dev, kBank0).slot;
	CHECK(slotLabel(rig, first) == "Feathers Test Probe: Gain");

	// A SECOND DEVICE OF THE SAME PLUGIN, after the first: both names now carry their chain position, the one pinned before included.
	fx::plugin::Body body;
	body.format = fx::plugin::kFormatClap;
	body.id = probe::kPluginId;
	fx::plugin::Binding b;
	b.id = probe::kModeParamId;
	body.bindings = { b };
	std::vector<uint8_t> bytes;
	REQUIRE(fx::plugin::encodeBody(body, &bytes));
	const DeviceInstanceId second = rig.top->addDeviceWithBody(fx::plugin::kTraits.tag, bytes.data(), bytes.size());
	REQUIRE(second != kNoInstance);
	for (int i = 0; i < 3; ++i) {
		rig.block();
		rig.visit();
		fx::plugin::kAudioOps.service(rig.engine.slotAtLane(rig.engine.slotOf(second)).storage.get());
	}
	REQUIRE(rig.top->exposeToHost(second, kBank0, &displaced));
	const uint32_t other = rig.top->hostSlotOf(second, kBank0).slot;
	CHECK(slotLabel(rig, first) == "Feathers Test Probe 1: Gain");
	CHECK(slotLabel(rig, other) == "Feathers Test Probe 2: Mode");

	// THE PLAYER'S OWN NAME replaces the plugin's, unnumbered; the other keeps its number.
	REQUIRE(rig.top->setUserName(second, "Crunch"));
	rig.visit();
	CHECK(slotLabel(rig, other) == "Crunch: Mode");
	CHECK(slotLabel(rig, first) == "Feathers Test Probe 1: Gain");

	// ONE LEAVES: the survivor is alone and its number goes.
	rig.top->removeDevice(second);
	rig.settle();
	CHECK(slotLabel(rig, first) == "Feathers Test Probe: Gain");
}

TEST_CASE("a plugin inside a rack names its slot with the rack and the plugin and no device name between") {
	ScanOnly scanOnly;
	Desk desk;
	placeProbe(kProbePath, desk.search() / "found.clap");
	Directory d(desk, { desk.search() });
	d.directory->scan();
	hosting::setPluginDirectoryForTest(d.directory.get());
	SlotRig rig(false, device::Catalogue { nullptr, [](void*, const char* tag) { return deviceForTag(tag); } });
	const DeviceInstanceId holder = rig.top->addDevice(std::string(composite::kTraits.tag).c_str());
	REQUIRE(holder != kNoInstance);
	rig.settle();
	rack::RackBridge* inner = rack::bridgeOf(rig.top->containerSurfaceOf(holder));
	REQUIRE(inner != nullptr);
	fx::plugin::Body body;
	body.format = fx::plugin::kFormatClap;
	body.id = probe::kPluginId;
	fx::plugin::Binding b;
	b.id = probe::kGainParamId;
	body.bindings = { b };
	std::vector<uint8_t> bytes;
	REQUIRE(fx::plugin::encodeBody(body, &bytes));
	const DeviceInstanceId nested = inner->addDeviceWithBody(fx::plugin::kTraits.tag, bytes.data(), bytes.size());
	REQUIRE(nested != kNoInstance);
	rack::RackEngine* engine = rack::engineOf(rig.top->containerSurfaceOf(holder));
	REQUIRE(engine != nullptr);
	for (int i = 0; i < 4; ++i) {
		rig.block();
		(void)rig.top->serviceHostSlots();
		fx::plugin::kAudioOps.service(engine->slotAtLane(engine->slotOf(nested)).storage.get());
	}
	std::string displaced;
	REQUIRE(inner->exposeToHost(nested, kBank0, &displaced));
	const uint32_t slot = inner->hostSlotOf(nested, kBank0).slot;
	CHECK(slotLabel(rig, slot) == std::string(composite::kTraits.name) + " \xc2\xb7 Feathers Test Probe: Gain");
}

namespace {

/// ALL SIXTEEN CONTROLS BOUND: control 0 to the probe's gain, the others to parameters the probe does not have (kept for the save, driving nothing).
void loadFullBank(SlotRig& rig) {
	fx::plugin::Body body;
	body.format = fx::plugin::kFormatClap;
	body.id = probe::kPluginId;
	for (uint32_t k = 0; k < fx::plugin::kBankSize; ++k) {
		fx::plugin::Binding b;
		b.id = k == 0 ? probe::kGainParamId : 1000u + k;
		b.name = "p" + std::to_string(k);
		b.modulatable = true;
		body.bindings.push_back(b);
	}
	std::vector<uint8_t> bytes;
	REQUIRE(fx::plugin::encodeBody(body, &bytes));
	REQUIRE(fx::plugin::kBodyOps.loadState(rig.storage(), bytes.data(), bytes.size()));
	rig.settle();
}

} // namespace


// A RESTING CONTROL (a parameter given its control by the host and taken by nobody) is a mirror: it drives nothing, and the plugin's own state is its truth.
TEST_CASE("a resting control drives nothing and follows the plugin and a patch's resting control takes what the plugin holds rather than its row") {
	setGuestPath(kProbePath);
	std::vector<uint8_t> body;
	{
		rack::InnerChain chain { rack::kRackAxes };
		chain.prepare(kRate, 4096);
		chain.adopt(kPluginCatalogue);
		const size_t lane = seatPlugin(chain);
		const DeviceInstanceId id = idIn(chain, lane);
		const clap_plugin* plugin = rawIn(chain, lane);
		const auto beat = [&] {
			runBlock(chain);
			service(chain, lane);
			chain.bridge()->drain();
		};
		beat();
		CHECK(chain.bridge()->fieldAt(id, kBank0) == doctest::Approx(0.25f)); // the gain's 0.5 of 0 .. 2
		emitValue(plugin, probe::kGainParamId, 1.5);
		beat();
		beat();
		CHECK(chain.bridge()->fieldAt(id, kBank0) == doctest::Approx(0.75f));
		// A ROW WRITTEN UNDER IT SAYS NOTHING TO THE PLUGIN, and is not what the patch means by it.
		chain.bridge()->setField(id, kBank0, 0.1f);
		beat();
		beat();
		const probe::Report rep = reportOf(plugin);
		CHECK(rep.valueEvents == 0);
		CHECK(rep.modEvents == 0);
		CHECK(rep.gain == 1.5);
		CHECK(chain.bridge()->fieldAt(id, kBank0) == 0.1f);
		body = saveChain(chain);
	}
	rack::InnerChain fresh { rack::kRackAxes };
	fresh.prepare(kRate, 4096);
	fresh.adopt(kPluginCatalogue);
	REQUIRE(fresh.loadState(body.data(), body.size()));
	const size_t lane = firstLane(fresh);
	const DeviceInstanceId id = idIn(fresh, lane);
	runBlock(fresh); // before any beat
	fx::plugin::Binding got;
	REQUIRE(fx::plugin::bindingOf(storageIn(fresh, lane), 0, &got));
	CHECK(got.resting);
	service(fresh, lane);
	fresh.bridge()->drain();
	runBlock(fresh);
	// THE NEW PLUGIN HOLDS WHAT ITS OWN STATE GAVE IT (the probe's state keeps no gain, so its default): the patch's row, 0.1, was never sent over it.
	const probe::Report rep = reportOf(rawIn(fresh, lane));
	CHECK(rep.valueEvents == 0);
	CHECK(rep.gain == probe::kGainDefault);
	CHECK(fresh.bridge()->fieldAt(id, kBank0) == doctest::Approx(0.25f));
}

// A PLUGIN THAT TAKES A LOADED STATE ON ITS NEXT FLUSH OR BLOCK, and asks its host for the flush (the specification lets it: a plugin whose state is applied on its audio thread does):
// the probe in state mode 2 holds the gain its state gave it, unapplied, until the exchange.
TEST_CASE("a patch loaded while no block runs shows the values its plugin took from the state once the service beat has flushed it, never the defaults it held before") {
	hosting::Module module;
	std::string error;
	REQUIRE_MESSAGE(module.open(kProbePath, error), error);
	const auto stateMode = reinterpret_cast<void (*)(uint32_t)>(module.symbol("feathers_probe_state_mode"));
	REQUIRE(stateMode != nullptr);
	struct Reset {
		void (*mode)(uint32_t);
		~Reset() { mode(0); }
	} reset { stateMode };
	stateMode(2);
	setGuestPath(kProbePath);
	std::vector<uint8_t> body;
	{
		rack::InnerChain chain { rack::kRackAxes };
		chain.prepare(kRate, 4096);
		chain.adopt(kPluginCatalogue);
		const size_t lane = seatPlugin(chain);
		const DeviceInstanceId id = idIn(chain, lane);
		const clap_plugin* plugin = rawIn(chain, lane);
		const auto beat = [&] {
			runBlock(chain);
			service(chain, lane);
			chain.bridge()->drain();
		};
		beat();
		emitValue(plugin, probe::kGainParamId, 1.5);
		beat();
		beat();
		CHECK(chain.bridge()->fieldAt(id, kBank0) == doctest::Approx(0.75f));
		body = saveChain(chain);
	}
	rack::InnerChain fresh { rack::kRackAxes };
	fresh.prepare(kRate, 4096);
	fresh.adopt(kPluginCatalogue);
	REQUIRE(fresh.loadState(body.data(), body.size()));
	const size_t lane = firstLane(fresh);
	const DeviceInstanceId id = idIn(fresh, lane);
	const clap_plugin* plugin = rawIn(fresh, lane);
	// NO BLOCK RUNS (the engine is stopped): the plugin still holds its default, and has asked to be flushed.
	CHECK(reportOf(plugin).gain == probe::kGainDefault);
	// THE SERVICE BEAT ANSWERS THE ASK once the audio has not (kFlushAfter), by the plugin's own exchange.
	std::this_thread::sleep_for(std::chrono::milliseconds(250));
	service(fresh, lane);
	fresh.bridge()->drain();
	service(fresh, lane);
	fresh.bridge()->drain();
	const probe::Report rep = reportOf(plugin);
	CHECK(rep.flushes >= 1u);
	CHECK(rep.gain == 1.5);
	CHECK(rep.valueEvents == 0);
	CHECK(fresh.bridge()->fieldAt(id, kBank0) == doctest::Approx(0.75f));
}

// ---------------------------------------------------------------------------------------------------------------------------------------------------------------------
// THE SILENCE GATE OF A HOSTED PLUGIN (hosting/silence_gate.h): a third-party plugin that rings on at a floor nobody hears is written as exact zeros once its input has been
// silent for its reported tail, no event has gone to it, and its output has stayed below -130 dBFS for a second more; the host's own rule (exact silence decides) is untouched.
// ---------------------------------------------------------------------------------------------------------------------------------------------------------------------
namespace {

constexpr int kGateFrames = 512;
/// THE PLUGIN IS RUN IN PIECES of the tick window, and the gate decides after each: the hold is 750 pieces of 64 samples, the piece that completes it is the first written as zeros.
constexpr int kPiece = device::kTickWindow;
constexpr int kHoldPieces = static_cast<int>(kRate) / kPiece;

struct GateRig {
	rack::InnerChain chain { rack::kRackAxes };
	size_t lane = 0;
	DeviceInstanceId id = kNoInstance;
	const clap_plugin* plugin = nullptr;
	void* storage = nullptr;
	std::vector<float> out;

	GateRig() {
		setGuestPath(kProbePath);
		chain.prepare(kRate, 4096);
		chain.adopt(kPluginCatalogue);
		lane = seatPlugin(chain);
		id = idIn(chain, lane);
		plugin = rawIn(chain, lane);
		storage = storageIn(chain, lane);
	}
	/// `blocks` blocks through the chain on the audio thread's stand-in, a sine of `amplitude` in (0: exact silence in); the samples are kept in `out`.
	void run(int blocks, double amplitude = 0.0) {
		std::vector<float> in;
		out.clear();
		runOnAudioThread(chain, blocks, kGateFrames, in, out, amplitude);
	}
};

/// THE FIRST SAMPLE FROM WHICH EVERY LATER SAMPLE IS EXACT ZERO (the size when the last one is not).
size_t firstZeroFrom(const std::vector<float>& out) {
	size_t first = out.size();
	while (first > 0 && out[first - 1] == 0.0f) {
		--first;
	}
	return first;
}

} // namespace

TEST_CASE("a hosted plugin ringing at a floor below the threshold is written as exact zeros once a second has passed, and is still being run") {
	GateRig rig;
	probeExt(rig.plugin).ring(rig.plugin, 1.0e-8, 1.0, 0); // a constant floor, as a dither or a denormal-sized recirculation leaves
	rig.run(300);
	const size_t first = firstZeroFrom(rig.out);
	CAPTURE(first);
	CHECK(first == static_cast<size_t>((kHoldPieces - 1) * kPiece));
	for (size_t i = 0; i < first; ++i) {
		CHECK(rig.out[i] == 1.0e-8f); // the floor itself, passed whole until the gate closes
	}
	CHECK_FALSE(fx::plugin::kAudioOps.holdsTail(rig.storage));
	// THE PLUGIN KEEPS RUNNING BEHIND THE CLOSED GATE: every piece reached it.
	CHECK(reportOf(rig.plugin).process == static_cast<uint32_t>(300 * kGateFrames / kPiece));
}

TEST_CASE("the gate waits for the plugin's reported tail and then the hold: it closes after tail plus hold, not at the longer of the two") {
	GateRig rig;
	probeExt(rig.plugin).setTail(rig.plugin, 96000, true); // two seconds
	probeExt(rig.plugin).ring(rig.plugin, 1.0e-8, 1.0, 0);
	rig.run(1, 0.8); // the input sounds in block 0
	CHECK(*std::max_element(rig.out.begin(), rig.out.end()) > 0.1f);
	rig.run(400);
	const size_t first = firstZeroFrom(rig.out);
	CAPTURE(first);
	// The tail (96000 samples of silence) is spent in piece 1499, which ends on it; the hold is counted from that piece, 750 pieces, the last of which is the first zero.
	CHECK(first == static_cast<size_t>((96000 / kPiece - 1 + kHoldPieces - 1) * kPiece));
	CHECK(rig.out[first - 1] == 1.0e-8f);
}

TEST_CASE("a decaying tail keeps the gate open until it has crossed the threshold and then for the hold") {
	GateRig rig;
	probeExt(rig.plugin).ring(rig.plugin, 1.0e-3, 0.97, 0); // 3 % less every piece
	rig.run(300);
	// 1e-3 * 0.97^k first falls below 3.16e-7 at piece 265 (0.97^264 = 3.22e-4, 0.97^265 = 3.12e-4), and the hold counts from that piece.
	constexpr int kCross = 265;
	CHECK(rig.out[kCross * kPiece - 1] >= hosting::kSilenceGateThreshold);
	CHECK(rig.out[kCross * kPiece] < hosting::kSilenceGateThreshold);
	CHECK(rig.out[kCross * kPiece] > 0.0f);
	const size_t first = firstZeroFrom(rig.out);
	CAPTURE(first);
	CHECK(first == static_cast<size_t>((kCross + kHoldPieces - 1) * kPiece));
	CHECK(rig.out[first - 1] > 0.0f); // still the plugin's own, however small
}

TEST_CASE("a plugin that sustains above the threshold by design keeps the gate open for ever, and one that reports an infinite tail does too") {
	{
		GateRig rig;
		probeExt(rig.plugin).ring(rig.plugin, 1.0e-3, 1.0, 0);
		rig.run(600);
		for (const float p : rig.out) {
			CHECK(p >= 0.99e-3f);
		}
	}
	{
		GateRig rig;
		probeExt(rig.plugin).setTail(rig.plugin, 0xFFFFFFFFu, true);
		probeExt(rig.plugin).ring(rig.plugin, 1.0e-8, 1.0, 0);
		rig.run(600);
		for (const float p : rig.out) {
			CHECK(p == 1.0e-8f);
		}
	}
}

TEST_CASE("a plugin that wakes by itself behind a closed gate is heard from its first sample: that block is passed whole") {
	GateRig rig;
	probeExt(rig.plugin).ring(rig.plugin, 1.0e-8, 1.0, 0); // a floor: the gate closes at 47936
	rig.run(200);
	REQUIRE(firstZeroFrom(rig.out) == static_cast<size_t>((kHoldPieces - 1) * kPiece));
	// THE PLUGIN WAKES BY ITSELF, on no input and no event: its output rises to 1e-3 at the start of the next block.
	probeExt(rig.plugin).ring(rig.plugin, 1.0e-3, 1.0, 0);
	rig.run(20);
	for (const float s : rig.out) {
		CHECK(s == 1.0e-3f); // the onset is not chopped, first sample included, and the gate stays open
	}
}

TEST_CASE("input opens a closed gate and the block that carries it is passed whole, then the gate closes again after the hold") {
	GateRig rig;
	probeExt(rig.plugin).ring(rig.plugin, 1.0e-8, 1.0, 0);
	rig.run(200);
	REQUIRE(rig.out.back() == 0.0f);
	rig.run(1, 0.8);
	for (int i = 0; i < kGateFrames; ++i) {
		const double t = static_cast<double>(i) / kRate;
		CHECK(rig.out[static_cast<size_t>(i)] == doctest::Approx(0.4 * std::sin(2.0 * std::numbers::pi * 440.0 * t) + 1.0e-8).epsilon(1.0e-5));
	}
	rig.run(200);
	CHECK(rig.out[0] == 1.0e-8f);
	CHECK(firstZeroFrom(rig.out) == static_cast<size_t>((kHoldPieces - 1) * kPiece));
	// AN INPUT FAR BELOW THE THRESHOLD IS STILL AN INPUT: the plugin's output stays under it, and the gate stays open for as long as the input is not exactly silent.
	rig.run(200);
	REQUIRE(rig.out.back() == 0.0f);
	rig.run(200, 1.0e-9);
	CHECK(*std::min_element(rig.out.begin(), rig.out.end()) > 0.0f);
	CHECK(*std::max_element(rig.out.begin(), rig.out.end()) < hosting::kSilenceGateThreshold);

}

TEST_CASE("an event sent to the plugin opens a closed gate for its block") {
	GateRig rig;
	probeExt(rig.plugin).ring(rig.plugin, 1.0e-8, 1.0, 0);
	REQUIRE(fx::plugin::acquireControl(rig.storage, probe::kGainParamId) == 0);
	rig.run(200);
	REQUIRE(rig.out.back() == 0.0f);
	const uint32_t before = reportOf(rig.plugin).valueEvents;
	service(rig.chain, rig.lane);
	rig.chain.bridge()->setField(rig.id, kBank0, 0.9f);
	rig.chain.bridge()->drain();
	rig.run(1);
	CHECK(reportOf(rig.plugin).valueEvents > before); // the value reached the plugin in that block
	CHECK(rig.out[0] == 1.0e-8f);                     // and the first piece was passed, not silenced
	rig.run(3);
	CHECK(rig.out.front() == 1.0e-8f);                // and the hold starts over
}

// WRITTEN BY AN EARLIER BUILD OF THE HOST, whose bank had sixteen controls given only on asking (read here, never regenerated): Mode on control 0 set to 2 and
// pinned to a host slot, the gain on control 1 set to 1.2 with a source routed onto it at 0.25.
TEST_CASE("a rack an earlier build saved with a bank of sixteen loads with its values route and pin and its other parameters are given the next controls") {
	hosting::Module module;
	std::string error;
	REQUIRE_MESSAGE(module.open(kProbePath, error), error);
	const auto say = reinterpret_cast<void (*)(uint32_t)>(module.symbol("feathers_probe_extra_params"));
	REQUIRE(say != nullptr);
	say(1); // a parameter the file has no control for
	std::ifstream file(std::string(FEATHERS_BANK_PATCH_DIR) + "/bank16_public.rack", std::ios::binary);
	std::string text { std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>() };
	REQUIRE_FALSE(text.empty());
	// THE EARLIER BUILD'S FILE, then this build's own save of what it loaded.
	for (const int round : { 1, 2 }) {
		CAPTURE(round);
		setGuestPath(kProbePath);
		rack::RackPatch patch;
		rack::LoadReport report;
		REQUIRE(rack::parseRackText(text, &patch, &report));
		rack::RackEngine engine(rack::kRackAxes, kPluginCatalogue);
		engine.prepare(kRate, 4096);
		rack::RackBridge top(engine, nullptr, rack::RackBridge::HostSlots::OwnPool);
		const rack::LoadReport loaded = top.loadPatch(patch);
		for (size_t kind = 0; kind < rack::LoadReport::kKinds; ++kind) {
			CAPTURE(kind);
			CHECK(loaded.countOf(static_cast<rack::LoadReport::Kind>(kind)) == 0u);
		}
		const DeviceInstanceId id = top.deviceAtPosition(0);
		const DeviceInstanceId ramp = top.deviceAtPosition(1);
		REQUIRE(ramp != kNoInstance);
		std::vector<float> l(64, 0.1f);
		std::vector<float> r(64, 0.1f);
		void* storage = nullptr;
		for (int i = 0; i < 12; ++i) {
			top.drain();
			engine.processStereo(l.data(), r.data(), 64, backplane::unknownBlock());
			top.publish(engine);
			const size_t at = engine.slotOf(id);
			storage = engine.slotAtLane(at).storage.get();
			engine.slotAtLane(at).desc.load()->audio->service(storage);
			(void)top.serviceHostSlots();
		}
		top.drain();
		fx::plugin::Binding got;
		REQUIRE(fx::plugin::statusForTest(storage).boundCount == 3);
		REQUIRE(fx::plugin::bindingOf(storage, 0, &got));
		CHECK(got.id == probe::kModeParamId);
		CHECK_FALSE(got.resting);
		REQUIRE(fx::plugin::bindingOf(storage, 1, &got));
		CHECK(got.id == probe::kGainParamId);
		CHECK_FALSE(got.resting);
		REQUIRE(fx::plugin::bindingOf(storage, 2, &got));
		CHECK(got.id == probe::kExtraParamId);
		CHECK(got.resting);
		CHECK(top.fieldAt(id, kBank0) == doctest::Approx(2.0f / 3.0f));
		CHECK(top.fieldAt(id, kBank0 + 1) == 0.6f);
		CHECK(top.fieldAt(id, kBank0 + 2) == 0.25f); // the plugin's own
		CHECK(top.routeAmount(backplane::Source::output(ramp, 0), backplane::Destination::control(id, kBank0 + 1)) == 0.25f);
		const device::HostSlotStatus pin = top.hostSlotOf(id, kBank0);
		CHECK(pin.state == device::HostSlotStatus::State::Pinned);
		CHECK(pin.slot == 0u);
		const probe::Report rep = reportOf(static_cast<const hosting::ClapGuest*>(fx::plugin::hostedForTest(storage))->raw());
		CHECK(rep.mode == 2.0);
		CHECK(rep.gain == doctest::Approx(1.2));
		text.clear();
		REQUIRE(rack::rackToText(top.patch(), &text, true));
	}
	say(0);
}


// WRITTEN BY THE INSTALLED BUILD AND BY THE ONE BEFORE IT (bodies of version 3, with the export mirrors), read here and never regenerated: Mode on control 0 set to 2
// and pinned to host slot 0, the gain on control 1 set to 1.2 with a source routed onto it at 0.25.
TEST_CASE("a rack the installed build and the one before it saved with a bank of sixteen loads with its values route amount pin and slot whether the plugin is here or missing") {
	for (const char* name : { "bank16_a.rack", "bank16_installed.rack" }) {
		for (const bool here : { true, false }) {
			CAPTURE(name);
			CAPTURE(here);
			std::ifstream file(std::string(FEATHERS_BANK_PATCH_DIR) + "/" + name, std::ios::binary);
			std::string text { std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>() };
			REQUIRE_FALSE(text.empty());
			// THE EARLIER BUILD'S FILE, then this build's own save of what it loaded, with the plugin there for the second.
			for (const int round : { 1, 2 }) {
				CAPTURE(round);
				const bool running = here || round == 2;
				setGuestPath(running ? kProbePath : "/nonexistent/feathers-no-such-plugin.clap");
				rack::RackPatch patch;
				rack::LoadReport report;
				REQUIRE(rack::parseRackText(text, &patch, &report));
				rack::RackEngine engine(rack::kRackAxes, kPluginCatalogue);
				engine.prepare(kRate, 4096);
				rack::RackBridge top(engine, nullptr, rack::RackBridge::HostSlots::OwnPool);
				const rack::LoadReport loaded = top.loadPatch(patch);
				for (size_t kind = 0; kind < rack::LoadReport::kKinds; ++kind) {
					CAPTURE(kind);
					CHECK(loaded.countOf(static_cast<rack::LoadReport::Kind>(kind)) == 0u);
				}
				const DeviceInstanceId id = top.deviceAtPosition(0);
				const DeviceInstanceId ramp = top.deviceAtPosition(1);
				REQUIRE(ramp != kNoInstance);
				std::vector<float> l(64, 0.1f);
				std::vector<float> r(64, 0.1f);
				void* storage = nullptr;
				for (int i = 0; i < 12; ++i) {
					top.drain();
					engine.processStereo(l.data(), r.data(), 64, backplane::unknownBlock());
					top.publish(engine);
					const size_t at = engine.slotOf(id);
					storage = engine.slotAtLane(at).storage.get();
					engine.slotAtLane(at).desc.load()->audio->service(storage);
					(void)top.serviceHostSlots();
				}
				top.drain();
				fx::plugin::Binding got;
				CHECK(fx::plugin::statusForTest(storage).boundCount == 2);
				REQUIRE(fx::plugin::bindingOf(storage, 0, &got));
				CHECK(got.id == probe::kModeParamId);
				CHECK_FALSE(got.resting);
				REQUIRE(fx::plugin::bindingOf(storage, 1, &got));
				CHECK(got.id == probe::kGainParamId);
				CHECK_FALSE(got.resting);
				CHECK(top.fieldAt(id, kBank0) == doctest::Approx(2.0f / 3.0f));
				CHECK(top.fieldAt(id, kBank0 + 1) == 0.6f);
				CHECK(top.routeAmount(backplane::Source::output(ramp, 0), backplane::Destination::control(id, kBank0 + 1)) == 0.25f);
				const device::HostSlotStatus pin = top.hostSlotOf(id, kBank0);
				CHECK(pin.state == device::HostSlotStatus::State::Pinned);
				CHECK(pin.slot == 0u);
				CHECK(fx::plugin::statusForTest(storage).missing == !running);
				if (running) {
					const probe::Report rep = reportOf(static_cast<const hosting::ClapGuest*>(fx::plugin::hostedForTest(storage))->raw());
					CHECK(rep.mode == 2.0);
					CHECK(rep.gain == doctest::Approx(1.2));
				}
				text.clear();
				REQUIRE(rack::rackToText(top.patch(), &text, true));
			}
		}
	}
}
TEST_CASE("a route and a host pin made on a resting control take it from where the plugin holds the parameter") {
	setGuestPath(kProbePath);
	SlotRig rig(false);
	void* storage = rig.storage();
	rig.settle();
	fx::plugin::Binding got;
	REQUIRE(fx::plugin::bindingOf(storage, 0, &got));
	REQUIRE(got.resting);
	const DeviceInstanceId ramp = rig.top->addDevice(kRampDesc.traits.tag);
	REQUIRE(ramp != kNoInstance);
	rig.settle();
	const uint32_t modsBefore = reportOf(rig.plugin()).modEvents;
	const uint32_t valuesBefore = reportOf(rig.plugin()).valueEvents;
	CHECK(modsBefore == 0);
	// THE ROUTE, made on the resting control as a list of destinations offers it.
	const backplane::Destination gain = backplane::Destination::control(rig.dev, kBank0);
	rig.top->setRouteAmount(backplane::Source::output(ramp, 0), gain, 0.3f);
	rig.settle();
	rig.settle();
	CHECK(rig.top->routeAmount(backplane::Source::output(ramp, 0), gain) == 0.3f);
	CHECK(fx::plugin::controlOf(storage, probe::kGainParamId) == 0);
	REQUIRE(fx::plugin::bindingOf(storage, 0, &got));
	CHECK_FALSE(got.resting);
	CHECK(reportOf(rig.plugin()).modEvents > 0);
	CHECK(reportOf(rig.plugin()).valueEvents == valuesBefore); // taken from where the plugin holds it: no value is sent
	CHECK(reportOf(rig.plugin()).gain == probe::kGainDefault);
	// AND A HOST PIN on the other.
	std::string displaced;
	REQUIRE(rig.top->exposeToHost(rig.dev, kBank0 + 1, &displaced));
	rig.settle();
	CHECK(fx::plugin::controlOf(storage, probe::kModeParamId) == 1);
	REQUIRE(fx::plugin::bindingOf(storage, 1, &got));
	CHECK_FALSE(got.resting);
}


TEST_CASE("what stands on a run of the bank's controls, asked in one call, is what each control's own question answers") {
	hosting::Module module;
	std::string error;
	REQUIRE_MESSAGE(module.open(kProbePath, error), error);
	const auto say = reinterpret_cast<void (*)(uint32_t)>(module.symbol("feathers_probe_extra_params"));
	REQUIRE(say != nullptr);
	say(298); // a bank of 240 bound controls, all resting
	setGuestPath(kProbePath);
	SlotRig rig(false);
	rig.settle();
	const DeviceInstanceId ramp = rig.top->addDevice(kRampDesc.traits.tag);
	REQUIRE(ramp != kNoInstance);
	rig.settle();
	// ROUTES ON THREE CONTROLS AND PINS ON THREE MORE, spread over the bank, one of them routed AND pinned.
	for (const size_t k : { size_t { 0 }, size_t { 3 }, size_t { 100 } }) {
		rig.top->setRouteAmount(backplane::Source::output(ramp, 0), backplane::Destination::control(rig.dev, fx::plugin::kFirstBank + k), 0.3f);
	}
	rig.settle();
	for (const size_t k : { size_t { 1 }, size_t { 3 }, size_t { 7 }, size_t { 239 } }) {
		std::string displaced;
		CHECK(rig.top->exposeToHost(rig.dev, fx::plugin::kFirstBank + k, &displaced));
	}
	rig.settle();
	std::vector<uint32_t> bulk(fx::plugin::kBankSize, 0xFFFFFFFFu);
	rig.top->controlUsesOf(rig.dev, fx::plugin::kFirstBank, fx::plugin::kBankSize, bulk.data());
	size_t standing = 0;
	for (size_t k = 0; k < fx::plugin::kBankSize; ++k) {
		CAPTURE(k);
		CHECK(bulk[k] == rig.top->controlUseOf(rig.dev, fx::plugin::kFirstBank + k));
		standing += bulk[k] != 0u ? 1u : 0u;
	}
	CHECK(standing == 6); // 0, 1, 3 (both), 7, 100, 239
	CHECK((bulk[3] & device::kControlRouted) != 0u);
	CHECK((bulk[3] & device::kControlHostPinned) != 0u);
	CHECK(bulk[2] == 0u);
	// A RUN THAT DOES NOT START AT THE FIRST: the same answers, shifted.
	std::vector<uint32_t> part(20, 0xFFFFFFFFu);
	rig.top->controlUsesOf(rig.dev, fx::plugin::kFirstBank + 5, part.size(), part.data());
	for (size_t i = 0; i < part.size(); ++i) {
		CHECK(part[i] == bulk[5 + i]);
	}
}
TEST_CASE("a plugin of two thousand parameters lists them all with a control for the first of each and gives one to a parameter past them on a hand or a route or a pin") {
	hosting::Module module;
	std::string error;
	REQUIRE_MESSAGE(module.open(kProbePath, error), error);
	const auto say = reinterpret_cast<void (*)(uint32_t)>(module.symbol("feathers_probe_extra_params"));
	REQUIRE(say != nullptr);
	say(2000);
	setGuestPath(kProbePath);
	{
		SlotRig rig(false);
		void* storage = rig.storage();
		rig.settle();
		// THE LIST, by the probe's contract: its two and every further one but each tenth hidden or not automatable.
		std::vector<uint32_t> listed { probe::kGainParamId, probe::kModeParamId };
		for (uint32_t i = 0; i < 2000; ++i) {
			if (i % 10 != 3 && i % 10 != 5) {
				listed.push_back(probe::kExtraParamId + i);
			}
		}
		REQUIRE(fx::plugin::paramCount(storage) == listed.size());
		for (const size_t at : { size_t { 0 }, size_t { 700 }, listed.size() - 1 }) {
			CHECK(fx::plugin::paramRow(storage, at)->id == listed[at]);
		}
		CHECK(fx::plugin::statusForTest(storage).boundCount == fx::plugin::kBankSize);
		CHECK(rig.top->fieldAt(rig.dev, kBound) == static_cast<float>(fx::plugin::kBankSize));
		fx::plugin::Binding got;
		for (const size_t k : { size_t { 0 }, size_t { 16 }, size_t { 100 }, fx::plugin::kBankSize - 1 }) {
			CAPTURE(k);
			REQUIRE(fx::plugin::bindingOf(storage, k, &got));
			CHECK(got.id == listed[k]);
			CHECK(got.resting);
		}
		// A HAND on one far past them takes the last resting control.
		const uint32_t hand = listed[listed.size() - 1];
		const uint32_t routed = listed[listed.size() - 2];
		const uint32_t pinned = listed[listed.size() - 3];
		CHECK(fx::plugin::controlOf(storage, hand) == -1);
		const int last = static_cast<int>(fx::plugin::kBankSize) - 1;
		REQUIRE(fx::plugin::acquireControl(storage, hand) == last);
		rig.settle();
		// A ROUTE on another, onto a control past the first mask's sixteen, stands and reaches the plugin.
		REQUIRE(fx::plugin::acquireControl(storage, routed) == last - 1);
		rig.settle();
		const DeviceInstanceId ramp = rig.top->addDevice(kRampDesc.traits.tag);
		REQUIRE(ramp != kNoInstance);
		const backplane::Destination dst = backplane::Destination::control(rig.dev, kBank0 + static_cast<size_t>(last - 1));
		rig.top->setRouteAmount(backplane::Source::output(ramp, 0), dst, 0.4f);
		const uint32_t modsBefore = reportOf(rig.plugin()).modEvents;
		rig.settle();
		rig.settle();
		CHECK(rig.top->routeAmount(backplane::Source::output(ramp, 0), dst) == 0.4f);
		CHECK(reportOf(rig.plugin()).modEvents > modsBefore);
		// A PIN on a third.
		REQUIRE(fx::plugin::acquireControl(storage, pinned) == last - 2);
		rig.settle();
		std::string displaced;
		REQUIRE(rig.top->exposeToHost(rig.dev, kBank0 + static_cast<size_t>(last - 2), &displaced));
		rig.settle();
		CHECK(rig.top->hostSlotOf(rig.dev, kBank0 + static_cast<size_t>(last - 2)).state == device::HostSlotStatus::State::Pinned);
		// A BLOCK ALLOCATES NOTHING, with the bank full and rows taken, routed and pinned, the first after a row is taken included.
		REQUIRE(fx::plugin::acquireControl(storage, listed[listed.size() - 4]) == last - 3);
		rampLog().reserve(rampLog().size() + 4096); // the test's own source keeps what it said
		gAllocations = 0;
		gCountAllocations = true;
		for (int i = 0; i < 20; ++i) {
			std::fill(rig.l.begin(), rig.l.end(), 0.1f);
			std::fill(rig.r.begin(), rig.r.end(), 0.1f);
			rig.engine.processStereo(rig.l.data(), rig.r.data(), 64, backplane::unknownBlock()); // the audio thread's work, alone
		}
		const size_t inBlocks = gAllocations;
		{
			const std::vector<int> proof(64, 1); // the count is a real one
			CHECK(proof.size() == 64);
		}
		gCountAllocations = false;
		CHECK(inBlocks == 0);
		CHECK(gAllocations > inBlocks);
		// A CONTROL PAST THE BOUND ONES takes neither; one within them takes both.
		CHECK(rig.top->recordForTest().slotRefusalOf(rig.dev, kBank0 + 100) == nullptr);
		REQUIRE(fx::plugin::bindingOf(storage, 100, &got));
		CHECK(got.resting); // asking changes nothing
		CHECK(fx::plugin::faceInfo(storage).refusals == 0u);
	}
	say(0);
}
TEST_CASE("a full bank gives a further parameter a control nothing stands on and passes over a route and a host pin") {
	ScanOnly scanOnly;
	Desk desk;
	placeProbe(kProbePath, desk.search() / "found.clap");
	Directory d(desk, { desk.search() });
	d.directory->scan();
	hosting::setPluginDirectoryForTest(d.directory.get());
	SlotRig rig(false, kPluginCatalogue);
	loadFullBank(rig);
	const DeviceInstanceId ramp = rig.top->addDevice(kRampDesc.traits.tag);
	REQUIRE(ramp != kNoInstance);
	rig.settle();
	// A ROUTE ON CONTROL 0 AND A HOST PIN ON CONTROL 1.
	const backplane::Destination first = backplane::Destination::control(rig.dev, kBank0);
	rig.top->setRouteAmount(backplane::Source::output(ramp, 0), first, 0.5f);
	rig.settle();
	REQUIRE(rig.top->routeAmount(backplane::Source::output(ramp, 0), first) == 0.5f);
	std::string displaced;
	REQUIRE(rig.top->exposeToHost(rig.dev, kBank0 + 1, &displaced));
	CHECK(fx::plugin::useOfControl(rig.storage(), 1) == device::kControlHostPinned);

	REQUIRE(fx::plugin::acquireControl(rig.storage(), probe::kModeParamId) == 2);
	fx::plugin::Binding got;
	REQUIRE(fx::plugin::bindingOf(rig.storage(), 2, &got));
	CHECK(got.id == probe::kModeParamId);
	REQUIRE(fx::plugin::bindingOf(rig.storage(), 0, &got));
	CHECK(got.id == probe::kGainParamId);
	REQUIRE(fx::plugin::bindingOf(rig.storage(), 1, &got));
	CHECK(got.id == 1001u);
	CHECK(fx::plugin::statusForTest(rig.storage()).boundCount == fx::plugin::kBankSize);
}

TEST_CASE("with every control in use a further parameter is refused and the face says so until one is freed") {
	ScanOnly scanOnly;
	Desk desk;
	placeProbe(kProbePath, desk.search() / "found.clap");
	Directory d(desk, { desk.search() });
	d.directory->scan();
	hosting::setPluginDirectoryForTest(d.directory.get());
	SlotRig rig(false);
	loadFullBank(rig);
	std::string displaced;
	for (size_t k = 0; k < fx::plugin::kBankSize; ++k) {
		CAPTURE(k);
		REQUIRE(rig.top->exposeToHost(rig.dev, kBank0 + k, &displaced));
	}
	const auto face = [&] { return fx::plugin::faceInfo(rig.storage()); };
	CHECK(fx::plugin::acquireControl(rig.storage(), probe::kModeParamId) == -1);
	CHECK(face().refusals == 1u);
	CHECK(face().status == "240 plugin parameters in use: remove a route or a host pin to use another");
	CHECK(fx::plugin::controlOf(rig.storage(), probe::kModeParamId) == -1);
	// A PARAMETER THAT HAS ITS CONTROL IS NOT REFUSED, and the message goes.
	CHECK(fx::plugin::acquireControl(rig.storage(), probe::kGainParamId) == 0);
	CHECK(face().status != fx::plugin::kBankFullMessage);
	// ONE PIN GIVEN BACK is the control the next parameter gets.
	REQUIRE(rig.top->unpinFromHost(rig.dev, kBank0 + 5));
	REQUIRE(fx::plugin::acquireControl(rig.storage(), probe::kModeParamId) == 5);
	CHECK(face().refusals == 1u);
}



TEST_CASE("a pinned bank slot survives a save and a load into a fresh rack and removing the device frees it") {
	ScanOnly scanOnly;
	Desk desk;
	placeProbe(kProbePath, desk.search() / "found.clap");
	Directory d(desk, { desk.search() });
	d.directory->scan();
	hosting::setPluginDirectoryForTest(d.directory.get());
	rack::RackPatch saved;
	uint32_t slot = 0;
	{
		SlotRig rig;
		std::string displaced;
		REQUIRE(rig.top->exposeToHost(rig.dev, kBank0, &displaced));
		slot = rig.top->hostSlotOf(rig.dev, kBank0).slot;
		saved = rig.top->patch();
		REQUIRE(saved.hostSlots.has_value());
	}
	{
		SlotRig fresh(false); // a different rack with its own (unbound) plugin device; the load replaces it
		(void)fresh.top->loadPatch(saved);
		fresh.dev = fresh.top->deviceAtPosition(0);
		REQUIRE(fresh.dev != kNoInstance);
		fresh.settle();
		const device::HostSlotStatus status = fresh.top->hostSlotOf(fresh.dev, kBank0);
		CHECK(status.state == device::HostSlotStatus::State::Pinned);
		CHECK(status.slot == slot);
		// REMOVING THE DEVICE FREES ITS SLOT.
		fresh.top->removeDevice(fresh.dev);
		fresh.block();
		CHECK(fresh.owner().pool().state(slot) == hostslots::SlotState::Empty);
	}
}

TEST_CASE("a pinned bank slot survives loading a rack preset into the same rack, which carries no slot map") {
	ScanOnly scanOnly;
	Desk desk;
	placeProbe(kProbePath, desk.search() / "found.clap");
	Directory d(desk, { desk.search() });
	d.directory->scan();
	hosting::setPluginDirectoryForTest(d.directory.get());
	SlotRig rig;
	std::string displaced;
	REQUIRE(rig.top->exposeToHost(rig.dev, kBank0, &displaced));
	const uint32_t slot = rig.top->hostSlotOf(rig.dev, kBank0).slot;
	// A PRESET OF THE RACK: its device and bindings, and no slot map (host-slots plan: a preset carries none).
	std::vector<uint8_t> preset;
	size_t dropped = 0;
	REQUIRE(captureTopPreset(*rig.top, &preset, &dropped));
	rack::LoadReport report;
	REQUIRE(applyTopPreset(*rig.top, preset, &report) == DevicePresetLoad::Loaded);
	rig.dev = rig.top->deviceAtPosition(0);
	rig.settle();
	// THE SESSION'S PIN IS KEPT: the same control on the same slot, still named for the plugin's parameter.
	const device::HostSlotStatus status = rig.top->hostSlotOf(rig.dev, kBank0);
	CHECK(status.state == device::HostSlotStatus::State::Pinned);
	CHECK(status.slot == slot);
	CHECK(slotLabel(rig, slot) == "Feathers Test Probe: Gain");
}

TEST_CASE("adding a scanned plugin makes a plugin device bound to its id, built from the scan") {
	ScanOnly scanOnly;
	Desk desk;
	placeProbe(kProbePath, desk.search() / "found.clap");
	Directory d(desk, { desk.search() });
	d.directory->scan();
	hosting::setPluginDirectoryForTest(d.directory.get());
	const ui::PluginOffer offer = ui::currentPluginOffer();
	REQUIRE(offer.plugins.size() == 1);
	// THE PICK, as an add menu makes it: a `plugin` device, then the body that names the plugin, stored before the device is built.
	rack::InnerChain chain { rack::kRackAxes };
	chain.prepare(kRate, 4096);
	chain.adopt(kPluginCatalogue);
	const DeviceInstanceId id = chain.bridge()->addDeviceWithBody(fx::plugin::kTraits.tag, ui::pluginBodyFor(offer.plugins[0]).data(), ui::pluginBodyFor(offer.plugins[0]).size());
	REQUIRE(id != kNoInstance);
	chain.bridge()->drain();
	const size_t lane = chain.engine().slotOf(id);
	REQUIRE(lane != rack::RackEngine::kNoSlot);
	const fx::plugin::Status status = fx::plugin::statusForTest(storageIn(chain, lane));
	CHECK_MESSAGE(status.active, status.error);
	CHECK(rawIn(chain, lane)->desc->id == std::string(probe::kPluginId));
	// AND IT PROCESSES: the plugin's own gain.
	std::vector<float> in;
	std::vector<float> out;
	runOnAudioThread(chain, 1, 128, in, out);
	CHECK(out[30] == doctest::Approx(static_cast<float>(probe::kGainDefault) * in[30]).epsilon(1e-6));
}
//================================================================================================//
// CONDUIT (Surge Synth Team) — two plugins of an eight-plugin bundle, by id                       //
//================================================================================================//

// **THE CONTRACT BEING TESTED IS CONDUIT'S OWN, read from its source (src/ring-modulator, src/polymetric-delay) and from the
// parameter and port declarations the plugins make through the CLAP extensions.** Nothing below is computed by the code that hosts them.
//
//   RING MODULATOR (org.surge-synth-team.conduit.ring-modulator): two stereo input ports (main, sidechain), one output. Latency 4 samples
//   (its block size). out = wet * mix + dry * (1 - mix), where dry is the input delayed by that latency and wet, with the Digital algorithm and
//   the Internal source, is the input times 2 * sin(2 pi F t) (through its half-rate oversampling filters), F = 440 Hz * 2^(semitones / 12)
//   for the Source Frequency parameter. So at mix 0 the output is the input delayed 4 samples, and at mix 1 a sine of frequency f comes out
//   as its sum and difference frequencies f + F and |f - F|, each of the input's amplitude, with none left at f or F.
//
//   POLYMETRIC DELAY (org.surge-synth-team.conduit.polymetric-delay): four taps, tap t delayed N taps every M beats: spb * M / N samples, spb
//   = sampleRate * 60 / tempo, the tempo from the host's transport. out = in * dry^3 + the taps, so before the first tap is heard the output is
//   in * dry^3, and an impulse is echoed at each tap's delay (defaults N/M: 3/2, 4/3, 5/4, 6/5 beats).

namespace {

#ifdef FEATHERS_EXAMPLE_GUEST_CONDUIT_PATH
constexpr bool kHaveConduit = true;
const std::string kConduitPath = FEATHERS_EXAMPLE_GUEST_CONDUIT_PATH;
#else
constexpr bool kHaveConduit = false;
const std::string kConduitPath;
#endif
constexpr const char* kRingModId = "org.surge-synth-team.conduit.ring-modulator";
constexpr const char* kPolyDelayId = "org.surge-synth-team.conduit.polymetric-delay";

/// AMPLITUDE OF THE SINE COMPONENT AT `hz` in `x[0..n)`, by a Hann-windowed correlation (a pure sine of amplitude A reads A).
double amplitudeAt(const float* x, size_t n, double hz) {
	double re = 0.0;
	double im = 0.0;
	double wsum = 0.0;
	for (size_t i = 0; i < n; ++i) {
		const double w = 0.5 - 0.5 * std::cos(2.0 * std::numbers::pi * static_cast<double>(i) / static_cast<double>(n));
		const double ph = 2.0 * std::numbers::pi * hz * static_cast<double>(i) / kRate;
		re += w * static_cast<double>(x[i]) * std::cos(ph);
		im += w * static_cast<double>(x[i]) * std::sin(ph);
		wsum += w;
	}
	return 2.0 * std::sqrt(re * re + im * im) / wsum;
}

clap_id paramIdByName(const std::vector<DiopserParam>& all, const char* name) {
	for (const DiopserParam& p : all) {
		if (std::string(p.info.name) == name) {
			return p.info.id;
		}
	}
	return CLAP_INVALID_ID;
}

/// THE PARAMETER TABLE of a plugin, to the log: id, name, range, default, stepped, modulatable. Returns the count and the modulatable count.
void logParams(const std::string& what, const std::vector<DiopserParam>& all) {
	size_t modulatable = 0;
	for (const DiopserParam& p : all) {
		const bool mod = (p.info.flags & CLAP_PARAM_IS_MODULATABLE) != 0;
		modulatable += mod ? 1 : 0;
		std::ostringstream line;
		line << what << " param " << p.info.id << " '" << p.info.name << "' " << p.info.min_value << ".." << p.info.max_value << " default "
			 << p.info.default_value << ((p.info.flags & CLAP_PARAM_IS_STEPPED) != 0 ? " stepped" : "") << (mod ? " modulatable" : "");
		MESSAGE(line.str());
	}
	std::ostringstream total;
	total << what << ": " << all.size() << " parameters, " << modulatable << " modulatable";
	MESSAGE(total.str());
}

/// THE TRANSPORT OF A HOST AT `bpm`, for a guest driven without a device (a device hands the plugin its engine's clock).
hosting::HostTransport atTempo(double bpm) {
	hosting::HostTransport t;
	t.tempoBpm = bpm;
	return t;
}

/// A RACK WITH ONE CONDUIT PLUGIN (picked by id) AND, WHEN ASKED, A CONSTANT SOURCE OF 1.0, driven through the device's own roads: the plugin's parameter bound to the bank's
/// first control by a body, the control's base set in the plugin's units, a route onto it, the host's clock handed to the chain. Nothing on the guest is poked.
struct ConduitRig {
	rack::InnerChain chain { rack::kRackAxes };
	size_t lane = 0;
	DeviceInstanceId id = kNoInstance;
	DeviceInstanceId source = kNoInstance;
	double min = 0.0;
	double max = 1.0;

	ConduitRig(const char* pluginId, bool withSource, const std::string& path = kConduitPath) {
		setGuestPath(path);
		GuestIdScope pick(pluginId);
		chain.prepare(kRate, 4096);
		chain.adopt(kPluginCatalogue);
		lane = seatPlugin(chain);
		id = idIn(chain, lane);
		const fx::plugin::Status status = fx::plugin::statusForTest(storageIn(chain, lane));
		REQUIRE_MESSAGE(status.active, status.error);
		if (withSource) {
			source = chain.bridge()->addDevice(kConstDesc.traits.tag);
			REQUIRE(source != kNoInstance);
			chain.bridge()->drain();
		}
	}
	/// THE HOST'S TEMPO, as the chain's clock (the engine hands it to the device every piece).
	void setTempo(double bpm) { chain.setTransportClock(device::TransportClock::fromSecondsPerBeat(60.0 / bpm)); }
	/// BIND THE BANK'S FIRST CONTROL TO `param` through the device's body (the plugin's own declaration fills in the range), then let the device mirror it into its row.
	void bind(clap_id param) {
		fx::plugin::Body body;
		body.format = fx::plugin::kFormatClap;
		body.id = hostedId();
		fx::plugin::Binding b;
		b.id = param;
		body.bindings = { b };
		std::vector<uint8_t> bytes;
		REQUIRE(fx::plugin::encodeBody(body, &bytes));
		void* storage = storageIn(chain, lane);
		REQUIRE(fx::plugin::kBodyOps.loadState(storage, bytes.data(), bytes.size()));
		fx::plugin::kAudioOps.service(storage);
		chain.bridge()->drain();
		fx::plugin::Binding got;
		REQUIRE(fx::plugin::bindingOf(storage, 0, &got));
		min = got.min;
		max = got.max;
	}
	/// THE BOUND CONTROL'S BASE, given in the plugin's own units.
	void setBaseUnits(double units) {
		chain.bridge()->setField(id, kBank0, static_cast<float>((units - min) / (max - min)));
		chain.bridge()->drain();
	}
	/// THE ROUTE FROM THE CONSTANT SOURCE onto the bound control, an offset of `unitsOffset` in the plugin's own units (amount x span 1 x source 1.0, over the range); 0 removes it.
	void route(double unitsOffset) {
		const backplane::Source from = backplane::Source::output(source, 0);
		const backplane::Destination to = backplane::Destination::control(id, kBank0);
		chain.bridge()->setRouteAmount(from, to, static_cast<float>(unitsOffset / (max - min)));
		if (unitsOffset != 0.0) {
			REQUIRE(chain.bridge()->routeAmount(from, to) != 0.0f);
		}
		chain.bridge()->drain();
	}
	[[nodiscard]] std::string hostedId() const {
		const hosting::ClapGuest* g = dynamic_cast<const hosting::ClapGuest*>(fx::plugin::hostedForTest(chain.engine().slotAtLane(lane).storage.get()));
		return g != nullptr ? g->pluginId() : std::string {};
	}
};

std::unique_ptr<hosting::ClapGuest> openConduit(const char* id, double rate = kRate) {
	std::string error;
	std::unique_ptr<hosting::ClapGuest> guest = hosting::ClapGuest::open(kConduitPath, id, {}, error);
	REQUIRE_MESSAGE(guest != nullptr, error);
	REQUIRE(guest->activate(rate, 512));
	return guest;
}

/// `n` frames of a 440 Hz sine of amplitude 0.8 starting at sample `start`, through the guest in blocks of 256; returns the left output.
std::vector<float> runSine(hosting::ClapGuest& guest, size_t start, size_t n, std::vector<float>* inOut = nullptr, double amplitude = 0.8) {
	std::vector<float> out;
	for (size_t done = 0; done < n; done += 256) {
		std::vector<float> l(256);
		for (size_t i = 0; i < 256; ++i) {
			l[i] = static_cast<float>(amplitude * std::sin(2.0 * std::numbers::pi * 440.0 * static_cast<double>(start + done + i) / kRate));
		}
		if (inOut != nullptr) {
			inOut->insert(inOut->end(), l.begin(), l.end());
		}
		std::vector<float> r = l;
		REQUIRE(guest.processStereo(l.data(), r.data(), 256));
		out.insert(out.end(), l.begin(), l.end());
	}
	return out;
}

} // namespace

TEST_CASE("Conduit: both plugins open by id, and their parameter tables are recorded") {
	if (!kHaveConduit) {
		MESSAGE("SKIPPED: Conduit was not built (configure with -DFEATHERS_EXAMPLE_GUEST_CONDUIT=ON)");
		return;
	}
	for (const char* id : { kRingModId, kPolyDelayId }) {
		std::unique_ptr<hosting::ClapGuest> guest = openConduit(id);
		CHECK(guest->pluginId() == id);
		const std::vector<DiopserParam> params = diopserParams(guest->raw());
		logParams(id, params);
		CHECK(!params.empty());
		for (const DiopserParam& p : params) {
			const bool steppedAndModulated = (p.info.flags & CLAP_PARAM_IS_MODULATABLE) != 0 && (p.info.flags & CLAP_PARAM_IS_STEPPED) != 0;
			CHECK_FALSE(steppedAndModulated);
		}
	}
	// AN ID THE BUNDLE DOES NOT OFFER IS REFUSED with the id in the reason.
	std::string error;
	CHECK(hosting::ClapGuest::open(kConduitPath, "org.surge-synth-team.conduit.nothing", {}, error) == nullptr);
	CHECK(error.find("conduit.nothing") != std::string::npos);
}

TEST_CASE("Conduit Ring Modulator through the Plugin device: mix fully dry is the input delayed by its latency") {
	if (!kHaveConduit) {
		MESSAGE("SKIPPED: Conduit was not built (configure with -DFEATHERS_EXAMPLE_GUEST_CONDUIT=ON)");
		return;
	}
	setGuestPath(kConduitPath);
	GuestIdScope pick(kRingModId);
	rack::InnerChain chain { rack::kRackAxes };
	chain.prepare(kRate, 4096);
	chain.adopt(kPluginCatalogue);
	const size_t lane = seatPlugin(chain);
	const fx::plugin::Status status = fx::plugin::statusForTest(storageIn(chain, lane));
	REQUIRE_MESSAGE(status.active, status.error);
	CHECK(idOfHeld(chain, lane) == kRingModId);

	const std::vector<DiopserParam> params = diopserParams(rawIn(chain, lane));
	const clap_id mix = paramIdByName(params, "Mix Level");
	REQUIRE(mix != CLAP_INVALID_ID);
	flushValue(rawIn(chain, lane), mix, 0.0);

	std::vector<float> in;
	std::vector<float> out;
	runOnAudioThread(chain, 16, 512, in, out);
	// THE PLUGIN'S DECLARED LATENCY, read from its latency extension, not assumed.
	const auto* lat = static_cast<const clap_plugin_latency*>(rawIn(chain, lane)->get_extension(rawIn(chain, lane), CLAP_EXT_LATENCY));
	REQUIRE(lat != nullptr);
	const size_t latency = lat->get(rawIn(chain, lane));
	MESSAGE("Ring Modulator latency ", latency, " samples");
	REQUIRE(latency > 0);
	// THE DEVICE REPORTS IT TO THE CHAIN: the plugin's own number, from the device and from the engine's total over the chain.
	CHECK(fx::plugin::kAudioOps.latencySamples(storageIn(chain, lane), nullptr, 0, kRate) == latency);
	CHECK(chain.engine().latencySamples(kRate) == latency);
	double worst = 0.0;
	for (size_t i = 6144; i < in.size(); ++i) {
		worst = std::max(worst, std::fabs(static_cast<double>(out[i]) - static_cast<double>(in[i - latency])));
	}
	MESSAGE("mix 0: worst |out[i] - in[i - latency]| = ", worst);
	CHECK(worst < 1e-5);
	// NON-VACUOUS: the delayed input is not the input (the sine moves between samples), and the output is audible.
	double undelayed = 0.0;
	for (size_t i = 6144; i < in.size(); ++i) {
		undelayed = std::max(undelayed, std::fabs(static_cast<double>(out[i]) - static_cast<double>(in[i])));
	}
	CHECK(undelayed > 0.05);
}

TEST_CASE("Conduit Ring Modulator with its mix up has the sum and difference frequencies and none of the input or the carrier") {
	if (!kHaveConduit) {
		MESSAGE("SKIPPED: Conduit was not built (configure with -DFEATHERS_EXAMPLE_GUEST_CONDUIT=ON)");
		return;
	}
	std::unique_ptr<hosting::ClapGuest> guest = openConduit(kRingModId);
	const std::vector<DiopserParam> params = diopserParams(guest->raw());
	const clap_id mix = paramIdByName(params, "Mix Level");
	const clap_id freq = paramIdByName(params, "Source Frequency");
	REQUIRE(mix != CLAP_INVALID_ID);
	REQUIRE(freq != CLAP_INVALID_ID);
	constexpr double kSemitones = 7.0;
	const double carrier = 440.0 * std::pow(2.0, kSemitones / 12.0);
	flushValue(guest->raw(), mix, 1.0);
	flushValue(guest->raw(), freq, kSemitones);
	(void)runSine(*guest, 0, 4096);
	const std::vector<float> out = runSine(*guest, 4096, 8192);
	const double sum = amplitudeAt(out.data(), out.size(), 440.0 + carrier);
	const double diff = amplitudeAt(out.data(), out.size(), carrier - 440.0);
	const double atInput = amplitudeAt(out.data(), out.size(), 440.0);
	const double atCarrier = amplitudeAt(out.data(), out.size(), carrier);
	MESSAGE("carrier ", carrier, " Hz: sum ", sum, ", difference ", diff, ", at the input ", atInput, ", at the carrier ", atCarrier, " (input amplitude 0.8)");
	// THE PRODUCT OF TWO SINES IS A SUM AND A DIFFERENCE OF EQUAL PARTS: a * sin(a) * c * sin(b) = a c / 2 (cos(a - b) - cos(a + b)). The two
	// sidebands are equal, and the input and the carrier are gone. THE SIZE of each, 0.4, is MEASURED, and is half of what the naive
	// reading of the DSP (input times 2 cos, amplitude 0.8) predicts; the half-rate up/down stages around the multiply are the likely
	// source, but their gain was not read, so the figure is a regression pin and not a derivation.
	CHECK(diff == doctest::Approx(sum).epsilon(0.01));
	CHECK(sum == doctest::Approx(0.4).epsilon(0.03));
	CHECK(atInput < 0.005);
	CHECK(atCarrier < 0.005);
}

TEST_CASE("Conduit Ring Modulator: a route onto Mix Level, through a bank binding, moves the dry part by the amount the contract predicts, and removing it returns it") {
	if (!kHaveConduit) {
		MESSAGE("SKIPPED: Conduit was not built (configure with -DFEATHERS_EXAMPLE_GUEST_CONDUIT=ON)");
		return;
	}
	ConduitRig rig(kRingModId, true);
	const std::vector<DiopserParam> params = diopserParams(rawIn(rig.chain, rig.lane));
	const clap_id mix = paramIdByName(params, "Mix Level");
	const clap_id freq = paramIdByName(params, "Source Frequency");
	REQUIRE(mix != CLAP_INVALID_ID);
	for (const DiopserParam& p : params) {
		if (p.info.id == mix) {
			CHECK((p.info.flags & CLAP_PARAM_IS_MODULATABLE) != 0);
		}
	}
	// THE DRY PART IS (1 - mix) * the input at 440 Hz (the wet part has only the sidebands of a 7 semitone carrier), so its amplitude
	// reads (1 - mix) * 0.8 where mix is the parameter plus the modulation offset.
	rig.bind(mix);
	rig.setBaseUnits(0.5);
	flushValue(rawIn(rig.chain, rig.lane), freq, 7.0);
	const auto dryAmplitude = [&] {
		std::vector<float> in;
		std::vector<float> out;
		runOnAudioThread(rig.chain, 48, 256, in, out); // 4096 frames to settle, then 8192 measured
		return amplitudeAt(out.data() + 4096, 8192, 440.0);
	};
	const double base = dryAmplitude();
	rig.route(0.25);
	const double modulated = dryAmplitude();
	rig.route(0.0);
	const double back = dryAmplitude();
	MESSAGE("dry amplitude: base ", base, ", with +0.25 ", modulated, ", back at 0 ", back, " (contract: 0.4, 0.2, 0.4)");
	CHECK(base == doctest::Approx(0.4).epsilon(0.02));
	CHECK(modulated == doctest::Approx(0.2).epsilon(0.02));
	CHECK(back == doctest::Approx(base).epsilon(1e-3));
	// A MODULATION OFFSET DOES NOT MOVE THE PARAMETER: its own value is still the one that was set.
	const clap_plugin* plugin = rawIn(rig.chain, rig.lane);
	const auto* ext = static_cast<const clap_plugin_params*>(plugin->get_extension(plugin, CLAP_EXT_PARAMS));
	double value = -1.0;
	REQUIRE(ext->get_value(plugin, mix, &value));
	CHECK(value == doctest::Approx(0.5));
}

TEST_CASE("Conduit Polymetric Delay through the Plugin device: dry level before the first tap, and the taps where the tempo puts them") {
	if (!kHaveConduit) {
		MESSAGE("SKIPPED: Conduit was not built (configure with -DFEATHERS_EXAMPLE_GUEST_CONDUIT=ON)");
		return;
	}
	setGuestPath(kConduitPath);
	GuestIdScope pick(kPolyDelayId);
	rack::InnerChain chain { rack::kRackAxes };
	chain.prepare(kRate, 4096);
	chain.adopt(kPluginCatalogue);
	const size_t lane = seatPlugin(chain);
	const fx::plugin::Status status = fx::plugin::statusForTest(storageIn(chain, lane));
	REQUIRE_MESSAGE(status.active, status.error);
	CHECK(idOfHeld(chain, lane) == kPolyDelayId);
	// THE DEVICE HANDS THE PLUGIN THE HOST'S TRANSPORT EVERY PIECE (this plugin keeps its tempo uninitialised until it sees one): 120 bpm, through the chain's clock.
	chain.setTransportClock(device::TransportClock::fromSecondsPerBeat(0.5));

	const std::vector<DiopserParam> params = diopserParams(rawIn(chain, lane));
	logParams("polymetric-delay", params);
	std::vector<float> in;
	std::vector<float> out;
	runOnAudioThread(chain, 32, 512, in, out);
	// 120 bpm at 48 kHz is 24000 samples a beat; the earliest tap is 3 taps every 2 beats = 16000 samples. Before it, out = in * dry^3, dry = 0.5.
	constexpr size_t kBeforeTap = 15900;
	double worst = 0.0;
	for (size_t i = 0; i < kBeforeTap; ++i) {
		worst = std::max(worst, std::fabs(static_cast<double>(out[i]) - 0.125 * static_cast<double>(in[i])));
	}
	MESSAGE("before the first tap: worst |out - 0.125 * in| = ", worst);
	CHECK(worst < 1e-5);
	// NON-VACUOUS: the input is loud there, and the output is not the input.
	CHECK(std::fabs(in[30]) > 0.5);
	CHECK(std::fabs(out[30] - in[30]) > 0.3);
}

TEST_CASE("Conduit Polymetric Delay: an impulse is echoed at each tap's delay, and a param_mod on Dry Output Level scales the dry part by the cube") {
	if (!kHaveConduit) {
		MESSAGE("SKIPPED: Conduit was not built (configure with -DFEATHERS_EXAMPLE_GUEST_CONDUIT=ON)");
		return;
	}
	std::unique_ptr<hosting::ClapGuest> guest = openConduit(kPolyDelayId);
	guest->setTransport(atTempo(120.0)); // the host's transport, through the interface a device hands it by
	const std::vector<DiopserParam> params = diopserParams(guest->raw());
	const clap_id dry = paramIdByName(params, "Dry Output Level");
	REQUIRE(dry != CLAP_INVALID_ID);
	for (const DiopserParam& p : params) {
		if (p.info.id == dry) {
			CHECK((p.info.flags & CLAP_PARAM_IS_MODULATABLE) != 0);
		}
	}
	// THE IMPULSE: the dry part at sample 0 is dry^3, then the four echoes at spb * M / N for (N, M) = (3, 2), (4, 3), (5, 4), (6, 5).
	std::vector<float> out;
	for (size_t b = 0; b < 100; ++b) {
		std::vector<float> l(256, 0.0f);
		if (b == 0) {
			l[0] = 1.0f;
		}
		std::vector<float> r = l;
		REQUIRE(guest->processStereo(l.data(), r.data(), 256));
		out.insert(out.end(), l.begin(), l.end());
	}
	CHECK(out[0] == doctest::Approx(0.125).epsilon(1e-5));
	const double spb = kRate * 60.0 / 120.0;
	const struct {
		int n;
		int m;
	} taps[] = { { 3, 2 }, { 4, 3 }, { 5, 4 }, { 6, 5 } };
	for (const auto& t : taps) {
		const double expected = spb * t.m / t.n;
		// THE LOUDEST SAMPLE WITHIN A WINDOW AROUND THE PREDICTED POSITION.
		size_t best = 0;
		float peak = 0.0f;
		const size_t centre = static_cast<size_t>(std::llround(expected));
		for (size_t i = centre - 40; i < centre + 40; ++i) {
			if (std::fabs(out[i]) > peak) {
				peak = std::fabs(out[i]);
				best = i;
			}
		}
		MESSAGE("tap ", t.n, "/", t.m, ": predicted sample ", expected, ", peak ", peak, " at ", best);
		CHECK(peak > 0.05f);
		CHECK(std::fabs(static_cast<double>(best) - expected) <= 2.0);
	}
	// NOW THE MODULATION, on a fresh rack with a constant source (the first instance's delay line still carries echoes), through the device's own roads: the plugin's
	// Dry Output Level bound to the bank's first control, a route onto it, no seam on the guest. A constant input before any tap has come round (the first tap is at 16000
	// samples), dry 0.5 + 0.25 = 0.75 cubed 0.421875, and back to 0.125 when the route is gone.
	ConduitRig fresh(kPolyDelayId, true);
	fresh.setTempo(120.0);
	fresh.bind(dry);
	fresh.setBaseUnits(0.5);
	const auto constantOut = [&](int blocks) {
		float last = 0.0f;
		for (int i = 0; i < blocks; ++i) {
			std::vector<float> l(256, 0.5f);
			std::vector<float> r = l;
			fresh.chain.process(l.data(), r.data(), 256);
			last = l[100] / 0.5f;
		}
		return last;
	};
	fresh.route(0.25);
	const float modulated = constantOut(20);
	MESSAGE("dry with +0.25: out/in = ", modulated, " (contract 0.75^3 = 0.421875)");
	CHECK(modulated == doctest::Approx(0.421875).epsilon(1e-4));
	fresh.route(0.0);
	const float back = constantOut(4);
	MESSAGE("dry back at 0: out/in = ", back, " (contract 0.5^3 = 0.125)");
	CHECK(back == doctest::Approx(0.125).epsilon(1e-4));
}

//================================================================================================//
// TRACT PLUGIN PACK — seven plugins, one .clap each, built by cmake/ExampleGuest.cmake            //
//================================================================================================//

// **EVERY EXPECTED VALUE IS FROM THE PACK'S OWN DOCUMENTATION AND PARAMETER DECLARATIONS** (README, AGENTS.md, the plugins' doc comments and
// parameter ranges), never from the hosting code. These are nih-plug plugins: a float parameter crosses the CLAP boundary NORMALISED (0..1 over its
// range, so a linear -30..0 dB range has -15 dB at 0.5), a stepped one as its integer, and a modulation offset (param_mod) is added in the
// normalised domain.

namespace {

#ifdef FEATHERS_EXAMPLE_GUEST_TRACT_DIR
constexpr bool kHaveTract = true;
const std::string kTractDir = FEATHERS_EXAMPLE_GUEST_TRACT_DIR;
#else
constexpr bool kHaveTract = false;
const std::string kTractDir;
#endif

std::string tractPath(const char* name) { return kTractDir + "/" + name + ".clap"; }

#define TRACT_SKIP_IF_NOT_BUILT() \
	if (!kHaveTract) { \
		MESSAGE("SKIPPED: tract-plugin-pack was not built (configure with -DFEATHERS_EXAMPLE_GUEST_TRACT=ON)"); \
		return; \
	}

/// A CHAIN HOLDING THE PLUGIN DEVICE with the named plugin of the pack loaded through the environment route.
struct TractRig {
	explicit TractRig(const char* name, const char* id) : chain(std::make_unique<rack::InnerChain>(rack::kRackAxes)) {
		setGuestPath(tractPath(name));
		chain->prepare(kRate, 4096);
		chain->adopt(kPluginCatalogue);
		lane = seatPlugin(*chain);
		const fx::plugin::Status status = fx::plugin::statusForTest(storageIn(*chain, lane));
		REQUIRE_MESSAGE(status.active, status.error);
		CHECK(idOfHeld(*chain, lane) == id);
		params = diopserParams(rawIn(*chain, lane));
	}
	const clap_plugin* raw() { return rawIn(*chain, lane); }
	/// SET A PARAMETER BY ITS HOST NAME, as a host does (normalised for floats, the integer for a stepped one).
	void set(const char* name, double value) {
		const clap_id id = paramIdByName(params, name);
		REQUIRE_MESSAGE(id != CLAP_INVALID_ID, name);
		flushValue(raw(), id, value);
	}
	std::unique_ptr<rack::InnerChain> chain;
	size_t lane = 0;
	std::vector<DiopserParam> params;
};

/// WHAT THE PLUGIN SAYS ABOUT ITSELF: its latency and tail (the CLAP extensions), logged.
void logLatencyTail(const char* what, const clap_plugin* p) {
	std::ostringstream line;
	line << what << ": ";
	const auto* lat = static_cast<const clap_plugin_latency*>(p->get_extension(p, CLAP_EXT_LATENCY));
	line << "latency " << (lat != nullptr ? std::to_string(lat->get(p)) : std::string("(no extension)"));
	const auto* tail = static_cast<const clap_plugin_tail*>(p->get_extension(p, CLAP_EXT_TAIL));
	line << ", tail " << (tail != nullptr ? std::to_string(tail->get(p)) : std::string("(no extension)"));
	MESSAGE(line.str());
}

double peakOf(const std::vector<float>& x, size_t from) {
	double p = 0.0;
	for (size_t i = from; i < x.size(); ++i) {
		p = std::max(p, static_cast<double>(std::fabs(x[i])));
	}
	return p;
}

} // namespace

TEST_CASE("tract hd26 (chorus/widener) through the Plugin device: both stages' mix at zero returns the input") {
	TRACT_SKIP_IF_NOT_BUILT();
	TractRig rig("hd26", "com.mpd.hd26");
	logParams("hd26", rig.params);
	logLatencyTail("hd26", rig.raw());
	// hd26.hyper: out = l + (wet - l) * mix, and the dimension stage returns its input at mix 0 (source: hyper.rs, dimension.rs).
	rig.set("H Mix", 0.0);
	rig.set("D Mix", 0.0);
	std::vector<float> in;
	std::vector<float> out;
	runOnAudioThread(*rig.chain, 24, 512, in, out);
	logLatencyTail("after processing", rig.raw());
	double worst = 0.0;
	for (size_t i = 8192; i < in.size(); ++i) {
		worst = std::max(worst, std::fabs(static_cast<double>(out[i]) - static_cast<double>(in[i])));
	}
	MESSAGE("hd26 mixes at 0: worst |out - in| after the smoothers settle = ", worst);
	CHECK(worst < 1e-5);
	CHECK(peakOf(in, 8192) > 0.7);
}

TEST_CASE("tract lincoln (3-band compressor) through the Plugin device: bypassed, the output is the input delayed by the plugin's own latency") {
	TRACT_SKIP_IF_NOT_BUILT();
	TractRig rig("lincoln", "com.mpd.lincoln");
	logParams("lincoln", rig.params);
	logLatencyTail("lincoln", rig.raw());
	rig.set("Bypass", 1.0);
	std::vector<float> in;
	std::vector<float> out;
	runOnAudioThread(*rig.chain, 24, 512, in, out);
	logLatencyTail("after processing", rig.raw());
	const auto* lat = static_cast<const clap_plugin_latency*>(rig.raw()->get_extension(rig.raw(), CLAP_EXT_LATENCY));
	const size_t latency = lat != nullptr ? lat->get(rig.raw()) : 0;
	double worst = 0.0;
	for (size_t i = 8192; i < in.size(); ++i) {
		worst = std::max(worst, std::fabs(static_cast<double>(out[i]) - static_cast<double>(in[i - latency])));
	}
	MESSAGE("lincoln bypassed (latency ", latency, "): worst |out[i] - in[i - latency]| = ", worst);
	CHECK(worst < 1e-5);
	CHECK(peakOf(in, 8192) > 0.7);
}

TEST_CASE("tract nap (reverb) through the Plugin device: mix fully dry returns the input in Zero Latency mode") {
	TRACT_SKIP_IF_NOT_BUILT();
	TractRig rig("nap", "com.mpd.nap");
	logParams("nap", rig.params);
	logLatencyTail("nap", rig.raw());
	// nap's dry/wet is `(1 - mix) * dry + mix * wet`, then the output gain (default 0 dB); Zero Latency is its default engine.
	rig.set("Mix", 0.0);
	std::vector<float> in;
	std::vector<float> out;
	runOnAudioThread(*rig.chain, 24, 512, in, out);
	logLatencyTail("after processing", rig.raw());
	double worst = 0.0;
	for (size_t i = 8192; i < in.size(); ++i) {
		worst = std::max(worst, std::fabs(static_cast<double>(out[i]) - static_cast<double>(in[i])));
	}
	MESSAGE("nap mix 0: worst |out - in| = ", worst);
	CHECK(worst < 1e-5);
	// AND WITH THE MIX UP THE TAIL IS THERE: the wet signal differs from the input.
	TractRig wet("nap", "com.mpd.nap");
	wet.set("Mix", 1.0);
	std::vector<float> in2;
	std::vector<float> out2;
	runOnAudioThread(*wet.chain, 24, 512, in2, out2);
	logLatencyTail("after processing", wet.raw());
	double diff = 0.0;
	for (size_t i = 8192; i < in2.size(); ++i) {
		diff = std::max(diff, std::fabs(static_cast<double>(out2[i]) - static_cast<double>(in2[i])));
	}
	MESSAGE("nap mix 100%: worst |out - in| = ", diff);
	CHECK(diff > 0.05);
}

TEST_CASE("tract tinylimit (limiter) through the Plugin device: a hot input never exceeds the ceiling") {
	TRACT_SKIP_IF_NOT_BUILT();
	TractRig rig("tinylimit", "com.mpd.tinylimit");
	logParams("tinylimit", rig.params);
	logLatencyTail("tinylimit", rig.raw());
	// THE CEILING IS A LINEAR -30..0 dB PARAMETER (lib.rs), so 0.5 normalised is -15 dB; the limiter clamps to it (limiter.rs, the safety clip).
	rig.set("Ceiling", 0.5);
	const double ceiling = std::pow(10.0, -15.0 / 20.0);
	std::vector<float> in;
	std::vector<float> out;
	runOnAudioThread(*rig.chain, 24, 512, in, out, 2.0);
	logLatencyTail("after processing", rig.raw());
	const double peak = peakOf(out, 8192);
	MESSAGE("tinylimit, 2.0 peak input, ceiling -15 dB (", ceiling, "): output peak ", peak);
	CHECK(peak <= ceiling + 1e-6);
	// NON-VACUOUS: the input was far above it, and the limiter lets the signal through at about the ceiling rather than muting it.
	CHECK(peakOf(in, 8192) > 1.9);
	CHECK(peak > 0.5 * ceiling);
}

TEST_CASE("tract tinylimit: a route onto the bound Ceiling moves the ceiling by the offset, through the device, and removing it returns it") {
	TRACT_SKIP_IF_NOT_BUILT();
	ConduitRig rig("com.mpd.tinylimit", true, tractPath("tinylimit"));
	const std::vector<DiopserParam> params = diopserParams(rawIn(rig.chain, rig.lane));
	const clap_id ceilingId = paramIdByName(params, "Ceiling");
	REQUIRE(ceilingId != CLAP_INVALID_ID);
	for (const DiopserParam& p : params) {
		if (p.info.id == ceilingId) {
			CHECK((p.info.flags & CLAP_PARAM_IS_MODULATABLE) != 0);
		}
	}
	rig.bind(ceilingId);
	REQUIRE(rig.max - rig.min == doctest::Approx(1.0)); // the normalised 0..1 the contract below is written in
	rig.setBaseUnits(0.5);
	const auto peakNow = [&] {
		std::vector<float> in;
		std::vector<float> out;
		runOnAudioThread(rig.chain, 24, 512, in, out, 2.0);
		return peakOf(out, 8192);
	};
	// -30..0 dB linear: 0.5 is -15 dB, and 0.5 + 0.25 is -7.5 dB.
	const double base = peakNow();
	rig.route(0.25);
	const double modulated = peakNow();
	rig.route(0.0);
	const double back = peakNow();
	MESSAGE("ceiling peak: base ", base, " (contract ", std::pow(10.0, -15.0 / 20.0), "), +0.25 ", modulated, " (contract ", std::pow(10.0, -7.5 / 20.0), "), back ", back);
	CHECK(base == doctest::Approx(std::pow(10.0, -15.0 / 20.0)).epsilon(0.01));
	CHECK(modulated == doctest::Approx(std::pow(10.0, -7.5 / 20.0)).epsilon(0.01));
	CHECK(back == doctest::Approx(base).epsilon(0.001));
}

TEST_CASE("tract tinylimit reports its latency only after its first block - the chain learns it through the restart road and a second report asks for nothing") {
	TRACT_SKIP_IF_NOT_BUILT();
	ConduitRig rig("com.mpd.tinylimit", false, tractPath("tinylimit"));
	const auto reported = [&] { return fx::plugin::kAudioOps.latencySamples(storageIn(rig.chain, rig.lane), nullptr, 0, kRate); };
	CHECK(reported() == 0); // before any block it says nothing
	std::vector<float> in;
	std::vector<float> out;
	runOnAudioThread(rig.chain, 4, 512, in, out);
	// THE PLUGIN ASKS FOR THE MAIN THREAD FROM THE AUDIO THREAD (nih-plug does) and says `latency.changed` there: the host's main-thread beat is what runs it.
	service(rig.chain, rig.lane);
	const bool asked = rig.chain.bridge()->takeLeafRequests().restart;
	const uint32_t plugins = reported();
	MESSAGE("tinylimit after its first blocks: restart asked ", asked, ", device still reports ", plugins);
	CHECK(asked);
	CHECK(plugins == 0); // what the chain was told does not move mid-flight
	// THE PLUGIN'S OWN NUMBER, 240 samples (its look-ahead), reaches the chain once the host restarts.
	rig.chain.prepare(kRate, 4096);
	CHECK(reported() == 240);
	CHECK(rig.chain.engine().latencySamples(kRate) == 240);
	// AND IT SAYS IT AGAIN, as it runs on: no further restart.
	runOnAudioThread(rig.chain, 16, 512, in, out);
	service(rig.chain, rig.lane);
	CHECK_FALSE(rig.chain.bridge()->takeLeafRequests().restart);
	CHECK(reported() == 240);
}

TEST_CASE("tract imagine (stereo imager) through the Plugin device: at its defaults a mono sine keeps its energy") {
	TRACT_SKIP_IF_NOT_BUILT();
	TractRig rig("imagine", "com.mpd.imagine");
	logParams("imagine", rig.params);
	logLatencyTail("imagine", rig.raw());
	// AGENTS.md: the crossover sums to an all-pass-equivalent magnitude, flat to +-0.05 dB, and Width 0 leaves the stereo image alone.
	std::vector<float> in;
	std::vector<float> out;
	runOnAudioThread(*rig.chain, 48, 512, in, out);
	logLatencyTail("after processing", rig.raw());
	const size_t from = 12288;
	const double ratio = energy(out.data() + from, out.size() - from) / energy(in.data() + from, in.size() - from);
	MESSAGE("imagine defaults: settled energy ratio out/in = ", ratio);
	CHECK(ratio == doctest::Approx(1.0).epsilon(0.02));
	CHECK(peakOf(in, from) > 0.7);
}

TEST_CASE("tract minitosis through the Plugin device: no effect selected passes the input; Distortion keeps it within its clip range") {
	TRACT_SKIP_IF_NOT_BUILT();
	{
		TractRig rig("minitosis", "com.mpd.minitosis");
		logParams("minitosis", rig.params);
		logLatencyTail("minitosis", rig.raw());
		// THE DEFAULT SELECTION IS EffectKind::None, "audio passes through this track unchanged" (tract-effects, effects/mod.rs).
		std::vector<float> in;
		std::vector<float> out;
		runOnAudioThread(*rig.chain, 24, 512, in, out);
	logLatencyTail("after processing", rig.raw());
		double worst = 0.0;
		for (size_t i = 8192; i < in.size(); ++i) {
			worst = std::max(worst, std::fabs(static_cast<double>(out[i]) - static_cast<double>(in[i])));
		}
		MESSAGE("minitosis default (None): worst |out - in| = ", worst);
		CHECK(worst < 1e-5);
	}
	// SELECT THE DISTORTION EFFECT THROUGH ITS OWN HOST PARAMETER: `Effect` is a stepped parameter indexing the effects in declaration order
	// (None 0, Svf 1, ... Distortion 13). Its default Soft shape is tanh, so |out| < 1 for any input.
	TractRig rig("minitosis", "com.mpd.minitosis");
	rig.set("Effect", 13.0);
	std::vector<float> in;
	std::vector<float> out;
	runOnAudioThread(*rig.chain, 48, 512, in, out, 3.0);
	logLatencyTail("after processing", rig.raw());
	const double peak = peakOf(out, 16384);
	MESSAGE("minitosis Distortion (Soft), input peak 3.0: output peak ", peak);
	CHECK(peak <= 1.0);
	CHECK(peak > 0.5);
}

TEST_CASE("tract multosis through the Plugin device: what it does with no transport and no MIDI") {
	TRACT_SKIP_IF_NOT_BUILT();
	TractRig rig("multosis", "com.mpd.multosis");
	logParams("multosis", rig.params);
	logLatencyTail("multosis", rig.raw());
	std::vector<float> in;
	std::vector<float> out;
	runOnAudioThread(*rig.chain, 48, 512, in, out);
	logLatencyTail("after processing", rig.raw());
	for (const float v : out) {
		REQUIRE(std::isfinite(v));
	}
	const size_t from = 8192;
	const double ratio = energy(out.data() + from, out.size() - from) / energy(in.data() + from, in.size() - from);
	MESSAGE("multosis, no transport, no MIDI: settled energy ratio out/in = ", ratio, ", output peak ", peakOf(out, from));
	// THE SAME WITH THE HOST'S TEMPO (the chain's clock, as the engine hands it to the device): 120 bpm.
	ConduitRig tempoRig("com.mpd.multosis", false, tractPath("multosis"));
	tempoRig.setTempo(120.0);
	std::vector<float> src;
	std::vector<float> o;
	runOnAudioThread(tempoRig.chain, 48, 512, src, o);
	MESSAGE("multosis, tempo 120: settled energy ratio out/in = ", energy(o.data() + from, o.size() - from) / energy(src.data() + from, src.size() - from));
}

TEST_CASE("tract pack through the Plugin device: what the plugin says its tail is decides whether the device holds a tail, and the output decides the rest") {
	TRACT_SKIP_IF_NOT_BUILT();
	// ONE SECOND OF A 0.8 SINE, THEN SILENCE FOR UP TO 20 SECONDS, through the device. The device's `holdsTail` is compared with the plugin's OWN tail report: a finite
	// tail holds until that many samples after the input stopped, an infinite one always, no extension never. The last non-zero output sample is recorded.
	struct Entry { const char* name; const char* id; };
	for (const Entry e : { Entry { "hd26", "com.mpd.hd26" }, Entry { "lincoln", "com.mpd.lincoln" }, Entry { "nap", "com.mpd.nap" }, Entry { "tinylimit", "com.mpd.tinylimit" },
	                       Entry { "imagine", "com.mpd.imagine" }, Entry { "minitosis", "com.mpd.minitosis" }, Entry { "multosis", "com.mpd.multosis" } }) {
		CAPTURE(e.name);
		ConduitRig rig(e.id, false, tractPath(e.name));
		const clap_plugin* plugin = rawIn(rig.chain, rig.lane);
		void* storage = storageIn(rig.chain, rig.lane);
		const auto* tailExt = static_cast<const clap_plugin_tail*>(plugin->get_extension(plugin, CLAP_EXT_TAIL));
		constexpr int kFrames = 512;
		long lastNonZero = -1;
		long lastHeld = -1;
		long inputEnds = 0;
		std::thread audio([&] {
			const size_t sineBlocks = 48000 / kFrames;
			const size_t silentBlocks = 20 * 48000 / kFrames;
			for (size_t b = 0; b < sineBlocks + silentBlocks; ++b) {
				std::vector<float> l(kFrames, 0.0f);
				if (b < sineBlocks) {
					for (int i = 0; i < kFrames; ++i) {
						l[static_cast<size_t>(i)] = static_cast<float>(0.8 * std::sin(2.0 * std::numbers::pi * 440.0 * static_cast<double>(b * kFrames + static_cast<size_t>(i)) / kRate));
					}
					inputEnds = static_cast<long>((b + 1) * kFrames);
				}
				std::vector<float> r = l;
				rig.chain.process(l.data(), r.data(), kFrames);
				for (int i = 0; i < kFrames; ++i) {
					if (l[static_cast<size_t>(i)] != 0.0f || r[static_cast<size_t>(i)] != 0.0f) {
						lastNonZero = static_cast<long>(b * kFrames + static_cast<size_t>(i));
					}
				}
				if (fx::plugin::kAudioOps.holdsTail(storage)) {
					lastHeld = static_cast<long>((b + 1) * kFrames);
				}
				// THE PLUGIN'S OWN REPORT, asked again every block (several of them change it once they have run): a finite tail is held while fewer than that many samples have
				// passed since the input stopped (to the block's resolution), an infinite one always.
				const uint32_t tailNow = tailExt != nullptr ? tailExt->get(plugin) : 0;
				if (b >= sineBlocks && tailExt != nullptr) {
					const long since = static_cast<long>((b + 1) * kFrames) - inputEnds;
					if (tailNow == 0xFFFFFFFFu || since + kFrames <= static_cast<long>(tailNow)) {
						CHECK(fx::plugin::kAudioOps.holdsTail(storage));
					}
					else if (since - kFrames >= static_cast<long>(tailNow)) {
						CHECK_FALSE(fx::plugin::kAudioOps.holdsTail(storage));
					}
				}
			}
		});
		audio.join();
		std::ostringstream line;
		const uint32_t tail = tailExt != nullptr ? tailExt->get(plugin) : 0;
		line << e.name << ": tail after the run " << (tailExt != nullptr ? std::to_string(tail) : std::string("(none)")) << ", last held at " << lastHeld << ", last non-zero output sample "
			 << lastNonZero;
		MESSAGE(line.str());
		if (tailExt == nullptr) {
			CHECK(lastHeld < 0); // judged by its output alone
		}
		if (tailExt != nullptr && tail == 0xFFFFFFFFu) {
			CHECK(fx::plugin::kAudioOps.holdsTail(storage)); // never finishes, however long it has been quiet
		}
	}
}

//================================================================================================//
// MOD-OUTPUTS: THE PLUGIN AS A MODULATION SOURCE (the export bank)                                 //
//================================================================================================//

namespace {

/// TWO PLUGIN DEVICES ON THE MOD-OUTPUTS PROBE (the environment names one file for both): A publishes, B listens. B's control 0 is bound to its gain by touch,
/// so a route onto it reaches B's probe as `param_mod` = amount x the source x the gain's span (2), at time 0 of each piece. The outer host's timers are
/// recorded so a case can fire them.
struct ExportRig {
	OuterRoads outer;
	rack::InnerChain chain { rack::kRackAxes };
	size_t laneA = 0;
	size_t laneB = 0;
	DeviceInstanceId a = kNoInstance;
	DeviceInstanceId b = kNoInstance;
	void* storageA = nullptr;
	void* storageB = nullptr;
	const clap_plugin* pluginA = nullptr;
	const clap_plugin* pluginB = nullptr;

	ExportRig() {
		setGuestPath(FEATHERS_CLAP_MOD_PATH);
		chain.prepare(kRate, 4096);
		chain.adopt(kPluginCatalogue);
		chain.bridge()->setOuterTimerHooks(outer.hooks());
		laneA = seatPlugin(chain);
		a = idIn(chain, laneA);
		laneB = seatPlugin(chain);
		b = idIn(chain, laneB);
		refresh();
		REQUIRE(fx::plugin::acquireControl(storageB, probe::kGainParamId) == 0);
		runBlock(chain);
		beat();
	}
	void refresh() {
		laneA = chain.engine().slotOf(a);
		laneB = chain.engine().slotOf(b);
		storageA = storageIn(chain, laneA);
		storageB = storageIn(chain, laneB);
		pluginA = rawIn(chain, laneA);
		pluginB = rawIn(chain, laneB);
	}
	/// THE MESSAGE THREAD'S BEAT FOR BOTH DEVICES, and the record handed to the engine.
	void beat() {
		service(chain, laneA);
		service(chain, laneB);
		chain.bridge()->drain();
	}
	[[nodiscard]] backplane::Source exportOf(size_t k) const { return backplane::Source::output(a, k); }
	[[nodiscard]] backplane::Destination controlB() const { return backplane::Destination::control(b, kBank0); }
};

/// B's `param_mod` events on the gain, in order, from its report.
std::vector<double> gainModsOf(const clap_plugin* plugin) {
	const probe::Report rep = reportOf(plugin);
	std::vector<double> out;
	for (uint32_t i = 0; i < std::min(rep.eventCount, probe::kMaxLoggedEvents); ++i) {
		if (rep.events[i].type == CLAP_EVENT_PARAM_MOD && rep.events[i].paramId == probe::kGainParamId) {
			out.push_back(rep.events[i].value);
		}
	}
	return out;
}

} // namespace

TEST_CASE("mod-outputs: the plugin's outputs are prefilled into the export bank in its own order, and only bound ones are shown") {
	ExportRig rig;
	fx::plugin::ExportBinding e;
	REQUIRE(fx::plugin::exportOf(rig.storageA, 0, &e));
	CHECK(e.id == probe::kRampOutputId);
	CHECK(e.name == "Ramp");
	CHECK_FALSE(e.bipolar);
	REQUIRE(fx::plugin::exportOf(rig.storageA, 1, &e));
	CHECK(e.id == probe::kSwingOutputId);
	CHECK(e.bipolar);
	CHECK_FALSE(fx::plugin::exportOf(rig.storageA, 2, &e));
	CHECK(fx::plugin::exportsOnMask(rig.storageA) == 0b11u);
	// THE ROW'S MIRRORS: on, and the polarity the engine reads.
	rack::RackBridge* bridge = rig.chain.bridge();
	CHECK(bridge->fieldAt(rig.a, fx::plugin::exportOnControl(0)) == 1.0f);
	CHECK(bridge->fieldAt(rig.a, fx::plugin::exportOnControl(1)) == 1.0f);
	CHECK(bridge->fieldAt(rig.a, fx::plugin::exportOnControl(2)) == 0.0f);
	CHECK(bridge->fieldAt(rig.a, fx::plugin::exportBipolarControl(0)) == 0.0f);
	CHECK(bridge->fieldAt(rig.a, fx::plugin::exportBipolarControl(1)) == 1.0f);
	// THE HOST SAYS WHAT IT HONOURS: both values of a stereo output, and nothing per voice.
	const probe::Report rep = reportOf(rig.pluginA);
	REQUIRE(rep.modHostSeen);
	CHECK(rep.modHostFlags == OPTIN_MOD_OUTPUTS_HOST_STEREO);
	// NOTHING OFFERS AN EXPORT UNTIL A CARD SHOWS THE BOUND ONES: the declaration hides all sixteen, and a host keeping no card's word shows none.
	CHECK(fx::plugin::kDescriptor.outputsShownByDefault() == 0u);
	CHECK(bridge->outputsShown(rig.a) == 0u);
}

TEST_CASE("mod-outputs: the plugin's ramp routed to another device's control arrives one tick after the call that made it, by value") {
	ExportRig rig;
	rack::RackBridge* bridge = rig.chain.bridge();
	REQUIRE(bridge->mayRoute(rig.exportOf(0), rig.controlB()));
	bridge->setRouteAmount(rig.exportOf(0), rig.controlB(), 0.5f);
	bridge->drain();
	const size_t before = gainModsOf(rig.pluginB).size();
	const uint32_t callsBefore = reportOf(rig.pluginA).process;
	runBlock(rig.chain, 512); // eight pieces
	const std::vector<double> mods = gainModsOf(rig.pluginB);
	REQUIRE(mods.size() == before + 8);
	CHECK(reportOf(rig.pluginA).process == callsBefore + 8);
	for (size_t j = 0; j < 8; ++j) {
		CAPTURE(j);
		// PIECE j READS WHAT A's CALL BEFORE IT LEFT: the ramp after call (callsBefore + j), times the amount and the gain's span.
		const double expected = 0.5 * static_cast<double>(probe::rampValue(callsBefore + static_cast<uint32_t>(j))) * (probe::kGainMax - probe::kGainMin);
		CHECK(mods[before + j] == doctest::Approx(expected).epsilon(1e-5));
	}
	// AND THE SOURCE AS THE ENGINE READS IT AFTER THE RUN: the ramp after A's last call.
	CHECK(fx::plugin::exportValueForTest(rig.storageA, 0) == probe::rampValue(callsBefore + 8));
}

TEST_CASE("mod-outputs: a stereo output reaches its export as a pair left then right and goes back to one value when the plugin says so") {
	ExportRig rig;
	rack::RackBridge* bridge = rig.chain.bridge();
	const auto& engine = rig.chain.engine();
	const auto left = [&](size_t k) { return *engine.outputCellOf(rig.a, k); };
	const auto right = [&](size_t k) { return *engine.outputCellROf(rig.a, k); };
	CHECK(bridge->fieldAt(rig.a, fx::plugin::exportStereoControl(1)) == 0.0f);
	for (const bool pair : { true, false }) {
		CAPTURE(pair);
		probeExt(rig.pluginA).stereoSwing(rig.pluginA, pair);
		for (int i = 0; i < 3; ++i) {
			rig.beat();
			runBlock(rig.chain);
		}
		rig.beat();
		CHECK(bridge->fieldAt(rig.a, fx::plugin::exportStereoControl(0)) == 0.0f);
		CHECK(bridge->fieldAt(rig.a, fx::plugin::exportStereoControl(1)) == (pair ? 1.0f : 0.0f));
		for (int piece = 0; piece < 5; ++piece) {
			CAPTURE(piece);
			runBlock(rig.chain);
			const uint32_t calls = reportOf(rig.pluginA).process;
			CHECK_FALSE(engine.emitsPairForTest(rig.laneA, 0));
			CHECK(engine.emitsPairForTest(rig.laneA, 1) == pair);
			// AFTER A ONE-PIECE BLOCK the cells hold what its call left. The mono ramp says one value to both ears.
			CHECK(left(0) == probe::rampValue(calls));
			CHECK(right(0) == probe::rampValue(calls));
			CHECK(left(1) == probe::swingValue(calls));
			CHECK(right(1) == (pair ? probe::swingRight(calls) : probe::swingValue(calls)));
		}
	}
}

TEST_CASE("mod-outputs: a bipolar output keeps its sign and scale") {
	ExportRig rig;
	rack::RackBridge* bridge = rig.chain.bridge();
	bridge->setRouteAmount(rig.exportOf(1), rig.controlB(), 0.5f);
	bridge->drain();
	const size_t before = gainModsOf(rig.pluginB).size();
	const uint32_t callsBefore = reportOf(rig.pluginA).process;
	runBlock(rig.chain, 256); // four pieces: a whole swing
	const std::vector<double> mods = gainModsOf(rig.pluginB);
	REQUIRE(mods.size() >= before + 3);
	bool sawNegative = false;
	size_t at = before;
	double last = 0.0;
	for (size_t j = 0; j < 4; ++j) {
		const double expected = 0.5 * static_cast<double>(probe::swingValue(callsBefore + static_cast<uint32_t>(j))) * (probe::kGainMax - probe::kGainMin);
		if (j > 0 && expected == last) {
			continue; // an unchanged offset is not sent again
		}
		CAPTURE(j);
		REQUIRE(at < mods.size());
		CHECK(mods[at] == doctest::Approx(expected).epsilon(1e-5));
		sawNegative = sawNegative || mods[at] < 0.0;
		last = expected;
		++at;
	}
	CHECK(sawNegative);
}

TEST_CASE("mod-outputs: an export routed keeps the plugin running while it is silent, and it may sleep once the route is gone") {
	ExportRig rig;
	rack::RackBridge* bridge = rig.chain.bridge();
	// NOTHING ROUTED: the device holds nothing its silent output does not show.
	rig.beat();
	CHECK_FALSE(fx::plugin::kAudioOps.holdsTail(rig.storageA));
	bridge->setRouteAmount(rig.exportOf(0), rig.controlB(), 0.5f);
	bridge->drain();
	// THE ROUTE REACHES THE DEVICE ON ITS OWN BEAT: the outer host's timer, nothing else.
	REQUIRE_FALSE(rig.outer.timers.empty());
	for (const auto& [id, period] : rig.outer.timers) {
		(void)period;
		(void)bridge->onOuterTimer(id);
	}
	CHECK(fx::plugin::kAudioOps.holdsTail(rig.storageA));
	// SILENCE IN, SILENCE OUT, AND STILL CALLED: the export moves on every block, and the engine says it may not sleep.
	const uint32_t calls = reportOf(rig.pluginA).process;
	std::vector<float> l(64, 0.0f);
	std::vector<float> r(64, 0.0f);
	for (int i = 0; i < 4; ++i) {
		std::thread audio([&] { rig.chain.process(l.data(), r.data(), 64); });
		audio.join();
	}
	CHECK(reportOf(rig.pluginA).process == calls + 4);
	CHECK(std::all_of(l.begin(), l.end(), [](float v) { return v == 0.0f; }));
	CHECK(rig.chain.engine().holdsTail());
	// THE ROUTE GONE: on the next beat the device holds nothing.
	bridge->setRouteAmount(rig.exportOf(0), rig.controlB(), 0.0f);
	bridge->drain();
	for (const auto& [id, period] : rig.outer.timers) {
		(void)period;
		(void)bridge->onOuterTimer(id);
	}
	CHECK_FALSE(fx::plugin::kAudioOps.holdsTail(rig.storageA));
	CHECK_FALSE(rig.chain.engine().holdsTail());
}

TEST_CASE("mod-outputs: an export routed onto the plugin's own control is refused, with a reason") {
	ExportRig rig;
	rack::RackBridge* bridge = rig.chain.bridge();
	// A's control 0 bound to its own gain, so the control is a destination at all.
	REQUIRE(fx::plugin::acquireControl(rig.storageA, probe::kGainParamId) == 0);
	runBlock(rig.chain);
	rig.beat();
	const backplane::Destination own = backplane::Destination::control(rig.a, kBank0);
	const DeviceInstanceId one = bridge->addDevice(kConstDesc.traits.tag);
	REQUIRE(one != kNoInstance);
	bridge->drain();
	REQUIRE(bridge->mayRoute(backplane::Source::output(one, 0), own)); // a modulator may reach it: the control takes routes
	CHECK_FALSE(bridge->mayRoute(rig.exportOf(0), own));
	bridge->setRouteAmount(rig.exportOf(0), own, 0.5f);
	CHECK(bridge->routeAmount(rig.exportOf(0), own) == 0.0f);
	// REFUSED WITH A REASON, never silently: the pair's own reason, since the control by itself takes routes.
	CHECK(bridge->routeRefusalOf(own) == nullptr);
	const char* why = bridge->routeRefusalOf(rig.exportOf(0), own);
	REQUIRE(why != nullptr);
	CHECK(std::string(why) == rack::ChainRecord::kSelfRouteRefusal);
	CHECK(std::string(why).find("its own controls") != std::string::npos);
	CHECK(bridge->routeRefusalOf(backplane::Source::output(one, 0), own) == nullptr); // a route that is allowed has no reason
}

TEST_CASE("mod-outputs: routes from exports survive save and load, and with the plugin missing or its output gone the route stands at the rest value") {
	std::vector<uint8_t> body;
	{
		ExportRig rig;
		rig.chain.bridge()->setRouteAmount(rig.exportOf(0), rig.controlB(), 0.5f);
		rig.chain.bridge()->setRouteAmount(rig.exportOf(1), rig.controlB(), 0.25f);
		rig.chain.bridge()->drain();
		runBlock(rig.chain, 128);
		rig.beat();
		body = saveChain(rig.chain);
	}
	// LOADED WITH THE PLUGIN THERE: both routes, both exports bound by id, and values flowing again.
	{
		setGuestPath(FEATHERS_CLAP_MOD_PATH);
		rack::InnerChain fresh { rack::kRackAxes };
		fresh.prepare(kRate, 4096);
		fresh.adopt(kPluginCatalogue);
		REQUIRE(fresh.loadState(body.data(), body.size()));
		REQUIRE(fresh.engine().chainLength(0) == 2);
		const size_t laneA = fresh.engine().deviceAtPosition(0);
		const DeviceInstanceId a = idIn(fresh, laneA);
		const DeviceInstanceId b = idIn(fresh, fresh.engine().deviceAtPosition(1));
		CHECK(fresh.bridge()->routeAmount(backplane::Source::output(a, 0), backplane::Destination::control(b, kBank0)) == 0.5f);
		CHECK(fresh.bridge()->routeAmount(backplane::Source::output(a, 1), backplane::Destination::control(b, kBank0)) == 0.25f);
		fx::plugin::ExportBinding e;
		REQUIRE(fx::plugin::exportOf(storageIn(fresh, laneA), 1, &e));
		CHECK(e.id == probe::kSwingOutputId);
		const uint32_t calls = reportOf(rawIn(fresh, laneA)).process;
		runBlock(fresh, 64);
		CHECK(fx::plugin::exportValueForTest(storageIn(fresh, laneA), 0) == probe::rampValue(calls + 1));
		// ITS BIPOLAR OUTPUT WITHDRAWN BY THE PLUGIN: the export goes off at the rest value, the route stands, the ramp still flows.
		probeExt(rawIn(fresh, laneA)).dropSwing(rawIn(fresh, laneA));
		service(fresh, laneA);
		fresh.bridge()->drain();
		CHECK(fx::plugin::exportsOnMask(storageIn(fresh, laneA)) == 0b01u);
		CHECK(fresh.bridge()->fieldAt(a, fx::plugin::exportOnControl(1)) == 0.0f);
		CHECK(fx::plugin::exportValueForTest(storageIn(fresh, laneA), 1) == 0.0f);
		CHECK(fresh.bridge()->routeAmount(backplane::Source::output(a, 1), backplane::Destination::control(b, kBank0)) == 0.25f);
		REQUIRE(fx::plugin::exportOf(storageIn(fresh, laneA), 1, &e)); // still bound, by id, for when it comes back
		CHECK(e.id == probe::kSwingOutputId);
	}
	// LOADED WITH THE PLUGIN MISSING: the routes stand, every export publishes its rest value.
	{
		setGuestPath("/nonexistent/feathers_clap_probe_mod.clap");
		rack::InnerChain missing { rack::kRackAxes };
		missing.prepare(kRate, 4096);
		missing.adopt(kPluginCatalogue);
		REQUIRE(missing.loadState(body.data(), body.size()));
		REQUIRE(missing.engine().chainLength(0) == 2);
		const size_t laneA = missing.engine().deviceAtPosition(0);
		const DeviceInstanceId a = idIn(missing, laneA);
		CHECK(fx::plugin::statusForTest(storageIn(missing, laneA)).missing);
		const DeviceInstanceId b = idIn(missing, missing.engine().deviceAtPosition(1));
		CHECK(missing.bridge()->routeAmount(backplane::Source::output(a, 0), backplane::Destination::control(b, kBank0)) == 0.5f);
		runBlock(missing, 128);
		CHECK(fx::plugin::exportValueForTest(storageIn(missing, laneA), 0) == 0.0f);
		CHECK(fx::plugin::exportsOnMask(storageIn(missing, laneA)) == 0u);
		fx::plugin::ExportBinding e;
		CHECK(fx::plugin::exportOf(storageIn(missing, laneA), 0, &e)); // the binding kept verbatim for when the plugin returns
		CHECK(e.id == probe::kRampOutputId);
	}
	setGuestPath(kProbePath);
}

//================================================================================================//
// MOD-OUTPUTS END TO END: a real plugin's modulation outputs routed onto another device's control   //
//================================================================================================//

namespace {

/// A DEVICE THAT RECORDS ITS ONE CONTROL AS RESOLVED, each piece (base plus what routes add): the destination a real guest's export is routed onto.
std::vector<float>& recorderLog() {
	static std::vector<float> log;
	return log;
}
struct Recorder {
	int unused = 0;
};
constexpr device::ParamDesc kRecorderParams[] = {
	device::ParamDesc { .key = "level", .name = "Test Level", .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false, .unit = device::Unit::Number,
		                .names = {}, .modulatable = true, .tooltip = "A level the case reads back" },
};
const device::AudioOps kRecorderOps {
	.stateBytes = sizeof(Recorder),
	.stateAlign = alignof(Recorder),
	.construct = [](void* s) { new (s) Recorder {}; },
	.destruct = [](void* s) { static_cast<Recorder*>(s)->~Recorder(); },
	.prepare = [](void*, double, int) {},
	.reset = [](void*) {},
	.setFields =
	    [](void*, const float* fields, size_t n) {
		    if (n > 0) {
			    recorderLog().push_back(fields[0]);
		    }
	    },
	.processStereo = [](void*, float*, float*, int) {},
};
const device::Descriptor kRecorderDesc {
	.traits = { .tag = "TREC", .name = "Test Recorder", .hasCard = false, .hasExpanded = false, .perVoiceControl = -1 },
	.params = kRecorderParams,
	.outputs = {},
	.audio = &kRecorderOps,
};
const device::Descriptor* findWithRecorder(void* ctx, const char* tag) {
	if (device::sameTag(tag, kRecorderDesc.traits.tag)) {
		return &kRecorderDesc;
	}
	return findPlugin(ctx, tag);
}
const device::Catalogue kRecorderCatalogue { nullptr, &findWithRecorder };

} // namespace

TEST_CASE("mod-outputs end to end: a real guest's modulation outputs are prefilled, and one routed onto another device's control arrives a tick later by value") {
	const char* named = std::getenv("FEATHERS_MODOUTPUTS_GUEST");
	const char* path = named != nullptr ? named : kDemoGuest;
	if (path == nullptr) {
		MESSAGE("SKIPPED: set FEATHERS_MODOUTPUTS_GUEST to a plugin built with the mod-outputs extension");
		return;
	}
	setGuestPath(path);
	rack::InnerChain chain { rack::kRackAxes };
	chain.prepare(kRate, 4096);
	chain.adopt(kRecorderCatalogue);
	// A TEMPO AND A RUNNING TRANSPORT: a guest's tempo-synced curves freeze without one. 240 BPM, so a beat-long curve turns over within the run.
	device::TransportClock clock = device::TransportClock::fromSecondsPerBeat(0.25);
	clock.playing = true;
	clock.songPositionBeats = 0.0;
	clock.songPositionSeconds = 0.0;
	chain.setTransportClock(clock);
	const size_t lane = seatPlugin(chain);
	const DeviceInstanceId a = idIn(chain, lane);
	REQUIRE_MESSAGE(fx::plugin::statusForTest(storageIn(chain, lane)).active, fx::plugin::statusForTest(storageIn(chain, lane)).error);
	const DeviceInstanceId rec = chain.bridge()->addDevice(kRecorderDesc.traits.tag);
	REQUIRE(rec != kNoInstance);
	chain.bridge()->drain();
	service(chain, lane);
	chain.bridge()->drain();
	void* storage = storageIn(chain, lane);
	// THE GUEST'S OWN DECLARATION, PREFILLED IN ITS ORDER: as many exports as it declares (at most sixteen), each on.
	size_t declared = 0;
	fx::plugin::ExportBinding e;
	while (declared < fx::plugin::kExportCount && fx::plugin::exportOf(storage, declared, &e)) {
		MESSAGE("export ", declared, ": id ", e.id, " '", e.name, "'", (e.bipolar ? " bipolar" : " unipolar"));
		++declared;
	}
	REQUIRE(declared >= 1);
	CHECK(fx::plugin::exportsOnMask(storage) == (1u << declared) - 1u);

	// WHICH OF ITS OUTPUTS MOVE with the transport running and no audio in (a curve on a gate or an audio trigger stands still): watched for a while first.
	std::vector<float> wlo(declared, 2.0f);
	std::vector<float> whi(declared, -2.0f);
	for (int piece = 0; piece < 400; ++piece) {
		runBlock(chain, 64);
		for (size_t k = 0; k < declared; ++k) {
			wlo[k] = std::min(wlo[k], fx::plugin::exportValueForTest(storage, k));
			whi[k] = std::max(whi[k], fx::plugin::exportValueForTest(storage, k));
		}
	}
	size_t moving = declared;
	for (size_t k = 0; k < declared; ++k) {
		MESSAGE("export ", k, " over 400 pieces: ", wlo[k], " .. ", whi[k]);
		if (moving == declared && whi[k] - wlo[k] > 0.1f) {
			moving = k;
		}
	}
	REQUIRE_MESSAGE(moving < declared, "no output of the guest moved");
	// THAT EXPORT ROUTED, AT FULL AMOUNT, ONTO THE RECORDER'S LEVEL (base 0): what the recorder resolves in each piece is the value the guest left after its
	// call in the piece before, as our host took it.
	const backplane::Source src = backplane::Source::output(a, moving);
	const backplane::Destination dst = backplane::Destination::control(rec, 0);
	REQUIRE(chain.bridge()->mayRoute(src, dst));
	chain.bridge()->setRouteAmount(src, dst, 1.0f);
	chain.bridge()->drain();
	runBlock(chain, 64);
	float lo = 1.0f;
	float hi = 0.0f;
	for (int piece = 0; piece < 200; ++piece) {
		const float before = fx::plugin::exportValueForTest(storage, moving);
		recorderLog().clear();
		runBlock(chain, 64);
		if (piece % 16 == 0) {
			service(chain, lane);
		}
		REQUIRE(recorderLog().size() == 1);
		CAPTURE(piece);
		CHECK(recorderLog()[0] == doctest::Approx(std::clamp(before, 0.0f, 1.0f)).epsilon(1e-6));
		lo = std::min(lo, before);
		hi = std::max(hi, before);
	}
	MESSAGE("routed export ", moving, " over 200 pieces: ", lo, " .. ", hi);
	CHECK(hi - lo > 0.1f); // the guest's curve moved: the values compared above are not one constant
	setGuestPath(kProbePath);
}

TEST_CASE("mod-outputs: an export is named by the plugin's own output, under the plugin's own name, and the name follows a rebinding and the plugin's changed") {
	ExportRig rig;
	rack::RackBridge* bridge = rig.chain.bridge();
	rig.beat();
	// THE PLUGIN'S NAMES, not "Plugin E01": each export after the output it reads, the device after the plugin.
	CHECK(bridge->outputLabel(rig.a, 0) == "Ramp");
	CHECK(bridge->outputLabel(rig.a, 1) == "Swing");
	CHECK(bridge->outputLabel(rig.a, 2) == "Plugin E03"); // unbound: the declared name, and never shown
	CHECK(bridge->deviceCaptionOf(rig.a) == "Feathers Test Probe");
	// REBOUND: export 0 now reads the swing, and is called so.
	REQUIRE(fx::plugin::bindExport(rig.storageA, 0, probe::kSwingOutputId));
	CHECK(bridge->outputLabel(rig.a, 0) == "Swing");
	// THE PLUGIN WITHDRAWS THE SWING: both exports reading it go off, and their captions go with them.
	probeExt(rig.pluginA).dropSwing(rig.pluginA);
	rig.beat();
	CHECK(fx::plugin::exportsOnMask(rig.storageA) == 0u);
	CHECK(bridge->outputLabel(rig.a, 0) == "Plugin E01");
	CHECK(bridge->outputLabel(rig.a, 1) == "Plugin E02");
	// A USER'S OWN LABEL STILL WINS OVER A CAPTION.
	REQUIRE(fx::plugin::bindExport(rig.storageA, 0, probe::kRampOutputId));
	CHECK(bridge->outputLabel(rig.a, 0) == "Ramp");
	bridge->setOutputLabel(rig.a, 0, "My Ramp");
	CHECK(bridge->outputLabel(rig.a, 0) == "My Ramp");
}

TEST_CASE("param-mod-display: a parameter modulated by its value carries its base and the live offset and one that goes quiet is not marked") {
	ValueRig rig(0.25f);
	for (int i = 0; i < 4; ++i) {
		rig.piece();
	}
	fx::plugin::publishModDisplay(rig.storage);
	probe::ModRead gain = modReadOf(rig.plugin, probe::kGainParamId);
	REQUIRE(gain.answered);
	CHECK(gain.flags == (kMapped | kModulated));
	CHECK(gain.valueFlags == (OPTIN_PARAM_MOD_DISPLAY_HAS_BASE | OPTIN_PARAM_MOD_DISPLAY_HAS_LIVE_OFFSET));
	CHECK(gain.base == 0.5);
	REQUIRE(rig.said().gain > 0.5);
	CHECK(gain.base + gain.liveOffset == doctest::Approx(rig.said().gain).epsilon(1e-9));
	probeOf(rig.plugin)->reuseGain(rig.plugin, probe::kGainParamId, "Gain", 0.0, 2.0, 0.5, 0u);
	rig.beat();
	fx::plugin::publishModDisplay(rig.storage);
	gain = modReadOf(rig.plugin, probe::kGainParamId);
	CHECK(gain.flags == 0u);
	CHECK(gain.valueFlags == 0u);
}

//================================================================================================//
// THE GUEST DEMO (examples/guest-demo): with the opt-in and without it                            //
//================================================================================================//

#ifdef FEATHERS_GUEST_DEMO_PATH
namespace {

/// A parameter's id as the demo makes it from its name.
uint32_t demoId(const char* name) {
	uint32_t h = 0;
	for (const char* c = name; *c != 0; ++c) {
		h = h * 31u + static_cast<uint8_t>(*c);
	}
	return h & ~(1u << 31);
}

double demoValue(const clap_plugin* plugin, uint32_t id) {
	const auto* params = static_cast<const clap_plugin_params*>(plugin->get_extension(plugin, CLAP_EXT_PARAMS));
	double v = -1.0;
	REQUIRE(params != nullptr);
	REQUIRE(params->get_value(plugin, id, &v));
	return v;
}

} // namespace

TEST_CASE("param-mod-display: reading a base sends nothing over a hand until the plugin has said it draws that very control from it") {
	ValueRig rig(0.25f, -1.0);
	const DeviceInstanceId held = rig.chain.bridge()->addDevice(kConstDesc.traits.tag);
	REQUIRE(held != kNoInstance);
	rig.chain.bridge()->drain();
	rig.route(0.0f);
	rig.chain.bridge()->setRouteAmount(backplane::Source::output(held, 0), rig.control(0), 0.25f);
	rig.chain.bridge()->drain();
	for (int i = 0; i < 4; ++i) {
		rig.piece();
	}
	const double offset = rig.said().gain - 0.5;
	REQUIRE(offset > 0.0);
	const auto hand = [&](double v) {
		emitValue(rig.plugin, probe::kGainParamId, v);
		runBlock(rig.chain, 64);
		rig.beat();
		fx::plugin::publishModDisplay(rig.storage);
		const probe::ModRead read = modReadOf(rig.plugin, probe::kGainParamId);
		rig.piece();
		rig.piece();
		return read;
	};
	emitGesture(rig.plugin, probe::kGainParamId, true);
	rig.piece();
	// READ, BUT NOT SAID: the plugin holds what its hand set, and nothing of ours.
	(void)hand(1.2);
	CHECK(rig.said().gain == doctest::Approx(1.2).epsilon(1e-5));
	CHECK(hand(1.3).liveOffset == doctest::Approx(0.0));
	// SAID OF ANOTHER PARAMETER: still nothing over this one.
	REQUIRE(modProbe(rig.plugin).drawsFromBase(rig.plugin, probe::kModeParamId));
	(void)hand(1.4);
	CHECK(rig.said().gain == doctest::Approx(1.4).epsilon(1e-5));
	// SAID OF THIS ONE: from its next read on, the sum.
	REQUIRE(modProbe(rig.plugin).drawsFromBase(rig.plugin, probe::kGainParamId));
	(void)hand(1.0);
	CHECK(rig.said().gain == doctest::Approx(1.0 + offset).epsilon(1e-5));
	// EVERY NUMBER OF THE EXTENSION name the one table: v1 (what a guest of today asks for) and the drafts 5, 4 and 3 before it, which a guest built against one is still served by.
	CHECK(reportOf(rig.plugin).numberBeforeSame);
	CHECK(reportOf(rig.plugin).numberDraft5Same);
	CHECK(reportOf(rig.plugin).numberDraft3Same);
	emitGesture(rig.plugin, probe::kGainParamId, false);
}

TEST_CASE("param-mod-display: a hand on a parameter modulated by its value moves the base the plugin's editor is told as it goes, with a gesture or without, and the route stands") {
	// THE PLUGIN HANDING BACK WHAT IT IS SENT (echo 0) must not walk the base off by the offset.
	for (const auto& [gesture, echo] : { std::pair { true, -1.0 }, { false, -1.0 }, { true, 0.0 }, { false, 0.0 } }) {
		CAPTURE(gesture);
		CAPTURE(echo);
		ValueRig rig(0.25f, echo);
		REQUIRE(modProbe(rig.plugin).drawsFromBase(rig.plugin, probe::kGainParamId));
		// A SOURCE THAT HOLDS STILL in the ramp's place, so what is added is one number throughout.
		const DeviceInstanceId held = rig.chain.bridge()->addDevice(kConstDesc.traits.tag);
		REQUIRE(held != kNoInstance);
		rig.chain.bridge()->drain();
		rig.route(0.0f);
		const backplane::Source still = backplane::Source::output(held, 0);
		rig.chain.bridge()->setRouteAmount(still, rig.control(0), 0.25f);
		rig.chain.bridge()->drain();
		for (int i = 0; i < 4; ++i) {
			rig.piece();
		}
		const double offset = rig.said().gain - 0.5;
		REQUIRE(offset > 0.0);
		if (gesture) {
			emitGesture(rig.plugin, probe::kGainParamId, true);
			rig.piece();
		}
		// A DRAG: a long step, then short ones (each under half a percent of the range from the one before), then another long one.
		for (const double v : { 1.2, 1.204, 1.208, 1.212, 0.9 }) {
			CAPTURE(v);
			emitValue(rig.plugin, probe::kGainParamId, v);
			runBlock(rig.chain, 64); // the host has heard it; the row has not
			fx::plugin::publishModDisplay(rig.storage);
			CHECK(modReadOf(rig.plugin, probe::kGainParamId).base == v);
			runBlock(rig.chain, 64); // and one more block before the row shows it: under a gesture the offset is already on the hand's value
			CHECK(rig.said().gain == doctest::Approx(gesture ? v + offset : v).epsilon(1e-5));
			rig.beat();
			CHECK(rig.base() == static_cast<float>(v / 2.0));
			rig.piece();
			fx::plugin::publishModDisplay(rig.storage);
			const probe::ModRead read = modReadOf(rig.plugin, probe::kGainParamId);
			CHECK(read.base == doctest::Approx(v).epsilon(1e-6));
			// THIS PLUGIN DRAWS FROM OUR BASE (it said so, and has read one), so the offset goes on over its hand as without a gesture, and is what it holds.
			CHECK(read.liveOffset == doctest::Approx(offset).epsilon(1e-5));
			CHECK(rig.said().gain == doctest::Approx(v + offset).epsilon(1e-5));
		}
		if (gesture) {
			emitGesture(rig.plugin, probe::kGainParamId, false);
		}
		rig.piece();
		rig.piece();
		fx::plugin::publishModDisplay(rig.storage);
		const probe::ModRead after = modReadOf(rig.plugin, probe::kGainParamId);
		CHECK(after.base == doctest::Approx(0.9).epsilon(1e-6));
		CHECK(after.liveOffset == doctest::Approx(offset).epsilon(1e-5));
		CHECK(rig.said().gain == doctest::Approx(0.9 + offset).epsilon(1e-5));
		CHECK(rig.chain.bridge()->routeAmount(still, rig.control(0)) == 0.25f);
	}
}

TEST_CASE("the guest demo built without the opt-in is a plain plugin whose parameters a route reaches by their value and which offers no outputs") {
	for (const bool opted : { false, true }) {
		CAPTURE(opted);
		setGuestPath(opted ? FEATHERS_GUEST_DEMO_PATH : FEATHERS_GUEST_DEMO_BARE_PATH);
		rack::InnerChain chain { rack::kRackAxes };
		chain.prepare(kRate, 4096);
		chain.adopt(kPluginCatalogue);
		const size_t lane = seatPlugin(chain);
		const DeviceInstanceId id = idIn(chain, lane);
		const DeviceInstanceId ramp = chain.bridge()->addDevice(kRampDesc.traits.tag);
		REQUIRE(ramp != kNoInstance);
		chain.bridge()->drain();
		void* storage = storageIn(chain, lane);
		REQUIRE_MESSAGE(fx::plugin::statusForTest(storage).active, fx::plugin::statusForTest(storage).error);
		service(chain, lane);
		chain.bridge()->drain();
		REQUIRE(fx::plugin::paramCount(storage) == 6); // Shape is no parameter of it
		CHECK(fx::plugin::paramRow(storage, 0)->name == "Rate");
		for (size_t i = 0; i < 6; ++i) {
			CHECK(fx::plugin::paramRow(storage, i)->modulatable); // automatable, none flagged: all by their value
		}
		// SIXTEEN OUTPUTS WITH THE OPT-IN, NONE WITHOUT.
		CHECK(fx::plugin::exportsOnMask(storage) == (opted ? 0xFFFFu : 0u));
		const uint32_t depth = demoId("depth");
		const int taken = fx::plugin::acquireControl(storage, depth);
		REQUIRE(taken >= 0); // each parameter has its control, in its own order
		const size_t control = kBank0 + static_cast<size_t>(taken);
		runBlock(chain, 64);
		service(chain, lane);
		chain.bridge()->drain();
		const float base = chain.bridge()->fieldAt(id, control);
		CHECK(base == doctest::Approx(0.6f));
		const backplane::Source source = backplane::Source::output(ramp, 0);
		const backplane::Destination dst = backplane::Destination::control(id, control);
		REQUIRE(chain.bridge()->mayRoute(source, dst));
		chain.bridge()->setRouteAmount(source, dst, 0.3f);
		chain.bridge()->drain();
		runBlock(chain, 64);
		for (int piece = 0; piece < 6; ++piece) {
			const float reading = rampLog().back();
			runBlock(chain, 64);
			CHECK(demoValue(rawIn(chain, lane), depth) == doctest::Approx(std::clamp(base + 0.3f * reading, 0.0f, 1.0f)).epsilon(1e-6));
		}
		CHECK(chain.bridge()->fieldAt(id, control) == base);
		chain.bridge()->setRouteAmount(source, dst, 0.0f);
		chain.bridge()->drain();
		runBlock(chain, 64);
		CHECK(demoValue(rawIn(chain, lane), depth) == doctest::Approx(base).epsilon(1e-7));
	}
	setGuestPath(kProbePath);
}
#endif

//================================================================================================//
// LEVEL 3: a plugin's declaration, read and admitted                                              //
//================================================================================================//

namespace {

hosting::Declaration goodDeclaration() {
	hosting::Declaration d;
	hosting::Declaration::Control mode;
	mode.key = "mode";
	mode.name = "Mode";
	mode.kind = OPTIN_CONTROL_CHOICE;
	mode.choices = { "One", "Two", "Three" };
	mode.def = 1.0;
	hosting::Declaration::Control gain;
	gain.key = "row.1.gain";
	gain.name = "Gain";
	gain.tooltip = "How loud";
	gain.unit = OPTIN_UNIT_DECIBEL;
	gain.flags = OPTIN_CONTROL_MODULATABLE | OPTIN_CONTROL_STEREO | OPTIN_CONTROL_UNBOUNDED;
	gain.min = -24.0;
	gain.max = 24.0;
	gain.gate = 0;
	gain.gateMask = 0b110;
	hosting::Declaration::Control on;
	on.key = "on";
	on.name = "On";
	on.kind = OPTIN_CONTROL_SWITCH;
	on.def = 1.0;
	d.controls = { mode, gain, on };
	d.sources = { { "env", "Envelope", 0u }, { "lfo", "Wobble", OPTIN_SOURCE_BIPOLAR } };
	d.retired = { "old_gain" };
	return d;
}

} // namespace

TEST_CASE("level 3: a declaration a host cannot take is refused with the rule it breaks") {
	REQUIRE(hosting::admissionRefusal(goodDeclaration()).empty());
	using Break = std::pair<const char*, std::function<void(hosting::Declaration&)>>;
	const Break breaks[] = {
		{ "no controls", [](auto& d) { d.controls.clear(); } },
		{ "a key is made of", [](auto& d) { d.controls[1].key = "Gain"; } },
		{ "a key is made of", [](auto& d) { d.controls[1].key = ""; } },
		{ "declared twice", [](auto& d) { d.controls[1].key = "mode"; } },
		{ "retired key", [](auto& d) { d.controls[1].key = "old_gain"; } },
		{ "has no name", [](auto& d) { d.controls[1].name = ""; } },
		{ "does not know", [](auto& d) { d.controls[1].kind = 9; } },
		{ "range or default", [](auto& d) { d.controls[1].max = d.controls[1].min; } },
		{ "range or default", [](auto& d) { d.controls[1].def = 25.0; } },
		{ "range or default", [](auto& d) { d.controls[1].min = std::numeric_limits<double>::quiet_NaN(); } },
		{ "two named entries", [](auto& d) { d.controls[0].choices = { "One" }; } },
		{ "two named entries", [](auto& d) { d.controls[0].choices[2] = ""; } },
		{ "two named entries", [](auto& d) { d.controls[0].def = 3.0; } },
		{ "rests at 0 or 1", [](auto& d) { d.controls[2].def = 0.5; } },
		{ "cannot gate", [](auto& d) { d.controls[1].gate = 1; } },
		{ "cannot gate", [](auto& d) { d.controls[1].gate = 7; } },
		{ "cannot gate", [](auto& d) { d.controls[1].gateMask = 0; } },
		{ "cannot gate", [](auto& d) { d.controls[2].gate = 1; d.controls[2].gateMask = 1; } },
		{ "a key of its own", [](auto& d) { d.sources[1].key = "env"; } },
		{ "a key of its own", [](auto& d) { d.sources[0].name = ""; } },
		{ "more than a device", [](auto& d) { d.sources.resize(device::kMaxDeviceOutputs + 1, { "x", "X", 0u }); } },
		{ "too long or broken", [](auto& d) { d.controls[1].name = std::string(OPTIN_NAME_SIZE, 'n'); } },
		{ "too long or broken", [](auto& d) { d.controls[0].choices[0] = std::string("a\0b", 3); } },
		{ "retired keys", [](auto& d) { d.retired.push_back("Not A Key"); } },
		{ "more than a saved patch", [](auto& d) {
			 for (int i = 0; i < 12; ++i) {
				 hosting::Declaration::Control c = d.controls[0];
				 c.key = "many." + std::to_string(i);
				 c.choices.assign(hosting::kMaxDeclaredChoices, std::string(OPTIN_NAME_SIZE - 1, 'c'));
				 d.controls.push_back(c);
			 }
		 } },
	};
	for (const auto& [rule, breakIt] : breaks) {
		CAPTURE(rule);
		hosting::Declaration d = goodDeclaration();
		breakIt(d);
		std::string why;
		CHECK(hosting::admitDeclaration("com.example.broken", d, &why) == nullptr);
		CHECK_MESSAGE(why.find(rule) != std::string::npos, why);
	}
}

TEST_CASE("level 3: an admitted declaration becomes controls and sources in the device vocabulary under a tag of its own and stays put") {
	std::string why;
	const hosting::DeclaredShape* shape = hosting::admitDeclaration("com.example.shape", goodDeclaration(), &why);
	REQUIRE_MESSAGE(shape != nullptr, why);
	REQUIRE(shape->params.size() == 3);
	const device::ParamDesc& mode = shape->params[0];
	CHECK(std::string(mode.key) == "mode");
	CHECK(mode.unit == device::Unit::Choice);
	CHECK(mode.stepped);
	CHECK(mode.min == 0.0);
	CHECK(mode.max == 2.0);
	CHECK(mode.def == 1.0);
	REQUIRE(mode.names.size() == 3);
	CHECK(std::string(mode.names[2]) == "Three");
	CHECK_FALSE(mode.modulatable);
	const device::ParamDesc& gain = shape->params[1];
	CHECK(std::string(gain.name) == "Gain");
	CHECK(std::string(gain.tooltip) == "How loud");
	CHECK(gain.unit == device::Unit::Decibel);
	CHECK(gain.modulatable);
	CHECK(gain.stereo);
	CHECK(gain.offsetsMayLeaveRange);
	CHECK_FALSE(gain.stepped);
	CHECK(gain.gateControl == 0);
	CHECK(gain.gateMask == 0b110u);
	CHECK(shape->params[2].names.size() == 2);
	CHECK(shape->params[2].gateControl == -1);
	REQUIRE(shape->outputs.size() == 2);
	CHECK(std::string(shape->outputs[1].key) == "lfo");
	CHECK(shape->outputs[1].bipolar);
	CHECK_FALSE(shape->outputs[0].bipolar);
	// THE TAG: g and seven characters, the id's own.
	CHECK(shape->tag[0] == 'g');
	for (const char c : shape->tag) {
		CHECK(c != '\0');
	}
	CHECK(shape->tag == hosting::tagFor("com.example.shape"));
	CHECK(shape->tag != hosting::tagFor("com.example.shapf"));
	// THE SAME WORDS, THE SAME SHAPE; OTHER WORDS, A SHAPE BESIDE IT, the first still whole.
	CHECK(hosting::admitDeclaration("com.example.shape", goodDeclaration(), &why) == shape);
	hosting::Declaration renamed = goodDeclaration();
	renamed.controls[1].name = "Level";
	const hosting::DeclaredShape* next = hosting::admitDeclaration("com.example.shape", renamed, &why);
	REQUIRE(next != nullptr);
	CHECK(next != shape);
	CHECK(next->tag == shape->tag);
	for (int i = 0; i < 64; ++i) { // many more beside it, so that a shape that moved or was freed would show
		renamed.retired = { "gone_" + std::to_string(i) };
		REQUIRE(hosting::admitDeclaration("com.example.shape", renamed, &why) != nullptr);
	}
	CHECK(std::string(shape->params[1].name) == "Gain");
	CHECK(std::string(next->params[1].name) == "Level");
}

#ifdef FEATHERS_GUEST_DEMO_PATH
TEST_CASE("level 3: the guest demo's declaration reads through its table and is admitted and its controls are its parameters but for Shape and its sources its outputs") {
	setGuestPath(FEATHERS_GUEST_DEMO_PATH);
	rack::InnerChain chain { rack::kRackAxes };
	chain.prepare(kRate, 4096);
	chain.adopt(kPluginCatalogue);
	const size_t lane = seatPlugin(chain);
	const clap_plugin* plugin = rawIn(chain, lane);
	const auto* table = static_cast<const optin_plugin_declaration*>(plugin->get_extension(plugin, OPTIN_EXT_DECLARATION));
	REQUIRE(table != nullptr);
	hosting::Declaration said;
	std::string why;
	REQUIRE_MESSAGE(hosting::readDeclaration(table, &said, &why), why);
	REQUIRE(said.controls.size() == 7);
	REQUIRE(said.sources.size() == 16);
	const auto* params = static_cast<const clap_plugin_params*>(plugin->get_extension(plugin, CLAP_EXT_PARAMS));
	// SHAPE, the sixth control, is a setting of the plugin's own: declared with no parameter behind it, and modulatable all the same.
	CHECK(said.controls[5].key == "shape");
	CHECK(said.controls[5].paramId == OPTIN_NONE);
	CHECK((said.controls[5].flags & OPTIN_CONTROL_MODULATABLE) != 0u);
	REQUIRE(params->count(plugin) == 6u);
	for (uint32_t i = 0; i < 6; ++i) {
		CAPTURE(i);
		const hosting::Declaration::Control& control = said.controls[i < 5 ? i : i + 1];
		clap_param_info info {};
		REQUIRE(params->get_info(plugin, i, &info));
		CHECK(control.paramId == info.id);
		CHECK(control.name == info.name);
		CHECK(control.min == info.min_value);
		CHECK(control.max == info.max_value);
	}
	CHECK(said.sources[15].name == "Phase 15/16");
	const hosting::DeclaredShape* shape = hosting::admitDeclaration("com.example.guest-demo", said, &why);
	REQUIRE_MESSAGE(shape != nullptr, why);
	CHECK(shape->params.size() == 7);
	CHECK(shape->params[5].names.size() == 4);
	// EACH RECORD IS HELD TO THE FIELDS THE DEMO WRITES: a longer one (a later host's) is filled and told how far, one a byte short is refused.
	const auto takes = [](auto record, size_t last, const auto& ask) {
		using Record = decltype(record);
		struct Longer {
			Record record;
			char more[32];
		};
		auto longer = std::make_unique<Longer>();
		std::memset(longer.get(), 0, sizeof(Longer));
		longer->record.size = static_cast<uint32_t>(sizeof(Longer));
		CHECK(ask(&longer->record));
		CHECK(longer->record.size == sizeof(Record));
		longer->record.size = static_cast<uint32_t>(last);
		CHECK(ask(&longer->record));
		CHECK(longer->record.size == last);
		longer->record.size = static_cast<uint32_t>(last - 1);
		CHECK_FALSE(ask(&longer->record));
	};
	takes(optin_control_info {}, offsetof(optin_control_info, tooltip) + OPTIN_NAME_SIZE,
	      [&](optin_control_info* out) { return table->control_info(table->ctx, 0, out); });
	takes(optin_source_info {}, offsetof(optin_source_info, name) + OPTIN_NAME_SIZE, [&](optin_source_info* out) { return table->source_info(table->ctx, 0, out); });
	const auto* outputs = static_cast<const optin_plugin_mod_outputs*>(plugin->get_extension(plugin, OPTIN_EXT_MOD_OUTPUTS));
	REQUIRE(outputs != nullptr);
	takes(optin_mod_output_info {}, offsetof(optin_mod_output_info, name) + OPTIN_NAME_SIZE,
	      [&](optin_mod_output_info* out) { return outputs->get_info(outputs->ctx, 0, out); });
	// ITS SOURCES' VALUES come through this table, all sixteen, each a left and a right, and no more than there is room for in whole pairs.
	for (const hosting::Declaration::Source& source : said.sources) {
		CHECK((source.flags & OPTIN_SOURCE_STEREO) != 0u);
	}
	REQUIRE(table->source_values != nullptr);
	std::array<float, 40> values {};
	CHECK(table->source_values(table->ctx, values.data(), 40) == 32u);
	CHECK(table->source_values(table->ctx, values.data(), 20) == 20u);
	CHECK(table->source_values(table->ctx, values.data(), 5) == 4u);
	// A TABLE CUT SHORT is refused rather than read past.
	optin_plugin_declaration cut = *table;
	cut.size = sizeof(uint32_t) + sizeof(void*);
	CHECK_FALSE(hosting::readDeclaration(&cut, &said, &why));
	CHECK(why.find("incomplete") != std::string::npos);
	setGuestPath(FEATHERS_GUEST_DEMO_BARE_PATH);
	rack::InnerChain bare { rack::kRackAxes };
	bare.prepare(kRate, 4096);
	bare.adopt(kPluginCatalogue);
	const size_t bareLane = seatPlugin(bare);
	CHECK(rawIn(bare, bareLane)->get_extension(rawIn(bare, bareLane), OPTIN_EXT_DECLARATION) == nullptr);
	setGuestPath(kProbePath);
}
#endif

TEST_CASE("level 3: a declaration kept as bytes reads back the same and anything but one whole declaration is refused") {
	const hosting::Declaration d = goodDeclaration();
	const std::vector<uint8_t> bytes = hosting::encodeDeclaration(d);
	hosting::Declaration back;
	REQUIRE(hosting::parseDeclaration(bytes.data(), bytes.size(), &back));
	CHECK(back == d);
	CHECK(back.controls[1].gateMask == 0b110u);
	CHECK(back.retired.size() == 1);
	for (size_t n = 0; n < bytes.size(); ++n) { // every proper prefix, each in memory of its own length
		const std::vector<uint8_t> cut(bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(n));
		hosting::Declaration scratch;
		CHECK_FALSE(hosting::parseDeclaration(cut.data(), cut.size(), &scratch));
	}
	std::vector<uint8_t> longer = bytes;
	longer.push_back(0);
	CHECK_FALSE(hosting::parseDeclaration(longer.data(), longer.size(), &back));
	std::vector<uint8_t> other = bytes;
	other[0] = 9; // another version
	CHECK_FALSE(hosting::parseDeclaration(other.data(), other.size(), &back));
	std::vector<uint8_t> many = bytes;
	many[8] = 0xFF; // the count of controls
	many[9] = 0xFF;
	CHECK_FALSE(hosting::parseDeclaration(many.data(), many.size(), &back));
	CHECK_FALSE(hosting::parseDeclaration(nullptr, 10, &back));
	// ONE WHOLE DECLARATION OVER THE BOUND, well formed in every other way.
	hosting::Declaration big = goodDeclaration();
	big.controls[0].choices.assign(hosting::kMaxDeclaredChoices, std::string(OPTIN_NAME_SIZE - 1, 'c'));
	for (int i = 0; i < 4; ++i) {
		big.controls.push_back(big.controls[0]);
	}
	const std::vector<uint8_t> huge = hosting::encodeDeclaration(big);
	REQUIRE(huge.size() > hosting::kMaxDeclarationBytes);
	CHECK_FALSE(hosting::parseDeclaration(huge.data(), huge.size(), &back));
}

TEST_CASE("level 3: the declaration cache answers only for the file as it was read and keeps a refusal and survives a save and load") {
	const std::filesystem::path dir = std::filesystem::temp_directory_path() / ("feathers-decl-cache-" + std::to_string(::getpid()));
	std::filesystem::remove_all(dir);
	const std::filesystem::path file = dir / "declarations.cache";
	hosting::DeclarationCache cache;
	CHECK_FALSE(cache.load(file));
	cache.put({ "com.example.a", "/plugins/a.clap", 100u, 7, "", goodDeclaration() });
	cache.put({ "com.example.b", "/plugins/a.clap", 100u, 7, "it declares no controls", {} });
	REQUIRE(cache.save(file));
	hosting::DeclarationCache read;
	REQUIRE(read.load(file));
	REQUIRE(read.size() == 2);
	const auto* a = read.find("com.example.a", "/plugins/a.clap", 100u, 7);
	REQUIRE(a != nullptr);
	CHECK(a->said == goodDeclaration());
	CHECK(a->refusal.empty());
	const auto* b = read.find("com.example.b", "/plugins/a.clap", 100u, 7);
	REQUIRE(b != nullptr);
	CHECK(b->refusal == "it declares no controls");
	// A CHANGED FILE, another path or another plugin: nothing.
	CHECK(read.find("com.example.a", "/plugins/a.clap", 101u, 7) == nullptr);
	CHECK(read.find("com.example.a", "/plugins/a.clap", 100u, 8) == nullptr);
	CHECK(read.find("com.example.a", "/plugins/other.clap", 100u, 7) == nullptr);
	CHECK(read.find("com.example.c", "/plugins/a.clap", 100u, 7) == nullptr);
	// READ AGAIN FROM THE SAME FILE, it replaces what was known.
	read.put({ "com.example.a", "/plugins/a.clap", 101u, 9, "", goodDeclaration() });
	CHECK(read.size() == 2);
	CHECK(read.find("com.example.a", "/plugins/a.clap", 100u, 7) == nullptr);
	CHECK(read.find("com.example.a", "/plugins/a.clap", 101u, 9) != nullptr);
	// A FILE CUT SHORT is nothing, whole or not at all.
	std::filesystem::resize_file(file, std::filesystem::file_size(file) - 3);
	CHECK_FALSE(read.load(file));
	CHECK(read.size() == 0);
	std::filesystem::remove_all(dir);
}

//------------------------------------------------------------------------------------------------//
// A DECLARED PLUGIN AS A DEVICE OF ITS OWN, known from what a patch saved                         //
//------------------------------------------------------------------------------------------------//

namespace {

namespace dev = feathers::fx::plugin::declared;

/// The host's own catalogue (which learns declared devices from saved bodies) with the test's ramp and recorder beside it.
const device::Catalogue kDeclaredCatalogue = [] {
	device::Catalogue c = feathers::hostCatalogue();
	c.find = [](void*, const char* tag) -> const device::Descriptor* {
		if (device::sameTag(tag, kRampDesc.traits.tag)) {
			return &kRampDesc;
		}
		if (device::sameTag(tag, kRecorderDesc.traits.tag)) {
			return &kRecorderDesc;
		}
		return feathers::hostCatalogue()(tag);
	};
	return c;
}();

dev::Body declaredBody(const hosting::Declaration& said, const char* pluginId = "com.example.declared") {
	dev::Body body;
	body.pluginId = pluginId;
	body.name = "Declared Thing";
	body.path = "/nowhere/thing.clap";
	body.said = said;
	body.state = { 9, 8, 7 };
	return body;
}

std::string tagText(const char* pluginId = "com.example.declared") {
	const device::Tag tag = hosting::tagFor(pluginId);
	return std::string(tag.begin(), tag.end());
}

/// A chain holding the declared device with its three controls set (mode 2, gain -6, on 0), the ramp routed onto the gain and the device's wobble onto the
/// recorder. Returns the chain's saved bytes.
struct DeclaredPatch {
	std::vector<uint8_t> bytes;
	DeviceInstanceId id = kNoInstance;
	DeviceInstanceId ramp = kNoInstance;
	DeviceInstanceId recorder = kNoInstance;
	explicit DeclaredPatch(const dev::Body& body, const dev::Body* swapped = nullptr) {
		dev::forgetAllForTest();
		std::vector<uint8_t> held;
		REQUIRE(dev::encodeBody(body, &held));
		std::string why;
		const device::Descriptor* d = dev::learn(tagText(body.pluginId.c_str()).c_str(), held.data(), held.size(), &why);
		REQUIRE_MESSAGE(d != nullptr, why);
		rack::InnerChain chain { rack::kRackAxes };
		chain.prepare(kRate, 4096);
		chain.adopt(kDeclaredCatalogue);
		ramp = chain.bridge()->addDevice(kRampDesc.traits.tag);
		id = chain.bridge()->addDevice(d->traits.tag);
		recorder = chain.bridge()->addDevice(kRecorderDesc.traits.tag);
		REQUIRE(id != kNoInstance);
		chain.bridge()->drain();
		size_t lane = 0;
		while (lane < rack::kRackAxes.deviceSlots && idIn(chain, lane) != id) {
			++lane;
		}
		REQUIRE(lane < rack::kRackAxes.deviceSlots);
		if (swapped != nullptr) {
			REQUIRE(dev::encodeBody(*swapped, &held));
		}
		REQUIRE(d->bodyLoader()(storageIn(chain, lane), held.data(), held.size()));
		chain.bridge()->setField(id, 0, 2.0f);
		chain.bridge()->setField(id, 1, -6.0f);
		chain.bridge()->setField(id, 2, 0.0f);
		chain.bridge()->setRouteAmount(backplane::Source::output(ramp, 0), backplane::Destination::control(id, 1), 0.25f);
		chain.bridge()->setRouteAmount(backplane::Source::output(id, 1), backplane::Destination::control(recorder, 0), 0.5f);
		chain.bridge()->drain();
		REQUIRE(chain.bridge()->routeAmount(backplane::Source::output(ramp, 0), backplane::Destination::control(id, 1)) == 0.25f);
		bytes = saveChain(chain);
	}
};

struct Loaded {
	rack::InnerChain chain { rack::kRackAxes };
	explicit Loaded(const std::vector<uint8_t>& bytes) {
		chain.prepare(kRate, 4096);
		chain.adopt(kDeclaredCatalogue);
		REQUIRE(chain.loadState(bytes.data(), bytes.size()));
		chain.bridge()->drain();
	}
};

} // namespace

TEST_CASE("level 3: a saved declared device loads as that device before any plugin exists with its values and routes and saves back byte for byte") {
	const DeclaredPatch patch(declaredBody(goodDeclaration()));
	dev::forgetAllForTest(); // as a fresh process
	REQUIRE(dev::find(tagText().c_str()) == nullptr);
	Loaded l(patch.bytes);
	const device::Descriptor* d = l.chain.bridge()->descriptorOf(patch.id);
	REQUIRE(d != nullptr);
	CHECK(d == dev::find(tagText().c_str()));
	CHECK(dev::serialOf(d) != 0);
	CHECK(std::string(d->traits.name) == "Declared Thing");
	REQUIRE(d->params.size() == 4); // the declared three, then the host's own enable
	CHECK(std::string(d->params[1].key) == "row.1.gain");
	CHECK(std::string(d->params[3].key) == "host.enable");
	CHECK(d->traits.enableControl == 3);
	CHECK(l.chain.bridge()->fieldAt(patch.id, 0) == 2.0f);
	CHECK(l.chain.bridge()->fieldAt(patch.id, 1) == -6.0f);
	CHECK(l.chain.bridge()->fieldAt(patch.id, 2) == 0.0f);
	CHECK(l.chain.bridge()->routeAmount(backplane::Source::output(patch.ramp, 0), backplane::Destination::control(patch.id, 1)) == 0.25f);
	CHECK(l.chain.bridge()->routeAmount(backplane::Source::output(patch.id, 1), backplane::Destination::control(patch.recorder, 0)) == 0.5f);
	CHECK(saveChain(l.chain) == patch.bytes);
	dev::forgetAllForTest();
}

TEST_CASE("level 3: a saved declaration a host refuses leaves the device in its place as one it cannot run and saves it back as it came") {
	dev::Body broken = declaredBody(goodDeclaration());
	broken.said.controls[1].key = "mode"; // declared twice
	const dev::Body good = declaredBody(goodDeclaration());
	const DeclaredPatch patch(good, &broken);
	dev::forgetAllForTest();
	Loaded l(patch.bytes);
	CHECK(l.chain.bridge()->descriptorOf(patch.id) == nullptr);
	CHECK(dev::find(tagText().c_str()) == nullptr);
	// THE DEVICES AS THEY CAME, values and body and all. (Routes at a device this build cannot run are dropped, as for any such device.)
	const std::vector<uint8_t> out = saveChain(l.chain);
	const std::string was(patch.bytes.begin(), patch.bytes.end());
	const std::string now(out.begin(), out.end());
	const size_t routes = was.find("\"routes\"");
	REQUIRE(routes != std::string::npos);
	CHECK(now.substr(0, routes) == was.substr(0, routes));
	CHECK(now.find("\"routes\":[]") == routes);
	// AND A BODY FILED UNDER ANOTHER PLUGIN'S TAG is not believed.
	std::vector<uint8_t> bytes;
	REQUIRE(dev::encodeBody(good, &bytes));
	std::string why;
	CHECK(dev::learn(tagText("com.example.other").c_str(), bytes.data(), bytes.size(), &why) == nullptr);
	CHECK(why.find("another plugin's tag") != std::string::npos);
	for (size_t n = 0; n < bytes.size(); ++n) {
		const std::vector<uint8_t> cut(bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(n));
		dev::Body scratch;
		CHECK_FALSE(dev::parseBody(cut.data(), cut.size(), &scratch));
	}
	dev::forgetAllForTest();
}

TEST_CASE("level 3: a declared device loaded where the plugin is already known by a reordered and grown declaration keeps its state by key") {
	const DeclaredPatch patch(declaredBody(goodDeclaration()));
	// THE DECLARATION THIS PROCESS KNOWS: gain first, then a new control, then the mode; "on" is gone.
	hosting::Declaration newer = goodDeclaration();
	hosting::Declaration::Control fresh;
	fresh.key = "new.one";
	fresh.name = "New One";
	fresh.def = 0.5;
	newer.controls = { goodDeclaration().controls[1], fresh, goodDeclaration().controls[0] };
	newer.controls[0].gate = 2;
	dev::forgetAllForTest();
	std::vector<uint8_t> held;
	REQUIRE(dev::encodeBody(declaredBody(newer), &held));
	REQUIRE(dev::learn(tagText().c_str(), held.data(), held.size()) != nullptr);
	std::vector<uint8_t> again;
	{
		Loaded l(patch.bytes);
		const device::Descriptor* d = l.chain.bridge()->descriptorOf(patch.id);
		REQUIRE(d != nullptr);
		REQUIRE(std::string(d->params[1].key) == "new.one");
		CHECK(l.chain.bridge()->fieldAt(patch.id, 0) == -6.0f); // the gain, by its key
		CHECK(l.chain.bridge()->fieldAt(patch.id, 1) == 0.5f);  // new: its default
		CHECK(l.chain.bridge()->fieldAt(patch.id, 2) == 2.0f);  // the mode, by its key
		CHECK(l.chain.bridge()->routeAmount(backplane::Source::output(patch.ramp, 0), backplane::Destination::control(patch.id, 0)) == 0.25f);
		again = saveChain(l.chain);
	}
	// BACK UNDER THE OLD DECLARATION, what the newer one did not have is still there.
	dev::forgetAllForTest();
	Loaded back(again);
	CHECK(back.chain.bridge()->fieldAt(patch.id, 0) == 2.0f);
	CHECK(back.chain.bridge()->fieldAt(patch.id, 1) == -6.0f);
	CHECK(back.chain.bridge()->fieldAt(patch.id, 2) == 0.0f);
	CHECK(back.chain.bridge()->routeAmount(backplane::Source::output(patch.ramp, 0), backplane::Destination::control(patch.id, 1)) == 0.25f);
	dev::forgetAllForTest();
}

TEST_CASE("level 3: a declared device saved inside a rack is known again from its body there too") {
	dev::forgetAllForTest();
	std::vector<uint8_t> held;
	REQUIRE(dev::encodeBody(declaredBody(goodDeclaration()), &held));
	const device::Descriptor* d = dev::learn(tagText().c_str(), held.data(), held.size());
	REQUIRE(d != nullptr);
	std::vector<uint8_t> bytes;
	DeviceInstanceId outer = kNoInstance;
	DeviceInstanceId id = kNoInstance;
	{
		rack::InnerChain chain { rack::kRackAxes };
		chain.prepare(kRate, 4096);
		chain.adopt(kDeclaredCatalogue);
		outer = chain.bridge()->addDevice(rack::kDeviceDescriptor.traits.tag);
		REQUIRE(outer != kNoInstance);
		chain.bridge()->drain();
		rack::RackBridge* inner = rack::bridgeOf(chain.bridge()->containerSurfaceOf(outer));
		REQUIRE(inner != nullptr);
		id = inner->addDevice(d->traits.tag);
		REQUIRE(id != kNoInstance);
		inner->drain();
		chain.bridge()->drain();
		void* storage = inner->containerSurfaceOf(id);
		REQUIRE(storage != nullptr);
		REQUIRE(d->bodyLoader()(storage, held.data(), held.size()));
		inner->setField(id, 1, 12.0f);
		inner->drain();
		chain.bridge()->drain();
		bytes = saveChain(chain);
	}
	dev::forgetAllForTest();
	Loaded l(bytes);
	rack::RackBridge* inner = rack::bridgeOf(l.chain.bridge()->containerSurfaceOf(outer));
	REQUIRE(inner != nullptr);
	REQUIRE(inner->descriptorOf(id) != nullptr);
	CHECK(inner->descriptorOf(id) == dev::find(tagText().c_str()));
	CHECK(inner->fieldAt(id, 1) == 12.0f);
	CHECK(saveChain(l.chain) == bytes);
	dev::forgetAllForTest();
}

namespace {

/// THE PROBE'S DECLARATION, restated from its contract (`probe_ext.h`).
hosting::Declaration probeSays(uint32_t variant) {
	const auto number = [](const char* key, const char* name, double min, double max, double def, uint32_t param) {
		hosting::Declaration::Control c;
		c.key = key;
		c.name = name;
		c.flags = OPTIN_CONTROL_MODULATABLE;
		c.min = min;
		c.max = max;
		c.def = def;
		c.paramId = param;
		return c;
	};
	const auto gain = number("gain", "Gain", 0.0, 2.0, 0.5, probe::kGainParamId);
	const auto drive = number("drive", "Drive", 0.0, 1.0, 0.25, OPTIN_NONE);
	const auto tone = number("tone", "Tone", 0.0, 10.0, 5.0, OPTIN_NONE);
	hosting::Declaration::Control shape = number("shape", "Shape", 0.0, 2.0, 0.0, OPTIN_NONE);
	shape.kind = OPTIN_CONTROL_CHOICE;
	shape.flags = 0;
	shape.choices = { "Soft", "Hard", "Fold" };
	hosting::Declaration d;
	if (variant == 4) {
		for (uint32_t k = 0; k < probe::kManyControls; ++k) {
			d.controls.push_back(number("", "", 0.0, 1.0, 0.0, OPTIN_NONE));
			d.controls.back().key = "c" + std::to_string(k);
			d.controls.back().name = "Control " + std::to_string(k);
		}
		return d;
	}
	d.controls = variant == 1   ? std::vector<hosting::Declaration::Control> { gain, drive, shape }
	             : variant == 2 ? std::vector<hosting::Declaration::Control> { shape, tone, gain, drive }
	                            : std::vector<hosting::Declaration::Control> { gain, shape };
	return d;
}

/// WHAT A DEVICE OF THE PROBE'S HOLDS: its declaration, then every parameter of the probe no declared control is (gain, id 7, where none says it; mode,
/// id 8, always), restated from what the probe tells a host of them.
hosting::Declaration probeOffers(uint32_t variant) {
	hosting::Declaration d = probeSays(variant);
	const auto plain = [&d](const char* key, const char* name, double min, double max, double def, uint32_t param, uint32_t flags) {
		if (std::any_of(d.controls.begin(), d.controls.end(), [param](const hosting::Declaration::Control& c) { return c.paramId == param; })) {
			return;
		}
		hosting::Declaration::Control c;
		c.key = key;
		c.name = name;
		c.flags = OPTIN_CONTROL_MODULATABLE | flags | hosting::kPlainControl;
		c.min = min;
		c.max = max;
		c.def = def;
		c.paramId = param;
		d.controls.push_back(c);
	};
	plain("param.7", "Gain", 0.0, 2.0, 0.5, probe::kGainParamId, 0u);
	plain("param.8", "Mode", probe::kModeMin, probe::kModeMax, probe::kModeDefault, probe::kModeParamId, OPTIN_CONTROL_STEPPED);
	return d;
}

/// THE DECLARED PROBE AS A DEVICE: a patch's body saved under variant `saved`, learned and run while the plugin declares variant `live`.
struct DeclaredRig {
	hosting::Module module;
	void (*declare)(uint32_t) = nullptr;
	bool (*seen)(uint32_t, probe::ControlSeen*) = nullptr;
	std::vector<uint8_t> held;
	const device::Descriptor* d = nullptr;
	void* storage = nullptr;
	std::vector<float> row;
	/// What the device wrote into its row (`setOwnField`).
	std::vector<std::pair<size_t, float>> wrote;
	/// `atRun`, when not 0, is what the plugin declares by the time the device runs it (updated after the device was made known).
	/// `offered` false: a saved declaration without the plugin's undeclared parameters.
	DeclaredRig(uint32_t saved, uint32_t live, uint32_t atRun = 0, const char* file = FEATHERS_CLAP_PROBE_PATH, const char* pluginId = probe::kPluginId,
	            const std::vector<hosting::Declaration::Source>& sources = {}, bool offered = true) {
		setGuestPath(file);
		std::string error;
		REQUIRE_MESSAGE(module.open(file, error), error);
		declare = reinterpret_cast<void (*)(uint32_t)>(module.symbol("feathers_probe_declare"));
		seen = reinterpret_cast<bool (*)(uint32_t, probe::ControlSeen*)>(module.symbol("feathers_probe_control"));
		REQUIRE(declare != nullptr);
		REQUIRE(seen != nullptr);
		declare(live);
		dev::forgetAllForTest();
		hosting::Declaration said = offered ? probeOffers(saved) : probeSays(saved);
		said.sources = sources;
		dev::Body body = declaredBody(said, pluginId);
		body.state.clear();
		REQUIRE(dev::encodeBody(body, &held));
		std::string why;
		d = dev::learn(tagText(pluginId).c_str(), held.data(), held.size(), &why);
		REQUIRE_MESSAGE(d != nullptr, why);
		if (atRun != 0) {
			declare(atRun);
		}
		storage = ::operator new(d->audio->stateBytes, std::align_val_t(d->audio->stateAlign));
		d->audio->construct(storage);
		d->audio->prepare(storage, kRate, 512);
		REQUIRE(d->bodyLoader()(storage, held.data(), held.size()));
		for (const device::ParamDesc& p : d->params) {
			row.push_back(static_cast<float>(p.def));
		}
	}
	~DeclaredRig() {
		d->audio->destruct(storage);
		::operator delete(storage, std::align_val_t(d->audio->stateAlign));
		declare(0);
		dev::forgetAllForTest();
	}
	DeclaredRig(const DeclaredRig&) = delete;
	DeclaredRig& operator=(const DeclaredRig&) = delete;
	[[nodiscard]] std::vector<std::string> keys() const {
		std::vector<std::string> out;
		for (const device::ParamDesc& p : d->params) {
			out.emplace_back(p.key);
		}
		return out;
	}
	[[nodiscard]] size_t at(const char* key) const {
		const auto k = keys();
		const auto i = std::find(k.begin(), k.end(), key);
		REQUIRE(i != k.end());
		return static_cast<size_t>(i - k.begin());
	}
	/// One block: the row as the base, and `resolved` (the row when empty) as what routes make of it.
	std::pair<float, float> run(std::vector<float> resolved = {}) {
		if (resolved.empty()) {
			resolved = row;
		}
		d->audio->setBase(storage, row.data(), row.size());
		d->audio->setFields(storage, resolved.data(), resolved.size());
		std::vector<float> l(64, 0.5f);
		std::vector<float> r(64, 0.5f);
		d->audio->processStereo(storage, l.data(), r.data(), 64);
		return { l[0], r[0] };
	}
	[[nodiscard]] probe::ControlSeen control(uint32_t i) const {
		probe::ControlSeen c;
		REQUIRE(seen(i, &c));
		return c;
	}
	[[nodiscard]] dev::Body saved() {
		std::vector<uint8_t> bytes;
		device::ByteSink sink;
		sink.ctx = &bytes;
		sink.write = [](void* ctx, const uint8_t* data, size_t n) {
			auto* out = static_cast<std::vector<uint8_t>*>(ctx);
			out->insert(out->end(), data, data + n);
		};
		REQUIRE(d->bodySaver()(storage, sink));
		dev::Body b;
		REQUIRE(dev::parseBody(bytes.data(), bytes.size(), &b));
		return b;
	}
};

} // namespace

TEST_CASE("level 3: a declared plugin runs as its own device and is told its controls by control events with offsets that follow and come off and saves its live declaration") {
	DeclaredRig rig(1, 1);
	CHECK(rig.keys() == std::vector<std::string> { "gain", "drive", "shape", "param.8", "host.enable" });
	rig.row[rig.at("gain")] = 0.8f;
	rig.row[rig.at("drive")] = 0.4f;
	rig.row[rig.at("shape")] = 2.0f;
	(void)rig.run();
	CHECK(rig.control(0).value == static_cast<double>(0.8f));
	CHECK(rig.control(1).value == static_cast<double>(0.4f));
	CHECK(rig.control(2).value == 2.0);
	for (const uint32_t k : { 0u, 1u, 2u }) {
		CHECK(rig.control(k).values == 1);
		CHECK(rig.control(k).mods == 0);
	}
	(void)rig.run(); // nothing moved: nothing said
	CHECK(rig.control(1).values == 1);
	std::vector<float> moved = rig.row;
	moved[rig.at("drive")] = 0.55f;
	(void)rig.run(moved);
	CHECK(rig.control(1).left == static_cast<double>(0.55f - 0.4f));
	CHECK(rig.control(1).right == static_cast<double>(0.55f - 0.4f));
	CHECK(rig.control(1).mods == 1);
	CHECK(rig.control(1).values == 1);
	CHECK(rig.control(0).mods == 0);
	(void)rig.run(); // the route gone: the offset taken off
	CHECK(rig.control(1).left == 0.0);
	CHECK(rig.control(1).mods == 2);
	rig.row[rig.at("drive")] = 0.9f;
	(void)rig.run();
	CHECK(rig.control(1).value == static_cast<double>(0.9f));
	CHECK(rig.control(1).values == 2);
	CHECK(rig.control(0).values == 1);
	const dev::Body saved = rig.saved();
	CHECK(saved.pluginId == probe::kPluginId);
	CHECK(saved.path == kProbePath);
	CHECK(saved.said == probeOffers(1));
	CHECK_FALSE(saved.state.empty());
}

TEST_CASE("level 3: the declaration the plugin makes now wins over the saved one by key and a control it no longer has is kept in the patch and never told") {
	{
		DeclaredRig rig(1, 2); // reordered, and grown by a tone
		CHECK(rig.keys() == std::vector<std::string> { "shape", "tone", "gain", "drive", "param.8", "host.enable" });
		CHECK(rig.row[rig.at("tone")] == 5.0f);
		rig.row[rig.at("shape")] = 1.0f;
		rig.row[rig.at("gain")] = 0.8f;
		rig.row[rig.at("drive")] = 0.4f;
		(void)rig.run();
		CHECK(rig.control(0).value == 1.0);
		CHECK(rig.control(1).value == 5.0);
		CHECK(rig.control(2).value == static_cast<double>(0.8f));
		CHECK(rig.control(3).value == static_cast<double>(0.4f));
		CHECK(rig.saved().said == probeOffers(2));
	}
	{
		// THE PLUGIN CHANGES UNDER A DEVICE ALREADY MADE KNOWN: the running instance is still told by key.
		DeclaredRig rig(1, 1, 2);
		rig.row[rig.at("gain")] = 0.8f;
		rig.row[rig.at("drive")] = 0.4f;
		(void)rig.run();
		CHECK(rig.control(2).value == static_cast<double>(0.8f));
		CHECK(rig.control(3).value == static_cast<double>(0.4f));
		CHECK(rig.control(1).values == 0); // the tone the device does not know
	}
	DeclaredRig rig(1, 3); // the drive dropped
	CHECK(rig.keys() == std::vector<std::string> { "gain", "shape", "param.8", "drive", "host.enable" });
	rig.row[rig.at("drive")] = 0.4f;
	(void)rig.run();
	CHECK(rig.control(0).values == 1);
	CHECK(rig.control(1).values == 1);
	CHECK(rig.control(2).values == 0);
	hosting::Declaration kept = probeOffers(3);
	kept.controls.push_back(probeSays(1).controls[1]);
	kept.controls.back().flags |= hosting::kRetainedControl;
	CHECK(rig.saved().said == kept);
}

TEST_CASE("level 3: a parameter a declared plugin moves itself goes into the row of the control it is and is not sent back") {
	DeclaredRig rig(1, 1);
	device::LeafServices services;
	services.host = &rig;
	services.setOwnField = [](void* host, DeviceInstanceId, size_t control, float value) { static_cast<DeclaredRig*>(host)->wrote.emplace_back(control, value); };
	rig.d->audio->setHost(rig.storage, services);
	(void)rig.run();
	REQUIRE(rig.control(0).values == 1);
	const clap_plugin* plugin = static_cast<const hosting::ClapGuest*>(fx::plugin::hostedForTest(rig.storage))->raw();
	const auto* ext = static_cast<const probe::Extension*>(plugin->get_extension(plugin, probe::kExtensionId));
	REQUIRE(ext != nullptr);
	ext->emitValue(plugin, probe::kGainParamId, 1.5);
	(void)rig.run();
	rig.d->audio->service(rig.storage);
	REQUIRE(rig.wrote.size() == 1);
	CHECK(rig.wrote[0] == std::pair<size_t, float> { rig.at("gain"), 1.5f });
	(void)rig.run(); // the row has yet to show it: the old base is not said again
	CHECK(rig.control(0).values == 1);
	rig.row[rig.at("gain")] = 1.5f;
	(void)rig.run();
	CHECK(rig.control(0).values == 1); // nor the plugin's own value back to it
	rig.row[rig.at("gain")] = 1.0f;
	(void)rig.run();
	CHECK(rig.control(0).values == 2);
	CHECK(rig.control(0).value == 1.0);
	rig.d->audio->setHost(rig.storage, device::LeafServices {});
}

TEST_CASE("level 3: nothing is said over a hand on a declared control's parameter in the plugin while its offsets still follow and its card's row is the last touched") {
	DeclaredRig rig(1, 1);
	device::LeafServices services;
	services.host = &rig;
	services.setOwnField = [](void* host, DeviceInstanceId, size_t control, float value) { static_cast<DeclaredRig*>(host)->wrote.emplace_back(control, value); };
	rig.d->audio->setHost(rig.storage, services);
	const size_t gain = rig.at("gain");
	(void)rig.run();
	REQUIRE(rig.control(0).values == 1);
	CHECK(fx::plugin::faceInfo(rig.storage).lastTouched == -1);
	const clap_plugin* plugin = static_cast<const hosting::ClapGuest*>(fx::plugin::hostedForTest(rig.storage))->raw();
	const auto* ext = static_cast<const probe::Extension*>(plugin->get_extension(plugin, probe::kExtensionId));
	REQUIRE(ext != nullptr);
	ext->emitGesture(plugin, probe::kGainParamId, true);
	(void)rig.run();
	rig.d->audio->service(rig.storage);
	CHECK(fx::plugin::faceInfo(rig.storage).lastTouched == static_cast<int64_t>(gain));
	rig.row[gain] = 0.25f;
	std::vector<float> moved = rig.row;
	moved[gain] = 0.75f;
	(void)rig.run(moved);
	CHECK(rig.control(0).values == 1); // the host's new base waits for the hand to leave
	CHECK(rig.control(0).left == 0.5);
	// UNDER THE HAND A VALUE IS THE HAND'S, however near what was said it lies.
	ext->emitValue(plugin, probe::kGainParamId, 0.501);
	(void)rig.run();
	rig.d->audio->service(rig.storage);
	REQUIRE(rig.wrote.size() == 1);
	CHECK(rig.wrote[0] == std::pair<size_t, float> { gain, 0.501f });
	ext->emitGesture(plugin, probe::kGainParamId, false);
	rig.row[gain] = 0.501f;
	(void)rig.run();
	rig.row[gain] = 1.75f;
	(void)rig.run();
	CHECK(rig.control(0).values == 2);
	CHECK(rig.control(0).value == 1.75);
	rig.d->audio->setHost(rig.storage, device::LeafServices {});
}

TEST_CASE("level 3: a declared plugin handing back the value it was told or that value with its offset is not taken for a move of its own") {
	DeclaredRig rig(1, 1);
	device::LeafServices services;
	services.host = &rig;
	services.setOwnField = [](void* host, DeviceInstanceId, size_t control, float value) { static_cast<DeclaredRig*>(host)->wrote.emplace_back(control, value); };
	rig.d->audio->setHost(rig.storage, services);
	const size_t gain = rig.at("gain");
	rig.row[gain] = 0.5f;
	std::vector<float> moved = rig.row;
	moved[gain] = 1.0f;
	(void)rig.run(moved);
	REQUIRE(rig.control(0).value == 0.5);
	REQUIRE(rig.control(0).left == 0.5);
	const clap_plugin* plugin = static_cast<const hosting::ClapGuest*>(fx::plugin::hostedForTest(rig.storage))->raw();
	const auto* ext = static_cast<const probe::Extension*>(plugin->get_extension(plugin, probe::kExtensionId));
	REQUIRE(ext != nullptr);
	// Within half a percent of the range (0..2) of either.
	for (const double echo : { 0.5, 0.509, 1.0, 0.991 }) {
		ext->emitValue(plugin, probe::kGainParamId, echo);
		(void)rig.run(moved);
		rig.d->audio->service(rig.storage);
		CAPTURE(echo);
		CHECK(rig.wrote.empty());
	}
	ext->emitValue(plugin, probe::kGainParamId, 0.75);
	(void)rig.run(moved);
	rig.d->audio->service(rig.storage);
	REQUIRE(rig.wrote.size() == 1);
	CHECK(rig.wrote[0] == std::pair<size_t, float> { gain, 0.75f });
	rig.d->audio->setHost(rig.storage, device::LeafServices {});
}

TEST_CASE("level 3: a hand's short steps without a gesture all reach the row of a declared control") {
	DeclaredRig rig(1, 1);
	device::LeafServices services;
	services.host = &rig;
	services.setOwnField = [](void* host, DeviceInstanceId, size_t control, float value) { static_cast<DeclaredRig*>(host)->wrote.emplace_back(control, value); };
	rig.d->audio->setHost(rig.storage, services);
	const size_t gain = rig.at("gain");
	rig.row[gain] = 0.5f;
	(void)rig.run();
	const clap_plugin* plugin = static_cast<const hosting::ClapGuest*>(fx::plugin::hostedForTest(rig.storage))->raw();
	const auto* ext = static_cast<const probe::Extension*>(plugin->get_extension(plugin, probe::kExtensionId));
	REQUIRE(ext != nullptr);
	// Each step is under half a percent of the range (0..2) from the one before.
	for (const double v : { 0.62, 0.624, 0.628, 0.632 }) {
		CAPTURE(v);
		const size_t before = rig.wrote.size();
		ext->emitValue(plugin, probe::kGainParamId, v);
		(void)rig.run();
		rig.d->audio->service(rig.storage);
		REQUIRE(rig.wrote.size() == before + 1);
		CHECK(rig.wrote.back() == std::pair<size_t, float> { gain, static_cast<float>(v) });
		rig.row[gain] = static_cast<float>(v);
		(void)rig.run();
	}
	rig.d->audio->setHost(rig.storage, device::LeafServices {});
}

namespace {
/// The test catalogue, learning a declared device from what a patch saved beside its tag.
const device::Catalogue kLearningCatalogue { nullptr, &findPlugin, 0,
	                                         [](void*, const char* tag, const uint8_t* body, size_t bytes) { (void)feathers::fx::plugin::declared::learn(tag, body, bytes); } };

/// A chain holding the probe as the device made from its declaration, as a pick adds it.
struct DeclaredChain {
	rack::InnerChain chain { rack::kRackAxes };
	DeviceInstanceId id = kNoInstance;
	DeviceInstanceId one = kNoInstance;
	DeclaredChain() {
		setGuestPath(kProbePath);
		chain.prepare(kRate, 4096);
		chain.adopt(kLearningCatalogue);
	}
	void pick() {
		std::vector<uint8_t> body;
		const std::string tag = dev::arrivalFor(probe::kPluginId, "Probe", kProbePath, &body);
		REQUIRE_FALSE(tag.empty());
		id = chain.bridge()->addDeviceWithBody(tag.c_str(), body.data(), body.size());
		REQUIRE(id != kNoInstance);
		one = chain.bridge()->addDevice(kConstDesc.traits.tag);
		chain.bridge()->drain();
	}
	[[nodiscard]] size_t lane() { return chain.engine().slotOf(id); }
	[[nodiscard]] const device::Descriptor& desc() { return *chain.engine().slotAtLane(lane()).desc.load(); }
	[[nodiscard]] size_t at(const std::string& key) {
		const device::Descriptor& d = desc();
		for (size_t k = 0; k < d.params.size(); ++k) {
			if (key == d.params[k].key) {
				return k;
			}
		}
		return d.params.size();
	}
	void beat() {
		for (int i = 0; i < 3; ++i) {
			runBlock(chain, 64);
			service(chain, lane());
			chain.bridge()->drain();
		}
	}
	[[nodiscard]] const clap_plugin* plugin() { return rawIn(chain, lane()); }
	[[nodiscard]] float field(size_t k) { return chain.bridge()->fieldAt(id, k); }
	void set(size_t k, float v) {
		chain.bridge()->setField(id, k, v);
		chain.bridge()->drain();
	}
	/// The constant 1 onto control `k` at `amount` of its range.
	void route(size_t k, float amount) {
		REQUIRE(chain.bridge()->mayRoute(backplane::Source::output(one, 0), backplane::Destination::control(id, k)));
		chain.bridge()->setRouteAmount(backplane::Source::output(one, 0), backplane::Destination::control(id, k), amount);
		chain.bridge()->drain();
	}
	[[nodiscard]] float amount(size_t k) { return chain.bridge()->routeAmount(backplane::Source::output(one, 0), backplane::Destination::control(id, k)); }
};

/// The probe declaring `variant`, with `extra` further parameters, nothing yet learnt.
struct ProbeDeclaring {
	hosting::Module module;
	ProbeDeclaring(uint32_t variant, uint32_t extra) {
		std::string error;
		REQUIRE_MESSAGE(module.open(kProbePath, error), error);
		say(variant, extra);
	}
	void say(uint32_t variant, uint32_t extra) {
		reinterpret_cast<void (*)(uint32_t)>(module.symbol("feathers_probe_declare"))(variant);
		reinterpret_cast<void (*)(uint32_t)>(module.symbol("feathers_probe_extra_params"))(extra);
		dev::forgetAllForTest();
	}
	~ProbeDeclaring() { say(0, 0); }
};
} // namespace

TEST_CASE("level 3: a plugin declaring forty controls still offers every other parameter it has and a route and a host's value reach each by the road it allows and are saved") {
	ProbeDeclaring probeSaying(4, 20);
	std::vector<uint8_t> saved;
	DeviceInstanceId id = kNoInstance;
	DeviceInstanceId one = kNoInstance;
	{
		DeclaredChain rig;
		rig.pick();
		id = rig.id;
		one = rig.one;
		const device::Descriptor& d = rig.desc();
		// Forty declared, then the gain, the mode, and of twenty further parameters those a host may automate and see (not 3, 5, 13 or 15); then the switch.
		REQUIRE(d.params.size() == 40 + 2 + 16 + 1);
		CHECK(std::string(d.params[40].key) == "param.7");
		CHECK(std::string(d.params[40].name) == "Gain");
		CHECK(std::string(d.params[41].key) == "param.8");
		CHECK(std::string(d.params[41].name) == "Mode");
		CHECK(std::string(d.params[42].key) == "param.1000");
		CHECK(std::string(d.params[42].name) == "Extra 0");
		CHECK(rig.at("param.1003") == d.params.size());
		CHECK(rig.at("param.1019") == d.params.size() - 2);
		rig.beat();
		CHECK(rig.field(40) == static_cast<float>(probe::kGainDefault));
		CHECK(rig.field(41) == static_cast<float>(probe::kModeDefault));
		// A HOST'S VALUE (its knob, its automation) reaches the parameter.
		rig.set(40, 1.5f);
		rig.set(41, 2.0f);
		rig.beat();
		CHECK(reportOf(rig.plugin()).gain == 1.5);
		CHECK(reportOf(rig.plugin()).mode == 2.0);
		// A ROUTE: beside the value where the plugin takes modulation (the gain: a quarter of 0..2), as the value where it only automates (the mode, on
		// its steps: a third of 0..3).
		rig.route(40, 0.25f);
		rig.route(41, 1.0f / 3.0f);
		rig.beat();
		CHECK(reportOf(rig.plugin()).gain == 1.5);
		CHECK(reportOf(rig.plugin()).gainMod == doctest::Approx(0.5));
		CHECK(reportOf(rig.plugin()).mode == 3.0);
		CHECK(rig.field(41) == 2.0f);
		// THE PLUGIN'S EDITOR IS TOLD of the value road's one its base and offset; and having said it draws from that and read it, it is sent the sum under its own
		// hand too.
		REQUIRE(modProbe(rig.plugin()).drawsFromBase(rig.plugin(), probe::kModeParamId));
		fx::plugin::publishModDisplay(storageIn(rig.chain, rig.lane()));
		const probe::ModRead mode = modReadOf(rig.plugin(), probe::kModeParamId);
		CHECK(mode.valueFlags == (OPTIN_PARAM_MOD_DISPLAY_HAS_BASE | OPTIN_PARAM_MOD_DISPLAY_HAS_LIVE_OFFSET));
		CHECK(mode.base == 2.0);
		CHECK(mode.liveOffset == 1.0);
		emitGesture(rig.plugin(), probe::kModeParamId, true);
		emitValue(rig.plugin(), probe::kModeParamId, 1.0);
		rig.beat();
		CHECK(rig.field(41) == 1.0f);
		CHECK(reportOf(rig.plugin()).mode == 2.0);
		emitGesture(rig.plugin(), probe::kModeParamId, false);
		rig.set(41, 2.0f);
		rig.beat();
		saved = saveChain(rig.chain);
	}
	dev::forgetAllForTest(); // a fresh process: the device is learnt again from what was saved
	DeclaredChain fresh;
	REQUIRE(fresh.chain.loadState(saved.data(), saved.size()));
	fresh.id = id;
	fresh.one = one;
	fresh.chain.bridge()->drain();
	REQUIRE(fresh.desc().params.size() == 40 + 2 + 16 + 1);
	fresh.beat();
	CHECK(fresh.field(40) == 1.5f);
	CHECK(fresh.field(41) == 2.0f);
	CHECK(fresh.amount(40) == 0.25f);
	CHECK(fresh.amount(41) == doctest::Approx(1.0f / 3.0f));
	CHECK(reportOf(fresh.plugin()).gain == 1.5);
	CHECK(reportOf(fresh.plugin()).gainMod == doctest::Approx(0.5));
	CHECK(reportOf(fresh.plugin()).mode == 3.0);
}

TEST_CASE("level 3: a stereo modulation gives a control declared stereo each ear apart and any other the left twice in its events and its card's ring and the plugin's record") {
	ProbeDeclaring probeSaying(5, 0);
	const auto seen = [&](uint32_t control) {
		probe::ControlSeen c;
		REQUIRE(reinterpret_cast<bool (*)(uint32_t, probe::ControlSeen*)>(probeSaying.module.symbol("feathers_probe_control"))(control, &c));
		return c;
	};
	std::vector<uint8_t> saved;
	DeviceInstanceId id = kNoInstance;
	DeviceInstanceId one = kNoInstance;
	{
		DeclaredChain rig;
		rig.pick();
		id = rig.id;
		one = rig.one;
		const DeviceInstanceId ears = rig.chain.bridge()->addDevice(kPairDesc.traits.tag);
		REQUIRE(ears != kNoInstance);
		rig.chain.bridge()->drain();
		const size_t gain = rig.at("gain");
		const size_t drive = rig.at("drive");
		REQUIRE(rig.desc().params[gain].stereo);
		REQUIRE_FALSE(rig.desc().params[drive].stereo);
		// THE HOST SAYS WHAT IT HONOURS.
		rig.beat();
		CHECK(reportOf(rig.plugin()).declarationHostSeen);
		CHECK(reportOf(rig.plugin()).declarationHostFlags == (OPTIN_DECLARATION_HOST_STEREO | OPTIN_DECLARATION_HOST_EDITS));
		const auto route = [&](size_t k, float amount) {
			const auto source = backplane::Source::output(ears, 0);
			REQUIRE(rig.chain.bridge()->mayRoute(source, backplane::Destination::control(rig.id, k)));
			rig.chain.bridge()->setRouteAmount(source, backplane::Destination::control(rig.id, k), amount);
			rig.chain.bridge()->drain();
		};
		route(gain, 0.25f);
		route(drive, 0.5f);
		rig.beat();
		// THE EVENTS, by the control's place in the declaration. The gain is 0..2: a quarter of its range is 0.5, times 1.0 and 0.25. The drive is 0..1 and
		// takes the left ear's half twice.
		CHECK(seen(0).left == doctest::Approx(0.5));
		CHECK(seen(0).right == doctest::Approx(0.125));
		CHECK(seen(1).left == doctest::Approx(0.5));
		CHECK(seen(1).right == doctest::Approx(0.5));
		// THE RIGHT EAR MOVING ALONE is sent too.
		gPairRight = 0.75f;
		rig.beat();
		CHECK(seen(0).left == doctest::Approx(0.5));
		CHECK(seen(0).right == doctest::Approx(0.375));
		gPairRight = 0.25f;
		rig.beat();
		CHECK(seen(0).right == doctest::Approx(0.125));
		// THE CARD'S ROW AND ITS RING: both ears where the control is stereo (from a base of 0.5 of 0..2), one place where it is not.
		{
			ui::WidgetRegistry registry;
			const std::unique_ptr<ui::FxCard> made = ui::makeCustomCard(*rig.chain.bridge(), registry, rig.id, rig.desc(), nullptr);
			auto* card = dynamic_cast<ui::PluginCard*>(made.get());
			REQUIRE(card != nullptr);
			(void)card->updateContent();
			const auto width = static_cast<float>(card->width() > 0.0f ? card->width() : 300.0f);
			card->setBounds(0, 0, width, card->laneExtent(width));
			(void)card->updateContent();
			device::Modulatable* gainRow = card->listForTest().controlFor(0);
			device::Modulatable* driveRow = card->listForTest().controlFor(1);
			REQUIRE(gainRow != nullptr);
			REQUIRE(driveRow != nullptr);
			CHECK(gainRow->display().stereo);
			CHECK(gainRow->display().stereoLive);
			CHECK(gainRow->normalizedModulated() == doctest::Approx((0.5 + 0.5) / 2.0));
			CHECK(gainRow->normalizedModulatedR() == doctest::Approx((0.5 + 0.125) / 2.0));
			CHECK_FALSE(driveRow->display().stereo);
			CHECK_FALSE(driveRow->display().stereoLive);
			CHECK(driveRow->normalizedModulatedR() == driveRow->normalizedModulated());
		}
		// THE PLUGIN'S EDITOR: the record says each ear's offset, in the parameter's units, with the host's two ear colours.
		fx::plugin::publishModDisplay(storageIn(rig.chain, rig.lane()));
		const probe::ModRead read = modReadOf(rig.plugin(), probe::kGainParamId);
		CHECK((read.flags & OPTIN_PARAM_MOD_DISPLAY_STEREO) != 0u);
		// THE ONE-DOT PAIR BESIDE THE EARS, for an editor that draws one: the left ear's, with no base.
		CHECK(read.valueFlags == OPTIN_PARAM_MOD_DISPLAY_HAS_LIVE_OFFSET);
		CHECK(read.liveOffset == doctest::Approx(0.5));
		CHECK(read.offsetLeft == doctest::Approx(0.5));
		CHECK(read.offsetRight == doctest::Approx(0.125));
		const probe::Report colours = reportOf(rig.plugin());
		CHECK(colours.leftRgb[0] == ((ui::kModulationL >> 16) & 0xFFu));
		CHECK(colours.leftRgb[1] == ((ui::kModulationL >> 8) & 0xFFu));
		CHECK(colours.leftRgb[2] == (ui::kModulationL & 0xFFu));
		CHECK(colours.rightRgb[0] == ((ui::kModulationR >> 16) & 0xFFu));
		CHECK(colours.rightRgb[1] == ((ui::kModulationR >> 8) & 0xFFu));
		CHECK(colours.rightRgb[2] == (ui::kModulationR & 0xFFu));
		// ITS OWN SUM COMING BACK AS A VALUE, EITHER EAR'S, is not a hand: the row keeps the base.
		emitValue(rig.plugin(), probe::kGainParamId, 0.625);
		rig.beat();
		CHECK(rig.field(gain) == 0.5f);
		saved = saveChain(rig.chain);
		// THE ROUTE GONE: both ears come off, the record drops the flag, and the generation says so.
		rig.chain.bridge()->setRouteAmount(backplane::Source::output(ears, 0), backplane::Destination::control(rig.id, gain), 0.0f);
		rig.chain.bridge()->drain();
		rig.beat();
		CHECK(seen(0).left == 0.0);
		CHECK(seen(0).right == 0.0);
		fx::plugin::publishModDisplay(storageIn(rig.chain, rig.lane()));
		const probe::ModRead after = modReadOf(rig.plugin(), probe::kGainParamId);
		CHECK((after.flags & OPTIN_PARAM_MOD_DISPLAY_STEREO) == 0u);
		CHECK(after.offsetLeft == 0.0);
		CHECK(after.offsetRight == 0.0);
		CHECK(after.valueFlags == 0u);
		CHECK(after.generation != read.generation);
	}
	dev::forgetAllForTest(); // a fresh process: the device is learnt again from what was saved
	DeclaredChain fresh;
	REQUIRE(fresh.chain.loadState(saved.data(), saved.size()));
	fresh.id = id;
	fresh.one = one;
	fresh.chain.bridge()->drain();
	REQUIRE(fresh.desc().params[fresh.at("gain")].stereo);
	fresh.beat();
	fresh.beat();
	CHECK(seen(0).left == doctest::Approx(0.5));
	CHECK(seen(0).right == doctest::Approx(0.125));
	CHECK(seen(1).left == doctest::Approx(0.5));
	CHECK(seen(1).right == doctest::Approx(0.5));
}

TEST_CASE("level 3: a declaration calling a control stereo that takes no modulation makes a mono one") {
	hosting::Declaration d;
	hosting::Declaration::Control still;
	still.key = "still";
	still.name = "Still";
	still.flags = OPTIN_CONTROL_STEREO;
	hosting::Declaration::Control moved = still;
	moved.key = "moved";
	moved.flags = OPTIN_CONTROL_STEREO | OPTIN_CONTROL_MODULATABLE;
	d.controls = { still, moved };
	std::string why;
	const hosting::DeclaredShape* shape = hosting::admitDeclaration("com.example.stereo", d, &why);
	REQUIRE_MESSAGE(shape != nullptr, why);
	CHECK_FALSE(shape->params[0].stereo);
	CHECK(shape->params[1].stereo);
}

TEST_CASE("level 3: a control of a kind this host does not know is left out and the rest keep their places in the plugin's events and their gates") {
	ProbeDeclaring probeSaying(6, 0);
	const auto seen = [&](uint32_t control) {
		probe::ControlSeen c;
		REQUIRE(reinterpret_cast<bool (*)(uint32_t, probe::ControlSeen*)>(probeSaying.module.symbol("feathers_probe_control"))(control, &c));
		return c;
	};
	DeclaredChain rig;
	rig.pick();
	const device::Descriptor& d = rig.desc();
	// THE TABLE'S FOUR, LESS THE ODD ONE, in order; the parameter it stood over (the mode) is offered as any other the plugin declares no control for.
	std::vector<std::string> keys;
	for (const device::ParamDesc& p : d.params) {
		keys.emplace_back(p.key);
	}
	REQUIRE(keys == std::vector<std::string> { "shape", "gain", "drive", "param.8", "host.enable" });
	// THE GAIN IS STILL GATED BY THE SHAPE, wherever that now stands; the drive's gate went with the control it named.
	CHECK(d.params[1].gateControl == 0);
	CHECK(d.params[1].gateMask == 0b010u);
	CHECK(d.params[2].gateControl == -1);
	rig.set(0, 2.0f);
	rig.set(1, 1.5f);
	rig.set(2, 0.75f);
	rig.beat();
	// EACH EVENT BY THE PLUGIN'S OWN INDEX: the odd one's is never spoken of.
	CHECK(seen(0).values == 0u);
	CHECK(seen(1).value == 2.0);
	CHECK(seen(2).value == 1.5);
	CHECK(seen(3).value == 0.75);
}

TEST_CASE("level 3: a declared plugin with no mod outputs hands its sources' values through its declaration and a stereo source is a pair") {
	ProbeDeclaring probeSaying(7, 0);
	DeclaredChain rig;
	rig.pick();
	const device::Descriptor& d = rig.desc();
	REQUIRE(rig.plugin()->get_extension(rig.plugin(), OPTIN_EXT_MOD_OUTPUTS) == nullptr);
	REQUIRE(d.outputs.size() == 3);
	CHECK_FALSE(d.outputs[0].bipolar);
	CHECK(d.outputs[1].bipolar);
	rig.beat();
	rig.beat();
	const void* storage = storageIn(rig.chain, rig.lane());
	CHECK(d.mod->outputAt(storage, 0) == 0.25f);
	CHECK(d.mod->outputAt(storage, 1) == -0.5f);
	CHECK(d.mod->outputAt(storage, 2) == 0.125f); // past the stereo one's two
	// THE STEREO ONE IS A PAIR, left then right, and the engine publishes both; the others say one value to both ears.
	CHECK_FALSE(d.outputs[0].pairAlways);
	CHECK(d.outputs[1].pairAlways);
	CHECK_FALSE(d.outputs[2].pairAlways);
	const device::EarPair wide = d.mod->outputPairAt(storage, 1);
	CHECK(wide.left == -0.5f);
	CHECK(wide.right == 0.75f);
	const DeviceInstanceId id = idIn(rig.chain, rig.lane());
	REQUIRE(rig.chain.engine().outputCellROf(id, 1) != nullptr);
	CHECK(*rig.chain.engine().outputCellOf(id, 1) == -0.5f);
	CHECK(*rig.chain.engine().outputCellROf(id, 1) == 0.75f);
	CHECK(*rig.chain.engine().outputCellROf(id, 0) == 0.25f);
	CHECK(*rig.chain.engine().outputCellROf(id, 2) == 0.125f);
}

TEST_CASE("mod-outputs: a plugin's table is taken when it reaches its values entry whatever more it says it holds and not a byte short of that") {
	hosting::Module module;
	std::string error;
	REQUIRE_MESSAGE(module.open(FEATHERS_CLAP_MOD_PATH, error), error);
	const auto say = reinterpret_cast<void (*)(uint32_t)>(module.symbol("feathers_probe_mod_table_size"));
	REQUIRE(say != nullptr);
	constexpr auto kThrough = static_cast<uint32_t>(offsetof(optin_plugin_mod_outputs, values) + sizeof(void*));
	for (const auto& [size, count] : { std::pair<uint32_t, size_t> { kThrough, 2u }, { kThrough + 64u, 2u }, { kThrough - 1u, 0u } }) {
		CAPTURE(size);
		say(size);
		const std::unique_ptr<hosting::ClapGuest> guest = hosting::ClapGuest::open(FEATHERS_CLAP_MOD_PATH, "test.feathers.probe.mod", {}, error);
		REQUIRE_MESSAGE(guest != nullptr, error);
		CHECK(guest->modOutputCount() == count);
	}
	say(0);
}

TEST_CASE("level 3: a declaration that grows to cover an undeclared parameter takes over its saved value and its route under the declared key") {
	ProbeDeclaring probeSaying(4, 0); // the gain is no declared control
	std::vector<uint8_t> saved;
	DeviceInstanceId id = kNoInstance;
	DeviceInstanceId one = kNoInstance;
	{
		DeclaredChain rig;
		rig.pick();
		id = rig.id;
		one = rig.one;
		const size_t gain = rig.at("param.7");
		REQUIRE(gain < rig.desc().params.size());
		rig.beat();
		rig.set(gain, 1.5f);
		rig.route(gain, 0.25f);
		rig.beat();
		saved = saveChain(rig.chain);
	}
	probeSaying.say(1, 0); // now it is: "gain", parameter 7
	DeclaredChain fresh;
	REQUIRE(fresh.chain.loadState(saved.data(), saved.size()));
	fresh.id = id;
	fresh.one = one;
	fresh.chain.bridge()->drain();
	const size_t gain = fresh.at("gain");
	REQUIRE(gain < fresh.desc().params.size());
	CHECK(fresh.at("param.7") == fresh.desc().params.size());
	CHECK(fresh.field(gain) == 1.5f);
	CHECK(fresh.amount(gain) == 0.25f);
	fresh.beat();
	const auto seen = reinterpret_cast<bool (*)(uint32_t, probe::ControlSeen*)>(probeSaying.module.symbol("feathers_probe_control"));
	probe::ControlSeen told;
	REQUIRE(seen(0, &told)); // the declared control, told by control events now
	CHECK(told.value == 1.5);
	CHECK(told.left == doctest::Approx(0.5));
}

TEST_CASE("level 3: an undeclared parameter the patch holds nothing for takes the plugin's own value and takes it again when the plugin says its values moved") {
	{
		DeclaredRig older(1, 1, 0, FEATHERS_CLAP_PROBE_PATH, probe::kPluginId, {}, false);
		device::LeafServices services;
		services.host = &older;
		services.setOwnField = [](void* host, DeviceInstanceId, size_t control, float value) { static_cast<DeclaredRig*>(host)->wrote.emplace_back(control, value); };
		older.d->audio->setHost(older.storage, services);
		(void)older.run();
		older.d->audio->service(older.storage);
		CHECK(older.wrote == std::vector<std::pair<size_t, float>> { { older.at("param.8"), static_cast<float>(probe::kModeDefault) } });
		older.d->audio->setHost(older.storage, device::LeafServices {});
	}
	ProbeDeclaring probeSaying(4, 0);
	DeclaredChain rig;
	rig.pick();
	rig.beat();
	const size_t gain = rig.at("param.7");
	REQUIRE(rig.field(gain) == 0.5f);
	// A PRESET OF THE PLUGIN'S OWN: another value, and the word that values moved.
	probeOf(rig.plugin())->reuseGain(rig.plugin(), probe::kGainParamId, "Gain", 0.0, 2.0, 1.25, CLAP_PARAM_IS_AUTOMATABLE | CLAP_PARAM_IS_MODULATABLE);
	rig.beat();
	CHECK(rig.field(gain) == 1.25f);
	CHECK(reportOf(rig.plugin()).gain == 1.25); // the row's old value was not put back over it
}

TEST_CASE("level 3: a declared device whose plugin cannot run passes sound untouched and keeps its body as it came") {
	hosting::setHostingEnabled(false);
	{
		DeclaredRig rig(1, 1);
		CHECK(rig.run() == std::pair<float, float> { 0.5f, 0.5f });
		std::vector<uint8_t> bytes;
		device::ByteSink sink;
		sink.ctx = &bytes;
		sink.write = [](void* ctx, const uint8_t* data, size_t n) {
			auto* out = static_cast<std::vector<uint8_t>*>(ctx);
			out->insert(out->end(), data, data + n);
		};
		REQUIRE(rig.d->bodySaver()(rig.storage, sink));
		CHECK(bytes == rig.held);
	}
	hosting::setHostingEnabled(true);
}

TEST_CASE("level 3: a picked plugin that declares itself arrives as a device of its own made from its declaration and any other as the Plugin device") {
	hosting::Module module;
	std::string error;
	REQUIRE_MESSAGE(module.open(kProbePath, error), error);
	const auto declare = reinterpret_cast<void (*)(uint32_t)>(module.symbol("feathers_probe_declare"));
	REQUIRE(declare != nullptr);
	dev::forgetAllForTest();
	// A PLUGIN THAT DECLARES NOTHING (its own file, so that nothing remembered of the probe answers for it).
	declare(0);
	std::vector<uint8_t> body;
	CHECK(dev::arrivalFor(probe::kPluginId, "Probe", FEATHERS_CLAP_OTHER_PATH, &body).empty());
	CHECK(body.empty());
	declare(1);
	const std::string tag = dev::arrivalFor(probe::kPluginId, "Probe", kProbePath, &body);
	CHECK(tag == tagText(probe::kPluginId));
	dev::Body made;
	REQUIRE(dev::parseBody(body.data(), body.size(), &made));
	CHECK(made.pluginId == probe::kPluginId);
	CHECK(made.name == "Probe");
	CHECK(made.said == probeSays(1));
	CHECK(made.state.empty());
	const device::Descriptor* d = dev::find(tag.c_str());
	REQUIRE(d != nullptr);
	CHECK(d->params.size() == probeOffers(1).controls.size() + 1);
	// WHAT A FILE DECLARES IS REMEMBERED WHILE THE FILE STANDS: not opened again to ask.
	declare(0);
	CHECK(dev::arrivalFor(probe::kPluginId, "Probe", kProbePath, &body) == tag);
	dev::forgetAllForTest();
}

TEST_CASE("level 3: a declared plugin's sources carry the values its outputs hand over and one a route reads keeps it running") {
	// THE MOD PROBE'S DECLARATION restated: its two outputs as sources, the second bipolar.
	const std::vector<hosting::Declaration::Source> sources { { "ramp", "Ramp", 0u }, { "swing", "Swing", OPTIN_SOURCE_BIPOLAR } };
	DeclaredRig rig(1, 1, 0, FEATHERS_CLAP_MOD_PATH, "test.feathers.probe.mod", sources);
	REQUIRE(rig.d->mod != nullptr);
	REQUIRE(rig.d->outputs.size() == 2);
	CHECK(std::string(rig.d->outputs[1].key) == "swing");
	CHECK(rig.d->outputs[1].bipolar);
	struct Told {
		uint32_t routed = 0;
		std::vector<device::OutputCaption> captions;
	} told;
	device::LeafServices services;
	services.host = &told;
	services.outputRouted = [](void* host, DeviceInstanceId, size_t output) { return ((static_cast<Told*>(host)->routed >> output) & 1u) != 0u; };
	services.setOutputCaptions = [](void* host, DeviceInstanceId, std::span<const device::OutputCaption> c) { static_cast<Told*>(host)->captions.assign(c.begin(), c.end()); };
	rig.d->audio->setHost(rig.storage, services);
	for (uint32_t block = 1; block <= 5; ++block) {
		CAPTURE(block);
		(void)rig.run();
		CHECK(rig.d->mod->outputAt(rig.storage, 0) == probe::rampValue(block));
		CHECK(rig.d->mod->outputAt(rig.storage, 1) == probe::swingValue(block));
	}
	rig.d->audio->service(rig.storage);
	CHECK_FALSE(rig.d->audio->holdsTail(rig.storage));
	// THE HOST IS TOLD WHAT TO CALL THEM: the plugin for the device, and each source by its declared name alone.
	const std::string product = static_cast<const hosting::ClapGuest*>(fx::plugin::hostedForTest(rig.storage))->displayName();
	CHECK(told.captions == std::vector<device::OutputCaption> { { device::kDeviceCaption, product }, { 0, "Ramp" }, { 1, "Swing" } });
	told.routed = 0b10u;
	rig.d->audio->service(rig.storage);
	CHECK(rig.d->audio->holdsTail(rig.storage));
	rig.d->audio->setHost(rig.storage, device::LeafServices {});
}

TEST_CASE("level 3: a declared plugin of forty controls has them all, with no bank of sixteen, each told its value and its offset") {
	DeclaredRig rig(4, 4);
	REQUIRE(rig.d->params.size() == probe::kManyControls + 3); // the probe's two parameters beside them, and the switch
	std::vector<float> moved;
	for (uint32_t k = 0; k < probe::kManyControls; ++k) {
		rig.row[k] = static_cast<float>(k) / 64.0f;
	}
	moved = rig.row;
	for (uint32_t k = 0; k < probe::kManyControls; ++k) {
		moved[k] += 0.25f;
	}
	(void)rig.run(moved);
	for (uint32_t k = 0; k < probe::kManyControls; ++k) {
		CAPTURE(k);
		CHECK(rig.control(k).value == static_cast<double>(rig.row[k]));
		CHECK(rig.control(k).left == 0.25);
		CHECK(rig.control(k).values == 1);
		CHECK(rig.control(k).mods == 1);
	}
	CHECK(rig.saved().said == probeOffers(4));
}

#if defined(FEATHERS_GUEST_DEMO_PATH)
TEST_CASE("level 3: the guest demo picked from a menu arrives as its own device and its sound follows the offsets it is told") {
	dev::forgetAllForTest();
	setGuestPath(FEATHERS_GUEST_DEMO_PATH);
	std::vector<uint8_t> body;
	const std::string tag = dev::arrivalFor("com.example.guest-demo", "Slapstick", FEATHERS_GUEST_DEMO_PATH, &body);
	REQUIRE_FALSE(tag.empty());
	const device::Descriptor* d = dev::find(tag.c_str());
	REQUIRE(d != nullptr);
	void* storage = ::operator new(d->audio->stateBytes, std::align_val_t(d->audio->stateAlign));
	d->audio->construct(storage);
	d->audio->prepare(storage, 48000.0, 512);
	REQUIRE(d->bodyLoader()(storage, body.data(), body.size()));
	std::vector<float> row;
	size_t rate = d->params.size();
	size_t depth = d->params.size();
	for (size_t k = 0; k < d->params.size(); ++k) {
		row.push_back(static_cast<float>(d->params[k].def));
		rate = std::string(d->params[k].key) == "rate" ? k : rate;
		depth = std::string(d->params[k].key) == "depth" ? k : depth;
	}
	REQUIRE(rate < row.size());
	REQUIRE(depth < row.size());
	row[rate] = 20.0f;
	row[depth] = 0.0f;
	// THE BASE SAYS NO TREMOLO; THE OFFSET MAKES IT WHOLE. The demo's gain at a quarter turn of its sine is 1 - depth/2, its tone wide open and drive off.
	std::vector<float> resolved = row;
	resolved[depth] = 1.0f;
	std::vector<float> l(480, 0.5f);
	std::vector<float> r(480, 0.5f);
	d->audio->setBase(storage, row.data(), row.size());
	d->audio->setFields(storage, resolved.data(), resolved.size());
	d->audio->processStereo(storage, l.data(), r.data(), 480);
	const double turns = 479.0 * 20.0 / 48000.0;
	const double wave = 0.5 - 0.5 * std::cos(6.283185307179586 * turns);
	CHECK(l[479] == doctest::Approx(0.5 * (1.0 - wave)).epsilon(0.001));
	d->audio->destruct(storage);
	::operator delete(storage, std::align_val_t(d->audio->stateAlign));
	dev::forgetAllForTest();
}

TEST_CASE("level 3: the guest demo hands each source's right ear a quarter turn on while its spread is on and the left's value while it is off") {
	dev::forgetAllForTest();
	setGuestPath(FEATHERS_GUEST_DEMO_PATH);
	std::vector<uint8_t> body;
	const std::string tag = dev::arrivalFor("com.example.guest-demo", "Slapstick", FEATHERS_GUEST_DEMO_PATH, &body);
	REQUIRE_FALSE(tag.empty());
	const device::Descriptor* d = dev::find(tag.c_str());
	REQUIRE(d != nullptr);
	REQUIRE(d->outputs.size() == 16);
	for (const device::SourceDesc& out : d->outputs) {
		CHECK(out.pairAlways);
	}
	for (const bool spread : { true, false }) {
		CAPTURE(spread);
		void* storage = ::operator new(d->audio->stateBytes, std::align_val_t(d->audio->stateAlign));
		d->audio->construct(storage);
		d->audio->prepare(storage, 48000.0, 512);
		REQUIRE(d->bodyLoader()(storage, body.data(), body.size()));
		std::vector<float> row;
		for (size_t k = 0; k < d->params.size(); ++k) {
			const std::string key = d->params[k].key;
			// A SAW, whose value is the phase itself: the right ear's lead reads straight off the two values.
			row.push_back(key == "shape" ? 3.0f : (key == "spread" ? (spread ? 1.0f : 0.0f) : static_cast<float>(d->params[k].def)));
		}
		std::vector<float> l(480, 0.5f);
		std::vector<float> r(480, 0.5f);
		d->audio->setBase(storage, row.data(), row.size());
		d->audio->setFields(storage, row.data(), row.size());
		d->audio->processStereo(storage, l.data(), r.data(), 480);
		for (const size_t k : { size_t { 0 }, size_t { 5 }, size_t { 15 } }) {
			CAPTURE(k);
			const device::EarPair pair = d->mod->outputPairAt(storage, k);
			const double turns = 480.0 * 2.0 / 48000.0 + static_cast<double>(k) / 16.0; // the Rate's default, 2 Hz
			CHECK(pair.left == doctest::Approx(turns - std::floor(turns)).epsilon(1e-4));
			const double on = turns + (spread ? 0.25 : 0.0);
			CHECK(pair.right == doctest::Approx(on - std::floor(on)).epsilon(1e-4));
		}
		d->audio->destruct(storage);
		::operator delete(storage, std::align_val_t(d->audio->stateAlign));
	}
	dev::forgetAllForTest();
}

TEST_CASE("level 3: the guest demo runs each channel's tremolo at its own ear's rate under a stereo modulation of its Rate and both together without one") {
	dev::forgetAllForTest();
	setGuestPath(FEATHERS_GUEST_DEMO_PATH);
	std::vector<uint8_t> body;
	const std::string tag = dev::arrivalFor("com.example.guest-demo", "Slapstick", FEATHERS_GUEST_DEMO_PATH, &body);
	REQUIRE_FALSE(tag.empty());
	const device::Descriptor* d = dev::find(tag.c_str());
	REQUIRE(d != nullptr);
	std::vector<float> row;
	size_t rate = d->params.size();
	size_t depth = d->params.size();
	for (size_t k = 0; k < d->params.size(); ++k) {
		row.push_back(static_cast<float>(d->params[k].def));
		rate = std::string(d->params[k].key) == "rate" ? k : rate;
		depth = std::string(d->params[k].key) == "depth" ? k : depth;
	}
	REQUIRE(rate < row.size());
	REQUIRE(depth < row.size());
	// ITS RATE IS THE ONE CONTROL IT DECLARES STEREO.
	for (size_t k = 0; k + 1 < d->params.size(); ++k) {
		CAPTURE(k);
		CHECK(d->params[k].stereo == (k == rate));
	}
	REQUIRE(d->audio->setFieldsR != nullptr);
	void* storage = ::operator new(d->audio->stateBytes, std::align_val_t(d->audio->stateAlign));
	d->audio->construct(storage);
	d->audio->prepare(storage, 48000.0, 512);
	REQUIRE(d->bodyLoader()(storage, body.data(), body.size()));
	// A BASE OF 15 HZ, 5 more to the left ear and 5 less to the right; the tremolo whole in both.
	row[rate] = 15.0f;
	row[depth] = 1.0f;
	std::vector<float> left = row;
	left[rate] = 20.0f;
	std::vector<float> right = row;
	right[rate] = 10.0f;
	EarControls live;
	live.set(rate);
	std::vector<float> l(480, 0.5f);
	std::vector<float> r(480, 0.5f);
	d->audio->setBase(storage, row.data(), row.size());
	d->audio->setFields(storage, left.data(), left.size());
	d->audio->setFieldsR(storage, right.data(), right.size(), live);
	d->audio->processStereo(storage, l.data(), r.data(), 480);
	const auto sounded = [](double hertz) { return 0.5 * (1.0 - (0.5 - 0.5 * std::cos(6.283185307179586 * 479.0 * hertz / 48000.0))); };
	CHECK(l[479] == doctest::Approx(sounded(20.0)).epsilon(0.001));
	CHECK(r[479] == doctest::Approx(sounded(10.0)).epsilon(0.001));
	// NOTHING STEREO NOW (the row says mono until told otherwise): the channels are one again, sample for sample.
	std::fill(l.begin(), l.end(), 0.5f);
	std::fill(r.begin(), r.end(), 0.5f);
	d->audio->setBase(storage, row.data(), row.size());
	d->audio->setFields(storage, left.data(), left.size());
	d->audio->processStereo(storage, l.data(), r.data(), 480);
	CHECK(l == r);
	d->audio->destruct(storage);
	::operator delete(storage, std::align_val_t(d->audio->stateAlign));
	dev::forgetAllForTest();
}

TEST_CASE("level 3: a rack an earlier build saved with a declared device loads as that device with its values routes and host pins and keeps loading after it is saved again") {
	// WRITTEN BY AN EARLIER BUILD OF THE HOST AND OF THE DEMO (declaration draft/1, which had a word before its calls and no sources' values): the file is
	// read here and never regenerated. The device was set (rate 7.5, depth 0.25, tone 0.8, drive 0.125, mix 0.75, shape Square, spread on), a constant 1
	// routed onto its rate at 0.25 and its depth at 0.5, its fourth source onto a recorder's level at 0.375, and rate, tone and shape pinned to host slots.
	std::ifstream file(std::string(FEATHERS_DECLARED_PATCH_DIR) + "/slapstick_draft1.rack", std::ios::binary);
	std::string text { std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>() };
	REQUIRE_FALSE(text.empty());
	setGuestPath(FEATHERS_GUEST_DEMO_PATH);
	device::Catalogue catalogue = kDeclaredCatalogue;
	catalogue.find = [](void*, const char* tag) -> const device::Descriptor* {
		if (device::sameTag(tag, kConstDesc.traits.tag)) {
			return &kConstDesc;
		}
		if (device::sameTag(tag, kRecorderDesc.traits.tag)) {
			return &kRecorderDesc;
		}
		return feathers::hostCatalogue()(tag);
	};
	const std::pair<const char*, float> values[] = { { "rate", 7.5f }, { "depth", 0.25f }, { "tone", 0.8f }, { "drive", 0.125f }, { "mix", 0.75f },
		                                             { "shape", 2.0f }, { "spread", 1.0f } };
	// THE EARLIER BUILD'S FILE, then this build's own save of what it loaded.
	for (const int round : { 1, 2 }) {
		CAPTURE(round);
		dev::forgetAllForTest(); // a fresh process: the device is learnt from what was saved
		rack::RackPatch patch;
		rack::LoadReport report;
		REQUIRE(rack::parseRackText(text, &patch, &report));
		rack::RackEngine engine(rack::kRackAxes, catalogue);
		engine.prepare(kRate, 4096);
		rack::RackBridge top(engine, nullptr, rack::RackBridge::HostSlots::OwnPool);
		const rack::LoadReport loaded = top.loadPatch(patch);
		for (size_t kind = 0; kind < rack::LoadReport::kKinds; ++kind) {
			CAPTURE(kind);
			CHECK(loaded.countOf(static_cast<rack::LoadReport::Kind>(kind)) == 0u);
		}
		const DeviceInstanceId id = top.deviceAtPosition(0);
		const DeviceInstanceId one = top.deviceAtPosition(1);
		const DeviceInstanceId recorder = top.deviceAtPosition(2);
		REQUIRE(id != kNoInstance);
		REQUIRE(recorder != kNoInstance);
		top.drain();
		const auto desc = [&]() -> const device::Descriptor& { return *engine.slotAtLane(engine.slotOf(id)).desc.load(); };
		REQUIRE(dev::shapeOfDescriptor(&desc()) != nullptr); // the declared device, not the Plugin device or a placeholder
		const auto at = [&](const char* key) {
			size_t k = 0;
			while (k < desc().params.size() && std::string(desc().params[k].key) != key) {
				++k;
			}
			REQUIRE_MESSAGE(k < desc().params.size(), key);
			return k;
		};
		std::vector<float> l(64, 0.1f);
		std::vector<float> r(64, 0.1f);
		recorderLog().clear();
		for (int i = 0; i < 400; ++i) {
			top.drain();
			engine.processStereo(l.data(), r.data(), 64, backplane::unknownBlock());
			top.publish(engine);
			desc().audio->service(engine.slotAtLane(engine.slotOf(id)).storage.get());
			(void)top.serviceHostSlots();
		}
		// THE LIVE DECLARATION STANDS NOW: the rate is stereo, which the earlier one did not say.
		CHECK(desc().params[at("rate")].stereo);
		const clap_plugin* plugin = static_cast<const hosting::ClapGuest*>(fx::plugin::hostedForTest(engine.slotAtLane(engine.slotOf(id)).storage.get()))->raw();
		// AND THE PLUGIN HOLDS EACH, told by this build's control events: Shape too, which was a parameter when the file was written and is none now.
		const std::array<double, 7> held = demoState(plugin);
		size_t nth = 0;
		for (const auto& [key, v] : values) {
			CAPTURE(key);
			CHECK(top.fieldAt(id, at(key)) == v);
			CHECK(held[nth++] == static_cast<double>(v));
		}
		CHECK(top.routeAmount(backplane::Source::output(one, 0), backplane::Destination::control(id, at("rate"))) == 0.25f);
		CHECK(top.routeAmount(backplane::Source::output(one, 0), backplane::Destination::control(id, at("depth"))) == 0.5f);
		CHECK(top.modulatedFieldAt(id, at("rate")) == doctest::Approx(7.5f + 0.25f * (20.0f - 0.1f)));
		CHECK(top.modulatedFieldAt(id, at("depth")) == doctest::Approx(0.75f));
		CHECK(top.routeAmount(backplane::Source::output(id, 3), backplane::Destination::control(recorder, 0)) == 0.375f);
		// THE SOURCE SOUNDS, through the declaration's own call now: the recorder hears 0.375 of a wave that runs 0..1.
		REQUIRE_FALSE(recorderLog().empty());
		const auto [low, high] = std::minmax_element(recorderLog().begin(), recorderLog().end());
		CHECK(*low >= 0.0f);
		CHECK(*high <= 0.375f);
		CHECK(*high > 0.3f);
		uint32_t slot = 0;
		for (const char* key : { "rate", "tone", "shape" }) {
			CAPTURE(key);
			const device::HostSlotStatus status = top.hostSlotOf(id, at(key));
			CHECK(status.state == device::HostSlotStatus::State::Pinned);
			CHECK(status.slot == slot++);
		}
		text.clear();
		REQUIRE(rack::rackToText(top.patch(), &text, true));
	}
	dev::forgetAllForTest();
}


namespace {

/// What a declared device asked of its host on a plugin editor's behalf, in order.
struct HandRig : DeclaredRig {
	std::vector<std::string> said;
	const probe::Extension* ext = nullptr;
	const clap_plugin* plugin = nullptr;
	HandRig() : DeclaredRig(9, 9) {
		device::LeafServices services;
		services.setOwnField = [](void* host, DeviceInstanceId, size_t control, float value) {
			auto* rig = static_cast<HandRig*>(static_cast<DeclaredRig*>(host));
			rig->wrote.emplace_back(control, value);
			rig->said.push_back("write " + std::string(rig->d->params[control].key));
			rig->row[control] = value; // as a host's row does
		};
		services.ownControlGesture = [](void* host, DeviceInstanceId, size_t control, bool begin) {
			auto* rig = static_cast<HandRig*>(static_cast<DeclaredRig*>(host));
			rig->said.push_back(std::string(begin ? "begin " : "end ") + rig->d->params[control].key);
		};
		services.controlUse = [](void*, DeviceInstanceId, size_t) -> uint32_t { return 0u; }; // nothing stands on any control
		services.host = static_cast<DeclaredRig*>(this);
		d->audio->setHost(storage, services);
		(void)run();
		plugin = static_cast<const hosting::ClapGuest*>(fx::plugin::hostedForTest(storage))->raw();
		ext = static_cast<const probe::Extension*>(plugin->get_extension(plugin, probe::kExtensionId));
		REQUIRE(ext != nullptr);
		wrote.clear();
		said.clear();
	}
	~HandRig() { d->audio->setHost(storage, device::LeafServices {}); }
	void begin(const char* key) { ext->controlEdit(plugin, OPTIN_EVENT_CONTROL_GESTURE_BEGIN, key, 0.0); }
	void set(const char* key, double v) { ext->controlEdit(plugin, OPTIN_EVENT_CONTROL_SET, key, v); }
	void end(const char* key) { ext->controlEdit(plugin, OPTIN_EVENT_CONTROL_GESTURE_END, key, 0.0); }
	/// A block and the main thread's visit.
	void beat(const std::vector<float>& resolved = {}) {
		(void)run(resolved);
		d->audio->service(storage);
	}
	[[nodiscard]] std::vector<std::array<float, 3>> steps() {
		std::vector<std::array<float, 3>> out;
		for (const fx::plugin::HandStep& s : fx::plugin::takeHandSteps(storage)) {
			out.push_back({ static_cast<float>(s.field), s.before, s.after });
		}
		return out;
	}
};
using Said = std::vector<std::string>;
using Steps = std::vector<std::array<float, 3>>;

} // namespace

TEST_CASE("level 3: a hand in a declared plugin's editor on a control that is no parameter reaches the row between a gesture's ends and is one step") {
	HandRig rig;
	const auto drive = static_cast<float>(rig.at("drive"));
	const auto shape = static_cast<float>(rig.at("shape"));
	rig.begin("drive");
	rig.set("drive", 0.5);
	rig.beat();
	CHECK(rig.said == Said { "begin drive", "write drive" });
	CHECK(rig.row[rig.at("drive")] == 0.5f);
	CHECK(fx::plugin::faceInfo(rig.storage).lastTouched == static_cast<int64_t>(drive));
	CHECK(rig.steps().empty()); // the hand is still on it
	rig.set("drive", 0.75);
	rig.end("drive");
	rig.beat();
	CHECK(rig.said == Said { "begin drive", "write drive", "write drive", "end drive" });
	CHECK(rig.steps() == Steps { { drive, 0.25f, 0.75f } });
	CHECK(rig.steps().empty());
	// A CLICK, all three at once; the value held to the choices and to a whole one.
	rig.said.clear();
	rig.begin("shape");
	rig.set("shape", 1.7);
	rig.end("shape");
	rig.beat();
	CHECK(rig.said == Said { "begin shape", "write shape", "end shape" });
	CHECK(rig.row[rig.at("shape")] == 2.0f);
	CHECK(rig.steps() == Steps { { shape, 0.0f, 2.0f } });
	rig.begin("drive");
	rig.set("drive", 9.0);
	rig.end("drive");
	rig.beat();
	CHECK(rig.row[rig.at("drive")] == 1.0f);
	CHECK(rig.steps() == Steps { { drive, 0.75f, 1.0f } });
	// A HAND THAT SET NOTHING is no step, and writes nothing; a value with no hand on it is written and is no step; an end with no beginning, a key no
	// control has and a value that is no number are nothing.
	rig.said.clear();
	rig.begin("drive");
	rig.end("drive");
	rig.beat();
	CHECK(rig.said == Said { "begin drive", "end drive" });
	rig.said.clear();
	rig.set("drive", 0.125);
	rig.beat();
	CHECK(rig.said == Said { "write drive" });
	rig.said.clear();
	rig.end("drive");
	rig.set("nothing", 0.5);
	rig.begin("nothing");
	rig.set("drive", std::numeric_limits<double>::quiet_NaN());
	rig.beat();
	CHECK(rig.said.empty());
	CHECK(rig.steps().empty());
	CHECK(rig.row[rig.at("drive")] == 0.125f);
	// A PARAMETER'S CONTROL may be told by key too.
	rig.begin("gain");
	rig.set("gain", 1.5);
	rig.end("gain");
	rig.beat();
	CHECK(rig.row[rig.at("gain")] == 1.5f);
	CHECK(rig.steps() == Steps { { static_cast<float>(rig.at("gain")), 0.5f, 1.5f } });
	// AND BY ITS PARAMETER'S OWN GESTURE, bracketed and a step the same way.
	rig.said.clear();
	rig.ext->emitGesture(rig.plugin, probe::kGainParamId, true);
	rig.ext->emitValue(rig.plugin, probe::kGainParamId, 1.0);
	rig.ext->emitGesture(rig.plugin, probe::kGainParamId, false);
	rig.beat();
	CHECK(rig.said == Said { "begin gain", "write gain", "end gain" });
	CHECK(rig.steps() == Steps { { static_cast<float>(rig.at("gain")), 1.5f, 1.0f } });
}

TEST_CASE("level 3: a declared plugin is sent no base under its editor's hand while offsets go on and is sent the row's afterwards where it differs") {
	HandRig rig;
	const size_t drive = rig.at("drive");
	REQUIRE(rig.control(1).values == 1);
	CHECK(rig.control(1).value == 0.25);
	std::vector<float> moved = rig.row;
	rig.begin("drive");
	rig.set("drive", 0.5);
	rig.beat();
	// ANOTHER HAND ON THE ROW (a host's automation) under this one: not sent. A route moves what is added: sent.
	for (const float added : { 0.125f, 0.25f }) {
		rig.row[drive] = 0.0625f;
		moved = rig.row;
		moved[drive] = rig.row[drive] + added;
		rig.beat(moved);
		CHECK(rig.control(1).values == 1);
		CHECK(rig.control(1).left == static_cast<double>(added));
		CHECK(rig.control(1).right == static_cast<double>(added));
	}
	rig.set("drive", 0.75);
	rig.end("drive");
	rig.beat();
	(void)rig.run();
	CHECK(rig.row[drive] == 0.75f);
	CHECK(rig.control(1).values == 1); // what the hand left is not sent back
	rig.row[drive] = 0.375f;
	(void)rig.run();
	CHECK(rig.control(1).values == 2);
	CHECK(rig.control(1).value == 0.375);
	// A NEWER VALUE IN THE ROW when the end is heard stays: the end writes nothing over it.
	rig.begin("drive");
	rig.set("drive", 0.5);
	rig.beat();
	rig.end("drive");
	(void)rig.run();
	rig.row[drive] = 0.9375f; // before the main thread's visit
	rig.d->audio->service(rig.storage);
	(void)rig.run();
	CHECK(rig.row[drive] == 0.9375f);
	CHECK(rig.control(1).value == 0.9375);
}

TEST_CASE("level 3: a hand the main thread hears late keeps its last value and its end and a hand left on a closing editor is let go") {
	HandRig rig;
	const auto drive = static_cast<float>(rig.at("drive"));
	// FAR MORE VALUES THAN WAIT FOR THE MAIN THREAD, then the end: nothing is heard until all of it has been said.
	rig.begin("drive");
	(void)rig.run();
	for (int i = 1; i <= 400; ++i) {
		rig.set("drive", static_cast<double>(i) / 512.0);
		(void)rig.run();
	}
	rig.end("drive");
	(void)rig.run();
	rig.d->audio->service(rig.storage); // room again
	(void)rig.run(); // what was owed
	rig.d->audio->service(rig.storage);
	CHECK(rig.row[rig.at("drive")] == 400.0f / 512.0f);
	CHECK(rig.said.front() == "begin drive");
	CHECK(rig.said.back() == "end drive");
	CHECK(std::count(rig.said.begin(), rig.said.end(), "end drive") == 1);
	CHECK(rig.steps() == Steps { { drive, 0.25f, 400.0f / 512.0f } });
	// A HAND STILL ON when the editor goes: let go, a step for what it did, and the host's base is heard again.
	rig.said.clear();
	rig.begin("drive");
	rig.set("drive", 0.125);
	(void)rig.run();
	fx::plugin::closeEditor(rig.storage);
	CHECK(rig.said == Said { "begin drive", "write drive", "end drive" });
	CHECK(rig.steps() == Steps { { drive, 400.0f / 512.0f, 0.125f } });
	const uint32_t told = rig.control(1).values;
	rig.row[rig.at("drive")] = 0.625f;
	(void)rig.run();
	CHECK(rig.control(1).values == told + 1);
	CHECK(rig.control(1).value == 0.625);
	// AND ONE ON A DEVICE LEAVING ITS CHAIN: the bracket is closed through the services it still has.
	rig.said.clear();
	rig.begin("drive");
	rig.beat();
	rig.d->audio->setHost(rig.storage, device::LeafServices {});
	CHECK(rig.said == Said { "begin drive", "end drive" });
}

TEST_CASE("level 3: a hand in a declared plugin's editor on a stereo control that is no parameter moves it under a moving stereo route in a rack and is saved") {
	ProbeDeclaring probeSaying(9, 0);
	const auto seen = [&]() {
		probe::ControlSeen c;
		REQUIRE(reinterpret_cast<bool (*)(uint32_t, probe::ControlSeen*)>(probeSaying.module.symbol("feathers_probe_control"))(1, &c));
		return c;
	};
	std::vector<uint8_t> saved;
	DeviceInstanceId id = kNoInstance;
	DeviceInstanceId one = kNoInstance;
	{
		DeclaredChain rig;
		rig.pick();
		id = rig.id;
		one = rig.one;
		const DeviceInstanceId ears = rig.chain.bridge()->addDevice(kPairDesc.traits.tag);
		rig.chain.bridge()->drain();
		const size_t drive = rig.at("drive");
		REQUIRE(rig.desc().params[drive].stereo);
		const auto source = backplane::Source::output(ears, 0);
		rig.chain.bridge()->setRouteAmount(source, backplane::Destination::control(id, drive), 0.25f);
		rig.chain.bridge()->drain();
		gPairRight = 0.25f;
		rig.beat();
		CHECK(seen().left == doctest::Approx(0.25));
		CHECK(seen().right == doctest::Approx(0.0625));
		const uint32_t values = seen().values;
		const probe::Extension& ext = modProbe(rig.plugin());
		const auto edit = [&](uint16_t type, double v) { ext.controlEdit(rig.plugin(), type, "drive", v); };
		edit(OPTIN_EVENT_CONTROL_GESTURE_BEGIN, 0.0);
		edit(OPTIN_EVENT_CONTROL_SET, 0.5);
		rig.beat();
		CHECK(rig.field(drive) == 0.5f);
		CHECK(rig.chain.bridge()->modulatedFieldAt(id, drive) == doctest::Approx(0.75f));
		// THE ROUTE MOVES under the hand: each ear's offset follows, and no base is sent.
		gPairRight = 0.75f;
		rig.beat();
		CHECK(seen().left == doctest::Approx(0.25));
		CHECK(seen().right == doctest::Approx(0.1875));
		// THE PLUGIN'S EDITOR reads the control by its key: the reach, what each ear is given now, and no base.
		fx::plugin::publishModDisplay(storageIn(rig.chain, rig.lane()));
		probe::ModRead read;
		REQUIRE(ext.queryControlDisplay(rig.plugin(), "drive", &read));
		CHECK((read.flags & (kMapped | kModulated | OPTIN_PARAM_MOD_DISPLAY_STEREO)) == (kMapped | kModulated | OPTIN_PARAM_MOD_DISPLAY_STEREO));
		CHECK(read.reachLo == 0.0);
		CHECK(read.reachHi == doctest::Approx(0.25));
		CHECK(read.reachHiNorm == doctest::Approx(0.25));
		CHECK(read.valueFlags == OPTIN_PARAM_MOD_DISPLAY_HAS_LIVE_OFFSET);
		CHECK(read.liveOffset == doctest::Approx(0.25));
		CHECK(read.offsetLeft == doctest::Approx(0.25));
		CHECK(read.offsetRight == doctest::Approx(0.1875));
		CHECK(read.base == 0.0);
		CHECK_FALSE(ext.queryControlDisplay(rig.plugin(), "nothing", &read));
		edit(OPTIN_EVENT_CONTROL_SET, 0.625);
		edit(OPTIN_EVENT_CONTROL_GESTURE_END, 0.0);
		rig.beat();
		CHECK(rig.field(drive) == 0.625f);
		CHECK(seen().values == values);
		saved = saveChain(rig.chain);
	}
	dev::forgetAllForTest(); // a fresh process: the device is learnt again from what was saved
	DeclaredChain fresh;
	REQUIRE(fresh.chain.loadState(saved.data(), saved.size()));
	fresh.id = id;
	fresh.one = one;
	fresh.chain.bridge()->drain();
	fresh.beat();
	CHECK(fresh.field(fresh.at("drive")) == 0.625f);
	CHECK(seen().value == 0.625);
}

TEST_CASE("level 3: a declared plugin's editor picks and drags on a control that is no parameter by its key") {
	HandRig rig;
	const size_t drive = rig.at("drive");
	const probe::Extension& ext = *rig.ext;
	probe::ModRead read;
	fx::plugin::publishModDisplay(rig.storage);
	REQUIRE(ext.queryControlDisplay(rig.plugin, "drive", &read));
	CHECK(read.flags == 0u);
	CHECK(ext.assignClickControl(rig.plugin, "drive") == 0); // no assign runs
	CHECK(ext.assignDragControl(rig.plugin, "drive", OPTIN_PMD_DRAG_BEGIN, 0.0) == 0);
	const std::shared_ptr<void> hold = fx::plugin::holdAssign(rig.storage);
	REQUIRE(ext.queryControlDisplay(rig.plugin, "drive", &read));
	CHECK(read.flags == (kAssigning | kAssignable));
	REQUIRE(ext.queryControlDisplay(rig.plugin, "gain", &read));
	CHECK(read.flags == (kAssigning | kAssignable));
	REQUIRE(ext.queryControlDisplay(rig.plugin, "shape", &read));
	CHECK(read.flags == kAssigning); // it takes no modulation
	CHECK(ext.assignClickControl(rig.plugin, "nothing") == 0);
	CHECK(ext.assignClickControl(rig.plugin, "drive") == 1);
	CHECK(fx::plugin::faceInfo(rig.storage).lastTouched == -1);
	rig.beat();
	CHECK(fx::plugin::faceInfo(rig.storage).lastTouched == static_cast<int64_t>(drive));
	rig.beat();
	CHECK(ext.assignDragControl(rig.plugin, "gain", OPTIN_PMD_DRAG_BEGIN, 0.0) == 1);
	CHECK(ext.assignDragControl(rig.plugin, "drive", OPTIN_PMD_DRAG_MOVE, 0.5) == 0); // not the drag that runs
	CHECK(ext.assignDragControl(rig.plugin, "gain", OPTIN_PMD_DRAG_END, 0.0) == 1);
	const int owner = 0;
	(void)fx::plugin::takeAssignDrags(rig.storage, &owner);
	CHECK(ext.assignDragControl(rig.plugin, "drive", OPTIN_PMD_DRAG_BEGIN, 0.0) == 1);
	CHECK(ext.assignDragControl(rig.plugin, "drive", OPTIN_PMD_DRAG_MOVE, 0.25) == 1);
	CHECK(ext.assignDragControl(rig.plugin, "drive", OPTIN_PMD_DRAG_END, 0.0) == 1);
	const std::vector<fx::plugin::AssignDrag> drags = fx::plugin::takeAssignDrags(rig.storage, &owner);
	REQUIRE(drags.size() == 3);
	for (const fx::plugin::AssignDrag& g : drags) {
		CHECK(g.field == drive);
	}
	CHECK(drags[1].travel == 0.25);
}


TEST_CASE("level 3: a hand in a declared plugin's editor on a pinned control is one gesture of the host's parameter and one undo step of the card's") {
	ProbeDeclaring probeSaying(9, 0);
	setGuestPath(kProbePath);
	rack::RackEngine engine(rack::kRackAxes, kLearningCatalogue);
	engine.prepare(kRate, 4096);
	rack::RackBridge top(engine, nullptr, rack::RackBridge::HostSlots::OwnPool);
	std::vector<uint8_t> body;
	const std::string tag = dev::arrivalFor(probe::kPluginId, "Probe", kProbePath, &body);
	REQUIRE_FALSE(tag.empty());
	const DeviceInstanceId id = top.addDeviceWithBody(tag.c_str(), body.data(), body.size());
	REQUIRE(id != kNoInstance);
	top.drain();
	const auto desc = [&]() -> const device::Descriptor& { return *engine.slotAtLane(engine.slotOf(id)).desc.load(); };
	const auto storage = [&]() { return engine.slotAtLane(engine.slotOf(id)).storage.get(); };
	const auto beat = [&]() {
		std::vector<float> l(64, 0.1f);
		std::vector<float> r(64, 0.1f);
		for (int i = 0; i < 3; ++i) {
			top.drain();
			engine.processStereo(l.data(), r.data(), 64, backplane::unknownBlock());
			top.publish(engine);
			desc().audio->service(storage());
			(void)top.serviceHostSlots();
		}
		top.drain();
	};
	beat();
	size_t drive = 0;
	while (std::string(desc().params[drive].key) != "drive") {
		++drive;
		REQUIRE(drive < desc().params.size());
	}
	std::string displaced;
	REQUIRE(top.exposeToHost(id, drive, &displaced));
	const device::HostSlotStatus status = top.hostSlotOf(id, drive);
	REQUIRE(status.state == device::HostSlotStatus::State::Pinned);
	ui::ModState mod;
	ui::EditHistory history;
	ui::WidgetRegistry registry;
	const std::unique_ptr<ui::FxCard> card = ui::makeCustomCard(top, registry, id, desc(), nullptr);
	REQUIRE(dynamic_cast<ui::PluginCard*>(card.get()) != nullptr);
	card->setModulation(&mod, &history);
	beat();
	(void)card->updateContent();
	/// What the host was told of the pinned slot since the last call: its beginnings, values and ends.
	const auto heard = [&]() {
		std::vector<std::pair<hostslots::SlotEventKind, float>> out;
		top.hostSlots()->outbox().drain([&](hostslots::SlotEventKind kind, uint16_t slot, float value) noexcept {
			if (slot == status.slot) {
				out.emplace_back(kind, kind == hostslots::SlotEventKind::Value ? value : 0.0f);
			}
			return true;
		});
		return out;
	};
	(void)heard();
	using Kind = hostslots::SlotEventKind;
	using Heard = std::vector<std::pair<Kind, float>>;
	const clap_plugin* plugin = static_cast<const hosting::ClapGuest*>(fx::plugin::hostedForTest(storage()))->raw();
	const probe::Extension& ext = modProbe(plugin);
	ext.controlEdit(plugin, OPTIN_EVENT_CONTROL_GESTURE_BEGIN, "drive", 0.0);
	ext.controlEdit(plugin, OPTIN_EVENT_CONTROL_SET, "drive", 0.5);
	beat();
	CHECK(heard() == Heard { { Kind::Begin, 0.0f }, { Kind::Value, 0.5f } });
	(void)card->updateContent();
	CHECK_FALSE(history.canUndo()); // the hand is still on it
	ext.controlEdit(plugin, OPTIN_EVENT_CONTROL_SET, "drive", 0.75);
	ext.controlEdit(plugin, OPTIN_EVENT_CONTROL_GESTURE_END, "drive", 0.0);
	beat();
	CHECK(heard() == Heard { { Kind::Value, 0.75f }, { Kind::End, 0.0f } });
	(void)card->updateContent();
	REQUIRE(history.canUndo());
	history.undo();
	beat();
	CHECK(top.fieldAt(id, drive) == 0.25f);
	CHECK(heard() == Heard { { Kind::Begin, 0.0f }, { Kind::Value, 0.25f }, { Kind::End, 0.0f } });
	probe::ControlSeen seen;
	const auto control = reinterpret_cast<bool (*)(uint32_t, probe::ControlSeen*)>(probeSaying.module.symbol("feathers_probe_control"));
	REQUIRE(control(1, &seen));
	CHECK(seen.value == 0.25); // the plugin is told what the undo put back
	CHECK_FALSE(history.canUndo()); // one step for the whole hand
	REQUIRE(history.canRedo());
	history.redo();
	beat();
	CHECK(top.fieldAt(id, drive) == 0.75f);
	REQUIRE(control(1, &seen));
	CHECK(seen.value == 0.75);
	// A CARD MADE LATER records nothing of what was done before it stood.
	ext.controlEdit(plugin, OPTIN_EVENT_CONTROL_GESTURE_BEGIN, "drive", 0.0);
	ext.controlEdit(plugin, OPTIN_EVENT_CONTROL_SET, "drive", 0.125);
	ext.controlEdit(plugin, OPTIN_EVENT_CONTROL_GESTURE_END, "drive", 0.0);
	beat();
	ui::EditHistory later;
	const std::unique_ptr<ui::FxCard> second = ui::makeCustomCard(top, registry, id, desc(), nullptr);
	second->setModulation(&mod, &later);
	(void)second->updateContent();
	CHECK_FALSE(later.canUndo());
}

#endif

#if defined(__linux__) // X11: the editor is driven through the plugin's own window

//================================================================================================//
// AN OUTSIDE PLUGIN'S EDITOR, BUILT WITH THE GUEST SIDE OF LEVEL 1, in the Plugin device         //
//================================================================================================//

namespace {

/// Real plugins named by the environment (a local build: the case stands aside without them), an optional second build of the same plugin made without the
/// guest side (`baseVariable`), and its CLAP id (`idVariable`). Dial centres are in the editor's own pixels at scale 1.
/// A PLUGIN'S PARAMETER FROM THE SPEC: a string id is the framework's hash of it (nih-plug), a number is the CLAP id itself (a plugin that numbers its parameters).
uint32_t outsideParamId(const std::string& text) {
	if (!text.empty() && text.find_first_not_of("0123456789") == std::string::npos) {
		return static_cast<uint32_t>(std::strtoul(text.c_str(), nullptr, 10));
	}
	return frameworkParamHash(text.c_str());
}

struct OutsideGuest {
	const char* pathVariable;
	const char* baseVariable;
	const char* idVariable;
	/// "bindParam,otherParam,dialX,dialY,width,height[,control]": the string ids of two of its parameters, the first one's dial centre, the editor's size, and which
	/// of the bank's controls the first one is (0 if left out).
	const char* specVariable;
	std::string bindParam;
	std::string otherParam;
	double dialX = 0.0;
	double dialY = 0.0;
	uint32_t width = 0;
	uint32_t height = 0;
	/// Which of the bank's controls the first parameter is (its place among the plugin's parameters; 0 when the spec does not say).
	size_t control = 0;
	/// The spec from the environment, or false without one.
	bool read() {
		const char* spec = std::getenv(specVariable);
		if (spec == nullptr) {
			return false;
		}
		const std::string text = spec;
		const size_t a = text.find(',');
		const size_t b = a == std::string::npos ? a : text.find(',', a + 1);
		if (b == std::string::npos) {
			return false;
		}
		bindParam = text.substr(0, a);
		otherParam = text.substr(a + 1, b - a - 1);
		int used = 0;
		if (std::sscanf(text.c_str() + b + 1, "%lf,%lf,%u,%u%n", &dialX, &dialY, &width, &height, &used) != 4) {
			return false;
		}
		if (const size_t at = b + 1 + static_cast<size_t>(used); at < text.size() && text[at] == ',') {
			control = static_cast<size_t>(std::strtoul(text.c_str() + at + 1, nullptr, 10)); // an optional seventh number
		}
		return true;
	}
};

/// A SAVED STATE INTO THE GUEST, when the variable names a file of it (the bytes the plugin's own state save wrote): for a plugin whose editor shows other dials
/// in another state, such as one whose page changes with a choice. Unset, nothing happens.
void loadGuestStateIfGiven(EditorRig& rig, const std::string& stateVariable, const std::string& path) {
	const char* file = std::getenv(stateVariable.c_str());
	if (file == nullptr) {
		return;
	}
	std::ifstream in(file, std::ios::binary);
	REQUIRE_MESSAGE(in.good(), "cannot read ", file);
	fx::plugin::Body body;
	body.format = fx::plugin::kFormatClap;
	body.path = path;
	// THE PLUGIN THAT IS RUNNING: a body that names another plugin drops this one (and its editor) and opens that one instead.
	if (const hosting::ClapGuest* running = guestIn(rig.chain, rig.lane)) {
		body.id = running->pluginId();
	}
	body.blob.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
	REQUIRE_FALSE(body.blob.empty());
	std::vector<uint8_t> bytes;
	REQUIRE(fx::plugin::encodeBody(body, &bytes));
	REQUIRE(fx::plugin::kBodyOps.loadState(rig.storage, bytes.data(), bytes.size()));
	runBlock(rig.chain, 64);
	service(rig.chain, rig.lane);
	rig.chain.bridge()->drain();
	REQUIRE_MESSAGE(fx::plugin::statusForTest(rig.storage).active, fx::plugin::statusForTest(rig.storage).error);
	CHECK_FALSE(fx::plugin::statusForTest(rig.storage).stateRefused);
}

/// A hand on the guest's window: the pointer to (x, y) first (a plugin takes the position from its motion events), then the button.
/// THE SERVER'S OWN POINTER, for an editor that trusts only that (a JUCE one asks the server which buttons are down and drops a drag the pointer never made): XTest, loaded
/// only when `FEATHERS_MODDISPLAY_REALMOUSE` is set, so the build needs no library and a venue without it keeps the sent events.
struct RealPointer {
	int (*motion)(Display*, int, int, int, unsigned long) = nullptr;
	int (*button)(Display*, unsigned, int, unsigned long) = nullptr;
	static const RealPointer& get() {
		static const RealPointer pointer = [] {
			RealPointer p;
			if (std::getenv("FEATHERS_MODDISPLAY_REALMOUSE") != nullptr) {
				if (void* lib = dlopen("libXtst.so.6", RTLD_NOW)) {
					p.motion = reinterpret_cast<decltype(p.motion)>(dlsym(lib, "XTestFakeMotionEvent"));
					p.button = reinterpret_cast<decltype(p.button)>(dlsym(lib, "XTestFakeButtonEvent"));
				}
			}
			return p;
		}();
		return pointer;
	}
};

/// THE OUTER HOST'S TIMERS FIRE, as its loop would fire them: a plugin that runs its editor off them (a JUCE one) paints and moves values only as they do.
template <class Rig>
void fireOuterTimers(Rig& rig) {
	for (const auto& [timer, period] : std::vector<std::pair<uint32_t, uint32_t>>(rig.outer.timers)) {
		if (std::find(rig.outer.timersGone.begin(), rig.outer.timersGone.end(), timer) == rig.outer.timersGone.end()) {
			(void)rig.chain.bridge()->onOuterTimer(timer);
		}
	}
}

struct Hand {
	Display* display;
	Window window;
	/// The pointer at (x, y) of the window, as the server's own, or false when that road is not asked for or not there.
	bool realMotion(int x, int y) const {
		const RealPointer& p = RealPointer::get();
		if (p.motion == nullptr) {
			return false;
		}
		int rx = 0, ry = 0;
		Window child = 0;
		XTranslateCoordinates(display, window, DefaultRootWindow(display), 0, 0, &rx, &ry, &child);
		p.motion(display, -1, rx + x, ry + y, 0);
		XSync(display, 0);
		std::this_thread::sleep_for(std::chrono::milliseconds(40));
		return true;
	}
	bool realButton(int type) const {
		const RealPointer& p = RealPointer::get();
		if (p.button == nullptr) {
			return false;
		}
		p.button(display, 1, type == ButtonPress ? 1 : 0, 0);
		XSync(display, 0);
		std::this_thread::sleep_for(std::chrono::milliseconds(40));
		return true;
	}
	void motion(int x, int y, unsigned state) const {
		if (realMotion(x, y)) {
			return;
		}
		XEvent e {};
		e.xmotion.type = MotionNotify;
		e.xmotion.display = display;
		e.xmotion.window = window;
		e.xmotion.root = DefaultRootWindow(display);
		e.xmotion.x = x;
		e.xmotion.y = y;
		e.xmotion.state = state;
		e.xmotion.same_screen = 1;
		XSendEvent(display, window, 0, PointerMotionMask | ButtonMotionMask, &e);
		XSync(display, 0);
		std::this_thread::sleep_for(std::chrono::milliseconds(40));
	}
	void button(int type, int x, int y) const {
		if (realButton(type)) {
			return;
		}
		XEvent b {};
		b.xbutton.type = type;
		b.xbutton.display = display;
		b.xbutton.window = window;
		b.xbutton.root = DefaultRootWindow(display);
		b.xbutton.x = x;
		b.xbutton.y = y;
		b.xbutton.button = Button1;
		b.xbutton.state = type == ButtonRelease ? Button1Mask : 0u;
		b.xbutton.same_screen = 1;
		XSendEvent(display, window, 0, type == ButtonPress ? ButtonPressMask : ButtonReleaseMask, &b);
		XSync(display, 0);
		std::this_thread::sleep_for(std::chrono::milliseconds(40));
	}
	/// A press at (x, y), the pointer `along` pixels to the right, the release.
	void dragAlong(int x, int y, int along) const {
		motion(x, y, 0u);
		button(ButtonPress, x, y);
		motion(x + along, y, Button1Mask);
		button(ButtonRelease, x + along, y);
	}
	/// A press at (x, y), the pointer up `rise` pixels, the release.
	void drag(int x, int y, int rise) const {
		motion(x, y, 0u);
		button(ButtonPress, x, y);
		if (rise != 0) {
			motion(x, y - rise, Button1Mask);
		}
		button(ButtonRelease, x, y - rise);
	}
};

/// The editor's own pixels now, as the hash of a photograph of the guest's window.
/// `mask` ("x,y,w,h" in physical pixels, empty for none) is painted over before the hash: for a plugin with a LIVE display (a spectrum that moves on its own), whose two windows differ by that display and nothing else.
std::string photographHash(Window guest, const std::string& name, const std::string& mask = "") {
	const std::string file = (std::filesystem::temp_directory_path() / (name + "-" + std::to_string(::getpid()) + ".png")).string();
	char windowHex[32];
	std::snprintf(windowHex, sizeof(windowHex), "%lx", static_cast<unsigned long>(guest));
	std::this_thread::sleep_for(std::chrono::milliseconds(200));
	// BOUNDED: `import` on a window that is gone prints an error and then waits for ever, so a photograph of a closed editor must fail, not hang.
	REQUIRE(std::system((std::string("timeout 20 import -window 0x") + windowHex + " '" + file + "'").c_str()) == 0);
	if (!mask.empty()) {
		int mx = 0, my = 0, mw = 0, mh = 0;
		REQUIRE(std::sscanf(mask.c_str(), "%d,%d,%d,%d", &mx, &my, &mw, &mh) == 4);
		REQUIRE(std::system(("convert '" + file + "' -strip -fill black -draw 'rectangle " + std::to_string(mx) + "," + std::to_string(my) + " " + std::to_string(mx + mw) + "," + std::to_string(my + mh) + "' '" + file + "'").c_str()) == 0);
	}
	const std::string hash = sha256Of(file);
	if (const char* keep = std::getenv("FEATHERS_MODDISPLAY_KEEP")) {
		std::filesystem::copy_file(file, std::filesystem::path(keep) / (name + ".png"), std::filesystem::copy_options::skip_existing); // the first (scale 1) photograph of each name stays: empty the folder between runs
	}
	std::remove(file.c_str());
	return hash;
}

/// One second of a sine through a plugin opened with no host extensions at all, as the hash of what it wrote (and that it wrote something).
/// `expectSound` is false for an instrument, which writes silence until a note comes: its two renders are then equal trivially, and the real audio comparison is made elsewhere.
std::string renderHash(const std::string& path, const std::string& id, bool expectSound = true) {
	std::string error;
	std::unique_ptr<hosting::ClapGuest> guest = hosting::ClapGuest::open(path, id, {}, error);
	REQUIRE_MESSAGE(guest != nullptr, error);
	REQUIRE(guest->activate(kRate, 512));
	const std::vector<float> out = runSine(*guest, 0, 48000);
	float peak = 0.0f;
	for (const float v : out) {
		peak = std::max(peak, std::abs(v));
	}
	if (expectSound) {
		CHECK(peak > 0.01f);
	}
	const std::string file = (std::filesystem::temp_directory_path() / ("render-" + std::to_string(::getpid()) + ".raw")).string();
	std::ofstream(file, std::ios::binary).write(reinterpret_cast<const char*>(out.data()), static_cast<std::streamsize>(out.size() * sizeof(float)));
	const std::string hash = sha256Of(file);
	std::remove(file.c_str());
	return hash;
}

} // namespace

TEST_CASE("param-mod-display end to end: an outside plugin's routed dial follows a moving source while assigning, and an amount dragged the way the card applies it is read back") {
	// THE QUESTION: while the host is assigning, does a plugin's editor still get the route's live offset each block, and the new reach after the amount has been dragged?
	XClient x;
	REQUIRE_DISPLAY(x);
	// A host that embeds a JUCE plugin lives with its harmless BadAtom (a window-manager atom the display never had): an editor's own
	// property query for it is an error reply, which Xlib's default handler would turn into the death of this process.
	struct ToleratesBadAtom {
		XErrorHandler before;
		static int handle(Display*, XErrorEvent* e) { return e->error_code == BadAtom ? 0 : 1; }
		ToleratesBadAtom() : before(XSetErrorHandler(&ToleratesBadAtom::handle)) {}
		~ToleratesBadAtom() { XSetErrorHandler(before); }
	} toleratesBadAtom;
	int ran = 0;
	for (const char* letter : { "C", "D" }) {
		const std::string stem = std::string("FEATHERS_MODDISPLAY_GUEST_") + letter;
		const std::string pathVariable = stem, baseVariable = stem + "_BASE", idVariable = stem + "_ID", specVariable = stem + "_SPEC", valueVariable = stem + "_VALUE";
		OutsideGuest g {};
		g.pathVariable = pathVariable.c_str();
		g.baseVariable = baseVariable.c_str();
		g.idVariable = idVariable.c_str();
		g.specVariable = specVariable.c_str();
		const char* path = std::getenv(g.pathVariable);
		if (path == nullptr || !g.read()) {
			MESSAGE("SKIPPED ", g.pathVariable, ": set it to a plugin built with the guest side, and ", g.specVariable, " to its spec");
			continue;
		}
		++ran;
		CAPTURE(g.pathVariable);
		const uint32_t bindId = outsideParamId(g.bindParam);
		hosting::setOfferOptInDisplayForTest(true);
		rampLog().clear();
		EditorRig rig(path);
		REQUIRE_MESSAGE(fx::plugin::statusForTest(rig.storage).active, fx::plugin::statusForTest(rig.storage).error);
		loadGuestStateIfGiven(rig, stem + "_STATE", path);
		const DeviceInstanceId source = rig.chain.bridge()->addDevice(kRampDesc.traits.tag);
		REQUIRE(source != kNoInstance);
		rig.chain.bridge()->drain();
		std::mutex lock;
		optin_param_mod_display last {};
		fx::plugin::EditorWatch watch;
		watch.read = [&](uint32_t id, const optin_param_mod_display& d) {
			if (id == bindId) {
				const std::lock_guard<std::mutex> held(lock);
				last = d;
			}
		};
		fx::plugin::watchEditorForTest(rig.storage, watch);
		REQUIRE(fx::plugin::openEditor(rig.storage, 0, 1.0));
		const Window guest = guestWindowIn(x.display, rig.frame()->contentWindow());
		REQUIRE(guest != 0);
		const Hand hand { x.display, guest };
		const auto beat = [&] {
			runBlock(rig.chain, 64);
			rig.pump();
			service(rig.chain, rig.lane);
			rig.chain.bridge()->drain();
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
		};
		const auto read = [&] {
			const std::lock_guard<std::mutex> held(lock);
			return last;
		};
		const int px = static_cast<int>(g.dialX);
		const int py = static_cast<int>(g.dialY);
		for (int i = 0; i < 80; ++i) {
			beat();
		}
		std::shared_ptr<void> assign = fx::plugin::holdAssign(rig.storage);
		const int self = 0;
		std::vector<fx::plugin::AssignDrag> got;
		const auto collect = [&](size_t want) {
			for (int i = 0; i < 300 && got.size() < want; ++i) {
				beat();
				for (const fx::plugin::AssignDrag& d : fx::plugin::takeAssignDrags(rig.storage, &self)) {
					got.push_back(d);
				}
			}
			return got.size() >= want;
		};
		hand.drag(px, py, 0); // the pick
		REQUIRE(collect(2));
		const auto field = static_cast<uint32_t>(got[0].field); // the control the host bound it to
		got.clear();
		const backplane::Source from = backplane::Source::output(source, 0);
		const backplane::Destination onto = backplane::Destination::control(rig.id, field);
		rig.chain.bridge()->setRouteAmount(from, onto, 0.25f);
		for (int i = 0; i < 60; ++i) {
			beat();
		}
		// WHILE ASSIGNING THE OFFSET FOLLOWS THE SOURCE: the ramp's seven steps reach the record, block after block.
		std::set<int64_t> offsets;
		std::set<std::string> photographs;
		for (int i = 0; i < 28; ++i) {
			beat();
			const optin_param_mod_display r = read();
			CHECK((r.flags & OPTIN_PARAM_MOD_DISPLAY_ASSIGNING) != 0u);
			CHECK((r.flags & OPTIN_PARAM_MOD_DISPLAY_MODULATED) != 0u);
			offsets.insert(std::llround(r.live_offset * 1e6));
			if (i % 2 == 0) {
				photographs.insert(photographHash(guest, "moving"));
			}
		}
		MESSAGE(g.pathVariable, ": distinct live offsets while assigning ", offsets.size(), ", distinct photographs ", photographs.size());
		if (std::getenv(valueVariable.c_str()) != nullptr) {
			CHECK(offsets.size() >= 4); // a ramp of seven steps
			CHECK(photographs.size() >= 3); // and the dial is drawn at each
		}
		// THE AMOUNT DRAGGED, as the card applies it (PluginCard::takeGuestDrags): the anchor is the amount it stood at, the pointer's travel is added.
		const double reachBefore = read().reach_hi_norm;
		hand.drag(px, py, 60);
		REQUIRE(collect(3));
		CHECK(got[1].phase == OPTIN_PMD_DRAG_MOVE);
		const float amount = std::clamp(0.25f + static_cast<float>(got[1].travel), -device::kMaxAmount, device::kMaxAmount);
		rig.chain.bridge()->setRouteAmount(from, onto, amount);
		optin_param_mod_display r = read();
		for (int i = 0; i < 400 && std::abs(r.reach_hi_norm - reachBefore) < 1e-6; ++i) {
			beat();
			r = read();
		}
		MESSAGE(g.pathVariable, ": travel ", got[1].travel, ", reach ", reachBefore, " -> ", r.reach_hi_norm, " (amount ", amount, ")");
		CHECK(r.reach_hi_norm == doctest::Approx(static_cast<double>(amount)).epsilon(1e-3));
		got.clear();
		assign.reset();
		fx::plugin::closeEditor(rig.storage);
		fx::plugin::watchEditorForTest(rig.storage, {});
	}
	MESSAGE("outside plugin runs: ", ran);
}

namespace {
std::atomic<int> gProbeXErrors {0};
int countingXErrorHandler(Display*, XErrorEvent*) {
	gProbeXErrors.fetch_add(1);
	return 0;
}
} // namespace

/// A PLUGIN WHOSE gui.destroy ONLY ASKS ITS OWN WINDOW THREAD TO CLOSE (baseview under nih-plug) returns while its window, a child of the content window we gave it, still exists. A frame destroyed
/// at that moment takes the window with it from under the thread, and the thread's next request is an X error (BadDrawable/BadWindow: a Rust plugin panics on it, and the process can die). The
/// probe is that plugin in its smallest form: a thread on its own connection draws into a child window, is asked to close, and destroys the window a moment later.
TEST_CASE("closing a plugin's frame waits for a plugin whose gui.destroy only asks its window to close: the plugin's own thread sees no X error") {
	XClient x;
	REQUIRE_DISPLAY(x);
	gProbeXErrors = 0;
	const auto previous = XSetErrorHandler(countingXErrorHandler);
	for (int round = 0; round < 5; ++round) {
		std::unique_ptr<hosting::PluginFrame> frame = hosting::PluginFrame::create(0, "probe", 200, 120, 1.0);
		REQUIRE(frame != nullptr);
		frame->show();
		const Window parent = static_cast<Window>(frame->contentWindow());
		std::atomic<bool> ready {false}, close {false};
		std::thread plugin([&] {
			Display* dpy = XOpenDisplay(nullptr);
			REQUIRE(dpy != nullptr);
			const Window win = XCreateSimpleWindow(dpy, parent, 0, 0, 200, 120, 0, 0, 0x336699);
			GC gc = XCreateGC(dpy, win, 0, nullptr);
			XMapWindow(dpy, win);
			XSync(dpy, 0);
			ready = true;
			while (!close) {
				XFillRectangle(dpy, win, gc, 10, 10, 50, 50);
				XSync(dpy, 0);
				std::this_thread::sleep_for(std::chrono::milliseconds(2));
			}
			// the plugin's window thread notices the request a moment later and closes its own window
			std::this_thread::sleep_for(std::chrono::milliseconds(60));
			XDestroyWindow(dpy, win);
			XSync(dpy, 0);
			XCloseDisplay(dpy);
		});
		for (int i = 0; i < 500 && !ready; ++i) {
			std::this_thread::sleep_for(std::chrono::milliseconds(2));
		}
		REQUIRE(ready);
		close = true; // gui.destroy: asks, and returns
		frame.reset(); // the host closes its frame at once
		plugin.join();
	}
	XSetErrorHandler(previous);
	CHECK(gProbeXErrors.load() == 0);
}

TEST_CASE("param-mod-display end to end: an outside plugin's editor shows the reach and the glow, gives the pick and the drag to the host while assigning, keeps its own hand without an assign, and is the same on a host without the extension") {
	XClient x;
	REQUIRE_DISPLAY(x);
	// A host that embeds a JUCE plugin lives with its harmless BadAtom (a window-manager atom the display never had): an editor's own
	// property query for it is an error reply, which Xlib's default handler would turn into the death of this process.
	struct ToleratesBadAtom {
		XErrorHandler before;
		static int handle(Display*, XErrorEvent* e) { return e->error_code == BadAtom ? 0 : 1; }
		ToleratesBadAtom() : before(XSetErrorHandler(&ToleratesBadAtom::handle)) {}
		~ToleratesBadAtom() { XSetErrorHandler(before); }
	} toleratesBadAtom;
	int ran = 0;
	for (const char* letter : { "C", "D" }) {
		const std::string stem = std::string("FEATHERS_MODDISPLAY_GUEST_") + letter;
		const std::string pathVariable = stem, baseVariable = stem + "_BASE", idVariable = stem + "_ID", specVariable = stem + "_SPEC", valueVariable = stem + "_VALUE";
		OutsideGuest g {};
		g.pathVariable = pathVariable.c_str();
		g.baseVariable = baseVariable.c_str();
		g.idVariable = idVariable.c_str();
		g.specVariable = specVariable.c_str();
		const char* path = std::getenv(g.pathVariable);
		if (path == nullptr || !g.read()) {
			MESSAGE("SKIPPED ", g.pathVariable, ": set it to a plugin built with the guest side, and ", g.specVariable, " to its spec");
			continue;
		}
		const uint32_t bindId = outsideParamId(g.bindParam);
		const uint32_t otherId = outsideParamId(g.otherParam);
		for (const double scale : { 1.0, 1.75 }) {
			// An editor taller than the venue's display cannot be shown at 1.75: `FEATHERS_MODDISPLAY_ONE_SCALE` runs the first pass only.
			if (scale != 1.0 && std::getenv("FEATHERS_MODDISPLAY_ONE_SCALE") != nullptr) {
				continue;
			}
			CAPTURE(g.pathVariable);
			CAPTURE(scale);
			++ran;
			hosting::setOfferOptInDisplayForTest(true);
			EditorRig rig(path);
			REQUIRE_MESSAGE(fx::plugin::statusForTest(rig.storage).active, fx::plugin::statusForTest(rig.storage).error);
			loadGuestStateIfGiven(rig, stem + "_STATE", path);
			const DeviceInstanceId one = rig.chain.bridge()->addDevice(kConstDesc.traits.tag);
			REQUIRE(one != kNoInstance);
			rig.chain.bridge()->drain();
			std::mutex lock;
			std::map<uint32_t, optin_param_mod_display> seen;
			fx::plugin::EditorWatch watch;
			watch.read = [&](uint32_t id, const optin_param_mod_display& d) {
				const std::lock_guard<std::mutex> held(lock);
				seen[id] = d;
			};
			fx::plugin::watchEditorForTest(rig.storage, watch);
			REQUIRE(fx::plugin::openEditor(rig.storage, 0, scale));
			auto* hosted = const_cast<hosting::HostedPlugin*>(fx::plugin::hostedForTest(rig.storage));
			if (scale != 1.0 && hosted->guiCanResize()) {
				uint32_t w = static_cast<uint32_t>(g.width * scale + 0.5);
				uint32_t h = static_cast<uint32_t>(g.height * scale + 0.5);
				REQUIRE(hosted->guiSetSize(&w, &h));
				const_cast<hosting::PluginFrame*>(rig.frame())->setContentSize(w, h);
			}
			const Window guest = guestWindowIn(x.display, rig.frame()->contentWindow());
			REQUIRE(guest != 0);
			const Hand hand { x.display, guest };
			const auto beat = [&] {
				runBlock(rig.chain, 64); // a block, so the plugin's parameter events reach it as a host's would
				rig.pump();
				fireOuterTimers(rig);
				service(rig.chain, rig.lane);
				rig.chain.bridge()->drain();
				std::this_thread::sleep_for(std::chrono::milliseconds(5));
			};
			// WHAT THE EDITOR READ OF `id` once it satisfies `want`, beats running.
			const auto waitRead = [&](uint32_t id, const auto& want) {
				optin_param_mod_display r {};
				for (int i = 0; i < 400; ++i) {
					beat();
					const std::lock_guard<std::mutex> held(lock);
					if (const auto it = seen.find(id); it != seen.end()) {
						r = it->second;
						if (want(r)) {
							break;
						}
					}
				}
				return r;
			};
			const int px = static_cast<int>(g.dialX * scale);
			const int py = static_cast<int>(g.dialY * scale);
			const auto* params = static_cast<const clap_plugin_params*>(rig.plugin->get_extension(rig.plugin, CLAP_EXT_PARAMS));
			REQUIRE(params != nullptr);
			const auto value = [&] {
				double v = 0.0;
				REQUIRE(params->get_value(rig.plugin, bindId, &v));
				return v;
			};
			constexpr uint32_t kBoth = OPTIN_PARAM_MOD_DISPLAY_ASSIGNING | OPTIN_PARAM_MOD_DISPLAY_ASSIGNABLE;
			const int self = 0;
			std::vector<fx::plugin::AssignDrag> got;
			const auto collect = [&](size_t want) {
				for (int i = 0; i < 300 && got.size() < want; ++i) {
					beat();
					for (const fx::plugin::AssignDrag& d : fx::plugin::takeAssignDrags(rig.storage, &self)) {
						got.push_back(d);
					}
				}
				return got.size() >= want;
			};

			// AN EDITOR THAT SHOWS ITS CONTROL ONLY AFTER A CLICK (a pane picked from a row of tabs) says where, in logical pixels: the click is made once, before anything is read or photographed.
			if (const char* click = std::getenv((stem + "_PRECLICK").c_str()); click != nullptr) {
				double cx = 0.0, cy = 0.0;
				REQUIRE(std::sscanf(click, "%lf,%lf", &cx, &cy) == 2);
				hand.drag(static_cast<int>(cx * scale), static_cast<int>(cy * scale), 0);
				for (int i = 0; i < 40; ++i) {
					beat();
				}
			}

			// AT REST: a quiet record, and a photograph to compare.
			optin_param_mod_display r = waitRead(bindId, [](const optin_param_mod_display&) { return true; });
			// WHAT THE EDITOR READ, shown only when a check below fails: a dial that was never read is not the parameter the spec names.
			INFO("the parameters the editor read: ", [&] {
				const std::lock_guard<std::mutex> held(lock);
				std::string ids;
				for (const auto& entry : seen) {
					ids += std::to_string(entry.first) + " ";
				}
				return ids;
			}());
			CHECK(r.flags == 0u);
			CHECK(r.host_control == -1);
			for (int i = 0; i < 80; ++i) {
				beat(); // the editor's first paint comes after it opens: a photograph before it is black, and "the glow differs from rest" would pass on that alone
			}
			const std::string rest = photographHash(guest, "rest");

			// ASSIGNING: every dial says so, the ones nothing stands on may be picked, and the dial is drawn differently (the glow).
			std::shared_ptr<void> assign = fx::plugin::holdAssign(rig.storage);
			r = waitRead(bindId, [](const optin_param_mod_display& v) { return (v.flags & OPTIN_PARAM_MOD_DISPLAY_ASSIGNING) != 0u; });
			CHECK(r.flags == kBoth);
			CHECK(waitRead(otherId, [](const optin_param_mod_display& v) { return v.flags != 0u; }).flags == kBoth);
			for (int i = 0; i < 40; ++i) {
				beat();
			}
			const std::string glowing = photographHash(guest, "glow");
			CHECK(glowing != rest);

			// THE PICK: a press and release on the dial, no travel. The host takes it as the beginning and end of a drag, the parameter takes control 0, and
			// the plugin moves no value.
			const double before = value();
			hand.drag(px, py, 0);
			REQUIRE(collect(2));
			CHECK(got[0].phase == OPTIN_PMD_DRAG_BEGIN);
			CHECK(got[1].phase == OPTIN_PMD_DRAG_END);
			CHECK(got[0].field == kBank0 + g.control);
			fx::plugin::Binding bound;
			REQUIRE(fx::plugin::bindingOf(rig.storage, g.control, &bound));
			CHECK(bound.id == bindId);
			CHECK(fx::plugin::faceInfo(rig.storage).lastTouched == static_cast<int64_t>(bindId));
			CHECK(value() == before);
			got.clear();

			// THE REACH: a route of a quarter of the range: the editor reads it and draws a ring.
			rig.chain.bridge()->setRouteAmount(backplane::Source::output(one, 0), backplane::Destination::control(rig.id, kBank0 + g.control), 0.25f);
			r = waitRead(bindId, [](const optin_param_mod_display& v) { return (v.flags & OPTIN_PARAM_MOD_DISPLAY_MODULATED) != 0u; });
			CHECK((r.flags & (OPTIN_PARAM_MOD_DISPLAY_MAPPED | OPTIN_PARAM_MOD_DISPLAY_MODULATED)) == (OPTIN_PARAM_MOD_DISPLAY_MAPPED | OPTIN_PARAM_MOD_DISPLAY_MODULATED));
			CHECK(r.reach_hi_norm == doctest::Approx(0.25));
			CHECK(r.reach_hi == doctest::Approx(0.25 * (bound.max - bound.min)));
			if (std::getenv(valueVariable.c_str()) != nullptr) {
				// A PLUGIN THAT LETS A HOST AUTOMATE AND NOT MODULATE is modulated through its value: the record then carries the base and the live offset, which the editor's mark is
				// drawn from. (The environment names a build of the plugin made that way.)
				r = waitRead(bindId, [](const optin_param_mod_display& v) {
					return (v.value_flags & OPTIN_PARAM_MOD_DISPLAY_HAS_LIVE_OFFSET) != 0u && v.live_offset != 0.0;
				});
				CHECK(r.value_flags == (OPTIN_PARAM_MOD_DISPLAY_HAS_BASE | OPTIN_PARAM_MOD_DISPLAY_HAS_LIVE_OFFSET));
				CHECK(r.live_offset > 0.0);
				CHECK(r.live_offset <= r.reach_hi + 1e-9);
				MESSAGE(g.pathVariable, " live offset ", r.live_offset, " of reach ", r.reach_hi, ", base ", r.base);
			}
			for (int i = 0; i < 40; ++i) {
				beat();
			}
			const double routedValue = value();
			const std::string ringed = photographHash(guest, "ring");
			CHECK(ringed != glowing);

			// THE DRAG FOR THE AMOUNT, while assigning: begin, a move of the pointer 60 pixels up, end; the host's, with its travel; no value moves. The
			// travel is the rise over 600 pixels at the editor's own input scale (the plugin's drag widget's own distance for the full range).
			hand.drag(px, py, static_cast<int>(60 * scale));
			REQUIRE(collect(3));
			CHECK(got[0].phase == OPTIN_PMD_DRAG_BEGIN);
			CHECK(got[1].phase == OPTIN_PMD_DRAG_MOVE);
			CHECK(got[2].phase == OPTIN_PMD_DRAG_END);
			const double rise = 60.0 * scale;
			// A SLIDER THAT SHOWS ONLY PART OF THE PARAMETER'S RANGE (a safe mode) says its travel in the parameter's own range: the environment gives that part.
			const char* spanText = std::getenv((stem + "_SPAN").c_str());
			const double span = spanText != nullptr ? std::atof(spanText) : 1.0;
			// A plugin whose own dial drag is not 600 pixels for the full range says its distance (logical pixels) here: its host drag must move as far as its value drag.
			const char* pixelsText = std::getenv((stem + "_PIXELS").c_str());
			const double pixels = pixelsText != nullptr ? std::atof(pixelsText) : 600.0;
			const bool unscaled = std::abs(got[1].travel - span * rise / pixels) < 2e-3 * span;
			const bool scaled = std::abs(got[1].travel - span * rise / (pixels * scale)) < 2e-3 * span;
			CHECK((unscaled || scaled));
			MESSAGE(g.pathVariable, " scale ", scale, " travel ", got[1].travel, " (rise/600 ", rise / 600.0, ", rise/(600 scale) ", rise / (600.0 * scale), ")");
			got.clear();
			// A DRAG ALONG A HORIZONTAL SLIDER is the plugin's own gesture for it: the environment gives the slider's logical width and how far to go (as "dx,width"), and the
			// travel is that part of the slider's length, in the parameter's own range.
			if (const char* along = std::getenv((stem + "_HDRAG").c_str())) {
				double dx = 0.0, width = 0.0;
				REQUIRE(std::sscanf(along, "%lf,%lf", &dx, &width) == 2);
				std::this_thread::sleep_for(std::chrono::milliseconds(800)); // not a double click of the pick before it
				hand.dragAlong(px, py, static_cast<int>(dx * scale));
				(void)collect(3);
				for (const fx::plugin::AssignDrag& d : got) {
					MESSAGE(g.pathVariable, " along: phase ", static_cast<int>(d.phase), " travel ", d.travel);
				}
				REQUIRE(got.size() >= 3);
				CHECK(got[1].phase == OPTIN_PMD_DRAG_MOVE);
				const double expect = span * dx / width;
				MESSAGE(g.pathVariable, " along ", dx, " of ", width, ": travel ", got[1].travel, ", expected ", expect);
				CHECK(std::abs(got[1].travel - expect) < 0.04 * std::abs(expect) + 1e-3);
				got.clear();
			}
			// THE PLUGIN MOVED NO VALUE OF ITS OWN: what its parameter stands at is what it stood at with the route made.
			for (int i = 0; i < 40; ++i) {
				beat();
			}
			MESSAGE(g.pathVariable, " value before the route ", before, ", with it ", routedValue, ", after the host's drag ", value());
			CHECK(value() == routedValue);
			got.clear();

			// WITHOUT AN ASSIGN (Alt held takes it away in the card, and the same here): the same drag is the plugin's own. Its value moves, the host hears no drag.
			assign.reset();
			r = waitRead(bindId, [](const optin_param_mod_display& v) { return (v.flags & OPTIN_PARAM_MOD_DISPLAY_ASSIGNING) == 0u; });
			CHECK((r.flags & OPTIN_PARAM_MOD_DISPLAY_ASSIGNING) == 0u);
			hand.drag(px, py, static_cast<int>(60 * scale));
			for (int i = 0; i < 200 && value() == before; ++i) {
				beat();
			}
			CHECK(value() != before);
			CHECK(fx::plugin::takeAssignDrags(rig.storage, &self).empty());
			fx::plugin::closeEditor(rig.storage);
			fx::plugin::watchEditorForTest(rig.storage, {});
		}

		// A HOST WITHOUT THE EXTENSION: the editor reads nothing, the hand is the plugin's own, and the editor draws what a build without the guest side draws;
		// the audio is bit for bit the other build's.
		hosting::setOfferOptInDisplayForTest(false);
		{
			EditorRig rig(path);
			REQUIRE_MESSAGE(fx::plugin::statusForTest(rig.storage).active, fx::plugin::statusForTest(rig.storage).error);
			loadGuestStateIfGiven(rig, stem + "_STATE", path);
			std::atomic<int> reads { 0 };
			fx::plugin::EditorWatch watch;
			watch.read = [&](uint32_t, const optin_param_mod_display&) { ++reads; };
			fx::plugin::watchEditorForTest(rig.storage, watch);
			REQUIRE(fx::plugin::openEditor(rig.storage, 0, 1.0));
			const Window guest = guestWindowIn(x.display, rig.frame()->contentWindow());
			REQUIRE(guest != 0);
			std::shared_ptr<void> assign = fx::plugin::holdAssign(rig.storage); // an assign the editor must not be able to see
			// THE PANE the editor shows only after a click (`<stem>_PRECLICK`, logical pixels) is picked here too, in this editor and in the other build's below.
			double clickX = -1.0, clickY = -1.0;
			if (const char* click = std::getenv((stem + "_PRECLICK").c_str()); click != nullptr) {
				REQUIRE(std::sscanf(click, "%lf,%lf", &clickX, &clickY) == 2);
				Hand { x.display, guest }.drag(static_cast<int>(clickX), static_cast<int>(clickY), 0);
			}
			for (int i = 0; i < 60; ++i) {
				runBlock(rig.chain, 64);
				rig.pump();
				fireOuterTimers(rig);
				service(rig.chain, rig.lane);
				std::this_thread::sleep_for(std::chrono::milliseconds(5));
			}
			CHECK(reads == 0);
			// A LIVE DISPLAY (a spectrum that moves on its own) differs between two windows whatever the build: `<stem>_MASK` ("x,y,w,h", logical pixels) says where, and both photographs are masked.
			std::string mask;
			if (const char* m = std::getenv((stem + "_MASK").c_str())) {
				int mx = 0, my = 0, mw = 0, mh = 0;
				REQUIRE(std::sscanf(m, "%d,%d,%d,%d", &mx, &my, &mw, &mh) == 4);
				mask = std::to_string(static_cast<int>(mx)) + "," + std::to_string(static_cast<int>(my)) + "," + std::to_string(static_cast<int>(mw)) + "," + std::to_string(static_cast<int>(mh));
			}
			const std::string plain = photographHash(guest, std::string("plain-") + g.bindParam, mask);
			const auto* params = static_cast<const clap_plugin_params*>(rig.plugin->get_extension(rig.plugin, CLAP_EXT_PARAMS));
			REQUIRE(params != nullptr);
			double before = 0.0;
			REQUIRE(params->get_value(rig.plugin, bindId, &before));
			Hand { x.display, guest }.drag(static_cast<int>(g.dialX), static_cast<int>(g.dialY), 60);
			double after = before;
			for (int i = 0; i < 200 && after == before; ++i) {
				runBlock(rig.chain, 64);
				rig.pump();
				fireOuterTimers(rig);
				service(rig.chain, rig.lane);
				std::this_thread::sleep_for(std::chrono::milliseconds(5));
				REQUIRE(params->get_value(rig.plugin, bindId, &after));
			}
			CHECK(after != before); // the hand is the plugin's even though an assign is held
			fx::plugin::closeEditor(rig.storage);
			fx::plugin::watchEditorForTest(rig.storage, {});
			assign.reset();
			if (const char* base = std::getenv(g.baseVariable)) {
				EditorRig other(base);
				REQUIRE_MESSAGE(fx::plugin::statusForTest(other.storage).active, fx::plugin::statusForTest(other.storage).error);
				loadGuestStateIfGiven(other, stem + "_STATE", base); // the same state in the build without the guest side, so the two are compared in the same page
				REQUIRE(fx::plugin::openEditor(other.storage, 0, 1.0));
				const Window w2 = guestWindowIn(x.display, other.frame()->contentWindow());
				REQUIRE(w2 != 0);
				if (clickX >= 0.0) {
					Hand { x.display, w2 }.drag(static_cast<int>(clickX), static_cast<int>(clickY), 0);
				}
				for (int i = 0; i < 60; ++i) {
					runBlock(other.chain, 64);
					other.pump();
					fireOuterTimers(other);
					service(other.chain, other.lane);
					std::this_thread::sleep_for(std::chrono::milliseconds(5));
				}
				CHECK(photographHash(w2, std::string("base-") + g.bindParam, mask) == plain);
				fx::plugin::closeEditor(other.storage);
			}
			else {
				MESSAGE("no ", g.baseVariable, ": the editor was not compared with a build without the guest side");
			}
		}
		if (const char* id = std::getenv(g.idVariable); id != nullptr && std::getenv(g.baseVariable) != nullptr) {
			// PLATFORM-NEUTRAL: two renders compared with each other on one machine, not a golden value.
			const bool expectSound = std::getenv((stem + "_SILENT").c_str()) == nullptr;
			CHECK(renderHash(path, id, expectSound) == renderHash(std::getenv(g.baseVariable), id, expectSound));
		}
		hosting::setOfferOptInDisplayForTest(true);
	}
	MESSAGE("outside plugin runs: ", ran);
}

#endif // __linux__

TEST_CASE("a plugin that writes nothing gives silence, not the last block it wrote") {
	// THE HOST OWNS THE OUTPUT BUFFER'S CONTENTS: the probe writes the first block and then stops writing (as an instrument with no note, or an effect that went quiet, may),
	// and the host must answer zeros for the blocks it did not write, not replay the first.
	hosting::Module module;
	std::string error;
	REQUIRE_MESSAGE(module.open(kProbePath, error), error);
	const auto write = reinterpret_cast<void (*)(uint32_t)>(module.symbol("feathers_probe_write_output"));
	REQUIRE(write != nullptr);
	std::unique_ptr<hosting::ClapGuest> guest = hosting::ClapGuest::open(kProbePath, {}, {}, error);
	REQUIRE_MESSAGE(guest != nullptr, error);
	REQUIRE(guest->activate(kRate, 256));
	std::array<float, 64> l {};
	std::array<float, 64> r {};
	l.fill(0.5f);
	r.fill(-0.25f);
	REQUIRE(guest->processStereo(l.data(), r.data(), static_cast<int>(l.size())));
	CHECK(l[10] != 0.0f); // the first block was written
	write(0);
	l.fill(0.5f);
	r.fill(-0.25f);
	REQUIRE(guest->processStereo(l.data(), r.data(), static_cast<int>(l.size())));
	for (size_t i = 0; i < l.size(); ++i) {
		CAPTURE(i);
		CHECK(l[i] == 0.0f);
		CHECK(r[i] == 0.0f);
	}
	write(1); // and the probe is a probe again for whatever runs after
}

// **A LOAD OF A STATE SAVED WHILE A ROUTE WAS MOVING A VALUE-ROAD PARAMETER.** The plugin's own state holds the route's value at the instant of the save (the device does not take the audio thread out to write the base back first: a host saves
// often and unprompted). What makes that harmless is that nothing hears it: the row's base is the stored one, and the first pieces send base plus the route's offset, which is what the plugin then plays. This pins both halves.
TEST_CASE("a state saved while a route held a value-road parameter off its base loads with the stored base, and the plugin plays base plus the route from its first pieces, whatever its own state held") {
	hosting::Module module;
	std::string error;
	REQUIRE_MESSAGE(module.open(kProbePath, error), error);
	const auto stateMode = reinterpret_cast<void (*)(uint32_t)>(module.symbol("feathers_probe_state_mode"));
	REQUIRE(stateMode != nullptr);
	struct Reset {
		void (*mode)(uint32_t);
		~Reset() { mode(0); }
	} reset { stateMode };
	stateMode(1); // the gain is part of the plugin's state, taken at once on load
	std::vector<uint8_t> body;
	DeviceInstanceId id = kNoInstance;
	{
		ValueRig rig(0.5f, 0.0);
		for (int i = 0; i < 8; ++i) {
			rig.piece();
		}
		REQUIRE(rig.said().gain != 0.5); // a route is holding it off its base (0.25 of 0..2 = 0.5)
		id = rig.id;
		body = saveChain(rig.chain);
	}
	rack::InnerChain fresh { rack::kRackAxes };
	fresh.prepare(kRate, 4096);
	fresh.adopt(kPluginCatalogue);
	REQUIRE(fresh.loadState(body.data(), body.size()));
	const size_t lane = fresh.engine().deviceAtPosition(1);
	const clap_plugin* plugin = rawIn(fresh, lane);
	CHECK(reportOf(plugin).gain != 0.5);                           // its own state held the route's value at the save...
	CHECK(fresh.bridge()->fieldAt(id, kBank0) == 0.25f);           // ...and the row holds the stored base
	// (a fresh probe starts its gain as modulatable; the live rig declared it automatable-only, so the route reaches it by value)
	probeOf(plugin)->reuseGain(plugin, probe::kGainParamId, "Gain", 0.0, 2.0, 0.5, kOnlyAutomatable);
	service(fresh, lane);
	fresh.bridge()->drain();
	bool followed = false;
	for (int i = 0; i < 8; ++i) {
		const float carried = rampLog().empty() ? 0.0f : rampLog().back();
		runBlock(fresh, 64);
		service(fresh, lane);
		fresh.bridge()->drain();
		const double gain = reportOf(plugin).gain;
		CHECK(std::abs(gain - 0.5) <= 1.0 + 1e-9); // within the route's reach of the base
		followed = followed || gain == doctest::Approx(ValueRig::summed(0.25f, 0.5f, carried)).epsilon(1e-6);
	}
	CHECK(followed);
	CHECK(fresh.bridge()->fieldAt(id, kBank0) == 0.25f);
}

// THE VALUE ROAD'S SAVE: a plugin that keeps its gain in its state holds the MODULATED value when the patch is saved (the device sends it base plus offset). What the patch must come back with is the
// BASE: the loaded plugin is given the base over what its state said, and the base the row holds is the stored one, never the state's.
TEST_CASE("a modulated value-road parameter saved in the plugin's own state comes back with the base as its base, whatever value its state held") {
	hosting::Module module;
	std::string error;
	REQUIRE_MESSAGE(module.open(kProbePath, error), error);
	const auto stateMode = reinterpret_cast<void (*)(uint32_t)>(module.symbol("feathers_probe_state_mode"));
	REQUIRE(stateMode != nullptr);
	struct Reset {
		void (*mode)(uint32_t);
		~Reset() { mode(0); }
	} reset { stateMode };
	stateMode(1); // the gain is part of the plugin's state, taken at once on load
	std::vector<uint8_t> body;
	DeviceInstanceId id = kNoInstance;
	{
		ValueRig rig(0.5f, 0.0);
		for (int i = 0; i < 8; ++i) {
			rig.piece();
		}
		REQUIRE(rig.said().gain != 0.5); // the plugin holds the modulated value, and will save it
		id = rig.id;
		body = saveChain(rig.chain);
	}
	rack::InnerChain fresh { rack::kRackAxes };
	fresh.prepare(kRate, 4096);
	fresh.adopt(kPluginCatalogue);
	REQUIRE(fresh.loadState(body.data(), body.size()));
	REQUIRE(fresh.engine().chainLength(0) == 2); // the modulation source, then the plugin
	const size_t lane = fresh.engine().deviceAtPosition(1);
	const clap_plugin* plugin = rawIn(fresh, lane);
	// ITS OWN STATE GAVE IT THE MODULATED GAIN: not the base 0.5 (= 0.25 of 0..2)...
	CHECK(reportOf(plugin).gain != 0.5);
	for (int i = 0; i < 8; ++i) {
		runBlock(fresh, 64);
		service(fresh, lane);
		fresh.bridge()->drain();
	}
	// ...and the row's base is still the stored 0.25, not what the state said.
	CHECK(fresh.bridge()->fieldAt(id, kBank0) == 0.25f);
}


#if defined(FEATHERS_VST3_PROBE_PATH)
// THE SAME ROAD OVER A SECOND FORMAT: the Plugin device hosting a VST3 plugin (the SDK-built probe, whose state holds its gain). A VST3 parameter has no offset, so a routed control is a
// value road, and the plugin's own state holds the MODULATED value when the patch is saved; what must come back is the BASE.
namespace {
constexpr uint32_t kVst3Gain = 10;
// A VST3 FILE THAT DOES NOT LOAD says why before the case goes on to fail for want of it.
void requireVst3Loads(const char* path) {
	std::string err;
	REQUIRE_MESSAGE(hosting::Vst3Library::load(path, &err) != nullptr, "the VST3 file at ", path, " did not load: ", err);
}
struct Vst3ValueRig {
	rack::InnerChain chain { rack::kRackAxes };
	size_t lane = 0;
	DeviceInstanceId id = kNoInstance;
	DeviceInstanceId ramp = kNoInstance;
	void* storage = nullptr;
	float base0 = 0.0f;
	uint32_t beats = 0;
	Vst3ValueRig() {
		requireVst3Loads(FEATHERS_VST3_PROBE_PATH);
		setGuestPath(FEATHERS_VST3_PROBE_PATH);
		rampLog().clear();
		chain.prepare(kRate, 4096);
		chain.adopt(kPluginCatalogue);
		lane = seatPlugin(chain);
		id = idIn(chain, lane);
		ramp = chain.bridge()->addDevice(kRampDesc.traits.tag);
		REQUIRE(ramp != kNoInstance);
		chain.bridge()->drain();
		storage = storageIn(chain, lane);
		REQUIRE(fx::plugin::hostedForTest(storage) != nullptr);
		REQUIRE(fx::plugin::hostedForTest(storage)->format() == "vst3");
		REQUIRE(fx::plugin::acquireControl(storage, kVst3Gain) == 0);
		runBlock(chain);
		beat();
		runBlock(chain);
		base0 = chain.bridge()->fieldAt(id, kBank0);
	}
	void beat() {
		++beats; // not the same function as ValueRig::beat (the optimiser folds identical ones, and GCC 13 then warns of an out-of-bounds read through the folded one)
		service(chain, lane);
		chain.bridge()->drain();
	}
	void route(float amount) {
		chain.bridge()->setRouteAmount(backplane::Source::output(ramp, 0), backplane::Destination::control(id, kBank0), amount);
		chain.bridge()->drain();
	}
	void piece() {
		runBlock(chain, 64);
		beat();
	}
};
struct RestoreGuestPath {
	~RestoreGuestPath() { setGuestPath(kProbePath); }
};
} // namespace

TEST_CASE("a VST3 plugin in the Plugin device: a modulated value-road parameter saved in the plugin's own state comes back with the stored base as its base") {
	const RestoreGuestPath restore;
	std::vector<uint8_t> modulated;
	std::vector<uint8_t> plain;
	DeviceInstanceId id = kNoInstance;
	float base0 = 0.0f;
	{
		Vst3ValueRig rig;
		id = rig.id;
		base0 = rig.base0;
		rig.route(0.0f);
		for (int i = 0; i < 4; ++i) {
			rig.piece();
		}
		plain = saveChain(rig.chain);
		rig.route(0.5f);
		for (int i = 0; i < 8; ++i) {
			rig.piece();
		}
		double held = 0.0;
		REQUIRE(const_cast<hosting::HostedPlugin*>(fx::plugin::hostedForTest(rig.storage))->paramValue(kVst3Gain, &held));
		REQUIRE(held != doctest::Approx(static_cast<double>(base0)).epsilon(1e-6)); // the plugin holds the modulated value...
		CHECK(rig.chain.bridge()->fieldAt(rig.id, kBank0) == base0);                // ...and the device's base is the base
		modulated = saveChain(rig.chain);
	}
	REQUIRE(modulated != plain); // the blob carried the modulated value, so what follows is not vacuous
	rack::InnerChain fresh { rack::kRackAxes };
	fresh.prepare(kRate, 4096);
	fresh.adopt(kPluginCatalogue);
	setGuestPath(FEATHERS_VST3_PROBE_PATH);
	REQUIRE(fresh.loadState(modulated.data(), modulated.size()));
	const size_t lane = fresh.engine().deviceAtPosition(1);
	REQUIRE(fx::plugin::hostedForTest(storageIn(fresh, lane)) != nullptr);
	CHECK(fx::plugin::hostedForTest(storageIn(fresh, lane))->format() == "vst3");
	for (int i = 0; i < 8; ++i) {
		runBlock(fresh, 64);
		service(fresh, lane);
		fresh.bridge()->drain();
	}
	CHECK(fresh.bridge()->fieldAt(id, kBank0) == base0);
}

TEST_CASE("a VST3 plugin's own editor moved while a source is armed: one route of the displacement, and the knob goes back (the same wiggle over the second format)") {
	const RestoreGuestPath restore;
	std::string err;
	const auto lib = hosting::Vst3Library::load(FEATHERS_VST3_PROBE_PATH, &err);
	REQUIRE_MESSAGE(lib != nullptr, err);
	using EditFn = bool (*)(unsigned, double);
	const auto edit = reinterpret_cast<EditFn>(lib->symbol("vst3_probe_edit"));
	REQUIRE(edit != nullptr);
	WiggleRig rig(FEATHERS_VST3_PROBE_PATH);
	REQUIRE(fx::plugin::hostedForTest(rig.device.storage()) != nullptr);
	CHECK(fx::plugin::hostedForTest(rig.device.storage())->format() == "vst3");
	const double before = fx::plugin::paramValueOf(rig.device.storage(), kVst3Gain);
	REQUIRE(before == doctest::Approx(0.5));
	rig.arm();
	REQUIRE(edit(kVst3Gain, 0.9)); // the editor's own gesture: begin, the value, end
	beatOf(rig.device);
	beatOf(rig.device);
	CHECK(rig.host.routes.empty()); // still assigning
	rig.host.state.source = 0;
	beatOf(rig.device);
	REQUIRE(rig.host.routes.size() == 1);
	CHECK(rig.host.routes[0].source == 5);
	CHECK(rig.host.routes[0].depth == doctest::Approx(0.4f).epsilon(1e-5));
	beatOf(rig.device);
	beatOf(rig.device);
	CHECK(fx::plugin::paramValueOf(rig.device.storage(), kVst3Gain) == doctest::Approx(before).epsilon(1e-6));
}

TEST_CASE("opt-in over VST3 through the Plugin device: a plugin reads, from the host's table, the record of a routed value-road parameter: mapped, modulated, its base and the modulation on it") {
	const RestoreGuestPath restore;
	std::string err;
	const auto lib = hosting::Vst3Library::load(FEATHERS_VST3_PROBE_PATH, &err);
	REQUIRE_MESSAGE(lib != nullptr, err);
	using GetFn = int (*)(int, uint32_t, uint32_t, optin_param_mod_display*);
	using ResetFn = void (*)();
	reinterpret_cast<ResetFn>(lib->symbol("vst3_probe_optin_reset"))();
	const auto get = reinterpret_cast<GetFn>(lib->symbol("vst3_probe_optin_get"));
	REQUIRE(get != nullptr);
	{
		Vst3ValueRig rig; // (the fixture asked the context in initialize: the table is the device's own)
		optin_param_mod_display before {};
		REQUIRE(get(0, kVst3Gain, sizeof(before), &before) == 1);
		CHECK(before.flags == 0); // nothing routes to it yet
		rig.route(0.5f);
		for (int i = 0; i < 8; ++i) {
			rig.piece();
		}
		double held = 0.0;
		REQUIRE(const_cast<hosting::HostedPlugin*>(fx::plugin::hostedForTest(rig.storage))->paramValue(kVst3Gain, &held));
		optin_param_mod_display rec {};
		REQUIRE(get(1, kVst3Gain, sizeof(rec), &rec) == 1); // through the controller's context: the same table
		CHECK((rec.flags & OPTIN_PARAM_MOD_DISPLAY_MAPPED) != 0u);
		CHECK((rec.flags & OPTIN_PARAM_MOD_DISPLAY_MODULATED) != 0u);
		CHECK((rec.value_flags & OPTIN_PARAM_MOD_DISPLAY_HAS_BASE) != 0u);
		CHECK((rec.value_flags & OPTIN_PARAM_MOD_DISPLAY_HAS_LIVE_OFFSET) != 0u);
		CHECK(rec.base == doctest::Approx(static_cast<double>(rig.base0)).epsilon(1e-6)); // the device's base, not the modulated value the plugin holds
		CHECK(rec.base + rec.live_offset == doctest::Approx(held).epsilon(1e-3));        // base plus the modulation on it is what the plugin was given
		CHECK(rec.reach_hi_norm - rec.reach_lo_norm > 0.0);
		CHECK(rec.host_control == -1);
	}
	reinterpret_cast<ResetFn>(lib->symbol("vst3_probe_optin_reset"))();
}

TEST_CASE("a pick of a scanned plugin makes a body that names the plugin's own format") {
	for (const char* format : {"clap", "vst3"}) {
		hosting::PluginInfo info;
		info.format = format;
		info.id = "some.plugin.id";
		info.path = "/somewhere/plugin";
		const std::vector<uint8_t> bytes = feathers::ui::pluginBodyFor(info);
		fx::plugin::Body body;
		REQUIRE(fx::plugin::parseBody(bytes.data(), bytes.size(), &body));
		CHECK(body.format == format);
		CHECK(body.id == "some.plugin.id");
	}
}

TEST_CASE("a body naming a VST3 plugin loads it from the file the scan found, by format and id, and the same id under another format is missing") {
	requireVst3Loads(FEATHERS_VST3_PROBE_PATH);
	ScanOnly scanOnly;
	Desk desk;
	const std::filesystem::path bundle = desk.search() / "vst3_probe.vst3"; // a bundle's binary is named for the bundle
	std::filesystem::copy(FEATHERS_VST3_PROBE_PATH, bundle, std::filesystem::copy_options::recursive);
	Directory d(desk, { desk.search() });
	d.directory->scan();
	const auto all = d.directory->everything();
	REQUIRE(all.size() == 1);
	REQUIRE(all[0].format == "vst3");
	hosting::setPluginDirectoryForTest(d.directory.get());
	const auto bodyOf = [&](const char* format, const std::string& id) {
		fx::plugin::Body body;
		body.format = format;
		body.id = id;
		body.path = "/nowhere/at/all.vst3"; // the saved path is a hint, never opened
		std::vector<uint8_t> bytes;
		REQUIRE(fx::plugin::encodeBody(body, &bytes));
		return bytes;
	};
	{
		DeviceBox device;
		REQUIRE(device.load(bodyOf("vst3", all[0].id)));
		REQUIRE(device.status().active);
		const hosting::HostedPlugin* hosted = fx::plugin::hostedForTest(device.storage());
		REQUIRE(hosted != nullptr);
		CHECK(hosted->format() == "vst3");
		CHECK(hosted->pluginId() == all[0].id);
		CHECK(hosted->path() == bundle.string());
	}
	{
		DeviceBox device; // the right id under the wrong format is no plugin the scan found
		REQUIRE(device.load(bodyOf("clap", all[0].id)));
		CHECK(device.status().missing);
		CHECK(fx::plugin::hostedForTest(device.storage()) == nullptr);
	}
	{
		DeviceBox device; // and a format this build does not host is said so
		REQUIRE(device.load(bodyOf("au", all[0].id)));
		CHECK(fx::plugin::hostedForTest(device.storage()) == nullptr);
	}
}

#if defined(__linux__) // X11 and fork: the VST3 editor cases and the plain frame's error cases are the Linux window's
// THE EDITOR OVER A SECOND FORMAT, in the Plugin device's own frame on a real X window (headless: venue-xvfb): the view is attached to the frame's content window with the frame's run loop riding the outer host's
// descriptors and timers, a resize the plugin asks for moves the frame, and closing gives everything back.
namespace {
struct Vst3ViewReport {
	uint32_t created, attached, removed, frameSet, frameCleared, onSizeCalls, checkCalls, scaleCalls, timerTicks, fdEvents;
	uint64_t parent;
	int32_t typeX11, runLoopFound, w, h;
	double scale;
};
template <class F>
F vst3Hook(const char* name) {
	std::string err;
	const auto lib = hosting::Vst3Library::load(FEATHERS_VST3_PROBE_PATH, &err);
	REQUIRE_MESSAGE(lib != nullptr, err);
	void* sym = lib->symbol(name);
	REQUIRE(sym != nullptr);
	return reinterpret_cast<F>(sym);
}
Vst3ViewReport vst3ViewReport() {
	Vst3ViewReport r {};
	vst3Hook<void (*)(Vst3ViewReport*)>("vst3_probe_view_report")(&r);
	return r;
}
} // namespace

TEST_CASE("a VST3 editor opens in the Plugin device's frame on a real window, its run loop rides the outer host, a resize it asks for moves the frame, and closing gives all back") {
	XClient x;
	REQUIRE_DISPLAY(x);
	const RestoreGuestPath restore;
	vst3Hook<void (*)()>("vst3_probe_view_reset")();
	setGuestPath(FEATHERS_VST3_PROBE_PATH);
	OuterRoads outer;
	rack::InnerChain chain { rack::kRackAxes };
	chain.prepare(kRate, 4096);
	chain.adopt(kPluginCatalogue);
	chain.bridge()->setOuterTimerHooks(outer.hooks());
	const size_t lane = seatPlugin(chain);
	void* storage = storageIn(chain, lane);
	REQUIRE(fx::plugin::hostedForTest(storage) != nullptr);
	const auto serve = [&] {
		for (const auto& fdFlags : std::vector<std::pair<int, uint32_t>>(outer.fds)) {
			(void)chain.bridge()->onOuterFd(fdFlags.first, fdFlags.second);
		}
	};
	const size_t fdsBefore = outer.fds.size();
#if defined(__linux__)
	const uint64_t xErrorsBefore = hosting::plainFrameXErrorsSeen();
#endif
	REQUIRE(fx::plugin::openEditor(storage, 0, 1.0));
	const hosting::PluginFrame* frame = fx::plugin::frameForTest(storage);
	REQUIRE(frame != nullptr);
	Vst3ViewReport r = vst3ViewReport();
	CHECK(r.attached == 1);
	CHECK(r.typeX11 == 1);
	CHECK(r.parent == static_cast<uint64_t>(frame->contentWindow())); // the view is inside the frame's content window
	CHECK(r.frameSet == 1);
	CHECK(r.runLoopFound == 1);
	CHECK(frame->contentRect().width == 320); // the plugin's own size
	CHECK(frame->contentRect().height == 200);
	CHECK(outer.fds.size() > fdsBefore); // the plugin's descriptor is watched by the outer host
	// THE OUTER HOST'S LOOP CALLS BACK: the plugin's descriptor, once it has something to say, and its timer
	CHECK(vst3Hook<int (*)()>("vst3_probe_view_poke")() == 1);
	serve();
	CHECK(vst3ViewReport().fdEvents == 1);
	for (const auto& [outerId, period] : std::vector<std::pair<uint32_t, uint32_t>>(outer.timers)) {
		(void)period;
		(void)chain.bridge()->onOuterTimer(outerId);
	}
	CHECK(vst3ViewReport().timerTicks >= 1);
	// A SIZE THE PLUGIN ASKS FOR MOVES THE FRAME
	CHECK(vst3Hook<int (*)(int, int)>("vst3_probe_view_resize")(500, 300) == 0); // kResultTrue
	CHECK(vst3ViewReport().w == 500);
	CHECK(frame->contentRect().width == 500);
	CHECK(frame->contentRect().height == 300);
	// CLOSED: the view is removed with its frame cleared, and the outer host's descriptors and timers are given back
	const auto fdsOpen = outer.fds;
	fx::plugin::closeEditor(storage);
	r = vst3ViewReport();
	CHECK(r.removed == 1);
	CHECK(r.frameCleared == 1);
	CHECK(outer.fdsGone.size() >= 2); // the frame's own and the plugin's
	CHECK(fx::plugin::frameForTest(storage) == nullptr);
	(void)fdsOpen;
#if defined(__linux__)
	CHECK(hosting::plainFrameXErrorsSeen() == xErrorsBefore); // the tolerant handler hides what used to die: this case stays strict by reading its count
#endif
}

// **A VIEW THAT SIZES ITS WINDOW AT ATTACH IS TOLD THE SIZE THE FRAME HOLDS** (Surge XT's editor at a scale above 1: its own window stayed at the unscaled size in the corner of the frame's child, the rest of it never painted). The fixture
// view reports its size at the scale it was given and only takes a size from onSize, as such a view does. Opened at 1.5 the frame holds 480 x 300 and the view must have been told exactly that.
TEST_CASE("a VST3 editor opened at a scale above 1 is told the size it reports, so its window fills the frame's content") {
	XClient x;
	REQUIRE_DISPLAY(x);
	const RestoreGuestPath restore;
	vst3Hook<void (*)()>("vst3_probe_view_reset")();
	setGuestPath(FEATHERS_VST3_PROBE_PATH);
	OuterRoads outer;
	rack::InnerChain chain { rack::kRackAxes };
	chain.prepare(kRate, 4096);
	chain.adopt(kPluginCatalogue);
	chain.bridge()->setOuterTimerHooks(outer.hooks());
	const size_t lane = seatPlugin(chain);
	void* storage = storageIn(chain, lane);
	REQUIRE(fx::plugin::hostedForTest(storage) != nullptr);
	REQUIRE(fx::plugin::openEditor(storage, 0, 1.5));
	const hosting::PluginFrame* frame = fx::plugin::frameForTest(storage);
	REQUIRE(frame != nullptr);
	CHECK(frame->contentRect().width == 480); // the plugin's own size at that scale
	CHECK(frame->contentRect().height == 300);
	const Vst3ViewReport r = vst3ViewReport();
	CHECK(r.scaleCalls == 1); // Linux: the platform has no way for the plugin to learn the scale, so it is told (macOS is not: see Vst3Guest)
	CHECK(r.onSizeCalls == 2); // the attach's own, and the one the device sends once the frame has reached the plugin's size (Vst3Guest::guiFrameSized)
	CHECK(r.w == 480); // what the view was last told: the size it reported, which is the frame's
	CHECK(r.h == 300);
	fx::plugin::closeEditor(storage);
}

// A REAL PLUGIN'S EDITOR (named by FEATHERS_VST3_REAL_EDITOR: the path of a .vst3 bundle; nothing is run without it): opened in the Plugin device's frame on the headless display, driven by the outer host's loop for a
// while, and closed. What it proves is that a plugin that is not ours-by-fixture attaches into the frame, paints into it and lets go; the sizes and the pixels are the plugin's own and are read, not asserted.
TEST_CASE("a real VST3 plugin's editor attaches in the Plugin device's frame, paints, and closes cleanly (FEATHERS_VST3_REAL_EDITOR)") {
	const char* path = std::getenv("FEATHERS_VST3_REAL_EDITOR");
	if (path == nullptr || *path == '\0') {
		MESSAGE("FEATHERS_VST3_REAL_EDITOR is not set: no real plugin was opened");
		return;
	}
	XClient x;
	REQUIRE_DISPLAY(x);
	const RestoreGuestPath restore;
	// A HOST'S X ERROR HANDLER: the default one ends the process at the first failed request, and a plugin's toolkit may make one that a window manager's atoms would have made succeed (this venue has no
	// window manager). The errors are collected and told, not fatal, as a DAW's own handler leaves them.
	static std::vector<std::string> xErrors;
	xErrors.clear();
	const auto previousHandler = XSetErrorHandler([](Display*, XErrorEvent* e) -> int {
		xErrors.push_back("request " + std::to_string(e->request_code) + "." + std::to_string(e->minor_code) + " error " + std::to_string(e->error_code) + " resource " + std::to_string(e->resourceid));
		return 0;
	});
	struct RestoreHandler {
		int (*previous)(Display*, XErrorEvent*);
		~RestoreHandler() { XSetErrorHandler(previous); }
	} restoreHandler { previousHandler };
	setGuestPath(path);
	OuterRoads outer;
	rack::InnerChain chain { rack::kRackAxes };
	chain.prepare(kRate, 4096);
	chain.adopt(kPluginCatalogue);
	chain.bridge()->setOuterTimerHooks(outer.hooks());
	const size_t lane = seatPlugin(chain);
	void* storage = storageIn(chain, lane);
	const hosting::HostedPlugin* hosted = fx::plugin::hostedForTest(storage);
	REQUIRE(hosted != nullptr);
	CHECK(hosted->format() == "vst3");
	REQUIRE(fx::plugin::openEditor(storage, 0, 1.0));
	const hosting::PluginFrame* frame = fx::plugin::frameForTest(storage);
	REQUIRE(frame != nullptr);
	const auto rect = frame->contentRect();
	MESSAGE("editor size " << rect.width << " x " << rect.height << ", outer descriptors " << outer.fds.size() << ", outer timers " << outer.timers.size());
	CHECK(rect.width > 0);
	CHECK(rect.height > 0);
	// the outer host's loop, for about a second: descriptors the plugin lent and its timers
	std::set<uint32_t> distinctPixels;
	for (int round = 0; round < 100; ++round) {
		for (const auto& fdFlags : std::vector<std::pair<int, uint32_t>>(outer.fds)) {
			(void)chain.bridge()->onOuterFd(fdFlags.first, fdFlags.second);
		}
		for (const auto& [outerId, period] : std::vector<std::pair<uint32_t, uint32_t>>(outer.timers)) {
			(void)period;
			(void)chain.bridge()->onOuterTimer(outerId);
		}
		for (int k = 0; k < 8; ++k) {
			uint32_t rgb = 0;
			if (frame->pixelAt(rect.x + (rect.width * (k + 1)) / 9, rect.y + rect.height / 2, &rgb)) {
				distinctPixels.insert(rgb);
			}
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
	}
	MESSAGE("distinct pixels along the middle line: " << distinctPixels.size());
	for (const std::string& e : xErrors) {
		MESSAGE("X error while the editor was open: " << e);
	}
	CHECK(!distinctPixels.empty());
	fx::plugin::closeEditor(storage);
	CHECK(fx::plugin::frameForTest(storage) == nullptr);
	// and it opens again, as a new window
	REQUIRE(fx::plugin::openEditor(storage, 0, 1.0));
	fx::plugin::closeEditor(storage);
}

// **WHO ANSWERS AN X ERROR WHILE A PLAIN FRAME STANDS** (plugin_frame.cpp). A guest editor's toolkit makes requests on connections of its own and the server may refuse one; Xlib reports it through the process's single
// handler, whose default EXITS. Each case runs in a CHILD PROCESS (the error ends the one it happens in), and the fixture view's hook is the toolkit's bad request.
namespace {
int inChild(const std::function<int()>& body) {
	std::fflush(nullptr);
	const pid_t pid = fork();
	if (pid == 0) {
		XSetErrorHandler(nullptr); // the child starts from Xlib's default whatever the parent's earlier cases left standing
		_exit(body());
	}
	int status = 0;
	waitpid(pid, &status, 0);
	return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}
int gHostSaw = 0;
int hostHandler(Display*, XErrorEvent*) {
	++gHostSaw;
	return 0;
}
constexpr int kSurvived = 42;
} // namespace

TEST_CASE("a guest toolkit's refused X request ends a process that has no handler and no frame, and does not end one with a plain frame open") {
	XClient x;
	REQUIRE_DISPLAY(x);
	const auto provoke = vst3Hook<int (*)()>("vst3_probe_view_x_error");
	// BASELINE (the exposure): no handler of anyone's and no frame, and Xlib's default exits with 1 from inside the request
	CHECK(inChild([&] { return provoke() == 1 ? kSurvived : 2; }) == 1);
	// A PLAIN FRAME STANDS: the tolerant handler is in place, counts it, and the process goes on
	CHECK(inChild([&] {
		std::unique_ptr<hosting::PluginFrame> frame = hosting::PluginFrame::create(0, "probe", 200, 120, 1.0);
		if (frame == nullptr) {
			return 3;
		}
		const uint64_t before = hosting::plainFrameXErrorsSeen();
		const int rc = provoke();
		return rc == 1 && hosting::plainFrameXErrorsSeen() == before + 1 ? kSurvived : 4;
	}) == kSurvived);
}

TEST_CASE("the plain frame counts a refused request of another kind (a window that is not there) and goes on") {
	XClient x;
	REQUIRE_DISPLAY(x);
	CHECK(inChild([] {
		std::unique_ptr<hosting::PluginFrame> frame = hosting::PluginFrame::create(0, "probe", 200, 120, 1.0);
		if (frame == nullptr) {
			return 3;
		}
		Display* other = XOpenDisplay(nullptr);
		if (other == nullptr) {
			return 5;
		}
		const uint64_t before = hosting::plainFrameXErrorsSeen();
		XMapWindow(other, 0x1ffffff0); // BadWindow: no such window, on a connection that is not the frame's
		XSync(other, 0);
		XCloseDisplay(other);
		return hosting::plainFrameXErrorsSeen() == before + 1 ? kSurvived : 4;
	}) == kSurvived);
}

TEST_CASE("the plain frame never replaces a handler somebody installed, and gives Xlib's default back after its last frame") {
	XClient x;
	REQUIRE_DISPLAY(x);
	const auto provoke = vst3Hook<int (*)()>("vst3_probe_view_x_error");
	// THE HOST'S OWN HANDLER stands: it is the one that hears, and the frame's counts nothing
	CHECK(inChild([&] {
		gHostSaw = 0;
		XSetErrorHandler(hostHandler);
		std::unique_ptr<hosting::PluginFrame> frame = hosting::PluginFrame::create(0, "probe", 200, 120, 1.0);
		if (frame == nullptr) {
			return 3;
		}
		const int rc = provoke();
		frame.reset();
		const int again = provoke(); // the frame is gone: the host's handler is still the one that stands, and hears this too
		return rc == 1 && again == 1 && gHostSaw == 2 && hosting::plainFrameXErrorsSeen() == 0 ? kSurvived : 4;
	}) == kSurvived);
	// AFTER THE LAST FRAME the process is as it was: Xlib's default again (so the same request ends it)
	CHECK(inChild([&] {
		auto a = hosting::PluginFrame::create(0, "a", 200, 120, 1.0);
		auto b = hosting::PluginFrame::create(0, "b", 200, 120, 1.0);
		if (a == nullptr || b == nullptr) {
			return 3;
		}
		a.reset();
		if (provoke() != 1) { // one frame still stands: tolerated
			return 4;
		}
		b.reset();
		return provoke() == 1 ? 5 : 6; // none: it must not come back
	}) == 1);
	// A HANDLER INSTALLED OVER OURS WHILE A FRAME STANDS is left alone when the frame goes
	CHECK(inChild([&] {
		gHostSaw = 0;
		auto a = hosting::PluginFrame::create(0, "a", 200, 120, 1.0);
		if (a == nullptr) {
			return 3;
		}
		XSetErrorHandler(hostHandler);
		a.reset();
		return provoke() == 1 && gHostSaw == 1 ? kSurvived : 4;
	}) == kSurvived);
}
#endif
#endif


TEST_CASE("scenes: a hosted plugin inside the FM Rack's lane is shared by every sound: a row edit writes the base and no offset, and the rows rest through a puck move with no value event to the guest") {
	namespace fr = feathers::fx::fmrack;
	ScanOnly scanOnly;
	Desk desk;
	placeProbe(kProbePath, desk.search() / "found.clap");
	Directory d(desk, { desk.search() });
	d.directory->scan();
	hosting::setPluginDirectoryForTest(d.directory.get());
	const ui::PluginOffer offer = ui::currentPluginOffer();
	REQUIRE(offer.plugins.size() == 1);

	ParamSet params;
	Synth synth { params };
	ParamBridge bridge;
	synth.activate(kRate, 4096);
	synth.setCatalogue(hostCatalogue());
	synth.setOuterGateMaker(&ParamBridge::outerGateOver, &bridge);
	synth.setSlotLinkMaker(&ParamBridge::slotLinkOver, &bridge);
	bridge.setSceneOwner(&synth.sceneOwner());
	params.setBase(static_cast<clap_id>(ParamId::OscType), static_cast<double>(OscType::Fm));
	REQUIRE(bridge.provisionRoot(true));
	const DeviceInstanceId root = bridge.rootDevice();
	std::vector<float> l(256, 0.0f), r(256, 0.0f);
	const auto blocks = [&](int n) {
		for (int i = 0; i < n; ++i) {
			bridge.publishSoundWeights(synth.soundWeights());
			params.setWeightSources(synth.soundWeights());
			(void)synth.provisionDevices(bridge.chainState(), bridge.publishedChains().sequence(), &bridge.fxBodies());
			(void)publishEditorLanes(bridge, params, synth);
			synth.render(l.data(), r.data(), 256);
		}
	};
	blocks(3);
	void* surface = bridge.fxBodies().surfaceOf(root);
	REQUIRE(surface != nullptr);
	rack::RackBridge* lane = fr::laneOf(surface, 0)->bridge();
	// THE PLUGIN DEVICE, in lane A beside the oscillator: added, then its body filed, then built.
	const DeviceInstanceId plug = lane->addDevice(fx::plugin::kTraits.tag);
	REQUIRE(plug != kNoInstance);
	// THE PROBE WITH ITS GAIN BOUND TO ROW 0, so a base on the row is a value event the guest counts.
	fx::plugin::Body named;
	named.format = fx::plugin::kFormatClap;
	named.id = probe::kPluginId;
	named.path = kProbePath;
	named.bindings = { gainBinding() };
	std::vector<uint8_t> body;
	REQUIRE(fx::plugin::encodeBody(named, &body));
	REQUIRE(lane->fragmentBodies().store(plug, body.data(), body.size()));
	lane->drain();
	lane->setField(plug, kBound, 1.0f);
	synth.noteOn(0, 60, 60, 1.0);
	blocks(20);
	rack::RackEngine& engine = fr::laneOf(surface, 0)->engine();
	void* storage = engine.slotAtLane(engine.slotOf(plug)).storage.get();
	REQUIRE(storage != nullptr);
	const auto* guest = dynamic_cast<const hosting::ClapGuest*>(fx::plugin::hostedForTest(storage));
	REQUIRE(guest != nullptr);
	REQUIRE(std::popcount(bridge.soundWeights().live) >= 2);

	// A SOUND IS NAMED, TWO ARE LIVE: a row edit goes to the BASE, because the Plugin's rows are never per sound.
	bridge.setSoundEditTarget(1);
	CHECK_FALSE(lane->sceneControlOf(plug, kBank0).capable);
	// NO AFFORDANCE ON THE PLUGIN'S CONTROLS: no per-sound menu entry, no dot, whatever face draws the row.
	ui::DeviceControl row(*lane, plug, fx::plugin::kDescriptor, kBank0);
	CHECK_FALSE(ui::controlEditsSound(row));
	bool offered = false;
	for (const ui::ControlMenuRow& entry : ui::hostMenuRows(row)) {
		offered = offered || entry.id == ui::kControlMenuPerSound;
	}
	CHECK_FALSE(offered);
	ui::Knob rowKnob(row, "Row", nullptr);
	CHECK_FALSE(rowKnob.modLookFor(row).perSoundMark);
	CHECK_FALSE(row.inaudibleHint());
	CHECK_FALSE(lane->sceneOwner().setOffset(plug, fx::plugin::kDescriptor.params[kBank0].key, 1, 0.1f));
	lane->setField(plug, kBank0, 0.7f);
	CHECK(lane->baseFieldAt(plug, kBank0) == 0.7f);
	CHECK(lane->fieldAt(plug, kBank0) == 0.7f);
	CHECK_FALSE(lane->sceneTable().has(plug, fx::plugin::kDescriptor.params[kBank0].key));
	blocks(8);
	const uint32_t settled = reportOf(guest->raw()).valueEvents;
	CHECK(settled >= 1); // NOT VACUOUS: the base edit itself reached the guest, so the counter can count

	// THE PUCK MOVES A -> B -> A: the sounds' weights move, the Plugin's rows rest, and the guest hears nothing.
	for (const double path : { 0.5, 1.0, 0.5, 0.0 }) {
		params.setBase(static_cast<clap_id>(ParamId::Path), path);
		blocks(30);
		CAPTURE(path);
		CHECK(reportOf(guest->raw()).valueEvents == settled);
	}
	CHECK(lane->baseFieldAt(plug, kBank0) == 0.7f);
}
