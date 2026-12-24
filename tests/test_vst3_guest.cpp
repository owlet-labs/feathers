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
#include <random>
#include "doctest.h"
#include "sigpipe_trace.h"

#include "hosting/mpsc_ring.h"
#include "hosting/plugin_directory.h"
#include "hosting/vst3_guest.h"
#include "hosting/vst3_module.h"
#include "hosting/vst3_optin.h"
#include "hosting/vst3_scanner.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <new>
#include <string>
#include <mutex>
#include <map>
#include <array>
#include <thread>
#include <tuple>
#include <vector>

// THE VST3 GUEST (the spike's cases): a VST3 built from the SDK's own classes (tests/fixtures/vst3_probe) opened behind the HostedPlugin seam, and what the seam asks of a backend proved by VALUE against the plugin's
// documented behaviour: out = in * (2 * Gain) * (Mode 0 pass, 1 invert, 2 mute), Meter = the block's peak, latency 5, no tail.

// AN ALLOCATION COUNT ON THE AUDIO PATH: the global operator new counts while `g_watch` is set (the calling thread's own audio calls).
#pragma GCC diagnostic ignored "-Wmismatched-new-delete"
namespace {
std::atomic<long> g_news {0};
thread_local bool g_watch = false;
} // namespace
void* operator new(std::size_t n) {
	if (g_watch) {
		g_news.fetch_add(1);
	}
	if (void* p = std::malloc(n == 0 ? 1 : n)) {
		return p;
	}
	throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
// THE NOTHROW FORMS, forwarded to the replacements above, so a nothrow allocation (std::stable_sort's buffer) is counted and
// freed by its own pair under ASan too.
#include "nothrow_new_forwarding.h"

using namespace feathers::hosting;

namespace {

constexpr uint32_t kGain = 10, kMode = 11, kMeter = 12;
constexpr int kBlock = 64;
constexpr int32_t kLatencyChanged = 1 << 3, kParamValuesChanged = 1 << 2, kReloadComponent = 1;
constexpr uint32_t kBypass = 13, kProgram = 14, kBar = 15, kTempo = 16, kPoints = 17, kSecond = 18, kSecondAt = 19;

std::unique_ptr<Vst3Guest> openAt(const char* path, const HostRoads& roads = {}) {
	OpenResult r = openVst3Plugin(path, {}, roads);
	INFO(r.error);
	REQUIRE(r.plugin != nullptr);
	return std::unique_ptr<Vst3Guest>(static_cast<Vst3Guest*>(r.plugin.release()));
}
std::unique_ptr<Vst3Guest> open(const HostRoads& roads = {}) { return openAt(FEATHERS_VST3_PROBE_PATH, roads); }

// a deterministic input: a ramp with both signs, different per channel
void fill(std::vector<float>& l, std::vector<float>& r) {
	for (size_t i = 0; i < l.size(); ++i) {
		l[i] = 0.5f * static_cast<float>(std::sin(0.05 * static_cast<double>(i)));
		r[i] = 0.25f * static_cast<float>(std::cos(0.031 * static_cast<double>(i)));
	}
}

struct Block {
	std::vector<float> inL = std::vector<float>(kBlock), inR = std::vector<float>(kBlock), l, r;
	Block() {
		fill(inL, inR);
		l = inL;
		r = inR;
	}
	bool run(Vst3Guest& g) {
		l = inL;
		r = inR;
		return g.processStereo(l.data(), r.data(), kBlock);
	}
	// the expected output for a gain factor, restated here and not read from the plugin
	[[nodiscard]] double worstError(double factor) const {
		double worst = 0.0;
		for (size_t i = 0; i < l.size(); ++i) {
			worst = std::max({worst, std::fabs(static_cast<double>(l[i]) - static_cast<double>(inL[i]) * factor), std::fabs(static_cast<double>(r[i]) - static_cast<double>(inR[i]) * factor)});
		}
		return worst;
	}
};

using EditFn = bool (*)(unsigned, double);
using RestartFn = bool (*)(int);
using RenameFn = bool (*)();
// the fixture's exported hooks, found through the loader's own handle (every platform loads a bundle its own way, and a test finds a symbol in it the same way)
template <class F>
F hookAt(const char* path, const char* name) {
	std::string err;
	const auto lib = Vst3Library::load(path, &err);
	REQUIRE_MESSAGE(lib != nullptr, err);
	void* s = lib->symbol(name);
	REQUIRE(s != nullptr);
	return reinterpret_cast<F>(s);
}
template <class F>
F hook(const char* name) { return hookAt<F>(FEATHERS_VST3_PROBE_PATH, name); }

} // namespace

TEST_CASE("a VST3 bundle is scanned: its factory's classes, the processor an effect") {
	Vst3BundleInfo info;
	std::string err;
	const bool scanned = scanVst3Bundle(FEATHERS_VST3_PROBE_PATH, &info, &err);
	INFO("the scan said: " << err);
	REQUIRE(scanned);
	CHECK(info.vendor == "Feathers Test");
	REQUIRE(info.classes.size() == 2);
	const Vst3ClassInfo* proc = nullptr;
	for (const auto& c : info.classes) {
		if (c.isAudioModule()) {
			proc = &c;
		}
	}
	REQUIRE(proc != nullptr);
	CHECK(proc->name == "Vst3 Probe");
	CHECK(proc->subCategories == "Fx");
	CHECK(proc->isEffect());
	CHECK(proc->classId.size() == 32);
	// the controller class is listed and is not an audio module
	CHECK(info.classes[0].isAudioModule() != info.classes[1].isAudioModule());
}

TEST_CASE("a file that is not a VST3 bundle is refused with a reason") {
	Vst3BundleInfo info;
	std::string err;
	CHECK_FALSE(scanVst3Bundle("/nonexistent/none.vst3", &info, &err));
	CHECK_FALSE(err.empty());
	const OpenResult r = openVst3Plugin("/nonexistent/none.vst3");
	CHECK(r.plugin == nullptr);
	CHECK_FALSE(r.error.empty());
	const OpenResult wrong = openVst3Plugin(FEATHERS_VST3_PROBE_PATH, "00000000000000000000000000000000");
	CHECK(wrong.plugin == nullptr);
	CHECK(wrong.error.find("does not hold") != std::string::npos);
}

TEST_CASE("the plugin is created with its controller: parameters, their units and words, and what the seam says of the format") {
	auto g = open();
	CHECK(g->format() == "vst3");
	CHECK(g->displayName() == "Vst3 Probe");
	CHECK(g->pluginId().size() == 32);
	CHECK_FALSE(g->nonDestructiveMod());
	const auto ps = g->params();
	REQUIRE(ps.size() == 10);
	CHECK(ps[0].id == kGain);
	CHECK(ps[0].name == "Gain");
	CHECK(ps[0].min == 0.0);
	CHECK(ps[0].max == 1.0);
	CHECK(ps[0].def == doctest::Approx(0.5).epsilon(1e-12));
	CHECK_FALSE(ps[0].stepped);
	CHECK(ps[0].automatable);
	CHECK_FALSE(ps[0].modulatable); // VST3 has no non-destructive modulation
	CHECK(ps[1].name == "Mode");
	CHECK(ps[1].stepped);
	CHECK(ps[2].name == "Meter");
	CHECK(ps[2].readOnly);
	CHECK_FALSE(ps[2].automatable);
	// the plugin's bypass is the device's own enable and its program selector is a preset road: neither is offered as a control
	CHECK(ps[3].id == kBypass);
	CHECK(ps[3].hidden);
	CHECK(ps[4].id == kProgram);
	CHECK(ps[4].hidden);
	CHECK_FALSE(ps[0].hidden);
	CHECK_FALSE(ps[1].hidden);
	std::string t;
	REQUIRE(g->valueText(kGain, 0.5, &t));
	CHECK(t == "x1.00");
	REQUIRE(g->valueText(kGain, 0.125, &t));
	CHECK(t == "x0.25");
	HostedPlugin::ParamInfo one;
	REQUIRE(g->paramInfo(kMode, &one));
	CHECK(one.id == kMode);
	CHECK_FALSE(g->paramInfo(999, &one));
	double v = -1.0;
	REQUIRE(g->paramValue(kGain, &v));
	CHECK(v == doctest::Approx(0.5).epsilon(1e-12));
	CHECK_FALSE(g->paramValue(999, &v));
}

TEST_CASE("activated, the plugin processes a block: out = in x (2 x Gain), and says its latency") {
	auto g = open();
	Block b;
	CHECK_FALSE(g->processStereo(b.l.data(), b.r.data(), kBlock)); // inactive: refuses and leaves the buffers as they came
	CHECK(b.l == b.inL);
	REQUIRE(g->activate(48000.0, 256));
	CHECK(g->stereoAccepted());
	CHECK(g->latencySamples() == 5);
	uint32_t tail = 99;
	REQUIRE(g->tailSamples(&tail));
	CHECK(tail == 0);
	REQUIRE(b.run(*g));
	CHECK(b.worstError(1.0) < 1e-6); // the default Gain 0.5 is x1
	CHECK(b.l != std::vector<float>(kBlock, 0.0f));
	g->deactivate();
	CHECK_FALSE(b.run(*g));
}

TEST_CASE("a value queued from the audio side reaches the processor: Gain and Mode") {
	auto g = open();
	REQUIRE(g->activate(48000.0, 256));
	Block b;
	g->queueParamValue(kGain, 0.25);
	REQUIRE(b.run(*g));
	CHECK(b.worstError(0.5) < 1e-6);
	CHECK(g->eventsInLastBlock() == 1);
	REQUIRE(b.run(*g)); // the value stays: nothing is queued, the plugin keeps its Gain
	CHECK(b.worstError(0.5) < 1e-6);
	CHECK(g->eventsInLastBlock() == 0);
	g->queueParamValue(kMode, 0.5); // step 1 of 2: invert
	REQUIRE(b.run(*g));
	CHECK(b.worstError(-0.5) < 1e-6);
	g->queueParamValue(kMode, 1.0); // mute
	REQUIRE(b.run(*g));
	CHECK(b.worstError(0.0) == 0.0);
	// a second value for the same id in one block replaces the first (the last point of the queue wins)
	g->queueParamValue(kMode, 0.0);
	g->queueParamValue(kGain, 1.0);
	g->queueParamValue(kGain, 0.75);
	REQUIRE(b.run(*g));
	CHECK(b.worstError(1.5) < 1e-6);
}

TEST_CASE("what the plugin writes to its output queue comes back as a value event: the Meter is the block's peak") {
	auto g = open();
	REQUIRE(g->activate(48000.0, 256));
	Block b;
	g->queueParamValue(kGain, 0.5); // x1
	REQUIRE(b.run(*g));
	float peak = 0.0f;
	for (size_t i = 0; i < b.l.size(); ++i) {
		peak = std::max({peak, std::fabs(b.l[i]), std::fabs(b.r[i])});
	}
	Vst3Guest::GuestEvent ev[Vst3Guest::kMaxGuestEvents];
	const size_t n = g->takeEvents(ev, Vst3Guest::kMaxGuestEvents);
	bool found = false;
	for (size_t i = 0; i < n; ++i) {
		if (ev[i].id == kMeter) {
			found = true;
			CHECK(ev[i].kind == Vst3Guest::GuestEvent::Kind::Value);
			CHECK(ev[i].value == doctest::Approx(static_cast<double>(peak)).epsilon(1e-6));
		}
	}
	CHECK(found);
	CHECK(g->takeEvents(ev, Vst3Guest::kMaxGuestEvents) == 0); // taken once
}

TEST_CASE("a value the processor writes to its output queue reaches its controller, and asks for a rescan of the values; a read-only output does not") {
	auto g = open();
	REQUIRE(g->activate(48000.0, 256));
	const auto announce = hookAt<void (*)(double)>(FEATHERS_VST3_PROBE_PATH, "vst3_probe_announce_gain");
	REQUIRE(announce != nullptr);
	Block b;
	bool values = false;
	REQUIRE(b.run(*g)); // the meter is written every block, and it is read-only: no rescan for it
	REQUIRE(b.run(*g));
	CHECK_FALSE(g->paramsRescanPending(&values));
	double v = 0.0;
	REQUIRE(g->paramValue(kGain, &v));
	CHECK(v == doctest::Approx(0.5).epsilon(1e-12)); // the controller's own default: nothing said otherwise yet
	announce(0.9);
	REQUIRE(b.run(*g));
	REQUIRE(g->paramValue(kGain, &v));
	CHECK(v == doctest::Approx(0.9).epsilon(1e-12)); // the controller was told
	CHECK(g->paramsRescanPending(&values));
	CHECK(values); // and the host is told it moved
	g->paramsRescanHandled();
	announce(0.9); // the same value again moves nothing
	REQUIRE(b.run(*g));
	REQUIRE(g->paramValue(kGain, &v));
	CHECK_FALSE(g->paramsRescanPending(&values));
}

TEST_CASE("the controller's own value is set beside the processor's: the host keeps them together") {
	auto g = open();
	REQUIRE(g->setControllerValue(kGain, 0.75));
	double v = 0.0;
	REQUIRE(g->paramValue(kGain, &v));
	CHECK(v == doctest::Approx(0.75).epsilon(1e-12));
	std::string t;
	REQUIRE(g->valueText(kGain, v, &t));
	CHECK(t == "x1.50");
}

TEST_CASE("an edit made by the plugin's own controller reaches the processor and the host's events, in a block or in a flush") {
	auto g = open();
	REQUIRE(g->activate(48000.0, 256));
	auto edit = hook<EditFn>("vst3_probe_edit");
	Block b;
	REQUIRE(edit(kGain, 0.25));
	const auto c = g->handlerCounts();
	CHECK(c.begins == 1);
	CHECK(c.performs == 1);
	CHECK(c.ends == 1);
	REQUIRE(b.run(*g));
	CHECK(b.worstError(0.5) < 1e-6); // the processor learned it through the queue
	Vst3Guest::GuestEvent ev[Vst3Guest::kMaxGuestEvents];
	const size_t n = g->takeEvents(ev, Vst3Guest::kMaxGuestEvents);
	REQUIRE(n >= 3);
	CHECK(ev[0].kind == Vst3Guest::GuestEvent::Kind::GestureBegin);
	CHECK(ev[0].id == kGain);
	CHECK(ev[1].kind == Vst3Guest::GuestEvent::Kind::Value);
	CHECK(ev[1].value == doctest::Approx(0.25).epsilon(1e-12));
	CHECK(ev[2].kind == Vst3Guest::GuestEvent::Kind::GestureEnd);
	// no one is processing: a flush carries the edit (a process call of no samples)
	REQUIRE(edit(kGain, 0.75));
	g->flushParams();
	const size_t m = g->takeEvents(ev, Vst3Guest::kMaxGuestEvents);
	REQUIRE(m >= 3);
	CHECK(ev[1].value == doctest::Approx(0.75).epsilon(1e-12));
	REQUIRE(b.run(*g));
	CHECK(b.worstError(1.5) < 1e-6);
}

TEST_CASE("a restart the plugin asks for reaches the host's roads, and a value rescan is flagged until handled") {
	static int restarts = 0, process = 0;
	restarts = 0;
	process = 0;
	HostRoads roads;
	roads.requestRestart = [](void*) { ++restarts; };
	roads.requestProcess = [](void*) { ++process; };
	auto g = open(roads);
	auto restart = hook<RestartFn>("vst3_probe_restart");
	bool values = false;
	CHECK_FALSE(g->paramsRescanPending(&values));
	REQUIRE(restart(kLatencyChanged));
	CHECK(restarts == 1);
	REQUIRE(restart(kParamValuesChanged));
	CHECK(g->paramsRescanPending(&values));
	CHECK(values);
	g->paramsRescanHandled();
	CHECK_FALSE(g->paramsRescanPending(&values));
	auto edit = hook<EditFn>("vst3_probe_edit");
	REQUIRE(edit(kGain, 0.5));
	REQUIRE(restart(kReloadComponent)); // a reload is a restart, and the declarations are read again
	CHECK(restarts == 2);
	CHECK(g->paramsRescanPending(&values));
	CHECK_FALSE(values);
	CHECK(process == 3); // begin, perform, end each ask to be processed
}

TEST_CASE("state is two parts, restored into a fresh instance: the processor's values and the controller's") {
	std::vector<uint8_t> body;
	{
		auto g = open();
		REQUIRE(g->activate(48000.0, 256));
		Block b;
		g->queueParamValue(kGain, 0.25);
		g->queueParamValue(kMode, 0.5);
		REQUIRE(b.run(*g));
		REQUIRE(g->saveState(body));
	}
	// the body: a tag, the processor's part (a double and an int), the controller's part (an int)
	REQUIRE(body.size() == 4 + 4 + 12 + 4 + 4);
	CHECK(std::string(body.begin(), body.begin() + 4) == "V3S1");
	CHECK(body[4] == 12);
	CHECK(body[4 + 4 + 12] == 4);
	auto g = open();
	REQUIRE(g->loadState(body.data(), body.size()));
	double v = 0.0;
	REQUIRE(g->paramValue(kGain, &v)); // the controller was told the processor's state (setComponentState)
	CHECK(v == doctest::Approx(0.25).epsilon(1e-12));
	REQUIRE(g->paramValue(kMode, &v));
	CHECK(v == doctest::Approx(0.5).epsilon(1e-12));
	REQUIRE(g->activate(48000.0, 256));
	Block b;
	REQUIRE(b.run(*g));
	CHECK(b.worstError(-0.5) < 1e-6); // and the processor plays it
	// bytes that are not a body are refused, whole
	CHECK_FALSE(g->loadState(body.data(), 3));
	CHECK_FALSE(g->loadState(body.data(), body.size() - 1));
	std::vector<uint8_t> bad = body;
	bad[0] = 'X';
	CHECK_FALSE(g->loadState(bad.data(), bad.size()));
	// a second save of the loaded instance is the same bytes
	std::vector<uint8_t> again;
	REQUIRE(g->saveState(again));
	CHECK(again == body);
}

TEST_CASE("nothing on the audio path allocates after activate") {
	auto g = open();
	REQUIRE(g->activate(48000.0, 256));
	auto edit = hook<EditFn>("vst3_probe_edit");
	Block b;
	REQUIRE(b.run(*g)); // a first block, so that anything lazy has happened
	Vst3Guest::GuestEvent ev[Vst3Guest::kMaxGuestEvents];
	(void)g->takeEvents(ev, Vst3Guest::kMaxGuestEvents);
	HostTransport t;
	t.tempoBpm = 120.0;
	t.playing = true;
	t.signatureNumerator = 4;
	t.signatureDenominator = 4;
	t.songBeats = 3.5;
	g_news = 0;
	for (int i = 0; i < 50; ++i) {
		edit(kGain, 0.1 + 0.01 * i); // the message thread's work, outside the watch
		g_watch = true;
		g->setTransport(t);
		g->queueParamValue(kMode, i % 2 == 0 ? 0.0 : 0.5);
		g->queueParamValue(kGain, 0.5);
		(void)g->processStereo(b.l.data(), b.r.data(), kBlock);
		(void)g->takeEvents(ev, Vst3Guest::kMaxGuestEvents);
		(void)g->eventsInLastBlock();
		g->flushParams();
		(void)g->takeEvents(ev, Vst3Guest::kMaxGuestEvents);
		g->resetPlugin();
		g_watch = false;
	}
	CHECK(g_news.load() == 0);
}

TEST_CASE("a block longer than maxFrames is processed in pieces and comes out whole") {
	auto g = open();
	REQUIRE(g->activate(48000.0, 64));
	std::vector<float> l(200), r(200), il, ir;
	fill(l, r);
	il = l;
	ir = r;
	REQUIRE(g->processStereo(l.data(), r.data(), 200));
	double worst = 0.0;
	for (size_t i = 0; i < l.size(); ++i) {
		worst = std::max(worst, std::fabs(static_cast<double>(l[i]) - static_cast<double>(il[i])));
	}
	CHECK(worst < 1e-6);
}

TEST_CASE("the plugin is opened, destroyed and opened again from the same file") {
	for (int i = 0; i < 3; ++i) {
		auto g = open();
		REQUIRE(g->activate(44100.0, 128));
		Block b;
		REQUIRE(b.run(*g));
		CHECK(b.worstError(1.0) < 1e-6);
	}
}

TEST_CASE("a real plugin from the environment: scan, open, activate, process, state round trip") {
	const char* real = std::getenv("FEATHERS_VST3_REAL");
	if (real == nullptr) {
		MESSAGE("FEATHERS_VST3_REAL is not set: skipped");
		return;
	}
	Vst3BundleInfo info;
	std::string err;
	REQUIRE_MESSAGE(scanVst3Bundle(real, &info, &err), err);
	CHECK_FALSE(info.classes.empty());
	OpenResult r = openVst3Plugin(real);
	REQUIRE_MESSAGE(r.plugin != nullptr, r.error);
	// a plugin the clap-wrapper made is ONE object, processor and controller: the state then has one part
	const auto& guest = static_cast<const Vst3Guest&>(*r.plugin);
	MESSAGE("single component: ", guest.isSingleComponent(), ", main channels in/out: ", guest.channels(true), "/", guest.channels(false));
	const auto ps = r.plugin->params();
	MESSAGE("parameters: " << ps.size());
	REQUIRE(r.plugin->activate(48000.0, 512));
	std::vector<float> l(512, 0.0f), rr(512, 0.0f);
	for (size_t i = 0; i < 512; ++i) {
		l[i] = rr[i] = 0.3f * static_cast<float>(std::sin(0.07 * static_cast<double>(i)));
	}
	CHECK(r.plugin->processStereo(l.data(), rr.data(), 512));
	std::vector<uint8_t> body;
	CHECK(r.plugin->saveState(body));
	MESSAGE("state bytes: " << body.size());
	if (guest.isSingleComponent() && body.size() >= 8) {
		const size_t compLen = body[4] | (body[5] << 8) | (body[6] << 16) | (static_cast<size_t>(body[7]) << 24);
		REQUIRE(body.size() >= 8 + compLen + 4);
		CHECK(body[8 + compLen] == 0); // the controller's part is empty: one object has one state
	}
	CHECK(r.plugin->loadState(body.data(), body.size()));
}

TEST_CASE("a mono main bus is accepted as the plugin asks: the pair goes in as its mean and comes out on both sides") {
	auto g = openAt(FEATHERS_VST3_MONO_PATH);
	REQUIRE(g->activate(48000.0, 256));
	CHECK_FALSE(g->stereoAccepted());
	CHECK(g->channels(true) == 1);
	CHECK(g->channels(false) == 1);
	Block b;
	REQUIRE(b.run(*g));
	// default Gain 0.5 is x1: each output side is the input pair's mean, restated here
	double worst = 0.0;
	for (size_t i = 0; i < b.l.size(); ++i) {
		const double mean = 0.5 * (static_cast<double>(b.inL[i]) + static_cast<double>(b.inR[i]));
		worst = std::max({worst, std::fabs(static_cast<double>(b.l[i]) - mean), std::fabs(static_cast<double>(b.r[i]) - mean)});
	}
	CHECK(worst < 1e-6);
	CHECK(b.l == b.r);
	CHECK(b.l != b.inL); // not vacuous: the sides differ at the input
	g->queueParamValue(kGain, 0.25);
	REQUIRE(b.run(*g));
	CHECK(std::fabs(static_cast<double>(b.l[10]) - 0.5 * 0.5 * (static_cast<double>(b.inL[10]) + static_cast<double>(b.inR[10]))) < 1e-6);
}

TEST_CASE("a change of the plugin's declarations is read again: the flag, then the new title") {
	auto g = open();
	auto rename = hook<RenameFn>("vst3_probe_rename");
	CHECK(g->params()[0].name == "Gain");
	bool values = true;
	CHECK_FALSE(g->paramsRescanPending(&values));
	REQUIRE(rename());
	CHECK(g->paramsRescanPending(&values));
	CHECK_FALSE(values);
	CHECK(g->params()[0].name == "Output");
	HostedPlugin::ParamInfo one;
	REQUIRE(g->paramInfo(kGain, &one));
	CHECK(one.name == "Output");
	g->paramsRescanHandled();
	CHECK_FALSE(g->paramsRescanPending(&values));
}

TEST_CASE("the transport reaches the plugin: the tempo, and the start of the bar the position is in") {
	auto g = open();
	REQUIRE(g->activate(48000.0, 256));
	Block b;
	HostTransport t;
	REQUIRE(b.run(*g)); // no transport said: nothing valid
	Vst3Guest::GuestEvent ev[Vst3Guest::kMaxGuestEvents];
	auto valueOf = [&](uint32_t id, double* out) {
		const size_t n = g->takeEvents(ev, Vst3Guest::kMaxGuestEvents);
		for (size_t i = 0; i < n; ++i) {
			if (ev[i].id == id) {
				*out = ev[i].value;
				return true;
			}
		}
		return false;
	};
	double v = -1.0;
	REQUIRE(valueOf(kTempo, &v));
	CHECK(v == 0.0);
	t.tempoBpm = 128.0;
	t.signatureNumerator = 3;
	t.signatureDenominator = 4;
	t.songBeats = 9.5; // a bar is 3 quarter notes: the bar starts at 9
	t.playing = true;
	g->setTransport(t);
	REQUIRE(b.run(*g));
	const size_t n = g->takeEvents(ev, Vst3Guest::kMaxGuestEvents);
	double tempo = -1.0, bar = -1.0;
	for (size_t i = 0; i < n; ++i) {
		if (ev[i].id == kTempo) {
			tempo = ev[i].value;
		}
		if (ev[i].id == kBar) {
			bar = ev[i].value;
		}
	}
	CHECK(tempo == doctest::Approx(128.0 / 512.0).epsilon(1e-9));
	CHECK(bar == doctest::Approx(9.0 / 64.0).epsilon(1e-9));
	t.signatureNumerator = 6; // 6/8: a bar is 3 quarter notes too, a different way
	t.signatureDenominator = 8;
	t.songBeats = 4.0;
	g->setTransport(t);
	REQUIRE(b.run(*g));
	REQUIRE(valueOf(kBar, &bar));
	CHECK(bar == doctest::Approx(3.0 / 64.0).epsilon(1e-9));
}

TEST_CASE("the edits ring takes pushes from many threads and loses none while the consumer drains it") {
	MpscRing<uint64_t, 256> ring;
	constexpr int kThreads = 4;
	constexpr uint64_t kEach = 20000;
	std::vector<std::thread> producers;
	for (int t = 0; t < kThreads; ++t) {
		producers.emplace_back([&ring, t] {
			for (uint64_t i = 0; i < kEach; ++i) {
				const uint64_t v = (static_cast<uint64_t>(t) << 32) | i;
				while (!ring.push(v)) {
					std::this_thread::yield(); // full: wait for the consumer
				}
			}
		});
	}
	std::vector<uint64_t> lastOf(kThreads, 0);
	std::vector<uint64_t> countOf(kThreads, 0);
	bool ordered = true;
	uint64_t got = 0;
	while (got < kThreads * kEach) {
		uint64_t v = 0;
		if (!ring.pop(v)) {
			std::this_thread::yield();
			continue;
		}
		const int t = static_cast<int>(v >> 32);
		const uint64_t i = v & 0xFFFFFFFFu;
		if (countOf[static_cast<size_t>(t)] != 0 && i != lastOf[static_cast<size_t>(t)] + 1) {
			ordered = false; // one producer's pushes arrive in the order it made them
		}
		lastOf[static_cast<size_t>(t)] = i;
		++countOf[static_cast<size_t>(t)];
		++got;
	}
	for (auto& p : producers) {
		p.join();
	}
	for (int t = 0; t < kThreads; ++t) {
		CHECK(countOf[static_cast<size_t>(t)] == kEach);
	}
	CHECK(ordered);
	uint64_t v = 0;
	CHECK_FALSE(ring.pop(v));
}

TEST_CASE("the edits ring refuses a push when full and an empty pop, and wraps") {
	MpscRing<int, 4> ring;
	int v = 0;
	CHECK_FALSE(ring.pop(v));
	for (int i = 0; i < 4; ++i) {
		CHECK(ring.push(i));
	}
	CHECK_FALSE(ring.push(99)); // full
	for (int i = 0; i < 4; ++i) {
		REQUIRE(ring.pop(v));
		CHECK(v == i);
	}
	CHECK_FALSE(ring.pop(v));
	for (int lap = 0; lap < 5; ++lap) { // the sequence numbers wrap round the slots
		for (int i = 0; i < 3; ++i) {
			CHECK(ring.push(lap * 10 + i));
		}
		for (int i = 0; i < 3; ++i) {
			REQUIRE(ring.pop(v));
			CHECK(v == lap * 10 + i);
		}
	}
}

TEST_CASE("an edit made on another thread reaches the processor") {
	auto g = open();
	REQUIRE(g->activate(48000.0, 256));
	auto edit = hook<EditFn>("vst3_probe_edit");
	std::thread editor([&] {
		for (int i = 0; i < 30; ++i) {
			edit(kGain, 0.25); // the controller's editor thread: begin, perform, end
		}
	});
	editor.join();
	Block b;
	REQUIRE(b.run(*g));
	CHECK(b.worstError(0.5) < 1e-6);
	CHECK(g->handlerCounts().performs == 30);
}

namespace {
// what the plugin saw of its Gain queue in the last block: points, the second point's value and its sample offset
struct Seen {
	double points = -1.0, second = -1.0, secondAt = -1.0;
};
Seen seenAfter(Vst3Guest& g) {
	Vst3Guest::GuestEvent ev[Vst3Guest::kMaxGuestEvents];
	const size_t n = g.takeEvents(ev, Vst3Guest::kMaxGuestEvents);
	Seen s;
	for (size_t i = 0; i < n; ++i) {
		if (ev[i].id == kPoints) {
			s.points = ev[i].value * 16.0;
		} else if (ev[i].id == kSecond) {
			s.second = ev[i].value;
		} else if (ev[i].id == kSecondAt) {
			s.secondAt = ev[i].value * 1024.0;
		}
	}
	return s;
}
} // namespace

TEST_CASE("a changed value is one point by default, and a ramp of points across the block when asked") {
	auto g = open();
	REQUIRE(g->activate(48000.0, 256));
	Block b;
	g->queueParamValue(kGain, 0.2);
	REQUIRE(b.run(*g));
	CHECK(seenAfter(*g).points == doctest::Approx(1.0));
	g->queueParamValue(kGain, 0.6);
	REQUIRE(b.run(*g));
	Seen one = seenAfter(*g);
	CHECK(one.points == doctest::Approx(1.0)); // the default: a step, as the CLAP guest does
	CHECK(b.worstError(1.2) < 1e-6);

	g->setRampPoints(4);
	g->queueParamValue(kGain, 0.2); // 0.6 -> 0.2 over the 64-frame block: points at 0, 16, 32, 48
	REQUIRE(b.run(*g));
	Seen ramp = seenAfter(*g);
	CHECK(ramp.points == doctest::Approx(4.0));
	CHECK(ramp.second == doctest::Approx(0.6 + (0.2 - 0.6) * 2.0 / 4.0).epsilon(1e-9)); // the second step of four
	CHECK(ramp.secondAt == doctest::Approx(16.0));
	CHECK(b.worstError(0.4) < 1e-6); // the last point is the new value: that is what the block plays under this fixture
	g->queueParamValue(kGain, 0.2); // no change: one point, not a ramp that goes nowhere
	REQUIRE(b.run(*g));
	CHECK(seenAfter(*g).points == doctest::Approx(1.0));
}

TEST_CASE("a ramp starts where the plugin's own hand left the parameter") {
	auto g = open();
	REQUIRE(g->activate(48000.0, 256));
	g->setRampPoints(4);
	Block b;
	g->queueParamValue(kGain, 0.2);
	REQUIRE(b.run(*g));
	(void)seenAfter(*g);
	auto edit = hook<EditFn>("vst3_probe_edit");
	REQUIRE(edit(kGain, 0.8));
	REQUIRE(b.run(*g));
	(void)seenAfter(*g);
	g->queueParamValue(kGain, 1.0);
	REQUIRE(b.run(*g));
	const Seen s = seenAfter(*g);
	CHECK(s.points == doctest::Approx(4.0));
	CHECK(s.second == doctest::Approx(0.8 + 0.2 * 2.0 / 4.0).epsilon(1e-9)); // from 0.8, not from the 0.2 the host had sent
}

TEST_CASE("a plugin that keeps its handler past the guest and calls it from its own thread is ignored once the guest is gone") {
	static std::atomic<int> asked;
	asked = 0;
	HostRoads roads;
	roads.requestMainThread = [](void*) { asked.fetch_add(1); }; // every restart asks (the ring behind the edits fills and then asks no more)
	auto g = open(roads);
	auto* handler = static_cast<Steinberg::Vst::IComponentHandler*>(g->handlerForTest());
	REQUIRE(handler != nullptr);
	std::atomic<bool> stop {false};
	std::thread plugin([&] {
		while (!stop.load()) {
			handler->beginEdit(kGain);
			handler->performEdit(kGain, 0.5);
			handler->endEdit(kGain);
			handler->restartComponent(kParamValuesChanged);
		}
	});
	while (asked.load() < 1000) {
		std::this_thread::yield(); // the plugin's thread is at work while the guest lives
	}
	g.reset(); // the guest goes; the plugin still holds its handler
	const int atClose = asked.load();
	std::this_thread::sleep_for(std::chrono::milliseconds(60));
	CHECK(asked.load() == atClose); // from here on its calls do nothing
	stop = true;
	plugin.join();
	handler->release();
}

TEST_CASE("a single-component plugin (processor and controller in one object) is opened, driven, edited and saved") {
	auto g = openAt(FEATHERS_VST3_SINGLE_PATH);
	CHECK(g->isSingleComponent());
	CHECK(g->params().size() == 10);
	REQUIRE(g->activate(48000.0, 256));
	Block b;
	g->queueParamValue(kGain, 0.25);
	REQUIRE(b.run(*g));
	CHECK(b.worstError(0.5) < 1e-6);
	// the state is the one object's: the processor's part, and nothing of a controller's own
	std::vector<uint8_t> body;
	REQUIRE(g->saveState(body));
	REQUIRE(body.size() == 4 + 4 + 12 + 4);
	CHECK(body[4 + 4 + 12] == 0);
	auto h = openAt(FEATHERS_VST3_SINGLE_PATH);
	REQUIRE(h->loadState(body.data(), body.size()));
	double v = 0.0;
	REQUIRE(h->paramValue(kGain, &v));
	CHECK(v == doctest::Approx(0.25).epsilon(1e-12));
	REQUIRE(h->activate(48000.0, 256));
	REQUIRE(b.run(*h));
	CHECK(b.worstError(0.5) < 1e-6);
}

// THE SCANNER (what the directory lists): one entry per audio module, features in the words the directory already reads.
TEST_CASE("the VST3 scanner lists the audio module of a bundle, by class id, as an effect") {
	for (const char* path : {FEATHERS_VST3_PROBE_PATH, FEATHERS_VST3_MONO_PATH, FEATHERS_VST3_SINGLE_PATH}) {
		auto sc = makeVst3Scanner();
		std::vector<PluginInfo> out;
		std::string err;
		REQUIRE(sc->scan(path, &out, &err));
		REQUIRE(out.size() == 1); // the controller class of the split fixtures is not a plugin to offer
		CHECK(out[0].id.size() == 32);
		CHECK(std::all_of(out[0].id.begin(), out[0].id.end(), [](char c) { return std::isxdigit(static_cast<unsigned char>(c)) != 0; }));
		CHECK(!out[0].name.empty());
		CHECK(out[0].path == path);
		CHECK(std::find(out[0].features.begin(), out[0].features.end(), "audio-effect") != out[0].features.end());
		CHECK(std::find(out[0].features.begin(), out[0].features.end(), "instrument") == out[0].features.end());
	}
}

TEST_CASE("the VST3 scanner refuses what is not a bundle, with a reason") {
	namespace fs = std::filesystem;
	const fs::path dir = fs::temp_directory_path() / "feathers_vst3_scan_empty.vst3";
	std::error_code ec;
	fs::create_directories(dir, ec);
	auto sc = makeVst3Scanner();
	std::vector<PluginInfo> out;
	std::string err;
	CHECK(!sc->scan(dir.string(), &out, &err));
	CHECK(!err.empty());
	CHECK(out.empty());
	fs::remove_all(dir, ec);
}

TEST_CASE("sub-categories become the feature words the directory decides support from") {
	CHECK(vst3Features("Fx|Reverb") == std::vector<std::string> {"audio-effect", "reverb"});
	CHECK(vst3Features("Instrument|Synth") == std::vector<std::string> {"instrument", "synth"});
	CHECK(vst3Features("Fx|Instrument") == std::vector<std::string> {"audio-effect", "instrument"});
	CHECK(vst3Features("Analyzer") == std::vector<std::string> {"analyzer"});
	CHECK(vst3Features("").empty());
	CHECK(vst3Features("Fx|Fx") == std::vector<std::string> {"audio-effect"});
}

TEST_CASE("collecting VST3 files finds each bundle once, in order, and skips a folder that holds no binary") {
	namespace fs = std::filesystem;
	const fs::path root = fs::temp_directory_path() / "feathers_vst3_collect";
	std::error_code ec; // (no call here may throw: a Windows process cannot delete what it still maps)
	fs::remove_all(root, ec);
	fs::create_directories(root / "vendor" / "empty.vst3", ec);
	fs::create_directories(root / "notes", ec);
	const fs::path probes = fs::path(FEATHERS_VST3_PROBE_PATH).parent_path();
	std::vector<fs::path> found;
	collectVst3(probes, &found);
	REQUIRE(found.size() == 6); // the effect, its mono and single-component variants, the instrument, and the two with no declared category
	CHECK(std::is_sorted(found.begin(), found.end(), [](const fs::path& a, const fs::path& b) { return a.string() < b.string(); }));
	for (const fs::path& f : found) {
		CHECK(f.extension() == ".vst3");
	}
	std::vector<fs::path> none;
	collectVst3(root, &none);
	CHECK(none.empty());
	collectVst3(root / "absent", &none);
	CHECK(none.empty());
	fs::remove_all(root, ec);
}

#if !defined(_WIN32)
TEST_CASE("the VST3 search paths end with the entries of VST3_PATH") {
	setenv("VST3_PATH", "/a/b::/c/d", 1);
	const auto p = vst3SearchPaths();
	unsetenv("VST3_PATH");
	REQUIRE(p.size() >= 2);
	CHECK(p[p.size() - 2] == std::filesystem::path("/a/b"));
	CHECK(p.back() == std::filesystem::path("/c/d"));
	CHECK(vst3SearchPaths().size() == p.size() - 2);
}
#endif

// THE DIRECTORY WITH A SECOND FORMAT: a .vst3 bundle in a search path is found, read by the VST3 scanner, cached, offered and opened by its format and id; the CLAP road is as it was.
namespace {
namespace fs = std::filesystem;

struct DirRig {
	fs::path root;
	DirectoryPaths paths;
	DirRig(const char* name) {
		// A ROOT OF ITS OWN PER RUN AND RIG: a Windows process cannot delete a DLL it still maps (the loaded fixture copy stays mapped for the process's life), so a leftover is never reused or removed by name,
		// and nothing here throws (a destructor that throws ends the process).
		static int counter = 0;
		// the clock alone repeated between two test processes started together, which then shared a root (see test_clap_guest_notes' DirDesk): a random word of the OS's makes the name its own
		root = fs::temp_directory_path() / (std::string(name) + "_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "_" + std::to_string(std::random_device {}()) + "_" + std::to_string(counter++));
		std::error_code ec;
		fs::remove_all(root, ec);
		fs::create_directories(root / "plugins" / "vendor", ec);
		paths.cacheFile = root / "cache" / "scan.cache";
		paths.blocklistFile = root / "cache" / "block.txt";
		paths.sentinelFile = root / "cache" / "scan.sentinel";
		paths.searchPaths = {root / "plugins"};
	}
	~DirRig() {
		std::error_code ec;
		fs::remove_all(root, ec); // may leave a mapped DLL behind on Windows: the temporary directory is the system's to clear
	}
	std::string installProbe(const char* source = FEATHERS_VST3_PROBE_PATH) {
		const fs::path to = root / "plugins" / "vendor" / fs::path(source).filename();
		std::error_code ec;
		fs::copy(source, to, fs::copy_options::recursive, ec);
		INFO("copying the fixture: " << ec.message());
		REQUIRE(!ec);
		return to.string();
	}
};

class FakeClapScanner final : public FileScanner {
public:
	bool scan(const std::string& path, std::vector<PluginInfo>* out, std::string*) override {
		PluginInfo p;
		p.id = "fake.clap.id";
		p.name = "Fake";
		p.features = {"audio-effect"};
		p.path = path;
		out->push_back(p);
		return true;
	}
};
} // namespace

TEST_CASE("a .vst3 bundle in a search path is scanned, offered under its format, found by format and id, and read back from the cache without being opened again") {
	DirRig rig("feathers_vst3_dir_a");
	const std::string bundle = rig.installProbe();
	std::string id;
	{
		PluginDirectory d(rig.paths, std::make_unique<FakeClapScanner>());
		d.scan();
		const auto all = d.everything();
		REQUIRE(all.size() == 1);
		id = all[0].id;
		CHECK(all[0].format == "vst3");
		CHECK(all[0].supported);
		CHECK(all[0].path == bundle);
		CHECK(d.filesOffering("vst3", id) == std::vector<std::string> {bundle});
		CHECK(d.filesOffering("clap", id).empty()); // an id belongs to its format
		CHECK(d.filesOffering(id).empty());          // and the one-argument form is CLAP's
		REQUIRE(d.offered(false).size() == 1);
		CHECK(d.offered(false)[0].format == "vst3");
		CHECK(d.filesReadForTest() == 1);
	}
	PluginDirectory later(rig.paths, std::make_unique<FakeClapScanner>());
	later.load();
	REQUIRE(later.everything().size() == 1);
	CHECK(later.everything()[0].format == "vst3");
	CHECK(later.filesOffering("vst3", id) == std::vector<std::string> {bundle});
	later.scan();
	CHECK(later.filesReadForTest() == 0); // unchanged, so not opened again
}

TEST_CASE("a CLAP file beside a .vst3 bundle keeps its format and its scanner, and the two do not mix") {
	DirRig rig("feathers_vst3_dir_b");
	rig.installProbe();
	std::ofstream(rig.root / "plugins" / "x.clap") << "not a plugin, the fake scanner does not open it";
	PluginDirectory d(rig.paths, std::make_unique<FakeClapScanner>());
	d.scan();
	const auto all = d.everything();
	REQUIRE(all.size() == 2);
	size_t clap = 0, vst3 = 0;
	for (const PluginInfo& p : all) {
		clap += p.format == "clap" ? 1 : 0;
		vst3 += p.format == "vst3" ? 1 : 0;
	}
	CHECK(clap == 1);
	CHECK(vst3 == 1);
	CHECK(d.filesOffering("clap", "fake.clap.id").size() == 1);
	CHECK(d.filesOffering("vst3", "fake.clap.id").empty());
	// A CLAP cache line from before a second format existed (no format anywhere) is read as CLAP.
	PluginDirectory later(rig.paths, std::make_unique<FakeClapScanner>());
	later.load();
	size_t claps = 0;
	for (const PluginInfo& p : later.everything()) {
		claps += p.format == "clap" ? 1 : 0;
	}
	CHECK(claps == 1);
}

TEST_CASE("a plugin file is opened by its extension, and a file that does not hold the id is a failure") {
	DirRig rig("feathers_vst3_dir_c");
	const std::string bundle = rig.installProbe();
	std::vector<PluginInfo> found;
	std::string err;
	REQUIRE(makeVst3Scanner()->scan(bundle, &found, &err));
	REQUIRE(found.size() == 1);
	OpenResult r = openHostedPlugin(bundle, found[0].id, HostRoads {});
	REQUIRE(r.plugin != nullptr);
	CHECK(r.plugin->format() == "vst3");
	CHECK(r.plugin->pluginId() == found[0].id);
	CHECK(r.plugin->path() == bundle);
	OpenResult wrong = openHostedPlugin(bundle, "00000000000000000000000000000000", HostRoads {});
	CHECK(wrong.plugin == nullptr);
	CHECK(!wrong.error.empty());
	CHECK(formatHostable("clap"));
	CHECK(formatHostable("vst3"));
	CHECK(!formatHostable("au"));
}

TEST_CASE("a bundle changed after this process loaded it is reported stale, and one it never loaded is not") {
	DirRig rig("feathers_vst3_dir_d");
	const std::string bundle = rig.installProbe();
	CHECK(!Vst3Library::heldImageIsStale(bundle)); // never loaded
	std::vector<PluginInfo> found;
	std::string err;
	REQUIRE(makeVst3Scanner()->scan(bundle, &found, &err));
	CHECK(!Vst3Library::heldImageIsStale(bundle));
	const fs::path binary = Vst3Library::binaryOf(bundle);
	REQUIRE(!binary.empty());
	fs::last_write_time(binary, fs::last_write_time(binary) + std::chrono::hours(1));
	CHECK(Vst3Library::heldImageIsStale(bundle));
}

TEST_CASE("a value the host gave the processor is the controller's value too, read back without waiting for the main thread's beat") {
	for (const char* path : {FEATHERS_VST3_PROBE_PATH, FEATHERS_VST3_SINGLE_PATH}) {
		auto g = openAt(path);
		REQUIRE(g->activate(48000.0, 256));
		Block b;
		double v = 0.0;
		REQUIRE(g->paramValue(kGain, &v));
		CHECK(v == doctest::Approx(0.5));
		g->queueParamValue(kGain, 0.125);
		REQUIRE(b.run(*g));
		REQUIRE(g->paramValue(kGain, &v));
		CHECK(v == doctest::Approx(0.125).epsilon(1e-12)); // the controller followed what the processor was given
		g->queueParamValue(kGain, 0.75);
		REQUIRE(b.run(*g));
		g->onMainThread(); // and the beat's own visit finds nothing left to do
		REQUIRE(g->paramValue(kGain, &v));
		CHECK(v == doctest::Approx(0.75).epsilon(1e-12));
		std::vector<uint8_t> body;
		REQUIRE(g->saveState(body));
		auto h = openAt(path);
		REQUIRE(h->loadState(body.data(), body.size()));
		REQUIRE(h->paramValue(kGain, &v));
		CHECK(v == doctest::Approx(0.75).epsilon(1e-12));
	}
}

// WHAT THE DIRECTORY OWES A SECOND FORMAT (the review of its owner): a strict weak order over many rows, a cache read by a build that hosts less, old rows by extension, a bundle not walked into, and counts.
namespace {
class ManyScanner final : public FileScanner {
public:
	explicit ManyScanner(int n) : n_(n) {}
	bool scan(const std::string& path, std::vector<PluginInfo>* out, std::string*) override {
		for (int i = 0; i < n_; ++i) {
			PluginInfo p;
			p.id = "id" + std::string(i < 10 ? "0" : "") + std::to_string(i);
			p.name = "Name" + std::to_string(i % 5); // ties across ids and formats
			p.vendor = i % 2 == 0 ? "Even" : "Odd";
			p.features = {"audio-effect"};
			p.path = path;
			out->push_back(p);
		}
		return true;
	}

private:
	int n_;
};

struct HostableAgain {
	~HostableAgain() { setVst3HostableForTest(true); }
};
} // namespace

TEST_CASE("the offer over many rows with the same ids in both formats is in a strict weak order: name, vendor, id, format") {
	DirRig rig("feathers_vst3_dir_e");
	rig.installProbe();
	std::ofstream(rig.root / "plugins" / "x.clap") << "x";
	PluginDirectory d(rig.paths, std::make_unique<ManyScanner>(20));
	REQUIRE(d.setScannerFor(".vst3", std::make_unique<ManyScanner>(20)));
	d.scan();
	const auto offered = d.offered(false);
	REQUIRE(offered.size() == 40);
	CHECK(std::is_sorted(offered.begin(), offered.end(), [](const PluginInfo& a, const PluginInfo& b) {
		return std::tie(a.name, a.vendor, a.id, a.format) < std::tie(b.name, b.vendor, b.id, b.format);
	}));
	size_t clap = 0, vst3 = 0;
	for (const PluginInfo& p : offered) {
		clap += p.format == "clap" ? 1 : 0;
		vst3 += p.format == "vst3" ? 1 : 0;
	}
	CHECK(clap == 20);
	CHECK(vst3 == 20);
	CHECK(d.filesOffering("clap", "id03").size() == 1);
	CHECK(d.filesOffering("vst3", "id03").size() == 1);
}

TEST_CASE("rows written before there was a format are read by their extension, and a build that cannot host VST3 does not offer what it cannot open") {
	DirRig rig("feathers_vst3_dir_f");
	fs::create_directories(rig.paths.cacheFile.parent_path());
	const std::string a = (rig.root / "plugins" / "a.clap").string();
	const std::string b = (rig.root / "plugins" / "b.vst3").string();
	{
		std::ofstream out(rig.paths.cacheFile);
		out << "file\t" << a << "\t1\t1\t\n" << "plugin\tid.a\tA\tV\t1\taudio-effect\t1\t\t-\n";
		out << "file\t" << b << "\t1\t1\t\n" << "plugin\t0123456789ABCDEF0123456789ABCDEF\tB\tV\t1\taudio-effect\t1\t\t-\n";
	}
	const HostableAgain restore;
	{
		PluginDirectory d(rig.paths, std::make_unique<FakeClapScanner>());
		d.load();
		const auto all = d.everything();
		REQUIRE(all.size() == 2);
		CHECK(all[0].format == "clap");
		CHECK(all[1].format == "vst3");
		CHECK(all[0].supported);
		CHECK(all[1].supported);
		CHECK(d.offered(false).size() == 2);
	}
	setVst3HostableForTest(false);
	PluginDirectory d(rig.paths, std::make_unique<FakeClapScanner>());
	d.load();
	const auto all = d.everything();
	REQUIRE(all.size() == 2);
	CHECK(all[0].supported);
	CHECK(!all[1].supported);
	CHECK(all[1].note == "a plugin format this build cannot host");
	CHECK(d.offered(false).size() == 1);
	CHECK(d.offered(false)[0].format == "clap");
	CHECK(d.filesOffering("vst3", "0123456789ABCDEF0123456789ABCDEF").empty());
}

TEST_CASE("a folder's CLAP scan does not walk into a .vst3 bundle, and counts say what a first and a second scan opened and kept") {
	DirRig rig("feathers_vst3_dir_g");
	const std::string bundle = rig.installProbe();
	std::ofstream(fs::path(bundle) / "Contents" / "inner.clap") << "inside a bundle: not a plugin of the folder";
	std::ofstream(rig.root / "plugins" / "a.clap") << "a";
	std::ofstream(rig.root / "plugins" / "b.clap") << "b";
	PluginDirectory d(rig.paths, std::make_unique<FakeClapScanner>());
	d.scan();
	// FIRST SCAN: three files seen (a.clap, b.clap, the bundle; not inner.clap), all opened, none from the cache.
	CHECK(d.scanProgress().total == 3);
	CHECK(d.scanProgress().done == 3);
	CHECK(d.filesReadForTest() == 3);
	// SECOND SCAN: the same three seen, none opened, all from the cache.
	d.scan();
	CHECK(d.scanProgress().total == 3);
	CHECK(d.filesReadForTest() == 3);
	// ONE FILE CHANGED: it alone is opened again.
	std::ofstream(rig.root / "plugins" / "b.clap") << "bigger now";
	d.scan();
	CHECK(d.scanProgress().total == 3);
	CHECK(d.filesReadForTest() == 4);
}

// ---- NOTES: an instrument with no audio input and an event input bus (tests/fixtures/vst3_probe/instrument.cpp)
namespace {
struct NoteReport {
	uint32_t blocks, ons, offs, exprs, unsorted;
	int32_t numInputs, numSamples, held;
	int32_t lastOnPitch, lastOnChannel, lastOnNoteId, lastOnOffset;
	float lastOnVelocity;
	int32_t lastOffPitch, lastOffChannel, lastOffNoteId, lastOffOffset;
	int32_t lastExprType, lastExprNoteId;
	double lastExprValue;
	int32_t maxOffset;
	int32_t eventsInBlock;
};
NoteReport reportOfInstrument() {
	NoteReport r {};
	hookAt<void (*)(NoteReport*)>(FEATHERS_VST3_INSTRUMENT_PATH, "vst3_probe_note_report")(&r);
	return r;
}
void resetInstrumentReport() { hookAt<void (*)()>(FEATHERS_VST3_INSTRUMENT_PATH, "vst3_probe_note_reset")(); }

HostedPlugin::HostNote on(int key, double velocity, uint32_t offset = 0, int id = -1, int channel = 0) {
	HostedPlugin::HostNote n;
	n.kind = HostedPlugin::HostNote::Kind::On;
	n.key = static_cast<int16_t>(key);
	n.velocity = velocity;
	n.offset = offset;
	n.noteId = id;
	n.channel = static_cast<int16_t>(channel);
	return n;
}
HostedPlugin::HostNote off(int key, uint32_t offset = 0, int id = -1, int channel = 0, HostedPlugin::HostNote::Kind kind = HostedPlugin::HostNote::Kind::Off) {
	HostedPlugin::HostNote n = on(key, 0.0, offset, id, channel);
	n.kind = kind;
	return n;
}

struct Inst {
	std::unique_ptr<Vst3Guest> g;
	std::vector<float> l, r;
	explicit Inst(int maxFrames = 256, int frames = 256) : l(static_cast<size_t>(frames)), r(static_cast<size_t>(frames)) {
		resetInstrumentReport();
		g = openAt(FEATHERS_VST3_INSTRUMENT_PATH);
		REQUIRE(g->activate(48000.0, maxFrames));
	}
	bool run() {
		std::fill(l.begin(), l.end(), 0.0f);
		std::fill(r.begin(), r.end(), 0.0f);
		return g->processStereo(l.data(), r.data(), static_cast<int>(l.size()));
	}
};
} // namespace

namespace {
// what a factory that lists a class with no "Fx" and no "Instrument" is read as: from its buses
PluginInfo scannedOnly(const char* path) {
	std::vector<PluginInfo> found;
	std::string err;
	REQUIRE_MESSAGE(makeVst3Scanner()->scan(path, &found, &err), err);
	REQUIRE(found.size() == 1);
	return found[0];
}
bool hasFeature(const PluginInfo& p, const char* f) { return std::find(p.features.begin(), p.features.end(), f) != p.features.end(); }
} // namespace

TEST_CASE("a VST3 class whose sub-categories name neither Fx nor Instrument is decided by its buses: audio in and out is an effect") {
	Vst3BundleInfo info;
	std::string err;
	REQUIRE_MESSAGE(scanVst3Bundle(FEATHERS_VST3_NOCAT_PATH, &info, &err), err);
	const Vst3ClassInfo* proc = nullptr;
	for (const auto& c : info.classes) {
		if (c.isAudioModule()) {
			proc = &c;
		}
	}
	REQUIRE(proc != nullptr);
	CHECK(proc->subCategories == "Fx"); // the factory said "": the word is the host's reading of the buses
	CHECK(proc->isEffect());
	const PluginInfo p = scannedOnly(FEATHERS_VST3_NOCAT_PATH);
	CHECK(hasFeature(p, "audio-effect"));
	CHECK_FALSE(hasFeature(p, "instrument"));
	auto g = openAt(FEATHERS_VST3_NOCAT_PATH);
	CHECK_FALSE(g->isInstrumentClass());
	CHECK(g->hasAudioInput());
}

TEST_CASE("a VST3 class with only a style word and an event input, an audio output and no audio input is an instrument, the style word kept") {
	Vst3BundleInfo info;
	std::string err;
	REQUIRE_MESSAGE(scanVst3Bundle(FEATHERS_VST3_INSTRUMENT_NOCAT_PATH, &info, &err), err);
	const Vst3ClassInfo* proc = nullptr;
	for (const auto& c : info.classes) {
		if (c.isAudioModule()) {
			proc = &c;
		}
	}
	REQUIRE(proc != nullptr);
	CHECK(proc->subCategories == "Instrument|Synth");
	CHECK_FALSE(proc->isEffect());
	const PluginInfo p = scannedOnly(FEATHERS_VST3_INSTRUMENT_NOCAT_PATH);
	CHECK(hasFeature(p, "instrument"));
	CHECK(hasFeature(p, "synth"));
	CHECK_FALSE(hasFeature(p, "audio-effect"));
	auto g = openAt(FEATHERS_VST3_INSTRUMENT_NOCAT_PATH);
	CHECK(g->isInstrumentClass());
	CHECK_FALSE(g->hasAudioInput());
}

TEST_CASE("a VST3 class that declares its category is read as declared, whatever its buses") {
	Vst3BundleInfo info;
	std::string err;
	REQUIRE_MESSAGE(scanVst3Bundle(FEATHERS_VST3_INSTRUMENT_PATH, &info, &err), err);
	for (const auto& c : info.classes) {
		if (c.isAudioModule()) {
			CHECK(c.subCategories == "Instrument|Synth"); // no word added in front of a declared one
		}
	}
}

TEST_CASE("a VST3 instrument says so, has no audio input, and takes notes once active") {
	auto g = openAt(FEATHERS_VST3_INSTRUMENT_PATH);
	CHECK(g->isInstrumentClass());
	CHECK(!g->hasAudioInput());
	CHECK(!g->takesNotes()); // known after activate
	REQUIRE(g->activate(48000.0, 256));
	CHECK(g->takesNotes());
	CHECK(g->channels(true) == 0);
	CHECK(g->channels(false) == 2);
	g->deactivate();
	CHECK(!g->takesNotes());
	// an effect is none of that
	auto fx = open();
	CHECK(!fx->isInstrumentClass());
	CHECK(fx->hasAudioInput());
	REQUIRE(fx->activate(48000.0, 256));
	CHECK(!fx->takesNotes());
	CHECK(!fx->queueNote(on(60, 1.0)));
}

TEST_CASE("a note starts and ends at the sample offset it was queued at, with its channel, key, id and velocity") {
	Inst i;
	REQUIRE(i.g->queueNote(on(60, 0.5, 100, 7, 3)));
	REQUIRE(i.run());
	NoteReport r = reportOfInstrument();
	CHECK(r.ons == 1);
	CHECK(r.lastOnPitch == 60);
	CHECK(r.lastOnChannel == 3);
	CHECK(r.lastOnNoteId == 7);
	CHECK(r.lastOnOffset == 100);
	CHECK(r.lastOnVelocity == doctest::Approx(0.5f));
	CHECK(r.numInputs == 0); // the plugin said it has no audio input: it is handed none
	CHECK(r.eventsInBlock == 1);
	CHECK(i.g->eventsInLastBlock() >= 1);
	for (int k = 0; k < 256; ++k) {
		CAPTURE(k);
		CHECK(i.l[static_cast<size_t>(k)] == (k < 100 ? 0.0f : 0.125f)); // 0.25 x velocity x 2 x Level 0.5
		CHECK(i.r[static_cast<size_t>(k)] == i.l[static_cast<size_t>(k)]);
	}
	CHECK(i.g->heldNotes() == 1);
	REQUIRE(i.g->queueNote(off(60, 50, 7, 3)));
	REQUIRE(i.run());
	r = reportOfInstrument();
	CHECK(r.offs == 1);
	CHECK(r.lastOffNoteId == 7);
	CHECK(r.lastOffPitch == 60);
	CHECK(r.lastOffChannel == 3);
	CHECK(r.lastOffOffset == 50);
	for (int k = 0; k < 256; ++k) {
		CAPTURE(k);
		CHECK(i.l[static_cast<size_t>(k)] == (k < 50 ? 0.125f : 0.0f));
	}
	CHECK(i.g->heldNotes() == 0);
	CHECK(i.g->heldNotesShown() == 0);
	CHECK(r.unsorted == 0);
}

TEST_CASE("an end that names less than a whole note ends every held note it matches, a choke is an end, and a start with velocity 0 is an end") {
	Inst i;
	REQUIRE(i.g->queueNote(on(60, 0.5, 0, 1, 0)));
	REQUIRE(i.g->queueNote(on(64, 0.5, 0, 2, 0)));
	REQUIRE(i.g->queueNote(on(67, 0.5, 0, 3, 1)));
	REQUIRE(i.run());
	CHECK(i.g->heldNotes() == 3);
	CHECK(reportOfInstrument().held == 3);
	// every note on channel 0, any key and id
	REQUIRE(i.g->queueNote(off(-1, 10, -1, 0)));
	CHECK(i.g->heldNotes() == 1);
	REQUIRE(i.run());
	NoteReport r = reportOfInstrument();
	CHECK(r.offs == 2);
	CHECK(r.held == 1);
	// a choke of what is left, by id
	REQUIRE(i.g->queueNote(off(-1, 0, 3, -1, HostedPlugin::HostNote::Kind::Choke)));
	REQUIRE(i.run());
	CHECK(reportOfInstrument().held == 0);
	CHECK(i.g->heldNotes() == 0);
	// a start with velocity 0 ends a note
	REQUIRE(i.g->queueNote(on(72, 0.5, 0, 9, 0)));
	REQUIRE(i.g->queueNote(on(72, 0.0, 5, 9, 0)));
	REQUIRE(i.run());
	CHECK(reportOfInstrument().held == 0);
	CHECK(i.g->heldNotes() == 0);
	CHECK(i.l[255] == 0.0f);
	CHECK(reportOfInstrument().unsorted == 0);
}

TEST_CASE("a note expression reaches the plugin as VST3's, by note id, in VST3's range; one the format cannot say is refused") {
	Inst i;
	REQUIRE(i.g->queueNote(on(60, 0.5, 0, 5, 0)));
	HostedPlugin::HostNote tune;
	tune.kind = HostedPlugin::HostNote::Kind::Expression;
	tune.noteId = 5;
	tune.expressionId = 2; // CLAP's tuning, in semitones
	tune.value = 12.0;
	tune.offset = 4;
	REQUIRE(i.g->queueNote(tune));
	REQUIRE(i.run());
	NoteReport r = reportOfInstrument();
	CHECK(r.exprs == 1);
	CHECK(r.lastExprType == 2);
	CHECK(r.lastExprNoteId == 5);
	CHECK(r.lastExprValue == doctest::Approx(12.0 / 240.0 + 0.5).epsilon(1e-12));
	// no id: found by key and channel among the held
	HostedPlugin::HostNote pan;
	pan.kind = HostedPlugin::HostNote::Kind::Expression;
	pan.noteId = -1;
	pan.key = 60;
	pan.channel = 0;
	pan.expressionId = 1;
	pan.value = 0.25;
	REQUIRE(i.g->queueNote(pan));
	REQUIRE(i.run());
	r = reportOfInstrument();
	CHECK(r.lastExprType == 1);
	CHECK(r.lastExprNoteId == 5);
	CHECK(r.lastExprValue == 0.25);
	// CLAP's pressure has no VST3 note expression; and an expression for a note nobody holds has nowhere to go
	HostedPlugin::HostNote pressure = pan;
	pressure.expressionId = 6;
	CHECK(!i.g->queueNote(pressure));
	HostedPlugin::HostNote stray = pan;
	stray.key = 99;
	CHECK(!i.g->queueNote(stray));
}

TEST_CASE("a long call is cut into blocks and each takes the notes that fall in it, at its own offsets; one queued past the end lands on the last sample") {
	Inst i(64, 256);
	REQUIRE(i.g->queueNote(on(60, 0.5, 200, 1, 0)));
	REQUIRE(i.run());
	NoteReport r = reportOfInstrument();
	CHECK(r.blocks == 4);
	CHECK(r.ons == 1);
	CHECK(r.lastOnOffset == 200 - 192); // in the fourth block, at 8
	CHECK(i.l[199] == 0.0f);
	CHECK(i.l[200] == 0.125f);
	REQUIRE(i.g->queueNote(on(62, 0.5, 400, 2, 0)));
	REQUIRE(i.run());
	r = reportOfInstrument();
	CHECK(r.ons == 2);
	CHECK(r.lastOnOffset == 63); // past the call's end: the last sample of its last block
}

TEST_CASE("releaseNotes ends every note the plugin was told of, and forgets a start that was still waiting") {
	Inst i;
	REQUIRE(i.g->queueNote(on(60, 0.5, 0, 1, 0)));
	REQUIRE(i.g->queueNote(on(64, 0.5, 0, 2, 0)));
	REQUIRE(i.run());
	REQUIRE(i.g->queueNote(on(67, 0.5, 0, 3, 0))); // waiting: the plugin has not heard it
	CHECK(i.g->heldNotes() == 3);
	i.g->releaseNotes();
	CHECK(i.g->heldNotes() == 0);
	CHECK(i.g->heldNotesShown() == 0);
	REQUIRE(i.run());
	const NoteReport r = reportOfInstrument();
	CHECK(r.ons == 2); // the waiting start never reached it
	CHECK(r.offs == 2); // the two it was told of, ended
	CHECK(r.held == 0);
	CHECK(i.l[10] == 0.0f);
}

TEST_CASE("the note road allocates nothing, and keeps room for ends: starts stop being taken before the list is full, a held note beyond the table is not started") {
	Inst i;
	g_news = 0;
	g_watch = true;
	for (int k = 0; k < 10; ++k) {
		(void)i.g->queueNote(on(40 + k, 0.5, static_cast<uint32_t>(k), k, 0));
	}
	(void)i.run();
	for (int k = 0; k < 10; ++k) {
		(void)i.g->queueNote(off(40 + k, static_cast<uint32_t>(k), k, 0));
	}
	(void)i.run();
	i.g->releaseNotes();
	g_watch = false;
	CHECK(g_news.load() == 0);
	// room: 192 starts are taken (256 less the 64 kept for ends), the next is dropped and counted; an end still fits
	int taken = 0;
	for (int k = 0; k < 400; ++k) {
		taken += i.g->queueNote(on(k % 128, 0.5, 0, 1000 + k, k / 128)) ? 1 : 0;
	}
	CHECK(taken <= 128); // the table of held notes is the limit here: 128
	CHECK(i.g->heldNotes() == 128);
	CHECK(i.g->notesDropped() > 0);
	CHECK(i.g->queueNote(off(0, 0, 1000, 0)));
	// THE LIST'S OWN ROOM: the same note started again and again is one held note but a queued event each time; 192 are taken (256 less the 64 an end can always use), the rest dropped and counted, and an end still fits
	Inst j;
	int starts = 0;
	for (int k = 0; k < 300; ++k) {
		starts += j.g->queueNote(on(60, 0.5, 0, 1, 0)) ? 1 : 0;
	}
	CHECK(starts == 192);
	CHECK(j.g->notesDropped() == 108);
	CHECK(j.g->queueNote(off(60, 0, 1, 0)));
}

// ---- THE EDITOR: the fixture's view has no window; the host's frame is exercised through a recording of the roads it uses (resize, a run loop's descriptors and timers)
namespace {
struct ViewReport {
	uint32_t created, attached, removed, frameSet, frameCleared, onSizeCalls, checkCalls, scaleCalls, timerTicks, fdEvents;
	uint64_t parent;
	int32_t typeX11, runLoopFound, w, h;
	double scale;
};
ViewReport viewReport() {
	ViewReport r {};
	hookAt<void (*)(ViewReport*)>(FEATHERS_VST3_PROBE_PATH, "vst3_probe_view_report")(&r);
	return r;
}
void viewReset() { hookAt<void (*)()>(FEATHERS_VST3_PROBE_PATH, "vst3_probe_view_reset")(); }

struct Loop {
	std::vector<int> fdsAdded, fdsRemoved;
	std::vector<uint32_t> timersAdded, timersRemoved, periods;
	std::vector<std::pair<uint32_t, uint32_t>> resizes;
	bool takeResize = true;
	uint32_t nextTimer = 100;
	HostRoads roads() {
		HostRoads r;
		r.ctx = this;
		r.registerFd = [](void* c, int fd, uint32_t flags) {
			static_cast<Loop*>(c)->fdsAdded.push_back(fd);
			return flags == 1u;
		};
		r.unregisterFd = [](void* c, int fd) { static_cast<Loop*>(c)->fdsRemoved.push_back(fd); };
		r.registerTimer = [](void* c, uint32_t period) {
			auto* l = static_cast<Loop*>(c);
			l->periods.push_back(period);
			l->timersAdded.push_back(l->nextTimer);
			return l->nextTimer++;
		};
		r.unregisterTimer = [](void* c, uint32_t id) { static_cast<Loop*>(c)->timersRemoved.push_back(id); };
		r.guiRequestResize = [](void* c, uint32_t w, uint32_t h) {
			auto* l = static_cast<Loop*>(c);
			l->resizes.emplace_back(w, h);
			return l->takeResize;
		};
		return r;
	}
};
} // namespace

TEST_CASE("an editor is offered when the plugin has a view for this platform, and not when it has none") {
	Loop loop;
	CHECK(openAt(FEATHERS_VST3_PROBE_PATH, loop.roads())->guiKind() == HostedPlugin::GuiKind::Embedded);
	CHECK(openAt(FEATHERS_VST3_SINGLE_PATH)->guiKind() == HostedPlugin::GuiKind::None);
	CHECK(openAt(FEATHERS_VST3_INSTRUMENT_PATH)->guiKind() == HostedPlugin::GuiKind::None);
	CHECK(!openAt(FEATHERS_VST3_PROBE_PATH)->guiOpenFloating(0, 1.0)); // VST3 has no floating editor
}

TEST_CASE("an editor opens in the window it is given, at the scale it is told, with the host's frame and run loop; its size is the plugin's own") {
	viewReset();
	Loop loop;
	auto g = openAt(FEATHERS_VST3_PROBE_PATH, loop.roads());
	uint32_t w = 0, h = 0;
	REQUIRE(g->guiOpen(0x4242, 1.5, &w, &h));
	CHECK(g->guiOpen());
#if defined(__APPLE__)
	CHECK(w == 320); // a macOS editor is sized in points and the system scales it: the plugin is NOT told the scale (the SDK's interface is for platforms where it cannot learn it)
	CHECK(h == 200);
#else
	CHECK(w == 480); // 320 x 1.5: the scale reached it before it was attached
	CHECK(h == 300);
#endif
	const ViewReport r = viewReport();
	CHECK(r.attached == 1);
	CHECK(r.parent == 0x4242);
#if defined(__linux__)
	CHECK(r.typeX11 == 1);
#else
	CHECK(r.typeX11 == 0); // this platform's own parent type is the one it was attached with
#endif
#if defined(__APPLE__)
	CHECK(r.scaleCalls == 0);
#else
	CHECK(r.scaleCalls == 1);
	CHECK(r.scale == doctest::Approx(1.5));
#endif
	CHECK(r.frameSet == 1);
#if defined(__linux__)
	CHECK(r.runLoopFound == 1); // the frame the plugin was given is also the run loop
	REQUIRE(loop.fdsAdded.size() == 1);
	CHECK(loop.fdsAdded[0] >= 0);
	REQUIRE(loop.timersAdded.size() == 1);
	CHECK(loop.periods[0] == 10);
#endif
	// a second open of an open editor is refused
	CHECK(!g->guiOpen(0x4343, 1.0, &w, &h));
	g->guiClose();
	CHECK(!g->guiOpen());
}

#if defined(__linux__)
TEST_CASE("the plugin's descriptors and timers are called back through the host's loop, and given back when the editor closes") {
	viewReset();
	Loop loop;
	auto g = openAt(FEATHERS_VST3_PROBE_PATH, loop.roads());
	uint32_t w = 0, h = 0;
	REQUIRE(g->guiOpen(1, 1.0, &w, &h));
	REQUIRE(loop.fdsAdded.size() == 1);
	REQUIRE(loop.timersAdded.size() == 1);
	// the host's loop sees its descriptor ready and says so
	CHECK(hookAt<int (*)()>(FEATHERS_VST3_PROBE_PATH, "vst3_probe_view_poke")() == 1);
	g->onFd(loop.fdsAdded[0], 1);
	CHECK(viewReport().fdEvents == 1);
	g->onFd(loop.fdsAdded[0] + 1000, 1); // a descriptor nobody registered
	CHECK(viewReport().fdEvents == 1);
	g->onTimer(loop.timersAdded[0]);
	g->onTimer(loop.timersAdded[0]);
	g->onTimer(loop.timersAdded[0] + 50); // a timer nobody registered
	CHECK(viewReport().timerTicks == 2);
	// closing: the plugin unregistered in removed(), and the host's roads were told, once each
	g->guiClose();
	CHECK(viewReport().removed == 1);
	CHECK(viewReport().frameCleared == 1);
	CHECK(loop.fdsRemoved == loop.fdsAdded);
	CHECK(loop.timersRemoved == loop.timersAdded);
	// nothing is called after it
	g->onFd(loop.fdsAdded[0], 1);
	g->onTimer(loop.timersAdded[0]);
	CHECK(viewReport().fdEvents == 1);
	CHECK(viewReport().timerTicks == 2);
}
#endif

TEST_CASE("a size the plugin asks for reaches the host's resize road and, when taken, the plugin's own onSize; a refusal leaves it as it was") {
	viewReset();
	Loop loop;
	auto g = openAt(FEATHERS_VST3_PROBE_PATH, loop.roads());
	uint32_t w = 0, h = 0;
	REQUIRE(g->guiOpen(1, 1.0, &w, &h));
	const uint32_t told = viewReport().onSizeCalls; // opening tells the view the size it reported, once (a view that sizes its window at attach needs it)
	CHECK(told == 1);
	const auto resize = hookAt<int (*)(int, int)>(FEATHERS_VST3_PROBE_PATH, "vst3_probe_view_resize");
	CHECK(resize(500, 300) == static_cast<int>(Steinberg::kResultTrue));
	REQUIRE(loop.resizes.size() == 1);
	CHECK(loop.resizes[0] == std::make_pair(500u, 300u));
	CHECK(viewReport().w == 500);
	CHECK(viewReport().h == 300);
	CHECK(viewReport().onSizeCalls == told + 1);
	loop.takeResize = false;
	CHECK(resize(640, 480) == static_cast<int>(Steinberg::kResultFalse));
	CHECK(loop.resizes.size() == 2);
	CHECK(viewReport().w == 500); // not told, so not changed
	CHECK(viewReport().onSizeCalls == told + 1);
	g->guiClose();
	CHECK(resize(300, 300) == -2); // the view is gone
}

TEST_CASE("the host's own size and scale changes go through the plugin's constraint and are answered with the size it took") {
	viewReset();
	Loop loop;
	auto g = openAt(FEATHERS_VST3_PROBE_PATH, loop.roads());
	uint32_t w = 0, h = 0;
	REQUIRE(g->guiOpen(1, 1.0, &w, &h));
	CHECK(g->guiCanResize());
	uint32_t rw = 2000, rh = 2000; // more than it takes: the plugin's constraint is 800 x 600
	REQUIRE(g->guiSetSize(&rw, &rh));
	CHECK(rw == 800);
	CHECK(rh == 600);
	CHECK(viewReport().w == 800);
	CHECK(viewReport().checkCalls == 1);
	rw = 10;
	rh = 10; // and less than it takes: 100 x 100
	REQUIRE(g->guiSetSize(&rw, &rh));
	CHECK(rw == 100);
	CHECK(rh == 100);
	uint32_t sw = 0, sh = 0;
#if defined(__APPLE__)
	CHECK_FALSE(g->guiRescale(2.0, &sw, &sh)); // a Cocoa view is scaled by the system: nothing to tell the plugin
	CHECK(viewReport().scaleCalls == 0);
#else
	REQUIRE(g->guiRescale(2.0, &sw, &sh));
	CHECK(sw == 640);
	CHECK(sh == 400);
	CHECK(viewReport().scale == doctest::Approx(2.0));
#endif
}

TEST_CASE("a guest destroyed with its editor open takes the editor down first, and a frame the plugin kept does nothing") {
	viewReset();
	Loop loop;
	{
		auto g = openAt(FEATHERS_VST3_PROBE_PATH, loop.roads());
		uint32_t w = 0, h = 0;
		REQUIRE(g->guiOpen(1, 1.0, &w, &h));
	}
	CHECK(viewReport().removed == 1);
	CHECK(viewReport().frameCleared == 1);
#if defined(__linux__)
	CHECK(loop.fdsRemoved.size() == 1);
	CHECK(loop.timersRemoved.size() == 1);
#endif
}

TEST_CASE("the host says the size of the window once the frame has reached it: the view's onSize again, with the size given; nothing with no editor open") {
	viewReset();
	auto g = openAt(FEATHERS_VST3_PROBE_PATH);
	g->guiFrameSized(111, 99);
	CHECK(viewReport().onSizeCalls == 0); // no editor: nothing to tell
	uint32_t w = 0, h = 0;
	REQUIRE(g->guiOpen(1, 1.0, &w, &h));
	const uint32_t atOpen = viewReport().onSizeCalls;
	g->guiFrameSized(w, h);
	ViewReport r = viewReport();
	CHECK(r.onSizeCalls == atOpen + 1);
	CHECK(r.w == static_cast<int32_t>(w));
	CHECK(r.h == static_cast<int32_t>(h));
	g->guiFrameSized(333, 222);
	r = viewReport();
	CHECK(r.onSizeCalls == atOpen + 2);
	CHECK(r.w == 333); // the size is the one given, not remembered
	CHECK(r.h == 222);
	g->guiClose();
}

TEST_CASE("the host's scale changed again and again with the editor open: where the platform has the call the plugin is told each time and its size follows; on macOS it is told nothing, nothing is resized, and the editor closes clean") {
	viewReset();
	auto g = openAt(FEATHERS_VST3_PROBE_PATH);
	uint32_t w = 0, h = 0;
	REQUIRE(g->guiOpen(1, 1.0, &w, &h));
	const ViewReport open = viewReport();
	for (const double scale : { 2.0, 1.0, 1.5, 2.0 }) {
		CAPTURE(scale);
		uint32_t rw = 7, rh = 7;
#if defined(__APPLE__)
		CHECK_FALSE(g->guiRescale(scale, &rw, &rh)); // nothing to tell it: the system scales a Cocoa view
		CHECK(rw == 7); // and no size is given back for the frame to follow
		CHECK(rh == 7);
#else
		REQUIRE(g->guiRescale(scale, &rw, &rh));
		CHECK(rw == static_cast<uint32_t>(std::lround(320.0 * scale)));
		CHECK(rh == static_cast<uint32_t>(std::lround(200.0 * scale)));
#endif
		const ViewReport r = viewReport();
#if defined(__APPLE__)
		CHECK(r.scaleCalls == open.scaleCalls);
		CHECK(r.onSizeCalls == open.onSizeCalls); // not resized either
		CHECK(r.checkCalls == open.checkCalls);
#else
		CHECK(r.scaleCalls > open.scaleCalls);
#endif
	}
	CHECK(g->guiOpen());
	g->guiClose();
	CHECK(viewReport().removed == 1);
	CHECK(viewReport().frameCleared == 1);
}

TEST_CASE("an editor reopens after it was closed, as a new view") {
	viewReset();
	Loop loop;
	auto g = openAt(FEATHERS_VST3_PROBE_PATH, loop.roads());
	uint32_t w = 0, h = 0;
	REQUIRE(g->guiOpen(1, 1.0, &w, &h));
	g->guiClose();
	REQUIRE(g->guiOpen(2, 1.0, &w, &h));
	const ViewReport r = viewReport();
	CHECK(r.created >= 2);
	CHECK(r.attached == 2);
	CHECK(r.removed == 1);
	CHECK(r.parent == 2);
	g->guiClose();
}

// A REAL VST3 INSTRUMENT (named by FEATHERS_VST3_REAL_INSTRUMENT: the path of a .vst3 bundle; nothing is opened without it): what the fixture cannot tell, how a stranger's synth answers the note road and the state.
TEST_CASE("a real VST3 instrument takes notes, sounds, releases, and keeps its state (FEATHERS_VST3_REAL_INSTRUMENT)") {
	const char* path = std::getenv("FEATHERS_VST3_REAL_INSTRUMENT");
	if (path == nullptr || *path == '\0') {
		MESSAGE("FEATHERS_VST3_REAL_INSTRUMENT is not set: no real plugin was opened");
		return;
	}
	auto g = openAt(path);
	MESSAGE("opened " << g->displayName() << ": instrument class " << g->isInstrumentClass() << ", audio input " << g->hasAudioInput() << ", params " << g->params().size() << ", single component " << g->isSingleComponent());
	CHECK(g->isInstrumentClass());
	REQUIRE(g->activate(48000.0, 512));
	REQUIRE(g->takesNotes());
	std::vector<float> l(512), r(512);
	const auto block = [&](bool* any) {
		std::fill(l.begin(), l.end(), 0.0f);
		std::fill(r.begin(), r.end(), 0.0f);
		REQUIRE(g->processStereo(l.data(), r.data(), 512));
		float peak = 0.0f;
		for (size_t i = 0; i < l.size(); ++i) {
			peak = std::max({peak, std::fabs(l[i]), std::fabs(r[i])});
		}
		if (any != nullptr) {
			*any = peak > 1e-6f;
		}
		return peak;
	};
	bool sounding = false;
	float peakWhileHeld = 0.0f;
	REQUIRE(g->queueNote(on(60, 0.8, 100, 1, 0)));
	for (int i = 0; i < 40; ++i) {
		peakWhileHeld = std::max(peakWhileHeld, block(&sounding));
	}
	MESSAGE("peak while held: " << peakWhileHeld);
	CHECK(peakWhileHeld > 1e-4f);
	CHECK(g->heldNotes() == 1);
	HostedPlugin::HostNote end = off(60, 0, 1, 0);
	REQUIRE(g->queueNote(end));
	float peakAfter = 1.0f;
	for (int i = 0; i < 400 && peakAfter > 1e-6f; ++i) { // its release, however long it takes within about four seconds
		peakAfter = block(&sounding);
	}
	MESSAGE("peak after the release: " << peakAfter);
	CHECK(g->heldNotes() == 0);
	std::vector<uint8_t> body;
	REQUIRE(g->saveState(body));
	MESSAGE("state: " << body.size() << " bytes");
	CHECK(body.size() > 16);
	auto h = openAt(path);
	CHECK(h->loadState(body.data(), body.size()));
	std::vector<uint8_t> again;
	REQUIRE(h->saveState(again));
	CHECK(again.size() > 16);
}


// ================================================================================================================================================================================================
// THE OPT-IN TABLE OVER VST3 (param-mod-display, DRAFT / ALPHA): the host context given to the component and the controller, and the editor's frame, answer one more interface by its raw id; the table is the host's
// v1 table. The fixture asks the way a plugin would and calls through the table; each answer is compared with what the host's fake device published.
// ================================================================================================================================================================================================
namespace {
struct OptInReport {
	int32_t asked[3], found[3], wrongFound[3];
	uint32_t tableSize[3];
};
constexpr int kComponent = 0, kController = 1, kFrameAsked = 2;
OptInReport optinReport() {
	OptInReport r {};
	hookAt<void (*)(OptInReport*)>(FEATHERS_VST3_PROBE_PATH, "vst3_probe_optin_report")(&r);
	return r;
}
void optinReset() { hookAt<void (*)()>(FEATHERS_VST3_PROBE_PATH, "vst3_probe_optin_reset")(); }

/// THE HOST'S DEVICE, FAKED: what it published (a record per id, the colours, the generation), and what the plugin's calls did to it.
struct Published : Loop { // (the editor roads of Loop, with the display roads of a fake device on top)
	static Published* of(void* c) { return static_cast<Published*>(static_cast<Loop*>(c)); }
	std::atomic<uint64_t> generation {5};
	std::map<uint32_t, optin_param_mod_display> records;
	optin_param_mod_display_colors colors {};
	std::atomic<bool> assigning {false};
	std::atomic<int> gets {0};
	std::mutex mutex;
	std::vector<uint32_t> clicks, draws;
	std::vector<std::tuple<uint32_t, uint32_t, double>> drags;
	Published() {
		optin_param_mod_display gain {};
		gain.size = sizeof(gain);
		gain.flags = OPTIN_PARAM_MOD_DISPLAY_MAPPED | OPTIN_PARAM_MOD_DISPLAY_MODULATED;
		gain.reach_lo = -0.25;
		gain.reach_hi = 0.5;
		gain.reach_lo_norm = -0.25;
		gain.reach_hi_norm = 0.5;
		gain.host_control = -1;
		gain.value_flags = OPTIN_PARAM_MOD_DISPLAY_HAS_BASE | OPTIN_PARAM_MOD_DISPLAY_HAS_LIVE_OFFSET;
		gain.base = 0.625;
		gain.live_offset = 0.125;
		records[kGain] = gain;
		optin_param_mod_display mode {};
		mode.size = sizeof(mode);
		mode.flags = OPTIN_PARAM_MOD_DISPLAY_ASSIGNING | OPTIN_PARAM_MOD_DISPLAY_ASSIGNABLE;
		mode.host_control = -1;
		records[kMode] = mode;
		colors.size = sizeof(colors);
		colors.mapped = {1, 2, 3, 0};
		colors.modulated = {4, 5, 6, 0};
		colors.armed = {7, 8, 9, 0};
		colors.left = {10, 11, 12, 0};
		colors.right = {13, 14, 15, 0};
	}
	HostRoads roads(bool full = true) {
		HostRoads r = Loop::roads();
		if (!full) {
			return r;
		}
		r.modDisplayGeneration = [](void* c) -> uint64_t { return of(c)->generation.load(); };
		r.modDisplayGet = [](void* c, uint32_t id, optin_param_mod_display* out) { return of(c)->fill(id, out); };
		r.modDisplayGetMany = [](void* c, const uint32_t* ids, size_t n, optin_param_mod_display* out) {
			for (size_t i = 0; i < n; ++i) {
				of(c)->fill(ids[i], &out[i]);
			}
			return true;
		};
		r.modDisplayColors = [](void* c, optin_param_mod_display_colors* out) {
			*out = of(c)->colors;
			return true;
		};
		r.modDisplayAssignClick = [](void* c, uint32_t id) {
			auto* p = of(c);
			if (!p->assigning.load()) {
				return false;
			}
			const std::lock_guard<std::mutex> lock(p->mutex);
			p->clicks.push_back(id);
			return true;
		};
		r.modDisplayAssignDrag = [](void* c, uint32_t id, uint32_t phase, double travel) {
			auto* p = of(c);
			if (!p->assigning.load()) {
				return false;
			}
			const std::lock_guard<std::mutex> lock(p->mutex);
			p->drags.emplace_back(id, phase, travel);
			return true;
		};
		r.modDisplayDrawsFromBase = [](void* c, uint32_t id) {
			auto* p = of(c);
			const std::lock_guard<std::mutex> lock(p->mutex);
			p->draws.push_back(id);
		};
		return r;
	}
	bool fill(uint32_t id, optin_param_mod_display* out) {
		++gets;
		const auto it = records.find(id);
		optin_param_mod_display full {};
		if (it != records.end()) {
			full = it->second;
		} else {
			full.host_control = -1; // a parameter the host does not drive: flags 0
		}
		full.size = sizeof(full);
		*out = full;
		return true;
	}
};
bool sameRecord(const optin_param_mod_display& a, const optin_param_mod_display& b) {
	return a.size == b.size && a.flags == b.flags && a.reach_lo == b.reach_lo && a.reach_hi == b.reach_hi && a.reach_lo_norm == b.reach_lo_norm && a.reach_hi_norm == b.reach_hi_norm && a.host_control == b.host_control
	       && a.value_flags == b.value_flags && a.base == b.base && a.live_offset == b.live_offset && a.offset_left == b.offset_left && a.offset_right == b.offset_right;
}
using GetFn = int (*)(int, uint32_t, uint32_t, optin_param_mod_display*);
using GetManyFn = int (*)(int, const uint32_t*, uint32_t, uint32_t, optin_param_mod_display*);
using ColorsFn = int (*)(int, uint32_t, optin_param_mod_display_colors*);
using GenFn = int64_t (*)(int);
using ClickFn = int (*)(int, uint32_t);
using DragFn = int (*)(int, uint32_t, uint32_t, double);
template <class F>
F optinHook(const char* name) {
	return hookAt<F>(FEATHERS_VST3_PROBE_PATH, name);
}
} // namespace

TEST_CASE("opt-in over VST3: the component's context, the controller's context and the editor's frame each answer the table, and an id one bit off answers nothing") {
	optinReset();
	Published pub;
	auto g = openAt(FEATHERS_VST3_PROBE_PATH, pub.roads());
	OptInReport r = optinReport();
	for (int which : {kComponent, kController}) {
		CHECK(r.asked[which] == 1);
		CHECK(r.found[which] == 1);
		CHECK(r.wrongFound[which] == 0);
		CHECK(r.tableSize[which] == sizeof(optin_host_param_mod_display));
	}
	CHECK(r.asked[kFrameAsked] == 0); // no editor yet
	uint32_t w = 0, h = 0;
	REQUIRE(g->guiOpen(1, 1.0, &w, &h));
	r = optinReport();
	CHECK(r.asked[kFrameAsked] == 1);
	CHECK(r.found[kFrameAsked] == 1);
	CHECK(r.wrongFound[kFrameAsked] == 0);
	CHECK(r.tableSize[kFrameAsked] == sizeof(optin_host_param_mod_display));
	// all three are the one table: the generation read through each is the host's
	for (int which = 0; which < 3; ++which) {
		CHECK(optinHook<GenFn>("vst3_probe_optin_generation")(which) == 5);
	}
	g->guiClose();
}

TEST_CASE("opt-in over VST3: a record, many records, the colours, the generation and the clicks the plugin reads or makes through the table are what the host's device published and was told") {
	optinReset();
	Published pub;
	auto g = openAt(FEATHERS_VST3_PROBE_PATH, pub.roads());
	const auto get = optinHook<GetFn>("vst3_probe_optin_get");
	const auto many = optinHook<GetManyFn>("vst3_probe_optin_get_many");
	const auto colors = optinHook<ColorsFn>("vst3_probe_optin_colors");
	const auto generation = optinHook<GenFn>("vst3_probe_optin_generation");
	for (int which : {kComponent, kController}) {
		optin_param_mod_display got {};
		REQUIRE(get(which, kGain, sizeof(got), &got) == 1);
		CHECK(sameRecord(got, pub.records[kGain]));
		CHECK(got.base == 0.625); // the values themselves, restated
		CHECK(got.live_offset == 0.125);
		CHECK(got.flags == (OPTIN_PARAM_MOD_DISPLAY_MAPPED | OPTIN_PARAM_MOD_DISPLAY_MODULATED));
		optin_param_mod_display unknown {};
		REQUIRE(get(which, 4242, sizeof(unknown), &unknown) == 1); // a parameter the host does not drive: true, flags 0
		CHECK(unknown.flags == 0);
		CHECK(unknown.value_flags == 0);
	}
	const uint32_t ids[3] = {kGain, kMode, kMeter};
	std::array<optin_param_mod_display, 3> three {};
	REQUIRE(many(kComponent, ids, 3, sizeof(optin_param_mod_display), three.data()) == 1);
	CHECK(sameRecord(three[0], pub.records[kGain]));
	CHECK(sameRecord(three[1], pub.records[kMode]));
	CHECK(three[2].flags == 0);
	optin_param_mod_display_colors c {};
	REQUIRE(colors(kComponent, sizeof(c), &c) == 1);
	CHECK(c.armed.red == 7);
	CHECK(c.left.green == 11);
	CHECK(c.right.blue == 15);
	// the generation is the host's, and moves when it moves
	CHECK(generation(kComponent) == 5);
	pub.generation = 9;
	CHECK(generation(kController) == 9);
	// the clicks and drags: not assigning, the host takes none; assigning, it takes them and is told which
	CHECK(optinHook<ClickFn>("vst3_probe_optin_click")(kComponent, kGain) == 0);
	pub.assigning = true;
	CHECK(optinHook<ClickFn>("vst3_probe_optin_click")(kComponent, kGain) == 1);
	CHECK(optinHook<DragFn>("vst3_probe_optin_drag")(kController, kMode, OPTIN_PMD_DRAG_BEGIN, 0.0) == 1);
	CHECK(optinHook<DragFn>("vst3_probe_optin_drag")(kController, kMode, OPTIN_PMD_DRAG_MOVE, 0.375) == 1);
	CHECK(optinHook<DragFn>("vst3_probe_optin_drag")(kController, kMode, OPTIN_PMD_DRAG_END, 0.5) == 1);
	REQUIRE(pub.clicks.size() == 1);
	CHECK(pub.clicks[0] == kGain);
	REQUIRE(pub.drags.size() == 3);
	CHECK(std::get<0>(pub.drags[1]) == kMode);
	CHECK(std::get<1>(pub.drags[1]) == OPTIN_PMD_DRAG_MOVE);
	CHECK(std::get<2>(pub.drags[1]) == 0.375);
}

TEST_CASE("opt-in over VST3: a plugin built against a shorter record is handed the prefix it asked for and nothing past it") {
	optinReset();
	Published pub;
	auto g = openAt(FEATHERS_VST3_PROBE_PATH, pub.roads());
	const uint32_t shortSize = static_cast<uint32_t>(offsetof(optin_param_mod_display, host_control)); // the first six fields only
	std::array<unsigned char, sizeof(optin_param_mod_display)> bytes {};
	bytes.fill(0xAB);
	auto* got = reinterpret_cast<optin_param_mod_display*>(bytes.data());
	REQUIRE(optinHook<GetFn>("vst3_probe_optin_get")(kComponent, kGain, shortSize, got) == 1);
	CHECK(got->size == shortSize);
	CHECK(got->flags == pub.records[kGain].flags);
	CHECK(got->reach_hi_norm == 0.5);
	for (size_t i = shortSize; i < bytes.size(); ++i) {
		CHECK(bytes[i] == 0xAB); // untouched: a field past the plugin's size is absent, never garbage
	}
	// the host's table too is read by its size: a smaller table than the host's would simply lack the entry (the fixture's covers() check)
	CHECK(optinReport().tableSize[kComponent] == sizeof(optin_host_param_mod_display));
}

TEST_CASE("opt-in over VST3: roads that do not make the whole offer give a plugin no table, and the plugin asks for nothing else") {
	optinReset();
	Published pub;
	HostRoads partial = pub.roads();
	partial.modDisplayColors = nullptr; // one missing: the CLAP binding's rule is the same (all of them or none)
	auto g = openAt(FEATHERS_VST3_PROBE_PATH, partial);
	OptInReport r = optinReport();
	for (int which : {kComponent, kController}) {
		CHECK(r.asked[which] == 1);
		CHECK(r.found[which] == 0);
		CHECK(r.tableSize[which] == 0);
	}
	CHECK(optinHook<GenFn>("vst3_probe_optin_generation")(kComponent) == -1);
	g.reset();
	optinReset();
	auto none = openAt(FEATHERS_VST3_PROBE_PATH); // a host with no display roads at all
	r = optinReport();
	CHECK(r.asked[kComponent] == 1);
	CHECK(r.found[kComponent] == 0);
	// and the plugin keeps working as it always did
	REQUIRE(none->activate(48000.0, 256));
	Block b;
	CHECK(b.run(*none));
}

TEST_CASE("opt-in over VST3: a plugin that kept the table past the instance gets 'the host has nothing to say' on any thread, and the device behind it is never called") {
	optinReset();
	Published pub;
	auto g = openAt(FEATHERS_VST3_PROBE_PATH, pub.roads());
	const auto get = optinHook<GetFn>("vst3_probe_optin_get");
	const auto generation = optinHook<GenFn>("vst3_probe_optin_generation");
	optin_param_mod_display got {};
	REQUIRE(get(kComponent, kGain, sizeof(got), &got) == 1);
	pub.generation = 11;
	CHECK(generation(kComponent) == 11);
	const int getsBefore = pub.gets.load();
	pub.assigning = true;
	g.reset(); // the instance is gone; the fixture still holds its references to the table
	got = {};
	CHECK(get(kComponent, kGain, sizeof(got), &got) == 0);
	CHECK(got.flags == 0);
	CHECK(generation(kComponent) == 11); // unchanged
	pub.generation = 12;
	CHECK(generation(kComponent) == 11); // the host's number is not read any more
	CHECK(optinHook<ClickFn>("vst3_probe_optin_click")(kComponent, kGain) == 0);
	CHECK(optinHook<DragFn>("vst3_probe_optin_drag")(kController, kGain, OPTIN_PMD_DRAG_BEGIN, 0.0) == 0);
	const uint32_t ids[1] = {kGain};
	std::array<optin_param_mod_display, 1> one {};
	CHECK(optinHook<GetManyFn>("vst3_probe_optin_get_many")(kComponent, ids, 1, sizeof(optin_param_mod_display), one.data()) == 0);
	optin_param_mod_display_colors c {};
	CHECK(optinHook<ColorsFn>("vst3_probe_optin_colors")(kComponent, sizeof(c), &c) == 0);
	CHECK(optinHook<GenFn>("vst3_probe_optin_generation")(kFrameAsked) == -1); // (no editor was opened: no table was ever asked of a frame)
	std::vector<uint32_t> before;
	{
		const std::lock_guard<std::mutex> lock(pub.mutex);
		before = pub.draws;
	}
	CHECK(optinHook<ClickFn>("vst3_probe_optin_draws_from_base")(kComponent, kGain) == 1); // a no-op: answered, not forwarded
	CHECK(pub.draws == before);
	CHECK(pub.gets.load() == getsBefore);
	CHECK(pub.clicks.empty());
	CHECK(pub.drags.empty());
	optinReset(); // the plugin lets go of its references: the block is freed here (a leak or a double release is the sanitizer's)
}

TEST_CASE("opt-in over VST3: calls made from other threads while the instance is destroyed finish, and every call after the destructor answers nothing") {
	optinReset();
	Published pub;
	auto g = openAt(FEATHERS_VST3_PROBE_PATH, pub.roads());
	const auto get = optinHook<GetFn>("vst3_probe_optin_get");
	const auto click = optinHook<ClickFn>("vst3_probe_optin_click");
	pub.assigning = true;
	std::atomic<bool> stop {false};
	std::atomic<int> answered {0};
	std::vector<std::thread> threads;
	for (int t = 0; t < 4; ++t) {
		threads.emplace_back([&] {
			optin_param_mod_display got {};
			while (!stop.load()) {
				answered += get(kComponent, kGain, sizeof(got), &got) == 1 ? 1 : 0;
				answered += click(kController, kGain) == 1 ? 1 : 0;
			}
		});
	}
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
	while (answered.load() < 200 && std::chrono::steady_clock::now() < deadline) {
		std::this_thread::yield();
	}
	CHECK(answered.load() >= 200); // (bounded: a table that answers nothing must fail this case, not hang it)
	g.reset();
	const int gets = pub.gets.load();
	size_t clicks = 0;
	{
		const std::lock_guard<std::mutex> lock(pub.mutex);
		clicks = pub.clicks.size();
	}
	std::this_thread::sleep_for(std::chrono::milliseconds(50));
	stop = true;
	for (auto& t : threads) {
		t.join();
	}
	CHECK(pub.gets.load() == gets); // nothing reached the device after the destructor returned
	{
		const std::lock_guard<std::mutex> lock(pub.mutex);
		CHECK(pub.clicks.size() == clicks);
	}
	optinReset();
}

TEST_CASE("opt-in over VST3: a parameter the plugin draws from the base is not written to its controller with the modulated value; any other is, and the processor is given the value either way") {
	optinReset();
	Published pub;
	auto g = openAt(FEATHERS_VST3_PROBE_PATH, pub.roads());
	REQUIRE(g->activate(48000.0, 256));
	Block b;
	double held = 0.0;
	// the usual road: the value reaches the processor and the controller
	g->queueParamValue(kGain, 0.25);
	REQUIRE(b.run(*g));
	CHECK(b.worstError(0.5) < 1e-6); // Gain 0.25 is x0.5
	REQUIRE(g->paramValue(kGain, &held));
	CHECK(held == doctest::Approx(0.25));
	// the plugin says it draws Gain from the base: the controller keeps what it had; the processor is given the value
	CHECK(optinHook<ClickFn>("vst3_probe_optin_draws_from_base")(kComponent, kGain) == 1);
	{
		const std::lock_guard<std::mutex> lock(pub.mutex);
		REQUIRE(pub.draws.size() == 1);
		CHECK(pub.draws[0] == kGain);
	}
	g->queueParamValue(kGain, 0.75);
	REQUIRE(b.run(*g));
	CHECK(b.worstError(1.5) < 1e-6); // Gain 0.75 is x1.5: the processor has it
	REQUIRE(g->paramValue(kGain, &held));
	CHECK(held == doctest::Approx(0.25)); // the controller was not written
	// another parameter is not affected
	g->queueParamValue(kMode, 0.5);
	REQUIRE(b.run(*g));
	REQUIRE(g->paramValue(kMode, &held));
	CHECK(held == doctest::Approx(0.5));
}

TEST_CASE("opt-in over VST3: the id the host answers is the first 16 bytes of the SHA-256 of the binding's id string, restated here from the digest and not from the header's own bytes") {
	// sha256("com.owletrecords.opt-in.param-mod-display.v1.vst3-draft1") = 36ffdd3554211a6382e5e234abe1d7c8...
	const uint8_t digest[16] = {0x36, 0xff, 0xdd, 0x35, 0x54, 0x21, 0x1a, 0x63, 0x82, 0xe5, 0xe2, 0x34, 0xab, 0xe1, 0xd7, 0xc8};
	CHECK(std::string(OPTIN_VST3_PARAM_MOD_DISPLAY_ID) == "com.owletrecords.opt-in.param-mod-display.v1.vst3-draft1");
	CHECK(std::memcmp(kOptInTableIid, digest, 16) == 0);
	// the interface's layout is the guest header's: FUnknown's three methods, then getTable
	static_assert(sizeof(optin_vst3_table_source_vtbl) == 4 * sizeof(void*));
	static_assert(offsetof(optin_vst3_table_source_vtbl, get_table) == 3 * sizeof(void*));
}

// ---- THE HOST'S CONTROLLERS (CC, channel pressure, pitch bend, program change, polyphonic pressure) reach an instrument through its own IMidiMapping (the fixture: channel 0 maps CC 1 to Mod (id 2), CC 64 to Sustain (3),
// channel pressure to Pressure (5), the bend to Bend (4); channel 1 maps CC 1 to Mod2 (7); the program parameter (6, 8 steps) is flagged kIsProgramChange and mapped by nothing). Every expected value below is restated
// from the MIDI bytes by the rule of the VST3 header (7-bit over 127, 14-bit over 16383, a program over the parameter's step count), not read back from the guest.
namespace {
struct CtlPointRec {
	uint32_t id;
	int32_t offset;
	double value;
};
struct CtlReport {
	uint32_t blocks, points, polyPressures, legacyOutTried, legacyOutTaken, outputEventsNull, logged;
	int32_t polyNoteId, polyPitch, polyChannel, polyOffset;
	double polyValue;
	CtlPointRec log[48];
};
CtlReport ctlReport() {
	CtlReport r {};
	hookAt<void (*)(CtlReport*)>(FEATHERS_VST3_INSTRUMENT_PATH, "vst3_probe_ctl_report")(&r);
	return r;
}
HostedPlugin::HostNote midi(int status, int d1, int d2, uint32_t offset = 0, int channel = 0) {
	HostedPlugin::HostNote n;
	n.kind = HostedPlugin::HostNote::Kind::Midi;
	n.midiStatus = static_cast<uint8_t>(status);
	n.midiData1 = static_cast<uint8_t>(d1);
	n.midiData2 = static_cast<uint8_t>(d2);
	n.offset = offset;
	n.channel = static_cast<int16_t>(channel);
	n.key = -1;
	return n;
}
} // namespace

TEST_CASE("a controller reaches the parameter the plugin's mapping names, at its offset, in the order queued, with the value the MIDI bytes say") {
	Inst i;
	CHECK(i.g->takesControllers());
	REQUIRE(i.g->queueNote(midi(0xB0, 1, 64, 10)));   // CC 1 = 64
	REQUIRE(i.g->queueNote(midi(0xE0, 0, 64, 20)));   // the bend's centre: (64 << 7 | 0) = 8192
	REQUIRE(i.g->queueNote(midi(0xD0, 100, 0, 30)));  // channel pressure 100
	REQUIRE(i.run());
	const CtlReport r = ctlReport();
	REQUIRE(r.logged == 3);
	CHECK(r.log[0].id == 2);
	CHECK(r.log[0].offset == 10);
	CHECK(r.log[0].value == doctest::Approx(64.0 / 127.0));
	CHECK(r.log[1].id == 4);
	CHECK(r.log[1].offset == 20);
	CHECK(r.log[1].value == doctest::Approx(8192.0 / 16383.0));
	CHECK(r.log[2].id == 5);
	CHECK(r.log[2].offset == 30);
	CHECK(r.log[2].value == doctest::Approx(100.0 / 127.0));
}

TEST_CASE("a controller on a channel the plugin did not map, or a number it did not map, is not taken, and the channel it did map is read as its own") {
	Inst i;
	CHECK(!i.g->queueNote(midi(0xB0, 1, 127, 5, 2)));  // CC 1 on channel 2: nothing maps it
	CHECK(!i.g->queueNote(midi(0xB0, 7, 127, 5, 0)));  // CC 7 on channel 0: nothing maps it
	CHECK(!i.g->queueNote(midi(0xB0, 64, 127, 5, 1))); // CC 64 on channel 1: only channel 0 maps it
	REQUIRE(i.g->queueNote(midi(0xB1, 1, 127, 5, 1))); // CC 1 on channel 1: Mod2
	REQUIRE(i.run());
	const CtlReport r = ctlReport();
	REQUIRE(r.logged == 1);
	CHECK(r.log[0].id == 7);
	CHECK(r.log[0].value == doctest::Approx(1.0));
}

TEST_CASE("a program change goes to the parameter the plugin flagged as its program when its mapping gives it none, as a step of its list") {
	Inst i;
	REQUIRE(i.g->queueNote(midi(0xC0, 3, 0, 4)));
	REQUIRE(i.g->queueNote(midi(0xC0, 100, 0, 8))); // beyond the list: its last entry
	REQUIRE(i.run());
	const CtlReport r = ctlReport();
	REQUIRE(r.logged == 2);
	CHECK(r.log[0].id == 6);
	CHECK(r.log[0].value == doctest::Approx(3.0 / 8.0));
	CHECK(r.log[1].id == 6);
	CHECK(r.log[1].value == doctest::Approx(1.0));
}

TEST_CASE("a plugin with no event input is handed no controller, and is not said to take them") {
	auto fx = open();
	CHECK(!fx->takesControllers());
	REQUIRE(fx->activate(48000.0, 256));
	CHECK(!fx->takesControllers());
	CHECK(!fx->queueNote(midi(0xB0, 1, 64)));
	auto g = openAt(FEATHERS_VST3_INSTRUMENT_PATH);
	CHECK(!g->takesControllers()); // known after activate, as the notes are
	REQUIRE(g->activate(48000.0, 256));
	CHECK(g->takesControllers());
	g->deactivate();
	CHECK(!g->takesControllers());
}

TEST_CASE("a controller that falls in the second block of a long call is placed at its offset inside that block") {
	Inst i(256, 600);
	REQUIRE(i.g->queueNote(midi(0xB0, 1, 127, 300)));
	REQUIRE(i.run());
	const CtlReport r = ctlReport();
	REQUIRE(r.logged == 1);
	CHECK(r.log[0].offset == 44); // 300 - 256
	CHECK(r.log[0].value == doctest::Approx(1.0));
}

TEST_CASE("the bend changes what the plugin plays, and a note let go under the sustain pedal rings until the pedal is let up") {
	Inst i;
	REQUIRE(i.g->queueNote(on(60, 1.0, 0, 5)));
	REQUIRE(i.run());
	const float centre = i.l[255];
	CHECK(centre == doctest::Approx(0.25f)); // 0.25 x velocity x (0.5 + the bend's centre)
	REQUIRE(i.g->queueNote(midi(0xE0, 127, 127, 0))); // the bend at the top: 16383 / 16383
	REQUIRE(i.run());
	CHECK(i.l[255] == doctest::Approx(0.25f * 1.5f)); // (0.5 + 1.0)
	REQUIRE(i.g->queueNote(midi(0xE0, 0, 64, 0)));    // back to the centre
	REQUIRE(i.run());
	CHECK(i.l[255] == doctest::Approx(centre));
	// THE PEDAL DOWN, THEN THE NOTE LET GO: it keeps sounding
	REQUIRE(i.g->queueNote(midi(0xB0, 64, 127, 10)));
	REQUIRE(i.g->queueNote(off(60, 50, 5)));
	REQUIRE(i.run());
	CHECK(i.l[255] == doctest::Approx(0.25f));
	REQUIRE(i.run());
	CHECK(i.l[0] == doctest::Approx(0.25f)); // a block later, no event: still ringing
	CHECK(i.l[255] == doctest::Approx(0.25f));
	// THE PEDAL UP: it stops
	REQUIRE(i.g->queueNote(midi(0xB0, 64, 0, 0)));
	REQUIRE(i.run());
	CHECK(i.l[255] == 0.0f);
	CHECK(i.l[0] == 0.0f);
}

TEST_CASE("releasing the notes lets a pedal that was down up, so a note held by it is not left ringing") {
	Inst i;
	REQUIRE(i.g->queueNote(on(60, 1.0, 0, 5)));
	REQUIRE(i.g->queueNote(midi(0xB0, 64, 127, 4)));
	REQUIRE(i.run());
	i.g->releaseNotes();
	resetInstrumentReport();
	REQUIRE(i.run());
	const CtlReport r = ctlReport();
	REQUIRE(r.logged == 1);
	CHECK(r.log[0].id == 3);
	CHECK(r.log[0].offset == 0);
	CHECK(r.log[0].value == 0.0);
	CHECK(i.l[255] == 0.0f); // the end of the note and the pedal's release both reached it
	// and a pedal that was never down gets no release
	resetInstrumentReport();
	i.g->releaseNotes();
	REQUIRE(i.run());
	CHECK(ctlReport().logged == 0);
}

TEST_CASE("a polyphonic pressure is VST3's own event, on the note the plugin was told of; a legacy CC the plugin writes is answered no and acted on by nobody") {
	Inst i;
	REQUIRE(i.g->queueNote(on(60, 1.0, 0, 9)));
	REQUIRE(i.g->queueNote(midi(0xA0, 60, 127, 40)));
	REQUIRE(i.run());
	const CtlReport r = ctlReport();
	CHECK(r.polyPressures == 1);
	CHECK(r.polyNoteId == 9);
	CHECK(r.polyPitch == 60);
	CHECK(r.polyOffset == 40);
	CHECK(r.polyValue == doctest::Approx(1.0));
	CHECK(reportOfInstrument().unsorted == 0);
	// THE PLUGIN WROTE A LEGACY CC OUT IN EVERY BLOCK: it was handed an output list, which said no, and nothing of it came back as a parameter or a note
	CHECK(r.outputEventsNull == 0);
	CHECK(r.legacyOutTried >= 1);
	CHECK(r.legacyOutTaken == 0);
	CHECK(r.logged == 0);
}

// A REAL INSTRUMENT FROM THE ENVIRONMENT (FEATHERS_VST3_REAL_INSTRUMENT: a .vst3 that takes notes and maps MIDI to parameters): one passage of a note with a bend and a sustain, played three times. With the
// controllers it differs from the same passage without them, and it matches a second run with them.
namespace {
std::vector<double> realPassage(const char* path, bool controllers, std::vector<double>* crossings = nullptr) {
	OpenResult o = openVst3Plugin(path);
	REQUIRE_MESSAGE(o.plugin != nullptr, o.error);
	REQUIRE(o.plugin->activate(48000.0, 512));
	REQUIRE(o.plugin->takesNotes());
	std::vector<double> rms;
	std::vector<float> l(512), r(512);
	for (int block = 0; block < 24; ++block) {
		if (block == 0) {
			REQUIRE(o.plugin->queueNote(on(60, 0.8, 0, 1)));
		}
		if (controllers) {
			if (block == 3) {
				(void)o.plugin->queueNote(midi(0xE0, 127, 127, 100)); // the bend at the top
			}
			if (block == 6) {
				(void)o.plugin->queueNote(midi(0xB0, 64, 127, 0)); // the pedal down
			}
		}
		if (block == 8) {
			REQUIRE(o.plugin->queueNote(off(60, 20, 1)));
		}
		std::fill(l.begin(), l.end(), 0.0f);
		std::fill(r.begin(), r.end(), 0.0f);
		REQUIRE(o.plugin->processStereo(l.data(), r.data(), 512));
		double sum = 0.0;
		for (float v : l) {
			sum += static_cast<double>(v) * static_cast<double>(v);
		}
		rms.push_back(std::sqrt(sum / 512.0));
		if (crossings != nullptr) {
			int zc = 0;
			for (size_t i = 1; i < l.size(); ++i) {
				zc += (l[i - 1] < 0.0f) != (l[i] < 0.0f) ? 1 : 0;
			}
			crossings->push_back(zc);
		}
	}
	return rms;
}
} // namespace

TEST_CASE("a real instrument from the environment: a bend and a sustain change the passage, the same passage again matches, and without controllers it differs") {
	const char* real = std::getenv("FEATHERS_VST3_REAL_INSTRUMENT");
	if (real == nullptr) {
		MESSAGE("FEATHERS_VST3_REAL_INSTRUMENT is not set: skipped");
		return;
	}
	std::vector<double> zcA, zcB, zcN;
	const auto a = realPassage(real, true, &zcA);
	const auto b = realPassage(real, true, &zcB);
	const auto none = realPassage(real, false, &zcN);
	double diffAB = 0.0, diffAN = 0.0, tailA = 0.0, tailB = 0.0, tailN = 0.0;
	for (size_t i = 3; i < 8; ++i) {
		MESSAGE("zero crossings, block " << i << ": with " << zcA[i] << ", again " << zcB[i] << ", without " << zcN[i]);
	}
	for (size_t i = 0; i < a.size(); ++i) {
		diffAB = std::max(diffAB, std::abs(a[i] - b[i]));
		diffAN = std::max(diffAN, std::abs(a[i] - none[i]));
		MESSAGE("block " << i << ": with " << a[i] << ", again " << b[i] << ", without " << none[i]);
	}
	for (size_t i = 18; i < a.size(); ++i) {
		tailA += a[i];
		tailB += b[i];
		tailN += none[i];
	}
	MESSAGE("largest difference run-to-run " << diffAB << ", with-to-without " << diffAN << "; tail with " << tailA << ", without " << tailN);
	// (THE PLUGIN'S OWN DEFAULT PATCH IS NOT REPEATABLE TO THE SAMPLE: the first block, before any controller, already differs run to run by its own detune, so the runs are compared by what a controller does)
	CHECK(tailA > tailN * 2.0 + 1e-6); // the sustain held the note past its end...
	CHECK(tailB > tailN * 2.0 + 1e-6); // ...in the second run too
	CHECK(std::abs(tailA - tailB) < 0.25 * tailA); // and by as much
	CHECK(diffAN > 1e-4);
}
