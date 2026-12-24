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
 */// THE ROOT CHAIN (chain 2) THROUGH THE RECORD, THE SAVE AND THE CONVERGER: the engine's own chain holds one oscillator-type source and is addressed by nothing a hand uses. Empty, the saved document and the lane
// are what they were without it. Not a DSP test: the engine's run-first order is the engine suite's.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "backplane/container_bodies.h"
#include "fx/clip/clip_types.h"
#include "fx/delay/delay_types.h"
#include "fx/eq/eq_types.h"
#include "fx/filter/filter_types.h"
#include "fx/harm/harm_types.h"
#include "mod/stereo/stereo_types.h"
#include "dsp/fm_voice.h"
#include "mod/dahdsr/dahdsr_types.h"
#include "mod/follower/follower_types.h"
#include "rack/scene_table.h"
#include "rack/rack_axes.h"
#include "rack/rack_engine.h"
#include "rack_endpoints.h"
#include "fx/fmsource/fm_source_types.h"
#include "plugin/editor_lanes.h"
#include "plugin/synth.h"
#include "fx/fmrack/fm_rack_types.h"
#include "platform_pin.h"
#include "plugin/audition.h"
#include "plugin/device_registry.h"
#include "plugin/feathers_chains.h"
#include "plugin/gui_bridge.h"
#include "plugin/lane_rack.h"
#include "rack/chain_record.h"
#include "rack/converger.h"
#include "rack/inner_chain.h"
#include "rack/rack_bridge.h"
#include "rack/rack_state.h"

#include <algorithm>
#include <array>
#include <complex>
#include <functional>
#include <memory>
#include <string>
#include <cstdint>
#include <cmath>
#include <cstring>
#include <atomic>
#include <cstdlib>
#include <new>
#include <vector>

using namespace feathers;

// THE AUDIO ROAD'S ALLOCATIONS: this binary counts what `operator new` is asked for while the test thread is inside a render call (`gAudio`), so a case can say that a change of Width allocates nothing.
namespace {
thread_local bool gAudio = false;
std::atomic<long> gAudioAllocs { 0 };
void* countedNew(std::size_t n) {
	if (gAudio) {
		gAudioAllocs.fetch_add(1, std::memory_order_relaxed);
	}
	void* p = std::malloc(n == 0 ? 1 : n);
	if (p == nullptr) {
		throw std::bad_alloc();
	}
	return p;
}
} // namespace
void* operator new(std::size_t n) { return countedNew(n); }
void* operator new[](std::size_t n) { return countedNew(n); }
void* operator new(std::size_t n, std::align_val_t) { return countedNew(n); }
void* operator new[](std::size_t n, std::align_val_t) { return countedNew(n); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }
void operator delete(void* p, std::align_val_t) noexcept { std::free(p); }
void operator delete[](void* p, std::align_val_t) noexcept { std::free(p); }
void operator delete(void* p, std::size_t, std::align_val_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t, std::align_val_t) noexcept { std::free(p); }
#include "nothrow_new_forwarding.h"

namespace {

namespace fr = feathers::fx::fmrack;

struct MemoryStream {
	std::vector<uint8_t> bytes;
	size_t readPos { 0 };
	static int64_t CLAP_ABI writeFn(const clap_ostream* stream, const void* buffer, uint64_t size) {
		auto* self = static_cast<MemoryStream*>(stream->ctx);
		const auto* src = static_cast<const uint8_t*>(buffer);
		self->bytes.insert(self->bytes.end(), src, src + size);
		return static_cast<int64_t>(size);
	}
	static int64_t CLAP_ABI readFn(const clap_istream* stream, void* buffer, uint64_t size) {
		auto* self = static_cast<MemoryStream*>(stream->ctx);
		const size_t n = std::min<size_t>(size, self->bytes.size() - self->readPos);
		std::memcpy(buffer, self->bytes.data() + self->readPos, n);
		self->readPos += n;
		return static_cast<int64_t>(n);
	}
	clap_ostream out() { return clap_ostream { this, writeFn }; }
	clap_istream in() {
		readPos = 0;
		return clap_istream { this, readFn };
	}
};

size_t chainsOf(const rack::RackPatch& patch) {
	size_t chains = 0;
	for (const rack::RackPatch::Device& d : patch.device) {
		chains = std::max<size_t>(chains, d.chain + 1);
	}
	return chains;
}

} // namespace

// SCENES' PER-SOUND EDITING IS SWITCHED OFF IN THE PRODUCT (`rack/scene_table.h`); the cases in this file that test the dormant code run with the switch on, and the cases
// that say what the product does with it off (an ordinary base edit, no offset, a saved member ignored) turn it off for their own length.
static const feathers::rack::ScenesOnForTest kScenesOnForThisBinary { true };

TEST_CASE("root chain: the record has three chains, and an empty root leaves the saved lane exactly two chains of the user's devices") {
	ParamBridge bridge;
	CHECK(bridge.chainRecord().chainCount() == kFeathersChainCount);
	CHECK(bridge.rootDevice() == kNoInstance);
	REQUIRE(bridge.addFxDevice("clip") != kNoPosition);
	const rack::RackPatch saved = bridge.chainsPatch(false);
	CHECK(chainsOf(saved) == 2); // the root contributes nothing to a document while it is empty
	for (const rack::RackPatch::Device& d : saved.device) {
		CHECK(d.chain < 2);
	}
}

TEST_CASE("root chain: seatRoot takes a source and nothing else, keeps the same kind, replaces another, and no hand-driven verb reaches the chain") {
	ParamBridge bridge;
	CHECK(bridge.seatRoot("clip") == kNoInstance); // an audio device is not a source
	CHECK(bridge.seatRoot(nullptr) == kNoInstance);
	CHECK(bridge.chainRecord().length(kRootChain) == 0);
	const size_t lane0 = bridge.fxDeviceCount();
	const std::vector<uint8_t> body = fr::defaultBody(hostCatalogue());
	const DeviceInstanceId root = bridge.seatRoot(fr::kTraits.tag, body);
	REQUIRE(root != kNoInstance);
	CHECK(bridge.rootDevice() == root);
	CHECK(bridge.isRootDevice(root));
	CHECK(bridge.chainRecord().chainOf(root) == kRootChain);
	CHECK(bridge.fxBodies().has(root));
	// THE SAME KIND AGAIN KEEPS THE DEVICE (its settings stand), and the lane never sees it.
	CHECK(bridge.seatRoot(fr::kTraits.tag) == root);
	CHECK(bridge.fxDeviceCount() == lane0); // the lane's count and positions never include it
	CHECK(bridge.fxSlotOf(root) == kNoPosition);
	// THE STRUCTURAL VERBS ARE THE LANE'S AND THE STRIP'S (the generic ones are private): emptying both leaves the root where it stands.
	while (bridge.removeFxDevice(0)) {
	}
	while (bridge.removeRackDevice(0)) {
	}
	CHECK(bridge.fxDeviceCount() == 0);
	CHECK(bridge.rootDevice() == root);
	CHECK(bridge.chainRecord().length(kRootChain) == 1);
	// AND THE LANE IS THE USER'S: its first add lands at position 0, ahead of nothing the root could be.
	CHECK(bridge.addFxDevice("clip") == 0);
	CHECK(bridge.chainRecord().chainOf(root) == kRootChain);
	CHECK(bridge.clearRoot());
	CHECK(bridge.rootDevice() == kNoInstance);
	CHECK(!bridge.clearRoot());
	CHECK(bridge.fxDeviceCount() == 1);
}

TEST_CASE("root chain: a save with a root carries it as chain 2 under its id with its body, and a fresh bridge loads it back; a lane-only save loads with an empty root") {
	ParamBridge writer;
	REQUIRE(writer.addFxDevice("clip") != kNoPosition);
	const std::vector<uint8_t> body = fr::defaultBody(hostCatalogue());
	const DeviceInstanceId root = writer.seatRoot(fr::kTraits.tag, body);
	REQUIRE(root != kNoInstance);
	MemoryStream stream;
	clap_ostream out = stream.out();
	REQUIRE(saveChainsBlock(&out, writer.chainsPatch()));
	{
		ParamBridge reader;
		clap_istream in = stream.in();
		rack::RackPatch patch;
		bool present = false;
		REQUIRE(loadChainsBlock(&in, &patch, &present));
		REQUIRE(present);
		CHECK(chainsOf(patch) == 3);
		(void)reader.restoreChains(patch);
		CHECK(reader.rootDevice() == root);
		CHECK(reader.chainRecord().chainOf(root) == kRootChain);
		CHECK(device::sameTag(reader.chainRecord().rowOf(root).tag.data(), fr::kTraits.tag));
		const std::span<const uint8_t> got = reader.fxBodies().bodyFor(root);
		REQUIRE(got.size() == body.size());
		CHECK(std::memcmp(got.data(), body.data(), body.size()) == 0);
		CHECK(reader.fxDeviceCount() == writer.fxDeviceCount());
	}
	// A PATCH WITH NO ROOT (every patch saved before it) LOADS INTO A BRIDGE THAT HAD ONE, EMPTYING IT.
	ParamBridge plain;
	REQUIRE(plain.addFxDevice("clip") != kNoPosition);
	const rack::RackPatch lane = plain.chainsPatch(false);
	CHECK(chainsOf(lane) == 2);
	ParamBridge had;
	REQUIRE(had.seatRoot(fr::kTraits.tag) != kNoInstance);
	(void)had.restoreChains(lane);
	CHECK(had.rootDevice() == kNoInstance);
	CHECK(had.fxDeviceCount() == plain.fxDeviceCount());
}

TEST_CASE("root chain: the converger provisions and adopts the root's device in chain 2, and the lane's devices are untouched by it") {
	ParamBridge bridge;
	REQUIRE(bridge.addFxDevice("clip") != kNoPosition);
	const DeviceInstanceId root = bridge.seatRoot(fr::kTraits.tag, fr::defaultBody(hostCatalogue()));
	REQUIRE(root != kNoInstance);
	// THE POLICY THE CONVERGER SEATS BY: the root takes a source and the lane and strip do not take the root's kind by this rule.
	const device::Descriptor* clipDesc = hostCatalogue()("clip");
	const device::Descriptor* rootDesc = hostCatalogue()(fr::kTraits.tag);
	REQUIRE(clipDesc != nullptr);
	REQUIRE(rootDesc != nullptr);
	CHECK(LaneRack::fits(*rootDesc, kRootChain));
	CHECK(!LaneRack::fits(*clipDesc, kRootChain));
	CHECK(LaneRack::fits(*clipDesc, kLaneChain));
	CHECK(!LaneRack::fits(*rootDesc, kLaneChain)); // a source is the root's alone
	CHECK(!LaneRack::fits(*rootDesc, kStripChain));
	CHECK(!maySitInLane(*rootDesc)); // and the lane's menus never offer it
	CHECK(maySitInLane(*clipDesc));
	LaneRack lane;
	lane.prepare(48000.0, 0, 4096);
	const rack::ChainState& state = bridge.chainState();
	REQUIRE(state.chainCount() == kFeathersChainCount);
	(void)lane.provision(state, 1, &bridge.fxBodies());
	lane.sync(state, 1, device::NoteContext {}, device::TransportClock::unknown());
	lane.finish();
	CHECK(lane.deviceOfStatePosition(kRootChain, 0) == root);
	CHECK(lane.storageOfForTest(root) != nullptr);
	const DeviceInstanceId clip = lane.deviceOfStatePosition(kLaneChain, 0);
	CHECK(clip != kNoInstance);
	CHECK(clip != root);
	CHECK(lane.storageOfForTest(clip) != nullptr);
}

TEST_CASE("root chain: a record built with its root chain named takes a source there and refuses a non-source, and a source outside it") {
	backplane::InstanceCounter withIds;
	backplane::InstanceCounter withoutIds;
	rack::ChainRecord with { feathersAxes(), kFeathersChainCapacities, hostCatalogue(), withIds, &backplane::permitAll, kRootChain };
	rack::ChainRecord without { feathersAxes(), kFeathersChainCapacities, hostCatalogue(), withoutIds, &backplane::permitAll };
	REQUIRE(with.chainCount() == kFeathersChainCount);
	// THE FM RACK IS A SOURCE: a graph that knows its root takes it there and refuses it in the lane, and refuses a non-source in the root; one that does not know a root takes either anywhere.
	CHECK(with.insert(kRootChain, 0, "clip") == kNoInstance);
	CHECK(with.insert(kLaneChain, 0, fr::kTraits.tag) == kNoInstance);
	CHECK(with.insert(kRootChain, 0, fr::kTraits.tag) != kNoInstance);
	CHECK(with.insert(kLaneChain, 0, "clip") != kNoInstance);
	CHECK(without.insert(kLaneChain, 0, fr::kTraits.tag) != kNoInstance);
	CHECK(without.insert(kRootChain, 0, "clip") != kNoInstance);
}

TEST_CASE("root chain: a source device is per voice whenever the host has voices, and only then") {
	// A SINGLE-STAGE SOURCE: the FM Rack's descriptor with its two-stage hook taken off.
	device::AudioOps oneStage = *fr::kDescriptor.audio;
	oneStage.beginPerVoiceBlock = nullptr;
	device::Descriptor source = fr::kDescriptor;
	source.audio = &oneStage;
	device::Descriptor plain = source;
	plain.traits.source = false;
	const rack::DeviceState row;
	const rack::ChainState state(kMaxDeviceSlots, kFeathersChainCount);
	CHECK(rack::Converger::wantsVoices(source, row, state, 8));
	CHECK(!rack::Converger::wantsVoices(source, row, state, 0));
	CHECK(!rack::Converger::wantsVoices(plain, row, state, 8)); // the same descriptor without the trait is not
	// THE FM RACK ITSELF IS TWO-STAGE (its voices run inside it, on one instance): a source of that kind is given no instance per voice.
	CHECK(fr::kDescriptor.traits.source);
	CHECK(!rack::Converger::wantsVoices(fr::kDescriptor, row, state, 8));
}
namespace {

/// THE FM RACK AS THE HOST RUNS IT, with the registry's own devices: built through its ops, its four sources loaded from the default body, one voice's blocks through the per-voice stage and then the bus stage, as a block runs.
struct RealRack {
	void* storage = nullptr;
	RealRack() {
		const device::AudioOps& ops = fr::kAudioOps;
		storage = ::operator new(ops.stateBytes, std::align_val_t(ops.stateAlign));
		ops.construct(storage);
		fr::kContainerOps.adopt(storage, hostCatalogue());
		fr::kContainerOps.setVoices(storage, 4);
		ops.prepare(storage, 48000.0, 256);
		const std::vector<uint8_t> body = fr::defaultBody(hostCatalogue());
		REQUIRE(fr::kContainerOps.loadState(storage, body.data(), body.size()));
		fr::Settings s;
		s.enabled = true;
		const fr::Row row = fr::rowOf(s);
		ops.setFields(storage, row.data(), row.size());
		fr::laneOf(storage, 0)->bridge()->drain();
	}
	~RealRack() {
		fr::kAudioOps.destruct(storage);
		::operator delete(storage, std::align_val_t(fr::kAudioOps.stateAlign));
	}
	RealRack(const RealRack&) = delete;
	RealRack& operator=(const RealRack&) = delete;
	/// A REAL DEVICE FROM THE REGISTRY in lane A after its source, one control set.
	DeviceInstanceId add(const char* tag, size_t control, float value) {
		rack::RackBridge* b = fr::laneOf(storage, 0)->bridge();
		const DeviceInstanceId id = b->addDevice(tag);
		REQUIRE(id != kNoInstance);
		b->setField(id, control, value);
		b->drain();
		return id;
	}
	/// THE LEFT CHANNEL OF ONE NOTE, as the plugin runs it.
	std::vector<float> samples(int total = 4096, int cut = 256) {
		fr::kAudioOps.resetVoice(storage, 0);
		device::NoteContext note;
		note.pitchSemitones = 57.0f;
		note.gate = true;
		std::vector<float> out;
		for (int at = 0; at < total; at += cut) {
			std::vector<float> l(static_cast<size_t>(cut), 0.0f), r(static_cast<size_t>(cut), 0.0f);
			fr::kAudioOps.beginPerVoiceBlock(storage);
			fr::kAudioOps.processVoice(storage, 0, l.data(), r.data(), cut, note);
			fr::kAudioOps.processStereo(storage, l.data(), r.data(), cut);
			out.insert(out.end(), l.begin(), l.end());
		}
		return out;
	}
	[[nodiscard]] rack::RackBridge* laneA() const { return fr::laneOf(storage, 0)->bridge(); }
	/// A DEVICE AT THE HEAD OF LANE A, before whatever is there.
	DeviceInstanceId addFirst(const char* tag, size_t control, float value) {
		const DeviceInstanceId id = add(tag, control, value);
		REQUIRE(laneA()->moveDeviceTo(id, 0));
		laneA()->drain();
		return id;
	}
	/// THE BLOCK, as the plugin runs it: the begin, the voice's stage, then the bus stage over the voices' sum. The RMS of the last half.
	double rms(int total = 4096, int cut = 256) {
		fr::kAudioOps.resetVoice(storage, 0);
		device::NoteContext note;
		note.pitchSemitones = 57.0f;
		note.gate = true;
		double sum = 0.0;
		int counted = 0;
		for (int at = 0; at < total; at += cut) {
			std::vector<float> l(static_cast<size_t>(cut), 0.0f), r(static_cast<size_t>(cut), 0.0f);
			fr::kAudioOps.beginPerVoiceBlock(storage);
			fr::kAudioOps.processVoice(storage, 0, l.data(), r.data(), cut, note);
			fr::kAudioOps.processStereo(storage, l.data(), r.data(), cut);
			if (at >= total / 2) {
				for (float v : l) {
					sum += static_cast<double>(v) * v;
					++counted;
				}
			}
		}
		return std::sqrt(sum / counted);
	}
};

/// THE VOICE'S OWN GAIN, as the host applies it to the voice's buffer and then reports it: a 2 ms-style attack up from zero, a level, then a release down to zero.
float hostGainAt(int sample, int total) {
	const int edge = 480;
	if (sample < edge) {
		return static_cast<float>(sample + 1) / static_cast<float>(edge);
	}
	if (sample >= total - edge) {
		return static_cast<float>(total - sample) / static_cast<float>(edge);
	}
	return 0.8f;
}

/// ONE VOICE THROUGH THE FM RACK AS THE HOST RUNS A CHUNK, in pieces of `cut`: the begin, the voice's stage, the host's gain on the voice's buffer and its report (`voiceApplied`), then the bus stage. The left channel of the whole run.
std::vector<float> hostRun(RealRack& rack, int total, int cut) {
	fr::kAudioOps.resetVoice(rack.storage, 0);
	device::NoteContext note;
	note.pitchSemitones = 57.0f;
	note.gate = true;
	std::vector<float> out;
	for (int at = 0; at < total; at += cut) {
		const int n = std::min(cut, total - at);
		std::vector<float> l(static_cast<size_t>(n), 0.0f), r(static_cast<size_t>(n), 0.0f), g(static_cast<size_t>(n));
		fr::kAudioOps.beginPerVoiceBlock(rack.storage);
		fr::kAudioOps.processVoice(rack.storage, 0, l.data(), r.data(), n, note);
		for (int k = 0; k < n; ++k) {
			g[static_cast<size_t>(k)] = hostGainAt(at + k, total);
			l[static_cast<size_t>(k)] *= g[static_cast<size_t>(k)];
			r[static_cast<size_t>(k)] *= g[static_cast<size_t>(k)];
		}
		fr::kAudioOps.voiceApplied(rack.storage, 0, g.data(), n);
		fr::kAudioOps.processStereo(rack.storage, l.data(), r.data(), n);
		out.insert(out.end(), l.begin(), l.end());
	}
	return out;
}

} // namespace

TEST_CASE("fm rack, real devices: a flat EQ in an oscillator's chain (a bus device) leaves the voice as it was, edges and level included, at any chunk size") {
	namespace eq = feathers::fx::eq;
	REQUIRE(eq::kTraits.perVoiceControl < 0); // no per-voice road: it runs on the slot's bus
	const int total = 8192;
	for (const int cut : { 1, 7, 32, 64, 256 }) {
		CAPTURE(cut);
		RealRack plain;
		const std::vector<float> want = hostRun(plain, total, cut);
		RealRack flat;
		flat.add(eq::kTraits.tag, static_cast<size_t>(eq::Param::Enabled), 1.0f);
		const std::vector<float> got = hostRun(flat, total, cut);
		REQUIRE(got.size() == want.size());
		float peak = 0.0f;
		float worst = 0.0f;
		for (size_t i = 0; i < want.size(); ++i) {
			peak = std::max(peak, std::abs(want[i]));
			worst = std::max(worst, std::abs(got[i] - want[i]));
		}
		CAPTURE(peak);
		CAPTURE(worst);
		REQUIRE(peak > 0.05f); // it sounds
		CHECK(worst < 1.0e-3f * peak);
	}
}

