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

// THE CHAIN PLUGIN'S VOICES THROUGH ITS CLAP SURFACE (`RackEngine::enableChainVoices`, wired in `rack_clap.cpp`): chords, and
// every road a note can be left sounding by, asserted on the voice count and on the output's own samples.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"
#include "platform_pin.h"

#include "mod/arp/arp_types.h"
#include "plugin/device_registry.h"
#include "rack/rack_axes.h"
#include "rack/rack_bridge.h"
#include "rack/rack_clap.h"
#include "rack/rack_engine.h"
#include "rack/rack_test_ext.h"
#include "chain_effect_rig.h"

#include <clap/clap.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <set>
#include <string>
#include <vector>

using namespace feathers;

namespace {

constexpr double kRate = 48000.0;
constexpr int kFrames = 512;

clap_host makeHost() {
	clap_host h {};
	h.clap_version = CLAP_VERSION_INIT;
	h.name = "chain-voices-venue";
	h.vendor = "Owlet";
	h.url = "";
	h.version = "1";
	h.get_extension = [](const clap_host*, const char*) -> const void* { return nullptr; };
	h.request_restart = [](const clap_host*) {};
	h.request_process = [](const clap_host*) {};
	h.request_callback = [](const clap_host*) {};
	return h;
}

/// A BLOCK'S EVENTS: notes at their samples (a negative key, channel or id is CLAP's wildcard), and an optional transport.
struct Events {
	std::vector<clap_event_note> notes;
	clap_input_events in {};
	Events() {
		in.ctx = this;
		in.size = [](const clap_input_events* l) -> uint32_t { return static_cast<uint32_t>(static_cast<const Events*>(l->ctx)->notes.size()); };
		in.get = [](const clap_input_events* l, uint32_t i) -> const clap_event_header* {
			return &static_cast<const Events*>(l->ctx)->notes[i].header;
		};
	}
	Events(const Events&) = delete;
	Events& operator=(const Events&) = delete;
	Events& note(uint16_t type, int16_t key, uint32_t time = 0, int32_t id = -2, int16_t channel = 0) {
		clap_event_note e {};
		e.header.size = sizeof(e);
		e.header.time = time;
		e.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
		e.header.type = type;
		e.note_id = id == -2 ? key : id;
		e.port_index = 0;
		e.channel = channel;
		e.key = key;
		e.velocity = 1.0;
		notes.push_back(e);
		return *this;
	}
	Events& on(int16_t key, uint32_t time = 0) { return note(CLAP_EVENT_NOTE_ON, key, time); }
	Events& off(int16_t key, uint32_t time = 0) { return note(CLAP_EVENT_NOTE_OFF, key, time); }
};

/// feathers-chain.clap, initialised and activated, with its buffers and a host clock.
struct Venue {
	clap_host host = makeHost();
	const clap_plugin* plugin = nullptr;
	std::vector<float> l, r, inL, inR;
	std::vector<float> outL; ///< every block's left output, in order
	clap_audio_buffer out {}, in {};
	float* outPtr[2] {};
	float* inPtr[2] {};
	int64_t at = 0;
	bool playing = true;
	double stoppedAt = 0.0;

