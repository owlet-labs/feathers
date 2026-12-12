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

#include "hosting/vst3_guest.h"

#include <atomic>
#include <cmath>
#include <cstdlib>
#include <dlfcn.h>
#include <new>
#include <string>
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

using namespace feathers::hosting;

namespace {

constexpr uint32_t kGain = 10, kMode = 11, kMeter = 12;
constexpr int kBlock = 64;
constexpr int32_t kLatencyChanged = 1 << 3, kParamValuesChanged = 1 << 2, kReloadComponent = 1;

std::unique_ptr<Vst3Guest> open(const HostRoads& roads = {}) {
	OpenResult r = openVst3Plugin(FEATHERS_VST3_PROBE_PATH, {}, roads);
	INFO(r.error);
	REQUIRE(r.plugin != nullptr);
	return std::unique_ptr<Vst3Guest>(static_cast<Vst3Guest*>(r.plugin.release()));
}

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
template <class F>
F hook(const char* name) {
	const std::string so = std::string(FEATHERS_VST3_PROBE_PATH) + "/Contents/" + FEATHERS_VST3_ARCH + "-linux/vst3_probe.so";
	void* h = dlopen(so.c_str(), RTLD_NOW | RTLD_NOLOAD);
	REQUIRE(h != nullptr);
	void* s = dlsym(h, name);
	REQUIRE(s != nullptr);
	return reinterpret_cast<F>(s);
}

} // namespace

TEST_CASE("a VST3 bundle is scanned: its factory's classes, the processor an effect") {
	Vst3BundleInfo info;
	std::string err;
	REQUIRE(scanVst3Bundle(FEATHERS_VST3_PROBE_PATH, &info, &err));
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
	REQUIRE(ps.size() == 3);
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
	CHECK(r.plugin->loadState(body.data(), body.size()));
}