namespace {

/// A CONFIGURATION OF THE WHOLE ROAD: the sample rate, a stack, the four oscillators sounding with routes and Width, a chord, and where the flat EQ goes.
struct Road {
	double rate = 48000.0;
	int stack = 1;
	double detuneCents = 0.0;
	double spread = 0.0;
	int* sounding = nullptr; // when set, receives the synth's sounding voice count at the end of the held part
	float master = 1.0f; // the holder's Master, when fourSlots sets it
	float width = 0.7f; // the holder's Width, when fourSlots sets it
	bool pair = false; // two oscillators only: A a sine carrier in the mix, B a sine modulator (level 0) heard by A as PM, C and D off; Width as `width`
	float pairAmount = 0.2f; // A's PM amount from B (an index of four cycles at 1)
	float bPhase = 0.0f; // B's start phase in cycles; 0.5 turns the modulator over exactly
	std::vector<std::pair<int, float>> widthAt; // Width changes at host frames (a multiple of `block`), through the holder's own control
	std::vector<const char*> outerTags; // devices added to the main FX lane after the holder, each set Poly on where it has the control
	int countFrom = -1; // from this host frame the renders are counted for audio-thread allocations (`Heard::allocs`), -1 never
	bool wtB = false; // lane B's oscillator is a Wavetable (its Level `bLevel`), with the pair road's A hearing it as PM
	float bLevel = 0.6f; // the Wavetable's Level in lane B
	float aLevel = 1.0f; // lane A's level (pair road)
	float bOscLevel = 0.0f; // the pair road's lane B Oscillator's level (silent by default: a modulator)
	int bTarget = -1; // the control of lane B's device the Split reaches: an `fx::fmsource::Param` (the Oscillator B); -1 its Level
	float bPosition = 0.0f; // the Wavetable's Position in lane B
	int bCount = 1; // the Wavetable's stack Count in lane B
	bool bRemoveFund = false; // the Wavetable's Remove Fundamental switch
	int bWarpType = 0; // lane B's first warp: an index into the warp table (0: none), at `bWarpAmount`
	float bWarpAmount = 0.5f;
	float bSaw = 0.0f; // the pair road's lane B Oscillator's saw share (its sine is the rest)
	bool splitOnA = false; // a Stereo tool in lane A, its Split routed to A's first warp Amount (a PM from B) at `splitAmountA`
	float splitAmountA = 0.0f;
	bool splitInB = false; // a Stereo tool in lane B, its Split routed to the Wavetable's Level at `splitAmount`
	float splitAmount = 0.0f;
	std::vector<std::pair<int, float>> splitAt; // the route's amount set at host frames (a multiple of `block`); 0 takes the route away
	bool reload = false; // the road is saved before it plays, and played from a fresh bridge and synth that loaded the save
	bool fourSlots = false; // all four oscillators sound, with routes between them, and Width up
	std::vector<int> notes { 57 };
	int eqLanes = 0; // bit i: a flat EQ after oscillator i's source
	bool allOff = false; // every oscillator switched off (its Enabled)
	const std::vector<float>* eqRow = nullptr; // the EQ's whole row (null: its defaults, flat)
	bool noOscillator = false; // lane A's oscillator removed (before any device is added)
	bool oscillatorInFxLane = false; // an Oscillator in the main FX lane
	const char* deviceTag = nullptr; // the device put after the source in the chosen lanes (null: the EQ)
	int harmLane = -1; // a Harm in this lane (after the Oscillator, which is removed unless keepOscillator), before the lane's other devices
	bool harmPoly = true;
	bool keepOscillator = false;
	bool noise0 = false; // lane A's Oscillator is a Noise kind
	std::vector<std::pair<size_t, float>> deviceFields; // fields of the device put after the source, besides its Enabled and the EQ row
	bool strip = false; // Voice Level is left to the strip's envelope, as the plugin's default patch has it (the bridge routes it)
	int block = 256;
	int held = 40960;
	int released = 4096;
	/// THE OSCILLATORS' STACKS: lane i's Oscillator gets these settings when `set` (its other controls at the defaults, a sine at full level).
	struct StackLane {
		bool set = false;
		bool enabled = true;
		int count = 1;
		float detune = 10.0f;
		float spread = 0.0f;
		bool poly = true;
		float level = 1.0f;
	};
	std::array<StackLane, 4> stackLane {};
	/// A LANE'S STACK CONTROLS MOVED at a host frame (a multiple of `block`), through the lane's own bridge.
	struct StackChange {
		int frame;
		size_t lane;
		int count;
		float detune;
		float spread;
	};
	std::vector<StackChange> stackAt;
	std::vector<std::pair<int, int>> noteAt; // notes struck at host frames (a multiple of `block`), besides `notes` at frame 0
	/// THE STRIP'S ENVELOPE ROUTED TO LANE A'S STACK CONTROL: 0 none, 1 Detune, 2 Spread, at `routeAmount`.
	int routeTo = 0;
	float routeAmount = 0.0f;
	std::vector<std::pair<int, double>> voiceCountAt; // the Voice Count setting moved at host frames (a multiple of `block`)
	std::function<void(feathers::Synth&, int)> perBlock; // called after each render block with the host frame of the block's start
};

struct Heard {
	std::vector<float> left, right;
	std::vector<float> routed; // lane A's Oscillator row as the engine resolved it for voice 0 at the end of the held part (when `routeTo` is set)
	std::vector<char> stereoChunk; // the synth's chunk choice after each render call (the last chunk of the call)
	long allocs = 0;
	int fmParts = 0; // the parts a note cost the FM engine at the end of the render
	std::vector<int> sounding, cost; // after each render call: the voices sounding, and what the live voices cost (the sum the note budget keeps within its limit)
};

Heard throughTheSynth(const Road& road) {
	namespace fsrc = feathers::fx::fmsource;
	ParamSet params;
	Synth synth { params };
	synth.activate(road.rate, 4096);
	params.setBase(static_cast<clap_id>(ParamId::OscType), static_cast<double>(OscType::Fm));
	params.setBase(static_cast<clap_id>(ParamId::Level), 1.0);
	if (!road.strip) {
		params.setBase(static_cast<clap_id>(ParamId::VoiceLevel), 1.0);
	}
	params.setBase(static_cast<clap_id>(ParamId::VoiceCount), 16.0);
	params.setBase(static_cast<clap_id>(ParamId::StackCount), static_cast<double>(road.stack));
	params.setBase(static_cast<clap_id>(ParamId::StackDetune), road.detuneCents);
	params.setBase(static_cast<clap_id>(ParamId::StackSpread), road.spread);
	ParamBridge bridge;
	if (road.routeTo != 0) {
		synth.setOuterGateMaker(&ParamBridge::outerGateOver, &bridge);
	}
	REQUIRE(bridge.provisionRoot(true));
	if (road.oscillatorInFxLane) {
		(void)bridge.addFxDevice(fx::fmsource::kTraits.tag);
	}
	for (const char* tag : road.outerTags) {
		const size_t at = bridge.addFxDevice(tag);
		REQUIRE(at != kNoPosition);
		if (std::string(tag) == fx::filter::kTraits.tag) {
			bridge.setDeviceControl(bridge.fxDeviceAt(at), static_cast<size_t>(fx::filter::Param::Poly), 1.0f);
		}
	}
	(void)synth.provisionDevices(bridge.chainState(), bridge.publishedChains().sequence(), &bridge.fxBodies());
	(void)publishEditorLanes(bridge, params, synth);
	const DeviceInstanceId head = bridge.rootDevice();
	void* surface = bridge.fxBodies().surfaceOf(head);
	REQUIRE(surface != nullptr);
	if (road.fourSlots || road.pair) {
		std::array<fsrc::Settings, 4> lane {};
		lane[0].saw = 1.0f;
		lane[0].level = 0.6f;
		lane[1].coarse = 12.0f;
		lane[1].level = 0.4f;
		lane[2].kind = static_cast<int>(fsrc::Kind::Noise);
		lane[2].level = 0.1f;
		lane[3].kind = static_cast<int>(fsrc::Kind::Sub);
		lane[3].level = 0.3f;
		if (road.pair) {
			lane = {};
			lane[0].level = road.aLevel;
			lane[1].coarse = 12.0f;
			lane[1].level = road.bOscLevel;
			lane[1].saw = road.bSaw;
			if (road.bWarpType > 0 && !road.wtB) {
				lane[1].warp[0].type = road.bWarpType;
				lane[1].warp[0].amount = road.bWarpAmount;
			}
			lane[1].phase = road.bPhase;
			lane[2].enabled = false;
			lane[3].enabled = false;
		}
		for (size_t i = 0; i < 4; ++i) {
			rack::RackBridge* inner = fr::laneOf(surface, i)->bridge();
			const DeviceInstanceId source = inner->deviceAtPosition(0);
			const fsrc::Row row = fsrc::rowOf(lane[i]);
			for (size_t f = 0; f < row.size(); ++f) {
				inner->setField(source, f, row[f]);
			}
			inner->drain();
		}
		// THE WARPS: A hears B (PM) and C (AM); B hears C (PM) and D (RM).
		const auto warp = [&](size_t at, size_t slot, int type, float amount, int from) {
			rack::RackBridge* inner = fr::laneOf(surface, at)->bridge();
			const DeviceInstanceId source = inner->deviceAtPosition(0);
			const size_t first = static_cast<size_t>(fsrc::Param::Warp1Type) + 4 * slot;
			inner->setField(source, first, static_cast<float>(type));
			inner->setField(source, first + 1, amount);
			inner->setField(source, first + 2, static_cast<float>(fsrc::kWarpSourceLaneA + from));
			inner->drain();
		};
		if (road.pair) {
			warp(0, 0, 1, road.pairAmount, 1);
		}
		else {
			warp(0, 0, 1, 0.15f, 1);
			warp(0, 1, 2, 0.3f, 2);
			warp(1, 0, 1, 0.05f, 2);
			warp(1, 1, 3, 0.3f, 3);
		}
		bridge.setDeviceControl(head, static_cast<size_t>(fr::Param::Width), road.width);
		bridge.setDeviceControl(head, static_cast<size_t>(fr::Param::Master), road.master);
		(void)publishEditorLanes(bridge, params, synth); // the holder's own controls reach the synth through this publish
	}
	if (road.splitOnA) {
		rack::RackBridge* laneA = fr::laneOf(surface, 0)->bridge();
		const DeviceInstanceId sourceA = laneA->deviceAtPosition(0);
		const DeviceInstanceId toolA = laneA->addDevice(mod::stereo::kTraits.tag);
		REQUIRE(toolA != kNoInstance);
		laneA->setField(toolA, static_cast<size_t>(mod::stereo::Param::In), 1.0f);
		laneA->drain();
		laneA->setRouteAmount(backplane::Source::output(toolA, static_cast<size_t>(mod::stereo::Output::Split)), backplane::Destination::control(sourceA, static_cast<size_t>(fsrc::Param::Warp1Amount)), road.splitAmountA);
		laneA->drain();
		(void)publishEditorLanes(bridge, params, synth);
	}
	// LANE B'S OSCILLATOR AS A WAVETABLE, with a Stereo tool whose Split is routed to its Level: the Level then has two ears (one pair of values, +i and -i of the route's share).
	rack::RackBridge* laneB = nullptr;
	DeviceInstanceId wtId = kNoInstance, splitTool = kNoInstance;
	if (road.wtB) {
		laneB = fr::laneOf(surface, 1)->bridge();
		laneB->removeDevice(laneB->deviceAtPosition(0));
		laneB->drain();
		wtId = laneB->addDevice(fx::fmsource::kTraits.tag); // an Oscillator of kind Wavetable
		REQUIRE(wtId != kNoInstance);
		laneB->setField(wtId, static_cast<size_t>(fx::fmsource::Param::Kind), static_cast<float>(fx::fmsource::Kind::Wavetable));
		laneB->setField(wtId, static_cast<size_t>(fx::fmsource::Param::Level), road.bLevel);
		laneB->setField(wtId, static_cast<size_t>(fx::fmsource::Param::Position), road.bPosition);
		laneB->setField(wtId, static_cast<size_t>(fx::fmsource::Param::StackCount), static_cast<float>(road.bCount));
		laneB->setField(wtId, static_cast<size_t>(fx::fmsource::Param::RemoveFund), road.bRemoveFund ? 1.0f : 0.0f);
		if (road.bWarpType > 0) {
			laneB->setField(wtId, static_cast<size_t>(fx::fmsource::Param::Warp1Type), static_cast<float>(road.bWarpType));
			laneB->setField(wtId, static_cast<size_t>(fx::fmsource::Param::Warp1Amount), road.bWarpAmount);
		}
		laneB->drain();
		if (road.splitInB) {
			splitTool = laneB->addDevice(mod::stereo::kTraits.tag);
			REQUIRE(splitTool != kNoInstance);
			laneB->setField(splitTool, static_cast<size_t>(mod::stereo::Param::In), 1.0f);
			laneB->drain();
			laneB->setRouteAmount(backplane::Source::output(splitTool, static_cast<size_t>(mod::stereo::Output::Split)), backplane::Destination::control(wtId, road.bTarget >= 0 ? static_cast<size_t>(road.bTarget) : static_cast<size_t>(fx::fmsource::Param::Level)), road.splitAmount);
			laneB->drain();
		}
		(void)publishEditorLanes(bridge, params, synth);
	}
	else if (road.splitInB) {
		// THE OSCILLATOR'S OWN LEVEL, when its descriptor says it takes two ears: the same tool and route, on lane B's Oscillator.
		laneB = fr::laneOf(surface, 1)->bridge();
		wtId = laneB->deviceAtPosition(0);
		splitTool = laneB->addDevice(mod::stereo::kTraits.tag);
		REQUIRE(splitTool != kNoInstance);
		laneB->setField(splitTool, static_cast<size_t>(mod::stereo::Param::In), 1.0f);
		laneB->drain();
		laneB->setRouteAmount(backplane::Source::output(splitTool, static_cast<size_t>(mod::stereo::Output::Split)), backplane::Destination::control(wtId, road.bTarget >= 0 ? static_cast<size_t>(road.bTarget) : static_cast<size_t>(fsrc::Param::Level)), road.splitAmount);
		laneB->drain();
		(void)publishEditorLanes(bridge, params, synth);
	}
	if (road.allOff) {
		for (size_t i = 0; i < 4; ++i) {
			rack::RackBridge* inner = fr::laneOf(surface, i)->bridge();
			fsrc::Settings off;
			off.enabled = false;
						const fsrc::Row row = fsrc::rowOf(off);
			const DeviceInstanceId source = inner->deviceAtPosition(0);
			for (size_t f = 0; f < row.size(); ++f) {
				inner->setField(source, f, row[f]);
			}
			inner->drain();
		}
	}
	for (size_t i = 0; i < 4; ++i) {
		if (!road.stackLane[i].set) {
			continue;
		}
		const Road::StackLane& k = road.stackLane[i];
		fsrc::Settings st;
		st.enabled = k.enabled;
		st.poly = k.poly;
		st.level = k.level;
		st.stackCount = k.count;
		st.stackDetune = k.detune;
		st.stackSpread = k.spread;
		rack::RackBridge* inner = fr::laneOf(surface, i)->bridge();
		const fsrc::Row row = fsrc::rowOf(st);
		const DeviceInstanceId source = inner->deviceAtPosition(0);
		for (size_t f = 0; f < row.size(); ++f) {
			inner->setField(source, f, row[f]);
		}
		inner->drain();
	}
	if (road.routeTo != 0) {
		rack::RackBridge* inner = fr::laneOf(surface, 0)->bridge();
		const DeviceInstanceId source = inner->deviceAtPosition(0);
		const auto sync = [&] {
			(void)synth.provisionDevices(bridge.chainState(), bridge.publishedChains().sequence(), &bridge.fxBodies());
			(void)publishEditorLanes(bridge, params, synth);
		};
		const DeviceInstanceId envelope = feathers::kDefaultRackInstance;
		bridge.setDeviceControl(envelope, static_cast<size_t>(feathers::mod::dahdsr::Param::Attack), 0.0f);
		sync();
		const size_t control = static_cast<size_t>(road.routeTo == 1 ? fsrc::Param::StackDetune : fsrc::Param::StackSpread);
		REQUIRE(bridge.setInnerRouteAmount(feathers::backplane::Source::output(envelope, 0), head, feathers::backplane::Destination::control(source, control), road.routeAmount));
		inner->drain();
		sync();
	}
	if (road.noOscillator) {
		rack::RackBridge* lane = fr::laneOf(surface, 0)->bridge();
		lane->removeDevice(lane->deviceAtPosition(0));
		lane->drain();
	}
	if (road.noise0) {
		rack::RackBridge* inner = fr::laneOf(surface, 0)->bridge();
		fsrc::Settings noise;
		noise.kind = static_cast<int>(fsrc::Kind::Noise);
		noise.level = 0.6f;
		const fsrc::Row row = fsrc::rowOf(noise);
		const DeviceInstanceId source = inner->deviceAtPosition(0);
		for (size_t f = 0; f < row.size(); ++f) {
			inner->setField(source, f, row[f]);
		}
		inner->drain();
	}
	if (road.harmLane >= 0) {
		rack::RackBridge* lane = fr::laneOf(surface, static_cast<size_t>(road.harmLane))->bridge();
		if (!road.keepOscillator) {
			lane->removeDevice(lane->deviceAtPosition(0));
			lane->drain();
		}
		const DeviceInstanceId id = lane->addDevice(fx::harm::kTraits.tag);
		REQUIRE(id != kNoInstance);
		lane->setField(id, static_cast<size_t>(fx::harm::Param::Poly), road.harmPoly ? 1.0f : 0.0f);
		lane->drain();
	}
	for (size_t i = 0; i < 4; ++i) {
		if ((road.eqLanes & (1 << i)) == 0) {
			continue;
		}
		rack::RackBridge* lane = fr::laneOf(surface, i)->bridge();
		const DeviceInstanceId id = lane->addDevice(road.deviceTag != nullptr ? road.deviceTag : fx::eq::kTraits.tag);
		REQUIRE(id != kNoInstance);
		lane->setField(id, 0, 1.0f); // every device's first control is its Enabled
		for (const auto& [field, value] : road.deviceFields) {
			lane->setField(id, field, value);
		}
		if (road.eqRow != nullptr) {
			for (size_t f = 0; f < road.eqRow->size(); ++f) {
				lane->setField(id, f, (*road.eqRow)[f]);
			}
		}
		lane->drain();
	}
	// A SAVED ROAD PLAYS FROM WHAT A FRESH BRIDGE AND SYNTH LOAD FROM THE SAVE: the whole chain record, with the holder's body (its lanes' devices, routes and fields).
	std::unique_ptr<ParamSet> params2;
	std::unique_ptr<ParamBridge> bridge2;
	std::unique_ptr<Synth> synth2;
	if (road.reload) {
		MemoryStream stream;
		clap_ostream saved = stream.out();
		REQUIRE(saveChainsBlock(&saved, bridge.chainsPatch()));
		params2 = std::make_unique<ParamSet>();
		synth2 = std::make_unique<Synth>(*params2);
		synth2->activate(road.rate, 4096);
		params2->setBase(static_cast<clap_id>(ParamId::OscType), static_cast<double>(OscType::Fm));
		params2->setBase(static_cast<clap_id>(ParamId::Level), 1.0);
		params2->setBase(static_cast<clap_id>(ParamId::VoiceLevel), 1.0);
		params2->setBase(static_cast<clap_id>(ParamId::VoiceCount), 16.0);
		bridge2 = std::make_unique<ParamBridge>();
		clap_istream in = stream.in();
		rack::RackPatch patch;
		bool present = false;
		REQUIRE(loadChainsBlock(&in, &patch, &present));
		(void)bridge2->restoreChains(patch);
		(void)synth2->provisionDevices(bridge2->chainState(), bridge2->publishedChains().sequence(), &bridge2->fxBodies());
		(void)publishEditorLanes(*bridge2, *params2, *synth2);
	}
	Synth& live = synth2 ? *synth2 : synth;
	Heard out;
	std::vector<float> l(static_cast<size_t>(road.block)), r(static_cast<size_t>(road.block));
	const auto render = [&](int frames) {
		for (int at = 0; at < frames; at += road.block) {
			const int n = std::min(road.block, frames - at);
			const int frame = static_cast<int>(out.left.size());
			for (const auto& [when, w] : road.widthAt) {
				if (when == frame) {
					bridge.setDeviceControl(head, static_cast<size_t>(fr::Param::Width), w);
					(void)publishEditorLanes(bridge, params, synth);
				}
			}
			for (const auto& [when, amount] : road.splitAt) {
				if (when == frame && laneB != nullptr && splitTool != kNoInstance) {
					laneB->setRouteAmount(backplane::Source::output(splitTool, static_cast<size_t>(mod::stereo::Output::Split)), backplane::Destination::control(wtId, road.bTarget >= 0 ? static_cast<size_t>(road.bTarget) : road.wtB ? static_cast<size_t>(fx::fmsource::Param::Level) : static_cast<size_t>(fsrc::Param::Level)), amount);
					laneB->drain();
					(void)publishEditorLanes(bridge, params, synth);
				}
			}
			for (const Road::StackChange& ch : road.stackAt) {
				if (ch.frame == frame) {
					rack::RackBridge* inner = fr::laneOf(surface, ch.lane)->bridge();
					const DeviceInstanceId source = inner->deviceAtPosition(0);
					inner->setField(source, static_cast<size_t>(fsrc::Param::StackCount), static_cast<float>(ch.count));
					inner->setField(source, static_cast<size_t>(fsrc::Param::StackDetune), ch.detune);
					inner->setField(source, static_cast<size_t>(fsrc::Param::StackSpread), ch.spread);
					inner->drain();
				}
			}
			for (const auto& [when, count] : road.voiceCountAt) {
				if (when == frame) {
					params.setBase(static_cast<clap_id>(ParamId::VoiceCount), count);
				}
			}
			for (const auto& [when, key] : road.noteAt) {
				if (when == frame) {
					live.noteOn(0, static_cast<int16_t>(key), key, 1.0);
				}
			}
			const long before = gAudioAllocs.load();
			gAudio = road.countFrom >= 0 && frame >= road.countFrom;
			live.render(l.data(), r.data(), n);
			gAudio = false;
			out.allocs += gAudioAllocs.load() - before;
			out.stereoChunk.push_back(live.lastChunkStereoForTest() ? 1 : 0);
			out.sounding.push_back(live.soundingVoiceCount());
			out.cost.push_back(live.liveCostForTest());
			if (road.perBlock) {
				road.perBlock(live, frame);
			}
			out.left.insert(out.left.end(), l.begin(), l.begin() + n);
			out.right.insert(out.right.end(), r.begin(), r.begin() + n);
		}
	};
	for (const int key : road.notes) {
		live.noteOn(0, static_cast<int16_t>(key), key, 1.0);
	}
	render(road.held);
	out.fmParts = live.fmPartsMirror();
	if (road.sounding != nullptr) {
		*road.sounding = live.soundingVoiceCount();
	}
	if (road.routeTo != 0) {
		rack::InnerChain* chain = fr::laneOf(surface, 0);
		const size_t slot = chain->engine().slotOf(chain->bridge()->deviceAtPosition(0));
		size_t count = 0;
		const float* row = chain->engine().voiceRow(slot, 0, &count);
		if (row != nullptr) {
			out.routed.assign(row, row + count);
		}
	}
	for (const int key : road.notes) {
		live.noteOff(0, static_cast<int16_t>(key), key, 1.0);
	}
	render(road.released);
	return out;
}

/// THE MAGNITUDE SPECTRUM (dB) of 16384 samples from `from`, Hann-windowed, by a plain radix-2 FFT.
std::vector<double> spectrumDb(const std::vector<float>& x, size_t from) {
	constexpr size_t N = 16384;
	std::vector<std::complex<double>> a(N);
	for (size_t i = 0; i < N; ++i) {
		const double w = 0.5 - 0.5 * std::cos(2.0 * 3.14159265358979323846 * static_cast<double>(i) / static_cast<double>(N));
		a[i] = static_cast<double>(x[from + i]) * w;
	}
	for (size_t i = 1, j = 0; i < N; ++i) {
		size_t bit = N >> 1;
		for (; (j & bit) != 0; bit >>= 1) {
			j ^= bit;
		}
		j ^= bit;
		if (i < j) {
			std::swap(a[i], a[j]);
		}
	}
	for (size_t len = 2; len <= N; len <<= 1) {
		const double ang = -2.0 * 3.14159265358979323846 / static_cast<double>(len);
		const std::complex<double> wl(std::cos(ang), std::sin(ang));
		for (size_t i = 0; i < N; i += len) {
			std::complex<double> w(1.0, 0.0);
			for (size_t k = 0; k < len / 2; ++k) {
				const std::complex<double> u = a[i + k], v = a[i + k + len / 2] * w;
				a[i + k] = u + v;
				a[i + k + len / 2] = u - v;
				w *= wl;
			}
		}
	}
	std::vector<double> db(N / 2);
	for (size_t i = 0; i < db.size(); ++i) {
		db[i] = 20.0 * std::log10(std::abs(a[i]) + 1.0e-12);
	}
	return db;
}

/// THE LARGEST DISAGREEMENT IN dB between two spectra, over the bins within `floorDb` of the first's loudest (below that, the bins are noise floor).
double worstSpectralDifferenceDb(const std::vector<double>& want, const std::vector<double>& got, double floorDb) {
	const double top = *std::max_element(want.begin(), want.end());
	double worst = 0.0;
	for (size_t i = 0; i < want.size(); ++i) {
		if (want[i] >= top - floorDb) {
			worst = std::max(worst, std::abs(got[i] - want[i]));
		}
	}
	return worst;
}

} // namespace

TEST_CASE("fm rack, real devices, through the synth: a flat EQ in an oscillator's chain leaves a note's attack, sustain and release as they were, at any host block size") {
	for (const int block : { 1, 7, 32, 64, 256, 4096 }) {
		CAPTURE(block);
		Road road;
		road.block = block;
		road.held = 6144;
		road.released = 6144;
		const Heard want = throughTheSynth(road);
		road.eqLanes = 1;
		const Heard got = throughTheSynth(road);
		REQUIRE(got.left.size() == want.left.size());
		float peak = 0.0f;
		float worst = 0.0f;
		for (size_t i = 0; i < want.left.size(); ++i) {
			peak = std::max(peak, std::abs(want.left[i]));
			worst = std::max(worst, std::abs(got.left[i] - want.left[i]));
		}
		CAPTURE(peak);
		CAPTURE(worst);
		REQUIRE(peak > 0.02f); // it sounds
		CHECK(worst < 2.0e-3f * peak);
	}
}

TEST_CASE("fm rack, real devices, through the synth: every oscillator off is EXACT silence through any device in the chain, in the note's release and for two seconds after") {
	struct Dev {
		const char* name;
		const char* tag;
	};
	for (const Dev dev : { Dev { "flat EQ", fx::eq::kTraits.tag }, Dev { "clipper", fx::clip::kTraits.tag }, Dev { "delay", fx::delay::kTraits.tag } }) {
		for (const int block : { 1, 7, 32, 256 }) {
			const std::string what = dev.name;
			CAPTURE(what);
			CAPTURE(block);
			Road road;
			road.strip = true;
			road.allOff = true;
			road.eqLanes = 1;
			road.deviceTag = dev.tag;
			road.block = block;
			{
				Road bare = road;
				bare.eqLanes = 0;
				bare.released = 4096;
				const Heard none = throughTheSynth(bare);
				float peakNone = 0.0f;
				for (const float v : none.left) {
					peakNone = std::max(peakNone, std::abs(v));
				}
				CAPTURE(peakNone);
				CHECK(peakNone == 0.0f); // with no device at all, all off is silence (the control)
			}
			road.held = 8192;
			road.released = 4096 + 96000;
			const Heard got = throughTheSynth(road);
			float worst = 0.0f;
			size_t at = 0;
			for (size_t i = 0; i < got.left.size(); ++i) {
				const float v = std::max(std::abs(got.left[i]), std::abs(got.right[i]));
				if (v > worst) {
					worst = v;
					at = i;
				}
			}
			CAPTURE(worst);
			CAPTURE(at);
			CHECK(worst == 0.0f);
		}
	}
}

TEST_CASE("fm rack, real devices, through the synth: with Voice Level carried by the strip's envelope (the default patch), a flat EQ leaves the note's whole shape as it was") {
	for (const int block : { 32, 256 }) {
		CAPTURE(block);
		Road road;
		road.strip = true;
		road.block = block;
		road.held = 24576;
		road.released = 24576;
		const Heard want = throughTheSynth(road);
		road.eqLanes = 1;
		const Heard got = throughTheSynth(road);
		REQUIRE(got.left.size() == want.left.size());
		float peak = 0.0f;
		float worst = 0.0f;
		for (size_t i = 0; i < want.left.size(); ++i) {
			peak = std::max(peak, std::abs(want.left[i]));
			worst = std::max(worst, std::abs(got.left[i] - want.left[i]));
		}
		CAPTURE(peak);
		CAPTURE(worst);
		REQUIRE(peak > 0.02f); // it sounds
		CHECK(worst < 2.0e-3f * peak);
	}
}

TEST_CASE("fm rack, real devices, through the synth: a flat EQ changes no spectrum, in real configurations (rates, a stack with detune and spread, four slots routed under Width, a chord)") {
	struct Case {
		const char* what;
		Road road;
	};
	std::vector<Case> cases;
	const auto add = [&](const char* what, const std::function<void(Road&)>& set) {
		Road r;
		set(r);
		cases.push_back({ what, r });
	};
	add("48 kHz, one note", [](Road&) {});
	add("44.1 kHz", [](Road& r) { r.rate = 44100.0; });
	add("96 kHz", [](Road& r) { r.rate = 96000.0; });
	add("stack of 4, detune 25 cents, spread", [](Road& r) { r.stack = 4; r.detuneCents = 25.0; r.spread = 1.0; });
	add("four slots with routes under Width", [](Road& r) { r.fourSlots = true; });
	add("a chord of three", [](Road& r) { r.notes = { 48, 55, 64 }; });
	add("everything at 44.1 kHz, the EQ in every lane", [](Road& r) {
		r.rate = 44100.0;
		r.stack = 4;
		r.detuneCents = 25.0;
		r.spread = 1.0;
		r.fourSlots = true;
		r.notes = { 48, 55, 64 };
		r.eqLanes = 15;
	});
	for (Case& c : cases) {
		const std::string what = c.what;
		CAPTURE(what);
		const int eq = c.road.eqLanes != 0 ? c.road.eqLanes : 1;
		c.road.eqLanes = 0;
		const Heard want = throughTheSynth(c.road);
		c.road.eqLanes = eq;
		const Heard got = throughTheSynth(c.road);
		REQUIRE(got.left.size() == want.left.size());
		const size_t from = 16384; // inside the sustain, clear of the attack and of a latent device's lead-in
		float peak = 0.0f;
		for (const float v : want.left) {
			peak = std::max(peak, std::abs(v));
		}
		REQUIRE(peak > 0.02f);
		const double dbL = worstSpectralDifferenceDb(spectrumDb(want.left, from), spectrumDb(got.left, from), 60.0);
		const double dbR = worstSpectralDifferenceDb(spectrumDb(want.right, from), spectrumDb(got.right, from), 60.0);
		CAPTURE(dbL);
		CAPTURE(dbR);
		CHECK(dbL < 0.05);
		CHECK(dbR < 0.05);
	}
}

