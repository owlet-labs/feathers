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
 */

// THE WAVETABLE DEVICE IN AN FM LANE: every case restates what a lane must sound like with the kernel (`fmx::Voice`, a table slot) and compares it with the holder's own render; the lifetimes
// (tables built on the message thread, read-only on the audio thread, never freed) are asserted by counting allocations on the audio road and by the sets' identity across a swap.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"
#include "test_heap.h"

#include "dsp/fm_voice.h"
#include "dsp/wavetable_builtin.h"
#include "fx/fmrack/fm_rack_types.h"
#include "fx/fmrack/native_oscillator.h"
#include "fx/fmsource/fm_source_types.h"
#include "oscillator_wavetable.h"
#include "mod/noteexpr/noteexpr_types.h"
#include "rack/inner_chain.h"
#include "rack/rack_bridge.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <new>
#include <vector>

// ALLOCATIONS ON THE AUDIO ROAD ARE COUNTED: the global allocator counts while a test arms it (the thread that renders), so "no allocation after the tables are built" is a number.
namespace {
thread_local bool gArmed = false;
thread_local long gAllocs = 0;
} // namespace

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmismatched-new-delete"
void* operator new(std::size_t n) {
	if (gArmed) {
		++gAllocs;
	}
	void* p = feathers::test::heapAlloc(n);
	if (p == nullptr) {
		throw std::bad_alloc();
	}
	return p;
}
void* operator new[](std::size_t n) { return operator new(n); }
void operator delete(void* p) noexcept { feathers::test::heapFree(p); }
void operator delete[](void* p) noexcept { feathers::test::heapFree(p); }
void operator delete(void* p, std::size_t) noexcept { feathers::test::heapFree(p); }
void operator delete[](void* p, std::size_t) noexcept { feathers::test::heapFree(p); }
void* operator new(std::size_t n, std::align_val_t al) {
	if (gArmed) {
		++gAllocs;
	}
	void* p = feathers::test::heapAlignedAlloc(static_cast<std::size_t>(al), n);
	if (p == nullptr) {
		throw std::bad_alloc();
	}
	return p;
}
void operator delete(void* p, std::align_val_t) noexcept { feathers::test::heapFree(p); }
void operator delete(void* p, std::size_t, std::align_val_t) noexcept { feathers::test::heapFree(p); }
#pragma GCC diagnostic pop
// THE NOTHROW FORMS, forwarded to the replacements above, so a nothrow allocation (std::stable_sort's buffer) is counted and
// freed by its own pair under ASan too.
#include "nothrow_new_forwarding.h"

namespace {

namespace fr = feathers::fx::fmrack;
namespace fs = feathers::fx::fmsource;
namespace wtd = feathers::tests::wtd;
namespace fmx = feathers::fmx;
namespace dev = feathers::device;
using feathers::DeviceInstanceId;
using feathers::kNoInstance;

constexpr double kRate = 48000.0;
constexpr int kTotal = 1024;

/// A POLY GAIN, y = x * gain, to stand behind a source.
struct Gain {
	float gain = 1.0f;
};
Gain& gainAt(void* s) { return *static_cast<Gain*>(s); }
constexpr std::array<dev::ParamDesc, 2> kGainParams { {
    { "poly", "Poly", 0.0, 1.0, 1.0, true, dev::Unit::Number, {}, /*modulatable=*/true },
    { "gain", "Gain", 0.0, 8.0, 1.0, false, dev::Unit::Number, {} },
} };
constexpr dev::AudioOps kGainOps {
	.stateBytes = sizeof(Gain),
	.stateAlign = alignof(Gain),
	.construct = [](void* s) { new (s) Gain {}; },
	.destruct = [](void* s) { gainAt(s).~Gain(); },
	.prepare = [](void*, double, int) {},
	.reset = [](void*) {},
	.setSlot = nullptr,
	.setFields = [](void* s, const float* f, size_t n) { gainAt(s).gain = n > 1 ? f[1] : 1.0f; },
	.processStereo =
	    [](void* s, float* l, float* r, int frames) {
		    for (int i = 0; i < frames; ++i) {
			    l[i] *= gainAt(s).gain;
			    r[i] *= gainAt(s).gain;
		    }
	    },
};
const dev::Descriptor kGainDesc {
	.traits = { .tag = "gainW", .name = "Gain W", .hasCard = false, .hasExpanded = false, .perVoiceControl = 0 },
	.params = kGainParams,
	.outputs = {},
	.audio = &kGainOps,
};

const dev::Descriptor* findAll(void*, const char* tag) {
	if (dev::sameTag(tag, fs::kTraits.tag)) {
		return &fs::kDescriptor;
	}
	if (dev::sameTag(tag, wtd::kTraits.tag)) {
		return &wtd::kDescriptor;
	}
	if (dev::sameTag(tag, feathers::mod::noteexpr::kTraits.tag)) {
		return &feathers::mod::noteexpr::kDescriptor;
	}
	return dev::sameTag(tag, kGainDesc.traits.tag) ? &kGainDesc : nullptr;
}
const dev::Catalogue kAll { nullptr, &findAll };

struct Holder {
	void* storage = nullptr;
	explicit Holder(size_t voices = 4) {
		const dev::AudioOps& ops = fr::kAudioOps;
		storage = ::operator new(ops.stateBytes, std::align_val_t(ops.stateAlign));
		ops.construct(storage);
		fr::kContainerOps.adopt(storage, kAll);
		fr::kContainerOps.setVoices(storage, voices);
		ops.prepare(storage, kRate, 256);
		fr::Settings s;
		s.enabled = true;
		s.master = 1.0f;
		const fr::Row row = fr::rowOf(s);
		ops.setFields(storage, row.data(), row.size());
	}
	~Holder() {
		fr::kAudioOps.destruct(storage);
		::operator delete(storage, std::align_val_t(fr::kAudioOps.stateAlign));
	}
	Holder(const Holder&) = delete;
	Holder& operator=(const Holder&) = delete;

