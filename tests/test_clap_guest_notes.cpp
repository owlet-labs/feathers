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

#include "clap_probe/instrument_ext.h"
#include "clap_probe/probe_ext.h"
#include "device/registry.h"
#include "fx/plugin/plugin_types.h"
#include "hosting/clap_guest.h"
#include "hosting/hosting_prefs.h"
#include "hosting/module.h"
#include "hosting/plugin_directory.h"
#if defined(FEATHERS_VST3_INSTRUMENT_PATH)
#include "hosting/vst3_module.h"
#endif
#include "plugin/ui/plugin_offer.h"
#include "rack/rack_axes.h"
#include "rack/rack_engine.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <chrono>
#include <numbers>
#include <string>
#include <vector>

#ifndef FEATHERS_CLAP_INSTRUMENT_PATH
#error "the build gives this test the path of the instrument probe .clap (tests/CMakeLists.txt)"
#endif
#ifndef FEATHERS_CLAP_PROBE_PATH
#error "the build gives this test the path of the effect probe .clap (tests/CMakeLists.txt)"
#endif

// **NOTES FOR A HOSTED PLUGIN, AGAINST AN INSTRUMENT WHOSE CONTRACT IS ITS OWN DECLARATION** (`fixtures/clap_probe/instrument_ext.h`): a sine voice per note
// that starts on the sample its event names, no audio input, a CLAP-dialect note port, and a record of every event it was handed. Every expected value is
// computed from that declaration, never from what the code that hosts it did.

using namespace feathers;
namespace inst = feathers::test::instrument;
using HostNote = hosting::HostedPlugin::HostNote;

namespace {

const bool kEnvOverrideOn = (fx::plugin::setEnvOverrideAllowed(true), true);
const bool kHostingOn = (hosting::setHostingEnabled(true), true);

const std::string kInstrumentPath = FEATHERS_CLAP_INSTRUMENT_PATH;
const std::string kEffectPath = FEATHERS_CLAP_PROBE_PATH;
constexpr double kRate = 48000.0;

void setGuestPath(const std::string& path) {
	setenv(fx::plugin::kPathVariable, path.c_str(), 1);
}

std::unique_ptr<hosting::ClapGuest> openGuest(const std::string& path) {
	std::string error;
	auto guest = hosting::ClapGuest::open(path, "", hosting::HostRoads {}, error);
	REQUIRE_MESSAGE(guest != nullptr, error);
	return guest;
}

const inst::Extension& extOf(const clap_plugin* plugin) {
	REQUIRE(plugin != nullptr);
	const auto* ext = static_cast<const inst::Extension*>(plugin->get_extension(plugin, inst::kExtensionId));
	REQUIRE(ext != nullptr);
	return *ext;
}

inst::Event eventAt(const clap_plugin* plugin, uint32_t i) {
	inst::Event e;
	extOf(plugin).event(plugin, i, &e);
	return e;
}

HostNote note(HostNote::Kind kind, int key, uint32_t offset, int32_t id = -1, int channel = 0) {
	HostNote n;
	n.kind = kind;
	n.key = static_cast<int16_t>(key);
	n.offset = offset;
	n.noteId = id;
	n.channel = static_cast<int16_t>(channel);
	n.velocity = kind == HostNote::Kind::On ? 1.0 : 0.0;
	return n;
}

struct Block {
	std::vector<float> l;
	std::vector<float> r;
	explicit Block(int frames) : l(static_cast<size_t>(frames), 0.0f), r(static_cast<size_t>(frames), 0.0f) {}
};

int firstNonzero(const std::vector<float>& v) {
	for (size_t i = 0; i < v.size(); ++i) {
		if (v[i] != 0.0f) {
			return static_cast<int>(i);
		}
	}
	return -1;
}

/// WHAT THE PROBE'S VOICE IS AT `k` SAMPLES AFTER ITS START, from its declaration: amplitude times the cosine of the phase after k steps.
float voiceAt(int key, int k) {
	const double f = 440.0 * std::pow(2.0, (key - 69) / 12.0);
	return static_cast<float>(inst::kAmplitude * std::cos(2.0 * std::numbers::pi * f * k / kRate));
}

} // namespace

TEST_CASE("an instrument that declares no audio input is handed none, and a note port is found") {
	auto guest = openGuest(kInstrumentPath);
	REQUIRE(guest->activate(kRate, 256));
	CHECK(guest->takesNotes());
	CHECK_FALSE(guest->hasAudioInput());
	Block b(64);
	REQUIRE(guest->processStereo(b.l.data(), b.r.data(), 64));
	CHECK(extOf(guest->raw()).audioInputsSeen(guest->raw()) == 0);
}

TEST_CASE("an effect has an audio input, takes no notes, and refuses one") {
	auto guest = openGuest(kEffectPath);
	REQUIRE(guest->activate(kRate, 256));
	CHECK_FALSE(guest->takesNotes());
	CHECK(guest->hasAudioInput());
	CHECK_FALSE(guest->queueNote(note(HostNote::Kind::On, 60, 0)));
	CHECK(guest->heldNotes() == 0);
}

TEST_CASE("a note is refused before the plugin is active and after it is not") {
	auto guest = openGuest(kInstrumentPath);
	CHECK_FALSE(guest->takesNotes());
	CHECK_FALSE(guest->queueNote(note(HostNote::Kind::On, 60, 0)));
	REQUIRE(guest->activate(kRate, 256));
	CHECK(guest->queueNote(note(HostNote::Kind::On, 60, 0)));
	guest->deactivate();
	CHECK_FALSE(guest->takesNotes());
	CHECK(guest->heldNotes() == 0);
}