namespace {

/// A STRONG, NON-FLAT EQ: a +12 dB bell at 1 kHz (Q 2) and a high cut at 2 kHz (24 dB/oct).
std::vector<float> strongEqRow() {
	namespace eq = feathers::fx::eq;
	eq::Settings s;
	s.bands[3].type = eq::BandType::Bell;
	s.bands[3].on = true;
	s.bands[3].freqLog2 = static_cast<float>(std::log2(1000.0));
	s.bands[3].gainDb = 12.0f;
	s.bands[3].qLog2 = 1.0f;
	s.bands[7].type = eq::BandType::HighCut;
	s.bands[7].on = true;
	s.bands[7].freqLog2 = static_cast<float>(std::log2(2000.0));
	const eq::Row row = eq::rowOf(s);
	return std::vector<float>(row.begin(), row.end());
}

/// THE EQ ALONE, AS ITS OWN DEVICE RUNS ON A WHOLE BUFFER: one continuous run of the device's own processStereo (the independent reference).
void eqOffline(const std::vector<float>& row, double rate, std::vector<float>& left, std::vector<float>& right) {
	const device::AudioOps& ops = *feathers::fx::eq::kDescriptor.audio;
	std::vector<std::byte> raw(ops.stateBytes + ops.stateAlign);
	void* storage = reinterpret_cast<void*>((reinterpret_cast<uintptr_t>(raw.data()) + ops.stateAlign - 1) & ~(static_cast<uintptr_t>(ops.stateAlign) - 1));
	ops.construct(storage);
	ops.prepare(storage, rate, 4096);
	ops.setFields(storage, row.data(), row.size());
	for (size_t at = 0; at < left.size(); at += 4096) {
		ops.processStereo(storage, left.data() + at, right.data() + at, static_cast<int>(std::min<size_t>(4096, left.size() - at)));
	}
	ops.destruct(storage);
}

}

TEST_CASE("fm rack, real devices, through the synth: a strong EQ (+12 dB at 1 kHz, high cut at 2 kHz) in an oscillator's chain gives what the same EQ gives that oscillator run offline in one piece, at any host block size, for a note and a chord") {
	const std::vector<float> row = strongEqRow();
	struct Case {
		const char* what;
		std::vector<int> notes;
		bool strip;
		int stack = 1;
	};
	for (const Case& c : { Case { "one note", { 57 }, false }, Case { "one note, strip envelope", { 57 }, true }, Case { "a chord", { 48, 55, 64 }, false }, Case { "a chord, each note a stack of four with detune and spread", { 48, 55, 64 }, true, 4 } }) {
		for (const int block : { 1, 7, 32, 64, 256, 1024, 4096 }) {
			CAPTURE(c.what);
			CAPTURE(block);
			Road road;
			road.notes = c.notes;
			road.strip = c.strip;
			road.stack = c.stack;
			road.detuneCents = c.stack > 1 ? 25.0 : 0.0;
			road.spread = c.stack > 1 ? 1.0 : 0.0;
			road.block = block;
			road.held = 24576;
			road.released = 0;
			Heard want = throughTheSynth(road); // no effect: the oscillator as it sounds
			eqOffline(row, road.rate, want.left, want.right);
			road.eqLanes = 1;
			road.eqRow = &row;
			const Heard got = throughTheSynth(road);
			REQUIRE(got.left.size() == want.left.size());
			const size_t from = 16384; // clear of the attack and of the EQ's settling
			float peak = 0.0f;
			double worstSample = 0.0;
			for (size_t i = from; i < want.left.size(); ++i) {
				peak = std::max(peak, std::abs(want.left[i]));
				worstSample = std::max(worstSample, static_cast<double>(std::abs(got.left[i] - want.left[i])));
			}
			REQUIRE(peak > 0.02f);
			CAPTURE(peak);
			CHECK(worstSample < 1.0e-3 * peak);
			const double dbL = worstSpectralDifferenceDb(spectrumDb(want.left, 8192), spectrumDb(got.left, 8192), 60.0);
			CAPTURE(dbL);
			CHECK(dbL < 0.1);
		}
	}
}

TEST_CASE("fm rack, real devices: a device in an oscillator's chain changes that oscillator's sound, whether or not it has a Poly road") {
	namespace clip = feathers::fx::clip;
	const double plain = RealRack().rms();
	REQUIRE(plain > 0.05); // the oscillator sounds
	// THE CLIPPER HAS NO PER-VOICE ROAD (Traits::perVoiceControl = -1): it runs on the oscillator's own bus. Its output trim is -24 dB, so the oscillator comes out at 10^(-24/20) of itself (the clipper is near-linear at this level).
	REQUIRE(clip::kTraits.perVoiceControl < 0);
	RealRack rack;
	rack.add(clip::kTraits.tag, static_cast<size_t>(clip::Param::Output), -24.0f);
	const double trimmed = rack.rms();
	const double want = plain * std::pow(10.0, -24.0 / 20.0);
	CHECK(trimmed == doctest::Approx(want).epsilon(0.25));
	// AND THE DIFFERENCE IS NOT VACUOUS: the trimmed sound is nowhere near the plain one.
	CHECK(trimmed < 0.2 * plain);
}

TEST_CASE("fm rack, real devices: the oscillator enters its lane's chain at its own place: a device before it is handed silence and one after it processes it, on the bus road and per voice") {
	namespace clip = feathers::fx::clip;
	namespace filt = feathers::fx::filter;
	const std::vector<float> dry = RealRack().samples();
	const auto trim = static_cast<size_t>(clip::Param::Output);
	const auto poly = static_cast<size_t>(filt::Param::Poly);
	const auto cutoff = static_cast<size_t>(filt::Param::Cutoff);
	const float low = static_cast<float>(filt::kParamDescs[cutoff].min);
	SUBCASE("a bus device") {
		RealRack after;
		after.add(clip::kTraits.tag, trim, -24.0f);
		CHECK(after.samples() != dry);
		RealRack before;
		before.addFirst(clip::kTraits.tag, trim, -24.0f);
		CHECK(before.samples() == dry);
	}
	SUBCASE("a per-voice device") {
		RealRack after;
		const DeviceInstanceId id = after.add(filt::kTraits.tag, cutoff, low);
		after.laneA()->setField(id, poly, 1.0f);
		after.laneA()->drain();
		CHECK(after.samples() != dry);
		RealRack before;
		const DeviceInstanceId first = before.addFirst(filt::kTraits.tag, cutoff, low);
		before.laneA()->setField(first, poly, 1.0f);
		before.laneA()->drain();
		CHECK(before.samples() == dry);
	}
	SUBCASE("one before and one after: the one before changes nothing") {
		RealRack both;
		both.add(clip::kTraits.tag, trim, -6.0f);
		const std::vector<float> only = both.samples();
		RealRack with;
		with.add(clip::kTraits.tag, trim, -6.0f);
		with.addFirst(clip::kTraits.tag, trim, -24.0f);
		const DeviceInstanceId voiceFx = with.addFirst(filt::kTraits.tag, cutoff, low);
		with.laneA()->setField(voiceFx, poly, 1.0f);
		with.laneA()->drain();
		CHECK(with.samples() == only);
		CHECK(only != dry);
	}
}

TEST_CASE("fm rack, real devices: a lane with no oscillator is exact silence, removing it silences the lane, adding one back sounds it, and a second one (only a loaded state can hold it) is silent") {
	namespace clip = feathers::fx::clip;
	const std::vector<float> dry = RealRack().samples();
	const auto silent = [](const std::vector<float>& x) { return std::all_of(x.begin(), x.end(), [](float v) { return v == 0.0f; }); };
	REQUIRE(!silent(dry));
	// THE DEFAULT PATCH: one oscillator in every lane.
	{
		RealRack fresh;
		for (size_t i = 0; i < fr::kLaneCount; ++i) {
			CHECK(fr::laneOf(fresh.storage, i)->bridge()->chainLength() == 1);
		}
	}
	RealRack rack;
	rack.add(clip::kTraits.tag, static_cast<size_t>(clip::Param::Output), 0.0f);
	const DeviceInstanceId source = rack.laneA()->deviceAtPosition(0);
	rack.laneA()->removeDevice(source);
	rack.laneA()->drain();
	CHECK(silent(rack.samples()));
	RealRack empty;
	empty.laneA()->removeDevice(empty.laneA()->deviceAtPosition(0));
	empty.laneA()->drain();
	CHECK(silent(empty.samples()));
	REQUIRE(empty.laneA()->addDevice(feathers::fx::fmsource::kTraits.tag) != kNoInstance);
	empty.laneA()->drain();
	CHECK(empty.samples() == dry);
	RealRack two;
	REQUIRE(two.laneA()->addDevice(feathers::fx::fmsource::kTraits.tag) != kNoInstance);
	two.laneA()->drain();
	CHECK(two.samples() == dry);
}

TEST_CASE("fm rack, real devices, through the synth: lane A holding only a device, with no oscillator, is exact silence; an Oscillator in the main FX lane plays the note at its pitch") {
	Road road;
	road.noOscillator = true;
	road.eqLanes = 1;
	road.deviceTag = feathers::fx::clip::kTraits.tag;
	road.held = 8192;
	const Heard none = throughTheSynth(road);
	for (size_t i = 0; i < none.left.size(); ++i) {
		REQUIRE(none.left[i] == 0.0f);
		REQUIRE(none.right[i] == 0.0f);
	}
	Road fxLane;
	fxLane.noOscillator = true;
	fxLane.oscillatorInFxLane = true;
	fxLane.held = 49152;
	const Heard heard = throughTheSynth(fxLane);
	// A3 (key 57) is 220 Hz: rising zero crossings over a second of the sustain.
	int crossings = 0;
	float peak = 0.0f;
	for (size_t i = 4800; i < 4800 + 48000 - 4800; ++i) {
		crossings += heard.left[i - 1] < 0.0f && heard.left[i] >= 0.0f ? 1 : 0;
		peak = std::max(peak, std::abs(heard.left[i]));
	}
	CHECK(peak > 0.05f);
	CHECK(std::abs(crossings / (43200.0 / 48000.0) - 220.0) < 1.5);
}

namespace {

/// WHAT DRIVES A VALUE IN THE ZIPPER CASES: the knob moved once before each host block, or an LFO routed onto it (the strip's, or the oscillator's lane's own).
enum class Driver { Knob, StripLfo, LaneLfo, StripIntoLane };

/// THE VALUE THE JOINT VOICE APPLIED AT EVERY HOST SAMPLE while `driver` moved it: `head`: a control of the FM device, else one of lane A's oscillator. The knob goes `from` to `from + 8 * delta`, one `delta` a block, then rests.
std::vector<float> appliedWhile(Driver driver, bool head, size_t control, feathers::fmx::Probe what, int block, float from, float delta, float amount) {
	namespace fsrc = feathers::fx::fmsource;
	ParamSet params;
	Synth synth { params };
	synth.activate(48000.0, 4096);
	params.setBase(static_cast<clap_id>(ParamId::OscType), static_cast<double>(OscType::Fm));
	params.setBase(static_cast<clap_id>(ParamId::Level), 1.0);
	params.setBase(static_cast<clap_id>(ParamId::VoiceLevel), 1.0);
	ParamBridge bridge;
	synth.setOuterGateMaker(&ParamBridge::outerGateOver, &bridge); // as the plugin does: a lane may take a source from outside
	REQUIRE(bridge.provisionRoot(true));
	const DeviceInstanceId root = bridge.rootDevice();
	const auto sync = [&] {
		(void)synth.provisionDevices(bridge.chainState(), bridge.publishedChains().sequence(), &bridge.fxBodies());
		(void)publishEditorLanes(bridge, params, synth);
	};
	sync();
	void* surface = bridge.fxBodies().surfaceOf(root);
	rack::RackBridge* lane = fr::laneOf(surface, 0)->bridge();
	const DeviceInstanceId source = lane->deviceAtPosition(0);
	{
		rack::RackBridge* b = fr::laneOf(surface, 1)->bridge(); // a modulator in B, so A's route from it is live
		REQUIRE(b->addDevice(fsrc::kTraits.tag) != kNoInstance);
		b->drain();
	}
	const auto set = [&](float v) {
		if (head) {
			bridge.setDeviceControl(root, control, v);
		}
		else {
			lane->setField(source, control, v);
			lane->drain();
		}
	};
	if (!head && control == static_cast<size_t>(fsrc::Param::Warp1Amount)) {
		lane->setField(source, static_cast<size_t>(fsrc::Param::Warp1Type), 1.0f); // PM, from the next lane
		lane->drain();
	}
	set(from);
	if (driver == Driver::StripLfo) {
		const DeviceInstanceId lfo = bridge.rackDeviceAt(bridge.addRackDevice("LFO"));
		bridge.setRouteAmount(feathers::backplane::Source::output(lfo, 0), feathers::backplane::Destination::control(root, control), amount);
	}
	if (driver == Driver::LaneLfo) {
		const DeviceInstanceId lfo = lane->addDevice("LFO");
		REQUIRE(lfo != kNoInstance);
		lane->drain();
		lane->setRouteAmount(feathers::backplane::Source::output(lfo, 0), feathers::backplane::Destination::control(source, control), amount);
		lane->drain();
	}
	if (driver == Driver::StripIntoLane) {
		const DeviceInstanceId lfo = bridge.rackDeviceAt(bridge.addRackDevice("LFO"));
		sync();
		REQUIRE(bridge.setInnerRouteAmount(feathers::backplane::Source::output(lfo, 0), root, feathers::backplane::Destination::control(source, control), amount));
		lane->drain();
	}
	sync();
	std::vector<float> l(static_cast<size_t>(block)), r(static_cast<size_t>(block)), out;
	const auto run = [&] {
		(void)publishEditorLanes(bridge, params, synth);
		synth.render(l.data(), r.data(), block);
	};
	synth.noteOn(0, 57, 57, 1.0);
	for (int settle = 0; settle * block < 4096; ++settle) {
		run();
	}
	fr::traceForTest(surface, 0, what, 0, &out);
	if (driver == Driver::Knob) {
		for (int step = 1; step <= 8; ++step) {
			set(from + delta * static_cast<float>(step));
			run();
		}
		for (int rest = 0; rest * block < 4096; ++rest) {
			run();
		}
	}
	else {
		for (int i = 0; i * block < 48000; ++i) {
			run();
		}
	}
	fr::traceForTest(surface, 0, what, 0, nullptr);
	return out;
}

float largestStep(const std::vector<float>& x, size_t from, size_t to) {
	float out = 0.0f;
	for (size_t i = std::max<size_t>(from, 1); i < std::min(to, x.size()); ++i) {
		out = std::max(out, std::abs(x[i] - x[i - 1]));
	}
	return out;
}

int longestHold(const std::vector<float>& x, size_t from, size_t to) {
	int out = 0, hold = 0;
	for (size_t i = std::max<size_t>(from, 1); i < std::min(to, x.size()); ++i) {
		hold = x[i] == x[i - 1] ? hold + 1 : 0;
		out = std::max(out, hold);
	}
	return out;
}

} // namespace

TEST_CASE("fm zipper: a knob moved once a host block is applied as one ramp across the block, with no step and no flat, for a route amount, master, width, an oscillator's level, pitch and shape mix") {
	namespace fsrc = feathers::fx::fmsource;
	using feathers::fmx::Probe;
	struct Case {
		const char* what;
		bool head;
		size_t control;
		Probe probe;
		float from, delta;
		float applied; // how much the applied value moves for a delta of the knob
	};
	const std::vector<Case> cases {
		{ "warp 1 amount (PM from B)", false, static_cast<size_t>(fsrc::Param::Warp1Amount), Probe::RouteFm, 0.05f, 0.025f, 0.1f },
		{ "master", true, static_cast<size_t>(fr::Param::Master), Probe::Master, 1.0f, -0.1f, 0.1f },
		{ "width", true, static_cast<size_t>(fr::Param::Width), Probe::Width, 0.1f, 0.1f, 0.1f },
		{ "oscillator level", false, static_cast<size_t>(fsrc::Param::Level), Probe::Level, 1.0f, -0.1f, 0.1f },
		{ "oscillator coarse", false, static_cast<size_t>(fsrc::Param::Coarse), Probe::Ratio, 0.0f, 1.0f, 0.1f }, // (the largest semitone's ratio step is under 0.1)
		{ "oscillator saw", false, static_cast<size_t>(fsrc::Param::Saw), Probe::Saw, 0.0f, 0.1f, 0.1f },
	};
	for (const Case& c : cases) {
		for (const int block : { 256, 1024 }) {
			CAPTURE(std::string(c.what));
			CAPTURE(block);
			const std::vector<float> x = appliedWhile(Driver::Knob, c.head, c.control, c.probe, block, c.from, c.delta, 0.0f);
			const auto n = static_cast<size_t>(block);
			REQUIRE(x.size() >= 9 * n);
			REQUIRE(std::abs(x[9 * n - 1] - x[0]) > 0.05f); // it moved
			// From the third move on (the first one ramps from rest): never more than twice the block-long ramp's own step, and never standing still.
			CHECK(largestStep(x, 0, x.size()) < 2.5f * c.applied / 32.0f * (32.0f / static_cast<float>(block)) + 1.0e-6f);
			CHECK(longestHold(x, 2 * n, 8 * n) < 8);
		}
	}
}

TEST_CASE("fm zipper: an LFO onto a warp amount or master (the strip's) or onto an oscillator's level or pitch (its lane's own, or the strip's) moves the applied value, continuously, at any host block size") {
	namespace fsrc = feathers::fx::fmsource;
	using feathers::fmx::Probe;
	for (const int block : { 64, 256, 1024 }) {
		CAPTURE(block);
		const std::vector<float> route = appliedWhile(Driver::StripIntoLane, false, static_cast<size_t>(fsrc::Param::Warp1Amount), Probe::RouteFm, block, 0.5f, 0.0f, 0.25f);
		const std::vector<float> master = appliedWhile(Driver::StripLfo, true, static_cast<size_t>(fr::Param::Master), Probe::Master, block, 0.5f, 0.0f, 0.4f);
		const std::vector<float> level = appliedWhile(Driver::LaneLfo, false, static_cast<size_t>(fsrc::Param::Level), Probe::Level, block, 0.5f, 0.0f, 0.4f);
		const std::vector<float> pitch = appliedWhile(Driver::LaneLfo, false, static_cast<size_t>(fsrc::Param::Coarse), Probe::Ratio, block, 0.0f, 0.0f, 0.1f);
		const std::vector<float> outer = appliedWhile(Driver::StripIntoLane, false, static_cast<size_t>(fsrc::Param::Level), Probe::Level, block, 0.5f, 0.0f, 0.4f);
		for (const std::vector<float>* x : { &route, &master, &level, &pitch, &outer }) {
			const auto [lo, hi] = std::minmax_element(x->begin(), x->end());
			CHECK(*hi - *lo > 0.2f);                                  // the LFO is heard
			CHECK(largestStep(*x, 0, x->size()) < (*hi - *lo) / 100.0f); // and no sample jumps
		}
	}
}

TEST_CASE("fm: a per-note source of the strip (its envelope) into an oscillator's control arrives per voice: two notes started apart each hear their own value, for its level and for a warp's amount") {
	namespace fsrc = feathers::fx::fmsource;
	for (const bool warp : { false, true }) {
	CAPTURE(warp);
	ParamSet params;
	Synth synth { params };
	synth.activate(48000.0, 4096);
	params.setBase(static_cast<clap_id>(ParamId::OscType), static_cast<double>(OscType::Fm));
	params.setBase(static_cast<clap_id>(ParamId::Level), 1.0);
	params.setBase(static_cast<clap_id>(ParamId::VoiceLevel), 1.0);
	params.setBase(static_cast<clap_id>(ParamId::VoiceCount), 8.0);
	ParamBridge bridge;
	synth.setOuterGateMaker(&ParamBridge::outerGateOver, &bridge);
	REQUIRE(bridge.provisionRoot(true));
	const DeviceInstanceId root = bridge.rootDevice();
	const auto sync = [&] {
		(void)synth.provisionDevices(bridge.chainState(), bridge.publishedChains().sequence(), &bridge.fxBodies());
		(void)publishEditorLanes(bridge, params, synth);
	};
	sync();
	void* surface = bridge.fxBodies().surfaceOf(root);
	rack::RackBridge* lane = fr::laneOf(surface, 0)->bridge();
	const DeviceInstanceId source = lane->deviceAtPosition(0);
	const auto level = static_cast<size_t>(warp ? fsrc::Param::Warp1Amount : fsrc::Param::Level);
	lane->setField(source, level, 0.5f);
	if (warp) {
		lane->setField(source, static_cast<size_t>(fsrc::Param::Warp1Type), 1.0f);
		rack::RackBridge* b = fr::laneOf(surface, 1)->bridge();
		REQUIRE(b->addDevice(fsrc::kTraits.tag) != kNoInstance);
		b->drain();
	}
	lane->drain();
	// THE STRIP'S OWN ENVELOPE (per note by nature), its attack one second, so a note started later stands lower on it.
	const DeviceInstanceId envelope = feathers::kDefaultRackInstance;
	bridge.setDeviceControl(envelope, static_cast<size_t>(feathers::mod::dahdsr::Param::Attack), 0.0f); // log2 seconds
	sync();
	REQUIRE(bridge.setInnerRouteAmount(feathers::backplane::Source::output(envelope, 0), root, feathers::backplane::Destination::control(source, level), 0.4f));
	lane->drain();
	sync();
	std::vector<float> l(256), r(256), first, second;
	const auto run = [&](int blocks) {
		for (int i = 0; i < blocks; ++i) {
			(void)publishEditorLanes(bridge, params, synth);
			synth.render(l.data(), r.data(), 256);
		}
	};
	synth.noteOn(0, 57, 57, 1.0);
	run(60); // about a third of a second into the first note's attack
	synth.noteOn(0, 64, 64, 1.0);
	run(2);
	const auto probe = warp ? feathers::fmx::Probe::RouteFm : feathers::fmx::Probe::Level;
	fr::traceForTest(surface, 0, probe, 0, &first);
	fr::traceForTest(surface, 1, probe, 0, &second);
	run(100);
	fr::traceForTest(surface, 0, probe, 0, nullptr);
	fr::traceForTest(surface, 1, probe, 0, nullptr);
	REQUIRE(!first.empty());
	REQUIRE(first.size() == second.size());
	float apart = 0.0f;
	for (size_t i = 0; i < first.size(); ++i) {
		apart = std::max(apart, std::abs(first[i] - second[i]));
	}
	CAPTURE(*std::min_element(first.begin(), first.end()));
	CAPTURE(*std::max_element(first.begin(), first.end()));
	CHECK(apart > 0.1f);
	}
}

//------------------------------------------------------------------------------------------------//
// PER-VOICE CELLS INSIDE A HOLDER'S LANE — a Poly modulator in the lane, a Poly destination in it.   //
//------------------------------------------------------------------------------------------------//

namespace {

/// THE FM HOLDER AS THE DEFAULT PATCH SEATS IT, with lane A's oscillator at Level 0.5, and a Poly DAHDSR (attack one second) INSIDE LANE A routed into the oscillator's Level
/// at 0.4. Two notes struck `apartBlocks` blocks apart; returns each voice's Level as the joint render applied it, per sample, for `voices` (0 then 1).
struct LaneEnvelopeTrace {
	std::vector<float> first;
	std::vector<float> second;
};

LaneEnvelopeTrace laneEnvelopeOnOscillatorLevel(bool poly, int apartBlocks) {
	namespace fsrc = feathers::fx::fmsource;
	ParamSet params;
	Synth synth { params };
	synth.activate(48000.0, 4096);
	params.setBase(static_cast<clap_id>(ParamId::OscType), static_cast<double>(OscType::Fm));
	params.setBase(static_cast<clap_id>(ParamId::Level), 1.0);
	params.setBase(static_cast<clap_id>(ParamId::VoiceLevel), 1.0);
	params.setBase(static_cast<clap_id>(ParamId::VoiceCount), 8.0);
	ParamBridge bridge;
	synth.setOuterGateMaker(&ParamBridge::outerGateOver, &bridge);
	REQUIRE(bridge.provisionRoot(true));
	const DeviceInstanceId root = bridge.rootDevice();
	const auto sync = [&] {
		(void)synth.provisionDevices(bridge.chainState(), bridge.publishedChains().sequence(), &bridge.fxBodies());
		(void)publishEditorLanes(bridge, params, synth);
	};
	sync();
	void* surface = bridge.fxBodies().surfaceOf(root);
	rack::RackBridge* lane = fr::laneOf(surface, 0)->bridge();
	const DeviceInstanceId source = lane->deviceAtPosition(0);
	const auto level = static_cast<size_t>(fsrc::Param::Level);
	lane->setField(source, level, 0.5f);
	lane->drain();
	const DeviceInstanceId envelope = lane->addDevice(feathers::mod::dahdsr::kTraits.tag);
	REQUIRE(envelope != kNoInstance);
	lane->setField(envelope, static_cast<size_t>(feathers::mod::dahdsr::Param::Attack), 0.0f); // log2 seconds: one second
	lane->setField(envelope, static_cast<size_t>(feathers::mod::dahdsr::Param::Poly), poly ? 1.0f : 0.0f);
	lane->drain();
	lane->setRouteAmount(feathers::backplane::Source::output(envelope, 0), feathers::backplane::Destination::control(source, level), 0.4f);
	lane->drain();
	sync();
	std::vector<float> l(256), r(256);
	LaneEnvelopeTrace out;
	const auto run = [&](int blocks) {
		for (int i = 0; i < blocks; ++i) {
			(void)publishEditorLanes(bridge, params, synth);
			synth.render(l.data(), r.data(), 256);
		}
	};
	synth.noteOn(0, 57, 57, 1.0);
	run(apartBlocks);
	synth.noteOn(0, 64, 64, 1.0);
	run(2);
	fr::traceForTest(surface, 0, feathers::fmx::Probe::Level, 0, &out.first);
	fr::traceForTest(surface, 1, feathers::fmx::Probe::Level, 0, &out.second);
	run(100);
	fr::traceForTest(surface, 0, feathers::fmx::Probe::Level, 0, nullptr);
	fr::traceForTest(surface, 1, feathers::fmx::Probe::Level, 0, nullptr);
	return out;
}

float widestGap(const std::vector<float>& a, const std::vector<float>& b) {
	REQUIRE(a.size() == b.size());
	float gap = 0.0f;
	for (size_t i = 0; i < a.size(); ++i) {
		gap = std::max(gap, std::abs(a[i] - b[i]));
	}
	return gap;
}

} // namespace

// THE HOLDER TELLS ITS LANES THE NOTES AND THE VOICES THAT HOLD THEM, so a Poly modulator inside a lane answers each voice by its own note.
TEST_CASE("fm lane: a Poly envelope INSIDE an oscillator's lane, routed to its Level, gives two notes struck apart their OWN values") {
	// THE STRIP'S ENVELOPE DOES (the case above): voice 0 is 60 blocks (a third of a second, a third of the way up the one-second attack) ahead of voice 1.
	// The same device placed in the lane must give the same two different values.
	const LaneEnvelopeTrace t = laneEnvelopeOnOscillatorLevel(true, 60);
	REQUIRE(!t.first.empty());
	CAPTURE(*std::max_element(t.first.begin(), t.first.end()));
	CAPTURE(*std::max_element(t.second.begin(), t.second.end()));
	CHECK(widestGap(t.first, t.second) > 0.1f);
}