	feathers::rack::RackBridge* bridgeOf(size_t lane) const {
		feathers::rack::RackBridge* b = fr::laneOf(storage, lane)->bridge();
		REQUIRE(b != nullptr);
		return b;
	}
	/// THESE FIXTURES PIN THE TABLE AS GENERATED (the kernel's raw read is their oracle), so the frame levelling, which the device has on by default, is off here; its own cases are in test_wavetable_norm.
	DeviceInstanceId seatWavetable(size_t lane, const wtd::Settings& s) {
		auto* b = bridgeOf(lane);
		const DeviceInstanceId id = b->addDevice(wtd::kTraits.tag);
		REQUIRE(id != kNoInstance);
		wtd::Row row = wtd::rowOf(s);
		row[static_cast<size_t>(wtd::Param::FrameNorm)] = 0.0f;
		for (size_t i = 0; i < row.size(); ++i) {
			b->setField(id, i, row[i]);
		}
		b->drain();
		return id;
	}
	DeviceInstanceId seatOscillator(size_t lane, const fs::Settings& s) {
		auto* b = bridgeOf(lane);
		const DeviceInstanceId id = b->addDevice(fs::kTraits.tag);
		REQUIRE(id != kNoInstance);
		const fs::Row row = fs::rowOf(s);
		for (size_t i = 0; i < row.size(); ++i) {
			b->setField(id, i, row[i]);
		}
		b->drain();
		return id;
	}
	DeviceInstanceId gain(size_t lane, float g) {
		auto* b = bridgeOf(lane);
		const DeviceInstanceId id = b->addDevice(kGainDesc.traits.tag);
		REQUIRE(id != kNoInstance);
		b->setField(id, 0, 1.0f);
		b->setField(id, 1, g);
		b->drain();
		return id;
	}
	void setField(size_t lane, DeviceInstanceId id, wtd::Param p, float v) {
		auto* b = bridgeOf(lane);
		b->setField(id, static_cast<size_t>(p), v);
		b->drain();
	}
	/// ONE VOICE'S BLOCKS: its note-on first, then `total` samples in calls of `cut`.
	std::vector<float> play(size_t voice, float pitch, int total, int cut, bool startNote = true, bool countAllocs = false) {
		if (startNote) {
			fr::kAudioOps.resetVoice(storage, voice);
		}
		std::vector<float> l(static_cast<size_t>(total), 0.0f), r(static_cast<size_t>(total), 0.0f);
		dev::NoteContext note;
		note.pitchSemitones = pitch;
		note.gate = true;
		for (int at = 0; at < total; at += cut) {
			const int n = std::min(cut, total - at);
			gArmed = countAllocs;
			fr::kAudioOps.beginPerVoiceBlock(storage);
			fr::kAudioOps.processVoice(storage, voice, l.data() + at, r.data() + at, n, note);
			gArmed = false;
		}
		return l;
	}
	[[nodiscard]] fr::CanSend sendOf(size_t lane) const { return fr::canSend(storage, lane); }
};

double hzOf(float pitch) { return 440.0 * std::exp2((static_cast<double>(pitch) - 69.0) / 12.0); }

/// THE KERNEL'S EXPECTATION for a lane holding exactly `slots` (an Off slot where null), the routes as given.
struct Expect {
	std::array<fmx::SlotControls, 4> slot {};
	std::array<fmx::Route, 6> route {};
};

fmx::SlotControls tableSlot(const wtd::Settings& s) {
	// WRITTEN OUT FROM THE ROW'S MEANING, not through the device's own conversion: the pitch is octaves, semitones and Coarse added; the table is the registry's set; Position is the row's.
	fmx::SlotControls a;
	a.kind = fmx::Kind::Table;
	a.table = feathers::wavetable::builtinSet(s.table);
	a.tableSerial = a.table->buildSerial();
	a.position = s.position;
	a.parts = s.stackCount; // the stack, as the row says it
	a.detuneCents = s.stackDetune;
	a.spread = s.stackSpread;
	a.coarseSemitones = static_cast<float>(static_cast<double>(s.coarse) + static_cast<double>(12 * s.pitchOct + s.pitchSemi) + (s.ratioNum == s.ratioDen ? 0.0 : 12.0 * std::log2(static_cast<double>(s.ratioNum) / static_cast<double>(s.ratioDen))));
	a.fineCents = s.fine;
	a.level = s.level;
	return a;
}

std::vector<float> kernel(const Expect& e, float pitch, int total = kTotal, int swapAt = -1, const fmx::SlotControls* swapTo = nullptr) {
	fmx::Controls c;
	for (size_t i = 0; i < 4; ++i) {
		c.slot[i] = e.slot[i];
	}
	c.route = e.route;
	c.master = 1.0f;
	c.width = 0.0f;
	fmx::Voice v;
	v.setSampleRate(kRate);
	v.reset();
	v.setControls(c);
	v.noteOn(hzOf(pitch), fs::noiseSeedFor(0, pitch));
	std::vector<float> out(static_cast<size_t>(total));
	for (int at = 0; at < total; at += fmx::kMaxHost) {
		if (swapTo != nullptr && at == swapAt) {
			c.slot[0] = *swapTo;
			v.setControls(c);
		}
		v.renderMono(out.data() + at, fmx::kMaxHost);
	}
	return out;
}

fmx::SlotControls off() { return fs::offSlot(); }

double maxDiff(const std::vector<float>& a, const std::vector<float>& b, size_t from = 0) {
	REQUIRE(a.size() == b.size());
	double d = 0.0;
	for (size_t i = from; i < a.size(); ++i) {
		d = std::max(d, std::fabs(static_cast<double>(a[i]) - static_cast<double>(b[i])));
	}
	return d;
}

double amplitudeAt(const std::vector<float>& x, int from, int count, double hz) {
	double c = 0.0, s = 0.0;
	for (int i = 0; i < count; ++i) {
		const double t = static_cast<double>(from + i) / kRate;
		c += static_cast<double>(x[static_cast<size_t>(from + i)]) * std::cos(2.0 * 3.14159265358979323846 * hz * t);
		s += static_cast<double>(x[static_cast<size_t>(from + i)]) * std::sin(2.0 * 3.14159265358979323846 * hz * t);
	}
	return 2.0 * std::sqrt(c * c + s * s) / count;
}

} // namespace

