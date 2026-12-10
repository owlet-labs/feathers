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
 *
 * --- Additional terms under GNU GPL version 3 section 7 ---
 * This file requires preservation of the above copyright notice and author attribution
 * in all copies or substantial portions of this file.
 */

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "fx/conv/ir_file.h"
#include "fx/featherverb/featherverb.h"
#include "fx/featherverb/featherverb_types.h"
#include "oscillator_wavetable.h"
#include "fx/wavetable/wavetable_user.h"
#include "plugin/editor_lanes.h"
#include "plugin/gui_bridge.h"
#include "plugin/params.h"
#include "plugin/synth.h"
#include "plugin/feathers_chains.h"
#include "rack/rack_state.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

// A DEVICE BODY THE HAND CLEARED STAYS CLEARED ACROSS AN ENGINE RESTART. A restart throws away the instances that were never adopted and builds them again from the stored body; the stored body is first
// brought up to what the instance holds (`Converger::dropPending`). That used to be done only when the instance held something, so a table cleared in the editor came back from the stored copy.
// A body the device REFUSED has no instance to bring up: it survives a restart byte for byte (backlog TM; the converger's own cases are in test_converger).

using namespace feathers;

namespace {

namespace wtd = tests::wtd; // the Oscillator (its Wavetable kind carries the table)

constexpr double kRate = 48000.0;

std::vector<float> tableFrames() {
	std::vector<float> f(static_cast<size_t>(3) * 2048);
	for (size_t i = 0; i < f.size(); ++i) {
		const double x = 2.0 * 3.14159265358979323846 * static_cast<double>(i % 2048) / 2048.0;
		f[i] = static_cast<float>(0.4 * std::sin(x) + 0.2 * std::sin(3.0 * x + static_cast<double>(i / 2048)));
	}
	return f;
}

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
	clap_ostream out() { return clap_ostream { this, &MemoryStream::writeFn }; }
	clap_istream in() { return clap_istream { this, &MemoryStream::readFn }; }
};

/// THE FX DEVICE OF A TAG IN A BRIDGE (a restored lane may hold others before it).
DeviceInstanceId fxDeviceOf(const ParamBridge& bridge, const char* tag) {
	for (size_t at = 0; at < kMaxFxSlots; ++at) {
		const DeviceInstanceId id = bridge.fxDeviceAt(at);
		if (id == kNoInstance) {
			continue;
		}
		const device::Descriptor* d = bridge.descriptorOf(id);
		if (d != nullptr && device::sameTag(d->traits.tag, tag)) {
			return id;
		}
	}
	return kNoInstance;
}

/// A SYNTH WITH ONE BODY DEVICE IN ITS FX LANE, as a plugin holds one: loaded from `saved` (a chains block) or built empty, provisioned and published.
struct Rig {
	ParamSet params;
	Synth synth { params };
	ParamBridge bridge;
	DeviceInstanceId id = kNoInstance;
	std::vector<float> l = std::vector<float>(256), r = std::vector<float>(256);

	Rig(const char* tag, const std::vector<uint8_t>* saved) {
		synth.activate(kRate, 4096);
		if (saved == nullptr) {
			const size_t at = bridge.addFxDevice(tag);
			REQUIRE(at != kNoPosition);
			id = bridge.fxDeviceAt(at);
		}
		else {
			MemoryStream stream;
			stream.bytes = *saved;
			clap_istream in = stream.in();
			rack::RackPatch patch;
			bool present = false;
			REQUIRE(loadChainsBlock(&in, &patch, &present));
			(void)bridge.restoreChains(patch);
			id = fxDeviceOf(bridge, tag);
			REQUIRE(id != kNoInstance);
		}
		sync();
	}
	void sync() {
		(void)synth.provisionDevices(bridge.chainState(), bridge.publishedChains().sequence(), &bridge.fxBodies());
		(void)publishEditorLanes(bridge, params, synth);
	}
	void* storage() { return bridge.fxBodies().surfaceOf(id); }
	void render() { synth.render(l.data(), r.data(), 256); }
	/// THE ENGINE STOPPED AND STARTED AGAIN at another rate: instances not adopted are thrown away and built again from the stored bodies.
	void restart() {
		synth.activate(44100.0, 4096);
		sync();
		render();
	}
	std::vector<uint8_t> save() {
		MemoryStream stream;
		clap_ostream out = stream.out();
		REQUIRE(saveChainsBlock(&out, bridge.chainsPatch()));
		return stream.bytes;
	}
};

