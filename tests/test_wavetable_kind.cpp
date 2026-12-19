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

// THE OSCILLATOR'S WAVETABLE KIND. For a set of configurations an Oscillator of kind Wavetable renders what the kernel's table slot renders for the same values (a restatement here), and bit for bit what the
// separate Wavetable device rendered before it was removed (pinned hashes, taken on the device, under FEATHERS_PINNED_PLATFORM), through the FM rack's holder and through the real synth; the Oscillator's other kinds are untouched by the new keys (they are silent for them); and the imported table is the Oscillator's data
// whatever its kind (saved and loaded at kind Basic and at kind Wavetable, a clear stays cleared across a restart).

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "dsp/fm_voice.h"
#include "dsp/wavetable_builtin.h"
#include "fx/fmrack/fm_rack_types.h"
#include "fx/fmsource/fm_source_slot.h"
#include "fx/fmsource/fm_source_types.h"
#include "fx/wavetable/wavetable_user.h"
#include "fx/sampler/sample_file.h"
#include "mod/stereo/stereo_types.h"
#include "platform_pin.h"
#include "plugin/audition.h"
#include "plugin/editor_lanes.h"
#include "plugin/feathers_chains.h"
#include "plugin/gui_bridge.h"
#include "plugin/synth.h"
#include "plugin/device_registry.h"
#include "rack/inner_chain.h"
#include "rack/rack_axes.h"
#include "rack/rack_device.h"
#include "rack/rack_engine.h"
#include "rack/rack_bridge.h"
#include "rack/parallel_rack.h"
#include "rack/rack_state.h"
#include "rack/site_chains.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

using namespace feathers;

namespace {

namespace fr = fx::fmrack;
namespace fs = fx::fmsource;
namespace wtd = fx::wavetable;
namespace dev = feathers::device;

constexpr double kRate = 48000.0;

/// ONE CONFIGURATION, in the Wavetable device's own terms; the Oscillator's row is made from the same values.
struct Cfg {
	std::string name;
	int table = 0; // an index into the sixteen, or fs::kImportedTable
	float position = 0.3f;
	bool ramp = false; // Position moves from 0.1 to 0.9 over the render, a step at every block
	bool removeFund = false;
	bool frameNorm = true;
	int warpType = 0;
	float warpAmount = 0.5f;
	int stack = 1;
	float detune = 10.0f;
	float spread = 0.0f;
	int ratioNum = 1, ratioDen = 1;
	bool stereoPos = false; // a Stereo tool's Split routed to Position (synth road only)
	float level = 1.0f;
	float pitch = 57.0f;
};

int foldType() {
	for (int i = 0; i < fs::kWarpTypeCount; ++i) {
		if (std::string(fs::kWarpTypes[static_cast<size_t>(i)].name) == "Fold") {
			return i;
		}
	}
	return -1;
}

fs::Settings oscillatorOf(const Cfg& c) {
	fs::Settings s;
	s.kind = static_cast<int>(fs::Kind::Wavetable);
	s.table = c.table;
	s.position = c.position;
	s.removeFund = c.removeFund;
	s.frameNorm = c.frameNorm;
	s.warp[0].type = c.warpType;
	s.warp[0].amount = c.warpAmount;
	s.stackCount = c.stack;
	s.stackDetune = c.detune;
	s.stackSpread = c.spread;
	s.ratioNum = c.ratioNum;
	s.ratioDen = c.ratioDen;
	s.level = c.level;
	return s;
}

/// THE IMPORTED TABLE'S FRAMES: three frames, each with its own harmonics, so the table is not any built-in.
std::vector<float> importedFrames() {
	std::vector<float> f(static_cast<size_t>(3) * 2048);
	for (size_t i = 0; i < f.size(); ++i) {
		const double x = 2.0 * 3.14159265358979323846 * static_cast<double>(i % 2048) / 2048.0;
		const double k = static_cast<double>(1 + i / 2048);
		f[i] = static_cast<float>(0.4 * std::sin(x) + 0.25 * std::sin((k + 1.0) * x + 0.3) + 0.15 * std::sin((2.0 * k + 3.0) * x));
	}
	return f;
}

std::vector<Cfg> configs() {
	std::vector<Cfg> v;
	const auto add = [&](Cfg c, const char* name) {
		c.name = name;
		v.push_back(c);
	};
	Cfg a;
	a.table = 0;
	add(a, "built-in 0, static Position");
	a.table = 5;
	a.position = 0.62f;
	add(a, "built-in 5");
	a.table = 9;
	a.position = 0.15f;
	add(a, "built-in 9");
	a = {};
	a.table = fs::kImportedTable;
	a.position = 0.5f;
	add(a, "imported");
	a = {};
	a.ramp = true;
	add(a, "Position ramping");
	a = {};
	a.table = 3;
	a.removeFund = true;
	a.frameNorm = false;
	add(a, "Remove Fundamental on, Frame Normalize off");
	a = {};
	a.table = 1;
	a.frameNorm = true;
	a.position = 0.8f;
	add(a, "Frame Normalize on");
	a = {};
	a.table = 2;
	a.warpType = foldType();
	a.warpAmount = 0.6f;
	a.removeFund = true;
	add(a, "Fold warp and Remove Fundamental");
	a = {};
	a.table = 4;
	a.stack = 3;
	a.detune = 24.0f;
	a.spread = 0.7f;
	add(a, "stack of 3 with Spread");
	a = {};
	a.table = 6;
	a.stereoPos = true;
	add(a, "stereo Position route");
	a = {};
	a.table = 7;
	a.ratioNum = 3;
	a.ratioDen = 2;
	add(a, "ratio 3/2");
	return v;
}

/// BIT FOR BIT, both ears.
struct Heard {
	std::vector<float> l, r;
};
bool same(const Heard& a, const Heard& b) {
	return a.l.size() == b.l.size() && a.r.size() == b.r.size() && std::memcmp(a.l.data(), b.l.data(), a.l.size() * sizeof(float)) == 0 && std::memcmp(a.r.data(), b.r.data(), a.r.size() * sizeof(float)) == 0;
}
double peak(const Heard& h) {
	double p = 0.0;
	for (float v : h.l) {
		p = std::max(p, static_cast<double>(std::fabs(v)));
	}
	return p;
}

//--------------------------------------------------------------------------------------------------//
// THE FM RACK'S HOLDER, as the device suites build it.

const dev::Descriptor* find(void*, const char* tag) {
	return dev::sameTag(tag, fs::kTraits.tag) ? &fs::kDescriptor : nullptr;
}
const dev::Catalogue kCat { nullptr, &find };

struct Holder {
	void* storage = nullptr;
	explicit Holder(size_t voices = 2) {
		const dev::AudioOps& ops = fr::kAudioOps;
		storage = ::operator new(ops.stateBytes, std::align_val_t(ops.stateAlign));
		ops.construct(storage);
		fr::kContainerOps.adopt(storage, kCat);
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
	rack::RackBridge* bridge(size_t lane) const { return fr::laneOf(storage, lane)->bridge(); }
	DeviceInstanceId seat(const char* tag, const float* row, size_t n) {
		rack::RackBridge* b = bridge(0);
		const DeviceInstanceId id = b->addDevice(tag);
		REQUIRE(id != kNoInstance);
		for (size_t i = 0; i < n; ++i) {
			b->setField(id, i, row[i]);
		}
		b->drain();
		return id;
	}
	void* deviceStorage() const {
		rack::RackEngine& e = fr::laneOf(storage, 0)->engine();
		const size_t at = e.deviceAtPosition(0);
		REQUIRE(at != rack::RackEngine::kNoSlot);
		return e.slotAtLane(at).storage.get();
	}
	bool save(std::vector<uint8_t>* out) {
		out->clear();
		const dev::ByteSink sink { out, [](void* ctx, const uint8_t* data, size_t n) {
			                          auto* v = static_cast<std::vector<uint8_t>*>(ctx);
			                          v->insert(v->end(), data, data + n);
		                          } };
		return fr::kContainerOps.saveState(storage, sink);
	}
	bool load(const std::vector<uint8_t>& body) {
		const bool ok = fr::kContainerOps.loadState(storage, body.data(), body.size());
		for (size_t lane = 0; lane < 4; ++lane) {
			bridge(lane)->drain();
		}
		return ok;
	}
	/// ONE VOICE'S BLOCKS, a Position step at every block when the configuration ramps.
	Heard play(DeviceInstanceId id, size_t positionControl, const Cfg& c, int total = 3072, int cut = 256) {
		fr::kAudioOps.resetVoice(storage, 0);
		Heard h;
		h.l.assign(static_cast<size_t>(total), 0.0f);
		h.r.assign(static_cast<size_t>(total), 0.0f);
		dev::NoteContext note;
		note.pitchSemitones = c.pitch;
		note.gate = true;
		int block = 0;
		for (int at = 0; at < total; at += cut, ++block) {
			if (c.ramp) {
				bridge(0)->setField(id, positionControl, 0.1f + 0.8f * static_cast<float>(block) / static_cast<float>(total / cut));
				bridge(0)->drain();
			}
			const int n = std::min(cut, total - at);
			fr::kAudioOps.beginPerVoiceBlock(storage);
			fr::kAudioOps.processVoice(storage, 0, h.l.data() + at, h.r.data() + at, n, note);
		}
		return h;
	}
};

Heard holderRender(const Cfg& c) {
	Holder h;
	const fs::Row row = fs::rowOf(oscillatorOf(c));
	const DeviceInstanceId id = h.seat(fs::kTraits.tag, row.data(), row.size());
	if (c.table == fs::kImportedTable) {
		const std::vector<float> f = importedFrames();
		REQUIRE(wtd::importFrames(h.deviceStorage(), f.data(), 3, "t").ok);
	}
	return h.play(id, static_cast<size_t>(fs::Param::Position), c);
}

//--------------------------------------------------------------------------------------------------//
// THE REAL SYNTH.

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

struct Rig {
	ParamSet params;
	Synth synth { params };
	ParamBridge bridge;
	void* surface = nullptr;
	std::vector<float> l = std::vector<float>(256), r = std::vector<float>(256);