TEST_CASE("oscillator wavetable kind: the sixteen tables are built when a device is prepared, on the message thread, and the audio road allocates nothing") {
	CHECK(feathers::wavetable::builtinSet(0) == nullptr); // nothing has built them yet in this process
	Holder h;
	wtd::Settings s;
	h.seatWavetable(0, s);
	REQUIRE(feathers::wavetable::builtinSet(0) != nullptr); // the device's prepare did it
	REQUIRE(feathers::wavetable::builtinSet(15) != nullptr);
	(void)h.play(0, 57.0f, 256, 64); // a warm-up block
	(void)h.play(0, 57.0f, 2048, 64, true, true);
	CHECK(gAllocs == 0);
	CHECK(feathers::wavetable::builtinSet(0)->frames() == 64);
}

TEST_CASE("oscillator wavetable kind: lane A sounds at the note's pitch, and Position 0, 0.5 and 1 give what the kernel renders for those frames") {
	for (float pos : { 0.0f, 0.5f, 1.0f }) {
		INFO("position ", pos);
		Holder h;
		wtd::Settings s;
		s.table = 0; // Shapes: frame 0 a sine, the last a square
		s.position = pos;
		h.seatWavetable(0, s);
		const std::vector<float> got = h.play(0, 57.0f, kTotal, 64);
		Expect e;
		e.slot = { tableSlot(s), off(), off(), off() };
		const std::vector<float> want = kernel(e, 57.0f);
		CHECK(maxDiff(got, want) < 1e-6);
		CHECK(maxDiff(got, std::vector<float>(got.size(), 0.0f)) > 0.1); // sounding
	}
	// THE PITCH: frame 0 of Shapes is a sine, so the line at the note's frequency is the table's own amplitude and the octave above is empty.
	Holder h;
	wtd::Settings s;
	h.seatWavetable(0, s);
	const std::vector<float> long220 = h.play(0, 57.0f, 960 + 4800, 64);
	const feathers::TableSet* t = feathers::wavetable::builtinSet(0);
	float peak = 0.0f;
	for (int n = 0; n < 4096; ++n) {
		peak = std::max(peak, std::fabs(t->row(0, 0)[n]));
	}
	CHECK(amplitudeAt(long220, 960, 4800, 220.0) == doctest::Approx(peak).epsilon(0.01));
	CHECK(amplitudeAt(long220, 960, 4800, 440.0) < 1e-3);
	// AND THE FIRST AND LAST FRAMES DIFFER (so the endpoint checks above are not vacuous).
	Expect first, last;
	wtd::Settings p0 = s, p1 = s;
	p1.position = 1.0f;
	first.slot = { tableSlot(p0), off(), off(), off() };
	last.slot = { tableSlot(p1), off(), off(), off() };
	CHECK(maxDiff(kernel(first, 57.0f), kernel(last, 57.0f)) > 0.05);
}