TEST_CASE("a note on starts the voice on the sample its event names, and the sound that follows is the plugin's own") {
	for (const uint32_t at : { 0u, 1u, 37u, 63u }) {
		CAPTURE(at);
		auto guest = openGuest(kInstrumentPath);
		REQUIRE(guest->activate(kRate, 256));
		HostNote n = note(HostNote::Kind::On, 69, at, 7);
		REQUIRE(guest->queueNote(n));
		CHECK(guest->heldNotes() == 1);
		Block b(64);
		REQUIRE(guest->processStereo(b.l.data(), b.r.data(), 64));
		// THE VALUES: exactly silent before the sample, the declared amplitude on it, the declared cosine after it.
		CHECK(firstNonzero(b.l) == static_cast<int>(at));
		CHECK(b.l[at] == static_cast<float>(inst::kAmplitude));
		CHECK(b.r[at] == b.l[at]);
		for (uint32_t i = at; i < 64; ++i) {
			CHECK(std::fabs(b.l[i] - voiceAt(69, static_cast<int>(i - at))) < 1e-6f);
		}
		// WHAT THE PLUGIN WAS HANDED: one note on, with our id, on its own note port, at that offset.
		const clap_plugin* p = guest->raw();
		REQUIRE(extOf(p).logged(p) == 1);
		const inst::Event e = eventAt(p, 0);
		CHECK(e.type == CLAP_EVENT_NOTE_ON);
		CHECK(e.key == 69);
		CHECK(e.noteId == 7);
		CHECK(e.port == 0);
		CHECK(e.time == at);
		CHECK(e.frame == at);
		CHECK(extOf(p).outOfOrder(p) == 0);
		// THE NEXT BLOCK CONTINUES THE VOICE with no event.
		Block c(64);
		REQUIRE(guest->processStereo(c.l.data(), c.r.data(), 64));
		CHECK(std::fabs(c.l[0] - voiceAt(69, static_cast<int>(64 - at))) < 1e-6f);
		CHECK(extOf(p).logged(p) == 1);
	}
}

TEST_CASE("a note off fades the voice to exact zero, and the plugin's own tail answer does not decide it") {
	auto guest = openGuest(kInstrumentPath);
	REQUIRE(guest->activate(kRate, 256));
	REQUIRE(guest->queueNote(note(HostNote::Kind::On, 60, 0, 1)));
	Block a(64);
	REQUIRE(guest->processStereo(a.l.data(), a.r.data(), 64));
	REQUIRE(guest->queueNote(note(HostNote::Kind::Off, 60, 10, 1)));
	CHECK(guest->heldNotes() == 0);
	const clap_plugin* p = guest->raw();
	uint32_t tail = 99;
	CHECK(guest->tailSamples(&tail));
	CHECK(tail == 0); // it says nothing is left; it is about to ring for kReleaseSamples
	int lastSounding = -1;
	for (int blockNo = 0; blockNo < 12; ++blockNo) {
		Block b(64);
		REQUIRE(guest->processStereo(b.l.data(), b.r.data(), 64));
		const int last = [&] {
			int at = -1;
			for (size_t i = 0; i < b.l.size(); ++i) {
				if (b.l[i] != 0.0f) {
					at = static_cast<int>(i);
				}
			}
			return at;
		}();
		if (last >= 0) {
			lastSounding = blockNo * 64 + last;
		}
	}
	// NON-VACUOUS: it rang past the block that carried the off, and then stopped for good.
	CHECK(lastSounding > 64);
	CHECK(lastSounding <= 10 + static_cast<int>(inst::kReleaseSamples));
	CHECK(extOf(p).sounding(p) == 0);
}

TEST_CASE("an end with a wildcard ends every note it matches, and a choke ends it at once") {
	auto guest = openGuest(kInstrumentPath);
	REQUIRE(guest->activate(kRate, 256));
	REQUIRE(guest->queueNote(note(HostNote::Kind::On, 60, 0, 1)));
	REQUIRE(guest->queueNote(note(HostNote::Kind::On, 64, 0, 2)));
	REQUIRE(guest->queueNote(note(HostNote::Kind::On, 67, 0, 3, 1)));
	CHECK(guest->heldNotes() == 3);
	REQUIRE(guest->queueNote(note(HostNote::Kind::Off, -1, 5, -1, 0))); // any key on channel 0
	CHECK(guest->heldNotes() == 1);
	HostNote choke = note(HostNote::Kind::Choke, 67, 6, 3, 1);
	REQUIRE(guest->queueNote(choke));
	CHECK(guest->heldNotes() == 0);
	Block b(64);
	REQUIRE(guest->processStereo(b.l.data(), b.r.data(), 64));
	const clap_plugin* p = guest->raw();
	CHECK(extOf(p).logged(p) == 5);
	CHECK(eventAt(p, 3).type == CLAP_EVENT_NOTE_OFF);
	CHECK(eventAt(p, 3).key == -1); // the wildcard is the plugin's to read
	CHECK(eventAt(p, 4).type == CLAP_EVENT_NOTE_CHOKE);
	// THE CHOKED VOICE IS GONE AT ONCE; the two faded ones are still ringing at the end of this block.
	CHECK(extOf(p).sounding(p) == 2);
}

TEST_CASE("an end for a note nobody started changes nothing held, and a start with velocity 0 is an end") {
	auto guest = openGuest(kInstrumentPath);
	REQUIRE(guest->activate(kRate, 256));
	REQUIRE(guest->queueNote(note(HostNote::Kind::On, 60, 0, 1)));
	REQUIRE(guest->queueNote(note(HostNote::Kind::Off, 61, 1, 9)));
	CHECK(guest->heldNotes() == 1);
	HostNote zero = note(HostNote::Kind::On, 60, 2, 1);
	zero.velocity = 0.0;
	REQUIRE(guest->queueNote(zero));
	CHECK(guest->heldNotes() == 0);
	Block b(64);
	REQUIRE(guest->processStereo(b.l.data(), b.r.data(), 64));
	const clap_plugin* p = guest->raw();
	REQUIRE(extOf(p).logged(p) == 3);
	CHECK(eventAt(p, 2).type == CLAP_EVENT_NOTE_OFF);
}

TEST_CASE("releasing the notes ends every one the plugin was told of, at the start of the next block, and forgets what waited") {
	auto guest = openGuest(kInstrumentPath);
	REQUIRE(guest->activate(kRate, 256));
	REQUIRE(guest->queueNote(note(HostNote::Kind::On, 60, 0, 1)));
	REQUIRE(guest->queueNote(note(HostNote::Kind::On, 64, 0, 2)));
	Block a(64);
	REQUIRE(guest->processStereo(a.l.data(), a.r.data(), 64));
	const clap_plugin* p = guest->raw();
	extOf(p).clear(p);
	// A START THAT WAITED when the release came must not start now.
	REQUIRE(guest->queueNote(note(HostNote::Kind::On, 72, 20, 3)));
	guest->releaseNotes();
	CHECK(guest->heldNotes() == 0);
	Block b(64);
	REQUIRE(guest->processStereo(b.l.data(), b.r.data(), 64));
	REQUIRE(extOf(p).logged(p) == 2);
	for (uint32_t i = 0; i < 2; ++i) {
		const inst::Event e = eventAt(p, i);
		CHECK(e.type == CLAP_EVENT_NOTE_OFF);
		CHECK(e.time == 0);
	}
	CHECK(eventAt(p, 0).key == 60);
	CHECK(eventAt(p, 0).noteId == 1);
	CHECK(eventAt(p, 1).key == 64);
	CHECK(eventAt(p, 1).noteId == 2);
}