	explicit Rig(const std::vector<uint8_t>* saved = nullptr) {
		synth.activate(kRate, 4096);
		params.setBase(static_cast<clap_id>(ParamId::OscType), static_cast<double>(OscType::Fm));
		params.setBase(static_cast<clap_id>(ParamId::Level), 1.0);
		params.setBase(static_cast<clap_id>(ParamId::VoiceLevel), 1.0);
		if (saved == nullptr) {
			REQUIRE(bridge.provisionRoot(true));
		}
		else {
			// A PATCH LOADED: the whole chain record, with the holder's body (its lanes' devices and their tables).
			MemoryStream stream;
			stream.bytes = *saved;
			clap_istream in = stream.in();
			rack::RackPatch patch;
			bool present = false;
			REQUIRE(loadChainsBlock(&in, &patch, &present));
			(void)bridge.restoreChains(patch);
		}
		(void)synth.provisionDevices(bridge.chainState(), bridge.publishedChains().sequence(), &bridge.fxBodies());
		(void)publishEditorLanes(bridge, params, synth);
		surface = bridge.fxBodies().surfaceOf(bridge.rootDevice());
		REQUIRE(surface != nullptr);
	}
	rack::RackBridge* lane(size_t i) { return fr::laneOf(surface, i)->bridge(); }
	void publish() { (void)publishEditorLanes(bridge, params, synth); }
	void* storageOf(size_t laneIndex) {
		rack::RackEngine& e = fr::laneOf(surface, laneIndex)->engine();
		const size_t at = e.deviceAtPosition(0);
		REQUIRE(at != rack::RackEngine::kNoSlot);
		return e.slotAtLane(at).storage.get();
	}
	/// LANE 0'S SOUND-MAKER AS `tag` with `row`: the Oscillator already there takes the row; the Wavetable replaces it.
	DeviceInstanceId seat(const char* tag, const float* row, size_t n) {
		rack::RackBridge* b = lane(0);
		DeviceInstanceId id = b->deviceAtPosition(0);
		if (!dev::sameTag(tag, fs::kTraits.tag)) {
			b->removeDevice(id);
			b->drain();
			id = b->addDevice(tag);
			REQUIRE(id != kNoInstance);
		}
		for (size_t i = 0; i < n; ++i) {
			b->setField(id, i, row[i]);
		}
		b->drain();
		publish();
		return id;
	}
	Heard play(DeviceInstanceId id, size_t positionControl, const Cfg& c, int blocks = 12) {
		Heard h;
		synth.noteOn(0, static_cast<int16_t>(c.pitch), c.pitch, 1.0);
		for (int b = 0; b < blocks; ++b) {
			if (c.ramp) {
				lane(0)->setField(id, positionControl, 0.1f + 0.8f * static_cast<float>(b) / static_cast<float>(blocks));
				lane(0)->drain();
				publish();
			}
			synth.render(l.data(), r.data(), 256);
			h.l.insert(h.l.end(), l.begin(), l.end());
			h.r.insert(h.r.end(), r.begin(), r.end());
		}
		return h;
	}
};

Heard synthRender(const Cfg& c) {
	Rig rig;
	const fs::Row row = fs::rowOf(oscillatorOf(c));
	const DeviceInstanceId id = rig.seat(fs::kTraits.tag, row.data(), row.size());
	const size_t position = static_cast<size_t>(fs::Param::Position);
	if (c.table == fs::kImportedTable) {
		const std::vector<float> f = importedFrames();
		REQUIRE(wtd::importFrames(rig.storageOf(0), f.data(), 3, "t").ok);
	}
	if (c.stereoPos) {
		rack::RackBridge* b = rig.lane(0);
		const DeviceInstanceId tool = b->addDevice(mod::stereo::kTraits.tag);
		REQUIRE(tool != kNoInstance);
		b->setField(tool, static_cast<size_t>(mod::stereo::Param::In), 1.0f);
		b->drain();
		b->setRouteAmount(backplane::Source::output(tool, static_cast<size_t>(mod::stereo::Output::Split)), backplane::Destination::control(id, position), 0.4f);
		b->drain();
		rig.publish();
	}
	return rig.play(id, position, c);
}

} // namespace

TEST_CASE("wavetable kind: the Oscillator's new keys are appended after the stack keys, the Kind gains Wavetable as its 4th choice, and the existing kinds keep their values") {
	CHECK(static_cast<int>(fs::Param::StackSpread) == 27);
	CHECK(static_cast<int>(fs::Param::Table) == 28);
	CHECK(static_cast<int>(fs::Param::Position) == 29);
	CHECK(static_cast<int>(fs::Param::RemoveFund) == 30);
	CHECK(static_cast<int>(fs::Param::FrameNorm) == 31);
	CHECK(static_cast<int>(fs::Kind::Basic) == 0);
	CHECK(static_cast<int>(fs::Kind::Noise) == 1);
	CHECK(static_cast<int>(fs::Kind::Sub) == 2);
	CHECK(static_cast<int>(fs::Kind::Wavetable) == 3);
	CHECK(std::string(fs::kParamDescs[static_cast<size_t>(fs::Param::Table)].key) == "fmsrc_table");
	CHECK(std::string(fs::kParamDescs[static_cast<size_t>(fs::Param::Position)].key) == "fmsrc_position");
	CHECK(std::string(fs::kParamDescs[static_cast<size_t>(fs::Param::RemoveFund)].key) == "fmsrc_remove_fund");
	CHECK(std::string(fs::kParamDescs[static_cast<size_t>(fs::Param::FrameNorm)].key) == "fmsrc_frame_norm");
	// THE DEFAULTS are the Wavetable's: Frame Normalize on, the rest off or first.
	const fs::Settings d = fs::stateOf(fs::Row {}, 0);
	CHECK(d.table == 0);
	CHECK(d.position == 0.0f);
	CHECK_FALSE(d.removeFund);
	CHECK(d.frameNorm);
	// THE LABELS: the sixteen built-ins and the imported one last (stored by label, so the places are fixed), and the tooltips are there.
	CHECK(std::string(fs::kTableNames[0]) == "Shapes");
	CHECK(std::string(fs::kTableNames[15]) == "Sub to Air");
	CHECK(std::string(fs::kTableNames[fs::kImportedTable]) == "Imported");
	CHECK(fs::kImportedTable == 16);
	for (const fs::Param p : { fs::Param::Table, fs::Param::Position, fs::Param::RemoveFund, fs::Param::FrameNorm }) {
		CHECK(std::string(fs::kParamDescs[static_cast<size_t>(p)].tooltip).size() > 40);
	}
	CHECK(fs::kParamDescs[static_cast<size_t>(fs::Param::Position)].stereo);
	// THE GATES: the four act for the Wavetable kind only, and the pitch boxes for Basic and Wavetable.
	for (const fs::Param p : { fs::Param::Table, fs::Param::Position, fs::Param::RemoveFund, fs::Param::FrameNorm }) {
		const dev::ParamDesc& pd = fs::kParamDescs[static_cast<size_t>(p)];
		CHECK(pd.gateControl == fs::kKindControl);
		CHECK(pd.gateMask == fs::kWavetableOnly);
	}
	// THE PITCH BOXES act in every kind whose pitch is the oscillator's own: Basic Shapes, Wavetable and Sample (a Sample's read is one period at its root per cycle, so Coarse, Fine, the
	// octaves and the semitones move it as they move a Basic slot); not Noise (no pitch) nor Sub (its Octave switch). Stated kind by kind, not through the device's own mask names.
	const auto bitOf = [](fs::Kind k) { return 1u << static_cast<unsigned>(k); };
	const uint32_t pitchKinds = bitOf(fs::Kind::Basic) | bitOf(fs::Kind::Wavetable) | bitOf(fs::Kind::Sample);
	for (const fs::Param p : { fs::Param::Coarse, fs::Param::Fine, fs::Param::PitchOct, fs::Param::PitchSemi }) {
		CAPTURE(fs::kParamDescs[static_cast<size_t>(p)].key);
		CHECK(fs::kParamDescs[static_cast<size_t>(p)].gateMask == pitchKinds);
	}
}

// THE KERNEL'S SLOT, restated from the row's meaning (not through the Oscillator's own conversion): the pitch is octaves, semitones and Coarse added plus the ratio's 12 log2; the table is the registry's set.
fmx::SlotControls expectedSlot(const Cfg& c, const feathers::TableSet* imported) {
	fmx::SlotControls a;
	a.kind = fmx::Kind::Table;
	a.table = c.table == fs::kImportedTable ? imported : feathers::wavetable::builtinSet(c.table);
	a.tableSerial = a.table != nullptr ? a.table->buildSerial() : 0;
	a.position = c.position;
	a.removeFundamental = c.removeFund;
	a.frameNormalize = c.frameNorm;
	a.parts = c.stack;
	a.detuneCents = c.detune;
	a.spread = c.spread;
	a.coarseSemitones = static_cast<float>(c.ratioNum == c.ratioDen ? 0.0 : 12.0 * std::log2(static_cast<double>(c.ratioNum) / static_cast<double>(c.ratioDen)));
	a.level = c.level;
	a.warp[0] = { c.warpType > 0 ? fmwarp::PhaseWarp::Fold : fmwarp::PhaseWarp::None, c.warpAmount, 0.0f };
	return a;
}

TEST_CASE("wavetable kind: a Wavetable-kind row is the kernel's table slot, field for field, and the other kinds' controls take no part in it") {
	feathers::wavetable::ensureBuiltins(); // so the tables and their serials are there to compare
	for (const Cfg& c : configs()) {
		INFO(c.name);
		fs::Settings o = oscillatorOf(c);
		// the other kinds' values are set to something other than their defaults: they must change nothing
		o.sine = 0.2f;
		o.saw = 0.8f;
		o.phase = 0.37f;
		o.color = 0.1f;
		o.octave = 2;
		const fmx::SlotControls a = fs::slotControlsOf(o, nullptr);
		const fmx::SlotControls b = expectedSlot(c, nullptr);
		CHECK(a.kind == fmx::Kind::Table);
		CHECK(a.table == b.table);
		CHECK((a.table != nullptr) == (c.table != fs::kImportedTable)); // a built-in is there; "Imported" with nothing imported is null
		CHECK((a.tableSerial != 0) == (a.table != nullptr));
		CHECK(a.tableSerial == b.tableSerial);
		CHECK(a.position == b.position);
		CHECK(a.removeFundamental == b.removeFundamental);
		CHECK(a.frameNormalize == b.frameNormalize);
		CHECK(a.coarseSemitones == b.coarseSemitones);
		CHECK(a.fineCents == b.fineCents);
		CHECK(a.parts == b.parts);
		CHECK(a.detuneCents == b.detuneCents);
		CHECK(a.spread == b.spread);
		CHECK(a.level == b.level);
		CHECK(a.warp[0].type == b.warp[0].type);
		CHECK(a.warp[0].amount == b.warp[0].amount);
		CHECK(a.phaseTurns == 0.0f);
		CHECK(a.shapes == fmx::SlotControls {}.shapes);
		CHECK(a.color == fmx::SlotControls {}.color);
		CHECK(a.octave == fmx::SlotControls {}.octave);
	}
}

TEST_CASE("wavetable kind: the new controls are silent for Basic, Noise and Sub: the slot is the kernel's of before whatever their values") {
	for (const fs::Kind kind : { fs::Kind::Basic, fs::Kind::Noise, fs::Kind::Sub }) {
		fs::Settings plain;
		plain.kind = static_cast<int>(kind);
		fs::Settings loud = plain;
		loud.table = 7;
		loud.position = 0.9f;
		loud.removeFund = true;
		loud.frameNorm = false;
		const fmx::SlotControls a = fs::slotControlsOf(plain), b = fs::slotControlsOf(loud);
		CHECK(a.kind == b.kind);
		CHECK(a.kind != fmx::Kind::Table);
		CHECK(a.table == nullptr);
		CHECK(b.table == nullptr);
		CHECK(b.position == a.position);
		CHECK(b.removeFundamental == a.removeFundamental);
		CHECK(b.frameNormalize == a.frameNormalize);
	}
}

/// THE KERNEL'S RENDER of a configuration, both ears, as the holder's lane makes it: one table slot at lane A, a Position step at each block when the configuration ramps.
Heard kernelRender(const Cfg& c, const feathers::TableSet* imported, int total = 3072, int cut = 256) {
	fmx::Controls k;
	for (fmx::SlotControls& s : k.slot) {
		s = fs::offSlot();
	}
	k.slot[0] = expectedSlot(c, imported);
	k.master = 1.0f;
	k.width = 0.0f;
	fmx::Voice v;
	v.setSampleRate(kRate);
	v.reset();
	v.setControls(k);
	v.noteOn(440.0 * std::exp2((static_cast<double>(c.pitch) - 69.0) / 12.0), fs::noiseSeedFor(0, c.pitch));
	Heard h;
	h.l.assign(static_cast<size_t>(total), 0.0f);
	h.r.assign(static_cast<size_t>(total), 0.0f);
	int block = 0;
	for (int at = 0; at < total; at += cut, ++block) {
		if (c.ramp) {
			k.slot[0].position = 0.1f + 0.8f * static_cast<float>(block) / static_cast<float>(total / cut);
			v.setControls(k);
		}
		for (int k = 0; k < std::min(cut, total - at); k += fmx::kMaxHost) {
			v.renderStereo(h.l.data() + at + k, h.r.data() + at + k, std::min(fmx::kMaxHost, std::min(cut, total - at) - k));
		}
	}
	return h;
}

double maxDiff(const std::vector<float>& a, const std::vector<float>& b) {
	REQUIRE(a.size() == b.size());
	double d = 0.0;
	for (size_t i = 0; i < a.size(); ++i) {
		d = std::max(d, std::fabs(static_cast<double>(a[i]) - static_cast<double>(b[i])));
	}
	return d;
}

#if FEATHERS_PINNED_PLATFORM // only the pinned hashes use it
uint64_t fnv(const Heard& h) {
	uint64_t x = 1469598103934665603ull;
	for (const std::vector<float>* v : { &h.l, &h.r }) {
		for (float f : *v) {
			uint32_t b = 0;
			std::memcpy(&b, &f, 4);
			for (int k = 0; k < 4; ++k) {
				x = (x ^ ((b >> (8 * k)) & 255u)) * 1099511628211ull;
			}
		}
	}
	return x;
}
#endif

// WHAT THE SEPARATE WAVETABLE DEVICE RENDERED for these configurations, as the hash of both ears (FNV-1a over the float bits), taken on the device before it was removed: through the FM rack's holder (0: a
// stereo route needs the real synth) and through the real synth. Bit-exact, so they are held on the platform they were taken on; the value assertions beside them hold everywhere.
struct Pin {
	uint64_t holder, synth;
};
constexpr Pin kPins[] = {
	{ 6739719442583760927ull, 12063303663320847391ull }, // built-in 0, static Position
	{ 6115437498706827395ull, 11442489370681385215ull }, // built-in 5
	{ 5330402179195637551ull, 2880430386632060579ull },  // built-in 9
	{ 10148052708897125635ull, 15060293158691734703ull }, // imported
	{ 4103662509569491715ull, 2053881884190555235ull }, // Position ramping
	{ 2077024946356414923ull, 8113586900459736891ull },   // Remove Fundamental on, Frame Normalize off
	{ 4698981293450450475ull, 370218183954927411ull }, // Frame Normalize on
	{ 18023661223307410583ull, 3618478399224945603ull },  // Fold warp and Remove Fundamental
	{ 757347341204765984ull, 14237660301775424229ull },    // stack of 3 with Spread
	{ 0, 4365006551129995287ull },                        // stereo Position route
	{ 16680953914332617895ull, 13663010805155822531ull },  // ratio 3/2
};

TEST_CASE("wavetable kind: through the FM rack's holder an Oscillator of kind Wavetable renders the kernel's table slot, and what the separate device rendered, for every configuration") {
	const std::vector<Cfg> all = configs();
	REQUIRE(all.size() == std::size(kPins));
	for (size_t i = 0; i < all.size(); ++i) {
		const Cfg& c = all[i];
		if (c.stereoPos) {
			continue; // the synth road's
		}
		INFO(c.name);
		const Heard osc = holderRender(c);
		CHECK(peak(osc) > 0.01); // sounding (not vacuous)
		// THE VALUE: the kernel's slot restated here (the imported table is the one the Oscillator holds, which its own import road made)
		std::unique_ptr<Holder> keep;
		const feathers::TableSet* imported = nullptr;
		if (c.table == fs::kImportedTable) {
			keep = std::make_unique<Holder>();
			const fs::Row row = fs::rowOf(oscillatorOf(c));
			(void)keep->seat(fs::kTraits.tag, row.data(), row.size());
			const std::vector<float> f = importedFrames();
			REQUIRE(wtd::importFrames(keep->deviceStorage(), f.data(), 3, "t").ok);
			imported = wtd::importedSetForTest(keep->deviceStorage());
		}
		// a ramp moves Position at each block, which the kernel call's own ramps follow in their own chunks: the bound there is the ramp's, not the bit
		const Heard want = kernelRender(c, imported);
		CHECK(maxDiff(osc.l, want.l) < (c.ramp ? 0.05 : 1e-6));
		CHECK(maxDiff(osc.r, want.r) < (c.ramp ? 0.05 : 1e-6));
#if FEATHERS_PINNED_PLATFORM
		CHECK(fnv(osc) == kPins[i].holder);
#endif
	}
}

TEST_CASE("wavetable kind: through the real synth an Oscillator of kind Wavetable renders what the separate device rendered, for every configuration") {
	const std::vector<Cfg> all = configs();
	REQUIRE(all.size() == std::size(kPins));
	for (size_t i = 0; i < all.size(); ++i) {
		const Cfg& c = all[i];
		INFO(c.name);
		const Heard osc = synthRender(c);
		CHECK(peak(osc) > 0.01);
		CHECK(osc.l.size() == 3072);
		// a stereo Position route makes the two ears differ; every other configuration's ears are what the lane gives them (the same signal: the lane is mono)
		if (c.stereoPos) {
			CHECK(maxDiff(osc.l, osc.r) > 1e-4);
		}
#if FEATHERS_PINNED_PLATFORM
		CHECK(fnv(osc) == kPins[i].synth);
#endif
	}
}

TEST_CASE("wavetable kind: the equivalence is not vacuous: another table, Position or Remove Fundamental is not the same render") {
	Cfg a;
	a.table = 3;
	const Heard base = holderRender(a);
	Cfg b = a;
	b.table = 4;
	CHECK_FALSE(same(base, holderRender(b)));
	b = a;
	b.position = 0.7f;
	CHECK_FALSE(same(base, holderRender(b)));
	b = a;
	b.removeFund = true;
	CHECK_FALSE(same(base, holderRender(b)));
	b = a;
	b.stack = 3;
	CHECK_FALSE(same(base, holderRender(b)));
}

TEST_CASE("wavetable kind: an imported table is saved with its Oscillator at kind Basic, and the Wavetable kind plays it after a load, bit for bit") {
	Cfg c;
	c.table = fs::kImportedTable;
	c.position = 0.5f;
	std::vector<uint8_t> bundle;
	Heard first;
	{
		// THE OSCILLATOR IS A BASIC SHAPES ONE when the table is imported and when the patch is saved.
		Holder h;
		fs::Settings basic;
		basic.table = fs::kImportedTable;
		basic.position = 0.5f;
		const fs::Row row = fs::rowOf(basic);
		const DeviceInstanceId id = h.seat(fs::kTraits.tag, row.data(), row.size());
		const std::vector<float> f = importedFrames();
		REQUIRE(wtd::importFrames(h.deviceStorage(), f.data(), 3, "kept.wav").ok);
		REQUIRE(h.save(&bundle));
		// then it is switched to the Wavetable kind and played
		const fs::Row wave = fs::rowOf(oscillatorOf(c));
		for (size_t i = 0; i < wave.size(); ++i) {
			h.bridge(0)->setField(id, i, wave[i]);
		}
		h.bridge(0)->drain();
		first = h.play(id, static_cast<size_t>(fs::Param::Position), c);
		CHECK(peak(first) > 0.01);
	}
	Holder fresh;
	REQUIRE(fresh.load(bundle));
	void* d = fresh.deviceStorage();
	REQUIRE(wtd::hasImported(d)); // the table survived a save at kind Basic
	CHECK(std::string(wtd::importedName(d)) == "kept.wav");
	rack::RackBridge* b = fresh.bridge(0);
	const DeviceInstanceId id = b->deviceAtPosition(0);
	const fs::Row wave = fs::rowOf(oscillatorOf(c));
	for (size_t i = 0; i < wave.size(); ++i) {
		b->setField(id, i, wave[i]);
	}
	b->drain();
	const Heard again = fresh.play(id, static_cast<size_t>(fs::Param::Position), c);
	CHECK(same(first, again));
	// AND AT KIND WAVETABLE the save carries it too.
	std::vector<uint8_t> bundle2;
	REQUIRE(fresh.save(&bundle2));
	Holder third;
	REQUIRE(third.load(bundle2));
	CHECK(wtd::hasImported(third.deviceStorage()));
	CHECK(same(first, third.play(third.bridge(0)->deviceAtPosition(0), static_cast<size_t>(fs::Param::Position), c)));
}

TEST_CASE("wavetable kind: an Oscillator with no table saves no body, so a patch with none costs nothing") {
	Holder h;
	const fs::Row row = fs::rowOf(oscillatorOf(Cfg {}));
	(void)h.seat(fs::kTraits.tag, row.data(), row.size());
	std::vector<uint8_t> body;
	const dev::ByteSink sink { &body, [](void* ctx, const uint8_t* data, size_t n) {
		                          auto* v = static_cast<std::vector<uint8_t>*>(ctx);
		                          v->insert(v->end(), data, data + n);
		                      } };
	REQUIRE(wtd::kBodyOps.saveState(h.deviceStorage(), sink));
	CHECK(body.empty());
	CHECK_FALSE(wtd::hasImported(h.deviceStorage()));
	CHECK_FALSE(fs::hasSample(h.deviceStorage())); // no table and no sample: still no body
	// THROUGH THE OSCILLATOR'S OWN BODY ROAD too (the one its descriptor names): nothing.
	std::vector<uint8_t> own;
	const dev::ByteSink ownSink { &own, [](void* ctx, const uint8_t* data, size_t n) {
		                             auto* v = static_cast<std::vector<uint8_t>*>(ctx);
		                             v->insert(v->end(), data, data + n);
		                         } };
	REQUIRE(fs::kDescriptor.body != nullptr);
	REQUIRE(fs::kDescriptor.body->saveState(h.deviceStorage(), ownSink));
	CHECK(own.empty());
	// THE CAP: the table's own, the header that leads a body holding a sample, and the sample pointer's own (the Sampler's body bound).
	CHECK(fs::kDescriptor.body->maxBodyBytes == wtd::kMaxBodyBytes + fs::kSampleBodyHeaderBytes + feathers::fx::sampler::kMaxBodyBytes);
}

TEST_CASE("wavetable kind: the instance's state starts with its table holder, so one body serves both devices (the storage cast is an identity)") {
	Holder h;
	const fs::Row row = fs::rowOf(oscillatorOf(Cfg {}));
	(void)h.seat(fs::kTraits.tag, row.data(), row.size());
	void* s = h.deviceStorage();
	REQUIRE(wtd::importFrames(s, importedFrames().data(), 3, "t").ok);
	// the storage is read as a UserHolder at its start: the same table is reached through the base the editor's API uses
	CHECK(static_cast<wtd::UserHolder*>(s)->user.current() != nullptr);
	CHECK(wtd::importedSet(s) == static_cast<wtd::UserHolder*>(s)->user.current()->set.get());
}

// A TABLE CLEARED IN THE EDITOR stays cleared across an engine restart: the converger refreshes the stored body with an empty one (body-clear).
TEST_CASE("wavetable kind: a clear stays cleared across a restart of the engine (the converger rebuilds from the stored body, so a clear must reach the store)") {
	Cfg c;
	c.table = fs::kImportedTable;
	// A PATCH WITH AN IMPORTED TABLE, saved from one rig and loaded into another (so the store holds the table's body).
	std::vector<uint8_t> saved;
	{
		Rig first;
		const fs::Row row = fs::rowOf(oscillatorOf(c));
		(void)first.seat(fs::kTraits.tag, row.data(), row.size());
		REQUIRE(wtd::importFrames(first.storageOf(0), importedFrames().data(), 3, "t").ok);
		MemoryStream stream;
		clap_ostream out = stream.out();
		REQUIRE(saveChainsBlock(&out, first.bridge.chainsPatch()));
		saved = stream.bytes;
	}
	Rig rig(&saved);
	rig.synth.noteOn(0, 57, 57, 1.0);
	rig.synth.render(rig.l.data(), rig.r.data(), 256);
	REQUIRE(wtd::hasImported(rig.storageOf(0))); // the load brought the table
	wtd::clearImported(rig.storageOf(0));
	CHECK_FALSE(wtd::hasImported(rig.storageOf(0)));
	rig.synth.render(rig.l.data(), rig.r.data(), 256);
	// A RESTART: the engine is stopped and started again at another rate, which throws instances away and builds them again.
	rig.synth.activate(44100.0, 4096);
	(void)rig.synth.provisionDevices(rig.bridge.chainState(), rig.bridge.publishedChains().sequence(), &rig.bridge.fxBodies());
	rig.publish();
	rig.surface = rig.bridge.fxBodies().surfaceOf(rig.bridge.rootDevice()); // the holder may be a new instance
	REQUIRE(rig.surface != nullptr);
	rig.synth.noteOn(0, 57, 57, 1.0);
	for (int b = 0; b < 4; ++b) {
		rig.synth.render(rig.l.data(), rig.r.data(), 256);
	}
	CHECK_FALSE(wtd::hasImported(rig.storageOf(0)));
}

// A LEAF THAT FAILS TO SAVE INSIDE AN FM LANE costs only itself: the lane's own bridge writes its body from the RECORD (`patchOfRecord`), where the failing leaf falls back to its stored body, so the lane's OTHER device keeps what was
// edited since the load and the failing one keeps its stored table. (The engine road, `patchOf`, fails the whole chain at a failing leaf; it is the road of a chain with no bridge, which the product never has.)
TEST_CASE("save notes: a failing leaf in an FM lane keeps its own stored body and leaves the lane's other device its current edited state in the saved patch") {
	Cfg c;
	c.table = fs::kImportedTable;
	std::vector<uint8_t> saved;
	{
		Rig first;
		const fs::Row row = fs::rowOf(oscillatorOf(c));
		(void)first.seat(fs::kTraits.tag, row.data(), row.size());
		REQUIRE(wtd::importFrames(first.storageOf(0), importedFrames().data(), 3, "t").ok);
		REQUIRE(first.lane(1)->addDevice(fs::kTraits.tag) != kNoInstance);
		first.lane(1)->drain();
		MemoryStream stream;
		clap_ostream out = stream.out();
		REQUIRE(saveChainsBlock(&out, first.bridge.chainsPatch()));
		saved = stream.bytes;
	}
	Rig rig(&saved);
	rig.synth.render(rig.l.data(), rig.r.data(), 256);
	const DeviceInstanceId other = rig.lane(1)->deviceAtPosition(0);
	REQUIRE(other != kNoInstance);
	rig.lane(1)->setField(other, static_cast<size_t>(fs::Param::Level), 0.3f); // an edit since the load, in the lane's OTHER device
	rig.lane(1)->drain();
	wtd::setSaveFailsForTest(rig.storageOf(0), true); // lane A's Oscillator cannot save
	// THE TOP-LEVEL SAVE IS TOLD, THOUGH THE LEAF IS TWO BODIES DOWN: one note, the lane it sits in carried as data, worded with it, and nothing for the lane's device that saved. A second ask has the same one (notes are per save).
	{
		std::vector<rack::SaveNote> notes;
		backplane::RouteList routes;
		(void)rack::patchOfRecord(rig.bridge.chainRecord(), &rig.bridge.fxBodies(), {}, routes, feathersCoreCodec(), nullptr, {}, nullptr, &notes);
		REQUIRE(notes.size() == 1);
		CHECK(notes[0].where == "Lane A");
		CHECK(notes[0].kind == rack::SaveNote::Kind::KeptStored);
		CHECK(rack::saveNoteLine(notes[0]) == "Lane A: Saved with changes: 'Oscillator' could not save its state; its last stored state was kept");
		CHECK(rack::saveNoteLogLine(notes[0]) == "kept-stored device=Oscillator where=\"Lane A\" why=save-failed");
		std::vector<rack::SaveNote> again;
		(void)rack::patchOfRecord(rig.bridge.chainRecord(), &rig.bridge.fxBodies(), {}, routes, feathersCoreCodec(), nullptr, {}, nullptr, &again);
		CHECK(again.size() == 1);
	}
	std::vector<uint8_t> after;
	{
		MemoryStream stream;
		clap_ostream out = stream.out();
		REQUIRE(saveChainsBlock(&out, rig.bridge.chainsPatch()));
		after = stream.bytes;
	}
	wtd::setSaveFailsForTest(rig.storageOf(0), false);
	{
		std::vector<rack::SaveNote> clean;
		backplane::RouteList routes;
		(void)rack::patchOfRecord(rig.bridge.chainRecord(), &rig.bridge.fxBodies(), {}, routes, feathersCoreCodec(), nullptr, {}, nullptr, &clean);
		CHECK(clean.empty()); // a clean save says nothing, nested or not
	}
	Rig back(&after);
	const DeviceInstanceId there = back.lane(1)->deviceAtPosition(0);
	REQUIRE(there != kNoInstance);
	CHECK(back.lane(1)->fieldAt(there, static_cast<size_t>(fs::Param::Level)) == doctest::Approx(0.3f));
	CHECK(wtd::hasImported(back.storageOf(0))); // and the failing leaf still has the table its stored body held
}

// TWO LEVELS DOWN: an Oscillator in a Chain in lane B cannot save. One note, the path carried as data ("Lane B: Chain": the lane's scope label first, then the Chain that holds the leaf), worded and logged with it; the Chain's other
// device and lane A keep their edits in the saved patch, and the failing leaf keeps its stored table.
TEST_CASE("save notes: a failing leaf in a Chain in lane B is one note whose path is the lane then the Chain, and nothing else in the patch loses its edits") {
	Cfg c;
	c.table = fs::kImportedTable;
	const auto chainStorage = [](Rig& r, DeviceInstanceId id) {
		r.lane(1)->drain();
		return const_cast<void*>(r.lane(1)->containerSurfaceOf(id));
	};
	std::vector<uint8_t> saved;
	{
		Rig first;
		REQUIRE(first.lane(1) != nullptr);
		const DeviceInstanceId chain = first.lane(1)->addDevice(rack::kDeviceDescriptor.traits.tag);
		REQUIRE(chain != kNoInstance);
		first.lane(1)->drain();
		void* cs = chainStorage(first, chain);
		REQUIRE(cs != nullptr);
		rack::RackBridge* inner = rack::bridgeOf(cs);
		REQUIRE(inner != nullptr);
		const fs::Row row = fs::rowOf(oscillatorOf(c));
		const DeviceInstanceId leaf = inner->addDevice(fs::kTraits.tag);
		const DeviceInstanceId other = inner->addDevice(fs::kTraits.tag);
		REQUIRE((leaf != kNoInstance && other != kNoInstance));
		for (size_t i = 0; i < row.size(); ++i) {
			inner->setField(leaf, i, row[i]);
		}
		inner->drain();
		REQUIRE(inner->containerSurfaceOf(leaf) != nullptr);
		REQUIRE(wtd::importFrames(const_cast<void*>(inner->containerSurfaceOf(leaf)), importedFrames().data(), 3, "t").ok);
		MemoryStream stream;
		clap_ostream out = stream.out();
		REQUIRE(saveChainsBlock(&out, first.bridge.chainsPatch()));
		saved = stream.bytes;
	}
	Rig rig(&saved);
	rig.synth.render(rig.l.data(), rig.r.data(), 256);
	const auto findChain = [](Rig& r) {
		for (size_t at = 0; at < r.lane(1)->chainLength(); ++at) {
			const DeviceInstanceId id = r.lane(1)->deviceAtPosition(at);
			const device::Descriptor* d = r.lane(1)->descriptorOf(id);
			if (d != nullptr && dev::sameTag(d->traits.tag, rack::kDeviceDescriptor.traits.tag)) {
				return id;
			}
		}
		return kNoInstance;
	};
	const DeviceInstanceId chain = findChain(rig);
	REQUIRE(chain != kNoInstance);
	void* cs = chainStorage(rig, chain);
	REQUIRE(cs != nullptr);
	rack::RackBridge* inner = rack::bridgeOf(cs);
	REQUIRE(inner != nullptr);
	const DeviceInstanceId leaf = inner->deviceAtPosition(0);
	const DeviceInstanceId other = inner->deviceAtPosition(1);
	REQUIRE((leaf != kNoInstance && other != kNoInstance));
	inner->drain();
	void* leafStorage = const_cast<void*>(inner->containerSurfaceOf(leaf));
	REQUIRE(wtd::hasImported(leafStorage));
	inner->setField(other, static_cast<size_t>(fs::Param::Level), 0.3f); // edits since the load: the Chain's other device ...
	inner->drain();
	const DeviceInstanceId laneA = rig.lane(0)->deviceAtPosition(0);
	rig.lane(0)->setField(laneA, static_cast<size_t>(fs::Param::Level), 0.4f); // ... and lane A's
	rig.lane(0)->drain();
	backplane::RouteList routes;
	std::vector<rack::SaveNote> clean;
	(void)rack::patchOfRecord(rig.bridge.chainRecord(), &rig.bridge.fxBodies(), {}, routes, feathersCoreCodec(), nullptr, {}, nullptr, &clean);
	CHECK(clean.empty()); // a clean save none
	wtd::setSaveFailsForTest(leafStorage, true);
	std::vector<rack::SaveNote> notes;
	(void)rack::patchOfRecord(rig.bridge.chainRecord(), &rig.bridge.fxBodies(), {}, routes, feathersCoreCodec(), nullptr, {}, nullptr, &notes);
	REQUIRE(notes.size() == 1);
	CHECK(notes[0].where == "Lane B: Chain");
	CHECK(notes[0].kind == rack::SaveNote::Kind::KeptStored);
	CHECK(rack::saveNoteLine(notes[0]) == "Lane B: Chain: Saved with changes: 'Oscillator' could not save its state; its last stored state was kept");
	CHECK(rack::saveNoteLogLine(notes[0]) == "kept-stored device=Oscillator where=\"Lane B: Chain\" why=save-failed");
	std::vector<uint8_t> after;
	{
		MemoryStream stream;
		clap_ostream out = stream.out();
		REQUIRE(saveChainsBlock(&out, rig.bridge.chainsPatch()));
		after = stream.bytes;
	}
	wtd::setSaveFailsForTest(leafStorage, false);
	Rig back(&after);
	const DeviceInstanceId chainBack = findChain(back);
	rack::RackBridge* innerBack = rack::bridgeOf(chainStorage(back, chainBack));
	REQUIRE(innerBack != nullptr);
	CHECK(innerBack->fieldAt(innerBack->deviceAtPosition(1), static_cast<size_t>(fs::Param::Level)) == doctest::Approx(0.3f));
	CHECK(back.lane(0)->fieldAt(back.lane(0)->deviceAtPosition(0), static_cast<size_t>(fs::Param::Level)) == doctest::Approx(0.4f));
	innerBack->drain();
	CHECK(wtd::hasImported(const_cast<void*>(innerBack->containerSurfaceOf(innerBack->deviceAtPosition(0))))); // the failing leaf kept its stored table
}

namespace {

/// ONE STEP DOWN INTO A CONTAINER OF THE FM LANE'S, building it (`build`) or finding what a loaded patch brought back.
using Step = rack::RackBridge* (*)(rack::RackBridge& above, bool build);

DeviceInstanceId findByTag(rack::RackBridge& b, const char* tag) {
	b.drain();
	for (size_t at = 0; at < b.chainLength(); ++at) {
		const DeviceInstanceId id = b.deviceAtPosition(at);
		const device::Descriptor* d = b.descriptorOf(id);
		if (d != nullptr && dev::sameTag(d->traits.tag, tag)) {
			return id;
		}
	}
	return kNoInstance;
}

DeviceInstanceId holderOf(rack::RackBridge& b, const char* tag, bool build) {
	const DeviceInstanceId id = build ? b.addDevice(tag) : findByTag(b, tag);
	b.drain();
	return id;
}

rack::RackBridge* intoChain(rack::RackBridge& above, bool build) {
	const DeviceInstanceId id = holderOf(above, rack::kDeviceDescriptor.traits.tag, build);
	return id == kNoInstance ? nullptr : rack::bridgeOf(const_cast<void*>(above.containerSurfaceOf(id)));
}

rack::RackBridge* intoRack(rack::RackBridge& above, bool build) {
	const DeviceInstanceId id = holderOf(above, rack::parallel::kDescriptor.traits.tag, build);
	void* storage = id == kNoInstance ? nullptr : const_cast<void*>(above.containerSurfaceOf(id));
	if (storage == nullptr) {
		return nullptr;
	}
	rack::parallel::Rack* rk = rack::parallel::rackOf(storage);
	if (build && rk->chainCount() == 0) {
		(void)rk->addChain();
	}
	rack::InnerChain* c = rk->chainAt(0);
	return c == nullptr ? nullptr : c->bridge();
}

/// A SITE ON THE LANE'S OWN FIRST DEVICE: its post chain.
rack::RackBridge* intoSite(rack::RackBridge& above, bool build) {
	above.drain();
	const DeviceInstanceId owner = above.deviceAtPosition(0);
	if (build && !above.openSite(owner)) {
		return nullptr;
	}
	above.drain();
	auto* site = static_cast<rack::SiteChains*>(const_cast<void*>(above.containerSurfaceOf(siteKeyOf(owner))));
	return site == nullptr ? nullptr : site->post().bridge();
}

/// A FAILING LEAF `steps` DOWN FROM FM LANE B, with a neighbour beside it and a device in lane A, each edited after the load: the patch has exactly one note,
/// with the path `where`, in the sentence and the log line restated here, a clean save gives none, and the edits stay.
void failedSaveNested(std::initializer_list<Step> steps, const std::string& where) {
	Cfg c;
	c.table = fs::kImportedTable;
	const auto reach = [&](Rig& r, bool build) {
		rack::RackBridge* at = r.lane(1);
		for (Step s : steps) {
			at = at == nullptr ? nullptr : s(*at, build);
		}
		return at;
	};
	std::vector<uint8_t> saved;
	{
		Rig first;
		REQUIRE(first.lane(1) != nullptr);
		rack::RackBridge* inner = reach(first, true);
		REQUIRE(inner != nullptr);
		const fs::Row row = fs::rowOf(oscillatorOf(c));
		const DeviceInstanceId leaf = inner->addDevice(fs::kTraits.tag);
		const DeviceInstanceId other = inner->addDevice(fs::kTraits.tag);
		REQUIRE((leaf != kNoInstance && other != kNoInstance));
		for (size_t i = 0; i < row.size(); ++i) {
			inner->setField(leaf, i, row[i]);
		}
		inner->drain();
		REQUIRE(inner->containerSurfaceOf(leaf) != nullptr);
		REQUIRE(wtd::importFrames(const_cast<void*>(inner->containerSurfaceOf(leaf)), importedFrames().data(), 3, "t").ok);
		MemoryStream stream;
		clap_ostream out = stream.out();
		REQUIRE(saveChainsBlock(&out, first.bridge.chainsPatch()));
		saved = stream.bytes;
	}
	Rig rig(&saved);
	rig.synth.render(rig.l.data(), rig.r.data(), 256);
	rack::RackBridge* inner = reach(rig, false);
	REQUIRE(inner != nullptr);
	inner->drain();
	// the leaf and its neighbour are the innermost chain's two Oscillators, in the order they were added
	const DeviceInstanceId leaf = inner->deviceAtPosition(0);
	const DeviceInstanceId other = inner->deviceAtPosition(1);
	REQUIRE((leaf != kNoInstance && other != kNoInstance));
	void* leafStorage = const_cast<void*>(inner->containerSurfaceOf(leaf));
	REQUIRE(wtd::hasImported(leafStorage));
	inner->setField(other, static_cast<size_t>(fs::Param::Level), 0.3f);
	inner->drain();
	const DeviceInstanceId laneA = rig.lane(0)->deviceAtPosition(0);
	rig.lane(0)->setField(laneA, static_cast<size_t>(fs::Param::Level), 0.4f);
	rig.lane(0)->drain();
	backplane::RouteList routes;
	std::vector<rack::SaveNote> clean;
	(void)rack::patchOfRecord(rig.bridge.chainRecord(), &rig.bridge.fxBodies(), {}, routes, feathersCoreCodec(), nullptr, {}, nullptr, &clean);
	CHECK(clean.empty());
	wtd::setSaveFailsForTest(leafStorage, true);
	std::vector<rack::SaveNote> notes;
	(void)rack::patchOfRecord(rig.bridge.chainRecord(), &rig.bridge.fxBodies(), {}, routes, feathersCoreCodec(), nullptr, {}, nullptr, &notes);
	REQUIRE(notes.size() == 1);
	CHECK(notes[0].where == where);
	CHECK(notes[0].kind == rack::SaveNote::Kind::KeptStored);
	CHECK(rack::saveNoteLine(notes[0]) == where + ": Saved with changes: 'Oscillator' could not save its state; its last stored state was kept");
	CHECK(rack::saveNoteLogLine(notes[0]) == "kept-stored device=Oscillator where=\"" + where + "\" why=save-failed");
	std::vector<uint8_t> after;
	{
		MemoryStream stream;
		clap_ostream out = stream.out();
		REQUIRE(saveChainsBlock(&out, rig.bridge.chainsPatch()));
		after = stream.bytes;
	}
	wtd::setSaveFailsForTest(leafStorage, false);
	Rig back(&after);
	rack::RackBridge* innerBack = reach(back, false);
	REQUIRE(innerBack != nullptr);
	innerBack->drain();
	CHECK(innerBack->fieldAt(innerBack->deviceAtPosition(1), static_cast<size_t>(fs::Param::Level)) == doctest::Approx(0.3f));
	CHECK(back.lane(0)->fieldAt(back.lane(0)->deviceAtPosition(0), static_cast<size_t>(fs::Param::Level)) == doctest::Approx(0.4f));
	CHECK(wtd::hasImported(const_cast<void*>(innerBack->containerSurfaceOf(innerBack->deviceAtPosition(0)))));
}

} // namespace

TEST_CASE("save notes: a failing leaf in a Rack's chain in lane B is one note, and nothing else in the patch loses its edits") {
	failedSaveNested({ &intoRack }, "Lane B: Rack");
}

TEST_CASE("save notes: a failing leaf in an Oscillator's site in lane B is one note, and nothing else in the patch loses its edits") {
	failedSaveNested({ &intoSite }, "Lane B: Oscillator site: Post");
}

TEST_CASE("save notes: a failing leaf in a Rack in a Chain in lane B is one note three containers deep, and nothing else in the patch loses its edits") {
	failedSaveNested({ &intoChain, &intoRack }, "Lane B: Chain: Rack");
}

// A PATCH THAT HOLDS THE SEPARATE WAVETABLE DEVICE (removed: it is an Oscillator of kind Wavetable now, and an old patch is not carried over). The bytes are what an FM rack's body held with that device in lane A
// (device tag "wavetable", table Odd-Even at Position 0.5), saved before the device was removed.
const uint8_t kOldWavetablePatch[] = {
	73,67,66,49,1,0,4,0,0,0,234,2,0,0,123,34,102,111,114,109,97,116,34,58,
	34,102,101,97,116,104,101,114,115,46,114,97,99,107,34,44,34,109,97,106,111,114,34,58,
	49,44,34,99,104,97,105,110,115,34,58,91,91,123,34,116,97,103,34,58,34,119,97,118,
	101,116,97,98,108,34,44,34,105,100,34,58,49,44,34,115,99,104,101,109,97,34,58,49,
	44,34,118,105,101,119,34,58,48,44,34,118,97,108,117,101,115,34,58,123,34,119,116,95,
	101,110,97,98,108,101,100,34,58,34,79,110,34,44,34,119,116,95,108,101,118,101,108,34,
	58,49,44,34,119,116,95,112,105,116,99,104,95,111,99,116,34,58,48,44,34,119,116,95,
	112,105,116,99,104,95,115,101,109,105,34,58,48,44,34,119,116,95,99,111,97,114,115,101,
	34,58,48,44,34,119,116,95,102,105,110,101,34,58,48,44,34,119,116,95,116,97,98,108,
	101,34,58,34,79,100,100,45,69,118,101,110,34,44,34,119,116,95,112,111,115,105,116,105,
	111,110,34,58,48,46,53,44,34,119,116,95,112,111,108,121,34,58,34,79,110,34,44,34,
	119,116,95,119,97,114,112,49,95,116,121,112,101,34,58,34,79,102,102,34,44,34,119,116,
	95,119,97,114,112,49,95,97,109,111,117,110,116,34,58,48,46,53,44,34,119,116,95,119,
	97,114,112,49,95,105,110,34,58,34,78,111,114,109,97,108,34,44,34,119,116,95,119,97,
	114,112,49,95,118,97,114,34,58,48,44,34,119,116,95,119,97,114,112,50,95,116,121,112,
	101,34,58,34,79,102,102,34,44,34,119,116,95,119,97,114,112,50,95,97,109,111,117,110,
	116,34,58,48,44,34,119,116,95,119,97,114,112,50,95,105,110,34,58,34,78,111,114,109,
	97,108,34,44,34,119,116,95,119,97,114,112,50,95,118,97,114,34,58,48,44,34,119,116,
	95,114,101,109,111,118,101,95,102,117,110,100,34,58,34,79,102,102,34,44,34,119,116,95,
	102,114,97,109,101,95,110,111,114,109,34,58,34,79,110,34,44,34,119,116,95,114,97,116,
	105,111,95,110,117,109,34,58,49,44,34,119,116,95,114,97,116,105,111,95,100,101,110,34,
	58,49,44,34,119,116,95,115,116,97,99,107,95,99,111,117,110,116,34,58,49,44,34,119,
	116,95,115,116,97,99,107,95,100,101,116,117,110,101,34,58,49,48,44,34,119,116,95,115,
	116,97,99,107,95,115,112,114,101,97,100,34,58,48,125,44,34,98,111,100,121,34,58,110,
	117,108,108,125,93,93,44,34,114,111,117,116,101,115,34,58,91,93,44,34,109,97,99,114,
	111,115,34,58,91,48,44,48,44,48,44,48,44,48,44,48,44,48,44,48,93,44,34,98,
	105,112,111,108,97,114,34,58,91,48,44,48,44,48,44,48,44,48,44,48,44,48,44,48,
	93,44,34,109,97,99,114,111,84,121,112,101,115,34,58,91,48,44,48,44,48,44,48,44,
	48,44,48,44,48,44,48,93,44,34,109,97,99,114,111,78,97,109,101,115,34,58,91,34,
	34,44,34,34,44,34,34,44,34,34,44,34,34,44,34,34,44,34,34,44,34,34,93,44,
	34,99,97,110,118,97,115,34,58,123,34,101,120,116,101,110,116,34,58,48,44,34,99,111,
	108,108,97,112,115,101,100,34,58,102,97,108,115,101,125,125,1,0,225,0,0,0,123,34,
	102,111,114,109,97,116,34,58,34,102,101,97,116,104,101,114,115,46,114,97,99,107,34,44,
	34,109,97,106,111,114,34,58,49,44,34,99,104,97,105,110,115,34,58,91,93,44,34,114,
	111,117,116,101,115,34,58,91,93,44,34,109,97,99,114,111,115,34,58,91,48,44,48,44,
	48,44,48,44,48,44,48,44,48,44,48,93,44,34,98,105,112,111,108,97,114,34,58,91,
	48,44,48,44,48,44,48,44,48,44,48,44,48,44,48,93,44,34,109,97,99,114,111,84,
	121,112,101,115,34,58,91,48,44,48,44,48,44,48,44,48,44,48,44,48,44,48,93,44,
	34,109,97,99,114,111,78,97,109,101,115,34,58,91,34,34,44,34,34,44,34,34,44,34,
	34,44,34,34,44,34,34,44,34,34,44,34,34,93,44,34,99,97,110,118,97,115,34,58,
	123,34,101,120,116,101,110,116,34,58,48,44,34,99,111,108,108,97,112,115,101,100,34,58,
	102,97,108,115,101,125,125,2,0,225,0,0,0,123,34,102,111,114,109,97,116,34,58,34,
	102,101,97,116,104,101,114,115,46,114,97,99,107,34,44,34,109,97,106,111,114,34,58,49,
	44,34,99,104,97,105,110,115,34,58,91,93,44,34,114,111,117,116,101,115,34,58,91,93,
	44,34,109,97,99,114,111,115,34,58,91,48,44,48,44,48,44,48,44,48,44,48,44,48,
	44,48,93,44,34,98,105,112,111,108,97,114,34,58,91,48,44,48,44,48,44,48,44,48,
	44,48,44,48,44,48,93,44,34,109,97,99,114,111,84,121,112,101,115,34,58,91,48,44,
	48,44,48,44,48,44,48,44,48,44,48,44,48,93,44,34,109,97,99,114,111,78,97,109,
	101,115,34,58,91,34,34,44,34,34,44,34,34,44,34,34,44,34,34,44,34,34,44,34,
	34,44,34,34,93,44,34,99,97,110,118,97,115,34,58,123,34,101,120,116,101,110,116,34,
	58,48,44,34,99,111,108,108,97,112,115,101,100,34,58,102,97,108,115,101,125,125,3,0,
	225,0,0,0,123,34,102,111,114,109,97,116,34,58,34,102,101,97,116,104,101,114,115,46,
	114,97,99,107,34,44,34,109,97,106,111,114,34,58,49,44,34,99,104,97,105,110,115,34,
	58,91,93,44,34,114,111,117,116,101,115,34,58,91,93,44,34,109,97,99,114,111,115,34,
	58,91,48,44,48,44,48,44,48,44,48,44,48,44,48,44,48,93,44,34,98,105,112,111,
	108,97,114,34,58,91,48,44,48,44,48,44,48,44,48,44,48,44,48,44,48,93,44,34,
	109,97,99,114,111,84,121,112,101,115,34,58,91,48,44,48,44,48,44,48,44,48,44,48,
	44,48,44,48,93,44,34,109,97,99,114,111,78,97,109,101,115,34,58,91,34,34,44,34,
	34,44,34,34,44,34,34,44,34,34,44,34,34,44,34,34,44,34,34,93,44,34,99,97,
	110,118,97,115,34,58,123,34,101,120,116,101,110,116,34,58,48,44,34,99,111,108,108,97,
	112,115,101,100,34,58,102,97,108,115,101,125,125,
};

TEST_CASE("wavetable kind: a patch that holds the removed Wavetable device loads without error, the unknown device is reported and left out, and the lane is silent") {
	std::vector<uint8_t> old(std::begin(kOldWavetablePatch), std::end(kOldWavetablePatch));
	REQUIRE(old.size() == 1453);
	REQUIRE(std::string(reinterpret_cast<const char*>(old.data() + 14), 9) == "{\"format\"");
	CHECK(std::string(reinterpret_cast<const char*>(old.data()), old.size()).find("\"tag\":\"wavetabl") != std::string::npos);
	Holder h;
	const bool took = h.load(old);
	(void)took; // a body with a device this build cannot run is taken with the device left out (or refused whole): either way nothing is built from it
	// the device's place may be kept (its bytes carried), but nothing runs there: no descriptor, so no sound-maker, and the holder sounds nothing
	rack::RackEngine& engine = fr::laneOf(h.storage, 0)->engine();
	const size_t at = engine.deviceAtPosition(0);
	if (at != rack::RackEngine::kNoSlot) {
		CHECK(engine.slotAtLane(at).desc.load(std::memory_order_acquire) == nullptr);
	}
	fr::kAudioOps.resetVoice(h.storage, 0);
	std::vector<float> l(512, 0.0f), r(512, 0.0f);
	dev::NoteContext note;
	note.pitchSemitones = 57.0f;
	note.gate = true;
	fr::kAudioOps.beginPerVoiceBlock(h.storage);
	fr::kAudioOps.processVoice(h.storage, 0, l.data(), r.data(), 512, note);
	for (float v : l) {
		CHECK(v == 0.0f);
	}
	// NOT VACUOUS: the same holder, the same call, with an Oscillator of kind Wavetable in lane A, sounds
	Holder live;
	const fs::Row row = fs::rowOf(oscillatorOf(Cfg {}));
	(void)live.seat(fs::kTraits.tag, row.data(), row.size());
	fr::kAudioOps.resetVoice(live.storage, 0);
	std::vector<float> l2(512, 0.0f), r2(512, 0.0f);
	fr::kAudioOps.beginPerVoiceBlock(live.storage);
	fr::kAudioOps.processVoice(live.storage, 0, l2.data(), r2.data(), 512, note);
	double top = 0.0;
	for (float v : l2) {
		top = std::max(top, static_cast<double>(std::fabs(v)));
	}
	CHECK(top > 0.01);
}

TEST_CASE("wavetable kind: the removed device inside an FM rack body is kept in its place and its note is latched in the lane's bridge, with the text a top-level unknown device gets (and no FM surface takes it)") {
	std::vector<uint8_t> old(std::begin(kOldWavetablePatch), std::end(kOldWavetablePatch));
	Holder h;
	(void)h.load(old);
	// THE LANE HOLDS THE DEVICE IN ITS PLACE (its bytes carried), with nothing running there.
	rack::RackBridge* lane = fr::laneOf(h.storage, 0)->bridge();
	REQUIRE(lane != nullptr);
	CHECK(lane->chainLength() == 1);
	// THE NOTE IS FILED: `RackBridge::loadPatch` latches its report in the bridge that loaded (`noteLoadReport`), which is the nested lane's own; a chain's expanded panel takes it when it opens (`ChainExpanded`).
	size_t unknown = 0;
	std::string nested;
	for (size_t i = 0; i < 4; ++i) {
		const rack::LoadReport report = fr::laneOf(h.storage, i)->bridge()->takeLoadReport();
		unknown += report.countOf(rack::LoadReport::Kind::DeviceUnknown);
		if (report.countOf(rack::LoadReport::Kind::DeviceUnknown) != 0) {
			nested = rack::loadReportLine(report, "");
		}
	}
	CHECK(unknown == 1);
	// THE CONTRAST: the same device as a TOP-LEVEL device is reported with the same words, which the plugin's editor says on load.
	rack::RackPatch patch;
	patch.present = true;
	rack::RackPatch::Device d;
	d.chain = 0;
	const char* tag = "wavetabl"; // the removed device's tag as the fixture spells it (the tag field holds eight characters)
	std::memcpy(d.tag.data(), tag, std::strlen(tag));
	d.instanceId = 9;
	patch.device.push_back(d);
	rack::RackEngine engine { rack::kRackAxes, hostCatalogue() };
	rack::RackBridge top { engine };
	engine.prepare(48000.0, 4096);
	top.prepare(48000.0, 4096);
	const rack::LoadReport report = top.loadPatch(patch);
	REQUIRE(report.countOf(rack::LoadReport::Kind::DeviceUnknown) == 1);
	CHECK(rack::loadReportLine(report, "") == "Loaded with changes: 'wavetabl' is not a device this build has (kept in its place)");
	CHECK(nested == rack::loadReportLine(report, ""));
}

TEST_CASE("wavetable kind: the removed device in lane A of an FM rack body is one note, \"Lane A: \" before the line a top-level load gives, taken once, and a clean body has none") {
	std::vector<uint8_t> old(std::begin(kOldWavetablePatch), std::end(kOldWavetablePatch));
	Holder h;
	REQUIRE(h.load(old));
	const std::vector<std::string> notes = fr::takeLoadNotes(h.storage);
	REQUIRE(notes.size() == 1);
	// THE LANE'S LETTER FIRST, then the report's own line, whose "Loaded with changes: " belongs to it (the top-level report composes it the same way).
	CHECK(notes[0] == "Lane A: Loaded with changes: 'wavetabl' is not a device this build has (kept in its place)");
	CHECK(fr::takeLoadNotes(h.storage).empty()); // taken once
	// A CLEAN BODY: a holder with an Oscillator in lane A, saved and loaded into a fresh one, notes nothing.
	Holder live;
	const fs::Row row = fs::rowOf(oscillatorOf(Cfg {}));
	(void)live.seat(fs::kTraits.tag, row.data(), row.size());
	std::vector<uint8_t> clean;
	REQUIRE(live.save(&clean));
	Holder again;
	REQUIRE(again.load(clean));
	CHECK(fr::takeLoadNotes(again.storage).empty());
	// A NEW LOAD REPLACES WHAT WAS NOT TAKEN: the fixture twice, one note.
	Holder twice;
	REQUIRE(twice.load(old));
	REQUIRE(twice.load(old));
	CHECK(fr::takeLoadNotes(twice.storage).size() == 1);
}

// THE LARGEST REAL BODY FITS THE CAP: the restated cap above repeats the expression, so it cannot see a wrong header constant or a wrong layout;
// this builds the largest body the two halves allow (a table of every frame, a sample pointer at the Sampler's longest path) and saves it.
#include "fx/sampler/sample_holder.h"

TEST_CASE("wavetable kind: an Oscillator holding the largest table and a sample pointer at the longest path saves a body within its cap, and it loads back to the same table and pointer") {
	Holder h;
	const fs::Row row = fs::rowOf(oscillatorOf(Cfg {}));
	(void)h.seat(fs::kTraits.tag, row.data(), row.size());
	void* storage = h.deviceStorage();
	// THE LARGEST TABLE: every frame the import takes.
	std::vector<float> frames(static_cast<size_t>(wtd::kUserMaxFrames) * 2048);
	for (size_t i = 0; i < frames.size(); ++i) {
		frames[i] = static_cast<float>(std::sin(static_cast<double>(i) * 0.0123));
	}
	REQUIRE(wtd::importFrames(storage, frames.data(), wtd::kUserMaxFrames, "the largest table").ok);
	const auto bytesOf = [](const dev::BodyOps& ops, const void* s) {
		std::vector<uint8_t> out;
		const dev::ByteSink sink { &out, [](void* ctx, const uint8_t* data, size_t n) {
			                          auto* v = static_cast<std::vector<uint8_t>*>(ctx);
			                          v->insert(v->end(), data, data + n);
		                          } };
		REQUIRE(ops.saveState(s, sink));
		return out;
	};
	const std::vector<uint8_t> table = bytesOf(wtd::kBodyOps, storage);
	REQUIRE(table.size() == wtd::kMaxBodyBytes); // not vacuous: the table half is at its own cap
	// THE LONGEST POINTER: an absolute path of the Sampler's longest, taken by the body road (no such file: silent, the pointer kept).
	feathers::fx::sampler::SamplePointer longest;
	longest.relative = false;
	longest.path = "/" + std::string(feathers::fx::sampler::kMaxPathBytes - 1, 'a');
	longest.bytes = 12345;
	longest.hash = 678;
	const std::vector<uint8_t> pointer = feathers::fx::sampler::encodePointer(true, longest);
	REQUIRE(pointer.size() == feathers::fx::sampler::kMaxBodyBytes); // the pointer half at its own cap
	std::vector<uint8_t> composed { 'F', 'O', 'S', '1' };
	const auto put32 = [&](size_t v) {
		for (int i = 0; i < 4; ++i) {
			composed.push_back(static_cast<uint8_t>(v >> (8 * i)));
		}
	};
	put32(table.size());
	composed.insert(composed.end(), table.begin(), table.end());
	put32(pointer.size());
	composed.insert(composed.end(), pointer.begin(), pointer.end());
	REQUIRE(fs::kDescriptor.body->loadState(storage, composed.data(), composed.size()));
	// SAVED THROUGH THE OSCILLATOR'S OWN ROAD: within the cap the descriptor declares, and the bytes it was given.
	const std::vector<uint8_t> saved = bytesOf(*fs::kDescriptor.body, storage);
	CAPTURE(saved.size());
	CHECK(saved.size() <= fs::kDescriptor.body->maxBodyBytes);
	CHECK(saved == composed);
	// INTO A FRESH ONE: the same table (its frames) and the same pointer (saved again to the byte).
	Holder fresh;
	(void)fresh.seat(fs::kTraits.tag, row.data(), row.size());
	REQUIRE(fs::kDescriptor.body->loadState(fresh.deviceStorage(), saved.data(), saved.size()));
	CHECK(bytesOf(wtd::kBodyOps, fresh.deviceStorage()) == table);
	CHECK(bytesOf(*fs::kDescriptor.body, fresh.deviceStorage()) == saved);
	CHECK(fs::sampleName(fresh.deviceStorage()) == feathers::fx::sampler::displayName(longest.path));
}