TEST_CASE("oscillator wavetable kind: Position is per voice: two voices of one lane read two positions, each the kernel's frame pair") {
	namespace nx = feathers::mod::noteexpr;
	Holder h;
	wtd::Settings s;
	s.position = 0.2f;
	const DeviceInstanceId wt = h.seatWavetable(0, s);
	auto* b = h.bridgeOf(0);
	const DeviceInstanceId source = b->addDevice(nx::kTraits.tag);
	REQUIRE(source != kNoInstance);
	b->drain();
	const float amount = 0.5f;
	b->setRouteAmount(feathers::backplane::Source::output(source, 0), feathers::backplane::Destination::control(wt, static_cast<size_t>(wtd::Param::Position)), amount);
	b->drain();
	REQUIRE(nx::kDescriptor.outputs[0].perVoice);
	feathers::rack::RackEngine& engine = fr::laneOf(h.storage, 0)->engine();
	engine.writeOutputForVoice(source, 0, 0, 1.0f);
	engine.writeOutputForVoice(source, 0, 1, 0.0f);
	std::array<std::vector<float>, 2> trace;
	fr::traceForTest(h.storage, 0, fmx::Probe::Position, 0, &trace[0]);
	fr::traceForTest(h.storage, 1, fmx::Probe::Position, 0, &trace[1]);
	(void)h.play(0, 57.0f, kTotal, 64);
	(void)h.play(1, 57.0f, kTotal, 64);
	fr::traceForTest(h.storage, 0, fmx::Probe::Position, 0, nullptr);
	fr::traceForTest(h.storage, 1, fmx::Probe::Position, 0, nullptr);
	const dev::ParamDesc& p = wtd::kParamDescs[static_cast<size_t>(wtd::Param::Position)];
	const auto want = [&](double out) { return static_cast<float>(dev::withRouteOffset(p, 0.2, static_cast<double>(amount) * out * dev::routeSpanOf(p))); };
	REQUIRE(!trace[0].empty());
	REQUIRE(!trace[1].empty());
	CHECK(trace[0].back() == want(1.0));
	CHECK(trace[1].back() == want(0.0));
	CHECK(trace[0].back() != trace[1].back());
	// THE KERNEL HOLDS EACH VOICE'S OWN POSITION: the value its slot applied is the voice's resolved one, from the note's first sample to its last (a lane with a bus device holds its audio for the host's
	// bus stage, which this harness does not run, so the audio is not read here; two positions of the table sound different, which the kernel-level cases above and below show).
	CHECK(trace[0].front() == want(1.0));
	CHECK(trace[1].front() == want(0.0));
	wtd::Settings lo = s, hi = s;
	lo.position = want(0.0);
	hi.position = want(1.0);
	Expect elo, ehi;
	elo.slot = { tableSlot(lo), off(), off(), off() };
	ehi.slot = { tableSlot(hi), off(), off(), off() };
	CHECK(maxDiff(kernel(elo, 57.0f), kernel(ehi, 57.0f)) > 0.05);
}