TEST_CASE("the list the plugin gets never goes back in time, and no offset is past the block") {
	auto guest = openGuest(kInstrumentPath);
	REQUIRE(guest->activate(kRate, 256));
	REQUIRE(guest->queueNote(note(HostNote::Kind::On, 60, 50, 1)));
	REQUIRE(guest->queueNote(note(HostNote::Kind::On, 62, 10, 2))); // earlier than the one before: placed at its time
	REQUIRE(guest->queueNote(note(HostNote::Kind::On, 64, 500, 3))); // past the block: its last sample
	Block b(64);
	REQUIRE(guest->processStereo(b.l.data(), b.r.data(), 64));
	const clap_plugin* p = guest->raw();
	REQUIRE(extOf(p).logged(p) == 3);
	CHECK(eventAt(p, 0).time == 50);
	CHECK(eventAt(p, 1).time == 50);
	CHECK(eventAt(p, 2).time == 63);
	CHECK(extOf(p).outOfOrder(p) == 0);
}

TEST_CASE("a note expression reaches the plugin at its offset, with CLAP's own id and the value as it was") {
	auto guest = openGuest(kInstrumentPath);
	REQUIRE(guest->activate(kRate, 256));
	HostNote x;
	x.kind = HostNote::Kind::Expression;
	x.offset = 21;
	x.noteId = 4;
	x.key = 60;
	x.expressionId = CLAP_NOTE_EXPRESSION_PRESSURE;
	x.value = 0.625;
	REQUIRE(guest->queueNote(x));
	CHECK(guest->heldNotes() == 0); // an expression holds nothing
	Block b(64);
	REQUIRE(guest->processStereo(b.l.data(), b.r.data(), 64));
	const clap_plugin* p = guest->raw();
	REQUIRE(extOf(p).logged(p) == 1);
	const inst::Event e = eventAt(p, 0);
	CHECK(e.type == CLAP_EVENT_NOTE_EXPRESSION);
	CHECK(e.expressionId == CLAP_NOTE_EXPRESSION_PRESSURE);
	CHECK(e.value == 0.625);
	CHECK(e.noteId == 4);
	CHECK(e.time == 21);
}

TEST_CASE("the list is bounded: starts stop before the room for ends does, and an end is taken while any room is left") {
	auto guest = openGuest(kInstrumentPath);
	REQUIRE(guest->activate(kRate, 256));
	size_t taken = 0;
	for (int k = 0; k < 200; ++k) {
		taken += guest->queueNote(note(HostNote::Kind::On, k, 0, k)) ? 1u : 0u;
	}
	// THE HELD TABLE IS THE FIRST LIMIT: a note that cannot be tracked is not started (it could never be ended).
	CHECK(taken == 128);
	CHECK(guest->heldNotes() == 128);
	CHECK(guest->notesDropped() == 72);
	size_t ended = 0;
	for (int k = 0; k < 128; ++k) {
		ended += guest->queueNote(note(HostNote::Kind::Off, k, 1, k)) ? 1u : 0u;
	}
	CHECK(ended == 128);
	CHECK(guest->heldNotes() == 0);
	Block b(64);
	REQUIRE(guest->processStereo(b.l.data(), b.r.data(), 64));
	const clap_plugin* p = guest->raw();
	CHECK(extOf(p).logged(p) == 256);
	CHECK(extOf(p).outOfOrder(p) == 0);
}

TEST_CASE("a flush of parameters carries no note, and the notes wait for a block") {
	auto guest = openGuest(kInstrumentPath);
	REQUIRE(guest->activate(kRate, 256));
	REQUIRE(guest->queueNote(note(HostNote::Kind::On, 60, 3, 1)));
	guest->flushParams();
	const clap_plugin* p = guest->raw();
	CHECK(extOf(p).logged(p) == 0);
	Block b(64);
	REQUIRE(guest->processStereo(b.l.data(), b.r.data(), 64));
	CHECK(extOf(p).logged(p) == 1);
}

// ---------------------------------------------------------------------------------------------------------------------------------
// THE DEVICE: a Plugin device in a rack, handed notes by the engine.
// ---------------------------------------------------------------------------------------------------------------------------------

namespace {

const device::Descriptor* findPlugin(void*, const char* tag) {
	return device::sameTag(tag, fx::plugin::kDescriptor.traits.tag) ? &fx::plugin::kDescriptor : nullptr;
}
const device::Catalogue kCatalogue { nullptr, &findPlugin };
constexpr backplane::Axes kAxes { .coreSources = 8, .coreDestinations = 0, .deviceSlots = 4, .outputStride = 8 };

device::NoteEvent onAt(int key, uint32_t at, int32_t id = 1) {
	device::NoteEvent e;
	e.kind = device::NoteEvent::Kind::On;
	e.key = static_cast<int16_t>(key);
	e.timeSamples = at;
	e.noteId = id;
	return e;
}
device::NoteEvent offAt(int key, uint32_t at, int32_t id = 1) {
	device::NoteEvent e = onAt(key, at, id);
	e.kind = device::NoteEvent::Kind::Off;
	e.velocity = 0.0;
	return e;
}

struct Seat {
	rack::RackEngine engine { kAxes, kCatalogue };
	size_t slot = rack::RackEngine::kNoSlot;
	explicit Seat(const std::string& path) {
		setGuestPath(path);
		engine.prepare(kRate, 4096);
		slot = engine.addDevice(fx::plugin::kDescriptor.traits.tag);
		REQUIRE(slot != rack::RackEngine::kNoSlot);
		engine.prepare(kRate, 4096);
	}
	void* storage() { return engine.slotAtLane(slot).storage.get(); }
	[[nodiscard]] const hosting::HostedPlugin* guest() { return fx::plugin::hostedForTest(storage()); }
	[[nodiscard]] const clap_plugin* raw() {
		const auto* g = dynamic_cast<const hosting::ClapGuest*>(guest());
		return g != nullptr ? g->raw() : nullptr;
	}
	void run(const std::vector<device::NoteEvent>& notes, Block& b, int frames) {
		engine.setBlockNotes(notes.data(), notes.size());
		engine.processStereo(b.l.data(), b.r.data(), frames, backplane::unknownBlock());
	}
};

} // namespace

