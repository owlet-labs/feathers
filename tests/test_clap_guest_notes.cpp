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

TEST_CASE("a Plugin device holding a CLAP instrument is handed the controllers, a CC with no CLAP form is counted and never taken for a note, and a plugin with no note port takes none; the chain's copy goes on") {
	{
		Seat seat(kInstrumentPath); // the probe's default: a CLAP-only note port
		REQUIRE(seat.guest()->takesNotes());
		CHECK(seat.guest()->takesControllers());
		device::NoteEvent cc;
		cc.kind = device::NoteEvent::Kind::Midi;
		cc.midiStatus = 0xB0;
		cc.midiData1 = 1;
		cc.midiData2 = 64;
		cc.key = -1;
		cc.noteId = -1;
		cc.timeSamples = 10;
		Block b(256);
		seat.run({ cc, onAt(69, 40, 5) }, b, 256);
		const clap_plugin* p = seat.raw();
		REQUIRE(p != nullptr);
		REQUIRE(extOf(p).logged(p) == 1); // the note alone: a mod wheel has no CLAP form, and was not turned into a note
		CHECK(eventAt(p, 0).type == CLAP_EVENT_NOTE_ON);
		CHECK(eventAt(p, 0).key == 69);
		CHECK(firstNonzero(b.l) == 40);
		const auto* guest = dynamic_cast<const hosting::ClapGuest*>(seat.guest());
		REQUIRE(guest != nullptr);
		CHECK(guest->controllersDropped() == 1); // handed, and counted as having no form
		const auto out = seat.engine.blockNotesOut();
		REQUIRE(out.size() == 2);
		CHECK(out[0].kind == device::NoteEvent::Kind::Midi); // on down the chain
	}
	{
		Seat seat(kEffectPath); // no note port: no controller either
		CHECK_FALSE(seat.guest()->takesNotes());
		CHECK_FALSE(seat.guest()->takesControllers());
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

// AN INSTRUMENT THAT ALSO DECLARES AN AUDIO INPUT IS IN SERIES, as an effect is: the lane's audio is its input and what it makes of it (its voice, and what it does with the input) is what continues.
namespace {
/// A SETTING OF THE INSTRUMENT PROBE, made through its own exports (the same image the guest loads) and put back at the end.
struct ProbeSetting {
	hosting::Module module;
	void (*setU)(uint32_t) = nullptr;
	void (*setF)(float) = nullptr;
	ProbeSetting(const char* symbol, bool isFloat) {
		std::string moduleError;
		REQUIRE_MESSAGE(module.open(kInstrumentPath, moduleError), moduleError);
		if (isFloat) {
			setF = reinterpret_cast<void (*)(float)>(module.symbol(symbol));
			REQUIRE(setF != nullptr);
		}
		else {
			setU = reinterpret_cast<void (*)(uint32_t)>(module.symbol(symbol));
			REQUIRE(setU != nullptr);
		}
	}
	~ProbeSetting() {
		if (setF != nullptr) {
			setF(0.0f);
		}
		if (setU != nullptr) {
			setU(0);
		}
	}
};
} // namespace

TEST_CASE("an instrument that also declares an audio input is in series: the lane's audio is what it is handed, what it makes of it replaces the lane's, and the card does not call the input unused") {
	for (const float gain : { 0.0f, 0.5f }) {
		CAPTURE(gain);
		ProbeSetting audioIn("feathers_probe_instrument_audio_in", false);
		ProbeSetting inputGain("feathers_probe_instrument_input_gain", true);
		audioIn.setU(1);
		inputGain.setF(gain);
		Seat seat(kInstrumentPath);
		REQUIRE(seat.guest()->takesNotes());
		REQUIRE(seat.guest()->hasAudioInput()); // the variant really declares one
		REQUIRE(seat.guest()->isInstrumentClass());
		const fx::plugin::FaceInfo face = fx::plugin::faceInfo(seat.storage());
		CHECK(face.instrument);
		CHECK(face.status == fx::plugin::instrumentStatus(0) + "; this plugin has no editor");
		// THE LANE'S AUDIO: a constant 0.1 on both channels, with a note on at sample 20 of the block.
		Block b(128);
		std::fill(b.l.begin(), b.l.end(), 0.1f);
		std::fill(b.r.begin(), b.r.end(), 0.1f);
		seat.run({ onAt(69, 20, 1) }, b, 128);
		const clap_plugin* p = seat.raw();
		REQUIRE(p != nullptr);
		// WHAT THE PLUGIN WAS HANDED ON ITS INPUT: the lane's audio.
		CHECK(extOf(p).audioInputsSeen(p) == 1);
		CHECK(extOf(p).inputPeak(p) == 0.1f);
		// WHAT THE LANE GOT: the plugin's own output and nothing else. The lane's 0.1 is not added back: it is there only as far as the plugin passes it (gain times it; none at gain 0).
		for (int i = 0; i < 128; ++i) {
			const float expected = gain * 0.1f + (i >= 20 ? voiceAt(69, i - 20) : 0.0f);
			CHECK(std::fabs(b.l[static_cast<size_t>(i)] - expected) < 1e-6f);
			CHECK(b.r[static_cast<size_t>(i)] == b.l[static_cast<size_t>(i)]);
		}
	}
}

// A HOSTED INSTRUMENT THAT HOLDS A NOTE KEEPS THE LANE AWAKE, however quiet it is and whatever it says of its tail (the probe says zero): held notes and a pedal are a sound that is coming.
TEST_CASE("a Plugin device holding an instrument that holds a note keeps holding its tail while its output is silent, and lets go once the note has ended and rung out") {
	ProbeSetting mute("feathers_probe_instrument_mute", false);
	mute.setU(1);
	Seat seat(kInstrumentPath);
	REQUIRE(seat.guest()->takesNotes());
	Block b(256);
	seat.run({}, b, 256);
	CHECK_FALSE(seat.engine.holdsTail()); // nothing held: it sleeps (this is what the cases below are against)
	seat.run({ onAt(69, 0, 1) }, b, 256);
	for (int k = 0; k < 12; ++k) {
		seat.run({}, b, 256);
	}
	CHECK(extOf(seat.raw()).sounding(seat.raw()) == 1); // the plugin's voice is held and silent
	CHECK(std::fabs(b.l[100]) == 0.0f);
	CHECK(seat.engine.holdsTail());
	seat.run({ offAt(69, 0, 1) }, b, 256);
	bool let = false;
	for (int k = 0; k < 400 && !let; ++k) {
		seat.run({}, b, 256);
		let = !seat.engine.holdsTail();
	}
	CHECK(let);
	CHECK(extOf(seat.raw()).sounding(seat.raw()) == 0);
}

// A STEAL THE SYNTH MADE OF ONE OF ITS OWN VOICES is not the plugin's to be told of (it has voices of its own); a choke from the DAW is.
TEST_CASE("a Plugin device holding an instrument is not handed the synth's own steal-chokes, and is handed a real choke") {
	for (const bool steal : { true, false }) {
		CAPTURE(steal);
		Seat seat(kInstrumentPath);
		device::NoteEvent choke = offAt(69, 40, 1);
		choke.kind = device::NoteEvent::Kind::Choke;
		choke.fromSteal = steal;
		Block b(128);
		seat.run({ onAt(69, 0, 1), choke }, b, 128);
		const clap_plugin* p = seat.raw();
		REQUIRE(p != nullptr);
		CHECK(extOf(p).logged(p) == (steal ? 1u : 2u));
		if (!steal) {
			CHECK(eventAt(p, 1).type == CLAP_EVENT_NOTE_CHOKE);
		}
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

namespace {
struct Vst3CtlPoint {
	uint32_t id;
	int32_t offset;
	double value;
};
struct Vst3CtlReport {
	uint32_t blocks, points, polyPressures, legacyOutTried, legacyOutTaken, outputEventsNull, logged;
	int32_t polyNoteId, polyPitch, polyChannel, polyOffset;
	double polyValue;
	Vst3CtlPoint log[48];
};
Vst3CtlReport vst3CtlReport() {
	std::string err;
	const auto lib = hosting::Vst3Library::load(FEATHERS_VST3_INSTRUMENT_PATH, &err);
	REQUIRE_MESSAGE(lib != nullptr, err);
	Vst3CtlReport r {};
	reinterpret_cast<void (*)(Vst3CtlReport*)>(lib->symbol("vst3_probe_ctl_report"))(&r);
	return r;
}
device::NoteEvent midiAt(int status, int d1, int d2, uint32_t at, int channel = 0) {
	device::NoteEvent e;
	e.kind = device::NoteEvent::Kind::Midi;
	e.midiStatus = static_cast<uint8_t>(status);
	e.midiData1 = static_cast<uint8_t>(d1);
	e.midiData2 = static_cast<uint8_t>(d2);
	e.channel = static_cast<int16_t>(channel);
	e.key = -1;
	e.noteId = -1;
	e.timeSamples = at;
	return e;
}
} // namespace

TEST_CASE("a Plugin device holding a VST3 instrument is handed the host's controllers in time order with its notes, a bend and a sustain change what it plays, and the chain's copy goes on") {
	vst3ReportReset();
	Seat seat(FEATHERS_VST3_INSTRUMENT_PATH);
	REQUIRE(seat.guest() != nullptr);
	REQUIRE(seat.guest()->takesControllers());
	// the note, a CC and the bend in one block, in the order the host had them
	Block a(256);
	const std::vector<device::NoteEvent> first { onAt(69, 0, 5), midiAt(0xB0, 1, 64, 10), midiAt(0xE0, 127, 127, 20) };
	seat.run(first, a, 256);
	const Vst3CtlReport r = vst3CtlReport();
	REQUIRE(r.logged == 2);
	CHECK(r.log[0].id == 2);
	CHECK(r.log[0].offset == 10);
	CHECK(r.log[0].value == doctest::Approx(64.0 / 127.0));
	CHECK(r.log[1].id == 4);
	CHECK(r.log[1].offset == 20);
	CHECK(r.log[1].value == doctest::Approx(1.0));
	CHECK(vst3Report().ons == 1);
	// THE CHAIN'S COPY: every event, the controllers too, passes on to what is after the device
	const auto out = seat.engine.blockNotesOut();
	REQUIRE(out.size() == 3);
	CHECK(out[1].kind == device::NoteEvent::Kind::Midi);
	CHECK(out[1].midiStatus == 0xB0);
	CHECK(out[2].midiStatus == 0xE0);
	// THE BEND WAS HEARD (the fixture holds the bend's last value for the block that follows): 0.25 x velocity x (0.5 + 1.0)
	Block b(256);
	seat.run({}, b, 256);
	const float voice = 0.25f * static_cast<float>(first[0].velocity);
	CHECK(b.l[255] == doctest::Approx(voice * 1.5f).epsilon(1e-6));
	// THE PEDAL: the note is let go under it and rings on; the pedal up ends it
	Block c(256);
	seat.run({ midiAt(0xB0, 64, 127, 5), offAt(69, 30, 5) }, c, 256);
	Block d(256);
	seat.run({}, d, 256);
	CHECK(d.l[0] == doctest::Approx(voice * 1.5f).epsilon(1e-6));
	Block e(256);
	seat.run({ midiAt(0xB0, 64, 0, 0) }, e, 256);
	CHECK(e.l[0] == 0.0f);
	CHECK(e.l[255] == 0.0f);
}

TEST_CASE("a Plugin device holding a VST3 instrument is handed no controller when the notes' queue is nearly full of them, and no note is lost to them") {
	vst3ReportReset();
	Seat seat(FEATHERS_VST3_INSTRUMENT_PATH);
	REQUIRE(seat.guest()->takesControllers());
	std::vector<device::NoteEvent> notes;
	for (int i = 0; i < 200; ++i) {
		notes.push_back(midiAt(0xB0, 1, i % 128, 0)); // all on one sample: one call of the note road, the queue as full as it can be made
	}
	notes.push_back(onAt(69, 0, 5)); // after them, on the same sample
	std::stable_sort(notes.begin(), notes.end(), [](const device::NoteEvent& x, const device::NoteEvent& y) { return x.timeSamples < y.timeSamples; });
	Block a(256);
	seat.run(notes, a, 256);
	const Vst3CtlReport r = vst3CtlReport();
	CHECK(r.points <= 128); // a controller stops being taken at the limit the notes' room is kept above
	CHECK(r.points > 0);
	CHECK(vst3Report().ons == 1); // the note was never turned away
}

TEST_CASE("a patch loaded into a Plugin device's live VST3 instrument lets go of the pedal that holds a note, and the note ends") {
	vst3ReportReset();
	Seat seat(FEATHERS_VST3_INSTRUMENT_PATH);
	REQUIRE(seat.guest() != nullptr);
	const auto* p = seat.raw();
	// the note, the pedal down, the note let go under it: it rings on
	Block a(256);
	seat.run({ onAt(69, 0, 5), midiAt(0xB0, 64, 127, 10), offAt(69, 30, 5) }, a, 256);
	Block b(256);
	seat.run({}, b, 256);
	REQUIRE(std::abs(b.l[255]) > 0.01f); // held by the pedal
	// the patch is loaded into the same plugin
	std::vector<uint8_t> body;
	const device::ByteSink sink { &body, [](void* ctx, const uint8_t* d, size_t n) {
		                             auto* v = static_cast<std::vector<uint8_t>*>(ctx);
		                             v->insert(v->end(), d, d + n);
	                             } };
	REQUIRE(fx::plugin::kBodyOps.saveState(seat.storage(), sink));
	REQUIRE(fx::plugin::kBodyOps.loadState(seat.storage(), body.data(), body.size()));
	REQUIRE(seat.raw() == p); // the instance was kept
	Block c(256);
	seat.run({}, c, 256);
	Block d(256);
	seat.run({}, d, 256);
	CHECK(d.l[255] == 0.0f); // the pedal was let go with the load: the note it held has ended
	CHECK(d.l[0] == 0.0f);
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

// ---------------------------------------------------------------------------------------------------------------------------------
// CONTROLLERS: a MIDI channel voice message that is not a note (`HostNote::Kind::Midi`), in the form the guest's note port reads. Every expected value below is
// MIDI's or CLAP's own (MIDI 1.0: pitch bend is 14 bits centred on 8192, default range +-2 semitones; pressure 0..127; CLAP: PRESSURE 0..1, TUNING in semitones,
// key -1 is every key of the channel), never what the guest computed.
// ---------------------------------------------------------------------------------------------------------------------------------

namespace {

HostNote ctl(uint8_t status, uint8_t d1, uint8_t d2, uint32_t offset) {
	HostNote n;
	n.kind = HostNote::Kind::Midi;
	n.offset = offset;
	n.noteId = -1;
	n.key = -1;
	n.channel = static_cast<int16_t>(status & 0x0f);
	n.midiStatus = status;
	n.midiData1 = d1;
	n.midiData2 = d2;
	return n;
}

HostNote expression(clap_note_expression id, int key, int channel, double value, uint32_t offset) {
	HostNote n = note(HostNote::Kind::Expression, key, offset, -1, channel);
	n.expressionId = id;
	n.value = value;
	return n;
}

/// HOW MANY TIMES THE PROBE WAS HANDED EXACTLY THESE MIDI BYTES, from record `from` on.
int countMidi(const clap_plugin* p, uint32_t from, std::array<uint8_t, 3> bytes) {
	int n = 0;
	for (uint32_t i = from; i < extOf(p).logged(p); ++i) {
		const inst::Event e = eventAt(p, i);
		n += e.type == CLAP_EVENT_MIDI && e.midi == bytes ? 1 : 0;
	}
	return n;
}

/// HOW MANY EXPRESSIONS OF `id` ON EVERY KEY OF `channel` WITH `value` the probe was handed, from record `from` on.
int countExpression(const clap_plugin* p, uint32_t from, clap_note_expression id, int channel, double value) {
	int n = 0;
	for (uint32_t i = from; i < extOf(p).logged(p); ++i) {
		const inst::Event e = eventAt(p, i);
		n += e.type == CLAP_EVENT_NOTE_EXPRESSION && e.expressionId == id && e.channel == channel && e.key == -1 && e.value == value ? 1 : 0;
	}
	return n;
}

/// THE PASSAGE EVERY DIALECT CASE SENDS: a note, five kinds of controller between its start and its end, each at its own offset.
void queuePassage(hosting::ClapGuest& guest, bool expectRefusals) {
	REQUIRE(guest.queueNote(note(HostNote::Kind::On, 60, 2, 9, 2)));
	REQUIRE(guest.queueNote(ctl(0xE2, 0x10, 0x50, 5)));  // bend: 0x50 * 128 + 0x10 = 10256, 2064 above centre
	CHECK(guest.queueNote(ctl(0xB2, 64, 127, 7)) != expectRefusals); // sustain down
	REQUIRE(guest.queueNote(ctl(0xD2, 0x30, 0, 9)));     // channel pressure 48
	REQUIRE(guest.queueNote(ctl(0xA2, 60, 0x20, 11)));   // poly pressure 32 on key 60
	CHECK(guest.queueNote(ctl(0xC2, 5, 0, 13)) != expectRefusals);   // program 5
	CHECK(guest.queueNote(ctl(0xB2, 1, 0x40, 15)) != expectRefusals); // mod wheel
	REQUIRE(guest.queueNote(note(HostNote::Kind::Off, 60, 20, 9, 2)));
}

} // namespace

TEST_CASE("controllers to a MIDI-only port arrive as their own bytes, at their offsets, in time order with the notes") {
	Dialect dialect(1);
	auto guest = openGuest(kInstrumentPath);
	REQUIRE(guest->activate(kRate, 256));
	queuePassage(*guest, false);
	Block b(64);
	REQUIRE(guest->processStereo(b.l.data(), b.r.data(), 64));
	const clap_plugin* p = guest->raw();
	const std::array<std::pair<uint32_t, std::array<uint8_t, 3>>, 8> want { {
	    { 2, { 0x92, 60, 127 } },
	    { 5, { 0xE2, 0x10, 0x50 } },
	    { 7, { 0xB2, 64, 127 } },
	    { 9, { 0xD2, 0x30, 0 } },
	    { 11, { 0xA2, 60, 0x20 } },
	    { 13, { 0xC2, 5, 0 } },
	    { 15, { 0xB2, 1, 0x40 } },
	    { 20, { 0x82, 60, 0 } },
	} };
	REQUIRE(extOf(p).logged(p) == want.size());
	for (uint32_t i = 0; i < want.size(); ++i) {
		CAPTURE(i);
		const inst::Event e = eventAt(p, i);
		CHECK(e.type == CLAP_EVENT_MIDI);
		CHECK(e.time == want[i].first);
		CHECK(e.midi == want[i].second);
		CHECK(e.port == 0);
	}
	CHECK(extOf(p).outOfOrder(p) == 0);
	CHECK(guest->controllersDropped() == 0);
	CHECK(guest->notesDropped() == 0);
}

TEST_CASE("controllers to a port that reads both dialects go as MIDI bytes while its notes stay CLAP's own") {
	Dialect dialect(2);
	auto guest = openGuest(kInstrumentPath);
	REQUIRE(guest->activate(kRate, 256));
	queuePassage(*guest, false);
	Block b(64);
	REQUIRE(guest->processStereo(b.l.data(), b.r.data(), 64));
	const clap_plugin* p = guest->raw();
	REQUIRE(extOf(p).logged(p) == 8);
	CHECK(eventAt(p, 0).type == CLAP_EVENT_NOTE_ON);
	CHECK(eventAt(p, 0).noteId == 9);
	CHECK(eventAt(p, 7).type == CLAP_EVENT_NOTE_OFF);
	const std::array<std::array<uint8_t, 3>, 6> bytes { { { 0xE2, 0x10, 0x50 }, { 0xB2, 64, 127 }, { 0xD2, 0x30, 0 }, { 0xA2, 60, 0x20 }, { 0xC2, 5, 0 }, { 0xB2, 1, 0x40 } } };
	const std::array<uint32_t, 6> times { 5, 7, 9, 11, 13, 15 };
	for (uint32_t i = 0; i < 6; ++i) {
		CAPTURE(i);
		CHECK(eventAt(p, i + 1).type == CLAP_EVENT_MIDI);
		CHECK(eventAt(p, i + 1).midi == bytes[i]);
		CHECK(eventAt(p, i + 1).time == times[i]);
	}
	CHECK(extOf(p).outOfOrder(p) == 0);
	CHECK(guest->controllersDropped() == 0);
}

TEST_CASE("controllers to a CLAP-only port: pressure and bend become note expressions with MIDI's values, and a CC or a program change is dropped and counted") {
	Dialect dialect(0);
	auto guest = openGuest(kInstrumentPath);
	REQUIRE(guest->activate(kRate, 256));
	queuePassage(*guest, true);
	CHECK(guest->controllersDropped() == 3); // sustain, program, mod wheel: CLAP declares no form for them
	CHECK(guest->notesDropped() == 0);
	Block b(64);
	REQUIRE(guest->processStereo(b.l.data(), b.r.data(), 64));
	const clap_plugin* p = guest->raw();
	REQUIRE(extOf(p).logged(p) == 5);
	CHECK(eventAt(p, 0).type == CLAP_EVENT_NOTE_ON);
	CHECK(eventAt(p, 4).type == CLAP_EVENT_NOTE_OFF);
	// THE BEND: 2064 steps above centre, of 8192 to the top of a +-2 semitone range.
	const inst::Event bend = eventAt(p, 1);
	CHECK(bend.type == CLAP_EVENT_NOTE_EXPRESSION);
	CHECK(bend.expressionId == CLAP_NOTE_EXPRESSION_TUNING);
	CHECK(bend.time == 5);
	CHECK(bend.channel == 2);
	CHECK(bend.key == -1);
	CHECK(bend.noteId == -1);
	CHECK(bend.value == 0.50390625); // 2064 / 4096, exact in binary
	// CHANNEL PRESSURE: every key of the channel, 48 of 127.
	const inst::Event chan = eventAt(p, 2);
	CHECK(chan.type == CLAP_EVENT_NOTE_EXPRESSION);
	CHECK(chan.expressionId == CLAP_NOTE_EXPRESSION_PRESSURE);
	CHECK(chan.time == 9);
	CHECK(chan.channel == 2);
	CHECK(chan.key == -1);
	CHECK(chan.value == doctest::Approx(48.0 / 127.0).epsilon(1e-12));
	// POLY PRESSURE: its own key, 32 of 127.
	const inst::Event poly = eventAt(p, 3);
	CHECK(poly.type == CLAP_EVENT_NOTE_EXPRESSION);
	CHECK(poly.expressionId == CLAP_NOTE_EXPRESSION_PRESSURE);
	CHECK(poly.time == 11);
	CHECK(poly.channel == 2);
	CHECK(poly.key == 60);
	CHECK(poly.value == doctest::Approx(32.0 / 127.0).epsilon(1e-12));
	CHECK(extOf(p).outOfOrder(p) == 0);
	// THE BEND'S ENDS: all the way down is -2 semitones; all the way up is one step short of +2.
	REQUIRE(guest->queueNote(ctl(0xE0, 0, 0, 0)));
	REQUIRE(guest->queueNote(ctl(0xE0, 0x7f, 0x7f, 1)));
	REQUIRE(guest->processStereo(b.l.data(), b.r.data(), 64));
	REQUIRE(extOf(p).logged(p) == 7);
	CHECK(eventAt(p, 5).value == -2.0);
	CHECK(eventAt(p, 6).value == 2.0 - 2.0 / 8192.0);
}

TEST_CASE("a pressure expression to a MIDI-only port becomes poly pressure on its key, and a per-note tuning is refused and counted") {
	Dialect dialect(1);
	auto guest = openGuest(kInstrumentPath);
	REQUIRE(guest->activate(kRate, 256));
	REQUIRE(guest->queueNote(note(HostNote::Kind::On, 64, 0, 3, 1)));
	REQUIRE(guest->queueNote(expression(CLAP_NOTE_EXPRESSION_PRESSURE, 64, 1, 0.5, 4))); // 63.5 of 127, rounded: 64
	REQUIRE(guest->queueNote(expression(CLAP_NOTE_EXPRESSION_PRESSURE, 64, 1, 1.0, 6)));
	CHECK_FALSE(guest->queueNote(expression(CLAP_NOTE_EXPRESSION_TUNING, 64, 1, 0.25, 8)));
	CHECK(guest->controllersDropped() == 1);
	CHECK(guest->notesDropped() == 0);
	Block b(64);
	REQUIRE(guest->processStereo(b.l.data(), b.r.data(), 64));
	const clap_plugin* p = guest->raw();
	REQUIRE(extOf(p).logged(p) == 3);
	CHECK(eventAt(p, 1).midi == std::array<uint8_t, 3> { 0xA1, 64, 64 });
	CHECK(eventAt(p, 1).time == 4);
	CHECK(eventAt(p, 2).midi == std::array<uint8_t, 3> { 0xA1, 64, 127 });
	CHECK(eventAt(p, 2).time == 6);
}

TEST_CASE("a held pedal, sostenuto, bend and pressure are let go once by each release of the notes, and a mod wheel is not") {
	// THE RELEASE SITES OF THE GUEST: releasing its notes (bypass, reset, patch load call it), an all-notes-off or all-sound-off end (CC123/120 arrive so), a reactivation.
	const char* const kTriggers[] = { "release", "all notes off, every channel", "all sound off on channel 0", "deactivate and activate" };
	for (int t = 0; t < 4; ++t) {
		CAPTURE(std::string(kTriggers[t]));
		Dialect dialect(1);
		auto guest = openGuest(kInstrumentPath);
		REQUIRE(guest->activate(kRate, 256));
		REQUIRE(guest->queueNote(note(HostNote::Kind::On, 60, 0, 1, 0)));
		REQUIRE(guest->queueNote(ctl(0xB0, 64, 127, 1)));
		REQUIRE(guest->queueNote(ctl(0xB0, 66, 100, 2)));
		REQUIRE(guest->queueNote(ctl(0xE0, 0, 0x60, 3)));
		REQUIRE(guest->queueNote(ctl(0xD0, 0x20, 0, 4)));
		REQUIRE(guest->queueNote(ctl(0xB0, 1, 0x50, 5)));
		REQUIRE(guest->queueNote(ctl(0xB5, 64, 64, 6))); // a pedal down on another channel (64 is down)
		REQUIRE(guest->queueNote(note(HostNote::Kind::Off, 60, 7, 1, 0))); // the note ends; the pedal holds it
		Block b(64);
		REQUIRE(guest->processStereo(b.l.data(), b.r.data(), 64));
		const clap_plugin* p = guest->raw();
		REQUIRE(extOf(p).logged(p) == 8);
		uint32_t from = 8;
		switch (t) {
		case 0: guest->releaseNotes(); break;
		case 1: REQUIRE(guest->queueNote(note(HostNote::Kind::Off, -1, 9, -1, -1))); break;
		case 2: REQUIRE(guest->queueNote(note(HostNote::Kind::Choke, -1, 9, -1, 0))); break;
		case 3:
			guest->deactivate();
			REQUIRE(guest->activate(kRate, 256));
			from = 0; // the probe begins a new record with each activation
			break;
		}
		REQUIRE(guest->processStereo(b.l.data(), b.r.data(), 64));
		CHECK(countMidi(p, from, { 0xB0, 64, 0 }) == 1);
		CHECK(countMidi(p, from, { 0xB0, 66, 0 }) == 1);
		CHECK(countMidi(p, from, { 0xE0, 0, 64 }) == 1); // 8192: the centre
		CHECK(countMidi(p, from, { 0xD0, 0, 0 }) == 1);
		CHECK(countMidi(p, from, { 0xB5, 64, 0 }) == (t == 2 ? 0 : 1)); // an end on channel 0 lets go of channel 0 only
		const uint32_t after = extOf(p).logged(p);
		for (uint32_t i = from; i < after; ++i) {
			CHECK(eventAt(p, i).midi[1] != 1); // the mod wheel is a position: not reset
		}
		// ONCE: a release after it sends nothing of what was already let go.
		guest->releaseNotes();
		REQUIRE(guest->processStereo(b.l.data(), b.r.data(), 64));
		CHECK(countMidi(p, after, { 0xB0, 64, 0 }) == 0);
		CHECK(countMidi(p, after, { 0xE0, 0, 64 }) == 0);
		CHECK(countMidi(p, after, { 0xB5, 64, 0 }) == (t == 2 ? 1 : 0)); // what the channel-0 end left is let go by the next release
	}
}

TEST_CASE("on a CLAP-only port, a held bend and pressure are let go as expressions at their neutral values once, and a pedal it never got is not sent") {
	Dialect dialect(0);
	auto guest = openGuest(kInstrumentPath);
	REQUIRE(guest->activate(kRate, 256));
	REQUIRE(guest->queueNote(ctl(0xE3, 0, 0x20, 0)));
	REQUIRE(guest->queueNote(ctl(0xD3, 0x40, 0, 1)));
	CHECK_FALSE(guest->queueNote(ctl(0xB3, 64, 127, 2)));
	Block b(64);
	REQUIRE(guest->processStereo(b.l.data(), b.r.data(), 64));
	const clap_plugin* p = guest->raw();
	REQUIRE(extOf(p).logged(p) == 2);
	guest->releaseNotes();
	REQUIRE(guest->processStereo(b.l.data(), b.r.data(), 64));
	CHECK(extOf(p).logged(p) == 4);
	CHECK(countExpression(p, 2, CLAP_NOTE_EXPRESSION_TUNING, 3, 0.0) == 1);
	CHECK(countExpression(p, 2, CLAP_NOTE_EXPRESSION_PRESSURE, 3, 0.0) == 1);
	guest->releaseNotes();
	REQUIRE(guest->processStereo(b.l.data(), b.r.data(), 64));
	CHECK(extOf(p).logged(p) == 4);
}

namespace {

device::NoteEvent ctlAt(uint8_t status, uint8_t d1, uint8_t d2, uint32_t at) {
	device::NoteEvent e;
	e.kind = device::NoteEvent::Kind::Midi;
	e.key = -1;
	e.noteId = -1;
	e.channel = static_cast<int16_t>(status & 0x0f);
	e.timeSamples = at;
	e.midiStatus = status;
	e.midiData1 = d1;
	e.midiData2 = d2;
	return e;
}

} // namespace

TEST_CASE("a Plugin device hands its instrument the controllers among the notes at their samples, and passes them on down the chain") {
	Dialect dialect(1);
	Seat seat(kInstrumentPath);
	REQUIRE(fx::plugin::statusForTest(seat.storage()).active);
	Block b(256);
	seat.run({ onAt(60, 3, 1), ctlAt(0xB0, 64, 127, 10), ctlAt(0xE0, 0, 0x50, 40), offAt(60, 90, 1), ctlAt(0xB0, 64, 0, 200) }, b, 256);
	const clap_plugin* p = seat.raw();
	REQUIRE(p != nullptr);
	REQUIRE(extOf(p).logged(p) == 5);
	const std::array<std::pair<uint64_t, std::array<uint8_t, 3>>, 5> want { {
	    { 3, { 0x90, 60, 127 } }, { 10, { 0xB0, 64, 127 } }, { 40, { 0xE0, 0, 0x50 } }, { 90, { 0x80, 60, 0 } }, { 200, { 0xB0, 64, 0 } },
	} };
	for (uint32_t i = 0; i < want.size(); ++i) {
		CAPTURE(i);
		CHECK(eventAt(p, i).frame == want[i].first);
		CHECK(eventAt(p, i).midi == want[i].second);
	}
	// THE DEVICE ONLY LISTENS: every event, the controllers too, leaves as it arrived.
	const auto out = seat.engine.blockNotesOut();
	REQUIRE(out.size() == 5);
	CHECK(device::isControllerEvent(out[1]));
	CHECK(out[1].midiStatus == 0xB0);
	CHECK(out[1].midiData1 == 64);
	CHECK(out[1].midiData2 == 127);
	CHECK(out[1].timeSamples == 10);
	CHECK(device::isControllerEvent(out[4]));
	CHECK(out[4].timeSamples == 200);
}

TEST_CASE("a Plugin device lets go of a held pedal once on each of its release triggers: bypass, patch load, an all-notes-off, a reactivation") {
	const char* const kTriggers[] = { "bypass and back", "patch load into the same plugin", "all notes off through the note road", "prepared again (deactivate, activate)" };
	for (int t = 0; t < 4; ++t) {
		CAPTURE(std::string(kTriggers[t]));
		Dialect dialect(1);
		Seat seat(kInstrumentPath);
		REQUIRE(fx::plugin::statusForTest(seat.storage()).active);
		Block b(128);
		seat.run({ onAt(60, 0, 1), ctlAt(0xB0, 64, 127, 5), offAt(60, 20, 1) }, b, 128);
		const clap_plugin* p = seat.raw();
		REQUIRE(p != nullptr);
		REQUIRE(extOf(p).logged(p) == 3);
		uint32_t from = 3;
		switch (t) {
		case 0:
			seat.engine.setField(seat.slot, fx::plugin::kEnableControl, 0.0f);
			for (int k = 0; k < 4; ++k) {
				seat.run({}, b, 128); // the switch fades: the device is off once the fade is done
			}
			seat.engine.setField(seat.slot, fx::plugin::kEnableControl, 1.0f);
			seat.run({}, b, 128);
			break;
		case 1: {
			std::vector<uint8_t> body;
			const device::ByteSink sink { &body, [](void* ctx, const uint8_t* d, size_t n) {
				                             auto* v = static_cast<std::vector<uint8_t>*>(ctx);
				                             v->insert(v->end(), d, d + n);
			                             } };
			REQUIRE(fx::plugin::kBodyOps.saveState(seat.storage(), sink));
			REQUIRE(fx::plugin::kBodyOps.loadState(seat.storage(), body.data(), body.size()));
			REQUIRE(seat.raw() == p); // the same plugin: its state is put back, the instance kept
			seat.run({}, b, 128);
			break;
		}
		case 2: {
			device::NoteEvent all = offAt(-1, 10, -1);
			all.channel = -1;
			all.port = -1;
			seat.run({ all }, b, 128);
			break;
		}
		case 3:
			seat.engine.prepare(kRate * 2.0, 4096);
			p = seat.raw();
			REQUIRE(p != nullptr);
			from = 0; // a new activation: the probe's record starts again
			seat.run({}, b, 128);
			break;
		}
		CHECK(countMidi(p, from, { 0xB0, 64, 0 }) == 1);
		const uint32_t after = extOf(p).logged(p);
		seat.run({}, b, 128);
		seat.run({}, b, 128);
		CHECK(countMidi(p, after, { 0xB0, 64, 0 }) == 0);
	}
}

TEST_CASE("a Plugin device holding a CLAP instrument stops taking controllers where the queue keeps the notes' room, and every note arrives") {
	Dialect dialect(1); // MIDI only: every event the probe records carries its bytes
	Seat seat(kInstrumentPath);
	REQUIRE(seat.guest()->takesControllers());
	std::vector<device::NoteEvent> in;
	for (uint32_t t = 0; t < 150; ++t) {
		in.push_back(ctlAt(0xB0, static_cast<uint8_t>(t / 128), static_cast<uint8_t>(t % 128), 0)); // all at sample 0: one queueing, its place in its bytes
	}
	for (uint32_t k = 0; k < 20; ++k) {
		in.push_back(onAt(40 + static_cast<int>(k), 1 + k, static_cast<int32_t>(k + 1)));
	}
	for (uint32_t k = 0; k < 20; ++k) {
		in.push_back(offAt(40 + static_cast<int>(k), 30 + k, static_cast<int32_t>(k + 1)));
	}
	Block b(256);
	seat.run(in, b, 256);
	const clap_plugin* p = seat.raw();
	REQUIRE(p != nullptr);
	uint32_t controllers = 0;
	uint32_t ons = 0;
	uint32_t offs = 0;
	for (uint32_t i = 0; i < extOf(p).logged(p); ++i) {
		const uint8_t type = eventAt(p, i).midi[0] & 0xf0;
		controllers += type == 0xB0 ? 1u : 0u;
		ons += type == 0x90 ? 1u : 0u;
		offs += type == 0x80 ? 1u : 0u;
		if (type == 0xB0) {
			const inst::Event e = eventAt(p, i);
			CHECK(e.midi[1] * 128u + e.midi[2] == controllers - 1); // the first ones, in order: the latest are the ones given up
		}
	}
	CHECK(controllers == 128); // the device's queue of 256 takes controllers only below 256 - 2 * 64 (`OpsPlugin::kControllerLimit`)
	CHECK(ons == 20);
	CHECK(offs == 20);
	CHECK(seat.engine.blockNotesOut().size() == in.size()); // the chain's copy carries all of them on
}

TEST_CASE("a pedal still waiting when the notes are released never reached the plugin, so nothing lets it go") {
	Dialect dialect(1);
	auto guest = openGuest(kInstrumentPath);
	REQUIRE(guest->activate(kRate, 256));
	Block b(64);
	REQUIRE(guest->processStereo(b.l.data(), b.r.data(), 64));
	REQUIRE(guest->queueNote(ctl(0xB0, 64, 127, 3))); // waits for the next block
	REQUIRE(guest->queueNote(ctl(0xE1, 0, 0x70, 4)));
	guest->releaseNotes(); // forgets them: the plugin never had them
	REQUIRE(guest->processStereo(b.l.data(), b.r.data(), 64));
	const clap_plugin* p = guest->raw();
	CHECK(extOf(p).logged(p) == 0);
	// AND ONE THAT WAS DELIVERED IS STILL LET GO, once, after a later controller of the same kind was forgotten.
	REQUIRE(guest->queueNote(ctl(0xB0, 64, 127, 0)));
	REQUIRE(guest->processStereo(b.l.data(), b.r.data(), 64));
	REQUIRE(guest->queueNote(ctl(0xB0, 64, 0, 5))); // a pedal up, still waiting
	guest->releaseNotes();
	REQUIRE(guest->processStereo(b.l.data(), b.r.data(), 64));
	CHECK(countMidi(p, 0, { 0xB0, 64, 127 }) == 1);
	CHECK(countMidi(p, 0, { 0xB0, 64, 0 }) == 1);
}

TEST_CASE("a Plugin device holding an instrument whose pedal is down keeps holding its tail after the note was ended, until the pedal is let up") {
	Dialect dialect(1);
	ProbeSetting mute("feathers_probe_instrument_mute", false);
	mute.setU(1);
	Seat seat(kInstrumentPath);
	REQUIRE(seat.guest()->takesNotes());
	Block b(256);
	seat.run({ midiAt(0xB0, 64, 127, 0), onAt(69, 4, 1), offAt(69, 40, 1) }, b, 256);
	for (int k = 0; k < 12; ++k) {
		seat.run({}, b, 256);
	}
	REQUIRE(seat.guest()->heldNotes() == 0); // the note is over, as the host knows it
	CHECK(seat.guest()->pedalsHeld());
	CHECK(seat.engine.holdsTail());
	seat.run({ midiAt(0xB0, 64, 0, 0) }, b, 256);
	bool let = false;
	for (int k = 0; k < 400 && !let; ++k) {
		seat.run({}, b, 256);
		let = !seat.engine.holdsTail();
	}
	CHECK(let);
}