/// THE BODY A SAVED CHAINS BLOCK CARRIES FOR ITS FIRST FX DEVICE, read by loading the block into a bridge that is never provisioned (so the bytes read are the saved ones).
std::vector<uint8_t> savedBodyOf(const std::vector<uint8_t>& chains) {
	ParamBridge loaded;
	MemoryStream in;
	in.bytes = chains;
	clap_istream stream = in.in();
	rack::RackPatch patch;
	bool present = false;
	REQUIRE(loadChainsBlock(&stream, &patch, &present));
	(void)loaded.restoreChains(patch);
	const auto b = loaded.fxBodies().bodyFor(fxDeviceOf(loaded, wtd::kTraits.tag));
	return std::vector<uint8_t>(b.begin(), b.end());
}

/// A PATCH WITH THE WAVETABLE'S TABLE IMPORTED, saved from one rig.
std::vector<uint8_t> patchWithTable() {
	Rig first(wtd::kTraits.tag, nullptr);
	REQUIRE(first.storage() != nullptr);
	const std::vector<float> f = tableFrames();
	REQUIRE(wtd::importFrames(first.storage(), f.data(), 3, "t").ok);
	return first.save();
}

} // namespace

TEST_CASE("body clear: a Wavetable table cleared after a load is still cleared after an engine restart, and the rebuilt device is not told its saved table was unreadable") {
	const std::vector<uint8_t> saved = patchWithTable();
	// NO BLOCK RUNS BEFORE THE RESTART: the instance the load built was never adopted, so the restart throws it away and builds it again from the stored body (the road under test).
	Rig rig(wtd::kTraits.tag, &saved);
	REQUIRE(wtd::hasImported(rig.storage())); // the load brought the table
	wtd::clearImported(rig.storage());
	REQUIRE_FALSE(wtd::hasImported(rig.storage()));
	rig.restart();
	REQUIRE(rig.storage() != nullptr);
	CHECK_FALSE(wtd::hasImported(rig.storage()));
	// THE REBUILD LOADED AN EMPTY BODY: that is "no table", not a refusal that would put a reason on the card.
	CHECK(wtd::unavailableReason(rig.storage()).find("could not be read") == std::string::npos);
	// AND A SECOND RESTART, and a save and a load of what the device holds now: still no table.
	rig.restart();
	CHECK_FALSE(wtd::hasImported(rig.storage()));
	const std::vector<uint8_t> again = rig.save();
	Rig back(wtd::kTraits.tag, &again);
	back.render();
	CHECK_FALSE(wtd::hasImported(back.storage()));
}

TEST_CASE("body clear: a Wavetable table cleared and then saved is saved cleared, with no restart between") {
	const std::vector<uint8_t> saved = patchWithTable();
	Rig rig(wtd::kTraits.tag, &saved);
	rig.render();
	REQUIRE(wtd::hasImported(rig.storage()));
	wtd::clearImported(rig.storage());
	const std::vector<uint8_t> after = rig.save();
	CHECK(savedBodyOf(after).empty()); // the saved body is the empty one, not the stored table
	Rig back(wtd::kTraits.tag, &after);
	back.render();
	CHECK_FALSE(wtd::hasImported(back.storage()));
}

TEST_CASE("body clear: a save that FAILED keeps the stored body byte for byte (it is not an empty body), and one that worked and found nothing writes nothing") {
	const std::vector<uint8_t> saved = patchWithTable();
	const std::vector<uint8_t> original = savedBodyOf(saved);
	REQUIRE_FALSE(original.empty());
	Rig rig(wtd::kTraits.tag, &saved);
	rig.render();
	REQUIRE(wtd::hasImported(rig.storage()));
	// THE INSTANCE CANNOT SAVE (as a save refused over the size cap cannot): the stored bytes are what the save carries, whatever the instance holds.
	wtd::setSaveFailsForTest(rig.storage(), true);
	CHECK(savedBodyOf(rig.save()) == original);
	// IT CAN, AND HAS NOTHING: the body is the empty one.
	wtd::setSaveFailsForTest(rig.storage(), false);
	wtd::clearImported(rig.storage());
	CHECK(savedBodyOf(rig.save()).empty());
	// AND A FAILED SAVE AFTER THE CLEAR still does not write over the stored bytes with nothing.
	wtd::setSaveFailsForTest(rig.storage(), true);
	CHECK(savedBodyOf(rig.save()) == original);
	wtd::setSaveFailsForTest(rig.storage(), false);
}

TEST_CASE("body clear: a Wavetable table still held survives a restart (the refresh brings the store up to what is held, as before)") {
	const std::vector<uint8_t> saved = patchWithTable();
	Rig rig(wtd::kTraits.tag, &saved);
	rig.render();
	REQUIRE(wtd::hasImported(rig.storage()));
	rig.restart();
	CHECK(wtd::hasImported(rig.storage()));
	CHECK(rig.save() == rig.save());
}

