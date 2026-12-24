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
#include "rack/parallel_rack.h"
#include "chain_effect_rig.h"
#include "fixtures/clap_probe/instrument_ext.h"
#include "fx/featherverb/featherverb_types.h"
#include "fx/plugin/plugin_types.h"
#include "hosting/hosting_prefs.h"
#include "hosting/module.h"

#include <clap/clap.h>

#include <algorithm>
#include <array>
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
	/// WHAT THE PLUGIN SENT THE HOST on its note port, every block, at its absolute sample.
	struct Heard {
		int64_t sample = 0;
		uint16_t type = 0;
		int16_t key = 0;
		int16_t channel = 0;
		std::array<uint8_t, 3> bytes {};
		friend bool operator==(const Heard&, const Heard&) = default;
	};
	std::vector<Heard> heard;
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
	clap_process_status block(const Events* events = nullptr) { return block(events != nullptr ? &events->in : nullptr); }
	clap_process_status block(const clap_input_events* events) {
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
		sink.ctx = this;
		sink.try_push = [](const clap_output_events* list, const clap_event_header* h) {
			auto* self = static_cast<Venue*>(list->ctx);
			Heard e;
			e.sample = self->at + static_cast<int64_t>(h->time);
			e.type = h->type;
			if (h->type == CLAP_EVENT_MIDI) {
				const auto* m = reinterpret_cast<const clap_event_midi*>(h);
				e.bytes = { m->data[0], m->data[1], m->data[2] };
				e.key = -1;
				e.channel = static_cast<int16_t>(m->data[0] & 0x0F);
			}
			else if (h->type == CLAP_EVENT_NOTE_ON || h->type == CLAP_EVENT_NOTE_OFF || h->type == CLAP_EVENT_NOTE_CHOKE) {
				const auto* n = reinterpret_cast<const clap_event_note*>(h);
				e.key = n->key;
				e.channel = n->channel;
			}
			else {
				return true;
			}
			self->heard.push_back(e);
			return true;
		};
		clap_process p {};
		p.frames_count = kFrames;
		p.transport = &tp;
		p.audio_inputs = &in;
		p.audio_inputs_count = 1;
		p.audio_outputs = &out;
		p.audio_outputs_count = 1;
		p.in_events = events != nullptr ? events : &none.in;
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

TEST_CASE("chain plugin: a note-off in a later block at a non-zero offset ends its voice over the release from that sample") {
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
	// THE LAST BLOCK: sound through the release that starts at sample 300, exact silence from its end (the edge reaches
	// exact zero on its last sample; a zero crossing of the sine may fall just before it).
	const int release = v.engine().chainVoices()->releaseSamples();
	const size_t start = v.outL.size() - kFrames;
	int lastSounding = -1;
	for (int i = 0; i < kFrames; ++i) {
		if (v.outL[start + static_cast<size_t>(i)] != 0.0f) {
			lastSounding = i;
		}
	}
	CHECK(lastSounding >= 300 + release - 4);
	CHECK(lastSounding < 300 + release);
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
	// THE REVERB'S BALANCE OFF: the pinned hash predates it. Its two settling blocks were silent, so it has not moved.
	for (size_t at = 0; at < rig.bridge().chainLength(); ++at) {
		const DeviceInstanceId id = rig.bridge().deviceAtPosition(at);
		if (const device::Descriptor* d = rig.bridge().descriptorOf(id); d != nullptr && d->traits.tag == std::string_view(fx::featherverb::kTraits.tag)) {
			rig.bridge().setField(id, static_cast<size_t>(fx::featherverb::Param::Balance), static_cast<float>(fx::featherverb::kBalanceOffLog2));
		}
	}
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

namespace {

/// THE LARGEST SAMPLE-TO-SAMPLE STEP in `x[from, to)`.
float largestStep(const std::vector<float>& x, size_t from, size_t to) {
	float most = 0.0f;
	for (size_t i = std::max<size_t>(from, 1); i < to && i < x.size(); ++i) {
		most = std::max(most, std::abs(x[i] - x[i - 1]));
	}
	return most;
}

/// THE PEAK OF A HELD SINE AT `key`, alone, from a render of its own (the amplitude a voice of this Oscillator has).
float heldPeak(int16_t key) {
	Venue v;
	(void)v.add("fmsrc");
	Events on;
	on.on(key);
	v.block(&on);
	v.blocks(4);
	float peak = 0.0f;
	for (size_t i = v.outL.size() - 2 * kFrames; i < v.outL.size(); ++i) {
		peak = std::max(peak, std::abs(v.outL[i]));
	}
	return peak;
}

/// HOW FAR ONE VOICE OF A SINE OF PEAK `a` AT `key` CAN MOVE IN A SAMPLE under an edge of `edge` samples: its own slope plus
/// the edge's (`|d(g·a·sin)| <= a·(ω + 1/edge)`), with 10% for the sine's own numerics. A hard cut moves it by up to `a`.
float stepBound(float a, int key, int edge) {
	return 1.1f * a * static_cast<float>(2.0 * M_PI * hzOf(key) / kRate + 1.0 / edge);
}

} // namespace

TEST_CASE("chain plugin: the voice edge rises over its attack and falls over its release, sample for sample as the constants say") {
	rack::ChainVoices voices;
	voices.prepare(kRate);
	CHECK(voices.attackSamples() == static_cast<int>(std::lround(rack::ChainVoices::kAttackSeconds * kRate)));
	CHECK(voices.releaseSamples() == static_cast<int>(std::lround(rack::ChainVoices::kReleaseSeconds * kRate)));
	CHECK(voices.fadeSamples() == static_cast<int>(std::lround(rack::ChainVoices::kFadeSeconds * kRate)));
	device::NoteEvent on {};
	on.kind = device::NoteEvent::Kind::On;
	on.key = 60;
	on.noteId = 1;
	on.channel = 0;
	on.velocity = 1.0;
	voices.apply(on);
	REQUIRE(voices.soundingCount() == 1);
	const size_t slot = 0;
	REQUIRE(voices.voice(slot).sounding);
	std::vector<float> g(1000);
	voices.gains(slot, g.data(), 1000);
	// THE ATTACK: up to exactly 1 on its last sample, and not before.
	const auto firstOne = static_cast<int>(std::find(g.begin(), g.end(), 1.0f) - g.begin());
	CHECK(firstOne == voices.attackSamples() - 1);
	CHECK(g[0] == doctest::Approx(1.0 / voices.attackSamples()).epsilon(1e-6));
	device::NoteEvent off = on;
	off.kind = device::NoteEvent::Kind::Off;
	voices.apply(off);
	voices.gains(slot, g.data(), 1000);
	// THE RELEASE: to EXACT zero on its last sample, where it stays.
	const auto firstZero = static_cast<int>(std::find(g.begin(), g.end(), 0.0f) - g.begin());
	CHECK(firstZero == voices.releaseSamples() - 1);
	CHECK(g[static_cast<size_t>(firstZero - 1)] > 0.0f);
	CHECK(std::all_of(g.begin() + firstZero, g.end(), [](float x) { return x == 0.0f; }));
	CHECK(voices.soundingCount() == 1); // freed by the reap, not by the edge alone
	voices.reap();
	CHECK(voices.soundingCount() == 0);
}

TEST_CASE("chain plugin: no step at a note-on or a note-off is larger than the sine's own slope under the edge") {
	const float a = heldPeak(69);
	REQUIRE(a > 0.25f);
	const int edge = rack::ChainVoices::kAttackSeconds * kRate < rack::ChainVoices::kReleaseSeconds * kRate
	                     ? static_cast<int>(std::lround(rack::ChainVoices::kAttackSeconds * kRate))
	                     : static_cast<int>(std::lround(rack::ChainVoices::kReleaseSeconds * kRate));
	for (const uint32_t t : { 3u, 77u, 150u, 222u, 301u, 377u, 413u }) {
		CAPTURE(t);
		Venue v;
		const uint32_t osc = v.add("fmsrc");
		// STARTED A QUARTER CYCLE IN, AT ITS PEAK: a sine started at phase zero starts without a step edge or no edge.
		v.set(osc, "fmsrc_phase", 0.25f);
		v.blocks(1);
		Events on;
		on.on(69, t);
		const size_t onAt = v.outL.size();
		v.block(&on);
		v.blocks(1);
		Events off;
		off.off(69, (t * 7u) % 400u);
		const size_t offAt = v.outL.size();
		v.block(&off);
		CHECK(largestStep(v.outL, onAt, onAt + kFrames) <= stepBound(a, 69, edge));
		CHECK(largestStep(v.outL, offAt, offAt + kFrames) <= stepBound(a, 69, edge));
		CHECK(v.sounding() == 0);
	}
}

TEST_CASE("chain plugin: a ninth note's steal and a choke fade their voices, with no step beyond the voices' slopes") {
	const float a = heldPeak(69); // every Oscillator voice has this peak; the bound sums each voice's at its own key
	REQUIRE(a > 0.25f);
	const int fade = static_cast<int>(std::lround(rack::ChainVoices::kFadeSeconds * kRate));
	for (const uint32_t t : { 11u, 140u, 263u, 307u, 389u, 460u }) {
		CAPTURE(t);
		Venue v;
		(void)v.add("fmsrc");
		Events eight;
		float bound = 0.0f;
		for (int16_t k = 60; k < 68; ++k) {
			eight.on(k);
			bound += stepBound(a, k, fade);
		}
		v.block(&eight);
		v.blocks(1);
		Events ninth;
		ninth.on(68, t);
		bound += stepBound(a, 68, fade);
		const size_t stealAt = v.outL.size();
		v.block(&ninth);
		CHECK(largestStep(v.outL, stealAt, stealAt + kFrames) <= bound);
		CHECK(v.engine().chainVoices()->stealsForTest() == 1);
		v.blocks(1);
		CHECK(v.keys() == std::multiset<int> { 61, 62, 63, 64, 65, 66, 67, 68 });
		Events choke;
		choke.note(CLAP_EVENT_NOTE_CHOKE, -1, (t * 5u) % 450u, -1, -1);
		const size_t chokeAt = v.outL.size();
		v.block(&choke);
		CHECK(largestStep(v.outL, chokeAt, chokeAt + kFrames) <= bound);
		v.blocks(1);
		CHECK(v.sounding() == 0);
		CHECK(v.silentFor(1));
	}
}

TEST_CASE("chain plugin: the voice count returns to zero within the release of the last note-off, and not before") {
	Venue v;
	(void)v.add("fmsrc");
	const int release = v.engine().chainVoices()->releaseSamples();
	REQUIRE(release < kFrames / 4);
	Events chord;
	chord.on(60).on(64).on(67);
	v.block(&chord);
	v.blocks(1);
	// AN OFF WHOSE RELEASE ENDS INSIDE ITS BLOCK: gone at the block's end.
	Events early;
	early.off(60, 100);
	v.block(&early);
	CHECK(v.sounding() == 2);
	// AN OFF WHOSE RELEASE RUNS PAST ITS BLOCK'S END: still sounding at it, gone at the next.
	Events late;
	late.off(64, static_cast<uint32_t>(kFrames - release / 2)).off(67, static_cast<uint32_t>(kFrames - release / 2));
	v.block(&late);
	CHECK(v.sounding() == 2);
	v.block();
	CHECK(v.sounding() == 0);
}

TEST_CASE("chain plugin: the same key struck again during its release takes a new voice, with no step, and leaves one") {
	const float a = heldPeak(69);
	Venue v;
	(void)v.add("fmsrc");
	const int release = v.engine().chainVoices()->releaseSamples();
	Events on;
	on.on(69);
	v.block(&on);
	v.blocks(1);
	Events again;
	again.off(69, 200).on(69, static_cast<uint32_t>(200 + release / 2));
	const size_t at = v.outL.size();
	v.block(&again);
	CHECK(largestStep(v.outL, at, at + kFrames) <= 2.0f * stepBound(a, 69, release));
	CHECK(v.sounding() == 1);
	v.blocks(4);
	CHECK(v.sounding() == 1);
	CHECK(amplitudeAt(v.outL, 2 * kFrames, 440.0) > 0.25);
}

TEST_CASE("chain plugin: after the last release the chain's output is exactly zero, sample for sample") {
	Venue v;
	(void)v.add("fmsrc");
	const int release = v.engine().chainVoices()->releaseSamples();
	Events chord;
	chord.on(57).on(64).on(69);
	v.block(&chord);
	v.blocks(2);
	Events offs;
	offs.off(57, 40).off(64, 50).off(69, 60);
	const size_t at = v.outL.size();
	v.block(&offs);
	v.blocks(3);
	const size_t quiet = at + static_cast<size_t>(60 + release);
	CHECK(std::all_of(v.outL.begin() + static_cast<std::ptrdiff_t>(quiet), v.outL.end(), [](float x) { return x == 0.0f; }));
	CHECK(v.sounding() == 0);
}

TEST_CASE("chain plugin: a latent Poly device after the Oscillator runs on the bus, and the editor says so") {
	Venue v;
	const uint32_t osc = v.add("fmsrc");
	const uint32_t spectral = v.add("spectral");
	v.set(spectral, "spectral_poly", 1.0f);
	v.blocks(2);
	const rack::RackBridge& b = v.bridge();
	const rack::RackEngine& e = v.engine();
	REQUIRE(e.latencySamples(kRate) > 0); // the case is about a latent device
	CHECK(b.runsPerVoice(osc));
	CHECK(e.polyForTest(e.slotOf(osc)));
	CHECK_FALSE(e.polyForTest(e.slotOf(spectral)));
	CHECK_FALSE(b.runsPerVoice(spectral));
}

TEST_CASE("chain plugin: every Poly-capable device's latency is a function of its row, asked with no instance") {
	// WHAT `RackBridge::inVoiceStage` RESTS ON: it asks a Poly device's latency of the record's row, never of a running instance.
	size_t asked = 0;
	for (const device::Descriptor& entry : kDevices) {
		const device::Descriptor* d = &entry;
		if (d->audio == nullptr || d->traits.perVoiceControl < 0 || d->audio->latencySamples == nullptr) {
			continue;
		}
		CAPTURE(d->traits.tag);
		std::vector<float> row(d->params.size());
		for (size_t c = 0; c < row.size(); ++c) {
			row[c] = static_cast<float>(d->params[c].def);
		}
		const uint32_t latency = d->audio->latencySamples(nullptr, row.data(), row.size(), kRate);
		CHECK(latency < static_cast<uint32_t>(kRate));
		++asked;
	}
	CHECK(asked >= 1); // the Spectral device, at least
}

namespace {

/// A BLOCK OF MIDI 1.0 EVENTS, three bytes each, at their samples.
struct Midi {
	std::vector<clap_event_midi> events;
	clap_input_events in {};
	Midi() {
		in.ctx = this;
		in.size = [](const clap_input_events* l) -> uint32_t { return static_cast<uint32_t>(static_cast<const Midi*>(l->ctx)->events.size()); };
		in.get = [](const clap_input_events* l, uint32_t i) -> const clap_event_header* {
			return &static_cast<const Midi*>(l->ctx)->events[i].header;
		};
	}
	Midi(const Midi&) = delete;
	Midi& operator=(const Midi&) = delete;
	Midi& push(uint32_t time, uint8_t status, uint8_t d1, uint8_t d2) {
		clap_event_midi e {};
		e.header.size = sizeof(e);
		e.header.time = time;
		e.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
		e.header.type = CLAP_EVENT_MIDI;
		e.port_index = 0;
		e.data[0] = status;
		e.data[1] = d1;
		e.data[2] = d2;
		events.push_back(e);
		return *this;
	}
};

} // namespace

TEST_CASE("chain plugin: a MIDI all-notes-off and an all-sound-off each end every chain voice, the output reaching exact zero") {
	for (const uint8_t cc : { uint8_t { 123 }, uint8_t { 120 } }) {
		for (const bool arp : { false, true }) {
			CAPTURE(static_cast<int>(cc));
			CAPTURE(arp);
			Venue v;
			if (arp) {
				const uint32_t id = v.add(mod::arp::kTraits.tag);
				v.bridge().setField(id, static_cast<size_t>(mod::arp::Param::Gate), 2.0f); // a step always sounding
			}
			(void)v.add("fmsrc");
			Midi chord;
			chord.push(0, 0x92, 60, 100).push(0, 0x92, 64, 100).push(0, 0x92, 67, 100); // channel 3
			v.block(&chord.in);
			v.blocks(arp ? 20 : 2);
			REQUIRE(v.sounding() > 0);
			if (!arp) {
				REQUIRE(v.sounding() == 3);
			}
			Midi all;
			all.push(200, 0xB2, cc, 0);
			v.block(&all.in);
			v.blocks(3);
			CHECK(v.sounding() == 0);
			CHECK(v.silentFor(2));
		}
	}
}

//--------------------------------------------------------------------------------------------------//
// PER-VOICE MODULATORS IN THE CHAIN'S LANE: a Poly envelope shapes each voice, and keeps it while it //
// releases.                                                                                         //
//--------------------------------------------------------------------------------------------------//
namespace {

/// THE CHAIN PLUGIN'S LANE, through the rack test extension.
rack::RackBridge& laneOf(const Venue& v) {
	REQUIRE(v.test()->lane_bridge != nullptr);
	auto* b = static_cast<rack::RackBridge*>(v.test()->lane_bridge(v.plugin));
	REQUIRE(b != nullptr);
	return *b;
}

void setKey(rack::RackBridge& b, DeviceInstanceId id, const char* key, float value) {
	const device::Descriptor* d = b.descriptorOf(id);
	REQUIRE(d != nullptr);
	for (size_t c = 0; c < d->params.size(); ++c) {
		if (std::strcmp(d->params[c].key, key) == 0) {
			b.setField(id, c, value);
			return;
		}
	}
	FAIL("no control keyed " << key);
}

size_t keyAt(const rack::RackBridge& b, DeviceInstanceId id, const char* key) {
	const device::Descriptor* d = b.descriptorOf(id);
	REQUIRE(d != nullptr);
	for (size_t c = 0; c < d->params.size(); ++c) {
		if (std::strcmp(d->params[c].key, key) == 0) {
			return c;
		}
	}
	FAIL("no control keyed " << key);
	return 0;
}

/// AN OSCILLATOR AT LEVEL 0 WITH A LANE ENVELOPE ROUTED FULLY INTO ITS LEVEL: the voice's loudness IS the envelope. `poly` is the
/// envelope's Poly switch; times in seconds.
struct EnvelopeChain {
	Venue v;
	uint32_t osc = 0;
	DeviceInstanceId env = kNoInstance;
	EnvelopeChain(bool poly, double attack, double release, float sustain = 1.0f) {
		osc = v.add("fmsrc");
		v.set(osc, "fmsrc_level", 0.0f);
		rack::RackBridge& lane = laneOf(v);
		env = lane.addDevice("DHDS");
		REQUIRE(env != kNoInstance);
		setKey(lane, env, "env_poly", poly ? 1.0f : 0.0f);
		setKey(lane, env, "env_attack", static_cast<float>(std::log2(attack)));
		setKey(lane, env, "env_sustain", sustain);
		setKey(lane, env, "env_release", static_cast<float>(std::log2(release)));
		v.blocks(2);
		v.bridge().setRouteAmount(backplane::Source::laneOutput(env, 0), backplane::Destination::control(osc, keyAt(v.bridge(), osc, "fmsrc_level")), 1.0f);
		v.blocks(2);
	}
};

/// A PARTIAL'S AMPLITUDE IN THE WINDOW OF `n` SAMPLES STARTING AT `from` of the whole output.
double partialAt(const std::vector<float>& x, size_t from, size_t n, double hz) {
	std::vector<float> w(x.begin() + static_cast<std::ptrdiff_t>(from), x.begin() + static_cast<std::ptrdiff_t>(from + n));
	return amplitudeAt(w, n, hz);
}

} // namespace

TEST_CASE("chain plugin: a Poly lane envelope gives each of two notes its own contour, offset by its own onset") {
	// A HALF-SECOND ATTACK. Note A at sample tA, note B 12000 samples (0.25 s) later: B's contour is A's, 12000 samples on.
	EnvelopeChain c(true, 0.5, 0.05);
	REQUIRE(c.v.engine().anyPerVoice());
	Events a;
	a.on(57, 100);
	const size_t tA = c.v.outL.size() + 100;
	c.v.block(&a);
	constexpr size_t kOffset = 12000;
	while (c.v.outL.size() + kFrames <= tA + kOffset) {
		c.v.block();
	}
	Events b;
	const auto inBlock = static_cast<uint32_t>(tA + kOffset - c.v.outL.size());
	b.on(64, inBlock);
	c.v.block(&b);
	c.v.blocks(60);
	CHECK(c.v.engine().voiceStageModulatedForTest());
	constexpr size_t kWindow = 2048;
	double movedA = 0.0;
	for (size_t at = 0; at + kWindow <= 18000; at += 3000) {
		CAPTURE(at);
		const double levelA = partialAt(c.v.outL, tA + at, kWindow, hzOf(57));
		const double levelB = partialAt(c.v.outL, tA + kOffset + at, kWindow, hzOf(64));
		// THE SAME ENVELOPE, from each note's own onset (the measure differs by the windows' sine phases: 2%).
		CHECK(levelB == doctest::Approx(levelA).epsilon(0.03).scale(0.0));
		CHECK(std::abs(levelB - levelA) < 0.02);
		movedA = std::max(movedA, levelA);
	}
	// NOT VACUOUS: B is silent while A rises, and A rose.
	CHECK(partialAt(c.v.outL, tA + 4000, kWindow, hzOf(64)) < 0.005);
	CHECK(partialAt(c.v.outL, tA + 4000, kWindow, hzOf(57)) > 0.05);
	CHECK(movedA > 0.3);
}

TEST_CASE("chain plugin: a long Poly release keeps the voice sounding for its length, then frees it to exact zero") {
	EnvelopeChain c(true, 0.002, 1.0);
	const int release = c.v.engine().chainVoices()->releaseSamples();
	Events on;
	on.on(69);
	c.v.block(&on);
	c.v.blocks(20);
	const double held = amplitudeAt(c.v.outL, 4096, 440.0);
	REQUIRE(held > 0.25);
	Events off;
	off.off(69, 50);
	const size_t offAt = c.v.outL.size() + 50;
	c.v.block(&off);
	// HALF A SECOND INTO A ONE-SECOND RELEASE: the voice is there, and quieter than it was held.
	while (c.v.outL.size() < offAt + 24000) {
		c.v.block();
	}
	CHECK(c.v.sounding() == 1);
	const double mid = amplitudeAt(c.v.outL, 4096, 440.0);
	CHECK(mid > 0.01);
	CHECK(mid < 0.8 * held);
	// WELL PAST THE RELEASE: freed, and every sample after its end exactly zero.
	while (c.v.outL.size() < offAt + 96000) {
		c.v.block();
	}
	CHECK(c.v.sounding() == 0);
	size_t last = 0;
	for (size_t i = offAt; i < c.v.outL.size(); ++i) {
		if (c.v.outL[i] != 0.0f) {
			last = i;
		}
	}
	CHECK(last > offAt + 24000);                       // it sounded well past the 2 ms edge
	CHECK(last < offAt + 72000 + static_cast<size_t>(release)); // and ended near its envelope's end, not at the cap
	CHECK(c.v.silentFor(20));
}

TEST_CASE("chain plugin: a Poly-off lane envelope gives every voice the one collapsed value, and a release is the 2 ms edge") {
	// POLY OFF: one envelope for the chain, read by every voice alike — the lane's own published value, whatever it is (the lane's
	// mono shapes are handed no gate by this plugin, as before: see the S4 notes) — and no voice outlives its note on its account.
	EnvelopeChain c(false, 0.002, 1.0);
	const float peak = heldPeak(57);
	Events chord;
	chord.on(57).on(64);
	c.v.block(&chord);
	c.v.blocks(20);
	const rack::RackEngine& lane = laneOf(c.v).engineForTest();
	const float collapsed = lane.publishedOutputAt(lane.slotOf(c.env), 0);
	const double a = amplitudeAt(c.v.outL, 4096, hzOf(57));
	const double b = amplitudeAt(c.v.outL, 4096, hzOf(64));
	CHECK(std::abs(a - static_cast<double>(peak * collapsed)) < 0.01);
	CHECK(std::abs(b - static_cast<double>(peak * collapsed)) < 0.01);
	CHECK(std::abs(a - b) < 0.01);
	Events offs;
	offs.off(57, 10).off(64, 10);
	c.v.block(&offs);
	CHECK(c.v.sounding() == 0); // the 2 ms edge, inside the block
}

TEST_CASE("chain plugin: a ninth note steals the oldest of eight voices in a long release, with no step beyond their slopes") {
	EnvelopeChain c(true, 0.002, 2.0);
	const float a = heldPeak(69); // an Oscillator voice's peak at level 1, the most any voice here reaches
	Events eight;
	float bound = 0.0f;
	const int fade = c.v.engine().chainVoices()->fadeSamples();
	for (int16_t k = 60; k < 68; ++k) {
		eight.on(k);
		bound += stepBound(a, k, fade);
	}
	c.v.block(&eight);
	c.v.blocks(10);
	Events offs;
	for (int16_t k = 60; k < 68; ++k) {
		offs.off(k, 5);
	}
	c.v.block(&offs);
	c.v.blocks(10);
	REQUIRE(c.v.sounding() == 8); // every one still in its two-second release
	Events ninth;
	ninth.on(68, 301);
	bound += stepBound(a, 68, fade);
	const size_t at = c.v.outL.size();
	c.v.block(&ninth);
	CHECK(c.v.engine().chainVoices()->stealsForTest() == 1);
	CHECK(largestStep(c.v.outL, at, at + kFrames) <= bound);
	c.v.blocks(1);
	const std::multiset<int> keys = c.v.keys();
	CHECK(keys.count(60) == 0);
	CHECK(keys.count(68) == 1);
	CHECK(keys.size() == 8);
}

TEST_CASE("chain plugin: a Poly envelope in the chain itself shapes each voice from its own onset and keeps its release") {
	// THE SAME ENVELOPE AS A DEVICE OF THE CHAIN, not of its lane: the engine writes its own per-voice cells and asks its own modulators.
	Venue v;
	rack::RackBridge& b = v.bridge();
	const uint32_t env = v.add("DHDS");
	setKey(b, env, "env_poly", 1.0f);
	setKey(b, env, "env_attack", static_cast<float>(std::log2(0.5)));
	setKey(b, env, "env_sustain", 1.0f);
	setKey(b, env, "env_release", static_cast<float>(std::log2(1.0)));
	const uint32_t osc = v.add("fmsrc");
	v.set(osc, "fmsrc_level", 0.0f);
	b.setRouteAmount(backplane::Source::output(env, 0), backplane::Destination::control(osc, keyAt(b, osc, "fmsrc_level")), 1.0f);
	v.blocks(2);
	Events a;
	a.on(57, 0);
	const size_t tA = v.outL.size();
	v.block(&a);
	constexpr size_t kOffset = 12288; // 24 blocks
	v.blocks(23);
	Events second;
	second.on(64, 0);
	v.block(&second);
	v.blocks(40);
	CHECK(v.engine().voiceStageModulatedForTest());
	for (size_t at : { 2048u, 6144u, 10240u }) {
		CAPTURE(at);
		const double levelA = partialAt(v.outL, tA + at, 2048, hzOf(57));
		const double levelB = partialAt(v.outL, tA + kOffset + at, 2048, hzOf(64));
		CHECK(std::abs(levelB - levelA) < 0.02);
		CHECK(levelA > 0.05);
	}
	// A ONE-SECOND RELEASE: still sounding half a second after the off, freed and exactly silent after it ends.
	Events offs;
	offs.off(57).off(64);
	v.block(&offs);
	v.blocks(47);
	CHECK(v.sounding() == 2);
	v.blocks(140);
	CHECK(v.sounding() == 0);
	CHECK(v.silentFor(20));
}

//--------------------------------------------------------------------------------------------------//
// MIDI CONTROLLERS ON THE NOTE ROAD (`NoteEvent::Kind::Midi`): carried raw, in time order with the    //
// notes, through every note device and container, never in a note's place.                         //
//--------------------------------------------------------------------------------------------------//
namespace {

using Heard = Venue::Heard;

Heard midiHeard(int64_t sample, uint8_t s0, uint8_t s1, uint8_t s2) {
	Heard h;
	h.sample = sample;
	h.type = CLAP_EVENT_MIDI;
	h.key = -1;
	h.channel = static_cast<int16_t>(s0 & 0x0F);
	h.bytes = { s0, s1, s2 };
	return h;
}

Heard noteHeard(int64_t sample, uint16_t type, int16_t key, int16_t channel) {
	Heard h;
	h.sample = sample;
	h.type = type;
	h.key = key;
	h.channel = channel;
	return h;
}

/// THE CONTROLLER STREAM: a bend, the sustain pedal, channel pressure, poly pressure and a program change, at distinct samples of
/// one block, on channel 2, around a note on and off on the same channel.
void pushControllers(Midi& m, uint32_t base) {
	m.push(base + 40, 0xE2, 0x00, 0x50);  // pitch bend
	m.push(base + 80, 0xB2, 64, 127);     // sustain down
	m.push(base + 120, 0xD2, 0x30, 0x00); // channel pressure
	m.push(base + 160, 0xA2, 60, 0x20);   // poly pressure on key 60
	m.push(base + 200, 0xC2, 5, 0x00);    // program change
}

std::vector<Heard> controllersOf(const std::vector<Heard>& heard) {
	std::vector<Heard> out;
	for (const Heard& h : heard) {
		if (h.type == CLAP_EVENT_MIDI) {
			out.push_back(h);
		}
	}
	return out;
}

std::vector<Heard> notesOf(const std::vector<Heard>& heard) {
	std::vector<Heard> out;
	for (const Heard& h : heard) {
		if (h.type != CLAP_EVENT_MIDI) {
			out.push_back(h);
		}
	}
	return out;
}

} // namespace

TEST_CASE("chain plugin: MIDI controllers among notes reach the end of the chain's note road byte for byte, at their samples, in order") {
	Venue v;
	(void)v.add("flt1"); // an effect: no note device, the road is the engine's own
	v.heard.clear();
	const int64_t at = v.at;
	Midi in;
	in.push(10, 0x92, 60, 100); // note on, channel 2
	pushControllers(in, 0);
	in.push(300, 0x82, 60, 0);  // note off
	v.block(&in.in);
	const std::vector<Heard> want = {
		noteHeard(at + 10, CLAP_EVENT_NOTE_ON, 60, 2), midiHeard(at + 40, 0xE2, 0x00, 0x50), midiHeard(at + 80, 0xB2, 64, 127),
		midiHeard(at + 120, 0xD2, 0x30, 0), midiHeard(at + 160, 0xA2, 60, 0x20), midiHeard(at + 200, 0xC2, 5, 0),
		noteHeard(at + 300, CLAP_EVENT_NOTE_OFF, 60, 2),
	};
	REQUIRE(v.heard.size() == want.size());
	for (size_t i = 0; i < want.size(); ++i) {
		CAPTURE(i);
		CHECK(v.heard[i] == want[i]);
	}
}

TEST_CASE("chain plugin: MIDI controllers pass through an Arp, a Chain and a two-chain Rack once each, and the Arp's own notes do not move") {
	const auto run = [](bool withControllers, const char* container) {
		Venue v;
		const uint32_t arp = v.add(mod::arp::kTraits.tag);
		v.bridge().setField(arp, static_cast<size_t>(mod::arp::Param::Gate), 0.5f);
		if (container != nullptr) {
			const uint32_t id = v.add(container);
			if (std::strcmp(container, "RACK") == 0) {
				auto* rack = rack::parallel::rackOf(v.bridge().containerSurfaceOf(id));
				REQUIRE(rack != nullptr);
				while (rack->chainCount() < 2) {
					(void)rack->addChain();
					v.blocks(1);
				}
				// A NOTE DEVICE IN EACH CHAIN, so the Rack merges what its chains let out (an empty chain is passed over).
				for (size_t c = 0; c < 2; ++c) {
					REQUIRE(rack->chainAt(c) != nullptr);
					REQUIRE(rack->chainAt(c)->bridge() != nullptr);
					REQUIRE(rack->chainAt(c)->bridge()->addDevice("NEXP") != kNoInstance);
				}
				v.blocks(2);
			}
		}
		v.blocks(2);
		v.heard.clear();
		const int64_t at = v.at;
		for (int b = 0; b < 96; ++b) { // the chord held across the blocks (a second: eight sixteenths), a controller stream in every one
			Midi in;
			if (b == 0) {
				in.push(0, 0x92, 60, 100).push(0, 0x92, 64, 100);
			}
			if (withControllers) {
				pushControllers(in, 0);
			}
			v.block(&in.in);
		}
		return std::make_pair(at, v.heard);
	};
	for (const char* container : { static_cast<const char*>(nullptr), "cmps", "RACK" }) {
		CAPTURE(std::string(container == nullptr ? "none" : container));
		const auto [at, with] = run(true, container);
		const auto [atPlain, without] = run(false, container);
		// THE ARP'S STEPS, sample for sample, with and without the stream beside them; and there are steps.
		CHECK(notesOf(with) == notesOf(without));
		CHECK(notesOf(with).size() >= 12);
		// EVERY CONTROLLER ONCE, at its sample, in its order, byte for byte.
		const std::vector<Heard> got = controllersOf(with);
		REQUIRE(got.size() == 96u * 5u);
		for (size_t b = 0; b < 96; ++b) {
			const int64_t base = at + static_cast<int64_t>(b) * kFrames;
			CHECK(got[b * 5 + 0] == midiHeard(base + 40, 0xE2, 0x00, 0x50));
			CHECK(got[b * 5 + 1] == midiHeard(base + 80, 0xB2, 64, 127));
			CHECK(got[b * 5 + 2] == midiHeard(base + 120, 0xD2, 0x30, 0));
			CHECK(got[b * 5 + 3] == midiHeard(base + 160, 0xA2, 60, 0x20));
			CHECK(got[b * 5 + 4] == midiHeard(base + 200, 0xC2, 5, 0));
		}
		(void)atPlain;
	}
}

TEST_CASE("chain plugin: a full note list keeps every note on and off and gives up controllers") {
	Venue v;
	(void)v.add("flt1");
	v.heard.clear();
	const int64_t at = v.at;
	Midi in;
	// 250 CONTROLLERS FIRST, then 60 note events behind them: more than the 256 the list holds.
	for (uint32_t i = 0; i < 250; ++i) {
		in.push(i, 0xB0, 1, static_cast<uint8_t>(i & 0x7F)); // the mod wheel, densely
	}
	for (uint32_t i = 0; i < 30; ++i) {
		in.push(260 + i * 4, 0x90, static_cast<uint8_t>(40 + i), 90);
		in.push(262 + i * 4, 0x80, static_cast<uint8_t>(40 + i), 0);
	}
	v.block(&in.in);
	std::vector<Heard> want;
	for (uint32_t i = 0; i < 30; ++i) {
		want.push_back(noteHeard(at + 260 + i * 4, CLAP_EVENT_NOTE_ON, static_cast<int16_t>(40 + i), 0));
		want.push_back(noteHeard(at + 262 + i * 4, CLAP_EVENT_NOTE_OFF, static_cast<int16_t>(40 + i), 0));
	}
	CHECK(notesOf(v.heard) == want);
	// THE CONTROLLERS THAT FIT, in order: the first ones, up to the room the notes left them.
	const std::vector<Heard> got = controllersOf(v.heard);
	CHECK(got.size() + want.size() <= 256u);
	CHECK(got.size() < 250u);
	CHECK(got.size() >= 128u);
	for (size_t i = 0; i < got.size(); ++i) {
		CAPTURE(i);
		CHECK(got[i] == midiHeard(at + static_cast<int64_t>(i), 0xB0, 1, static_cast<uint8_t>(i & 0x7F)));
	}
}

TEST_CASE("chain plugin: MIDI all-notes-off and all-sound-off each leave as one wildcard end, and not also as the raw CC") {
	for (const uint8_t cc : { uint8_t { 123 }, uint8_t { 120 } }) {
		CAPTURE(static_cast<int>(cc));
		Venue v;
		(void)v.add("flt1");
		v.heard.clear();
		const int64_t at = v.at;
		Midi in;
		in.push(30, 0xB3, cc, 0);
		v.block(&in.in);
		REQUIRE(v.heard.size() == 1);
		CHECK(v.heard[0] == noteHeard(at + 30, cc == 123 ? CLAP_EVENT_NOTE_OFF : CLAP_EVENT_NOTE_CHOKE, -1, 3));
	}
}

#if defined(__linux__)
TEST_CASE("chain plugin: DAW MIDI into the chain reaches a hosted instrument with the same bytes at the same sample, and still leaves the chain") {
	hosting::setHostingEnabled(true);
	fx::plugin::setEnvOverrideAllowed(true);
	::setenv(fx::plugin::kPathVariable, FEATHERS_CLAP_INSTRUMENT_PATH, 1);
	// THE PROBE'S OWN EXPORTS: a note port that reads MIDI only, and its record read without the instance (`instrument_ext.h`).
	hosting::Module probe;
	std::string error;
	REQUIRE_MESSAGE(probe.open(FEATHERS_CLAP_INSTRUMENT_PATH, error), error);
	const auto dialect = reinterpret_cast<void (*)(uint32_t)>(probe.symbol("feathers_probe_instrument_dialect"));
	const auto logged = reinterpret_cast<uint32_t (*)()>(probe.symbol("feathers_probe_instrument_logged"));
	const auto event = reinterpret_cast<void (*)(uint32_t, test::instrument::Event*)>(probe.symbol("feathers_probe_instrument_event"));
	REQUIRE(dialect != nullptr);
	REQUIRE(logged != nullptr);
	REQUIRE(event != nullptr);
	dialect(1);
	{
		Venue v;
		(void)v.add(fx::plugin::kTraits.tag);
		v.blocks(2);
		v.heard.clear();
		const uint32_t before = logged();
		Midi in;
		in.push(10, 0x92, 60, 100);
		pushControllers(in, 0);
		in.push(300, 0x82, 60, 0);
		v.block(&in.in);
		const std::vector<std::pair<uint32_t, std::array<uint8_t, 3>>> want = {
			{ 10, { 0x92, 60, 100 } }, { 40, { 0xE2, 0x00, 0x50 } }, { 80, { 0xB2, 64, 127 } }, { 120, { 0xD2, 0x30, 0 } },
			{ 160, { 0xA2, 60, 0x20 } }, { 200, { 0xC2, 5, 0 } }, { 300, { 0x82, 60, 0 } },
		};
		REQUIRE(logged() - before == want.size());
		test::instrument::Event first;
		event(before, &first);
		for (uint32_t i = 0; i < want.size(); ++i) {
			CAPTURE(i);
			test::instrument::Event e;
			event(before + i, &e);
			CHECK(e.type == CLAP_EVENT_MIDI);
			CHECK(e.midi == want[i].second);
			CHECK(e.frame - first.frame == want[i].first - want[0].first); // the same samples apart as the DAW put them (the chain runs its devices in sub-blocks)
		}
		CHECK(first.time == 10); // the first sub-block starts with the DAW's block
		// THE HOSTED DEVICE ONLY LISTENS: the controllers leave the chain as they would without it.
		CHECK(controllersOf(v.heard).size() == 5);
		CHECK(notesOf(v.heard).size() == 2);
	}
	dialect(0);
	::unsetenv(fx::plugin::kPathVariable);
}
#endif

TEST_CASE("chain plugin: an emitter's room is made by giving up the latest controllers, never a note, and what is kept keeps its order") {
	// 200 events: a note on every fourth place (50 notes), a controller in the others (150), each stamped with its place.
	std::array<device::NoteEvent, 200> list {};
	for (size_t i = 0; i < list.size(); ++i) {
		device::NoteEvent& e = list[i];
		e.timeSamples = static_cast<uint32_t>(i);
		if (i % 4 == 0) {
			e.kind = device::NoteEvent::Kind::On;
			e.key = static_cast<int16_t>(i / 4);
		}
		else {
			e.kind = device::NoteEvent::Kind::Midi;
			e.key = -1;
			e.midiStatus = 0xB0;
			e.midiData1 = static_cast<uint8_t>(i & 0x7f);
		}
	}
	const size_t kept = rack::RackEngine::dropControllersFor(list.data(), list.size(), 120);
	REQUIRE(kept == 120);
	// 80 controllers go, the latest: of the 150, the first 70 stay. Controller k (0-based, in order) sat at place k + k / 3 + 1.
	size_t notes = 0;
	size_t controllers = 0;
	for (size_t i = 0; i < kept; ++i) {
		CAPTURE(i);
		if (i > 0) {
			CHECK(list[i].timeSamples > list[i - 1].timeSamples);
		}
		if (device::isControllerEvent(list[i])) {
			CHECK(list[i].timeSamples == controllers + controllers / 3 + 1);
			++controllers;
		}
		else {
			CHECK(list[i].timeSamples == notes * 4);
			++notes;
		}
	}
	CHECK(notes == 50);
	CHECK(controllers == 70);
	// A LIST THAT FITS is untouched.
	CHECK(rack::RackEngine::dropControllersFor(list.data(), kept, 120) == 120);
}

#if defined(__linux__)
TEST_CASE("chain plugin: a hosted MIDI-only instrument is let go of a held pedal, bend and pressure once, and its held notes are ended, by a bypass, a CC123 and a CC120 from the DAW") {
	hosting::setHostingEnabled(true);
	fx::plugin::setEnvOverrideAllowed(true);
	::setenv(fx::plugin::kPathVariable, FEATHERS_CLAP_INSTRUMENT_PATH, 1);
	hosting::Module probe;
	std::string error;
	REQUIRE_MESSAGE(probe.open(FEATHERS_CLAP_INSTRUMENT_PATH, error), error);
	const auto dialect = reinterpret_cast<void (*)(uint32_t)>(probe.symbol("feathers_probe_instrument_dialect"));
	const auto logged = reinterpret_cast<uint32_t (*)()>(probe.symbol("feathers_probe_instrument_logged"));
	const auto event = reinterpret_cast<void (*)(uint32_t, test::instrument::Event*)>(probe.symbol("feathers_probe_instrument_event"));
	REQUIRE(dialect != nullptr);
	REQUIRE(logged != nullptr);
	REQUIRE(event != nullptr);
	using Bytes = std::array<uint8_t, 3>;
	// WHAT THE PROBE WAS HANDED FROM RECORD `from` ON, as bytes in order (every event it records carries them: its port reads MIDI only).
	const auto since = [&](uint32_t from) {
		std::vector<Bytes> got;
		for (uint32_t i = from; i < logged(); ++i) {
			test::instrument::Event e;
			event(i, &e);
			got.push_back(e.midi);
		}
		return got;
	};
	const auto count = [](const std::vector<Bytes>& got, Bytes b) { return std::count(got.begin(), got.end(), b); };
	const char* const kTriggers[] = { "bypass", "CC123 all notes off", "CC120 all sound off" };
	dialect(1);
	for (int t = 0; t < 3; ++t) {
		CAPTURE(std::string(kTriggers[t]));
		Venue v;
		const uint32_t id = v.add(fx::plugin::kTraits.tag);
		v.blocks(2);
		const uint32_t before = logged();
		// THE PASSAGE: two notes, the pedal down, a bend off centre, a channel pressure, and one note let up (the pedal would hold it); the other stays held.
		Midi in;
		in.push(10, 0x90, 60, 100);
		in.push(12, 0x90, 64, 100);
		in.push(20, 0xB0, 64, 127);
		in.push(30, 0xE0, 0x00, 0x60);
		in.push(40, 0xD0, 0x40, 0x00);
		in.push(100, 0x80, 60, 0);
		v.block(&in.in);
		const std::vector<Bytes> passage = since(before);
		const std::vector<Bytes> wantPassage = { { 0x90, 60, 100 }, { 0x90, 64, 100 }, { 0xB0, 64, 127 }, { 0xE0, 0x00, 0x60 }, { 0xD0, 0x40, 0 }, { 0x80, 60, 0 } };
		REQUIRE(passage == wantPassage);
		std::vector<uint64_t> frames;
		for (uint32_t i = before; i < logged(); ++i) {
			test::instrument::Event e;
			event(i, &e);
			frames.push_back(e.frame);
		}
		const std::vector<uint64_t> gaps = { 0, 2, 10, 20, 30, 90 }; // the DAW's samples, less the first
		for (size_t i = 0; i < frames.size(); ++i) {
			CAPTURE(i);
			CHECK(frames[i] - frames[0] == gaps[i]);
		}
		// THE TRIGGER.
		const uint32_t mark = logged();
		const auto trigger = [&] {
			if (t == 0) {
				v.set(id, "enabled", 0.0f); // the user's bypass, through the bridge as the editor and the host set it
				v.blocks(4);
				v.set(id, "enabled", 1.0f);
				v.blocks(2);
			}
			else {
				Midi panic;
				panic.push(5, 0xB0, t == 1 ? 123 : 120, 0);
				v.block(&panic.in);
				v.blocks(1);
			}
		};
		trigger();
		const std::vector<Bytes> released = since(mark);
		CAPTURE(released.size());
		CHECK(count(released, { 0xB0, 64, 0 }) == 1);    // the pedal up, once
		CHECK(count(released, { 0xE0, 0x00, 0x40 }) == 1); // the bend centred (8192), once
		CHECK(count(released, { 0xD0, 0x00, 0x00 }) == 1); // the pressure to 0, once
		CHECK(count(released, { 0x80, 64, 0 }) == 1);    // the note still held, ended once
		CHECK(count(released, { 0x80, 60, 0 }) == 0);    // the one already ended is not ended again
		CHECK(released.size() == 4);                     // nothing else: no raw CC123/120, no mod wheel
		// THE ORDER: a release ends the notes and then lets go of the channel; a panic lets go of the channel ahead of the ends it asks for.
		const std::vector<Bytes> neutral = { { 0xB0, 64, 0 }, { 0xE0, 0x00, 0x40 }, { 0xD0, 0x00, 0x00 } };
		std::vector<Bytes> wantReleased = neutral;
		if (t == 0) {
			wantReleased.insert(wantReleased.begin(), Bytes { 0x80, 64, 0 });
		}
		else {
			wantReleased.push_back(Bytes { 0x80, 64, 0 });
		}
		CHECK(released == wantReleased);
		// A SECOND TIME: nothing is left to let go.
		const uint32_t again = logged();
		trigger();
		CHECK(since(again).empty());
	}
	dialect(0);
	::unsetenv(fx::plugin::kPathVariable);
}
#endif