TEST_CASE("fm lane: the same envelope with Poly off is one value for both notes, so the case above is not vacuous") {
	const LaneEnvelopeTrace t = laneEnvelopeOnOscillatorLevel(false, 60);
	REQUIRE(!t.first.empty());
	CHECK(widestGap(t.first, t.second) < 0.02f);
}

namespace {

/// A POLY FOLLOWER (Audio) AHEAD OF A POLY FILTER IN ONE ENGINE, the follower's output routed to the filter's cutoff: voice 0 carries a 3 kHz sine at 0.8, voice 1 at 0.3, so
/// each voice's follower answers its own level and a per-voice cutoff differs between the two. Returns each voice's gain through the filter at the end (rms out / rms in).
/// `tellNotes`: whether the host says which note each voice holds (`setVoiceNote`, then `writePerVoiceOutputs` after each tick), as the synth's lane and a Chain do, and an FM holder does not.
struct VoiceGains {
	double first = 0.0;
	double second = 0.0;
};

VoiceGains followerIntoFilter(bool tellNotes) {
	namespace ff = feathers::mod::follower;
	namespace flt = feathers::fx::filter;
	rack::RackEngine engine { rack::kRackAxes, hostCatalogue() };
	engine.setVoices(2);
	engine.prepare(48000.0, 4096);
	const size_t tap = engine.addDevice(ff::kTraits.tag);
	const size_t filter = engine.addDevice(flt::kTraits.tag);
	REQUIRE(filter != rack::RackEngine::kNoSlot);
	engine.setField(tap, static_cast<size_t>(ff::Param::Poly), 1.0f);
	engine.setField(tap, static_cast<size_t>(ff::Param::Mode), static_cast<float>(ff::Mode::Audio));
	engine.setField(tap, static_cast<size_t>(ff::Param::Detector), static_cast<float>(ff::Detector::Peak));
	engine.setField(tap, static_cast<size_t>(ff::Param::Attack), static_cast<float>(ff::kAttackLog2Min));
	engine.setField(tap, static_cast<size_t>(ff::Param::Release), static_cast<float>(ff::kReleaseLog2Min));
	engine.setField(filter, static_cast<size_t>(flt::Param::Poly), 1.0f);
	engine.setField(filter, static_cast<size_t>(flt::Param::Cutoff), static_cast<float>(std::log2(1000.0)));
	engine.setRouteAmount(test::outputOf(engine, tap, 0), test::controlOf(engine, filter, static_cast<size_t>(flt::Param::Cutoff)), 1.0f);
	if (tellNotes) {
		engine.setVoiceNote(0, 11, 0, 60);
		engine.setVoiceNote(1, 12, 0, 67);
	}
	constexpr size_t kBlock = 64;
	std::array<std::array<float, kBlock>, 2> l {};
	std::array<std::array<float, kBlock>, 2> r {};
	std::array<double, 2> in {};
	std::array<double, 2> out {};
	const std::array<float, 2> amplitude { 0.8f, 0.3f };
	device::NoteContext note;
	size_t at = 0;
	std::array<float, kBlock> bl {};
	std::array<float, kBlock> br {};
	for (int b = 0; b < 400; ++b) {
		engine.beginBlock(static_cast<int>(kBlock), backplane::unknownBlock());
		for (size_t v = 0; v < 2; ++v) {
			for (size_t k = 0; k < kBlock; ++k) {
				const auto x = static_cast<float>(amplitude[v] * std::sin(2.0 * 3.14159265358979323846 * 3000.0 * static_cast<double>(at + k) / 48000.0));
				l[v][k] = x;
				r[v][k] = x;
			}
			if (b >= 300) {
				for (size_t k = 0; k < kBlock; ++k) {
					in[v] += static_cast<double>(l[v][k]) * l[v][k];
				}
			}
			engine.processVoice(v, l[v].data(), r[v].data(), static_cast<int>(kBlock), note);
			if (b >= 300) {
				for (size_t k = 0; k < kBlock; ++k) {
					out[v] += static_cast<double>(l[v][k]) * l[v][k];
				}
			}
		}
		bl.fill(0.0f);
		br.fill(0.0f);
		engine.processBus(bl.data(), br.data(), static_cast<int>(kBlock));
		engine.endBlock();
		engine.tickModulators(static_cast<int>(kBlock), backplane::unknownBlock());
		engine.writePerVoiceOutputs(); // after the tick, as the Synth does for its strip and a Chain does for its lane
		at += kBlock;
	}
	return { std::sqrt(out[0] / in[0]), std::sqrt(out[1] / in[1]) };
}

} // namespace

TEST_CASE("per-voice cells: told which note each voice holds, an engine gives a Poly filter a cutoff of ITS OWN voice's follower; not told, the two voices read one value") {
	// A 3 kHz sine through a 1 kHz low-pass: the louder voice's follower opens the cutoff further, so its gain is higher.
	const VoiceGains told = followerIntoFilter(true);
	CAPTURE(told.first);
	CAPTURE(told.second);
	CHECK(told.first > told.second + 0.02);
	const VoiceGains silent = followerIntoFilter(false);
	CAPTURE(silent.first);
	CAPTURE(silent.second);
	CHECK(std::abs(silent.first - silent.second) < 1e-4);
}

namespace {

struct LfoPhases {
	float apart = 0.0f;   ///< the widest gap between the two notes' values at the same sample
	float shifted = 0.0f; ///< and between the first note's and the second's `kApartBlocks` blocks later on its own clock
};

/// A strip (or fx lane) LFO set Poly, into the FM lane's oscillator Level; two notes `kApartBlocks` blocks apart. `warm`: a few blocks run between adding the LFO and the first
/// note, as in any session where the device is placed before the key is struck.
LfoPhases stripLfoIntoOscillatorLevel(feathers::mod::lfo::Mode mode, bool inFxLane, bool warm) {
	namespace fsrc = feathers::fx::fmsource;
	namespace lfo = feathers::mod::lfo;
	ParamSet params;
	Synth synth { params };
	synth.activate(48000.0, 4096);
	params.setBase(static_cast<clap_id>(ParamId::OscType), static_cast<double>(OscType::Fm));
	params.setBase(static_cast<clap_id>(ParamId::Level), 1.0);
	params.setBase(static_cast<clap_id>(ParamId::VoiceLevel), 1.0);
	params.setBase(static_cast<clap_id>(ParamId::VoiceCount), 8.0);
	ParamBridge bridge;
	synth.setOuterGateMaker(&ParamBridge::outerGateOver, &bridge);
	REQUIRE(bridge.provisionRoot(true));
	const DeviceInstanceId root = bridge.rootDevice();
	const auto sync = [&] {
		(void)synth.provisionDevices(bridge.chainState(), bridge.publishedChains().sequence(), &bridge.fxBodies());
		(void)publishEditorLanes(bridge, params, synth);
	};
	const size_t at = inFxLane ? bridge.addFxDevice(lfo::kTraits.tag) : bridge.addRackDevice(lfo::kTraits.tag);
	REQUIRE(at < (inFxLane ? feathers::kMaxFxSlots : feathers::kMaxRackSlots));
	const DeviceInstanceId wave = inFxLane ? bridge.fxDeviceAt(at) : bridge.rackDeviceAt(at);
	bridge.setDeviceControl(wave, static_cast<size_t>(lfo::Param::Poly), 1.0f);
	bridge.setDeviceControl(wave, static_cast<size_t>(lfo::Param::Mode), static_cast<float>(mode));
	sync();
	void* surface = bridge.fxBodies().surfaceOf(root);
	rack::RackBridge* lane = fr::laneOf(surface, 0)->bridge();
	const DeviceInstanceId source = lane->deviceAtPosition(0);
	const auto level = static_cast<size_t>(fsrc::Param::Level);
	lane->setField(source, level, 0.5f);
	lane->drain();
	REQUIRE(bridge.setInnerRouteAmount(feathers::backplane::Source::output(wave, 0), root, feathers::backplane::Destination::control(source, level), 0.4f));
	lane->drain();
	sync();
	std::vector<float> l(256), r(256), first, second;
	const auto run = [&](int blocks) {
		for (int i = 0; i < blocks; ++i) {
			(void)publishEditorLanes(bridge, params, synth);
			synth.render(l.data(), r.data(), 256);
		}
	};
	constexpr int kApartBlocks = 60;
	if (warm) {
		run(4);
	}
	synth.noteOn(0, 57, 57, 1.0);
	run(kApartBlocks);
	synth.noteOn(0, 64, 64, 1.0);
	run(2);
	fr::traceForTest(surface, 0, feathers::fmx::Probe::Level, 0, &first);
	fr::traceForTest(surface, 1, feathers::fmx::Probe::Level, 0, &second);
	run(100);
	fr::traceForTest(surface, 0, feathers::fmx::Probe::Level, 0, nullptr);
	fr::traceForTest(surface, 1, feathers::fmx::Probe::Level, 0, nullptr);
	REQUIRE(first.size() == second.size());
	// THE TWO WAVES ARE ONE WAVE: the first note's, at any sample, is the second's `kApartBlocks` blocks later on ITS clock. By value, both ways.
	const size_t shift = static_cast<size_t>(kApartBlocks) * 256;
	REQUIRE(first.size() > shift + 1000);
	float shifted = 0.0f;
	float apart = 0.0f;
	for (size_t i = 0; i + shift < second.size(); ++i) {
		shifted = std::max(shifted, std::abs(first[i] - second[i + shift]));
		apart = std::max(apart, std::abs(first[i] - second[i]));
	}
	return { apart, shifted };
}

/// THE SOURCE'S OWN PER-VOICE CELLS, with no holder: an LFO in the synth, Poly, two notes 60 blocks apart. Returns the cells of the two voices that sound.
std::array<float, 2> lfoCellsOfTwoNotes(feathers::mod::lfo::Mode mode, bool inFxLane) {
	namespace lfo = feathers::mod::lfo;
	ParamSet params;
	Synth synth { params };
	synth.activate(48000.0, 4096);
	params.setBase(static_cast<clap_id>(ParamId::VoiceLevel), 1.0);
	ParamBridge bridge;
	const size_t at = inFxLane ? bridge.addFxDevice(lfo::kTraits.tag) : bridge.addRackDevice(lfo::kTraits.tag);
	const DeviceInstanceId wave = inFxLane ? bridge.fxDeviceAt(at) : bridge.rackDeviceAt(at);
	bridge.setDeviceControl(wave, static_cast<size_t>(lfo::Param::Poly), 1.0f);
	bridge.setDeviceControl(wave, static_cast<size_t>(lfo::Param::Mode), static_cast<float>(mode));
	(void)synth.provisionDevices(bridge.chainState(), bridge.publishedChains().sequence(), &bridge.fxBodies());
	(void)publishEditorLanes(bridge, params, synth);
	std::vector<float> l(256), r(256);
	const auto run = [&](int blocks) {
		for (int i = 0; i < blocks; ++i) {
			(void)publishEditorLanes(bridge, params, synth);
			synth.render(l.data(), r.data(), 256);
		}
	};
	run(4);
	synth.noteOn(0, 57, 57, 1.0);
	run(60);
	synth.noteOn(0, 64, 64, 1.0);
	run(2);
	const float* cells = synth.laneForTest().engineForTest().outputCellForVoiceOf(wave, 0);
	REQUIRE(cells != nullptr);
	std::array<float, 2> out {};
	size_t found = 0;
	for (size_t v = 0; v < kVoiceSlots && found < 2; ++v) {
		if (cells[v] != 0.0f) {
			out[found++] = cells[v];
		}
	}
	REQUIRE(found == 2);
	return out;
}

} // namespace

TEST_CASE("an LFO set Poly, in the strip or the fx lane, in Gate or LFO Retrig, holds each of two notes struck apart at its OWN phase in its per-voice cell (no holder)") {
	namespace lfo = feathers::mod::lfo;
	for (const bool fxLane : { false, true }) {
		for (const lfo::Mode mode : { lfo::Mode::Gate, lfo::Mode::LfoRetrig }) {
			CAPTURE(fxLane);
			CAPTURE(static_cast<int>(mode));
			const auto cells = lfoCellsOfTwoNotes(mode, fxLane);
			CAPTURE(cells[0]);
			CAPTURE(cells[1]);
			CHECK(std::abs(cells[0] - cells[1]) > 0.1f); // the first note is 60 blocks along its wave, the second has just started
		}
	}
}

TEST_CASE("fm: a strip LFO set Poly in Gate mode, into an oscillator's Level, gives two notes struck a known time apart the SAME wave that far apart in phase") {
	const LfoPhases p = stripLfoIntoOscillatorLevel(feathers::mod::lfo::Mode::Gate, false, true);
	CAPTURE(p.apart);
	CAPTURE(p.shifted);
	CHECK(p.apart > 0.05f);   // the two notes are not on one value
	CHECK(p.shifted < 0.01f); // and each is the wave started at its own note-on
}

TEST_CASE("fm: a strip LFO set Poly in LFO Retrig mode, into an oscillator's Level, gives two notes struck a known time apart the SAME wave that far apart in phase") {
	const LfoPhases p = stripLfoIntoOscillatorLevel(feathers::mod::lfo::Mode::LfoRetrig, false, true);
	CAPTURE(p.apart);
	CAPTURE(p.shifted);
	CHECK(p.apart > 0.05f);
	CHECK(p.shifted < 0.01f);
}

TEST_CASE("fm: the same strip LFO in the fx lane gives the same per-note waves") {
	const LfoPhases p = stripLfoIntoOscillatorLevel(feathers::mod::lfo::Mode::Gate, true, true);
	CHECK(p.apart > 0.05f);
	CHECK(p.shifted < 0.01f);
}

// KNOWN GAP (should_fail): a modulator placed and a note struck with no block run between them — the first note is read at the SHARED shape (the per-note table never heard its On), so the
// two notes read one value. What happens in a session when a device is added while a key is held (`PerNoteTable`'s documented fallback), here reached by a note struck in the first block.
TEST_CASE("fm: a strip LFO set Poly, the first note struck in the first block after it was added, still gives that note its own wave" * doctest::should_fail()) {
	const LfoPhases p = stripLfoIntoOscillatorLevel(feathers::mod::lfo::Mode::Gate, false, false);
	CHECK(p.apart > 0.05f);
	CHECK(p.shifted < 0.01f);
}

namespace {

/// ONE MODULATOR OF KIND `tag` INSIDE LANE A, routed into its oscillator's Level (0.5) at 0.4; `set` writes its controls. `go` plays it and traces the Level voices apply.
struct LaneModRig {
	ParamSet params;
	Synth synth { params };
	ParamBridge bridge;
	void* surface = nullptr;
	std::vector<float> l = std::vector<float>(256), r = std::vector<float>(256);

	template <class Set>
	LaneModRig(const char* tag, Set&& set) {
		namespace fsrc = feathers::fx::fmsource;
		synth.activate(48000.0, 4096);
		params.setBase(static_cast<clap_id>(ParamId::OscType), static_cast<double>(OscType::Fm));
		params.setBase(static_cast<clap_id>(ParamId::Level), 1.0);
		params.setBase(static_cast<clap_id>(ParamId::VoiceLevel), 1.0);
		params.setBase(static_cast<clap_id>(ParamId::VoiceCount), 8.0);
		synth.setOuterGateMaker(&ParamBridge::outerGateOver, &bridge);
		REQUIRE(bridge.provisionRoot(true));
		sync();
		surface = bridge.fxBodies().surfaceOf(bridge.rootDevice());
		rack::RackBridge* lane = fr::laneOf(surface, 0)->bridge();
		const DeviceInstanceId source = lane->deviceAtPosition(0);
		const auto level = static_cast<size_t>(fsrc::Param::Level);
		lane->setField(source, level, 0.5f);
		lane->drain();
		const DeviceInstanceId made = lane->addDevice(tag);
		REQUIRE(made != kNoInstance);
		set(*lane, made);
		lane->drain();
		lane->setRouteAmount(feathers::backplane::Source::output(made, 0), feathers::backplane::Destination::control(source, level), 0.4f);
		lane->drain();
		sync();
		run(4);
	}
	void sync() {
		(void)synth.provisionDevices(bridge.chainState(), bridge.publishedChains().sequence(), &bridge.fxBodies());
		(void)publishEditorLanes(bridge, params, synth);
	}
	void run(int blocks) {
		for (int i = 0; i < blocks; ++i) {
			(void)publishEditorLanes(bridge, params, synth);
			synth.render(l.data(), r.data(), 256);
		}
	}
	void trace(size_t voice, std::vector<float>* out) { fr::traceForTest(surface, voice, feathers::fmx::Probe::Level, 0, out); }
};

/// Two notes 60 blocks apart, each traced from its own first sample.
std::array<std::vector<float>, 2> laneLfoOfTwoNotes(bool poly) {
	namespace lfo = feathers::mod::lfo;
	LaneModRig rig(lfo::kTraits.tag, [&](rack::RackBridge& lane, DeviceInstanceId wave) {
		lane.setField(wave, static_cast<size_t>(lfo::Param::Poly), poly ? 1.0f : 0.0f);
		lane.setField(wave, static_cast<size_t>(lfo::Param::Mode), static_cast<float>(lfo::Mode::Gate));
	});
	std::array<std::vector<float>, 2> out;
	rig.trace(0, &out[0]);
	rig.synth.noteOn(0, 57, 57, 1.0);
	rig.run(60);
	rig.trace(1, &out[1]);
	rig.synth.noteOn(0, 64, 64, 1.0);
	rig.run(60);
	rig.trace(0, nullptr);
	rig.trace(1, nullptr);
	REQUIRE(out[1].size() > 8000);
	REQUIRE(out[0].size() >= out[1].size() + 60 * 256);
	return out;
}

} // namespace

TEST_CASE("fm lane: a Poly LFO inside the lane starts its wave at each note's own on, and the first note's runs on") {
	const auto v = laneLfoOfTwoNotes(true);
	float ownStart = 0.0f; // the second note's wave against the first's, each from its own on
	float apart = 0.0f;    // and the two voices at the same moment
	for (size_t i = 0; i < v[1].size(); ++i) {
		ownStart = std::max(ownStart, std::abs(v[1][i] - v[0][i]));
		apart = std::max(apart, std::abs(v[1][i] - v[0][i + 60 * 256]));
	}
	CHECK(ownStart < 0.02f);
	CHECK(apart > 0.05f);
}

TEST_CASE("fm lane: with Poly off the lane's LFO is one wave, restarted by a note struck under a held one") {
	const auto v = laneLfoOfTwoNotes(false);
	float restarted = 0.0f;
	float together = 0.0f; // and both voices read the one wave
	for (size_t i = 256; i < v[1].size(); ++i) { // a shared wave restarts at the lane's next tick, not on the note's own sample
		restarted = std::max(restarted, std::abs(v[1][i] - v[0][i]));
		together = std::max(together, std::abs(v[1][i] - v[0][i + 60 * 256]));
	}
	CHECK(restarted < 0.02f);
	CHECK(together < 0.02f);
}

TEST_CASE("fm lane: a voice taken by a new note does not start from the lane envelope's value for the note before") {
	namespace env = feathers::mod::dahdsr;
	LaneModRig rig(env::kTraits.tag, [&](rack::RackBridge& lane, DeviceInstanceId id) {
		lane.setField(id, static_cast<size_t>(env::Param::Attack), 0.0f); // one second
		lane.setField(id, static_cast<size_t>(env::Param::Release), 3.0f); // eight: the lane's envelope is still high when the voice goes idle
		lane.setField(id, static_cast<size_t>(env::Param::Poly), 1.0f);
	});
	std::vector<float> held, next;
	rig.trace(0, &held);
	rig.synth.noteOn(0, 57, 57, 1.0);
	rig.run(250); // past the attack: the envelope stands high
	rig.synth.noteOff(0, 57, 57, 0.0);
	rig.run(400); // two seconds: the amp envelope is through its own release and the voice is idle
	const size_t before = held.size();
	rig.run(4);
	REQUIRE(held.size() == before); // idle: nothing rendered it
	rig.trace(0, &next);
	rig.synth.noteOn(0, 64, 64, 1.0);
	rig.run(4);
	rig.trace(0, nullptr);
	REQUIRE(!held.empty());
	CHECK(held.back() > 0.7f); // the voice went idle with the lane's envelope high: what the next note must not start from
	REQUIRE(!next.empty()); // the same slot took the new note
	CHECK(*std::max_element(next.begin(), next.end()) < 0.6f); // from its first sample: its own envelope, at the foot of a one-second attack
}

namespace {

/// A mono Gate LFO in a bare engine, run as a holder's lane runs it: a retrigger arrives, a block is begun with no frames, then the tick. Returns how far the tick's value is from a fresh start's.
float restartMissedBy(bool holds) {
	namespace lfo = feathers::mod::lfo;
	rack::RackEngine engine { rack::kRackAxes, hostCatalogue() };
	engine.prepare(48000.0, 4096);
	if (holds) {
		engine.holdRetriggerForTick();
	}
	const size_t wave = engine.addDevice(lfo::kTraits.tag);
	REQUIRE(wave != rack::RackEngine::kNoSlot);
	engine.setField(wave, static_cast<size_t>(lfo::Param::Mode), static_cast<float>(lfo::Mode::Gate));
	const float* cell = engine.sourceCell(test::outputOf(engine, wave, 0));
	REQUIRE(cell != nullptr);
	engine.setGate(true);
	engine.tickModulators(device::kTickWindow, backplane::unknownBlock());
	const float start = *cell;
	for (int i = 0; i < 200; ++i) {
		engine.tickModulators(device::kTickWindow, backplane::unknownBlock());
	}
	REQUIRE(std::abs(*cell - start) > 0.1f);
	engine.retrigger();
	engine.beginBlock(0, backplane::unknownBlock());
	engine.endBlock();
	engine.tickModulators(device::kTickWindow, backplane::unknownBlock());
	return std::abs(*cell - start);
}

} // namespace

TEST_CASE("a lane engine told to hold the note latch restarts its LFO although a frameless block was begun before the tick") {
	CHECK(restartMissedBy(true) < 0.01f);
}

// KNOWN GAP (should_fail): only the FM holder asks for it. The lanes of the other holders (Sklitter, Resonate, Delay, Comp, the pre and post chains) lose a note struck under a held one the same way,
// and are told no voice notes. Remove `should_fail` when a holder's lane holds the latch by itself.
TEST_CASE("a lane engine that was not told to hold the note latch restarts its LFO all the same" * doctest::should_fail()) {
	CHECK(restartMissedBy(false) < 0.01f);
}

TEST_CASE("fm: each Oscillator card's meter reads what its own oscillator adds while the rack plays, with or without a device after it, and falls when the note is over") {
	namespace fsrc = feathers::fx::fmsource;
	ParamSet params;
	Synth synth { params };
	synth.activate(48000.0, 4096);
	params.setBase(static_cast<clap_id>(ParamId::OscType), static_cast<double>(OscType::Fm));
	ParamBridge bridge;
	synth.setOuterGateMaker(&ParamBridge::outerGateOver, &bridge);
	REQUIRE(bridge.provisionRoot(true));
	const auto sync = [&] {
		(void)synth.provisionDevices(bridge.chainState(), bridge.publishedChains().sequence(), &bridge.fxBodies());
		(void)publishEditorLanes(bridge, params, synth);
	};
	sync();
	void* surface = bridge.fxBodies().surfaceOf(bridge.rootDevice());
	const auto level = static_cast<size_t>(fsrc::Param::Level);
	rack::RackBridge* a = fr::laneOf(surface, 0)->bridge();
	rack::RackBridge* b = fr::laneOf(surface, 1)->bridge();
	const DeviceInstanceId first = a->deviceAtPosition(0);
	a->setField(first, level, 0.5f);
	a->drain();
	const DeviceInstanceId second = b->deviceAtPosition(0);
	REQUIRE(second != kNoInstance);
	b->setField(second, level, 0.25f);
	b->drain();
	sync();
	std::vector<float> l(256), r(256);
	const auto run = [&](int blocks) {
		for (int i = 0; i < blocks; ++i) {
			(void)publishEditorLanes(bridge, params, synth);
			synth.render(l.data(), r.data(), 256);
		}
	};
	const auto meter = [](rack::RackBridge* lane, DeviceInstanceId id) {
		float peak = -1.0f;
		REQUIRE(lane->outputPeakAt(id, peak));
		return peak;
	};
	synth.noteOn(0, 57, 57, 1.0);
	run(60);
	// WITH NOTHING AFTER EITHER OSCILLATOR the four are one mix.
	CHECK(std::abs(meter(a, first) - 0.5f) < 0.02f);
	CHECK(std::abs(meter(b, second) - 0.25f) < 0.01f);
	// B GAINS A DEVICE AFTER ITS OSCILLATOR, so its slot is rendered apart.
	REQUIRE(b->addDevice(feathers::fx::filter::kTraits.tag) != kNoInstance);
	b->drain();
	sync();
	a->setField(first, level, 0.75f);
	a->drain();
	b->setField(second, level, 0.4f);
	b->drain();
	sync();
	run(200);
	CHECK(std::abs(meter(a, first) - 0.75f) < 0.03f);
	CHECK(std::abs(meter(b, second) - 0.4f) < 0.016f);
	synth.noteOff(0, 57, 57, 0.0);
	run(1200); // past the release, the meter's hold and its fall
	CHECK(meter(a, first) < 0.01f);
	CHECK(meter(b, second) < 0.01f);
}

TEST_CASE("fm rack, real devices, through the synth: a flat EQ after oscillators that send (four slots routed, a chord) is a null against no EQ, sample by sample") {
	for (const int lanes : { 15, 14 }) {
		CAPTURE(lanes);
		Road road;
		road.fourSlots = true;
		road.notes = { 48, 55, 64 };
		road.rate = 44100.0;
		const Heard want = throughTheSynth(road);
		road.eqLanes = lanes;
		const Heard got = throughTheSynth(road);
		REQUIRE(got.left.size() == want.left.size());
		float peak = 0.0f;
		float worst = 0.0f;
		for (size_t i = 16384; i < want.left.size(); ++i) {
			peak = std::max(peak, std::abs(want.left[i]));
			worst = std::max({ worst, std::abs(got.left[i] - want.left[i]), std::abs(got.right[i] - want.right[i]) });
		}
		CAPTURE(peak);
		CAPTURE(worst);
		REQUIRE(peak > 0.02f);
		CHECK(worst < 2.0e-3f * peak);
	}
}

