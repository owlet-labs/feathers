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
#include "fx/plugin/plugin_types.h"
#include "hosting/clap_guest.h"
#include "rack/inner_chain.h"
#include "rack/rack_axes.h"
#include "rack/rack_bridge.h"
#include "rack/rack_engine.h"

#include <array>
#include <cmath>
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
	std::unique_ptr<hosting::ClapGuest> guest = hosting::ClapGuest::open(kProbePath, error);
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
	CHECK(hosting::ClapGuest::open("/nonexistent/none.clap", error) == nullptr);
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