TEST_CASE("a Plugin device holding an instrument hears the host's notes on their own samples, whatever the block sizes and the tick phase") {
	for (const int lead : { 0, 37, 63, 64, 100 }) {
		for (const int at0 : { 0, 10, 40, 130 }) {
			CAPTURE(lead);
			CAPTURE(at0);
			Seat seat(kInstrumentPath);
			REQUIRE(fx::plugin::statusForTest(seat.storage()).active);
			REQUIRE(seat.guest()->takesNotes());
			if (lead > 0) {
				Block a(lead);
				seat.run({}, a, lead);
			}
			Block b(256);
			seat.run({ onAt(69, static_cast<uint32_t>(at0), 5) }, b, 256);
			const clap_plugin* p = seat.raw();
			REQUIRE(p != nullptr);
			// THE PLUGIN'S OWN RECORD: the sample the engine's note fell on is the host's sample (lead + at0), counted from the first block the plugin processed.
			REQUIRE(extOf(p).logged(p) == 1);
			const inst::Event e = eventAt(p, 0);
			CHECK(e.type == CLAP_EVENT_NOTE_ON);
			CHECK(e.key == 69);
			CHECK(e.noteId == 5);
			CHECK(e.frame == static_cast<uint64_t>(lead + at0));
			// AND THE SOUND: silent until that sample, then the declared voice.
			CHECK(firstNonzero(b.l) == at0);
			CHECK(b.l[static_cast<size_t>(at0)] == static_cast<float>(inst::kAmplitude));
			CHECK(extOf(p).outOfOrder(p) == 0);
			// THE NOTE WENT ON THROUGH THE CHAIN: the device only listens.
			const auto out = seat.engine.blockNotesOut();
			REQUIRE(out.size() == 1);
			CHECK(out[0].key == 69);
			CHECK(out[0].timeSamples == static_cast<uint32_t>(at0));
		}
	}
}

TEST_CASE("a Plugin device holding an effect is no note device, and the notes pass it untouched") {
	Seat seat(kEffectPath);
	REQUIRE(fx::plugin::statusForTest(seat.storage()).active);
	CHECK_FALSE(seat.guest()->takesNotes());
	Block b(128);
	seat.run({ onAt(60, 5) }, b, 128);
	const auto out = seat.engine.blockNotesOut();
	REQUIRE(out.size() == 1);
	CHECK(out[0].key == 60);
}

TEST_CASE("a note that is held while the device is switched off is gone when it is switched on, and none is played late") {
	Seat seat(kInstrumentPath);
	REQUIRE(fx::plugin::statusForTest(seat.storage()).active);
	const clap_plugin* p = seat.raw();
	Block a(128);
	seat.run({ onAt(60, 0, 1) }, a, 128);
	REQUIRE(extOf(p).sounding(p) == 1);
	// SWITCHED OFF: the engine does not run the device, and the notes of these blocks are not queued for it.
	seat.engine.setField(seat.slot, fx::plugin::kEnableControl, 0.0f);
	Block b(128);
	seat.run({}, b, 128);
	seat.run({ onAt(64, 10, 2) }, b, 128);
	seat.run({ offAt(60, 3, 1) }, b, 128);
	seat.run({}, b, 128);
	seat.run({}, b, 128);
	const uint32_t seen = extOf(p).logged(p);
	CHECK(seen == 1); // only the first block's note on: nothing came while it was off
	// SWITCHED ON AGAIN: the plugin is reset (the voice that was held is gone) and no note comes late.
	seat.engine.setField(seat.slot, fx::plugin::kEnableControl, 1.0f);
	Block c(128);
	seat.run({}, c, 128);
	CHECK(extOf(p).resets(p) == 1);
	CHECK(extOf(p).sounding(p) == 0);
	// THE ONE EVENT SINCE: the end for the note the plugin was told was down. Nothing of the notes that came while it was off.
	REQUIRE(extOf(p).logged(p) == seen + 1);
	CHECK(eventAt(p, seen).type == CLAP_EVENT_NOTE_OFF);
	CHECK(eventAt(p, seen).key == 60);
	CHECK(eventAt(p, seen).noteId == 1);
	CHECK(dynamic_cast<const hosting::ClapGuest*>(seat.guest())->heldNotes() == 0);
	// A NOTE AFTER THE RETURN PLAYS AS ANY.
	Block d(128);
	seat.run({ onAt(72, 20, 3) }, d, 128);
	CHECK(firstNonzero(d.l) == 20);
}

TEST_CASE("an instrument adds to the bus: what is already on it passes bit for bit, and the voice lands on top") {
	Seat seat(kInstrumentPath);
	REQUIRE(fx::plugin::statusForTest(seat.storage()).active);
	constexpr float kBus = 0.125f; // exactly representable, so the sum is exact
	const auto filled = [&](int frames) {
		Block b(frames);
		std::fill(b.l.begin(), b.l.end(), kBus);
		std::fill(b.r.begin(), b.r.end(), -kBus);
		return b;
	};
	// NO NOTE: the bus is exactly what came in (an instrument that replaced it would have written silence).
	Block a = filled(128);
	seat.run({}, a, 128);
	for (int i = 0; i < 128; ++i) {
		REQUIRE(a.l[static_cast<size_t>(i)] == kBus);
		REQUIRE(a.r[static_cast<size_t>(i)] == -kBus);
	}
	// A NOTE: bus plus the declared voice, sample by sample, from the sample the note names.
	Block b = filled(128);
	seat.run({ onAt(69, 30, 1) }, b, 128);
	size_t wrong = 0;
	for (int i = 0; i < 128; ++i) {
		const float voice = i < 30 ? 0.0f : voiceAt(69, i - 30);
		wrong += std::fabs(b.l[static_cast<size_t>(i)] - (kBus + voice)) > 1e-6f ? 1u : 0u;
		wrong += std::fabs(b.r[static_cast<size_t>(i)] - (-kBus + voice)) > 1e-6f ? 1u : 0u;
	}
	CHECK(wrong == 0);
	CHECK(b.l[30] == kBus + static_cast<float>(inst::kAmplitude)); // NON-VACUOUS: the voice is really there
}