namespace {

/// A BELL OF -12 DB AT 220 HZ (Q 1): the note at 220 Hz comes out a quarter as loud.
std::vector<float> dipRow() {
	namespace eq = feathers::fx::eq;
	eq::Settings s;
	s.bands[3].type = eq::BandType::Bell;
	s.bands[3].on = true;
	s.bands[3].freqLog2 = static_cast<float>(std::log2(220.0));
	s.bands[3].gainDb = -12.0f;
	s.bands[3].qLog2 = 0.0f;
	const eq::Row row = eq::rowOf(s);
	return std::vector<float>(row.begin(), row.end());
}

} // namespace

TEST_CASE("fm rack, real devices, through the synth: an EQ after a generator that is heard in the mix (Harm, or a Noise Oscillator for control) gives what the same EQ gives that lane run offline, and a per-voice filter after Harm filters it") {
	const std::vector<float> row = dipRow();
	struct Sub {
		const char* what;
		bool harm;
		bool poly;
	};
	for (const Sub& sub : { Sub { "(a) Harm, Poly on, EQ on the bus", true, true }, Sub { "(b) Harm, Poly off, EQ", true, false }, Sub { "(c) Noise Oscillator, EQ (control)", false, true } }) {
		CAPTURE(std::string(sub.what));
		Road road;
		road.held = 24576;
		road.released = 0;
		road.block = 256;
		if (sub.harm) {
			road.harmLane = 0;
			road.harmPoly = sub.poly;
		}
		else {
			road.noise0 = true;
		}
		Heard want = throughTheSynth(road); // no effect
		eqOffline(row, road.rate, want.left, want.right);
		road.eqLanes = 1;
		road.eqRow = &row;
		const Heard got = throughTheSynth(road);
		REQUIRE(got.left.size() == want.left.size());
		float peak = 0.0f;
		double worst = 0.0;
		for (size_t i = 16384; i < want.left.size(); ++i) {
			peak = std::max(peak, std::abs(want.left[i]));
			worst = std::max(worst, static_cast<double>(std::abs(got.left[i] - want.left[i])));
		}
		CAPTURE(peak);
		CAPTURE(worst);
		REQUIRE(peak > 0.02f); // the lane sounds
		const double db = worstSpectralDifferenceDb(spectrumDb(want.left, 8192), spectrumDb(got.left, 8192), 60.0);
		CAPTURE(db);
		CHECK(db < 0.5);
		CHECK(worst < 2.0e-2 * peak);
		// NON-VACUOUS: the EQ dips the note's fundamental by 12 dB, so the lane is a good deal quieter with it than without.
		Road bare = road;
		bare.eqLanes = 0;
		const Heard none = throughTheSynth(bare);
		const auto rmsFrom = [](const std::vector<float>& x) {
			double e = 0.0;
			for (size_t i = 16384; i < x.size(); ++i) {
				e += static_cast<double>(x[i]) * static_cast<double>(x[i]);
			}
			return std::sqrt(e / static_cast<double>(x.size() - 16384));
		};
		CHECK(rmsFrom(got.left) < (sub.harm ? 0.5 : 0.99) * rmsFrom(none.left)); // a noise is wide: the dip takes a sliver of it
	}
	// (d) HARM, POLY ON, THEN A FILTER WITH POLY ON, cutoff at its lowest: per voice, it takes the sound down.
	namespace filt = feathers::fx::filter;
	Road road;
	road.held = 24576;
	road.released = 0;
	road.harmLane = 0;
	road.harmPoly = true;
	const Heard open = throughTheSynth(road);
	road.eqLanes = 1;
	road.deviceTag = filt::kTraits.tag;
	road.deviceFields = { { static_cast<size_t>(filt::Param::Poly), 1.0f }, { static_cast<size_t>(filt::Param::Cutoff), static_cast<float>(filt::kParamDescs[static_cast<size_t>(filt::Param::Cutoff)].min) } };
	const Heard filtered = throughTheSynth(road);
	double openRms = 0.0, filteredRms = 0.0;
	for (size_t i = 16384; i < open.left.size(); ++i) {
		openRms += static_cast<double>(open.left[i]) * static_cast<double>(open.left[i]);
		filteredRms += static_cast<double>(filtered.left[i]) * static_cast<double>(filtered.left[i]);
	}
	CAPTURE(openRms);
	CAPTURE(filteredRms);
	REQUIRE(openRms > 1.0e-3);
	CHECK(filteredRms < 0.2 * openRms);
}

namespace {

/// The default engine (no engine set), one held note, through the synth's own oscillators: the control for the stack probe below.
Heard throughTheDefaultEngine(int stack, double detuneCents, double spread) {
	ParamSet params;
	Synth synth { params };
	synth.activate(48000.0, 4096);
	params.setBase(static_cast<clap_id>(ParamId::Level), 1.0);
	params.setBase(static_cast<clap_id>(ParamId::VoiceLevel), 1.0);
	params.setBase(static_cast<clap_id>(ParamId::VoiceCount), 16.0);
	params.setBase(static_cast<clap_id>(ParamId::StackCount), static_cast<double>(stack));
	params.setBase(static_cast<clap_id>(ParamId::StackDetune), detuneCents);
	params.setBase(static_cast<clap_id>(ParamId::StackSpread), spread);
	Heard out;
	std::vector<float> l(256), r(256);
	synth.noteOn(0, 48, 48, 1.0);
	for (int at = 0; at < 24000; at += 256) {
		synth.render(l.data(), r.data(), 256);
		out.left.insert(out.left.end(), l.begin(), l.end());
		out.right.insert(out.right.end(), r.begin(), r.end());
	}
	return out;
}

struct Spread {
	double maxDiff = 0.0, peakA = 0.0, peakB = 0.0, rmsA = 0.0, rmsB = 0.0;
};

Spread compareHeard(const Heard& a, const Heard& b) {
	Spread s;
	REQUIRE(a.left.size() == b.left.size());
	double sumA = 0.0, sumB = 0.0;
	size_t n = 0;
	for (const auto* pair : { &a.left, &a.right }) {
		const std::vector<float>& x = *pair;
		const std::vector<float>& y = (pair == &a.left) ? b.left : b.right;
		for (size_t i = 0; i < x.size(); ++i, ++n) {
			s.maxDiff = std::max(s.maxDiff, static_cast<double>(std::abs(x[i] - y[i])));
			s.peakA = std::max(s.peakA, static_cast<double>(std::abs(x[i])));
			s.peakB = std::max(s.peakB, static_cast<double>(std::abs(y[i])));
			sumA += static_cast<double>(x[i]) * x[i];
			sumB += static_cast<double>(y[i]) * y[i];
		}
	}
	s.rmsA = std::sqrt(sumA / static_cast<double>(n));
	s.rmsB = std::sqrt(sumB / static_cast<double>(n));
	return s;
}

} // namespace

TEST_CASE("fm engine: the synth-wide stack (count 4, detune, spread) changes no sample, while it does change the default engine") {
	Road one;
	one.notes = { 48 };
	one.held = 24000;
	one.released = 0;
	Road four = one;
	four.stack = 4;
	four.detuneCents = 50.0;
	four.spread = 1.0;
	const Spread fm = compareHeard(throughTheSynth(one), throughTheSynth(four));
	const Spread plain = compareHeard(throughTheDefaultEngine(1, 0.0, 0.0), throughTheDefaultEngine(4, 50.0, 1.0));
	MESSAGE("FM: max|diff| " << fm.maxDiff << ", stack1 peak " << fm.peakA << " rms " << fm.rmsA << ", stack4 peak " << fm.peakB << " rms " << fm.rmsB);
	MESSAGE("default engine: max|diff| " << plain.maxDiff << ", stack1 peak " << plain.peakA << " rms " << plain.rmsA << ", stack4 peak " << plain.peakB << " rms " << plain.rmsB);
	REQUIRE(fm.peakA > 0.02); // it sounds
	CHECK(fm.maxDiff == 0.0);
	REQUIRE(plain.peakA > 0.02);
	CHECK(plain.maxDiff > 0.01 * plain.peakA); // the control: the same stack change is audible without FM
}

TEST_CASE("fm engine: sixteen held notes all sound at a stack of four, as at a stack of one (the stack costs no notes); the default engine at stack four still sounds twelve") {
	Road one;
	one.held = 24000;
	one.released = 0;
	for (int k = 0; k < 16; ++k) {
		one.notes.push_back(40 + 2 * k);
	}
	Road four = one;
	four.stack = 4;
	four.detuneCents = 50.0;
	four.spread = 1.0;
	int soundingOne = -1, soundingFour = -1;
	one.sounding = &soundingOne;
	four.sounding = &soundingFour;
	const Heard a = throughTheSynth(one);
	const Heard b = throughTheSynth(four);
	// Independent measure: the energy of the last 4096 samples at each note's fundamental (Goertzel), notes 9..16 in particular.
	const auto energyAt = [](const Heard& h, int key) {
		const double f = 440.0 * std::pow(2.0, (key - 69) / 12.0);
		const double w = 2.0 * 3.14159265358979323846 * f / 48000.0;
		double s1 = 0.0, s2 = 0.0;
		for (size_t i = h.left.size() - 4096; i < h.left.size(); ++i) {
			const double s = h.left[i] + 2.0 * std::cos(w) * s1 - s2;
			s2 = s1;
			s1 = s;
		}
		return (s1 * s1 + s2 * s2 - 2.0 * std::cos(w) * s1 * s2) / (4096.0 * 4096.0);
	};
	int heardOne = 0, heardFour = 0;
	for (int k = 0; k < 16; ++k) {
		const double eOne = energyAt(a, 40 + 2 * k), eFour = energyAt(b, 40 + 2 * k);
		heardOne += eOne > 1.0e-6 ? 1 : 0;
		heardFour += eFour > 1.0e-6 ? 1 : 0;
		if (k >= 8) {
			CAPTURE(k);
			CHECK(eFour > 1.0e-6);
		}
	}
	MESSAGE("FM sounding voices: stack 1 " << soundingOne << ", stack 4 " << soundingFour << "; fundamentals heard: stack 1 " << heardOne << ", stack 4 " << heardFour);
	CHECK(soundingOne == 16);
	CHECK(soundingFour == 16);
	CHECK(heardFour == heardOne);
	// The default engine keeps its old limit: the budget 48 over a stack of four is twelve notes.
	ParamSet params;
	params.setBase(static_cast<clap_id>(ParamId::VoiceCount), 16.0);
	params.setBase(static_cast<clap_id>(ParamId::StackCount), 4.0);
	CHECK(params.voiceLimit() == 12);
	params.setBase(static_cast<clap_id>(ParamId::StackCount), 1.0);
	CHECK(params.voiceLimit() == 16);
	params.setBase(static_cast<clap_id>(ParamId::OscType), static_cast<double>(OscType::Fm));
	params.setBase(static_cast<clap_id>(ParamId::StackCount), 4.0);
	CHECK(params.voiceLimit() == 16);
	params.setBase(static_cast<clap_id>(ParamId::StackCount), 1.0);
	CHECK(params.voiceLimit() == 16);
	Synth synth { params };
	synth.activate(48000.0, 4096);
	params.setBase(static_cast<clap_id>(ParamId::OscType), 0.0); // the default engine
	params.setBase(static_cast<clap_id>(ParamId::StackCount), 4.0);
	std::vector<float> l(256), r(256);
	for (int k = 0; k < 16; ++k) {
		synth.noteOn(0, static_cast<int16_t>(40 + k), 40 + k, 1.0);
	}
	for (int i = 0; i < 64; ++i) {
		synth.render(l.data(), r.data(), 256);
	}
	MESSAGE("default engine stack 4, 16 notes: sounding " << synth.soundingVoiceCount());
	CHECK(synth.soundingVoiceCount() == 12);
}

namespace {

double peakOf(const std::vector<float>& x, size_t from = 0, size_t to = SIZE_MAX) {
	double p = 0.0;
	for (size_t i = from; i < x.size() && i < to; ++i) {
		p = std::max(p, static_cast<double>(std::abs(x[i])));
	}
	return p;
}

/// THE LARGEST DIFFERENCE between two renders over [from, to).
double maxDiff(const std::vector<float>& a, const std::vector<float>& b, size_t from = 0, size_t to = SIZE_MAX) {
	double d = 0.0;
	for (size_t i = from; i < a.size() && i < b.size() && i < to; ++i) {
		d = std::max(d, static_cast<double>(std::abs(a[i] - b[i])));
	}
	return d;
}

/// THE LARGEST STEP between neighbouring samples over [from, to).
double maxStep(const std::vector<float>& x, size_t from, size_t to) {
	double d = 0.0;
	for (size_t i = std::max<size_t>(from, 1); i < x.size() && i < to; ++i) {
		d = std::max(d, static_cast<double>(std::abs(x[i] - x[i - 1])));
	}
	return d;
}

[[maybe_unused]] uint64_t fnv(const Heard& h) {
	uint64_t x = 1469598103934665603ull;
	for (const std::vector<float>* c : { &h.left, &h.right }) {
		for (const float f : *c) {
			uint32_t bits = 0;
			std::memcpy(&bits, &f, sizeof bits);
			x = (x ^ bits) * 1099511628211ull;
		}
	}
	return x;
}

size_t countTrue(const std::vector<char>& v, size_t from, size_t to) {
	size_t n = 0;
	for (size_t i = from; i < v.size() && i < to; ++i) {
		n += v[i] != 0 ? 1u : 0u;
	}
	return n;
}

/// THE PAIR ROAD at 64-sample calls: A a sine carrier with PM from B (an index of 0.8 cycles), a note held.
Road pairRoad(float width) {
	Road r;
	r.pair = true;
	r.notes = { 57 };
	r.block = 64;
	r.held = 8192;
	r.released = 0;
	r.width = width;
	return r;
}

} // namespace

TEST_CASE("fm width: at Width 0 the voices keep the mono road in every chunk, L equals R exactly, and nothing allocates") {
	Road road = pairRoad(0.0f);
	road.countFrom = 1024;
	const Heard h = throughTheSynth(road);
	REQUIRE(peakOf(h.left) > 0.05);
	CHECK(countTrue(h.stereoChunk, 0, h.stereoChunk.size()) == 0u);
	CHECK(maxDiff(h.left, h.right) == 0.0);
	CHECK(h.allocs == 0);
	// THE VALUE, ON EVERY PLATFORM: the mono road's samples are the left ear of the same road rendered in stereo (Width 1: the left ear's modulator polarity is +1 at any Width), so the road that was always taken
	// is the road the ears are made from, whatever the platform's libm.
	const Heard wide = throughTheSynth(pairRoad(1.0f));
	CHECK(maxDiff(h.left, wide.left) <= 1.0e-6 * peakOf(h.left));
#if FEATHERS_PINNED_PLATFORM
	// THE MONO ROAD'S SAMPLES, pinned to what the tree before this change rendered for the same road (the hash was taken with the stereo request switched off, which is that tree's behaviour).
	CHECK(fnv(h) == 11235304507045790655ull);
#endif
}

TEST_CASE("fm width: at Width 1 the right ear's modulator is turned over — by value, against the same road with the modulator turned over by a half-cycle start phase — and the left ear is the Width 0 render") {
	const Heard w0 = throughTheSynth(pairRoad(0.0f));
	Road flipped = pairRoad(0.0f);
	flipped.bPhase = 0.5f; // B's sine turned over: A's PM index reads as negated
	const Heard turned = throughTheSynth(flipped);
	const Heard w1 = throughTheSynth(pairRoad(1.0f));
	const double peak = peakOf(w0.left, 2048);
	REQUIRE(peak > 0.05);
	const double leftDiff = maxDiff(w1.left, w0.left);
	const double rightDiff = maxDiff(w1.right, turned.left);
	MESSAGE("peak " << peak << "; max|L(W1)-L(W0)| " << leftDiff << "; max|R(W1)-L(W0, B turned over)| " << rightDiff << "; max|R-L| at W1 " << maxDiff(w1.left, w1.right));
	// A hash taken of the polarity's absolute value would only restate the kernel: the turned-over modulator reaches the carrier by another road (the modulator's own start phase), so equal samples mean the right ear's index really is the negated one.
	CHECK(leftDiff <= 1.0e-6 * peak);
	CHECK(rightDiff <= 1.0e-4 * peak); // the sine table read at two phases half a cycle apart: interpolation error only
	// NOT VACUOUS: the ears differ by much more than that, and so do the two modulator polarities at the left ear.
	CHECK(maxDiff(w1.left, w1.right, 2048) > 0.2 * peak);
	CHECK(maxDiff(w0.left, turned.left, 2048) > 0.2 * peak);
	for (const char c : w1.stereoChunk) {
		CHECK(c == 1);
	}
}

TEST_CASE("fm width: at Width 0.5 the right ear's modulator polarity is zero, so the right ear is the carrier alone, and the mono sum of the ears is the carrier times cos of the modulation, within a stated bound") {
	const Heard half = throughTheSynth(pairRoad(0.5f));
	Road bare = pairRoad(0.0f);
	bare.pairAmount = 0.0f; // no FM at all: the carrier alone
	const Heard carrier = throughTheSynth(bare);
	const double peak = peakOf(carrier.left, 2048);
	REQUIRE(peak > 0.05);
	MESSAGE("max|R(W0.5) - carrier| " << maxDiff(half.right, carrier.left));
	CHECK(maxDiff(half.right, carrier.left) <= 1.0e-4 * peak);
	// THE MONO SUM AT WIDTH 1: (sin(t + x) + sin(t - x)) / 2 = sin(t) cos(x), x = 2 pi I sin(modulator), and 1 - cos(x) <= x^2 / 2. With a small index (amount 0.01: I = 0.04 cycles, x <= 0.2513) the sum is the carrier within 3.2 percent of its peak.
	Road smallRoad = pairRoad(1.0f);
	smallRoad.pairAmount = 0.01f;
	const Heard small = throughTheSynth(smallRoad);
	Road smallBare = pairRoad(0.0f);
	smallBare.pairAmount = 0.0f;
	const Heard smallCarrier = throughTheSynth(smallBare);
	std::vector<float> mean(small.left.size());
	for (size_t i = 0; i < mean.size(); ++i) {
		mean[i] = 0.5f * (small.left[i] + small.right[i]);
	}
	const double bound = 0.5 * (2.0 * 3.14159265358979323846 * 0.04) * (2.0 * 3.14159265358979323846 * 0.04) * peak + 1.0e-4 * peak;
	MESSAGE("mono sum: max|mean - carrier| " << maxDiff(mean, smallCarrier.left, 2048) << " against the bound " << bound);
	CHECK(maxDiff(mean, smallCarrier.left, 2048) <= bound);
	CHECK(maxDiff(small.left, small.right, 2048) > 0.0); // NOT VACUOUS: the ears do differ
}

TEST_CASE("fm width: the chunk is stereo exactly while Width is up and for the hangover after it, in 64-sample calls") {
	Road road = pairRoad(0.0f);
	road.widthAt = { { 1024, 0.8f }, { 4096, 0.0f } };
	const Heard h = throughTheSynth(road);
	const size_t block = 64;
	const size_t hang = static_cast<size_t>(feathers::fmx::kRampMaxHost + feathers::fmx::kMaxHost);
	const size_t calls = (hang + block - 1) / block; // the calls the hangover covers: it runs down by the frames of each
	CHECK(countTrue(h.stereoChunk, 0, 1024 / block) == 0u); // before: mono
	CHECK(countTrue(h.stereoChunk, 1024 / block, 4096 / block) == (4096 - 1024) / block); // while up: every call stereo
	CHECK(countTrue(h.stereoChunk, 4096 / block, 4096 / block + calls) == calls); // the hangover
	CHECK(countTrue(h.stereoChunk, 4096 / block + calls, h.stereoChunk.size()) == 0u); // then mono again
}

TEST_CASE("fm width: raised mid-note, the left ear is untouched, the right ear starts equal and arrives at the turned-over render with no step beyond the steady ones; lowered, it returns to the left with no jump when the stereo road ends") {
	Road up = pairRoad(0.0f);
	up.widthAt = { { 2048, 1.0f }, { 5120, 0.0f } };
	up.countFrom = 1024;
	const Heard h = throughTheSynth(up);
	const Heard w0 = throughTheSynth(pairRoad(0.0f));
	Road flipped = pairRoad(0.0f);
	flipped.bPhase = 0.5f;
	const Heard turned = throughTheSynth(flipped);
	const double peak = peakOf(w0.left, 2048);
	REQUIRE(peak > 0.05);
	const size_t rampEnd = 2048 + 1024 + 64; // the ramp's longest, plus a call
	// THE LEFT EAR is Width's own constant: the whole excursion leaves it as it was.
	CHECK(maxDiff(h.left, w0.left) <= 1.0e-6 * peak);
	// THE RIGHT EAR: equal to the left until the switch, then arriving at the turned-over carrier.
	CHECK(maxDiff(h.right, h.left, 0, 2048) == 0.0);
	CHECK(maxDiff(h.right, turned.left, rampEnd, 5120) <= 1.0e-4 * peak);
	const double steady = std::max(maxStep(w0.left, 1024, 2048), maxStep(turned.left, 1024, 2048));
	const double upStep = maxStep(h.right, 2040, rampEnd);
	MESSAGE("steady max step " << steady << "; switch-up max step " << upStep);
	CHECK(upStep <= 1.1 * steady);
	// DOWN: the ears meet inside the hangover, and the chunk's turn to mono (the end of the hangover) steps nothing.
	const size_t downEnd = 5120 + 1024 + 64;
	CHECK(maxDiff(h.right, h.left, downEnd, h.right.size()) <= 1.0e-6 * peak);
	const size_t hangEnd = 5120 + static_cast<size_t>(feathers::fmx::kRampMaxHost + feathers::fmx::kMaxHost);
	const double downStep = maxStep(h.right, 5100, hangEnd + 256);
	MESSAGE("switch-down max step " << downStep << "; hangover ends at frame " << hangEnd);
	CHECK(downStep <= 1.1 * steady);
	CHECK(h.allocs == 0); // nothing allocated inside a render, across both switches
}

TEST_CASE("fm width: a device after the holder (a Poly filter) and an EQ inside the lane do not click when the voice turns stereo mid-note and when it turns mono again") {
	for (const bool outer : { true, false }) {
		CAPTURE(outer);
		const auto make = [&](float width) {
			Road r = pairRoad(width);
			if (outer) {
				r.outerTags = { fx::filter::kTraits.tag };
			}
			else {
				r.eqLanes = 1;
			}
			return r;
		};
		const Heard steadyWide = throughTheSynth(make(0.8f));
		const Heard steadyMono = throughTheSynth(make(0.0f));
		Road up = make(0.0f);
		up.widthAt = { { 2048, 0.8f }, { 5120, 0.0f } };
		const Heard h = throughTheSynth(up);
		const double peak = peakOf(steadyMono.left, 2048);
		REQUIRE(peak > 0.05);
		const double steady = std::max(maxStep(steadyWide.right, 1024, 8192), maxStep(steadyMono.left, 1024, 8192));
		const double up1 = maxStep(h.right, 2040, 2048 + 1088);
		const double upL = maxStep(h.left, 2040, 2048 + 1088);
		const double down = maxStep(h.right, 5100, 5120 + 1088 + 256);
		MESSAGE((outer ? "filter after the holder" : "EQ in the lane") << ": steady step " << steady << ", up (right) " << up1 << ", up (left) " << upL << ", down (right) " << down);
		CHECK(up1 <= 1.1 * steady);
		CHECK(upL <= 1.1 * steady);
		CHECK(down <= 1.1 * steady);
		CHECK(maxDiff(h.left, steadyMono.left) <= 1.0e-4 * peak);
	}
}

// ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------
// THE OSCILLATOR'S STACK THROUGH THE FM RACK (S2): the Count, Detune and Spread each lane's Oscillator carries reach the voice, ask for two ears, and cost notes.
// ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------

namespace {

/// THE ENERGY OF `x` AT `hz`: a Hann-windowed single-bin transform over [from, from + n), as the squared magnitude over n squared. A sine of amplitude A at a bin centre reads A^2 / 16; only ratios are used.
double toneEnergy(const std::vector<float>& x, size_t from, size_t n, double hz, double rate = 48000.0) {
	const double w = 2.0 * 3.14159265358979323846 * hz / rate;
	double re = 0.0, im = 0.0;
	for (size_t i = 0; i < n; ++i) {
		const double win = 0.5 - 0.5 * std::cos(2.0 * 3.14159265358979323846 * static_cast<double>(i) / static_cast<double>(n));
		const double v = static_cast<double>(x[from + i]) * win;
		re += v * std::cos(w * static_cast<double>(i));
		im -= v * std::sin(w * static_cast<double>(i));
	}
	return (re * re + im * im) / (static_cast<double>(n) * static_cast<double>(n));
}

double keyHz(int key) { return 440.0 * std::pow(2.0, (key - 69) / 12.0); }

/// THE FREQUENCY OF PART `p` OF `count` at a detune of `cents` (the whole fan's width, parts evenly spaced and centred on the note), restated here from the stack's definition.
double partHz(double hz, int p, int count, double cents) {
	const double fan = count <= 1 ? 0.0 : static_cast<double>(p) / static_cast<double>(count - 1) - 0.5;
	return hz * std::pow(2.0, fan * cents / 1200.0);
}

constexpr size_t kWin = 65536;

Road oneSine(int count, float detune, float spread, int key = 69, int held = 192000) {
	Road r;
	r.notes = { key };
	r.held = held;
	r.released = 0;
	for (size_t i = 0; i < 4; ++i) {
		r.stackLane[i].set = true;
		r.stackLane[i].enabled = i == 0;
	}
	r.stackLane[0].count = count;
	r.stackLane[0].detune = detune;
	r.stackLane[0].spread = spread;
	return r;
}

} // namespace