TEST_CASE("body clear: a body the device refused is carried through an engine restart byte for byte, and reported still") {
	// A SAVED WAVETABLE WHOSE BODY IS DAMAGED: the device refuses it, so no instance is built for it and the stored bytes are all there is.
	const std::vector<uint8_t> saved = patchWithTable();
	std::vector<uint8_t> damaged;
	std::vector<uint8_t> savedDamaged;
	{
		// LOADED BUT NEVER PROVISIONED, so a save writes the stored bytes: the stored body is overwritten with one whose magic is wrong.
		ParamBridge loaded;
		MemoryStream in;
		in.bytes = saved;
		clap_istream stream = in.in();
		rack::RackPatch patch;
		bool present = false;
		REQUIRE(loadChainsBlock(&stream, &patch, &present));
		(void)loaded.restoreChains(patch);
		const DeviceInstanceId at = fxDeviceOf(loaded, wtd::kTraits.tag);
		const auto b = loaded.fxBodies().bodyFor(at);
		REQUIRE(b.size() > 16);
		damaged.assign(b.begin(), b.end());
		damaged[0] ^= 0x5A;
		REQUIRE(loaded.fxBodies().store(at, damaged.data(), damaged.size()));
		MemoryStream out;
		clap_ostream o = out.out();
		REQUIRE(saveChainsBlock(&o, loaded.chainsPatch()));
		savedDamaged = out.bytes;
	}
	Rig rig(wtd::kTraits.tag, &savedDamaged);
	rig.render();
	REQUIRE(rig.bridge.fxBodies().refusalOf(rig.id) != nullptr);
	const auto kept = [&] {
		const auto b = rig.bridge.fxBodies().bodyFor(rig.id);
		return std::vector<uint8_t>(b.begin(), b.end());
	};
	CHECK(kept() == damaged);
	CHECK(savedBodyOf(rig.save()) == damaged); // and SAVED as it came (the chains-block road: `patchOfRecord`, a device with no instance filed falls back to the stored bytes)
	rig.restart();
	CHECK(rig.bridge.fxBodies().refusalOf(rig.id) != nullptr);
	CHECK(kept() == damaged);
	CHECK(savedBodyOf(rig.save()) == damaged);
	rig.restart();
	CHECK(kept() == damaged);
}

TEST_CASE("body clear: a Featherverb's IR shape edited after a load is still edited after a restart, and the body it writes is never empty") {
	namespace fv = fx::featherverb;
	Rig first(fv::kTraits.tag, nullptr);
	const std::vector<uint8_t> saved = first.save();
	Rig rig(fv::kTraits.tag, &saved);
	rig.render();
	auto& verb = *static_cast<fv::Featherverb*>(rig.storage());
	REQUIRE(verb.setIrTrim({ 0.25f, 0.75f }));
	std::vector<uint8_t> body;
	verb.saveBody(body);
	CHECK_FALSE(body.empty());
	rig.restart();
	auto& rebuilt = *static_cast<fv::Featherverb*>(rig.storage());
	CHECK(rebuilt.irTrim().begin == doctest::Approx(0.25f));
	CHECK(rebuilt.irTrim().end == doctest::Approx(0.75f));
}

namespace {

/// THE NOTES A SAVE OF THE RIG'S BRIDGE FILES, by the record-to-patch road the plugin's state save takes.
std::vector<rack::SaveNote> saveNotesOf(Rig& rig, rack::RackPatch* patchOut = nullptr) {
	std::vector<rack::SaveNote> notes;
	backplane::RouteList routes;
	rack::RackPatch patch = rack::patchOfRecord(rig.bridge.chainRecord(), &rig.bridge.fxBodies(), {}, routes, feathersCoreCodec(), nullptr, {}, nullptr, &notes);
	if (patchOut != nullptr) {
		*patchOut = std::move(patch);
	}
	return notes;
}

} // namespace