TEST_CASE("oscillator wavetable kind: as a PM sender into an Oscillator, and as a receiver, the lane is the kernel's two slots") {
	// SENDER: lane A an Oscillator (a sine) takes PM from lane B, a Wavetable that is silent in the mix.
	{
		Holder h;
		fs::Settings a;
		a.warp[0] = { 1, 0.3f / fs::kWarpTypes[1].fullScale, fs::kWarpSourceLaneA + 1 };
		h.seatOscillator(0, a);
		wtd::Settings b;
		b.table = 11; // Fold
		b.position = 0.4f;
		b.coarse = 12.0f;
		b.level = 0.0f;
		h.seatWavetable(1, b);
		const std::vector<float> got = h.play(0, 57.0f, kTotal, 64);
		Expect e;
		e.slot[0] = fs::slotControlsOf(a);
		e.slot[1] = tableSlot(b);
		e.slot[2] = off();
		e.slot[3] = off();
		e.route[static_cast<size_t>(fmx::routeIndex(0, 1))].fm = 0.3f;
		CHECK(maxDiff(got, kernel(e, 57.0f)) < 1e-5);
		// NOT VACUOUS: without the route the sine is a plain sine, and the two renders differ.
		Expect plain = e;
		plain.route = {};
		CHECK(maxDiff(got, kernel(plain, 57.0f)) > 0.05);
	}
	// RECEIVER: lane A a Wavetable takes PM from lane B, an Oscillator an octave up, silent in the mix.
	{
		Holder h;
		wtd::Settings a;
		a.table = 5; // Sync Sweep
		a.position = 0.7f;
		a.warp[0] = { 1, 0.25f / fs::kWarpTypes[1].fullScale, fs::kWarpSourceLaneA + 1 };
		h.seatWavetable(0, a);
		fs::Settings b;
		b.coarse = 12.0f;
		b.level = 0.0f;
		h.seatOscillator(1, b);
		const std::vector<float> got = h.play(0, 57.0f, kTotal, 64);
		Expect e;
		e.slot[0] = tableSlot(a);
		e.slot[1] = fs::slotControlsOf(b);
		e.slot[2] = off();
		e.slot[3] = off();
		e.route[static_cast<size_t>(fmx::routeIndex(0, 1))].fm = 0.25f;
		CHECK(maxDiff(got, kernel(e, 57.0f)) < 1e-5);
		Expect plain = e;
		plain.route = {};
		CHECK(maxDiff(got, kernel(plain, 57.0f)) > 0.05);
	}
}

TEST_CASE("oscillator wavetable kind: a Wavetable lane can send natively, with and without devices behind it, as an Oscillator's does") {
	using fr::SendNote;
	using fr::SendPath;
	using fr::SendRefusal;
	CHECK(fr::isNativeOscillator(&wtd::kDescriptor));
	CHECK(fr::isNativeOscillator(&fs::kDescriptor));
	CHECK_FALSE(fr::isNativeOscillator(&kGainDesc));
	CHECK_FALSE(fr::isNativeOscillator(nullptr));
	{
		Holder h;
		h.seatOscillator(0, fs::Settings {});
		h.seatWavetable(1, wtd::Settings {});
		(void)h.play(0, 57.0f, 128, 64);
		CHECK(h.sendOf(1) == fr::CanSend { SendPath::Native, SendRefusal::None, SendNote::None });
	}
	{
		Holder h;
		h.seatOscillator(0, fs::Settings {});
		h.seatWavetable(1, wtd::Settings {});
		h.gain(1, 1.0f);
		(void)h.play(0, 57.0f, 128, 64);
		CHECK(h.sendOf(1) == fr::CanSend { SendPath::Native, SendRefusal::None, SendNote::BeforeDevices });
	}
	// AND THE WAVETABLE'S ROUTES REACH THE RECEIVER THROUGH A DEVICE BEHIND IT: the modulation is the sound-maker's own, before the gain.
	{
		Holder h;
		fs::Settings a;
		a.warp[0] = { 1, 0.3f / fs::kWarpTypes[1].fullScale, fs::kWarpSourceLaneA + 1 };
		h.seatOscillator(0, a);
		wtd::Settings b;
		b.coarse = 12.0f;
		h.seatWavetable(1, b);
		h.gain(1, 0.0f);
		const std::vector<float> got = h.play(0, 57.0f, kTotal, 64);
		Expect e;
		e.slot[0] = fs::slotControlsOf(a);
		e.slot[1] = tableSlot(b);
		e.slot[2] = off();
		e.slot[3] = off();
		e.route[static_cast<size_t>(fmx::routeIndex(0, 1))].fm = 0.3f;
		// the lane's own sound is silenced by the gain; what is left is A as the kernel renders it (the sender's level does not enter A's phase)
		fmx::SlotControls silentB = e.slot[1];
		const std::vector<float> full = kernel(e, 57.0f);
		silentB.level = 0.0f;
		e.slot[1] = silentB;
		CHECK(maxDiff(got, kernel(e, 57.0f)) < 1e-4);
		CHECK(maxDiff(got, full) > 0.05);
	}
}