TEST_CASE("fm stack: Count 4 at Detune 50 on the default road puts a quarter of a lone sine's energy at each of the four detuned fundamentals, and none between or beside them") {
	const Heard one = throughTheSynth(oneSine(1, 50.0f, 0.0f));
	const Heard four = throughTheSynth(oneSine(4, 50.0f, 0.0f));
	const size_t from = 96000;
	const double base = toneEnergy(one.left, from, kWin, 440.0);
	REQUIRE(base > 1.0e-4); // it sounds
	for (int p = 0; p < 4; ++p) {
		CAPTURE(p);
		const double e = toneEnergy(four.left, from, kWin, partHz(440.0, p, 4, 50.0));
		CHECK(e / base == doctest::Approx(0.25).epsilon(0.2)); // each part is 1/sqrt(4) in amplitude
	}
	CHECK(toneEnergy(four.left, from, kWin, 440.0 + 40.0) < 1.0e-3 * base);
	CHECK(toneEnergy(one.left, from, kWin, partHz(440.0, 0, 4, 50.0)) < 0.02 * base); // the control: a lone part has nothing at the fan's edge
	CHECK(maxDiff(one.left, four.left, from) > 0.1 * peakOf(one.left, from)); // and it is a different sound
}

TEST_CASE("fm stack: the Count is taken at the note's start: changed under a held note it leaves that note as it was, and the next note has it") {
	Road base = oneSine(1, 50.0f, 0.0f);
	base.notes = { 69 };
	const Heard a = throughTheSynth(base);
	Road moved = base;
	moved.stackAt = { { 49152, 0, 4, 50.0f, 0.0f } };
	const Heard b = throughTheSynth(moved);
	CHECK(maxDiff(a.left, b.left) == 0.0); // the held note: not a sample different
	Road next = moved;
	next.noteAt = { { 60416, 76 } };
	const Heard c = throughTheSynth(next);
	const size_t from = 120000;
	const double first = toneEnergy(c.left, from, kWin, 440.0); // the first note, still one part at full level
	REQUIRE(first > 1.0e-4);
	for (int p = 0; p < 4; ++p) {
		CAPTURE(p);
		CHECK(toneEnergy(c.left, from, kWin, partHz(keyHz(76), p, 4, 50.0)) / first == doctest::Approx(0.25).epsilon(0.25));
	}
}

TEST_CASE("fm stack: a route to Detune reaches the voice: the parts stand at the fan the engine resolved for it, restated; and a route to Spread gives the ears the parts' pan law") {
	// DETUNE: base 0 (all parts on the note), the strip's envelope taking it up.
	Road d = oneSine(4, 0.0f, 0.0f);
	d.routeTo = 1;
	d.routeAmount = 0.6f;
	const Heard hd = throughTheSynth(d);
	REQUIRE(hd.routed.size() > static_cast<size_t>(feathers::fx::fmsource::Param::StackDetune));
	const double cents = static_cast<double>(hd.routed[static_cast<size_t>(feathers::fx::fmsource::Param::StackDetune)]);
	CAPTURE(cents);
	REQUIRE(cents > 5.0); // the route moved it off its base of 0
	Road lone = oneSine(1, 0.0f, 0.0f);
	const Heard hl = throughTheSynth(lone);
	const size_t from = 96000;
	const double base = toneEnergy(hl.left, from, kWin, 440.0);
	for (int p = 0; p < 4; ++p) {
		CAPTURE(p);
		CHECK(toneEnergy(hd.left, from, kWin, partHz(440.0, p, 4, cents)) / base == doctest::Approx(0.25).epsilon(0.3));
	}
	// SPREAD: two parts at a fixed detune, base 0, the envelope taking it up; the left ear hears part 0 at the law's gain 1 and part 1 at 1 - s, the right the other way round.
	Road s = oneSine(2, 50.0f, 0.0f);
	s.routeTo = 2;
	s.routeAmount = 0.8f;
	const Heard hs = throughTheSynth(s);
	const double spread = static_cast<double>(hs.routed[static_cast<size_t>(feathers::fx::fmsource::Param::StackSpread)]);
	CAPTURE(spread);
	REQUIRE(spread > 0.1);
	REQUIRE(spread < 1.0);
	const double lo = partHz(440.0, 0, 2, 50.0), hi = partHz(440.0, 1, 2, 50.0);
	const double lL = toneEnergy(hs.left, from, kWin, lo), lH = toneEnergy(hs.left, from, kWin, hi);
	const double rL = toneEnergy(hs.right, from, kWin, lo), rH = toneEnergy(hs.right, from, kWin, hi);
	CHECK(lH / lL == doctest::Approx((1.0 - spread) * (1.0 - spread)).epsilon(0.15));
	CHECK(rL / rH == doctest::Approx((1.0 - spread) * (1.0 - spread)).epsilon(0.15));
	CHECK(maxDiff(hs.left, hs.right, from) > 0.01);
}

TEST_CASE("fm stack: Spread above 0 with a Count above 1 asks for two ears (L differs from R); back at 0 the ears come together after the hangover and the chunks go mono; at Count 1 no chunk is ever stereo") {
	Road wide = oneSine(3, 20.0f, 0.8f, 57, 24576);
	const Heard w = throughTheSynth(wide);
	CHECK(countTrue(w.stereoChunk, 8, w.stereoChunk.size()) == w.stereoChunk.size() - 8);
	CHECK(maxDiff(w.left, w.right, 8192) > 0.01);
	Road back = wide;
	back.stackAt = { { 8192, 0, 3, 20.0f, 0.0f } }; // Count is taken at the note's start, so the same three parts; Spread at 0
	const Heard b = throughTheSynth(back);
	size_t lastStereo = 0;
	for (size_t i = 0; i < b.stereoChunk.size(); ++i) {
		if (b.stereoChunk[i] != 0) {
			lastStereo = i;
		}
	}
	CHECK(lastStereo >= 8192 / 256); // the hangover: stereo continued after the change
	CHECK(lastStereo < b.stereoChunk.size() - 4); // and then it stopped
	CHECK(maxDiff(b.left, b.right, 12288) == 0.0); // the ears came together, exactly
	Road lone = oneSine(1, 20.0f, 0.8f, 57, 12288);
	const Heard l = throughTheSynth(lone);
	CHECK(countTrue(l.stereoChunk, 0, l.stereoChunk.size()) == 0);
	CHECK(maxDiff(l.left, l.right) == 0.0);
}

namespace {

/// SIXTEEN HELD NOTES THROUGH LANES WITH THESE COUNTS: how many sound at the end, and how many of the sixteen fundamentals are heard.
int soundingAt(const std::array<int, 4>& counts, const std::array<bool, 4>& poly = { true, true, true, true }, int* heard = nullptr) {
	Road r;
	r.held = 24576;
	r.released = 0;
	r.notes.clear();
	for (int k = 0; k < 16; ++k) {
		r.noteAt.push_back({ 256, 40 + 2 * k }); // after a block that lets the lanes' Counts land
	}
	for (size_t i = 0; i < 4; ++i) {
		r.stackLane[i].set = true;
		r.stackLane[i].count = counts[i];
		r.stackLane[i].poly = poly[i];
		r.stackLane[i].level = 0.25f;
	}
	int sounding = -1;
	r.sounding = &sounding;
	const Heard h = throughTheSynth(r);
	if (heard != nullptr) {
		*heard = 0;
		std::array<double, 16> e {};
		double top = 0.0;
		for (int k = 0; k < 16; ++k) {
			e[static_cast<size_t>(k)] = toneEnergy(h.left, h.left.size() - 8192, 8192, keyHz(40 + 2 * k));
			top = std::max(top, e[static_cast<size_t>(k)]);
		}
		for (int k = 0; k < 16; ++k) {
			*heard += e[static_cast<size_t>(k)] > 0.01 * top ? 1 : 0;
		}
	}
	return sounding;
}

} // namespace

TEST_CASE("fm stack: the note limit is the parts budget over the sum of the lanes' Counts, clamped to the Voice Count: 1/1/7/3 sounds 8 of 16, 8/8/8/8 sounds 3, all ones as before; a Poly-off lane costs its Count and plays its stack") {
	int heard = 0;
	CHECK(soundingAt({ 1, 1, 1, 1 }, { true, true, true, true }, &heard) == 16);
	CHECK(heard == 16);
	CHECK(soundingAt({ 1, 1, 7, 3 }, { true, true, true, true }, &heard) == 8); // 96 / 11
	CHECK(heard == 8);
	CHECK(soundingAt({ 8, 8, 8, 8 }) == 3); // 96 / 32
	CHECK(soundingAt({ 8, 8, 8, 8 }, { false, true, true, true }) == 3); // 96 / 32: a Poly-off lane costs its Count too, as it plays its stack
	CHECK(soundingAt({ 1, 1, 1, 1 }, { false, true, true, true }) == 16); // as all ones
	// THE FM RACK'S OWN ANSWER, by value.
	CHECK(feathers::fmVoiceLimit(16, 11) == 8);
	CHECK(feathers::fmVoiceLimit(16, 32) == 3);
	CHECK(feathers::fmVoiceLimit(16, 4) == 16);
	CHECK(feathers::fmVoiceLimit(16, 0) == 16);
	CHECK(feathers::fmVoiceLimit(5, 4) == 5);
}

TEST_CASE("fm stack: a Poly-off lane with Count 8 plays its stack: a tone at each edge of the fan, as the same lane with Poly on does") {
	Road off = oneSine(8, 50.0f, 0.0f);
	off.stackLane[0].poly = false;
	const Heard a = throughTheSynth(off);
	Road on = oneSine(8, 50.0f, 0.0f);
	const Heard b = throughTheSynth(on);
	const size_t from = 96000;
	for (const int part : { 0, 7 }) {
		CAPTURE(part);
		const double hz = partHz(440.0, part, 8, 50.0);
		const double edgeOn = toneEnergy(b.left, from, kWin, hz);
		const double edgeOff = toneEnergy(a.left, from, kWin, hz);
		REQUIRE(edgeOn > 1.0e-6); // the control: the part is heard with Poly on
		CHECK(edgeOff > 0.5 * edgeOn); // and with Poly off (the old rule played one part at the note and none here)
		CHECK(edgeOff == doctest::Approx(edgeOn).epsilon(0.05));
	}
}

TEST_CASE("fm stack: Count 1 with Detune and Spread set is bit-identical to a patch without them, and Count changes allocate nothing on the audio thread") {
	Road plain = oneSine(1, 10.0f, 0.0f, 57, 16384);
	Road odd = oneSine(1, 50.0f, 0.9f, 57, 16384);
	odd.countFrom = 0;
	odd.stackAt = { { 4096, 0, 1, 33.0f, 0.5f }, { 8192, 0, 5, 20.0f, 0.7f }, { 12288, 0, 2, 5.0f, 0.0f } };
	const Heard a = throughTheSynth(plain);
	const Heard b = throughTheSynth(odd);
	CHECK(maxDiff(a.left, b.left) == 0.0);
	CHECK(maxDiff(a.right, b.right) == 0.0);
	CHECK(b.allocs == 0);
}

//------------------------------------------------------------------------------------------------//
// STEREO LEVEL: a stereo route into an FM oscillator's Level gives the two ears their own levels.    //
//------------------------------------------------------------------------------------------------//

namespace {

/// THE PAIR ROAD with lane B a Wavetable at Level `base` (the modulator of A, and in the mix), a Stereo tool in the lane whose Split is routed to that Level at `amount`.
Road levelRoad(float amount, float base = 0.6f) {
	Road r = pairRoad(0.0f);
	r.wtB = true;
	r.bLevel = base;
	r.splitInB = true;
	r.splitAmount = amount;
	return r;
}

/// THE TWO LEVELS THE ROUTE GIVES (the Split's unit pair, +1 left and -1 right), by the device SDK's own landing rule: base plus amount times the source times the control's span.
std::pair<float, float> earLevels(float base, float amount) {
	const device::ParamDesc& p = fx::fmsource::kDescriptor.params[static_cast<size_t>(fx::fmsource::Param::Level)];
	const double span = device::routeSpanOf(p);
	return { static_cast<float>(device::withRouteOffset(p, static_cast<double>(base), static_cast<double>(amount) * 1.0 * span)),
	         static_cast<float>(device::withRouteOffset(p, static_cast<double>(base), static_cast<double>(amount) * -1.0 * span)) };
}

/// THE WAVETABLE B ALONE at level 1, A silent: what lane B puts in the mix per unit of level.
Heard unitB(int eqLanes = 0) {
	Road r = levelRoad(0.0f, 1.0f);
	r.splitInB = false;
	r.aLevel = 0.0f;
	r.eqLanes = eqLanes;
	return throughTheSynth(r);
}

} // namespace

TEST_CASE("stereo level: a stereo route into the Wavetable's Level gives each ear its own level — L and R are the renders at the two resolved levels, restated — and the chunk is stereo") {
	const auto [wantL, wantR] = earLevels(0.6f, 0.3f);
	REQUIRE(wantL > wantR);
	const Heard h = throughTheSynth(levelRoad(0.3f));
	Road staticL = levelRoad(0.0f, wantL);
	staticL.splitInB = false;
	Road staticR = levelRoad(0.0f, wantR);
	staticR.splitInB = false;
	const Heard refL = throughTheSynth(staticL);
	const Heard refR = throughTheSynth(staticR);
	const double peak = peakOf(h.left, 2048);
	REQUIRE(peak > 0.05);
	MESSAGE("levels " << wantL << " / " << wantR << ": max|L - render(L level)| " << maxDiff(h.left, refL.left) << ", max|R - render(R level)| " << maxDiff(h.right, refR.left) << ", max|L-R| " << maxDiff(h.left, h.right));
	CHECK(maxDiff(h.left, refL.left) <= 1.0e-6 * peak);
	CHECK(maxDiff(h.right, refR.left) <= 1.0e-6 * peak);
	CHECK(maxDiff(h.left, h.right, 2048) > 0.05 * peak); // NOT VACUOUS: the ears differ
	CHECK(countTrue(h.stereoChunk, 0, h.stereoChunk.size()) == h.stereoChunk.size());
}

TEST_CASE("stereo level: the receiver of that lane is unchanged — what moves between two routes is the Wavetable's own share of the mix, in each ear") {
	const auto [l1, r1] = earLevels(0.6f, 0.1f);
	const auto [l2, r2] = earLevels(0.6f, 0.4f);
	const Heard a = throughTheSynth(levelRoad(0.1f));
	const Heard b = throughTheSynth(levelRoad(0.4f));
	const Heard unit = unitB();
	const double peak = peakOf(a.left, 2048);
	REQUIRE(peakOf(unit.left, 2048) > 0.05);
	double dl = 0.0, dr = 0.0;
	for (size_t i = 0; i < a.left.size(); ++i) {
		dl = std::max(dl, static_cast<double>(std::abs((a.left[i] - b.left[i]) - (l1 - l2) * unit.left[i])));
		dr = std::max(dr, static_cast<double>(std::abs((a.right[i] - b.right[i]) - (r1 - r2) * unit.left[i])));
	}
	MESSAGE("receiver: left residual " << dl << ", right residual " << dr << " (peak " << peak << ")");
	CHECK(dl <= 2.0e-5 * peak);
	CHECK(dr <= 2.0e-5 * peak);
}

TEST_CASE("stereo level: with no stereo route the voices keep the mono road in every chunk and nothing allocates; a route at amount 0 is no route") {
	Road none = levelRoad(0.0f);
	none.splitInB = false;
	none.countFrom = 1024;
	const Heard h = throughTheSynth(none);
	Road zero = levelRoad(0.0f); // the tool and its route are there at amount 0
	const Heard z = throughTheSynth(zero);
	REQUIRE(peakOf(h.left) > 0.05);
	CHECK(countTrue(h.stereoChunk, 0, h.stereoChunk.size()) == 0u);
	CHECK(countTrue(z.stereoChunk, 0, z.stereoChunk.size()) == 0u);
	CHECK(maxDiff(h.left, h.right) == 0.0);
	CHECK(h.allocs == 0);
	CHECK(maxDiff(z.left, z.right) == 0.0); // the tool and its zero route leave the mono road, and what they add to the level is a rounding of it (one ulp of the level at most)
	CHECK(maxDiff(h.left, z.left) <= 1.0e-6 * peakOf(h.left));
#if FEATHERS_PINNED_PLATFORM
	// THE MONO ROAD'S SAMPLES for this road, as the kernel rendered them before a slot had a level for each ear (the mono road does not touch the new code).
	MESSAGE("wavetable pair road, no route: hash " << fnv(h));
	// THE VALUE BESIDE THE PIN. The built-in tables went from a 0.9 peak to full scale, so this road's bits moved. The road itself is not linear in the table (A takes B as a phase modulation), so the scale is read where it is: the Wavetable alone at level 1 (`unitB`) is linear in the table, and its peak and RMS here, taken before the change (peak 0.694882, RMS 0.489096 at 0.9) and divided by 0.9, are what it renders now. The bound is the six figures those numbers were written to (1e-5 relative); a table scaled in part would miss it.
	{
		const Heard u = unitB();
		double e = 0.0;
		for (size_t i = 0; i < u.left.size(); ++i) {
			e += static_cast<double>(u.left[i]) * static_cast<double>(u.left[i]);
		}
		CHECK(peakOf(u.left) == doctest::Approx(0.694882 / 0.9).epsilon(1.0e-5));
		CHECK(std::sqrt(e / static_cast<double>(u.left.size())) == doctest::Approx(0.489096 / 0.9).epsilon(1.0e-5));
	}
	CHECK(fnv(h) == 3759560298832239695ull);
#endif
}

TEST_CASE("stereo level: the route taken away, the stereo road stays for the hangover, the ears meet at the base level, and then the chunk is mono again") {
	Road road = levelRoad(0.3f);
	road.splitAt = { { 4096, 0.0f } };
	const Heard h = throughTheSynth(road);
	Road base = levelRoad(0.0f);
	base.splitInB = false;
	const Heard ref = throughTheSynth(base);
	const size_t block = 64;
	const size_t hang = static_cast<size_t>(feathers::fmx::kRampMaxHost + feathers::fmx::kMaxHost);
	const size_t calls = (hang + block - 1) / block;
	CHECK(countTrue(h.stereoChunk, 0, 4096 / block) == 4096 / block);
	CHECK(countTrue(h.stereoChunk, 4096 / block, 4096 / block + calls) == calls);
	CHECK(countTrue(h.stereoChunk, 4096 / block + calls, h.stereoChunk.size()) == 0u);
	const double peak = peakOf(h.left, 2048);
	// AFTER THE RAMP BOTH EARS ARE THE RENDER AT THE BASE LEVEL, exactly as a patch that never had the route.
	const size_t settled = 4096 + 1024 + 64; // the control reaches the voice within a chunk or two, and its ramp is as long as it was since the last change
	CHECK(maxDiff(h.left, ref.left, settled) <= 1.0e-6 * peak);
	CHECK(maxDiff(h.right, ref.left, settled) <= 1.0e-6 * peak);
	// AND THE RIGHT EAR NEVER STEPS ON THE WAY: its largest step is the steady one's.
	const double steady = maxStep(ref.left, 1024, 4096);
	CHECK(maxStep(h.right, 4090, 4096 + static_cast<size_t>(hang) + 256) <= 1.1 * steady);
}

TEST_CASE("stereo level: a route that appears mid-note allocates nothing on the audio thread, and the chunk turns stereo on that block") {
	Road road = levelRoad(0.0f);
	road.splitAt = { { 4096, 0.3f } };
	road.countFrom = 1024;
	const Heard h = throughTheSynth(road);
	CHECK(h.allocs == 0);
	CHECK(countTrue(h.stereoChunk, 0, 4096 / 64) == 0u);
	CHECK(countTrue(h.stereoChunk, 4096 / 64, h.stereoChunk.size()) == h.stereoChunk.size() - 4096 / 64);
	CHECK(maxDiff(h.left, h.right, 4096 + 2048) > 0.02); // and the ears have parted
}

TEST_CASE("stereo level: a lane with a device after its source keeps both ears' levels through the device (the chunk is stereo), and its FM send is the oscillator's own signal, before any level") {
	const auto [wantL, wantR] = earLevels(0.6f, 0.3f);
	Road road = levelRoad(0.3f);
	road.eqLanes = 2; // a flat EQ after lane B's Wavetable
	const Heard h = throughTheSynth(road);
	Road staticL = levelRoad(0.0f, wantL);
	staticL.splitInB = false;
	staticL.eqLanes = 2;
	const Heard refL = throughTheSynth(staticL);
	const Heard unit = unitB(2);
	const double peak = peakOf(h.left, 2048);
	REQUIRE(peak > 0.05);
	REQUIRE(peakOf(unit.left, 2048) > 0.05);
	// THE LEFT EAR is the render at the left level. THE RIGHT EAR is that render with B's own share moved to the right level: A hears B's own signal ahead of the lane's devices and ahead of any level, so A is what it
	// is in both ears.
	double dl = 0.0, dr = 0.0;
	for (size_t i = 0; i < h.left.size(); ++i) {
		dl = std::max(dl, static_cast<double>(std::abs(h.left[i] - refL.left[i])));
		dr = std::max(dr, static_cast<double>(std::abs(h.right[i] - (refL.left[i] - (wantL - wantR) * unit.left[i]))));
	}
	MESSAGE("staged lane: left residual " << dl << ", right residual " << dr << " (peak " << peak << ")");
	CHECK(dl <= 1.0e-5 * peak);
	CHECK(dr <= 1.0e-5 * peak);
	CHECK(maxDiff(h.left, h.right, 2048) > 0.02 * peak);
	CHECK(countTrue(h.stereoChunk, 0, h.stereoChunk.size()) == h.stereoChunk.size());
}

TEST_CASE("stereo level: a patch with the stereo route, saved and loaded into a fresh bridge and synth, plays the same two ears") {
	Road road = levelRoad(0.3f);
	Road loaded = road;
	loaded.reload = true;
	const Heard a = throughTheSynth(road);
	const Heard b = throughTheSynth(loaded);
	REQUIRE(maxDiff(a.left, a.right, 2048) > 0.02);
	CHECK(maxDiff(a.left, b.left) == 0.0);
	CHECK(maxDiff(a.right, b.right) == 0.0);
	CHECK(a.stereoChunk == b.stereoChunk);
}

TEST_CASE("stereo level: the Oscillator's Level takes the same route: L and R are the renders at the two resolved levels") {
	const device::ParamDesc& p = fx::fmsource::kDescriptor.params[static_cast<size_t>(fx::fmsource::Param::Level)];
	REQUIRE(p.stereo);
	Road road = pairRoad(0.0f);
	road.bOscLevel = 0.6f;
	road.splitInB = true;
	road.splitAmount = 0.3f;
	const Heard h = throughTheSynth(road);
	const double span = device::routeSpanOf(p);
	const auto wantL = static_cast<float>(device::withRouteOffset(p, 0.6, 0.3 * span));
	const auto wantR = static_cast<float>(device::withRouteOffset(p, 0.6, -0.3 * span));
	Road staticL = pairRoad(0.0f);
	staticL.bOscLevel = wantL;
	Road staticR = pairRoad(0.0f);
	staticR.bOscLevel = wantR;
	const Heard refL = throughTheSynth(staticL);
	const Heard refR = throughTheSynth(staticR);
	const double peak = peakOf(h.left, 2048);
	REQUIRE(peak > 0.05);
	CHECK(maxDiff(h.left, refL.left) <= 1.0e-6 * peak);
	CHECK(maxDiff(h.right, refR.left) <= 1.0e-6 * peak);
	CHECK(maxDiff(h.left, h.right, 2048) > 0.05 * peak);
}

//------------------------------------------------------------------------------------------------//
// STEREO RE-RENDER CONTROLS: a stereo route into Position, a phase warp's Amount or the shape mix    //
// makes the oscillator render once for each ear.                                                      //
//------------------------------------------------------------------------------------------------//

namespace {

int warpIndexOf(const char* name) {
	for (int i = 0; i < fx::fmsource::kWarpTypeCount; ++i) {
		if (std::string(fx::fmsource::kWarpTypes[static_cast<size_t>(i)].name) == name) {
			return i;
		}
	}
	return -1;
}

/// THE TWO VALUES A UNIT SPLIT GIVES A CONTROL (+1 left, -1 right), by the SDK's own landing rule.
std::pair<float, float> earValues(const device::ParamDesc& p, float base, float amount) {
	const double span = device::routeSpanOf(p);
	return { static_cast<float>(device::withRouteOffset(p, static_cast<double>(base), static_cast<double>(amount) * span)),
	         static_cast<float>(device::withRouteOffset(p, static_cast<double>(base), -static_cast<double>(amount) * span)) };
}

const device::ParamDesc& wtDesc(fx::fmsource::Param p) { return fx::fmsource::kDescriptor.params[static_cast<size_t>(p)]; }

/// THE PAIR ROAD with lane B a Wavetable (the modulator of A and in the mix), a Split routed to its Position at `amount` about `base`.
Road positionRoad(float amount, float base = 0.5f) {
	Road r = pairRoad(0.0f);
	r.wtB = true;
	r.bLevel = 0.6f;
	r.bPosition = base;
	r.splitInB = true;
	r.bTarget = static_cast<int>(fx::fmsource::Param::Position);
	r.splitAmount = amount;
	return r;
}

Road positionStatic(float position) {
	Road r = positionRoad(0.0f, position);
	r.splitInB = false;
	return r;
}

/// THE SAME with a Bend warp on the Wavetable, its Amount the routed control.
Road warpRoad(float amount, float base = 0.4f) {
	Road r = pairRoad(0.0f);
	r.wtB = true;
	r.bLevel = 0.6f;
	r.bWarpType = warpIndexOf("Bend");
	r.bWarpAmount = base;
	r.splitInB = true;
	r.bTarget = static_cast<int>(fx::fmsource::Param::Warp1Amount);
	r.splitAmount = amount;
	return r;
}

Road warpStatic(float amountValue) {
	Road r = warpRoad(0.0f, amountValue);
	r.splitInB = false;
	return r;
}

void checkEarsByValue(const char* what, const Road& routed, const Road& left, const Road& right) {
	INFO(what);
	const Heard h = throughTheSynth(routed);
	const Heard refL = throughTheSynth(left);
	const Heard refR = throughTheSynth(right);
	const double peak = peakOf(h.left, 2048);
	REQUIRE(peak > 0.05);
	const double dl = maxDiff(h.left, refL.left);
	const double dr = maxDiff(h.right, refR.left);
	MESSAGE(what << ": max|L - render(left value)| " << dl << ", max|R - render(right value)| " << dr << ", max|L-R| " << maxDiff(h.left, h.right) << " (peak " << peak << ")");
	CHECK(dl <= 1.0e-5 * peak);
	CHECK(dr <= 1.0e-5 * peak);
	CHECK(maxDiff(h.left, h.right, 2048) > 0.05 * peak); // not vacuous: the ears differ
	CHECK(countTrue(h.stereoChunk, 0, h.stereoChunk.size()) == h.stereoChunk.size());
}

} // namespace

// ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------
// MEASUREMENT (prints, asserts little): what happens to sixteen held notes when a lane's Count is raised and the FM note limit falls.
// ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------

namespace {

struct StealRun {
	Heard heard;
	std::vector<int> alive, stealing, sounding; // per block: voices not Idle, in the Stealing stage, and sounding
	std::vector<int> evaluations; // per block: sum over live voices of the parts each runs (held voices keep their count)
	std::vector<std::vector<int>> keysAlive; // per block: the keys of voices that are neither Idle nor Stealing
};

StealRun stealRun(int lanes, int toCount, bool change, int block = 64) {
	Road r;
	r.block = block;
	r.held = 49152;
	r.released = 0;
	for (int k = 15; k >= 0; --k) {
		r.notes.push_back(40 + 2 * k); // descending: the OLDEST is the highest key, the lowest key is the newest
	}
	for (size_t i = 0; i < 4; ++i) {
		r.stackLane[i].set = true;
		r.stackLane[i].level = 0.25f;
	}
	if (change) {
		for (int i = 0; i < lanes; ++i) {
			r.stackAt.push_back({ 16384, static_cast<size_t>(i), toCount, 10.0f, 0.0f });
		}
	}
	StealRun out;
	r.perBlock = [&](feathers::Synth& synth, int) {
		int alive = 0, stealing = 0;
		std::vector<int> keys;
		for (int v = 0; v < feathers::kVoiceSlots; ++v) {
			const auto stage = synth.voiceStageForTest(v);
			if (stage != feathers::Voice::Stage::Idle) {
				++alive;
			}
			if (stage == feathers::Voice::Stage::Stealing) {
				++stealing;
			}
			else if (stage != feathers::Voice::Stage::Idle) {
				keys.push_back(synth.voiceKeyForTest(v));
			}
		}
		out.alive.push_back(alive);
		out.stealing.push_back(stealing);
		out.sounding.push_back(synth.soundingVoiceCount());
		out.keysAlive.push_back(keys);
	};
	out.heard = throughTheSynth(r);
	return out;
}

double rmsDb(const std::vector<float>& x, size_t from, size_t n) {
	double s = 0.0;
	for (size_t i = from; i < from + n && i < x.size(); ++i) {
		s += static_cast<double>(x[i]) * static_cast<double>(x[i]);
	}
	return 10.0 * std::log10(s / static_cast<double>(n) + 1.0e-20);
}

} // namespace

TEST_CASE("stereo re-render: a stereo route into the Wavetable's Position gives each ear the render at its own Position, and the lane that takes it by PM hears the left ear's in the left and the right's in the right (Width 0)") {
	const auto [l, r] = earValues(wtDesc(fx::fmsource::Param::Position), 0.5f, 0.3f);
	REQUIRE(l > r);
	checkEarsByValue("position", positionRoad(0.3f), positionStatic(l), positionStatic(r));
}

TEST_CASE("stereo re-render: a stereo route into a Wavetable warp's Amount (a phase warp) gives each ear the render at its own Amount, the receiver following") {
	REQUIRE(warpIndexOf("Bend") > 0);
	const auto [l, r] = earValues(wtDesc(fx::fmsource::Param::Warp1Amount), 0.4f, 0.3f);
	REQUIRE(l > r);
	checkEarsByValue("warp amount", warpRoad(0.3f), warpStatic(l), warpStatic(r));
}

TEST_CASE("stereo re-render: the route taken away, the stereo road stays for the hangover and the ears meet; a route that appears mid-note allocates nothing and its right ear steps no more than the two renders' own steps") {
	const auto [l, r] = earValues(wtDesc(fx::fmsource::Param::Position), 0.5f, 0.3f);
	const Heard base = throughTheSynth(positionStatic(0.5f));
	const Heard refL = throughTheSynth(positionStatic(l));
	const Heard refR = throughTheSynth(positionStatic(r));
	const size_t block = 64;
	const size_t hang = static_cast<size_t>(feathers::fmx::kRampMaxHost + feathers::fmx::kMaxHost);
	const size_t calls = (hang + block - 1) / block;
	// REMOVED
	Road gone = positionRoad(0.3f);
	gone.splitAt = { { 4096, 0.0f } };
	const Heard g = throughTheSynth(gone);
	CHECK(countTrue(g.stereoChunk, 0, 4096 / block) == 4096 / block);
	CHECK(countTrue(g.stereoChunk, 4096 / block, 4096 / block + calls) == calls);
	CHECK(countTrue(g.stereoChunk, 4096 / block + calls, g.stereoChunk.size()) == 0u);
	const double peak = peakOf(g.left, 2048);
	// THE POSITION MOVES THROUGH THE FRAMES BETWEEN THE TWO ENDS, and a frame between can be sharper than either end: the steps to hold the right ear to are the steadiest render's at several Positions in the span.
	double own = std::max(maxStep(refL.left, 1024, 4096), maxStep(refR.left, 1024, 4096));
	for (int k = 0; k <= 12; ++k) {
		own = std::max(own, maxStep(throughTheSynth(positionStatic(0.2f + 0.05f * static_cast<float>(k))).left, 1024, 4096));
	}
	const size_t settled = 4096 + 2048; // the ramp is as long as it was since the last change, after the control reaches the voice; a Position still moving is a wave still moving
	CHECK(maxDiff(g.left, base.left, settled) <= 1.0e-5 * peak);
	CHECK(maxDiff(g.right, base.left, settled) <= 1.0e-5 * peak);
	CHECK(maxStep(g.right, 4090, 4096 + hang + 256) <= 1.1 * own);
	// APPEARING
	Road came = positionRoad(0.0f);
	came.splitAt = { { 4096, 0.3f } };
	came.countFrom = 1024;
	const Heard c = throughTheSynth(came);
	CHECK(c.allocs == 0);
	CHECK(countTrue(c.stereoChunk, 0, 4096 / block) == 0u);
	CHECK(countTrue(c.stereoChunk, 4096 / block, c.stereoChunk.size()) == c.stereoChunk.size() - 4096 / block);
	MESSAGE("steps: own " << own << ", appearing right ear " << maxStep(c.right, 4090, 4096 + 1400));
	CHECK(maxStep(c.right, 4090, 4096 + 1400) <= 1.1 * own);
	CHECK(maxDiff(c.left, c.right, 4096 + 2048) > 0.02 * peak);
}

TEST_CASE("stereo re-render: a lane with a device after its source keeps both ears through the device, and the oscillator's FM send (its own signal, ahead of the lane's devices) is two-eared too") {
	const auto [l, r] = earValues(wtDesc(fx::fmsource::Param::Position), 0.5f, 0.3f);
	Road routed = positionRoad(0.3f);
	routed.eqLanes = 2; // a flat EQ after lane B's Wavetable
	const Heard h = throughTheSynth(routed);
	Road staticL = positionStatic(l);
	staticL.eqLanes = 2;
	Road staticR = positionStatic(r);
	staticR.eqLanes = 2;
	const Heard refL = throughTheSynth(staticL);
	const Heard refR = throughTheSynth(staticR);
	const double peak = peakOf(h.left, 2048);
	REQUIRE(peak > 0.05);
	// A NATIVE OSCILLATOR'S SEND IS ITS OWN OUTPUT AHEAD OF EVERYTHING IN ITS LANE (`classifyLane`: `SendPath::Native`), so the lane's devices change what the lane adds to the mix and not what the receiver hears: each ear is the render at that ear's Position, receiver and device included.
	MESSAGE("lane with a device, position: max|L - refL| " << maxDiff(h.left, refL.left) << ", max|R - refR| " << maxDiff(h.right, refR.left) << " (peak " << peak << ")");
	CHECK(maxDiff(h.left, refL.left) <= 1.0e-5 * peak);
	CHECK(maxDiff(h.right, refR.left) <= 1.0e-5 * peak);
	CHECK(maxDiff(h.left, h.right, 2048) > 0.05 * peak);
}

TEST_CASE("stereo re-render: what a note costs, by the budget rule: a stereo Position doubles its lane and the lane that takes from it, a stereo Level alone doubles nothing, and the note limit follows") {
	const auto limit = [](int parts) { return fmVoiceLimit(16, parts); };
	const auto run = [&](Road road) {
		road.notes.clear();
		for (int k = 0; k < 16; ++k) {
			road.notes.push_back(40 + 2 * k);
		}
		road.held = 24000;
		int sounding = -1;
		road.sounding = &sounding;
		const Heard h = throughTheSynth(road);
		return std::pair<int, int> { h.fmParts, sounding };
	};
	// B has a stack of three; A (an Oscillator, one part) takes from it by PM.
	Road none = positionRoad(0.0f);
	none.splitInB = false;
	none.bCount = 3;
	Road position = positionRoad(0.3f);
	position.bCount = 3;
	Road level = positionRoad(0.3f);
	level.bCount = 3;
	level.bTarget = -1;
	const auto [plainParts, plainSounding] = run(none);
	const auto [posParts, posSounding] = run(position);
	const auto [levelParts, levelSounding] = run(level);
	MESSAGE("parts per note and notes sounding with 16 held: no route " << plainParts << "/" << plainSounding << ", Position " << posParts << "/" << posSounding << ", Level " << levelParts << "/" << levelSounding);
	CHECK(plainParts == 1 + 3);
	CHECK(plainSounding == limit(4));
	CHECK(levelParts == 1 + 3); // one render at two gains: no more
	CHECK(levelSounding == limit(4));
	CHECK(posParts == 2 * 3 + 2 * 1); // B's three parts twice, and A, which takes from it, twice
	CHECK(posSounding == limit(8));
	CHECK(posSounding < plainSounding); // not vacuous
}

TEST_CASE("stereo re-render: a patch with a stereo route into Position, saved and loaded into a fresh bridge and synth, plays the same two ears") {
	Road road = positionRoad(0.3f);
	Road loaded = road;
	loaded.reload = true;
	const Heard a = throughTheSynth(road);
	const Heard b = throughTheSynth(loaded);
	REQUIRE(maxDiff(a.left, a.right, 2048) > 0.02);
	CHECK(maxDiff(a.left, b.left) == 0.0);
	CHECK(maxDiff(a.right, b.right) == 0.0);
	CHECK(a.stereoChunk == b.stereoChunk);
}

TEST_CASE("stereo re-render: the Oscillator's shape controls and warp Amounts take the same route: each ear is the render at its own value, the receiver following") {
	namespace fsrc = feathers::fx::fmsource;
	const device::ParamDesc& saw = fsrc::kDescriptor.params[static_cast<size_t>(fsrc::Param::Saw)];
	const device::ParamDesc& amount = fsrc::kDescriptor.params[static_cast<size_t>(fsrc::Param::Warp1Amount)];
	REQUIRE(saw.stereo);
	REQUIRE(amount.stereo);
	{ // THE SAW SHARE
		const auto [l, r] = earValues(saw, 0.2f, 0.4f);
		const auto build = [](float sawShare, bool routed, float routeAmount) {
			Road road = pairRoad(0.0f);
			road.bOscLevel = 0.6f;
			road.bSaw = sawShare;
			road.splitInB = routed;
			road.bTarget = static_cast<int>(fsrc::Param::Saw);
			road.splitAmount = routeAmount;
			return road;
		};
		checkEarsByValue("oscillator saw share", build(0.2f, true, 0.4f), build(l, false, 0.0f), build(r, false, 0.0f));
	}
	{ // A PHASE WARP's AMOUNT
		const auto [l, r] = earValues(amount, 0.4f, 0.3f);
		const auto build = [](float value, bool routed, float routeAmount) {
			Road road = pairRoad(0.0f);
			road.bOscLevel = 0.6f;
			road.bWarpType = warpIndexOf("Bend");
			road.bWarpAmount = value;
			road.splitInB = routed;
			road.bTarget = static_cast<int>(fsrc::Param::Warp1Amount);
			road.splitAmount = routeAmount;
			return road;
		};
		checkEarsByValue("oscillator warp amount", build(0.4f, true, 0.3f), build(l, false, 0.0f), build(r, false, 0.0f));
	}
}

TEST_CASE("stereo re-render: a stereo route into a PM warp's Amount gives one depth for both ears: L equals R exactly, it costs no more, and it does not ask for a stereo chunk") {
	namespace fsrc = feathers::fx::fmsource;
	const device::ParamDesc& amount = fsrc::kDescriptor.params[static_cast<size_t>(fsrc::Param::Warp1Amount)];
	REQUIRE(amount.stereo);
	const auto [l, r] = earValues(amount, 0.2f, 0.1f);
	REQUIRE(l != r); // the route does give the control two values
	Road routed = pairRoad(0.0f);
	routed.splitOnA = true;
	routed.splitAmountA = 0.1f;
	routed.countFrom = 1024;
	const Heard h = throughTheSynth(routed);
	Road left = pairRoad(0.0f);
	left.pairAmount = l; // the PM at the left value, in both ears
	const Heard ref = throughTheSynth(left);
	const Heard plain = throughTheSynth(pairRoad(0.0f));
	const double peak = peakOf(h.left, 2048);
	REQUIRE(peak > 0.05);
	CHECK(maxDiff(h.left, h.right) == 0.0); // the right ear takes the left index
	CHECK(maxDiff(h.left, ref.left) <= 1.0e-6 * peak);
	CHECK(maxDiff(h.left, plain.left, 2048) > 0.02 * peak); // not vacuous: the route moves the PM (the left value is not the base)
	CHECK(countTrue(h.stereoChunk, 0, h.stereoChunk.size()) == 0u); // no stereo chunk asked for what cannot be played
	CHECK(h.fmParts == plain.fmParts); // and no lane doubled
	CHECK(h.allocs == 0);
}

TEST_CASE("MEASURE fm steal: sixteen held notes, a lane's Count raised from 1 (to 8 on lane A: limit 16 -> 8; to 8 on all four: limit 16 -> 3)") {
	const int blocks64 = 64;
	for (const int lanes : { 1, 4 }) {
		const char* label = lanes == 1 ? "lane A to 8 (limit 8)" : "all four to 8 (limit 3)";
		const StealRun on = stealRun(lanes, 8, true);
		const StealRun off = stealRun(lanes, 8, false);
		const size_t at = 16384 / static_cast<size_t>(blocks64);
		MESSAGE("== " << label);
		// WHEN AND HOW MANY: per block from the change.
		std::string line;
		for (size_t b = at - 1; b < at + 14 && b < on.alive.size(); ++b) {
			line += "[b" + std::to_string(static_cast<int>(b) - static_cast<int>(at)) + " sounding " + std::to_string(on.sounding[b]) + " stealing " + std::to_string(on.stealing[b]) + " alive " + std::to_string(on.alive[b]) + "] ";
		}
		MESSAGE(line);
		// WHICH: keys alive at the end against the held ones (descending order of strike: 70 first).
		std::string kept, gone;
		const std::vector<int>& end = on.keysAlive.back();
		for (int k = 0; k < 16; ++k) {
			const int key = 40 + 2 * k;
			(std::find(end.begin(), end.end(), key) != end.end() ? kept : gone) += std::to_string(key) + " ";
		}
		MESSAGE("kept: " << kept << " | stolen: " << gone);
		// THE OUTPUT AROUND THE EVENT: the largest step, and the 5 ms level (240 samples) before and in the 5 ms windows after, in dB.
		const size_t ev = 16384;
		const double stepBefore = maxStep(on.heard.left, ev - 8192, ev);
		const double stepAfter = maxStep(on.heard.left, ev, ev + 4096);
		const double stepControl = maxStep(off.heard.left, ev, ev + 4096);
		MESSAGE("largest step before " << stepBefore << ", after " << stepAfter << " (same span with no change: " << stepControl << "), peak before " << peakOf(on.heard.left, ev - 8192, ev) << " after " << peakOf(on.heard.left, ev, ev + 4096));
		std::string levels;
		for (int w = -2; w < 8; ++w) {
			levels += std::to_string(rmsDb(on.heard.left, static_cast<size_t>(static_cast<int>(ev) + w * 240), 240)) + " ";
		}
		MESSAGE("RMS dB per 5 ms window from -10 ms: " << levels);
		double worstJump = 0.0;
		for (int w = 0; w < 40; ++w) {
			worstJump = std::max(worstJump, std::abs(rmsDb(on.heard.left, ev + static_cast<size_t>(w) * 240, 240) - rmsDb(on.heard.left, ev + static_cast<size_t>(w - 1) * 240, 240)));
		}
		double controlJump = 0.0;
		for (int w = 0; w < 40; ++w) {
			controlJump = std::max(controlJump, std::abs(rmsDb(off.heard.left, ev + static_cast<size_t>(w) * 240, 240) - rmsDb(off.heard.left, ev + static_cast<size_t>(w - 1) * 240, 240)));
		}
		MESSAGE("largest 5 ms level change in the 200 ms after: " << worstJump << " dB (the same span with no change, beating alone: " << controlJump << " dB); level 100 ms before " << rmsDb(on.heard.left, ev - 4800, 4800) << " dB, 100 ms after " << rmsDb(on.heard.left, ev + 4800, 4800) << " dB");
		// ARE THE REMAINING VOICES DISTURBED: the difference from the same run with no change, at each kept and each stolen fundamental, after the fades.
		std::vector<float> diff(on.heard.left.size());
		for (size_t i = 0; i < diff.size() && i < off.heard.left.size(); ++i) {
			diff[i] = on.heard.left[i] - off.heard.left[i];
		}
		double keptDiff = 0.0, goneDiff = 0.0;
		for (int k = 0; k < 16; ++k) {
			const int key = 40 + 2 * k;
			const double d = toneEnergy(diff, 20480, 16384, keyHz(key)), sg = toneEnergy(off.heard.left, 20480, 16384, keyHz(key));
			if (std::find(end.begin(), end.end(), key) != end.end()) {
				keptDiff = std::max(keptDiff, d / sg);
			}
			else {
				goneDiff = std::max(goneDiff, d / sg);
			}
		}
		MESSAGE("difference from no-change run, relative energy at kept fundamentals (worst) " << keptDiff << ", at stolen ones " << goneDiff);
		// CPU: evaluations a block = voices alive x the parts each runs (held notes keep their old count, so 4 lanes x 1 part each, the stealing ones included).
		MESSAGE("evaluations just before: " << on.alive[at - 1] * 4 << ", at the first block after: " << on.alive[at] * 4 << ", peak over the run: " << *std::max_element(on.alive.begin(), on.alive.end()) * 4 << " (budget 96)");
	}
}

// ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------
// THE LIVE-COST BUDGET: a note is admitted against what the sounding voices cost (each at the cost its own note started with), a Count change alone steals nothing, and a falling Voice Count gives voices up 10 ms apart.
// ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------

namespace {

struct AdmitRun {
	Heard heard;
	std::vector<int> cost; // per block: the live voices' cost sum
	std::vector<std::vector<int>> keys; // per block: the keys of the voices that are neither Idle nor Stealing
	std::vector<int> stealing;
	std::vector<int> managed;
};

/// SIXTEEN HELD NOTES (struck at frame 256, the highest key first, so the oldest is the highest), the lanes' Counts changed at frame 24576, then `later` notes one every 2048 frames.
AdmitRun admitRun(const std::array<int, 4>& before, const std::array<int, 4>& after, bool changeCounts, const std::vector<int>& later, int frames = 49152) {
	Road r;
	r.block = 64;
	r.held = frames;
	r.released = 0;
	r.notes.clear();
	for (int k = 15; k >= 0; --k) {
		r.noteAt.push_back({ 256, 40 + 2 * k });
	}
	for (size_t i = 0; i < 4; ++i) {
		r.stackLane[i].set = true;
		r.stackLane[i].count = before[i];
		r.stackLane[i].level = 0.25f;
		if (changeCounts && after[i] != before[i]) {
			r.stackAt.push_back({ 24576, i, after[i], 10.0f, 0.0f });
		}
	}
	for (size_t n = 0; n < later.size(); ++n) {
		r.noteAt.push_back({ 32768 + 2048 * static_cast<int>(n), later[n] });
	}
	r.countFrom = 24576;
	AdmitRun out;
	r.perBlock = [&](feathers::Synth& synth, int) {
		std::vector<int> keys;
		int stealing = 0;
		for (int v = 0; v < feathers::kVoiceSlots; ++v) {
			const auto stage = synth.voiceStageForTest(v);
			if (stage == feathers::Voice::Stage::Stealing) {
				++stealing;
			}
			else if (stage != feathers::Voice::Stage::Idle) {
				keys.push_back(synth.voiceKeyForTest(v));
			}
		}
		std::sort(keys.begin(), keys.end());
		out.cost.push_back(synth.liveCostForTest());
		out.keys.push_back(keys);
		out.stealing.push_back(stealing);
		out.managed.push_back(synth.managedVoiceCount());
	};
	out.heard = throughTheSynth(r);
	return out;
}

/// THE RULE, RESTATED: the notes sounding after each new note, oldest first, when a note of cost `p` is admitted against `budget` with at most `voices` voices.
std::vector<int> admitModel(std::vector<std::pair<int, int>>& live, int key, int p, int budget, int voices) {
	const auto sum = [&] {
		int s = 0;
		for (const auto& v : live) {
			s += v.second;
		}
		return s;
	};
	while (!live.empty() && sum() + p > budget) {
		live.erase(live.begin());
	}
	while (static_cast<int>(live.size()) + 1 > voices) {
		live.erase(live.begin());
	}
	live.push_back({ key, p });
	std::vector<int> keys;
	for (const auto& v : live) {
		keys.push_back(v.first);
	}
	std::sort(keys.begin(), keys.end());
	return keys;
}

} // namespace

TEST_CASE("fm budget: a Count raised from 1 to 8 on lane A under sixteen held notes steals nothing: all sixteen sound, the same keys, the held notes' own sound, the cost sum stays 64, nothing allocates") {
	const AdmitRun on = admitRun({ 1, 1, 1, 1 }, { 8, 1, 1, 1 }, true, {});
	const AdmitRun off = admitRun({ 1, 1, 1, 1 }, { 8, 1, 1, 1 }, false, {});
	std::vector<int> all;
	for (int k = 0; k < 16; ++k) {
		all.push_back(40 + 2 * k);
	}
	const size_t at = 24576 / 64;
	for (size_t b = at - 2; b < on.keys.size(); ++b) {
		CAPTURE(b);
		CHECK(on.keys[b] == all);
		CHECK(on.stealing[b] == 0);
		CHECK(on.cost[b] == 64);
	}
	CHECK(on.heard.allocs == 0);
	// THE HELD NOTES ARE UNTOUCHED: the difference from the run with no change, relative to the signal, at every fundamental over the second after the change.
	std::vector<float> diff(on.heard.left.size());
	for (size_t i = 0; i < diff.size(); ++i) {
		diff[i] = on.heard.left[i] - off.heard.left[i];
	}
	double worst = 0.0;
	for (int k = 0; k < 16; ++k) {
		worst = std::max(worst, toneEnergy(diff, 28672, 16384, keyHz(40 + 2 * k)) / toneEnergy(off.heard.left, 28672, 16384, keyHz(40 + 2 * k)));
	}
	CAPTURE(worst);
	CHECK(worst < 1.0e-6);
	CHECK(maxDiff(on.heard.left, off.heard.left) == 0.0); // not a sample moved
}

TEST_CASE("fm budget: new notes after a Count raise are admitted one by one against the live sum: the sum is never over 96 in any block, and the notes sounding after each are the rule's, the oldest going first (lane A at 8, then all four at 8)") {
	for (const bool allFour : { false, true }) {
		CAPTURE(allFour);
		const std::array<int, 4> after = allFour ? std::array<int, 4> { 8, 8, 8, 8 } : std::array<int, 4> { 8, 1, 1, 1 };
		const int p = allFour ? 32 : 11;
		const std::vector<int> later = { 41, 43, 45, 47, 49, 51, 53 };
		const AdmitRun run = admitRun({ 1, 1, 1, 1 }, after, true, later);
		for (size_t b = 0; b < run.cost.size(); ++b) {
			CAPTURE(b);
			CHECK(run.cost[b] <= 96);
		}
		std::vector<std::pair<int, int>> live;
		for (int k = 15; k >= 0; --k) {
			live.push_back({ 40 + 2 * k, 4 });
		}
		for (size_t n = 0; n < later.size(); ++n) {
			const std::vector<int> want = admitModel(live, later[n], p, 96, 16);
			const size_t block = static_cast<size_t>(32768 + 2048 * static_cast<int>(n) + 2048 - 64) / 64; // just before the next note
			CAPTURE(n);
			CAPTURE(later[n]);
			CHECK(run.keys[block] == want);
		}
		CHECK(run.heard.allocs == 0);
	}
}

TEST_CASE("fm budget: a Count lowered under held notes steals nothing and the notes after it cost less: five held at Count 4 (7 each), lane A to 1, then notes of cost 4") {
	Road r;
	r.block = 64;
	r.held = 40960;
	r.released = 0;
	r.notes.clear();
	for (int k = 0; k < 5; ++k) {
		r.noteAt.push_back({ 256, 50 + 2 * k });
	}
	for (size_t i = 0; i < 4; ++i) {
		r.stackLane[i].set = true;
		r.stackLane[i].count = i == 0 ? 4 : 1;
		r.stackLane[i].level = 0.25f;
	}
	r.stackAt = { { 16384, 0, 1, 10.0f, 0.0f } };
	r.noteAt.push_back({ 24576, 71 });
	std::vector<int> cost;
	std::vector<int> managed;
	r.perBlock = [&](feathers::Synth& synth, int) {
		cost.push_back(synth.liveCostForTest());
		managed.push_back(synth.managedVoiceCount());
	};
	const Heard h = throughTheSynth(r);
	CHECK(h.allocs == 0);
	CHECK(cost[16000 / 64] == 5 * 7);
	CHECK(cost[24000 / 64] == 5 * 7); // nothing stolen by the change
	CHECK(managed[24000 / 64] == 5);
	CHECK(cost[32000 / 64] == 5 * 7 + 4); // the new note costs the lowered count
}