	Venue() : l(kFrames), r(kFrames), inL(kFrames), inR(kFrames) {
		plugin = rack::create(&host);
		REQUIRE(plugin != nullptr);
		REQUIRE(plugin->init(plugin));
		REQUIRE(plugin->activate(plugin, kRate, 1, kFrames));
		REQUIRE(plugin->start_processing(plugin));
		outPtr[0] = l.data();
		outPtr[1] = r.data();
		inPtr[0] = inL.data();
		inPtr[1] = inR.data();
		out.data32 = outPtr;
		out.channel_count = 2;
		in.data32 = inPtr;
		in.channel_count = 2;
	}
	~Venue() {
		plugin->stop_processing(plugin);
		plugin->deactivate(plugin);
		plugin->destroy(plugin);
	}
	const clap_plugin_feathers_rack_test* test() const {
		return static_cast<const clap_plugin_feathers_rack_test*>(plugin->get_extension(plugin, CLAP_EXT_FEATHERS_RACK_TEST));
	}
	rack::RackBridge& bridge() const {
		auto* b = static_cast<rack::RackBridge*>(test()->bridge(plugin));
		REQUIRE(b != nullptr);
		return *b;
	}
	const rack::RackEngine& engine() const { return bridge().engineForTest(); }
	uint32_t add(const char* tag) {
		const uint32_t id = test()->add_device(plugin, tag);
		REQUIRE(id != 0);
		block();
		return id;
	}
	void set(uint32_t id, const char* key, float value) {
		const device::Descriptor* d = bridge().descriptorOf(id);
		REQUIRE(d != nullptr);
		for (size_t c = 0; c < d->params.size(); ++c) {
			if (std::strcmp(d->params[c].key, key) == 0) {
				bridge().setField(id, c, value);
				return;
			}
		}
		FAIL("no control keyed " << key);
	}
	/// ONE HOST BLOCK, the input as it stands, the transport playing at 120 BPM or stopped where it stopped.
	clap_process_status block(const Events* events = nullptr) {
		clap_event_transport tp {};
		tp.header.size = sizeof(tp);
		tp.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
		tp.header.type = CLAP_EVENT_TRANSPORT;
		tp.flags = CLAP_TRANSPORT_HAS_TEMPO | CLAP_TRANSPORT_HAS_BEATS_TIMELINE | CLAP_TRANSPORT_HAS_SECONDS_TIMELINE
		           | (playing ? CLAP_TRANSPORT_IS_PLAYING : 0);
		tp.tempo = 120.0;
		const double beats = playing ? static_cast<double>(at) / kRate * 2.0 : stoppedAt;
		tp.song_pos_beats = static_cast<clap_beattime>(std::llround(beats * static_cast<double>(CLAP_BEATTIME_FACTOR)));
		tp.song_pos_seconds = static_cast<clap_sectime>(std::llround(beats * 0.5 * static_cast<double>(CLAP_SECTIME_FACTOR)));
		Events none;
		clap_output_events sink {};
		sink.try_push = [](const clap_output_events*, const clap_event_header*) { return true; };
		clap_process p {};
		p.frames_count = kFrames;
		p.transport = &tp;
		p.audio_inputs = &in;
		p.audio_inputs_count = 1;
		p.audio_outputs = &out;
		p.audio_outputs_count = 1;
		p.in_events = events != nullptr ? &events->in : &none.in;
		p.out_events = &sink;
		const clap_process_status status = plugin->process(plugin, &p);
		outL.insert(outL.end(), l.begin(), l.end());
		at += kFrames;
		return status;
	}
	void blocks(int n) {
		for (int i = 0; i < n; ++i) {
			block();
		}
	}
	[[nodiscard]] size_t sounding() const {
		const rack::ChainVoices* v = engine().chainVoices();
		REQUIRE(v != nullptr);
		return v->soundingCount();
	}
	[[nodiscard]] std::multiset<int> keys() const {
		std::multiset<int> k;
		const rack::ChainVoices* v = engine().chainVoices();
		for (size_t s = 0; v != nullptr && s < rack::ChainVoices::kSlots; ++s) {
			if (v->voice(s).sounding) {
				k.insert(v->voice(s).key);
			}
		}
		return k;
	}
	/// Whether the last `n` blocks' left output was exactly zero.
	[[nodiscard]] bool silentFor(int n) const {
		const size_t from = outL.size() - static_cast<size_t>(n * kFrames);
		return std::all_of(outL.begin() + static_cast<std::ptrdiff_t>(from), outL.end(), [](float x) { return x == 0.0f; });
	}
};

/// MIDI's own rule, A4 = 69 = 440 Hz.
double hzOf(int key) { return 440.0 * std::pow(2.0, (key - 69) / 12.0); }

/// THE AMPLITUDE OF ONE SINE AT `hz` over the last `n` samples of `x` (Hann-windowed, a unit sine reads 1).
double amplitudeAt(const std::vector<float>& x, size_t n, double hz) {
	const size_t from = x.size() - n;
	const double w = 2.0 * M_PI * hz / kRate;
	double re = 0.0, im = 0.0, win = 0.0;
	for (size_t i = 0; i < n; ++i) {
		const double hann = 0.5 - 0.5 * std::cos(2.0 * M_PI * static_cast<double>(i) / static_cast<double>(n - 1));
		re += hann * x[from + i] * std::cos(w * static_cast<double>(i));
		im -= hann * x[from + i] * std::sin(w * static_cast<double>(i));
		win += hann;
	}
	return 2.0 * std::sqrt(re * re + im * im) / win;
}

#if FEATHERS_PINNED_PLATFORM
/// `bench_chain_effect --hash`'s answer at the tree before the chain plugin owned voices (60 blocks from the rig's first).
constexpr uint64_t kEffectChainHashBefore = 490811530892964619ull;
#endif

constexpr size_t kMeasure = 16 * kFrames;

} // namespace