TEST_CASE("oscillator wavetable kind: changing the table under a held note jumps to the new table, allocates nothing, and frees nothing") {
	Holder h;
	wtd::Settings s;
	s.table = 0;
	s.position = 0.3f;
	const DeviceInstanceId id = h.seatWavetable(0, s);
	const feathers::TableSet* before0 = feathers::wavetable::builtinSet(0);
	const feathers::TableSet* before5 = feathers::wavetable::builtinSet(5);
	const uint64_t serial0 = before0->buildSerial();
	(void)h.play(0, 57.0f, 128, 64); // warm up the road
	(void)h.play(0, 57.0f, 64, 64, true, true);
	std::vector<float> first = h.play(0, 57.0f, 512, 64, true, true);
	h.setField(0, id, wtd::Param::Table, 5.0f);
	std::vector<float> second = h.play(0, 57.0f, 512, 64, false, true);
	CHECK(gAllocs == 0);
	first.insert(first.end(), second.begin(), second.end());
	// THE KERNEL'S EXPECTATION: table 0 for 512 samples, then table 5 at once (no crossfade of tables).
	wtd::Settings next = s;
	next.table = 5;
	Expect e;
	e.slot = { tableSlot(s), off(), off(), off() };
	const fmx::SlotControls swapTo = tableSlot(next);
	const std::vector<float> want = kernel(e, 57.0f, 1024, 512, &swapTo);
	// the swap lands at the next block of the holder (512 is a multiple of its 64-sample blocks)
	CHECK(maxDiff(first, want) < 1e-5);
	// NOT VACUOUS: staying on table 0 would differ after the swap point.
	CHECK(maxDiff(first, kernel(e, 57.0f), 512) > 0.01);
	// THE SETS ARE THE SAME OBJECTS, with the same serials, after the swap: nothing was rebuilt and nothing freed.
	CHECK(feathers::wavetable::builtinSet(0) == before0);
	CHECK(feathers::wavetable::builtinSet(5) == before5);
	CHECK(before0->buildSerial() == serial0);
	CHECK(before0->frames() == 64);
}

TEST_CASE("oscillator wavetable kind: a slot's controls are different controls when the table's serial differs") {
	fmx::SlotControls a, b;
	a.kind = b.kind = fmx::Kind::Table;
	a.table = b.table = feathers::wavetable::builtinSet(0);
	CHECK(a == b);
	b.tableSerial = 1;
	CHECK(a != b);
}

TEST_CASE("oscillator wavetable kind: switched off it is exact silence") {
	Holder h;
	wtd::Settings s;
	s.enabled = false;
	h.seatWavetable(0, s);
	const std::vector<float> out = h.play(0, 57.0f, kTotal, 64);
	bool allZero = true;
	for (float v : out) {
		allZero = allZero && v == 0.0f;
	}
	CHECK(allZero);
	// AND SWITCHED ON it is not (the check above is not a dead lane).
	Holder on;
	on.seatWavetable(0, wtd::Settings {});
	const std::vector<float> sound = on.play(0, 57.0f, kTotal, 64);
	CHECK(maxDiff(sound, out) > 0.1);
}

namespace {

/// THE FREQUENCY OF A SIGNAL, from its rising zero crossings (each placed by linear interpolation) over many cycles: (crossings - 1) over the time from the first to the last.
double heardHz(const std::vector<float>& x, size_t from) {
	double first = -1.0, last = -1.0;
	size_t count = 0;
	for (size_t i = from + 1; i < x.size(); ++i) {
		if (x[i - 1] < 0.0f && x[i] >= 0.0f) {
			const double t = static_cast<double>(i - 1) + static_cast<double>(-x[i - 1]) / static_cast<double>(x[i] - x[i - 1]);
			if (count == 0) {
				first = t;
			}
			last = t;
			++count;
		}
	}
	return count < 2 ? 0.0 : static_cast<double>(count - 1) * kRate / (last - first);
}

} // namespace