TEST_CASE("fm budget: the Voice Count lowered from 16 to 8 under sixteen held notes gives voices up one per 10 ms, the first at once, eight in about 80 ms, and the output steps stay within the chord's own") {
	Road r;
	r.block = 64;
	r.held = 32768;
	r.released = 0;
	r.notes.clear();
	for (int k = 15; k >= 0; --k) {
		r.noteAt.push_back({ 256, 40 + 2 * k });
	}
	for (size_t i = 0; i < 4; ++i) {
		r.stackLane[i].set = true;
		r.stackLane[i].level = 0.25f;
	}
	r.voiceCountAt = { { 12288, 8.0 } };
	r.countFrom = 12288;
	std::vector<int> managed;
	r.perBlock = [&](feathers::Synth& synth, int) { managed.push_back(synth.managedVoiceCount()); };
	const Heard h = throughTheSynth(r);
	CHECK(h.allocs == 0);
	std::vector<size_t> drops;
	for (size_t b = 12288 / 64; b < managed.size(); ++b) {
		for (int k = managed[b - 1] - managed[b]; k > 0; --k) {
			drops.push_back(b);
		}
	}
	REQUIRE(drops.size() == 8);
	CHECK(managed.back() == 8);
	CHECK(drops[0] <= 12288 / 64 + 2); // the first at once
	for (size_t i = 1; i < drops.size(); ++i) {
		const double ms = static_cast<double>(drops[i] - drops[i - 1]) * 64.0 / 48.0;
		CAPTURE(i);
		CAPTURE(ms);
		CHECK(ms >= 9.0); // at most one per 10 ms (a block and a tick of slack)
		CHECK(ms <= 14.0);
	}
	const double span = static_cast<double>(drops.back() - drops.front()) * 64.0 / 48.0;
	MESSAGE("stagger: first drop at block +" << drops[0] - 12288 / 64 << ", span " << span << " ms, steps before " << maxStep(h.left, 4096, 12288) << " after " << maxStep(h.left, 12288, 32768));
	CAPTURE(span);
	CHECK(span > 60.0);
	CHECK(span < 100.0);
	const double before = maxStep(h.left, 4096, 12288);
	const double after = maxStep(h.left, 12288, 32768);
	CHECK(after <= 1.2 * before);
}

TEST_CASE("stereo re-render under held notes: a stereo Position route that appears doubles what the live voices cost from that block, nothing is stolen when the sum still fits, and over the budget the voices are given up one every ten milliseconds") {
	const auto run = [](int count) {
		Road road = positionRoad(0.0f);
		road.bCount = count;
		road.notes.clear();
		for (int k = 0; k < 16; ++k) {
			road.notes.push_back(40 + 2 * k);
		}
		road.held = 24000;
		road.splitAt = { { 4096, 0.3f } };
		return throughTheSynth(road);
	};
	const size_t block = 64;
	const size_t at = 4096 / block;
	// B COUNT 2: A 1 + B 2 = 3 evaluations a voice, 48 for sixteen; with the route A is 2 and B is 4: 6 a voice, 96, which fits exactly.
	{
		const Heard h = run(2);
		CHECK(h.cost[at - 1] == 16 * 3);
		CHECK(h.cost.back() == 16 * 6);
		CHECK(*std::min_element(h.sounding.begin() + static_cast<long>(at), h.sounding.end()) == 16); // nothing stolen
	}
	// B COUNT 3: 4 a voice, 64 for sixteen; with the route 8 a voice, 128 for sixteen, over 96: the voices go, one every ten milliseconds, until 12 are left (96).
	{
		const Heard h = run(3);
		CHECK(h.cost[at - 1] == 16 * 4);
		CHECK(h.sounding[at - 1] == 16);
		CHECK(h.cost.back() <= 96);
		CHECK(h.sounding.back() == 12);
		std::vector<size_t> drops;
		for (size_t i = at; i < h.sounding.size(); ++i) {
			if (h.sounding[i] < h.sounding[i - 1]) {
				drops.push_back(i);
			}
		}
		MESSAGE("voices given up at calls (64 samples each): " << drops.size());
		for (const size_t d : drops) {
			MESSAGE("  call " << d << " -> " << h.sounding[d] << " sounding, live cost " << h.cost[d]);
		}
		CHECK(drops.size() >= 2);
		for (size_t k = 1; k < drops.size(); ++k) {
			CHECK(drops[k] - drops[k - 1] >= 7); // ten milliseconds is 7.5 calls of 64 samples at 48 kHz
		}
	}
}

TEST_CASE("stereo re-render with the first harmonic removed: a Wavetable with a stereo Position route, Remove Fundamental on and a Fold warp, plays each ear as the render at that ear's Position with the switch on") {
	const auto [l, r] = earValues(wtDesc(fx::fmsource::Param::Position), 0.5f, 0.3f);
	const auto build = [](float position, bool routed, float amount) {
		Road road = positionRoad(routed ? amount : 0.0f, position);
		road.splitInB = routed;
		road.bRemoveFund = true;
		road.bWarpType = warpIndexOf("Fold");
		road.bWarpAmount = 0.5f;
		return road;
	};
	REQUIRE(warpIndexOf("Fold") > 0);
	checkEarsByValue("remove fundamental, fold", build(0.5f, true, 0.3f), build(l, false, 0.0f), build(r, false, 0.0f));
}

// ---------------------------------------------------------------------------------------------
// SCENES, THE ENGINE LANE: the puck's sound weights reach the FM Rack's lanes, a sound's offset lands as base + the blend, and a parked FM Rack
// keeps its scenes.
// ---------------------------------------------------------------------------------------------

namespace {

/// THE FM ENGINE ON A SYNTH AND A BRIDGE, as the FM-lane cases above stand them: the head built, a note held, lane A's Oscillator in `source`.
struct SceneStand {
	ParamSet params;
	Synth synth { params };
	ParamBridge bridge;
	DeviceInstanceId root = kNoInstance;
	void* surface = nullptr;
	rack::RackBridge* lane = nullptr;
	DeviceInstanceId source = kNoInstance;
	std::vector<float> l = std::vector<float>(256), r = std::vector<float>(256);

	/// `seat` false: a fresh plugin whose chains a patch will fill (`adopt`), not one that seats its own FM Rack.
	explicit SceneStand(bool seat = true) {
		synth.activate(48000.0, 4096);
		params.setBase(static_cast<clap_id>(ParamId::OscType), static_cast<double>(OscType::Fm));
		params.setBase(static_cast<clap_id>(ParamId::Level), 1.0);
		params.setBase(static_cast<clap_id>(ParamId::VoiceLevel), 1.0);
		synth.setOuterGateMaker(&ParamBridge::outerGateOver, &bridge);
		bridge.setSceneOwner(&synth.sceneOwner()); // as the plugin hands it
		if (seat) {
			REQUIRE(bridge.provisionRoot(true));
			adopt();
		}
	}
	/// THE ROOT THE BRIDGE HOLDS, built and adopted (after a patch put it there, or the seat above).
	void adopt() {
		root = bridge.rootDevice();
		REQUIRE(root != kNoInstance);
		sync();
		bind();
		blocks(2); // the audio thread adopts what the provision built at the head of a block
	}
	void sync() {
		(void)synth.provisionDevices(bridge.chainState(), bridge.publishedChains().sequence(), &bridge.fxBodies());
		(void)publishEditorLanes(bridge, params, synth);
	}
	void bind() {
		surface = bridge.fxBodies().surfaceOf(root);
		REQUIRE(surface != nullptr);
		lane = fr::laneOf(surface, 0)->bridge();
		source = lane->deviceAtPosition(0);
		REQUIRE(source != kNoInstance);
	}
	/// A BLOCK AS THE PLUGIN RUNS ONE: the weights the synth measured go back to the parameters (one block old), then the render.
	void block() {
		bridge.publishSoundWeights(synth.soundWeights());
		params.setWeightSources(synth.soundWeights());
		(void)publishEditorLanes(bridge, params, synth);
		synth.render(l.data(), r.data(), 256);
	}
	void blocks(int n) {
		for (int i = 0; i < n; ++i) {
			block();
		}
	}
	rack::RackEngine& engine() { return fr::laneOf(surface, 0)->engine(); }
};

size_t fmSourceKey(const char* key) {
	namespace fsrc = feathers::fx::fmsource;
	for (size_t i = 0; i < fsrc::kDescriptor.params.size(); ++i) {
		if (std::string(fsrc::kDescriptor.params[i].key) == key) {
			return i;
		}
	}
	FAIL("no such key");
	return 0;
}

} // namespace

TEST_CASE("scenes, end to end: the puck moves from sound A to sound B and lane A's Level lands at base + the blend of the sounds' offsets, by value, at three positions") {
	SceneStand s;
	const size_t level = fmSourceKey("fmsrc_level");
	const float base = s.lane->fieldAt(s.source, level);
	REQUIRE(base > 0.3f); // room to move down
	// A SOUND'S OFFSET, written through the lane's owner, which only takes a control the weights reach: sound B is 0.25 of the span down.
	REQUIRE(s.lane->sceneOwner().setOffset(s.source, "fmsrc_level", 1, -0.25f));
	s.synth.noteOn(0, 57, 57, 1.0);
	float seenB = 0.0f;
	std::vector<float> landed;
	for (const double path : { 0.0, 0.5, 1.0 }) {
		s.params.setBase(static_cast<clap_id>(ParamId::Path), path);
		s.blocks(40);
		const SoundWeights w = s.synth.soundWeights();
		CAPTURE(path);
		REQUIRE(w.isLive(0));
		REQUIRE(w.isLive(1));
		// THE ENGINE READS THE WEIGHTS THE SYNTH MEASURED, scene k = sound k.
		const rack::SceneWeights read = s.engine().sceneWeightsForTest();
		CHECK(read[0] == doctest::Approx(w.at(0)).epsilon(1e-5));
		CHECK(read[1] == doctest::Approx(w.at(1)).epsilon(1e-5));
		// THE RESTATEMENT: base + (sum of weight x offset) x span (the span of Level is its 0..1 range), clamped.
		const double want = std::clamp(static_cast<double>(base) + static_cast<double>(w.at(1)) * -0.25, 0.0, 1.0);
		const float got = s.lane->modulatedFieldAt(s.source, level);
		CHECK(got == doctest::Approx(static_cast<float>(want)).epsilon(1e-5));
		landed.push_back(got);
		seenB = std::max(seenB, static_cast<float>(w.at(1)));
	}
	// NOT VACUOUS: the puck really moved between the sounds, and the landed value moved with it, from the base at A to a lower value at B.
	CHECK(seenB > 0.5f);
	CHECK(landed[0] == doctest::Approx(base).epsilon(1e-5));
	CHECK(landed[2] < landed[0] - 0.05f);
	CHECK(landed[1] < landed[0]);
	CHECK(landed[1] > landed[2]);
}

TEST_CASE("scenes: a parked FM Rack keeps its scenes, its own and its lanes', and brings them back under the id it wears") {
	SceneStand s;
	CHECK(s.synth.sceneOwner().bound());
	{
		const rack::RackEngine& rootEngine = s.synth.laneForTest().engineForTest();
		const size_t at = rootEngine.slotOf(s.root);
		CHECK(at != rack::RackEngine::kNoSlot);
		// A DEVICE OF THE POST-FX LANE IS NOT REACHED: the scope is the root device alone.
		const size_t clipPos = s.bridge.addFxDevice("clip");
		s.sync();
		s.blocks(2);
		CHECK_FALSE(rootEngine.sceneReaches(rootEngine.slotOf(s.bridge.fxDeviceAt(clipPos))));
		CHECK(rootEngine.sceneReaches(at));
		CHECK(rootEngine.sceneAccepts(s.root, "fmrack_master"));
	}
	REQUIRE(s.synth.sceneOwner().setOffset(s.root, "fmrack_master", 2, 0.1f));
	REQUIRE(s.lane->sceneOwner().setOffset(s.source, "fmsrc_level", 1, -0.25f));
	// THE ENGINE SWITCH PARKS THE FM RACK (the Sampler engine takes the root), and switching back unparks it.
	(void)s.bridge.provisionRootFor(OscType::Sampler);
	REQUIRE(s.bridge.rootDevice() != s.root);
	(void)s.bridge.provisionRootFor(OscType::Fm);
	const DeviceInstanceId back = s.bridge.rootDevice();
	REQUIRE(back != kNoInstance);
	REQUIRE(device::sameTag(s.bridge.chainRecord().rowOf(back).tag.data(), fr::kTraits.tag));
	CHECK(s.bridge.fxBodies().scenes().offsetOf(back, "fmrack_master", 2) == 0.1f);
	s.root = back;
	s.sync();
	s.bind();
	CHECK(s.lane->sceneTable().offsetOf(s.source, "fmsrc_level", 1) == -0.25f);
	CHECK(s.lane->sceneTable().offsetOf(s.source, "fmsrc_level", 0) == 0.0f);
}

TEST_CASE("scenes: a patch saved with scenes loads into a FRESH plugin, value by value: the root device's, and every lane's inside the FM Rack") {
	std::vector<uint8_t> saved;
	DeviceInstanceId source = kNoInstance;
	DeviceInstanceId root = kNoInstance;
	{
		SceneStand s;
		root = s.root;
		source = s.source;
		REQUIRE(s.synth.sceneOwner().setOffset(s.root, "fmrack_master", 3, 0.2f));
		REQUIRE(s.synth.sceneOwner().setFlag(s.root, "fmrack_width", rack::SceneFlag::Shared));
		REQUIRE(s.lane->sceneOwner().setOffset(s.source, "fmsrc_level", 1, -0.25f));
		REQUIRE(s.lane->sceneOwner().setFlag(s.source, "fmsrc_fine", rack::SceneFlag::Shared));
		MemoryStream stream;
		clap_ostream out = stream.out();
		REQUIRE(saveChainsBlock(&out, s.bridge.chainsPatch()));
		saved = stream.bytes;
	}
	SceneStand fresh(false);
	MemoryStream stream;
	stream.bytes = saved;
	clap_istream in = stream.in();
	rack::RackPatch patch;
	bool present = false;
	REQUIRE(loadChainsBlock(&in, &patch, &present));
	REQUIRE(present);
	(void)fresh.bridge.restoreChains(patch);
	fresh.adopt();
	REQUIRE(fresh.root == root);
	const rack::SceneTable& own = fresh.bridge.fxBodies().scenes();
	CHECK(own.offsetOf(root, "fmrack_master", 3) == 0.2f);
	CHECK(own.offsetOf(root, "fmrack_master", 0) == 0.0f);
	CHECK(own.flagOf(root, "fmrack_width") == rack::SceneFlag::Shared);
	REQUIRE(fresh.source == source);
	const rack::SceneTable& inner = fresh.lane->sceneTable();
	CHECK(inner.offsetOf(source, "fmsrc_level", 1) == -0.25f);
	CHECK(inner.flagOf(source, "fmsrc_fine") == rack::SceneFlag::Shared);
	// AND THE AUDIO THREAD HOLDS THEM: the lane's snapshot placed the row on the rebuilt device.
	fresh.blocks(2);
	REQUIRE(fresh.lane->sceneOwner().current() != nullptr);
	CHECK(fresh.lane->sceneOwner().current()->placed.size() == 1);
}

TEST_CASE("scenes: reach follows the engine: the Sampler engine's root device takes part, the parked FM Rack no longer does, and the post-fx lane never does") {
	SceneStand s;
	const rack::RackEngine& engine = s.synth.laneForTest().engineForTest();
	const DeviceInstanceId fmRoot = s.root;
	CHECK(engine.sceneReaches(engine.slotOf(fmRoot)));
	const size_t clipPos = s.bridge.addFxDevice("clip");
	// THE ENGINE SWITCH: the Sampler's device becomes the root, and the scenes' scope follows it at the next converge.
	s.params.setBase(static_cast<clap_id>(ParamId::OscType), static_cast<double>(OscType::Sampler));
	(void)s.bridge.provisionRootFor(OscType::Sampler);
	const DeviceInstanceId sampler = s.bridge.rootDevice();
	REQUIRE(sampler != kNoInstance);
	REQUIRE(sampler != fmRoot);
	s.sync();
	s.blocks(3);
	REQUIRE(engine.slotOf(sampler) != rack::RackEngine::kNoSlot);
	CHECK(engine.sceneReaches(engine.slotOf(sampler)));
	CHECK(s.synth.sceneOwner().setOffset(sampler, "smp_fine", 2, 0.1f)); // a continuous destination of the Sampler device
	CHECK_FALSE(s.synth.sceneOwner().setOffset(sampler, "smp_root", 2, 0.1f)); // a stepped one is not per sound in this cut
	CHECK_FALSE(s.synth.sceneOwner().setOffset(s.bridge.fxDeviceAt(clipPos), "clip_drive", 2, 0.1f));
	CHECK_FALSE(engine.sceneReaches(engine.slotOf(s.bridge.fxDeviceAt(clipPos))));
}

TEST_CASE("scenes lifetime: a carrier that goes away leaves the lane's owner unbound, not pointing at freed memory; an empty root chain scopes the scenes to nothing") {
	LaneRack lane;
	FxChain fx = defaultFxChain();
	ModRack strip = defaultModRack();
	{
		ContainerBodies local;
		(void)lane.provision(fx, strip, &local);
		CHECK(lane.sceneOwner().bound());
	} // the carrier dies with its caller
	CHECK_FALSE(lane.sceneOwner().bound()); // the owner reads as unbound: it never touches the dead table
	CHECK_FALSE(lane.sceneOwner().setOffset(1, "x", 0, 0.1f));
	lane.sceneOwner().service(); // and its beat is a no-op
	// NO CARRIER AT ALL: the previous one is forgotten.
	{
		ContainerBodies again;
		(void)lane.provision(fx, strip, &again);
		CHECK(lane.sceneOwner().bound());
		(void)lane.provision(fx, strip, nullptr);
		CHECK_FALSE(lane.sceneOwner().bound());
	}
}

TEST_CASE("scenes reach: an engine with no root device (classic, Additive, Pluck, Drum) scopes the scenes to nothing, and the fx lane's devices are not reached") {
	SceneStand s(false);
	s.sync();
	const size_t pos = s.bridge.addFxDevice("clip");
	REQUIRE(pos != kNoPosition);
	s.sync();
	s.blocks(3);
	const rack::RackEngine& engine = s.synth.laneForTest().engineForTest();
	const DeviceInstanceId clip = s.bridge.fxDeviceAt(pos);
	REQUIRE(engine.slotOf(clip) != rack::RackEngine::kNoSlot);
	CHECK_FALSE(engine.sceneReaches(engine.slotOf(clip)));
	CHECK_FALSE(s.synth.sceneOwner().setOffset(clip, "clip_drive", 0, 0.1f));
}

TEST_CASE("scenes reach: a Poly effect at the head of the fx lane (the voice stage) is refused by the writer and reaches nothing in the engine") {
	SceneStand s;
	const size_t pos = s.bridge.addFxDevice(feathers::fx::filter::kTraits.tag);
	REQUIRE(pos != kNoPosition);
	const DeviceInstanceId filter = s.bridge.fxDeviceAt(pos);
	s.bridge.setDeviceControl(filter, static_cast<size_t>(feathers::fx::filter::Param::Poly), 1.0f);
	s.sync();
	s.blocks(4);
	const rack::RackEngine& engine = s.synth.laneForTest().engineForTest();
	const size_t slot = engine.slotOf(filter);
	REQUIRE(slot != rack::RackEngine::kNoSlot);
	// IT REALLY IS A VOICE-STAGE DEVICE: Poly on, running per voice this block.
	REQUIRE(engine.slotAtLane(slot).polyThisBlock);
	CHECK_FALSE(engine.sceneReaches(slot));
	for (const auto& p : feathers::fx::filter::kDescriptor.params) {
		if (p.modulatable && !p.stepped) {
			CHECK_FALSE(s.synth.sceneOwner().setOffset(filter, p.key, 0, 0.1f));
			CHECK_FALSE(s.synth.sceneOwner().setFlag(filter, p.key, rack::SceneFlag::PerSound));
		}
	}
	// AND THE ROOT STILL IS (the case is about the filter, not a dead writer).
	CHECK(s.synth.sceneOwner().setOffset(s.root, "fmrack_master", 0, 0.1f));
}

TEST_CASE("scenes: a carrier assigned over the bridge's keeps the owner bound to the same table, so the next write still publishes") {
	SceneStand s;
	REQUIRE(s.synth.sceneOwner().bound());
	ContainerBodies other;
	other.scenes().setOffset(1234, "somewhere", 0, 0.5f); // what the incoming carrier brings is the new table's content
	s.bridge.restoreFxBodies(std::move(other));
	CHECK(s.synth.sceneOwner().bound()); // the token a carrier wears is its own: an assignment never hands it the source's
	REQUIRE(s.synth.sceneOwner().setOffset(s.root, "fmrack_master", 2, 0.1f));
	CHECK(s.bridge.fxBodies().scenes().offsetOf(s.root, "fmrack_master", 2) == 0.1f);
	CHECK(s.bridge.fxBodies().scenes().offsetOf(1234, "somewhere", 0) == 0.5f);
	REQUIRE(s.synth.sceneOwner().current() != nullptr);
	CHECK(s.synth.sceneOwner().current()->rows.size() == 2); // published from the table it was assigned
}

TEST_CASE("scenes stepped: one winner per instance: two lanes holding stepped rows follow the same sound inside the dead band, whatever each has seen") {
	namespace fsrc = feathers::fx::fmsource;
	SceneStand s;
	const size_t oct = fmSourceKey("fmsrc_pitch_oct");
	const auto rows = [](rack::RackBridge* b, DeviceInstanceId id) {
		REQUIRE(b->sceneOwner().setOffset(id, "fmsrc_pitch_oct", 0, 1.0f / 8.0f)); // sound A: +1 octave (the span is 8)
		REQUIRE(b->sceneOwner().setOffset(id, "fmsrc_pitch_oct", 1, 3.0f / 8.0f)); // sound B: +3
	};
	const auto weights = [](double a, double b) {
		SoundWeights w;
		w.set(0, a);
		w.set(1, b);
		return w;
	};
	const auto run = [&](const SoundWeights& w, int blocks) {
		for (int i = 0; i < blocks; ++i) {
			s.params.setWeightSources(w);
			(void)publishEditorLanes(s.bridge, s.params, s.synth);
			s.synth.render(s.l.data(), s.r.data(), 256);
		}
	};
	rows(s.lane, s.source);
	s.synth.noteOn(0, 57, 57, 1.0);
	run(weights(0.3, 0.7), 20); // B leads: lane A has seen B take over
	// LANE B'S ROW ARRIVES LATE: it has seen none of that.
	rack::RackBridge* laneB = fr::laneOf(s.surface, 1)->bridge();
	const DeviceInstanceId sourceB = laneB->addDevice(fsrc::kTraits.tag);
	REQUIRE(sourceB != kNoInstance);
	laneB->drain();
	rows(laneB, sourceB);
	run(weights(0.52, 0.48), 20); // inside the dead band: the incumbent (B) holds
	CHECK(s.lane->modulatedFieldAt(s.source, oct) == 3.0f);
	CHECK(laneB->modulatedFieldAt(sourceB, oct) == 3.0f); // a lane of its own would have picked A (+1) here: it is fresh
	// AND PAST THE BAND BOTH FOLLOW TOGETHER.
	run(weights(0.7, 0.3), 20);
	CHECK(s.lane->modulatedFieldAt(s.source, oct) == 1.0f);
	CHECK(laneB->modulatedFieldAt(sourceB, oct) == 1.0f);
}

TEST_CASE("scenes stepped: the one winner survives an activate, a new rate and an engine rebuild without re-picking while the puck is still") {
	SceneStand s;
	const size_t oct = fmSourceKey("fmsrc_pitch_oct");
	REQUIRE(s.lane->sceneOwner().setOffset(s.source, "fmsrc_pitch_oct", 0, 1.0f / 8.0f));
	REQUIRE(s.lane->sceneOwner().setOffset(s.source, "fmsrc_pitch_oct", 1, 3.0f / 8.0f));
	const auto weights = [](double a, double b) {
		SoundWeights w;
		w.set(0, a);
		w.set(1, b);
		return w;
	};
	const auto run = [&](const SoundWeights& w, int blocks) {
		for (int i = 0; i < blocks; ++i) {
			s.params.setWeightSources(w);
			(void)publishEditorLanes(s.bridge, s.params, s.synth);
			s.synth.render(s.l.data(), s.r.data(), 256);
		}
	};
	s.synth.noteOn(0, 57, 57, 1.0);
	run(weights(0.3, 0.7), 20); // B takes over
	const SoundWeights still = weights(0.52, 0.48); // inside the dead band: only the incumbent says B
	run(still, 20);
	REQUIRE(s.lane->modulatedFieldAt(s.source, oct) == 3.0f);
	// A REACTIVATION AT THE SAME RATE, and at a new one (which re-prepares the engine and its devices).
	for (const double rate : { 48000.0, 44100.0 }) {
		CAPTURE(rate);
		s.synth.activate(rate, 4096);
		s.sync();
		run(still, 20);
		CHECK(s.lane->modulatedFieldAt(s.source, oct) == 3.0f);
	}
	// AN ENGINE REBUILD: the FM Rack is parked for the Sampler and comes back with fresh lane engines, which read the root's incumbent.
	(void)s.bridge.provisionRootFor(OscType::Sampler);
	s.sync();
	run(still, 10);
	(void)s.bridge.provisionRootFor(OscType::Fm);
	s.root = s.bridge.rootDevice(); // (not `adopt`: its settling blocks run the synth's own puck, which stands on sound A)
	s.sync();
	s.bind();
	REQUIRE(s.source != kNoInstance);
	run(still, 20);
	CHECK(s.lane->modulatedFieldAt(s.source, oct) == 3.0f); // still B: nothing re-picked while the puck stood still
}

TEST_CASE("scenes stepped: every two-state switch a route can reach carries Unit::Choice, so shared-by-default covers it, and the stepped destinations are listed by unit") {
	size_t byUnit[8] = {};
	size_t switches = 0;
	std::string wrong;
	for (const feathers::device::Descriptor& d : feathers::kDevices) {
		for (const feathers::device::ParamDesc& p : d.params) {
			if (!p.stepped || !p.modulatable) {
				continue;
			}
			++byUnit[std::min<size_t>(static_cast<size_t>(p.unit), 7)];
			// A SWITCH IS A STEPPED 0..1 (two states); whatever carries another unit would be per sound by default.
			if (p.max - p.min == 1.0) {
				++switches;
				if (p.unit != feathers::device::Unit::Choice) {
					wrong += std::string(d.traits.tag) + "." + p.key + " ";
				}
			}
		}
	}
	CAPTURE(wrong);
	CHECK(wrong.empty());
	CHECK(switches > 10); // the sweep saw switches at all
	size_t total = 0;
	for (const size_t n : byUnit) {
		total += n;
	}
	CHECK(total > switches); // and stepped numbers too, which are per sound by default
}