TEST_CASE("chain plugin: a chord through an Oscillator sounds every note at its key") {
	Venue v;
	(void)v.add("fmsrc");
	Events chord;
	chord.on(57).on(64, 100).on(69, 300);
	v.block(&chord);
	v.blocks(20);
	CHECK(v.keys() == std::multiset<int> { 57, 64, 69 });
	for (const int k : { 57, 64, 69 }) {
		CAPTURE(k);
		CHECK(amplitudeAt(v.outL, kMeasure, hzOf(k)) > 0.25);
	}
	CHECK(amplitudeAt(v.outL, kMeasure, hzOf(61)) < 0.01);
}

TEST_CASE("chain plugin: a note-off for a note whose voice was stolen frees no other voice") {
	Venue v;
	(void)v.add("fmsrc");
	Events nine;
	for (int16_t k = 60; k < 69; ++k) {
		nine.on(k, static_cast<uint32_t>((k - 60) * 30));
	}
	v.block(&nine);
	REQUIRE(v.keys() == std::multiset<int> { 61, 62, 63, 64, 65, 66, 67, 68 });
	Events offStolen;
	offStolen.off(60, 200);
	v.block(&offStolen);
	CHECK(v.keys() == std::multiset<int> { 61, 62, 63, 64, 65, 66, 67, 68 });
	Events offHeld;
	offHeld.off(61, 10);
	v.block(&offHeld);
	CHECK(v.keys() == std::multiset<int> { 62, 63, 64, 65, 66, 67, 68 });
}

TEST_CASE("chain plugin: a wildcard choke, and a wildcard note-off, end every voice and the output falls exactly silent") {
	Venue v;
	(void)v.add("fmsrc");
	for (const bool choke : { true, false }) {
		CAPTURE(choke);
		Events chord;
		chord.on(60).on(64).on(67);
		v.block(&chord);
		v.blocks(2);
		REQUIRE(v.sounding() == 3);
		Events all;
		all.note(choke ? CLAP_EVENT_NOTE_CHOKE : CLAP_EVENT_NOTE_OFF, -1, 128, -1, -1);
		v.block(&all);
		CHECK(v.sounding() == 0);
		v.blocks(2);
		CHECK(v.silentFor(2));
	}
}

TEST_CASE("chain plugin: an Arp's voices end when the transport stops, and the output falls exactly silent") {
	Venue v;
	const uint32_t arp = v.add(mod::arp::kTraits.tag);
	v.bridge().setField(arp, static_cast<size_t>(mod::arp::Param::Gate), 2.0f); // 200%: a step is always sounding while the transport plays
	(void)v.add("fmsrc");
	Events chord;
	chord.on(60).on(64);
	v.block(&chord);
	v.blocks(20);
	REQUIRE(v.sounding() > 0);
	v.stoppedAt = static_cast<double>(v.at) / kRate * 2.0;
	v.playing = false;
	v.blocks(4);
	CHECK(v.sounding() == 0);
	CHECK(v.silentFor(2));
}

TEST_CASE("chain plugin: removing the Oscillator under a held chord leaves exact silence; the notes' offs free their voices") {
	Venue v;
	const uint32_t osc = v.add("fmsrc");
	Events chord;
	chord.on(60).on(64).on(67);
	v.block(&chord);
	v.blocks(4);
	REQUIRE(amplitudeAt(v.outL, 4 * kFrames, hzOf(64)) > 0.25);
	v.bridge().removeDevice(osc);
	v.blocks(4);
	CHECK(v.silentFor(2));
	CHECK_FALSE(v.engine().anyPerVoice());
	CHECK(v.sounding() == 3); // the notes are still down
	Events offs;
	offs.off(60).off(64).off(67, 90);
	v.block(&offs);
	CHECK(v.sounding() == 0);
}

TEST_CASE("chain plugin: an Oscillator's Poly toggled under a held chord plays one note on the bus, then the whole chord again") {
	Venue v;
	const uint32_t osc = v.add("fmsrc");
	Events chord;
	chord.on(57).on(64).on(69);
	v.block(&chord);
	v.blocks(8);
	REQUIRE(v.engine().anyPerVoice());
	v.set(osc, "fmsrc_poly", 0.0f);
	v.blocks(20);
	CHECK_FALSE(v.engine().anyPerVoice());
	CHECK(v.sounding() == 3);
	// ON THE BUS IT IS TODAY'S MONO OSCILLATOR: the last held key only.
	CHECK(amplitudeAt(v.outL, kMeasure, hzOf(69)) > 0.25);
	CHECK(amplitudeAt(v.outL, kMeasure, hzOf(57)) < 0.01);
	v.set(osc, "fmsrc_poly", 1.0f);
	v.blocks(20);
	CHECK(v.engine().anyPerVoice());
	for (const int k : { 57, 64, 69 }) {
		CAPTURE(k);
		CHECK(amplitudeAt(v.outL, kMeasure, hzOf(k)) > 0.25);
	}
}

