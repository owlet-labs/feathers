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
#include "fx/plugin/plugin_types.h"
#include "hosting/clap_guest.h"
#include "rack/inner_chain.h"
#include "rack/rack_axes.h"
#include "rack/rack_bridge.h"
#include "rack/rack_engine.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <new>
#include <cstdlib>
#include <numbers>
#include <string>
#include <thread>
#include <vector>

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
	std::unique_ptr<hosting::ClapGuest> guest = hosting::ClapGuest::open(kProbePath, {}, error);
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
	CHECK(hosting::ClapGuest::open("/nonexistent/none.clap", {}, error) == nullptr);
	CHECK(!error.empty());
	CHECK(hosting::openHostedPlugin("/nonexistent/none.clap").plugin == nullptr);
}

namespace {

/// A CHAIN READY TO RUN holding the hosted Plugin device. The catalogue knows that one device, as it is in the build.
const device::Descriptor* findPlugin(void*, const char* tag) {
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
uint64_t runOnAudioThread(rack::InnerChain& chain, int blocks, int frames, std::vector<float>& in, std::vector<float>& out) {
	uint64_t id = 0;
	std::thread audio([&] {
		id = probe::thisThread();
		for (int b = 0; b < blocks; ++b) {
			std::vector<float> l(static_cast<size_t>(frames));
			for (int i = 0; i < frames; ++i) {
				const double t = static_cast<double>(b * frames + i) / kRate;
				l[static_cast<size_t>(i)] = static_cast<float>(0.8 * std::sin(2.0 * std::numbers::pi * 440.0 * t));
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
		std::unique_ptr<hosting::ClapGuest> guest = hosting::ClapGuest::open(kProbePath, {}, error);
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
	other[0] = 2;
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
	std::unique_ptr<hosting::ClapGuest> guest = hosting::ClapGuest::open(kDiopserPath, {}, error);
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

TEST_CASE("a modulation offset set on the guest reaches the plugin as param_mod and leaves the parameter where it was") {
	std::string error;
	std::unique_ptr<hosting::ClapGuest> guest = hosting::ClapGuest::open(kProbePath, {}, error);
	REQUIRE_MESSAGE(guest != nullptr, error);
	REQUIRE(guest->activate(kRate, 256));
	const auto run = [&] {
		std::array<float, 64> l {};
		std::array<float, 64> r {};
		l.fill(0.8f);
		r.fill(0.8f);
		REQUIRE(guest->processStereo(l.data(), r.data(), 64));
		return l[10] / 0.8f;
	};
	// THE PROBE'S CONTRACT (probe.cpp): the sounding gain is the parameter's value plus the modulation offset.
	const float base = static_cast<float>(probe::kGainDefault);
	CHECK(run() == doctest::Approx(base).epsilon(1e-6));
	REQUIRE(guest->setParamModulation(probe::kGainParamId, 0.25));
	CHECK(run() == doctest::Approx(base + 0.25f).epsilon(1e-6));
	// IT STANDS until set again, and returning it to zero returns the output.
	CHECK(run() == doctest::Approx(base + 0.25f).epsilon(1e-6));
	REQUIRE(guest->setParamModulation(probe::kGainParamId, 0.0));
	CHECK(run() == doctest::Approx(base).epsilon(1e-6));
	// THE LIMIT: sixteen parameters at once, and a seventeenth is refused.
	for (clap_id id = 100; id < 100 + hosting::ClapGuest::kMaxModulated - 1; ++id) {
		REQUIRE(guest->setParamModulation(id, 0.0));
	}
	CHECK_FALSE(guest->setParamModulation(999, 0.0));
}

TEST_CASE("the guest hands a plugin's extra input port silence, and its tempo when the host has one") {
	std::string error;
	std::unique_ptr<hosting::ClapGuest> guest = hosting::ClapGuest::open(FEATHERS_CLAP_PAIR_PATH, {}, error);
	REQUIRE_MESSAGE(guest != nullptr, error);
	REQUIRE(guest->activate(kRate, 256));
	std::array<float, 64> l {};
	std::array<float, 64> r {};
	l.fill(0.5f);
	r.fill(0.5f);
	REQUIRE(guest->processStereo(l.data(), r.data(), 64));
	// THE PAIR FILE'S PLUGINS DECLARE TWO INPUT PORTS (probe.cpp): the plugin was given both, the second a stereo silence, and no transport.
	probe::Report rep = reportOf(guest->raw());
	CHECK(rep.lastInputPorts == 2);
	CHECK(rep.sidechainChannels == 2);
	CHECK(rep.sidechainPeak == 0.0f);
	CHECK(rep.lastTempo == -1.0);
	// A TEMPO SET ON THE HOST arrives as the transport's tempo, and stops when it is cleared.
	guest->setTempo(133.5);
	REQUIRE(guest->processStereo(l.data(), r.data(), 64));
	CHECK(reportOf(guest->raw()).lastTempo == 133.5);
	guest->setTempo(0.0);
	REQUIRE(guest->processStereo(l.data(), r.data(), 64));
	CHECK(reportOf(guest->raw()).lastTempo == -1.0);
	// A ONE-PORT PLUGIN is still given exactly one.
	std::unique_ptr<hosting::ClapGuest> single = hosting::ClapGuest::open(kProbePath, {}, error);
	REQUIRE_MESSAGE(single != nullptr, error);
	REQUIRE(single->activate(kRate, 256));
	REQUIRE(single->processStereo(l.data(), r.data(), 64));
	CHECK(reportOf(single->raw()).lastInputPorts == 1);
}