TEST_CASE("save notes: a device whose live save failed files one note saying its stored body was kept, a clean save files none, and the two lines read as worded") {
	const std::vector<uint8_t> saved = patchWithTable();
	Rig rig(wtd::kTraits.tag, &saved);
	rig.render();
	REQUIRE(wtd::hasImported(rig.storage()));
	CHECK(saveNotesOf(rig).empty()); // a clean save says nothing
	wtd::setSaveFailsForTest(rig.storage(), true);
	rack::RackPatch patch;
	const std::vector<rack::SaveNote> notes = saveNotesOf(rig, &patch);
	REQUIRE(notes.size() == 1);
	CHECK(notes[0].id == rig.id);
	CHECK(notes[0].kind == rack::SaveNote::Kind::KeptStored);
	const std::string name = deviceForTag(wtd::kTraits.tag)->traits.name;
	CHECK(notes[0].name == name);
	CHECK(rack::saveNoteLine(notes[0]) == "Saved with changes: '" + name + "' could not save its state; its last stored state was kept");
	CHECK(rack::saveNoteLogLine(notes[0]) == "kept-stored device=" + name + " why=save-failed");
	// AND THE PATCH CARRIES THE STORED BODY, byte for byte.
	const auto stored = rig.bridge.fxBodies().bodyFor(rig.id);
	bool found = false;
	for (const rack::RackPatch::Device& d : patch.device) {
		if (d.instanceId == rig.id) {
			found = true;
			CHECK(d.body == std::vector<uint8_t>(stored.begin(), stored.end()));
		}
	}
	CHECK(found);
	wtd::setSaveFailsForTest(rig.storage(), false);
}

TEST_CASE("save notes: a device made this session whose live save failed files a note saying nothing was stored for it, and its body is empty") {
	Rig rig(wtd::kTraits.tag, nullptr);
	const std::vector<float> f = tableFrames();
	REQUIRE(wtd::importFrames(rig.storage(), f.data(), 3, "t").ok);
	REQUIRE(rig.bridge.fxBodies().bodyFor(rig.id).empty()); // nothing was ever stored for it (its entry, if filed, is empty)
	CHECK(saveNotesOf(rig).empty());
	wtd::setSaveFailsForTest(rig.storage(), true);
	rack::RackPatch patch;
	const std::vector<rack::SaveNote> notes = saveNotesOf(rig, &patch);
	REQUIRE(notes.size() == 1);
	CHECK(notes[0].kind == rack::SaveNote::Kind::NoneStored);
	const std::string name = deviceForTag(wtd::kTraits.tag)->traits.name;
	CHECK(rack::saveNoteLine(notes[0]) == "Saved with changes: '" + name + "' could not save its state; nothing was stored for it, so it will come back empty");
	CHECK(rack::saveNoteLogLine(notes[0]) == "none-stored device=" + name);
	for (const rack::RackPatch::Device& d : patch.device) {
		if (d.instanceId == rig.id) {
			CHECK(d.body.empty());
		}
	}
	wtd::setSaveFailsForTest(rig.storage(), false);
}

TEST_CASE("save notes: a device that saved its identity without its state is worded for the tray and the log") {
	const rack::SaveNote note { 7, "Plug", rack::SaveNote::Kind::IdentityOnly, {} };
	CHECK(rack::saveNoteLine(note) == "Saved with changes: 'Plug' could not save its state; it was saved without it and will come back at its defaults");
	CHECK(rack::saveNoteLogLine(note) == "identity-only device=Plug why=save-failed");
}

TEST_CASE("save notes: a failed device save in the real chainsPatch reaches the editor's one line, two saves before the editor looks merge in order, and it is said once") {
	const std::vector<uint8_t> saved = patchWithTable();
	Rig rig(wtd::kTraits.tag, &saved);
	rig.render();
	REQUIRE(wtd::hasImported(rig.storage()));
	const rack::LoadReport none;
	(void)rig.bridge.chainsPatch();
	CHECK(rig.bridge.takeSaveNotes().empty()); // a clean save files nothing
	CHECK(rig.bridge.takeLoadLine(none, "").empty());
	wtd::setSaveFailsForTest(rig.storage(), true);
	(void)rig.bridge.chainsPatch(); // the road a patch save takes
	const std::vector<rack::SaveNote> first = rig.bridge.takeSaveNotes(); // the save walk's own take (the event log)
	REQUIRE(first.size() == 1);
	(void)rig.bridge.chainsPatch(); // a second save before the editor looked
	REQUIRE(rig.bridge.takeSaveNotes().size() == 1);
	const std::string name = deviceForTag(wtd::kTraits.tag)->traits.name;
	const std::string sentence = "Saved with changes: '" + name + "' could not save its state; its last stored state was kept";
	CHECK(rack::saveNoteLine(first[0]) == sentence);
	CHECK(rig.bridge.takeLoadLine(none, "") == sentence + " | " + sentence); // merged, in order, as one line
	CHECK(rig.bridge.takeLoadLine(none, "").empty()); // said once
	wtd::setSaveFailsForTest(rig.storage(), false);
}