TEST_CASE("chain plugin: a deactivate and activate, and a host reset, under a held chord end every voice") {
	Venue v;
	(void)v.add("fmsrc");
	for (const bool reactivate : { true, false }) {
		CAPTURE(reactivate);
		Events chord;
		chord.on(60).on(64).on(67);
		v.block(&chord);
		v.blocks(2);
		REQUIRE(v.sounding() == 3);
		if (reactivate) {
			v.plugin->stop_processing(v.plugin);
			v.plugin->deactivate(v.plugin);
			REQUIRE(v.plugin->activate(v.plugin, kRate, 1, kFrames));
			REQUIRE(v.plugin->start_processing(v.plugin));
		}
		else {
			v.plugin->reset(v.plugin);
		}
		CHECK(v.sounding() == 0);
		v.blocks(3);
		CHECK(v.sounding() == 0);
		CHECK(v.silentFor(2));
	}
}

TEST_CASE("chain plugin: a device added after the Oscillator under a held chord keeps every voice sounding") {
	Venue v;
	(void)v.add("fmsrc");
	Events chord;
	chord.on(57).on(64).on(69);
	v.block(&chord);
	v.blocks(4);
	const uint32_t filter = v.add("flt1");
	v.set(filter, "filter_cutoff_wide", std::log2(12000.0f));
	v.blocks(20);
	CHECK(v.keys() == std::multiset<int> { 57, 64, 69 });
	for (const int k : { 57, 64, 69 }) {
		CAPTURE(k);
		CHECK(amplitudeAt(v.outL, kMeasure, hzOf(k)) > 0.2);
	}
}

TEST_CASE("chain plugin: a note-off in a later block at a non-zero offset ends its voice on that sample") {
	Venue v;
	(void)v.add("fmsrc");
	Events on;
	on.on(69, 100);
	const size_t onBlock = v.outL.size();
	v.block(&on);
	v.blocks(2);
	Events off;
	off.off(69, 300);
	v.block(&off);
	CHECK(v.sounding() == 0);
	// THE LAST BLOCK: sound up to sample 300 of it, exact silence from there (a voice ends at its note's end).
	const size_t start = v.outL.size() - kFrames;
	int lastSounding = -1;
	for (int i = 0; i < kFrames; ++i) {
		if (v.outL[start + static_cast<size_t>(i)] != 0.0f) {
			lastSounding = i;
		}
	}
	CHECK(lastSounding >= 290);
	CHECK(lastSounding < 300);
	// AND THE NOTE-ON'S OWN BLOCK: exact silence before sample 100, sound within a few samples of it.
	int firstSounding = -1;
	for (int i = 0; i < kFrames && firstSounding < 0; ++i) {
		if (v.outL[onBlock + static_cast<size_t>(i)] != 0.0f) {
			firstSounding = i;
		}
	}
	CHECK(firstSounding >= 100);
	CHECK(firstSounding < 110);
}

