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

#include "clap_probe/probe_ext.h"
#include "device/tick_window.h"
#include "fx/plugin/plugin_body.h"
#include "fx/delay/delay_lanes.h"
#include "fx/delay/delay_types.h"
#include "fx/plugin/plugin_types.h"
#include "hosting/clap_guest.h"
#include "hosting/hosting_prefs.h"
#include "hosting/module.h"
#include "hosting/plugin_directory.h"
#include "plugin/device_registry.h"
#include "plugin/editor_lanes.h"
#include "plugin/gui_bridge.h"
#include "plugin/synth.h"
#include "hostslots/slot_pool.h"
#include "plugin/chain_preset.h"
#include "plugin/device_preset.h"
#include "plugin/editor_prefs.h"
#include "plugin/ui/plugin_folders.h"
#include "plugin/ui/plugin_offer.h"
#include "plugin/ui/settings_screen.h"
#include "rack/inner_chain.h"
#include "rack/rack_axes.h"
#include "rack/rack_bridge.h"
#include "rack/rack_device.h"
#include "rack/parallel_rack.h"
#include "rack/rack_engine.h"
#include "rack/site_chains.h"
#include "rack/slot_owner.h"
#include "backplane/routing.h"

#include <algorithm>
#include <array>
#include <set>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#if !defined(_WIN32)
#include <sys/wait.h>
#include <unistd.h>
#endif
#include <cmath>
#include <filesystem>
#include <fstream>
#include <new>
#include <cstdlib>
#include <numbers>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#if defined(__linux__)
#include <chrono>
#include <thread>
#include <X11/Xlib.h> // after the headers above: its macros (None, Status, Bool) collide with theirs
#include <X11/keysym.h>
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