TEST_CASE("an instrument's idle ring is gated to exact zero once its notes are done, whatever else is on the bus") {
	Seat seat(kInstrumentPath);
	REQUIRE(fx::plugin::statusForTest(seat.storage()).active);
	const clap_plugin* p = seat.raw();
	extOf(p).setFloor(p, 1e-8); // below the gate's threshold: the ring of a plugin that is never exactly quiet
	constexpr float kBus = 0.125f;
	constexpr int kFrames = 1024;
	const auto runBlock = [&](const std::vector<device::NoteEvent>& notes) {
		Block b(kFrames);
		std::fill(b.l.begin(), b.l.end(), kBus);
		std::fill(b.r.begin(), b.r.end(), kBus);
		seat.run(notes, b, kFrames);
		return b;
	};
	// WHILE A NOTE IS HELD the gate stays open: the plugin's own output is passed whole (voice plus its floor).
	Block held = runBlock({ onAt(60, 0, 1) });
	CHECK(std::fabs(held.l[10] - (kBus + voiceAt(60, 10) + 1e-8f)) < 1e-6f);
	for (int i = 0; i < 20; ++i) {
		runBlock({});
	}
	CHECK(dynamic_cast<const hosting::ClapGuest*>(seat.guest())->heldNotes() == 1);
	// THE NOTE ENDS; its release fades inside 480 samples; the floor is all that is left. Before the hold has run out it is still passed...
	runBlock({ offAt(60, 0, 1) });
	Block early = runBlock({});
	CHECK(early.l[kFrames - 1] == kBus + 1e-8f);
	// ...and after a second more of it, the plugin's output is written as exact zeros and the bus is exactly what it was.
	Block late = runBlock({});
	for (int i = 0; i < 60; ++i) {
		late = runBlock({});
	}
	size_t notBus = 0;
	for (int i = 0; i < kFrames; ++i) {
		notBus += (late.l[static_cast<size_t>(i)] != kBus || late.r[static_cast<size_t>(i)] != kBus) ? 1u : 0u;
	}
	CHECK(notBus == 0);
	// A NEW NOTE OPENS THE GATE AGAIN, on its own sample.
	Block again = runBlock({ onAt(64, 100, 2) });
	// (the block that opens the gate is passed whole, floor included, which is why the sample before the note is not the bus alone)
	CHECK(again.l[99] == kBus + 1e-8f);
	CHECK(std::fabs(again.l[100] - (kBus + static_cast<float>(inst::kAmplitude))) < 1e-6f);
	CHECK(again.l[99] != late.l[99]); // NON-VACUOUS: the gate was shut before it, and is open now
}

// ---- S3: the Plugin device accepts instruments: the browser's rule -----------------------------------------------------------------------------------------------------------------

namespace {
struct DirDesk {
	std::filesystem::path root;
	DirDesk() {
		static int counter = 0;
		// UNIQUE ACROSS PROCESSES, not only within one: the clock alone repeated between two test processes started together (a gate runs several at once), they shared a root, and one's
		// destructor deleted the other's plugin and cache mid-case (0 plugins, or the cache half-written). A random word of the OS's makes the name its own.
		root = std::filesystem::temp_directory_path() / ("feathers-s3-" + std::to_string(static_cast<long long>(std::chrono::steady_clock::now().time_since_epoch().count())) + "-" + std::to_string(std::random_device {}()) + "-" + std::to_string(counter++));
		std::filesystem::create_directories(root / "cache");
		std::filesystem::create_directories(root / "config");
		std::filesystem::create_directories(root / "search");
	}
	~DirDesk() {
		hosting::setPluginDirectoryForTest(nullptr);
		std::error_code ec;
		std::filesystem::remove_all(root, ec);
	}
	DirDesk(const DirDesk&) = delete;
	DirDesk& operator=(const DirDesk&) = delete;
	[[nodiscard]] hosting::DirectoryPaths paths() const {
		hosting::DirectoryPaths p;
		p.searchPaths = { root / "search" };
		p.cacheFile = root / "cache" / "plugin-scan.cache";
		p.sentinelFile = root / "cache" / "plugin-scan.sentinel";
		p.blocklistFile = root / "config" / "plugin-blocklist.txt";
		return p;
	}
	void place(const std::string& from, const char* name) const { std::filesystem::copy_file(from, root / "search" / name, std::filesystem::copy_options::overwrite_existing); }
};
} // namespace

TEST_CASE("an instrument is listed as hostable, and offered only where the site has a note road") {
	DirDesk desk;
	desk.place(kInstrumentPath, "synth.clap");
	desk.place(kEffectPath, "fx.clap");
	hosting::PluginDirectory directory(desk.paths(), hosting::makeInProcessScanner());
	directory.load();
	directory.scan();
	const auto all = directory.everything();
	REQUIRE(all.size() == 2);
	const auto has = [&](const hosting::PluginInfo& p, const char* f) { return std::find(p.features.begin(), p.features.end(), std::string(f)) != p.features.end(); };
	size_t instruments = 0, effects = 0;
	for (const auto& p : all) {
		CHECK(p.supported); // both kinds are hostable now (the instrument had been "unsupported: no note input yet")
		if (has(p, CLAP_PLUGIN_FEATURE_INSTRUMENT) && !has(p, CLAP_PLUGIN_FEATURE_AUDIO_EFFECT)) {
			++instruments;
			CHECK(p.needsNotes());
		}
		else {
			++effects;
			CHECK_FALSE(p.needsNotes());
		}
	}
	CHECK(instruments == 1);
	CHECK(effects == 1);
	// A SITE WITHOUT NOTES (the synth's FX lane, an FM lane) is offered the effect alone; the Rack's chain is offered both.
	CHECK(directory.offered().size() == 1);
	CHECK(directory.offered(false).size() == 1);
	CHECK_FALSE(directory.offered(false)[0].needsNotes());
	CHECK(directory.offered(true).size() == 2);
}

TEST_CASE("a scan cache written before instruments were hostable offers one without a rescan") {
	DirDesk desk;
	desk.place(kInstrumentPath, "synth.clap");
	{
		hosting::PluginDirectory first(desk.paths(), hosting::makeInProcessScanner());
		first.load();
		first.scan();
		REQUIRE(first.offered(true).size() == 1);
	}
	// THE OLD BUILD'S LINES: the same cache, with the instrument written as unsupported and the old reason (columns 7 and 8 of a plugin line).
	std::vector<std::string> lines;
	{
		std::ifstream in(desk.paths().cacheFile);
		std::string line;
		while (std::getline(in, line)) {
			lines.push_back(line);
		}
	}
	size_t rewritten = 0;
	{
		std::ofstream out(desk.paths().cacheFile, std::ios::trunc);
		for (std::string line : lines) {
			if (line.rfind("plugin\t", 0) == 0) {
				std::vector<std::string> f;
				size_t from = 0;
				for (size_t at; (at = line.find('\t', from)) != std::string::npos; from = at + 1) {
					f.push_back(line.substr(from, at - from));
				}
				f.push_back(line.substr(from));
				REQUIRE(f.size() >= 8);
				f[6] = "0";
				f[7] = "an instrument: the Plugin device has no note input yet";
				line.clear();
				for (size_t i = 0; i < f.size(); ++i) {
					line += (i == 0 ? "" : "\t") + f[i];
				}
				++rewritten;
			}
			out << line << '\n';
		}
	}
	REQUIRE(rewritten == 1);
	hosting::PluginDirectory later(desk.paths(), hosting::makeInProcessScanner());
	later.load(); // reads the cache, opens no plugin file
	REQUIRE(later.everything().size() == 1);
	CHECK(later.everything()[0].supported);
	CHECK(later.everything()[0].note.empty());
	CHECK(later.offered(true).size() == 1);
	CHECK(later.offered(false).empty());
}