TEST_CASE("chain plugin: an effect-only chain renders exactly what a rack engine without voices renders, a chord held") {
	// SMOOTH SHAPER (Poly on, its default), A POLY-ON FILTER, A DELAY AND A REVERB over two tones, a chord played into them
	// (`ChainEffectRig`). The plugin's chain owns its voices; with no generator in it, it must be today's chain to the bit.
	test::ChainEffectRig rig;
	// THE REFERENCE: an engine with no voices, the same devices at the same values, the same notes and input, two settling
	// blocks as the rig ran.
	rack::RackEngine reference(rack::kRackAxes, hostCatalogue());
	reference.prepare(kRate, kFrames);
	for (size_t at = 0; at < rig.bridge().chainLength(); ++at) {
		const DeviceInstanceId id = rig.bridge().deviceAtPosition(at);
		const device::Descriptor* d = rig.bridge().descriptorOf(id);
		REQUIRE(d != nullptr);
		const size_t slot = reference.addDevice(d->traits.tag);
		REQUIRE(slot != rack::RackEngine::kNoSlot);
		for (size_t c = 0; c < d->params.size(); ++c) {
			reference.setField(slot, c, rig.bridge().fieldAt(id, c));
		}
	}
	REQUIRE(rig.bridge().chainLength() == 4);
	std::vector<float> rl(kFrames), rr(kFrames);
	for (int b = 0; b < 2; ++b) {
		std::fill(rl.begin(), rl.end(), 0.0f);
		std::fill(rr.begin(), rr.end(), 0.0f);
		reference.setBlockNotes(nullptr, 0);
		reference.processStereo(rl.data(), rr.data(), kFrames, backplane::unknownBlock());
	}
	std::vector<float> got, want;
	std::vector<test::ChainEffectRig::Note> notes;
	for (int b = 0; b < 60; ++b) {
		const int64_t at = rig.at;
		rig.process();
		got.insert(got.end(), rig.l.begin(), rig.l.end());
		got.insert(got.end(), rig.r.begin(), rig.r.end());
		for (int i = 0; i < kFrames; ++i) {
			rl[static_cast<size_t>(i)] = rr[static_cast<size_t>(i)] = test::ChainEffectRig::input(at + i);
		}
		test::ChainEffectRig::notesOf(b, notes);
		std::vector<device::NoteEvent> refNotes;
		for (const auto& n : notes) {
			device::NoteEvent e {};
			e.kind = n.e.header.type == CLAP_EVENT_NOTE_ON ? device::NoteEvent::Kind::On : device::NoteEvent::Kind::Off;
			e.timeSamples = n.e.header.time;
			e.noteId = n.e.note_id;
			e.channel = n.e.channel;
			e.key = n.e.key;
			e.velocity = n.e.velocity;
			refNotes.push_back(e);
		}
		reference.setBlockNotes(refNotes.data(), refNotes.size());
		reference.processStereo(rl.data(), rr.data(), kFrames, backplane::unknownBlock());
		want.insert(want.end(), rl.begin(), rl.end());
		want.insert(want.end(), rr.begin(), rr.end());
		if (b == 10) {
			// THE CHORD WAS HEARD BY THE VOICES, and no voice stage formed.
			const rack::ChainVoices* v = rig.bridge().engineForTest().chainVoices();
			REQUIRE(v != nullptr);
			CHECK(v->soundingCount() == 3);
			CHECK_FALSE(rig.bridge().engineForTest().anyPerVoice());
		}
	}
	REQUIRE(got.size() == want.size());
	CHECK(std::memcmp(got.data(), want.data(), got.size() * sizeof(float)) == 0);
	// NOT VACUOUS: the chain did something to its input, and it sounds.
	double energy = 0.0;
	for (const float x : got) {
		energy += static_cast<double>(x) * x;
	}
	CHECK(energy > 1.0);
#if FEATHERS_PINNED_PLATFORM
	// THE SAME RENDER, PINNED TO THE TREE BEFORE THE CHAIN OWNED VOICES: `bench_chain_effect --hash` printed this there.
	CHECK(test::fnvOfSamples(got) == kEffectChainHashBefore);
#endif
}

TEST_CASE("chain plugin: the editor's runs-per-voice answer follows the generator rule, device by device") {
	// WHAT THE ENGINE RUNS PER VOICE, ASKED OF THE RECORD (`DeviceHost::runsPerVoice`): a Poly-on Filter ahead of the Oscillator
	// runs on the bus; the Oscillator and a Poly-on Filter straight after it run per voice; a Poly-on Filter after a Poly-off
	// one runs on the bus again.
	Venue v;
	const uint32_t before = v.add("flt1");
	v.set(before, "filter_poly", 1.0f);
	const uint32_t osc = v.add("fmsrc");
	const uint32_t after = v.add("flt1");
	v.set(after, "filter_poly", 1.0f);
	const uint32_t plain = v.add("flt1"); // Poly off, its default
	const uint32_t late = v.add("flt1");
	v.set(late, "filter_poly", 1.0f);
	v.blocks(2);
	const rack::RackBridge& b = v.bridge();
	REQUIRE(b.hostsVoices());
	CHECK_FALSE(b.runsPerVoice(before));
	CHECK(b.runsPerVoice(osc));
	CHECK(b.runsPerVoice(after));
	CHECK_FALSE(b.runsPerVoice(plain));
	CHECK_FALSE(b.runsPerVoice(late));
	// AND THE ENGINE AGREES, slot by slot.
	const rack::RackEngine& e = v.engine();
	for (size_t lane = 0; lane < b.chainLength(); ++lane) {
		const DeviceInstanceId id = b.deviceAtPosition(lane);
		CAPTURE(lane);
		CHECK(e.polyForTest(e.slotOf(id)) == b.runsPerVoice(id));
	}
}