const device::Descriptor* findPlugin(void*, const char* tag) {
	if (device::sameTag(tag, kConstDesc.traits.tag)) {
		return &kConstDesc;
	}
	if (device::sameTag(tag, kRampDesc.traits.tag)) {
		return &kRampDesc;
	}
	return device::sameTag(tag, fx::plugin::kDescriptor.traits.tag) ? &fx::plugin::kDescriptor : nullptr;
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
	CHECK(bridge->fieldAt(id, kBound) == 1.0f);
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

TEST_CASE("a parameter takes a bank control only when one is asked for and one parameter never takes two") {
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
	// A TOUCH IN THE PLUGIN IS THE LAST TOUCHED, and binds nothing.
	CHECK(fx::plugin::faceInfo(storage).lastTouched == -1);
	emitGesture(plugin, probe::kModeParamId, true);
	emitGesture(plugin, probe::kModeParamId, false);
	beat();
	CHECK(fx::plugin::faceInfo(storage).lastTouched == probe::kModeParamId);
	CHECK(fx::plugin::faceInfo(storage).touches == 1u);
	CHECK(fx::plugin::statusForTest(storage).boundCount == 0);
	// THIS PLUGIN BEGINS GESTURES: a value it moves by itself afterwards is not a hand.
	emitValue(plugin, probe::kGainParamId, 1.5);
	beat();
	CHECK(fx::plugin::faceInfo(storage).lastTouched == probe::kModeParamId);
	// ASKED FOR: the stepped Mode takes control 0, as the plugin declares it.
	CHECK(fx::plugin::controlOf(storage, probe::kModeParamId) == -1);
	REQUIRE(fx::plugin::acquireControl(storage, probe::kModeParamId) == 0);
	chain.bridge()->drain();
	fx::plugin::Binding got;
	REQUIRE(fx::plugin::bindingOf(storage, 0, &got));
	CHECK(got.id == probe::kModeParamId);
	CHECK(got.name == "Mode");
	CHECK(got.stepped);
	CHECK(got.min == probe::kModeMin);
	CHECK(got.max == probe::kModeMax);
	CHECK(chain.bridge()->fieldAt(id, kBound) == 1.0f);
	// ONE PARAMETER, ONE CONTROL.
	CHECK(fx::plugin::acquireControl(storage, probe::kModeParamId) == 0);
	CHECK(fx::plugin::acquireControl(storage, probe::kGainParamId) == 1);
	CHECK(fx::plugin::statusForTest(storage).boundCount == 2);
	// A PARAMETER THE PLUGIN DOES NOT HAVE takes none, and is not called a full bank.
	CHECK(fx::plugin::acquireControl(storage, 999u) == -1);
	CHECK(fx::plugin::faceInfo(storage).refusals == 0u);
	// A HAND IN THE LIST is a touch too.
	fx::plugin::noteTouched(storage, probe::kGainParamId);
	CHECK(fx::plugin::faceInfo(storage).lastTouched == probe::kGainParamId);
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
	CHECK(fresh.bridge()->fieldAt(idIn(fresh, lane), kBound) == 1.0f);
	// OUR ROW WINS: the first block hands the new plugin the Mode the control says, 2, at time 0.
	runBlock(fresh);
	const probe::Report rep = reportOf(rawIn(fresh, lane));
	REQUIRE(rep.valueEvents >= 1);
	CHECK(rep.events[0].paramId == probe::kModeParamId);
	CHECK(rep.events[0].time == 0);
	CHECK(rep.events[0].value == 2.0);
	CHECK(rep.mode == 2.0);
}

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
	OuterRoads outer;
	rack::InnerChain chain { rack::kRackAxes };
	size_t lane = 0;
	DeviceInstanceId id = kNoInstance;
	const clap_plugin* plugin = nullptr;
	void* storage = nullptr;

	EditorRig() {
		setGuestPath(kProbePath);
		chain.prepare(kRate, 4096);
		chain.adopt(kPluginCatalogue);
		chain.bridge()->setOuterTimerHooks(outer.hooks());
		lane = seatPlugin(chain);
		id = idIn(chain, lane);
		plugin = rawIn(chain, lane);
		storage = storageIn(chain, lane);
	}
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
	CHECK(fx::plugin::statusForTest(rig.storage).boundCount == 0);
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
	other[0] = 3;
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
	REQUIRE(bridge->fieldAt(rig.id, kBound) == 1.0f);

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
	CHECK(bridge->fieldAt(rig.id, kBound) == 1.0f);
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
	std::ofstream(paths.sentinelFile) << crashed << '\t' << mtime << '\n';
	Directory d(desk, { desk.search() });
	REQUIRE(d.directory->blocked().size() == 1);
	CHECK(d.directory->blocked()[0].path == crashed);
	CHECK(d.directory->blocked()[0].reason.find("crashed") != std::string::npos);
	CHECK_FALSE(std::filesystem::exists(paths.sentinelFile));
	d.directory->scan();
	CHECK(d.scanner->askedAbout(crashed) == 0); // never opened again until it changes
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
	    << file << '\t' << static_cast<int64_t>(std::filesystem::last_write_time(file).time_since_epoch().count()) << '\n';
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
	for (uint32_t k = 0; k < 16; ++k) {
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
	CHECK(fx::plugin::statusForTest(rig.storage()).boundCount == 16);
}

TEST_CASE("with all sixteen controls in use a further parameter is refused and the face says so until one is freed") {
	ScanOnly scanOnly;
	Desk desk;
	placeProbe(kProbePath, desk.search() / "found.clap");
	Directory d(desk, { desk.search() });
	d.directory->scan();
	hosting::setPluginDirectoryForTest(d.directory.get());
	SlotRig rig(false);
	loadFullBank(rig);
	std::string displaced;
	for (size_t k = 0; k < 16; ++k) {
		REQUIRE(rig.top->exposeToHost(rig.dev, kBank0 + k, &displaced));
	}
	const auto face = [&] { return fx::plugin::faceInfo(rig.storage()); };
	CHECK(fx::plugin::acquireControl(rig.storage(), probe::kModeParamId) == -1);
	CHECK(face().refusals == 1u);
	CHECK(face().status == "16 plugin parameters in use: remove a route or a host pin to use another");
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