TEST_CASE("oscillator wavetable kind: the harmonic ratio multiplies the frequency: 3/2, 2/3 and 31/17 at C3, measured by zero crossings") {
	const double f0 = hzOf(48.0f);
	struct Case {
		int num, den;
	};
	for (const Case& c : { Case { 3, 2 }, Case { 2, 3 }, Case { 31, 17 } }) {
		INFO(c.num, "/", c.den);
		Holder h;
		wtd::Settings s; // Shapes, frame 0: a sine
		s.ratioNum = c.num;
		s.ratioDen = c.den;
		h.seatWavetable(0, s);
		const std::vector<float> x = h.play(0, 48.0f, 48000, 64);
		const double want = f0 * static_cast<double>(c.num) / static_cast<double>(c.den);
		const double heard = heardHz(x, 2048);
		CHECK(std::fabs(heard / want - 1.0) < 1e-5);
		std::printf("RATIO %d/%d: heard %.5f Hz, wanted %.5f Hz, error %.2e\n", c.num, c.den, heard, want, heard / want - 1.0);
		// NOT VACUOUS: the note's own frequency is not what is heard.
		CHECK(std::fabs(heard / f0 - 1.0) > 0.1);
	}
}

TEST_CASE("oscillator wavetable kind: ratio 1/1, and any equal pair, is the plain slot to the bit") {
	Holder plain;
	plain.seatWavetable(0, wtd::Settings {});
	const std::vector<float> base = plain.play(0, 57.0f, kTotal, 64);
	for (int n : { 1, 5, 32 }) {
		INFO(n, "/", n);
		Holder h;
		wtd::Settings s;
		s.ratioNum = n;
		s.ratioDen = n;
		h.seatWavetable(0, s);
		const std::vector<float> x = h.play(0, 57.0f, kTotal, 64);
		CHECK(std::memcmp(x.data(), base.data(), x.size() * sizeof(float)) == 0);
	}
}

TEST_CASE("oscillator wavetable kind: ratio 8/1 on a high note is the kernel at the multiplied frequency, and its mip is the one for it") {
	const float pitch = 84.0f; // C6, about 1046 Hz; times 8 is about 8.4 kHz
	Holder h;
	wtd::Settings s;
	s.table = 2; // Spectral Tilt: rich in partials
	s.position = 0.2f;
	s.ratioNum = 8;
	s.ratioDen = 1;
	h.seatWavetable(0, s);
	const std::vector<float> got = h.play(0, pitch, kTotal, 64);
	Expect e;
	e.slot = { tableSlot(s), off(), off(), off() };
	CHECK(maxDiff(got, kernel(e, pitch)) < 1e-5);
	// THE MIP is the kernel's for 8 x the note.
	fmx::Controls c;
	for (fmx::SlotControls& slot : c.slot) {
		slot = off();
	}
	c.slot[0] = tableSlot(s);
	fmx::Voice v;
	v.setSampleRate(kRate);
	v.setControls(c);
	v.noteOn(hzOf(pitch), 7);
	std::vector<float> out(64);
	v.renderMono(out.data(), 32);
	CHECK(v.mipForTest(0) == feathers::shapesMipFor(hzOf(pitch) * 8.0, kRate));
	CHECK(v.mipForTest(0) > feathers::shapesMipFor(hzOf(pitch), kRate)); // the multiplied frequency needs a duller mip than the note
}

TEST_CASE("oscillator wavetable kind: a PM sender at ratio 3/1 modulates its receiver as the kernel's slot at 3 x the pitch does") {
	Holder h;
	fs::Settings a;
	a.warp[0] = { 1, 0.3f / fs::kWarpTypes[1].fullScale, fs::kWarpSourceLaneA + 1 };
	h.seatOscillator(0, a);
	wtd::Settings b;
	b.table = 11; // Fold
	b.position = 0.4f;
	b.level = 0.0f;
	b.ratioNum = 3;
	b.ratioDen = 1;
	h.seatWavetable(1, b);
	const std::vector<float> got = h.play(0, 57.0f, kTotal, 64);
	Expect e;
	e.slot[0] = fs::slotControlsOf(a);
	e.slot[1] = tableSlot(b);
	e.slot[2] = off();
	e.slot[3] = off();
	e.route[static_cast<size_t>(fmx::routeIndex(0, 1))].fm = 0.3f;
	CHECK(maxDiff(got, kernel(e, 57.0f)) < 1e-5);
	// AND THE SAME WITH THE RATIO AS SEMITONES: 12 log2 3 in Coarse, as close as a float allows.
	wtd::Settings semis = b;
	semis.ratioNum = 1;
	semis.ratioDen = 1;
	semis.coarse = static_cast<float>(12.0 * std::log2(3.0));
	Expect viaCoarse = e;
	viaCoarse.slot[1] = tableSlot(semis);
	CHECK(maxDiff(kernel(viaCoarse, 57.0f), kernel(e, 57.0f)) < 2e-3);
	// NOT VACUOUS: at 1/1 the receiver hears something else.
	wtd::Settings plain = b;
	plain.ratioNum = 1;
	Expect unity = e;
	unity.slot[1] = tableSlot(plain);
	CHECK(maxDiff(kernel(unity, 57.0f), kernel(e, 57.0f)) > 0.05);
}