TEST_CASE("the add menus of a site with a note road offer an instrument, and a site without one does not") {
	DirDesk desk;
	desk.place(kInstrumentPath, "synth.clap");
	hosting::PluginDirectory directory(desk.paths(), hosting::makeInProcessScanner());
	directory.load();
	directory.scan();
	hosting::setPluginDirectoryForTest(&directory);
	CHECK(ui::currentPluginOffer(true).plugins.size() == 1);
	CHECK(ui::currentPluginOffer(false).plugins.empty());
	CHECK(ui::currentPluginOffer().plugins.empty()); // the default is the site with no notes: an instrument is never offered by accident
}

// ---- S3: the card says what a hosted instrument is, and how many notes it holds ------------------------------------------------------------------------------------------------

TEST_CASE("the card's face for a hosted instrument says so, and counts the notes it holds; an effect says nothing of it") {
	{
		Seat seat(kInstrumentPath);
		const fx::plugin::FaceInfo idle = fx::plugin::faceInfo(seat.storage());
		CHECK(idle.instrument);
		CHECK(idle.heldNotes == 0);
		CHECK(idle.status.rfind(fx::plugin::instrumentStatus(0), 0) == 0); // it leads; the probe's "no editor" follows it
		CHECK(idle.status == std::string(fx::plugin::kInstrumentMessage) + "; this plugin has no editor");
		Block a(128);
		seat.run({ onAt(60, 4, 1), onAt(64, 4, 2), onAt(67, 4, 3) }, a, 128);
		const fx::plugin::FaceInfo held = fx::plugin::faceInfo(seat.storage());
		CHECK(held.heldNotes == 3);
		CHECK(held.status == std::string(fx::plugin::kInstrumentMessage) + " (3 held); this plugin has no editor");
		Block b(128);
		seat.run({ offAt(64, 2, 2) }, b, 128);
		CHECK(fx::plugin::faceInfo(seat.storage()).heldNotes == 2);
		Block c(128);
		seat.run({ offAt(60, 0, 1), offAt(67, 0, 3) }, c, 128);
		const fx::plugin::FaceInfo done = fx::plugin::faceInfo(seat.storage());
		CHECK(done.heldNotes == 0);
		CHECK(done.status == std::string(fx::plugin::kInstrumentMessage) + "; this plugin has no editor");
	}
	{
		Seat seat(kEffectPath);
		const fx::plugin::FaceInfo f = fx::plugin::faceInfo(seat.storage());
		CHECK_FALSE(f.instrument);
		CHECK(f.heldNotes == 0);
		CHECK(f.status.find("instrument") == std::string::npos);
	}
}

TEST_CASE("an all-notes-off that arrives as a wildcard end through the engine's note road ends every note a Plugin device's instrument holds") {
	Seat seat(kInstrumentPath);
	Block a(128);
	seat.run({ onAt(60, 4, 1), onAt(64, 4, 2), onAt(67, 4, 3) }, a, 128);
	REQUIRE(fx::plugin::faceInfo(seat.storage()).heldNotes == 3);
	// THE END AS A HOST'S ALL-NOTES-OFF MAKES IT: -1 in the id, port, channel and key is "any", as CLAP reads it.
	device::NoteEvent all = offAt(-1, 10, -1);
	all.channel = -1;
	all.port = -1;
	Block b(128);
	seat.run({ all }, b, 128);
	CHECK(fx::plugin::faceInfo(seat.storage()).heldNotes == 0);
	const clap_plugin* p = seat.raw();
	REQUIRE(p != nullptr);
	// WHAT THE PLUGIN WAS HANDED: three starts, then the one wildcard end exactly as it came (the plugin matches it), and nothing after it.
	REQUIRE(extOf(p).logged(p) == 4);
	const inst::Event e = eventAt(p, 3);
	CHECK(e.type == CLAP_EVENT_NOTE_OFF);
	CHECK(e.key == -1);
	CHECK(e.noteId == -1);
}

TEST_CASE("an instrument that also declares an audio input is fed silence, its voice is added to the lane's audio, and the card says its input is not used") {
	// THE VARIANT IS SET THROUGH THE PROBE'S OWN EXPORT (the same image the guest loads), never through the environment: on Windows each C runtime keeps its own copy of it.
	hosting::Module module;
	std::string moduleError;
	REQUIRE_MESSAGE(module.open(kInstrumentPath, moduleError), moduleError);
	const auto audioIn = reinterpret_cast<void (*)(uint32_t)>(module.symbol("feathers_probe_instrument_audio_in"));
	REQUIRE(audioIn != nullptr);
	struct Reset {
		void (*set)(uint32_t);
		~Reset() { set(0); }
	} reset { audioIn };
	audioIn(1);
	Seat seat(kInstrumentPath);
	REQUIRE(seat.guest()->takesNotes());
	REQUIRE(seat.guest()->hasAudioInput()); // the variant really declares one
	REQUIRE(seat.guest()->isInstrumentClass());
	const fx::plugin::FaceInfo face = fx::plugin::faceInfo(seat.storage());
	CHECK(face.instrument);
	CHECK(face.audioInputUnused);
	CHECK(face.status == fx::plugin::instrumentStatus(0, true) + "; this plugin has no editor");
	// THE LANE'S AUDIO: a constant 0.1 on both channels, with a note on at sample 20 of the block.
	Block b(128);
	std::fill(b.l.begin(), b.l.end(), 0.1f);
	std::fill(b.r.begin(), b.r.end(), 0.1f);
	seat.run({ onAt(69, 20, 1) }, b, 128);
	// WHAT THE PLUGIN WAS HANDED ON ITS INPUT: silence, whatever the lane carried.
	const clap_plugin* p = seat.raw();
	REQUIRE(p != nullptr);
	CHECK(extOf(p).audioInputsSeen(p) == 1);
	CHECK(extOf(p).inputPeak(p) == 0.0f);
	// WHAT THE LANE GOT: its own audio, untouched before the note, and on top of it the voice from the note's sample on (the declared cosine).
	for (int i = 0; i < 20; ++i) {
		CHECK(b.l[static_cast<size_t>(i)] == 0.1f);
	}
	for (int i = 20; i < 128; ++i) {
		CHECK(std::fabs(b.l[static_cast<size_t>(i)] - (0.1f + voiceAt(69, i - 20))) < 1e-6f);
		CHECK(b.r[static_cast<size_t>(i)] == b.l[static_cast<size_t>(i)]);
	}
}