TEST_CASE("oscillator wavetable kind: the stack keys reach the slot as its parts, detune and spread, round-trip through a row clamped, and an old row (none of them) reads Count 1, Detune 10, Spread 0") {
	Holder prepared; // the built-in tables are built when a device is prepared
	prepared.seatWavetable(0, wtd::Settings {});
	wtd::Settings plain;
	const fmx::SlotControls base = tableSlot(plain);
	CHECK(base.parts == 1);
	CHECK(base.spread == 0.0f);
	wtd::Settings s = plain;
	s.stackCount = 5;
	s.stackDetune = 23.5f;
	s.stackSpread = 0.4f;
	const fmx::SlotControls c = tableSlot(s);
	CHECK(c.parts == 5);
	CHECK(c.detuneCents == 23.5f);
	CHECK(c.spread == 0.4f);
	CHECK(c.coarseSemitones == base.coarseSemitones);
	const wtd::Row row = wtd::rowOf(s);
	const wtd::Settings back = wtd::stateOf(row, row.size());
	CHECK(back.stackCount == 5);
	CHECK(back.stackDetune == 23.5f);
	CHECK(back.stackSpread == 0.4f);
	wtd::Row wild = row;
	wild[static_cast<size_t>(wtd::Param::StackCount)] = 99.0f;
	wild[static_cast<size_t>(wtd::Param::StackDetune)] = 500.0f;
	wild[static_cast<size_t>(wtd::Param::StackSpread)] = -3.0f;
	const wtd::Settings clamped = wtd::stateOf(wild, wild.size());
	CHECK(clamped.stackCount == 8);
	CHECK(clamped.stackDetune == 50.0f);
	CHECK(clamped.stackSpread == 0.0f);
	const wtd::Settings old = wtd::stateOf(row, static_cast<size_t>(wtd::Param::StackCount)); // a row written before the stack existed
	CHECK(old.stackCount == 1);
	CHECK(old.stackDetune == 10.0f);
	CHECK(old.stackSpread == 0.0f);
	// THE KEYS MIRROR THE OSCILLATOR'S: the same range, default and flags, key for key.
	for (const auto& [wt, fs] : { std::pair { wtd::Param::StackCount, feathers::fx::fmsource::Param::StackCount }, std::pair { wtd::Param::StackDetune, feathers::fx::fmsource::Param::StackDetune },
	                              std::pair { wtd::Param::StackSpread, feathers::fx::fmsource::Param::StackSpread } }) {
		const auto& a = wtd::kParamDescs[static_cast<size_t>(wt)];
		const auto& b = feathers::fx::fmsource::kParamDescs[static_cast<size_t>(fs)];
		CAPTURE(a.key);
		CHECK(a.min == b.min);
		CHECK(a.max == b.max);
		CHECK(a.def == b.def);
		CHECK(a.stepped == b.stepped);
		CHECK(a.unit == b.unit);
		CHECK(a.modulatable == b.modulatable);
	}
}

TEST_CASE("oscillator wavetable kind: a lane at Count 4 and Detune 30 is the kernel's four-part table slot, and at Count 1 the Detune and Spread leave the sound as it was, to the bit") {
	wtd::Settings four;
	four.stackCount = 4;
	four.stackDetune = 30.0f;
	Holder h;
	h.seatWavetable(0, four);
	const std::vector<float> got = h.play(0, 57.0f, kTotal, 64);
	Expect e;
	e.slot = { tableSlot(four), off(), off(), off() };
	CHECK(e.slot[0].parts == 4);
	const std::vector<float> want = kernel(e, 57.0f);
	CHECK(maxDiff(got, want) < 1e-6);
	Holder plainHolder;
	plainHolder.seatWavetable(0, wtd::Settings {});
	const std::vector<float> plain = plainHolder.play(0, 57.0f, kTotal, 64);
	CHECK(maxDiff(got, plain) > 0.05); // the control: it is not the plain sound
	wtd::Settings one;
	one.stackDetune = 50.0f;
	one.stackSpread = 0.9f;
	Holder oneHolder;
	oneHolder.seatWavetable(0, one);
	const std::vector<float> withKnobs = oneHolder.play(0, 57.0f, kTotal, 64);
	CHECK(std::memcmp(withKnobs.data(), plain.data(), plain.size() * sizeof(float)) == 0);
}