#if defined(FEATHERS_VST3_INSTRUMENT_PATH)
// THE SAME DEVICE OVER A SECOND FORMAT: a VST3 instrument (tests/fixtures/vst3_probe/instrument.cpp: no audio input, an event input bus, a held note is 0.25 x velocity x 2 x Level 0.5 on both sides, from the sample
// its event names). The Plugin device holds it as it holds a CLAP one: the engine's notes reach it on their own samples, and what it plays is added to the lane.
namespace {
struct Vst3NoteReport {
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
Vst3NoteReport vst3Report() {
	std::string err;
	const auto lib = hosting::Vst3Library::load(FEATHERS_VST3_INSTRUMENT_PATH, &err);
	REQUIRE_MESSAGE(lib != nullptr, err);
	Vst3NoteReport r {};
	reinterpret_cast<void (*)(Vst3NoteReport*)>(lib->symbol("vst3_probe_note_report"))(&r);
	return r;
}
void vst3ReportReset() {
	std::string err;
	const auto lib = hosting::Vst3Library::load(FEATHERS_VST3_INSTRUMENT_PATH, &err);
	REQUIRE_MESSAGE(lib != nullptr, err);
	reinterpret_cast<void (*)()>(lib->symbol("vst3_probe_note_reset"))();
}
} // namespace

TEST_CASE("a Plugin device holding a VST3 instrument hears the host's notes on their own samples, whatever the block sizes, and adds its voice to the lane") {
	for (const int lead : { 0, 37, 100 }) {
		for (const int at0 : { 0, 10, 130 }) {
			CAPTURE(lead);
			CAPTURE(at0);
			vst3ReportReset();
			Seat seat(FEATHERS_VST3_INSTRUMENT_PATH);
			REQUIRE(fx::plugin::statusForTest(seat.storage()).active);
			REQUIRE(seat.guest() != nullptr);
			CHECK(seat.guest()->format() == "vst3");
			REQUIRE(seat.guest()->takesNotes());
			CHECK(seat.guest()->isInstrumentClass());
			CHECK(!seat.guest()->hasAudioInput());
			if (lead > 0) {
				Block a(lead);
				seat.run({}, a, lead);
			}
			Block b(256);
			std::fill(b.l.begin(), b.l.end(), 0.1f); // what is already on the lane passes, and the voice lands on top
			std::fill(b.r.begin(), b.r.end(), 0.1f);
			const device::NoteEvent on = onAt(69, static_cast<uint32_t>(at0), 5);
			seat.run({ on }, b, 256);
			const Vst3NoteReport r = vst3Report();
			REQUIRE(r.ons == 1);
			CHECK(r.lastOnPitch == 69);
			CHECK(r.lastOnNoteId == 5);
			CHECK(r.numInputs == 0);
			const float voice = 0.25f * r.lastOnVelocity;
			CHECK(r.lastOnVelocity == static_cast<float>(on.velocity));
			CHECK(voice > 0.0f);
			CHECK(b.l[static_cast<size_t>(at0 > 0 ? at0 - 1 : 0)] == (at0 > 0 ? 0.1f : 0.1f + voice));
			CHECK(b.l[static_cast<size_t>(at0)] == doctest::Approx(0.1f + voice).epsilon(1e-6));
			CHECK(b.l[255] == doctest::Approx(0.1f + voice).epsilon(1e-6));
			CHECK(b.r[255] == b.l[255]);
			CHECK(r.unsorted == 0);
			CHECK(seat.guest()->heldNotes() == 1);
			// ITS END: the voice stops on the sample, the lane is exactly as it was
			Block c(256);
			std::fill(c.l.begin(), c.l.end(), 0.1f);
			std::fill(c.r.begin(), c.r.end(), 0.1f);
			seat.run({ offAt(69, 20, 5) }, c, 256);
			CHECK(vst3Report().offs == 1);
			CHECK(c.l[19] == doctest::Approx(0.1f + voice).epsilon(1e-6));
			CHECK(c.l[20] == 0.1f);
			CHECK(c.l[255] == 0.1f);
			CHECK(seat.guest()->heldNotes() == 0);
		}
	}
}
#endif

// THE MIDI DIALECT (S1): a plugin whose note port offers only MIDI is handed note on and off as CLAP_EVENT_MIDI built from the host's notes; where a port offers both,
// CLAP's own events are kept. Every expected byte is computed from MIDI's own contract (0x9n / 0x8n, key, velocity 1..127), not from what the guest sent.
namespace {
struct Dialect {
	hosting::Module module;
	void (*set)(uint32_t) = nullptr;
	explicit Dialect(uint32_t d) {
		std::string moduleError;
		REQUIRE_MESSAGE(module.open(kInstrumentPath, moduleError), moduleError);
		set = reinterpret_cast<void (*)(uint32_t)>(module.symbol("feathers_probe_instrument_dialect"));
		REQUIRE(set != nullptr);
		set(d);
	}
	~Dialect() { set(0); }
};
std::array<uint8_t, 3> midiBytes(const inst::Event& e, const clap_plugin* plugin, uint32_t) {
	(void)plugin;
	return { static_cast<uint8_t>(e.channel), static_cast<uint8_t>(e.key), static_cast<uint8_t>(std::lround(e.value * 127.0)) };
}
} // namespace

TEST_CASE("a plugin whose note port offers only MIDI is fed MIDI notes, and it sounds on the sample the note names") {
	Dialect dialect(1);
	auto guest = openGuest(kInstrumentPath);
	REQUIRE(guest->activate(kRate, 256));
	CHECK(guest->takesNotes());
	HostNote on = note(HostNote::Kind::On, 60, 37, 5, 3);
	on.velocity = 0.5;
	REQUIRE(guest->queueNote(on));
	CHECK(guest->heldNotes() == 1);
	Block b(64);
	REQUIRE(guest->processStereo(b.l.data(), b.r.data(), 64));
	const clap_plugin* p = guest->raw();
	REQUIRE(extOf(p).logged(p) == 1);
	const inst::Event e = eventAt(p, 0);
	CHECK(e.type == CLAP_EVENT_MIDI);
	CHECK(e.time == 37);
	CHECK(e.channel == 3);
	CHECK(e.key == 60);
	CHECK(midiBytes(e, p, 0)[2] == 64); // 0.5 * 127 = 63.5, rounded; MIDI velocity runs 1..127
	CHECK(firstNonzero(b.l) == 37);
	CHECK(b.l[37] == doctest::Approx(voiceAt(60, 0)).epsilon(1e-6));
	CHECK(b.l[40] == doctest::Approx(voiceAt(60, 3)).epsilon(1e-6));
	CHECK(extOf(p).sounding(p) == 1);
	// THE END IS A MIDI NOTE OFF ON THE SAME CHANNEL AND KEY, and the voice fades out as the plugin's own declaration says.
	REQUIRE(guest->queueNote(note(HostNote::Kind::Off, 60, 0, 5, 3)));
	CHECK(guest->heldNotes() == 0);
	Block c(256); // the fade is 480 samples: two blocks of the 256 the plugin was activated for
	REQUIRE(guest->processStereo(c.l.data(), c.r.data(), 256));
	REQUIRE(guest->processStereo(c.l.data(), c.r.data(), 256));
	REQUIRE(extOf(p).logged(p) == 2);
	CHECK(eventAt(p, 1).type == CLAP_EVENT_MIDI);
	CHECK(eventAt(p, 1).channel == 3);
	CHECK(eventAt(p, 1).key == 60);
	CHECK(eventAt(p, 1).value == doctest::Approx(0.0).epsilon(1e-9));
	CHECK(extOf(p).sounding(p) == 0);
}

TEST_CASE("a MIDI-only plugin: a tiny velocity is still a note, a choke is a note off, a wildcard end ends each held note once, and what MIDI cannot carry is refused") {
	Dialect dialect(1);
	auto guest = openGuest(kInstrumentPath);
	REQUIRE(guest->activate(kRate, 256));
	HostNote quiet = note(HostNote::Kind::On, 60, 0, 1, 0);
	quiet.velocity = 0.001; // MIDI note on with velocity 0 means off: it is sent as 1
	REQUIRE(guest->queueNote(quiet));
	REQUIRE(guest->queueNote(note(HostNote::Kind::On, 64, 1, 2, 1)));
	REQUIRE(guest->queueNote(note(HostNote::Kind::On, 67, 2, 3, 2)));
	CHECK(guest->heldNotes() == 3);
	CHECK_FALSE(guest->queueNote(note(HostNote::Kind::On, 128, 3, 4, 0))); // no such key
	CHECK_FALSE(guest->queueNote(note(HostNote::Kind::On, 60, 3, 4, 16))); // no such channel
	HostNote expr = note(HostNote::Kind::Expression, 60, 3, 1, 0);
	expr.expressionId = CLAP_NOTE_EXPRESSION_VOLUME;
	CHECK_FALSE(guest->queueNote(expr));
	CHECK(guest->heldNotes() == 3);
	REQUIRE(guest->queueNote(note(HostNote::Kind::Choke, 64, 4, 2, 1)));
	CHECK(guest->heldNotes() == 2);
	HostNote all = note(HostNote::Kind::Off, -1, 5, -1, -1); // every note: the plugin has no wildcard, so each held note gets its own end
	REQUIRE(guest->queueNote(all));
	CHECK(guest->heldNotes() == 0);
	Block b(64);
	REQUIRE(guest->processStereo(b.l.data(), b.r.data(), 64));
	const clap_plugin* p = guest->raw();
	// 3 starts, the choke's end, and two ends for the two still held: 6 events, none with velocity byte 0 for a start.
	REQUIRE(extOf(p).logged(p) == 6);
	CHECK(eventAt(p, 0).value == doctest::Approx(1.0 / 127.0).epsilon(1e-9));
	int ends = 0;
	for (uint32_t i = 3; i < 6; ++i) {
		const inst::Event e = eventAt(p, i);
		CHECK(e.type == CLAP_EVENT_MIDI);
		CHECK(e.value == doctest::Approx(0.0).epsilon(1e-9));
		++ends;
	}
	CHECK(ends == 3);
	CHECK(eventAt(p, 3).key == 64); // the choke's
	CHECK(extOf(p).outOfOrder(p) == 0);
}

TEST_CASE("a plugin whose note port offers both dialects keeps CLAP's own note events") {
	Dialect dialect(2);
	auto guest = openGuest(kInstrumentPath);
	REQUIRE(guest->activate(kRate, 256));
	CHECK(guest->takesNotes());
	REQUIRE(guest->queueNote(note(HostNote::Kind::On, 60, 3, 7, 0)));
	Block b(64);
	REQUIRE(guest->processStereo(b.l.data(), b.r.data(), 64));
	const clap_plugin* p = guest->raw();
	REQUIRE(extOf(p).logged(p) == 1);
	CHECK(eventAt(p, 0).type == CLAP_EVENT_NOTE_ON);
	CHECK(eventAt(p, 0).noteId == 7);
}

TEST_CASE("held MIDI notes are ended when the guest releases them, and a start still waiting is forgotten") {
	Dialect dialect(1);
	auto guest = openGuest(kInstrumentPath);
	REQUIRE(guest->activate(kRate, 256));
	REQUIRE(guest->queueNote(note(HostNote::Kind::On, 60, 0, 1, 4)));
	Block b(64);
	REQUIRE(guest->processStereo(b.l.data(), b.r.data(), 64));
	REQUIRE(guest->queueNote(note(HostNote::Kind::On, 62, 0, 2, 5))); // still waiting: never heard, so no end for it
	guest->releaseNotes();
	CHECK(guest->heldNotes() == 0);
	REQUIRE(guest->processStereo(b.l.data(), b.r.data(), 64));
	const clap_plugin* p = guest->raw();
	REQUIRE(extOf(p).logged(p) == 2);
	CHECK(eventAt(p, 1).type == CLAP_EVENT_MIDI);
	CHECK(eventAt(p, 1).channel == 4);
	CHECK(eventAt(p, 1).key == 60);
	CHECK(eventAt(p, 1).value == doctest::Approx(0.0).epsilon(1e-9));
}
