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

// FM RACK: the holder of four slot chains. Every case restates the expected samples with a reference `fmx::Voice` (one slot of it per FM Source, written out here from the row's values) and asserts them by
// value, bit for bit: the host's voices run through the lanes on the holder's one instance, a lane's sum is added to the voice, and the four lanes are saved in one body.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "dsp/fm_voice.h"
#include "fx/fmrack/fm_rack_types.h"
#include "fx/eq/eq_types.h"
#include "fx/filter/filter_types.h"
#include "fx/delay/delay_types.h"
#include "fx/harm/harm_types.h"
#include "fx/fmsource/fm_source_types.h"
#include "fx/busutil/busutil_types.h"
#include "fx/plugin/plugin_types.h"
#include "rack/inner_chain.h"
#include "rack/rack_bridge.h"
#include "rack/scene_table.h"
#include "device/route_resolve.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <new>
#include <tuple>
#include <vector>

namespace {

namespace fr = feathers::fx::fmrack;
namespace fs = feathers::fx::fmsource;
namespace fmx = feathers::fmx;
using feathers::DeviceInstanceId;
using feathers::kNoInstance;

constexpr double kRate = 48000.0;
constexpr int kTotal = 1024;

const feathers::device::Descriptor* findFmSource(void*, const char* tag) {
	if (feathers::device::sameTag(tag, feathers::fx::plugin::kTraits.tag)) {
		return &feathers::fx::plugin::kDescriptor; // the hosted Plugin, which is never per sound
	}
	if (feathers::device::sameTag(tag, feathers::fx::busutil::kTraits.tag)) {
		return &feathers::fx::busutil::kDescriptor; // a device with windowed controls, for the scene cases
	}
	return feathers::device::sameTag(tag, fs::kTraits.tag) ? &fs::kDescriptor : nullptr;
}
const feathers::device::Catalogue kCatalogue { nullptr, &findFmSource };

/// THE HOLDER, built through its ops as the rack builds one, with its voices told and its chains adopting the catalogue.
struct Holder {
	void* storage = nullptr;
	explicit Holder(size_t voices = 4) {
		const feathers::device::AudioOps& ops = fr::kAudioOps;
		storage = ::operator new(ops.stateBytes, std::align_val_t(ops.stateAlign));
		ops.construct(storage);
		fr::kContainerOps.adopt(storage, kCatalogue);
		fr::kContainerOps.setVoices(storage, voices);
		ops.prepare(storage, kRate, 256);
		setMaster(1.0f, true);
	}
	~Holder() {
		fr::kAudioOps.destruct(storage);
		::operator delete(storage, std::align_val_t(fr::kAudioOps.stateAlign));
	}
	Holder(const Holder&) = delete;
	Holder& operator=(const Holder&) = delete;
	void setMaster(float master, bool enabled) {
		fr::Settings s;
		s.enabled = enabled;
		s.master = master;
		set(s);
	}
	void set(const fr::Settings& s) {
		const fr::Row row = fr::rowOf(s);
		fr::kAudioOps.setFields(storage, row.data(), row.size());
	}
	/// AN FM SOURCE IN LANE `lane`, with `s` as its row.
	DeviceInstanceId seat(size_t lane, const fs::Settings& s) {
		feathers::rack::RackBridge* b = fr::laneOf(storage, lane)->bridge();
		REQUIRE(b != nullptr);
		const DeviceInstanceId id = b->addDevice(fs::kTraits.tag);
		REQUIRE(id != kNoInstance);
		const fs::Row row = fs::rowOf(s);
		for (size_t i = 0; i < row.size(); ++i) {
			b->setField(id, i, row[i]);
		}
		b->drain();
		return id;
	}
	/// ONE VOICE'S BLOCKS: its note-on first (the host's per-voice reset), then `total` samples in calls of `cut`.
	std::vector<float> play(size_t voice, float pitch, int total, int cut, bool startNote = true, std::vector<float>* right = nullptr) {
		if (startNote) {
			fr::kAudioOps.resetVoice(storage, voice);
		}
		std::vector<float> l(static_cast<size_t>(total), 0.0f), r(static_cast<size_t>(total), 0.0f);
		feathers::device::NoteContext note;
		note.pitchSemitones = pitch;
		note.gate = true;
		for (int at = 0; at < total; at += cut) {
			const int n = std::min(cut, total - at);
			fr::kAudioOps.beginPerVoiceBlock(storage);
			fr::kAudioOps.processVoice(storage, voice, l.data() + at, r.data() + at, n, note);
		}
		if (right != nullptr) {
			*right = r;
		}
		return l;
	}
};

double hzOf(float pitch) { return 440.0 * std::exp2((static_cast<double>(pitch) - 69.0) / 12.0); }

/// THE REFERENCE FOR ONE SLOT: the voice with slot A as the row says, the others Off.
std::vector<float> reference(const fs::Settings& s, float pitch, size_t voice) {
	fmx::Controls c;
	for (fmx::SlotControls& slot : c.slot) {
		slot.kind = fmx::Kind::Off;
		slot.level = 0.0f;
	}
	fmx::SlotControls& a = c.slot[0];
	a.kind = s.kind == 1 ? fmx::Kind::Noise : s.kind == 2 ? fmx::Kind::Sub : fmx::Kind::Basic;
	a.shapes = { s.sine, s.triangle, s.saw, s.square };
	a.coarseSemitones = s.coarse;
	a.fineCents = s.fine;
	a.level = s.level;
	a.phaseTurns = s.phase;
	a.color = s.color;
	a.octave = -s.octave;
	c.master = 1.0f;
	c.width = 0.0f;
	fmx::Voice v;
	v.setSampleRate(kRate);
	v.reset();
	v.setControls(c);
	v.noteOn(hzOf(pitch), fs::noiseSeedFor(voice, pitch));
	std::vector<float> out(kTotal);
	for (int at = 0; at < kTotal; at += fmx::kMaxHost) {
		v.renderMono(out.data() + at, fmx::kMaxHost);
	}
	return out;
}

/// THE FOUR SLOTS AS ONE VOICE, the oracle for the joint render: `slots[i]` is lane i's row (none = Off), the routes, master, width and snap as the holder is told them.
struct Joint {
	std::array<const fs::Settings*, 4> slot {};
	fr::Settings holder {};
	/// THE ROUTES AS THE VOICE TAKES THEM, restated here as the oracle's own table: [pair][0 PM (the voice's FM index), 1 AM, 2 ring]; pair p is (receiver, source) = (kPairTo[p], kPairFrom[p]). The holder is told them as WARPS (`routed`).
	std::array<std::array<float, 3>, 6> route {};
};
inline constexpr size_t kPairTo[6] = { 0, 0, 0, 1, 1, 2 };
inline constexpr size_t kPairFrom[6] = { 1, 2, 3, 2, 3, 3 };

/// LANE `lane`'s ROW WITH THE JOINT'S ROUTES INTO IT AS WARP SLOTS (a type per kind of route, the source's letter, the amount as a fraction of the type's full scale): what a user sets instead of a route.
fs::Settings routed(const Joint& j, size_t lane) {
	fs::Settings s = *j.slot[lane];
	size_t n = 0;
	for (size_t p = 0; p < 6; ++p) {
		if (kPairTo[p] != lane) {
			continue;
		}
		for (int k = 0; k < 3; ++k) {
			if (j.route[p][static_cast<size_t>(k)] == 0.0f) {
				continue;
			}
			REQUIRE(n < fs::kWarpSlots);
			const int type = k + 1; // PM, AM, RM
			s.warp[n] = { type, j.route[p][static_cast<size_t>(k)] / fs::kWarpTypes[type].fullScale, fs::kWarpSourceLaneA + static_cast<int>(kPairFrom[p]) };
			++n;
		}
	}
	return s;
}

std::pair<std::vector<float>, std::vector<float>> referenceJoint(const Joint& j, float pitch, size_t voice) {
	fmx::Controls c;
	for (size_t i = 0; i < 4; ++i) {
		fmx::SlotControls& slot = c.slot[i];
		slot.kind = fmx::Kind::Off;
		slot.level = 0.0f;
		if (j.slot[i] != nullptr) {
			const fs::Settings& s = *j.slot[i];
			slot.kind = s.kind == 1 ? fmx::Kind::Noise : s.kind == 2 ? fmx::Kind::Sub : fmx::Kind::Basic;
			slot.shapes = { s.sine, s.triangle, s.saw, s.square };
			slot.coarseSemitones = s.coarse;
			slot.fineCents = s.fine;
			slot.level = s.level;
			slot.phaseTurns = s.phase;
			slot.color = s.color;
			slot.octave = -s.octave;
		}
	}
	// THE ROUTES, restated: pair p is (receiver, source); the voice's order is A<-B, A<-C, A<-D, B<-C, B<-D, C<-D.
	const int cell[6] = { 0, 1, 2, 3, 4, 5 };
	for (size_t p = 0; p < 6; ++p) {
		c.route[static_cast<size_t>(cell[p])] = { j.route[p][0], j.route[p][1], j.route[p][2] };
	}
	c.master = j.holder.master;
	c.width = j.holder.width;
	c.snap = j.holder.snap;
	fmx::Voice v;
	v.setSampleRate(kRate);
	v.reset();
	v.setControls(c);
	v.noteOn(hzOf(pitch), fs::noiseSeedFor(voice, pitch));
	std::vector<float> l(kTotal), r(kTotal);
	for (int at = 0; at < kTotal; at += fmx::kMaxHost) {
		if (j.holder.width > 0.0f) {
			v.renderStereo(l.data() + at, r.data() + at, fmx::kMaxHost);
		}
		else {
			v.renderMono(l.data() + at, fmx::kMaxHost);
		}
	}
	if (j.holder.width <= 0.0f) {
		r = l;
	}
	return { l, r };
}

fs::Settings sawMix() {
	fs::Settings s;
	s.sine = 0.4f;
	s.saw = 0.8f;
	s.coarse = 7.0f;
	s.level = 0.7f;
	return s;
}

fs::Settings sub() {
	fs::Settings s;
	s.kind = 2;
	s.octave = 1;
	s.level = 0.9f;
	return s;
}

bool same(const std::vector<float>& a, const std::vector<float>& b) { return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0; }

} // namespace

// SCENES' PER-SOUND EDITING IS SWITCHED OFF IN THE PRODUCT (`rack/scene_table.h`); the cases in this file that test the dormant code run with the switch on, and the cases
// that say what the product does with it off (an ordinary base edit, no offset, a saved member ignored) turn it off for their own length.
static const feathers::rack::ScenesOnForTest kScenesOnForThisBinary { true };

TEST_CASE("fm rack: a device in lane A sounds per voice, as the voice's slot bit for bit, at any block cut") {
	const std::vector<float> want = reference(sawMix(), 57.0f, 0);
	for (const int cut : { 1, 7, 64, 100, 256, 1024 }) {
		CAPTURE(cut);
		Holder h;
		h.seat(0, sawMix());
		std::vector<float> right;
		const std::vector<float> got = h.play(0, 57.0f, kTotal, cut, true, &right);
		CHECK(same(got, want));
		CHECK(same(right, want));
	}
}

TEST_CASE("fm rack: the lanes are one voice: two slots with no routes sound as the voice's two slots, and Master scales the whole") {
	const fs::Settings a = sawMix();
	const fs::Settings d = sub();
	for (const float master : { 1.0f, 0.5f }) {
		CAPTURE(master);
		Joint j;
		j.slot = { &a, nullptr, nullptr, &d };
		j.holder.master = master;
		const auto want = referenceJoint(j, 60.0f, 2).first;
		REQUIRE(*std::max_element(want.begin(), want.end()) > 0.05f);
		Holder h;
		h.setMaster(master, true);
		h.seat(0, a);
		h.seat(3, d);
		CHECK(same(h.play(2, 60.0f, kTotal, 64), want));
	}
}

TEST_CASE("fm rack: a route from a later lane reaches an earlier one, as the voice's FM, AM and ring, at any block cut, bit for bit") {
	const fs::Settings carrier = sawMix();
	fs::Settings modulator;
	modulator.coarse = 12.0f; // an octave up: whole-ratio FM
	modulator.level = 0.0f;   // silent in the mix, heard only through the route
	const fs::Settings noise = [] {
		fs::Settings s;
		s.kind = 1;
		s.level = 0.0f;
		s.color = 0.7f;
		return s;
	}();
	struct Case {
		const char* what;
		size_t pair;
		size_t kind;
		float amount;
		const fs::Settings* from;
	};
	// pair 0 = A from B; 1 = A from C; 3 = B from C ... the routes' own order.
	const std::array<Case, 4> cases { { { "FM from B into A", 0, 0, 0.6f, &modulator },
	                                    { "AM from B into A", 0, 1, 0.8f, &modulator },
	                                    { "ring from B into A", 0, 2, 1.0f, &modulator },
	                                    { "FM from a noise slot C into A", 1, 0, 0.3f, &noise } } };
	for (const Case& c : cases) {
		CAPTURE(c.what);
		Joint j;
		const size_t from = kPairFrom[c.pair];
		j.slot[0] = &carrier;
		j.slot[from] = c.from;
		j.route[c.pair][c.kind] = c.amount;
		const auto want = referenceJoint(j, 57.0f, 1);
		// NON-VACUOUS: the routed render is not the same slots with the route at zero.
		Joint plain = j;
		plain.route[c.pair][c.kind] = 0.0f;
		CHECK(!same(want.first, referenceJoint(plain, 57.0f, 1).first));
		for (const int cut : { 1, 7, 64, 100, 1024 }) {
			CAPTURE(cut);
			Holder h;
			h.set(j.holder);
			h.seat(0, routed(j, 0));
			h.seat(from, routed(j, from));
			CHECK(same(h.play(1, 57.0f, kTotal, cut), want.first));
		}
	}
}

TEST_CASE("fm rack: a chain of routes (D into C into B into A), Width, Snap and a lane with no device, all as the voice") {
	fs::Settings a = sawMix();
	fs::Settings b;
	b.coarse = 12.0f;
	b.level = 0.5f;
	fs::Settings c;
	c.coarse = 7.0f;
	c.fine = 9.0f;
	c.level = 0.0f;
	fs::Settings d;
	d.coarse = 19.0f;
	d.level = 0.0f;
	Joint j;
	j.slot = { &a, &b, &c, &d };
	j.route[0][0] = 0.5f; // A from B, FM
	j.route[3][0] = 0.4f; // B from C, FM
	j.route[5][0] = 0.3f; // C from D, FM
	j.route[1][1] = 0.5f; // A from C, AM
	j.holder.snap = true;
	j.holder.master = 0.8f;
	const auto mono = referenceJoint(j, 55.0f, 0);
	Holder h;
	h.set(j.holder);
	h.seat(0, routed(j, 0));
	h.seat(1, routed(j, 1));
	h.seat(2, routed(j, 2));
	h.seat(3, routed(j, 3));
	CHECK(same(h.play(0, 55.0f, kTotal, 100), mono.first));
	// WIDTH: the right ear's modulation turned over, so the ears differ, and each is the voice's.
	j.holder.width = 0.8f;
	const auto wide = referenceJoint(j, 55.0f, 0);
	REQUIRE(!same(wide.first, wide.second));
	Holder hw;
	hw.set(j.holder);
	hw.seat(0, routed(j, 0));
	hw.seat(1, routed(j, 1));
	hw.seat(2, routed(j, 2));
	hw.seat(3, routed(j, 3));
	std::vector<float> right;
	const std::vector<float> left = hw.play(0, 55.0f, kTotal, 64, true, &right);
	CHECK(same(left, wide.first));
	CHECK(same(right, wide.second));
	// A LANE WITH NO DEVICE IS OFF: a route from it reaches nothing.
	Joint missing = j;
	missing.holder.width = 0.0f;
	missing.slot[1] = nullptr;
	Holder hm;
	hm.set(missing.holder);
	hm.seat(0, routed(missing, 0));
	hm.seat(2, routed(missing, 2));
	hm.seat(3, routed(missing, 3));
	CHECK(same(hm.play(0, 55.0f, kTotal, 64), referenceJoint(missing, 55.0f, 0).first));
}

TEST_CASE("fm rack: empty lanes cost and add nothing; a disabled holder adds nothing; voices are independent and a new note starts from its own phase") {
	Holder none;
	CHECK(!fr::kAudioOps.beginPerVoiceBlock(none.storage));
	const std::vector<float> silent = none.play(0, 60.0f, 256, 64);
	CHECK(std::all_of(silent.begin(), silent.end(), [](float v) { return v == 0.0f; }));
	Holder off;
	off.seat(0, sawMix());
	off.setMaster(1.0f, false);
	const std::vector<float> muted = off.play(0, 60.0f, 256, 64);
	CHECK(std::all_of(muted.begin(), muted.end(), [](float v) { return v == 0.0f; }));
	// TWO VOICES AT TWO PITCHES, interleaved block by block, each its own reference.
	Holder h;
	h.seat(0, sawMix());
	const std::vector<float> w0 = reference(sawMix(), 50.0f, 0);
	const std::vector<float> w1 = reference(sawMix(), 62.0f, 1);
	fr::kAudioOps.resetVoice(h.storage, 0);
	fr::kAudioOps.resetVoice(h.storage, 1);
	std::vector<float> g0(kTotal, 0.0f), g1(kTotal, 0.0f), r0(kTotal, 0.0f), r1(kTotal, 0.0f);
	feathers::device::NoteContext n0;
	n0.pitchSemitones = 50.0f;
	n0.gate = true;
	feathers::device::NoteContext n1 = n0;
	n1.pitchSemitones = 62.0f;
	for (int at = 0; at < kTotal; at += 64) {
		fr::kAudioOps.beginPerVoiceBlock(h.storage);
		fr::kAudioOps.processVoice(h.storage, 0, g0.data() + at, r0.data() + at, 64, n0);
		fr::kAudioOps.processVoice(h.storage, 1, g1.data() + at, r1.data() + at, 64, n1);
	}
	CHECK(same(g0, w0));
	CHECK(same(g1, w1));
	// A SECOND NOTE ON VOICE 0 (the host's reset) plays the first note's samples again.
	CHECK(same(h.play(0, 50.0f, kTotal, 64), w0));
}

TEST_CASE("fm rack: the four lanes' device ids are one counter's, and the body of four lanes round-trips into a fresh holder that plays the same") {
	Holder h;
	const DeviceInstanceId a = h.seat(0, sawMix());
	const DeviceInstanceId b = h.seat(1, sub());
	const DeviceInstanceId d = h.seat(3, sawMix());
	CHECK(a != b);
	CHECK(b != d);
	CHECK(a != d);
	std::vector<uint8_t> body;
	feathers::device::ByteSink sink { &body, [](void* ctx, const uint8_t* data, size_t bytes) { static_cast<std::vector<uint8_t>*>(ctx)->insert(static_cast<std::vector<uint8_t>*>(ctx)->end(), data, data + bytes); } };
	REQUIRE(fr::kContainerOps.saveState(h.storage, sink));
	REQUIRE(!body.empty());
	Holder fresh;
	REQUIRE(fr::kContainerOps.loadState(fresh.storage, body.data(), body.size()));
	for (size_t lane = 0; lane < 4; ++lane) {
		fr::laneOf(fresh.storage, lane)->bridge()->drain();
	}
	CHECK(same(fresh.play(1, 55.0f, kTotal, 64), h.play(1, 55.0f, kTotal, 64)));
	// A BODY CUT SHORT IS REFUSED, and leaves the holder as it was.
	Holder other;
	CHECK(!fr::kContainerOps.loadState(other.storage, body.data(), body.size() / 2));
	const std::vector<float> still = other.play(0, 55.0f, 256, 64);
	CHECK(std::all_of(still.begin(), still.end(), [](float v) { return v == 0.0f; }));
}

namespace {

/// A POLY GAIN, the simplest device to run after a source: y = x * gain, per voice (control 0 is its Poly switch).
struct Gain {
	float gain = 1.0f;
};
Gain& gainAt(void* s) { return *static_cast<Gain*>(s); }
constexpr std::array<feathers::device::ParamDesc, 2> kGainParams { {
    { "poly", "Poly", 0.0, 1.0, 1.0, true, feathers::device::Unit::Number, {}, /*modulatable=*/true },
    { "gain", "Gain", 0.0, 8.0, 1.0, false, feathers::device::Unit::Number, {} },
} };
constexpr feathers::device::AudioOps kGainOps {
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
const feathers::device::Descriptor kGainDesc {
	.traits = { .tag = "gainP", .name = "Gain P", .hasCard = false, .hasExpanded = false, .perVoiceControl = 0 },
	.params = kGainParams,
	.outputs = {},
	.audio = &kGainOps,
};
const feathers::device::Descriptor* findBoth(void*, const char* tag) {
	if (feathers::device::sameTag(tag, fs::kTraits.tag)) {
		return &fs::kDescriptor;
	}
	return feathers::device::sameTag(tag, kGainDesc.traits.tag) ? &kGainDesc : nullptr;
}
const feathers::device::Catalogue kBoth { nullptr, &findBoth };

/// A HOLDER WHOSE LANES CAN HOLD A GAIN TOO.
struct HolderWithGain : Holder {
	explicit HolderWithGain(size_t voices = 4) : Holder(voices) { fr::kContainerOps.adopt(storage, kBoth); }
	DeviceInstanceId gain(size_t lane, float g) {
		feathers::rack::RackBridge* b = fr::laneOf(storage, lane)->bridge();
		const DeviceInstanceId id = b->addDevice(kGainDesc.traits.tag);
		REQUIRE(id != kNoInstance);
		b->setField(id, 0, 1.0f);
		b->setField(id, 1, g);
		b->drain();
		return id;
	}
};

} // namespace

TEST_CASE("fm rack: a device after a source processes THAT SLOT alone, before it is summed; at unity it is transparent, and the result does not depend on the block cut") {
	const fs::Settings a = sawMix();
	fs::Settings b;
	b.coarse = 12.0f;
	b.level = 0.5f;
	Joint j;
	j.slot = { &a, &b, nullptr, nullptr };
	j.route[0][0] = 0.5f; // A from B, FM
	// THE ORACLE: the voice with A kept apart (so its own decimator), then the gain on that slot alone and the sum.
	const auto oracle = [&](float g) {
		fmx::Controls c;
		fmx::SlotControls& sa = c.slot[0];
		sa.kind = fmx::Kind::Basic;
		sa.shapes = { a.sine, a.triangle, a.saw, a.square };
		sa.coarseSemitones = a.coarse;
		sa.level = a.level;
		fmx::SlotControls& sb = c.slot[1];
		sb.kind = fmx::Kind::Basic;
		sb.shapes = { b.sine, b.triangle, b.saw, b.square };
		sb.coarseSemitones = b.coarse;
		sb.level = b.level;
		c.route[0].fm = 0.5f;
		c.slot[2].kind = fmx::Kind::Off;
		c.slot[3].kind = fmx::Kind::Off;
		c.slot[2].level = 0.0f;
		c.slot[3].level = 0.0f;
		fmx::Voice v;
		v.setSampleRate(kRate);
		v.reset();
		v.setControls(c);
		v.noteOn(hzOf(57.0f), fs::noiseSeedFor(0, 57.0f));
		v.setSplit(0b0001);
		std::vector<float> out(kTotal), mix(kTotal), slotA(kTotal);
		for (int at = 0; at < kTotal; at += fmx::kMaxHost) {
			std::array<float*, 4> o { slotA.data() + at, nullptr, nullptr, nullptr };
			v.renderSplitMono(mix.data() + at, o.data(), fmx::kMaxHost);
		}
		for (int i = 0; i < kTotal; ++i) {
			out[static_cast<size_t>(i)] = mix[static_cast<size_t>(i)] + g * slotA[static_cast<size_t>(i)];
		}
		return out;
	};
	const auto close = [](const std::vector<float>& x, const std::vector<float>& y, float tol) {
		for (size_t i = 0; i < x.size(); ++i) {
			if (std::abs(x[i] - y[i]) > tol) {
				return false;
			}
		}
		return true;
	};
	for (const float g : { 0.5f, 1.0f, 2.0f }) {
		CAPTURE(g);
		const auto want = oracle(g);
		std::vector<float> first;
		for (const int cut : { 1, 7, 64, 100, 1024 }) {
			CAPTURE(cut);
			HolderWithGain h;
			h.set(j.holder);
			h.seat(0, routed(j, 0));
			h.seat(1, routed(j, 1));
			h.gain(0, g);
			const std::vector<float> got = h.play(0, 57.0f, kTotal, cut);
			CHECK(close(got, want, 2.0e-6f));
			if (first.empty()) {
				first = got;
			}
			else {
				CHECK(same(got, first)); // the same samples whatever the cut
			}
		}
	}
	// AT UNITY IT IS THE UNSPLIT VOICE (the decimator is linear), within rounding.
	const auto unsplit = referenceJoint(j, 57.0f, 0).first;
	CHECK(close(oracle(1.0f), unsplit, 2.0e-6f));
	// AND THE GAIN IS NOT VACUOUS: half is not unity.
	CHECK(!close(oracle(0.5f), oracle(1.0f), 1.0e-3f));
}

TEST_CASE("fm rack: slots kept apart under Width are each ear's own, and a source that falls silent leaves the holder exactly silent after the tail") {
	const fs::Settings a = sawMix();
	fs::Settings b;
	b.coarse = 12.0f;
	b.level = 0.5f;
	Joint j;
	j.slot = { &a, &b, nullptr, nullptr };
	j.route[0][0] = 0.5f;
	j.holder.width = 0.7f;
	const auto unsplit = referenceJoint(j, 57.0f, 0);
	HolderWithGain h;
	h.set(j.holder);
	h.seat(0, routed(j, 0));
	h.seat(1, routed(j, 1));
	h.gain(0, 1.0f);
	std::vector<float> right;
	const std::vector<float> left = h.play(0, 57.0f, kTotal, 64, true, &right);
	for (int i = 0; i < kTotal; ++i) {
		const auto k = static_cast<size_t>(i);
		REQUIRE(std::abs(left[k] - unsplit.first[k]) < 2.0e-6f);
		REQUIRE(std::abs(right[k] - unsplit.second[k]) < 2.0e-6f);
	}
	// SILENCE: both sources at Level 0 (the rows change, the voice's ramp and the tails run out), then every sample is exactly zero.
	fs::Settings quietA = a;
	quietA.level = 0.0f;
	fs::Settings quietB = b;
	quietB.level = 0.0f;
	HolderWithGain q;
	q.set(j.holder);
	const DeviceInstanceId ia = q.seat(0, routed(j, 0));
	const DeviceInstanceId ib = q.seat(1, routed(j, 1));
	q.gain(0, 1.0f);
	(void)q.play(0, 57.0f, 512, 64);
	for (const auto& [lane, id, row] : { std::tuple<size_t, DeviceInstanceId, fs::Row> { 0, ia, fs::rowOf(quietA) }, std::tuple<size_t, DeviceInstanceId, fs::Row> { 1, ib, fs::rowOf(quietB) } }) {
		feathers::rack::RackBridge* bridge = fr::laneOf(q.storage, lane)->bridge();
		for (size_t i = 0; i < row.size(); ++i) {
			bridge->setField(id, i, row[i]);
		}
		bridge->drain();
	}
	const std::vector<float> tail = q.play(0, 57.0f, 2048, 64, false);
	for (int i = 1024; i < 2048; ++i) {
		REQUIRE(tail[static_cast<size_t>(i)] == 0.0f);
	}
}
// ---------------------------------------------------------------------------------------------------------------------------------------------------------------------
// A LANE SENDS TO THE LANES BEFORE IT: native (the kernel's own Oscillator and nothing after it), post (its signal after its devices, at the host rate), or refused.
#include "dsp/halfband.h"

namespace {

/// A GENERATOR, the simplest sound-making device: it adds a constant to what comes in, per voice. Its tags say what it is.
struct Gen {
	float level = 0.5f;
};
Gen& genAt(void* s) { return *static_cast<Gen*>(s); }
constexpr std::array<feathers::device::ParamDesc, 2> kGenParams { {
    { "poly", "Poly", 0.0, 1.0, 1.0, true, feathers::device::Unit::Number, {}, /*modulatable=*/true },
    { "level", "Level", -1.0, 1.0, 0.5, false, feathers::device::Unit::Number, {} },
} };
constexpr feathers::device::AudioOps kGenOps {
	.stateBytes = sizeof(Gen),
	.stateAlign = alignof(Gen),
	.construct = [](void* s) { new (s) Gen {}; },
	.destruct = [](void* s) { genAt(s).~Gen(); },
	.prepare = [](void*, double, int) {},
	.reset = [](void*) {},
	.setSlot = nullptr,
	.setFields = [](void* s, const float* f, size_t n) { genAt(s).level = n > 1 ? f[1] : 0.0f; },
	.processStereo =
	    [](void* s, float* l, float* r, int frames) {
		    for (int i = 0; i < frames; ++i) {
			    l[i] += genAt(s).level;
			    r[i] += genAt(s).level;
		    }
	    },
};
constexpr const char* kGenTags[] = { "generator" };
const feathers::device::Descriptor kGenDesc {
	.traits = { .tag = "genP", .name = "Gen P", .hasCard = false, .hasExpanded = false, .perVoiceControl = 0, .tags = kGenTags },
	.params = kGenParams,
	.outputs = {},
	.audio = &kGenOps,
};
/// A GENERATOR that declares a latency per voice.
const feathers::device::Descriptor kLatentGenDesc {
	.traits = { .tag = "latentGenP", .name = "Latent Gen P", .hasCard = false, .hasExpanded = false, .perVoiceControl = 0, .tags = kGenTags, .latentPerVoice = true },
	.params = kGenParams,
	.outputs = {},
	.audio = &kGenOps,
};
/// THE GAIN, declaring a latency per voice.
const feathers::device::Descriptor kLatentDesc {
	.traits = { .tag = "latentP", .name = "Latent P", .hasCard = false, .hasExpanded = false, .perVoiceControl = 0, .latentPerVoice = true },
	.params = kGainParams,
	.outputs = {},
	.audio = &kGainOps,
};
const feathers::device::Descriptor* findAll(void*, const char* tag) {
	if (feathers::device::sameTag(tag, fs::kTraits.tag)) {
		return &fs::kDescriptor;
	}
	if (feathers::device::sameTag(tag, kGainDesc.traits.tag)) {
		return &kGainDesc;
	}
	if (feathers::device::sameTag(tag, kGenDesc.traits.tag)) {
		return &kGenDesc;
	}
	if (feathers::device::sameTag(tag, kLatentGenDesc.traits.tag)) {
		return &kLatentGenDesc;
	}
	if (feathers::device::sameTag(tag, kLatentDesc.traits.tag)) {
		return &kLatentDesc;
	}
	if (feathers::device::sameTag(tag, feathers::fx::harm::kDescriptor.traits.tag)) {
		return &feathers::fx::harm::kDescriptor;
	}
	if (feathers::device::sameTag(tag, feathers::fx::eq::kDescriptor.traits.tag)) {
		return &feathers::fx::eq::kDescriptor;
	}
	if (feathers::device::sameTag(tag, feathers::fx::filter::kDescriptor.traits.tag)) {
		return &feathers::fx::filter::kDescriptor;
	}
	return feathers::device::sameTag(tag, feathers::fx::delay::kDescriptor.traits.tag) ? &feathers::fx::delay::kDescriptor : nullptr;
}
const feathers::device::Catalogue kAll { nullptr, &findAll };

struct SendHolder : HolderWithGain {
	explicit SendHolder(size_t voices = 4) : HolderWithGain(voices) { fr::kContainerOps.adopt(storage, kAll); }
	DeviceInstanceId generator(size_t lane, float level) {
		feathers::rack::RackBridge* b = fr::laneOf(storage, lane)->bridge();
		const DeviceInstanceId id = b->addDevice(kGenDesc.traits.tag);
		REQUIRE(id != kNoInstance);
		b->setField(id, 0, 1.0f);
		b->setField(id, 1, level);
		b->drain();
		return id;
	}
	/// A GENERATOR WITH ITS POLY SWITCH AS GIVEN, or the latent kind.
	DeviceInstanceId generatorWith(size_t lane, float level, bool poly, bool latent = false) {
		feathers::rack::RackBridge* b = fr::laneOf(storage, lane)->bridge();
		const DeviceInstanceId id = b->addDevice(latent ? kLatentGenDesc.traits.tag : kGenDesc.traits.tag);
		REQUIRE(id != kNoInstance);
		b->setField(id, 0, poly ? 1.0f : 0.0f);
		b->setField(id, 1, level);
		b->drain();
		return id;
	}
	/// A REAL DEVICE BY TAG (all its fields at their defaults), and Harm with its Poly switch as given.
	DeviceInstanceId real(size_t lane, const char* tag) {
		feathers::rack::RackBridge* b = fr::laneOf(storage, lane)->bridge();
		const DeviceInstanceId id = b->addDevice(tag);
		REQUIRE(id != kNoInstance);
		b->drain();
		return id;
	}
	DeviceInstanceId harm(size_t lane, bool poly) {
		const DeviceInstanceId id = real(lane, feathers::fx::harm::kTraits.tag);
		feathers::rack::RackBridge* b = fr::laneOf(storage, lane)->bridge();
		b->setField(id, static_cast<size_t>(feathers::fx::harm::Param::Poly), poly ? 1.0f : 0.0f);
		b->drain();
		return id;
	}
	/// A GAIN WITH ITS POLY SWITCH AS GIVEN (off: it runs on the bus), or the latent kind.
	DeviceInstanceId gainWith(size_t lane, float g, bool poly, bool latent = false) {
		feathers::rack::RackBridge* b = fr::laneOf(storage, lane)->bridge();
		const DeviceInstanceId id = b->addDevice(latent ? kLatentDesc.traits.tag : kGainDesc.traits.tag);
		REQUIRE(id != kNoInstance);
		b->setField(id, 0, poly ? 1.0f : 0.0f);
		b->setField(id, 1, g);
		b->drain();
		return id;
	}
	fr::CanSend sendOf(size_t lane) const { return fr::canSend(storage, lane); }
};

constexpr int kSend = 2048;
constexpr float kIndex = 0.3f;

/// A takes FM from B at kIndex (a warp slot), A a sine at full level, nothing else.
fs::Settings receiverA(float phase = 0.0f, float index = kIndex) {
	fs::Settings a;
	a.level = 1.0f;
	a.phase = phase;
	if (index != 0.0f) {
		a.warp[0] = { 1, index / fs::kWarpTypes[1].fullScale, fs::kWarpSourceLaneA + 1 };
	}
	return a;
}

bool close(const std::vector<float>& x, const std::vector<float>& y, float tol, size_t from = 0) {
	for (size_t i = from; i < x.size(); ++i) {
		if (!(std::abs(x[i] - y[i]) <= tol)) {
			return false;
		}
	}
	return true;
}

} // namespace

TEST_CASE("fm rack: a generator in lane B is a post sender: its constant c moves A by I c cycles, as the lane's signal restated, and the tap is counted") {
	const float c = 0.5f;
	SendHolder h;
	h.seat(0, receiverA());
	h.generator(1, c);
	std::vector<float> got = h.play(0, 57.0f, kSend, 64);
	for (float& v : got) {
		v -= c; // the generator's own signal is lane B's output, and is added to the voice as any lane's is
	}
	CHECK(h.sendOf(1) == fr::CanSend { fr::SendPath::Post, fr::SendRefusal::None, fr::SendNote::None });
	CHECK(h.sendOf(0) == fr::CanSend { fr::SendPath::Native, fr::SendRefusal::None });
	CHECK(fr::postTapForTest(h.storage, 1) >= kSend);
	CHECK(fr::postTapForTest(h.storage, 1) <= kSend + 3); // ceil4 run-ahead, no more
	CHECK(fr::postTapForTest(h.storage, 0) == 0);
	// THE EXPECTED: A with the offset as its start phase (the upsampler has settled; the generator's constant reaches A at once, its filter's ringing is gone by sample 512).
	SendHolder base;
	base.seat(0, receiverA(kIndex * c, 0.0f));
	const std::vector<float> want = base.play(0, 57.0f, kSend, 64);
	CHECK(close(got, want, 2.0e-5f, 1024));
	// THE TAP IS RIGHT AFTER THE GENERATOR, BEFORE THE EFFECTS BEHIND IT: a quarter from the generator through a gain of 2 sends 0.25 (the lane's heard sound is 0.5).
	SendHolder viaGain;
	viaGain.seat(0, receiverA());
	viaGain.generator(1, 0.25f);
	viaGain.gain(1, 2.0f);
	std::vector<float> got2 = viaGain.play(0, 57.0f, kSend, 64);
	for (float& v : got2) {
		v -= 0.5f; // 0.25 x 2
	}
	SendHolder base2;
	base2.seat(0, receiverA(kIndex * 0.25f, 0.0f));
	CHECK(close(got2, base2.play(0, 57.0f, kSend, 64), 2.0e-5f, 1024));
	CHECK(viaGain.sendOf(1) == fr::CanSend { fr::SendPath::Post, fr::SendRefusal::None, fr::SendNote::BeforeDevices });
	// NON-VACUOUS: the offset moves A (I c = 0.15 cycles).
	SendHolder none;
	none.seat(0, receiverA(0.0f, 0.0f));
	CHECK(!close(got, none.play(0, 57.0f, kSend, 64), 0.1f, 512));
}

TEST_CASE("fm rack: a lane that cannot send is refused for its reason, and its routes are inert: A hears nothing from it, never stale data") {
	SendHolder none;
	none.seat(0, receiverA(0.0f, 0.0f));
	const std::vector<float> plain = none.play(0, 57.0f, kSend, 64);
	fs::Settings b;
	b.coarse = 12.0f;
	b.level = 0.0f;
	const struct {
		const char* name;
		fr::SendRefusal reason;
		int kind; // 0 a silent generator with Poly off, 1 a silent generator that declares a latency, 2 a gain and no sound-maker, 3 an empty lane, 4 Harm with Poly off (its default)
	} cases[] = { { "poly off", fr::SendRefusal::BusDevice, 0 }, { "latent", fr::SendRefusal::Latent, 1 }, { "no sound-maker", fr::SendRefusal::NoGenerator, 2 }, { "empty", fr::SendRefusal::NoGenerator, 3 }, { "harm, poly off", fr::SendRefusal::BusDevice, 4 } };
	for (const auto& k : cases) {
		CAPTURE(k.name);
		SendHolder h;
		h.seat(0, receiverA());
		if (k.kind == 0) {
			h.generatorWith(1, 0.0f, false);
		}
		else if (k.kind == 1) {
			h.generatorWith(1, 0.0f, true, true);
		}
		else if (k.kind == 2) {
			h.gainWith(1, 1.0f, true);
		}
		else if (k.kind == 4) {
			h.harm(1, false);
			h.gain(1, 0.0f); // and heard as nothing
		}
		const std::vector<float> got = h.play(0, 57.0f, kSend, 64);
		CHECK(h.sendOf(1) == fr::CanSend { fr::SendPath::Refused, k.reason, fr::SendNote::None });
		CHECK(fr::postTapForTest(h.storage, 1) == 0);
		CHECK(same(got, plain)); // the route is inert: A is the plain sine, to the bit
	}
	// NON-VACUOUS: the same route from a lane that can send moves A.
	SendHolder live;
	live.seat(0, receiverA());
	live.seat(1, [] { fs::Settings s; s.coarse = 12.0f; s.level = 1.0f; return s; }());
	CHECK(!close(live.play(0, 57.0f, kSend, 64), plain, 0.05f, 512));
}
TEST_CASE("fm rack: a post sender sounds the same bit for bit whatever the host cuts, and two notes each get their own sender signal") {
	fs::Settings b;
	b.coarse = 12.0f;
	b.level = 1.0f;
	const auto make = [&](SendHolder& h) {
		h.seat(0, receiverA(0.0f, 0.6f));
		h.seat(1, b);
		h.gain(1, 1.0f);
	};
	SendHolder first;
	make(first);
	const std::vector<float> want = first.play(0, 57.0f, kSend, 256);
	for (const int cut : { 1, 7, 64, 100 }) {
		CAPTURE(cut);
		SendHolder h;
		make(h);
		CHECK(same(h.play(0, 57.0f, kSend, cut), want));
	}
	// TWO NOTES: voice 0 at 57 and voice 1 at 64, played block by block together, are each what they are alone.
	SendHolder together;
	make(together);
	together.setMaster(1.0f, true);
	std::vector<float> l0(kSend, 0.0f), l1(kSend, 0.0f), r(kSend, 0.0f);
	feathers::device::NoteContext n0, n1;
	n0.pitchSemitones = 57.0f;
	n0.gate = true;
	n1.pitchSemitones = 64.0f;
	n1.gate = true;
	fr::kAudioOps.resetVoice(together.storage, 0);
	fr::kAudioOps.resetVoice(together.storage, 1);
	for (int at = 0; at < kSend; at += 32) {
		fr::kAudioOps.beginPerVoiceBlock(together.storage);
		fr::kAudioOps.processVoice(together.storage, 0, l0.data() + at, r.data() + at, 32, n0);
		fr::kAudioOps.processVoice(together.storage, 1, l1.data() + at, r.data() + at, 32, n1);
	}
	SendHolder solo0, solo1;
	make(solo0);
	make(solo1);
	CHECK(same(l0, solo0.play(0, 57.0f, kSend, 32)));
	CHECK(same(l1, solo1.play(1, 64.0f, kSend, 32)));
	CHECK(!same(l0, l1));
}

TEST_CASE("fm rack: what each lane can send, by value, and where its sound-maker is") {
	const auto b = [] { fs::Settings s; s.coarse = 12.0f; s.level = 0.0f; return s; }();
	using fr::SendNote;
	using fr::SendPath;
	using fr::SendRefusal;
	const auto verdict = [&](const std::function<void(SendHolder&)>& build) {
		SendHolder h;
		h.seat(0, receiverA());
		build(h);
		h.play(0, 57.0f, 64, 64);
		return h.sendOf(1);
	};
	CHECK(verdict([&](SendHolder& h) { h.seat(1, b); }) == fr::CanSend { SendPath::Native, SendRefusal::None, SendNote::None });
	CHECK(verdict([&](SendHolder& h) { h.seat(1, b); h.gainWith(1, 1.0f, false); }) == fr::CanSend { SendPath::Native, SendRefusal::None, SendNote::BeforeDevices });
	CHECK(verdict([&](SendHolder& h) { h.seat(1, b); h.gainWith(1, 1.0f, true); }) == fr::CanSend { SendPath::Native, SendRefusal::None, SendNote::BeforeDevices });
	CHECK(verdict([&](SendHolder& h) { h.seat(1, b); h.gainWith(1, 1.0f, true, true); }) == fr::CanSend { SendPath::Native, SendRefusal::None, SendNote::BeforeDevices }); // a latent EFFECT after the Oscillator does not refuse
	CHECK(verdict([&](SendHolder& h) { h.generator(1, 0.5f); }) == fr::CanSend { SendPath::Post, SendRefusal::None, SendNote::None });
	CHECK(verdict([&](SendHolder& h) { h.generator(1, 0.5f); h.gainWith(1, 1.0f, false); }) == fr::CanSend { SendPath::Post, SendRefusal::None, SendNote::BeforeDevices }); // a bus effect after a generator does not refuse
	CHECK(verdict([&](SendHolder& h) { h.generatorWith(1, 0.5f, true, true); }) == fr::CanSend { SendPath::Refused, SendRefusal::Latent, SendNote::None });
	CHECK(verdict([&](SendHolder& h) { h.generatorWith(1, 0.5f, false); }) == fr::CanSend { SendPath::Refused, SendRefusal::BusDevice, SendNote::None });
	// WHERE THE SOUND-MAKER IS: the Oscillator if there is one (a generator before it is handed silence), else the first generator.
	{
		SendHolder h;
		h.seat(0, receiverA());
		h.generator(1, 0.5f);
		h.seat(1, b);
		h.play(0, 57.0f, 64, 64);
		CHECK(h.sendOf(1) == fr::CanSend { SendPath::Native, SendRefusal::None, SendNote::None });
		CHECK(h.sendOf(1).sender == 1);
	}
	{
		SendHolder h;
		h.seat(0, receiverA());
		h.gain(1, 1.0f);
		h.generator(1, 0.5f);
		h.generator(1, 0.25f);
		h.play(0, 57.0f, 64, 64);
		CHECK(h.sendOf(1).path == SendPath::Post);
		CHECK(h.sendOf(1).sender == 1);
	}
}

TEST_CASE("fm rack: effects after a generator do not change what it sends: EQ, filter, delay, or none, with the lane muted from the mix, A's sound is the same to the bit") {
	const auto play = [&](const char* effect) {
		SendHolder h;
		h.seat(0, receiverA());
		h.harm(1, true);
		if (effect != nullptr) {
			h.real(1, effect);
		}
		h.gain(1, 0.0f); // the lane's own sound is out of the mix; only A is heard, modulated
		std::vector<float> out = h.play(0, 57.0f, kSend, 64);
		CHECK(h.sendOf(1).path == fr::SendPath::Post);
		CHECK(h.sendOf(1).note == fr::SendNote::BeforeDevices); // the muting gain is a device behind it, with or without the effect
		return out;
	};
	const std::vector<float> want = play(nullptr);
	// ... AND IT IS MODULATED: against the same A with no route.
	SendHolder none;
	none.seat(0, receiverA(0.0f, 0.0f));
	CHECK(!close(want, none.play(0, 57.0f, kSend, 64), 0.05f, 512));
	for (const char* effect : { feathers::fx::eq::kTraits.tag, feathers::fx::filter::kTraits.tag, feathers::fx::delay::kTraits.tag }) {
		CAPTURE(effect);
		CHECK(same(play(effect), want));
	}
}

TEST_CASE("fm rack: a gain to zero after a generator silences the lane in the mix while A is still modulated by it") {
	const auto lane = [&](float gainAfter) {
		SendHolder h;
		h.seat(0, receiverA());
		h.generator(1, 0.5f);
		h.gain(1, gainAfter);
		return h.play(0, 57.0f, kSend, 64);
	};
	const std::vector<float> muted = lane(0.0f);
	SendHolder none;
	none.seat(0, receiverA(0.0f, 0.0f));
	const std::vector<float> plain = none.play(0, 57.0f, kSend, 64);
	CHECK(!close(muted, plain, 0.05f, 512)); // A is moved by the generator's 0.5 (a quarter-turn)
	// the mix has nothing of the lane in it: it is A with the offset, the same as a generator with no effect with its 0.5 taken off
	SendHolder bare;
	bare.seat(0, receiverA());
	bare.generator(1, 0.5f);
	std::vector<float> open = bare.play(0, 57.0f, kSend, 64);
	for (float& v : open) {
		v -= 0.5f;
	}
	CHECK(close(muted, open, 2.0e-6f, 0));
	// NON-VACUOUS: unmuted, the lane is in the mix.
	const std::vector<float> loud = lane(1.0f);
	CHECK(std::abs(loud[kSend - 1] - muted[kSend - 1] - 0.5f) < 1.0e-5f);
}

TEST_CASE("fm rack: an Oscillator with effects behind it is native and sends its own sound before them: a per-voice device and a bus device change nothing for the receiver, and its Level does not scale the modulation") {
	const auto play = [&](float level, bool devices) {
		fs::Settings b;
		b.coarse = 12.0f;
		b.level = level;
		SendHolder h;
		h.seat(0, receiverA());
		h.seat(1, b);
		if (devices) {
			h.gainWith(1, 1.0f, true);  // per voice
			h.gainWith(1, 1.0f, false); // on the bus
		}
		h.gain(1, 0.0f); // the lane is out of the mix (per voice, behind the others)
		std::vector<float> out = h.play(0, 57.0f, kSend, 64);
		CHECK(h.sendOf(1) == fr::CanSend { fr::SendPath::Native, fr::SendRefusal::None, fr::SendNote::BeforeDevices });
		CHECK(fr::postTapForTest(h.storage, 1) == 0);
		return out;
	};
	const std::vector<float> want = play(1.0f, false);
	CHECK(same(play(1.0f, true), want));
	CHECK(same(play(0.2f, true), want)); // the Level scales what is heard, not what modulates
	CHECK(same(play(0.0f, true), want));
	SendHolder none;
	none.seat(0, receiverA(0.0f, 0.0f));
	CHECK(!close(want, none.play(0, 57.0f, kSend, 64), 0.05f, 512));
}

TEST_CASE("fm rack: two sound-makers in one lane: the Oscillator if there is one, else the first generator") {
	const std::vector<float> noDevice = [&] {
		SendHolder h;
		h.seat(0, receiverA());
		fs::Settings b;
		b.coarse = 12.0f;
		b.level = 0.0f;
		h.seat(1, b);
		h.gain(1, 0.0f);
		return h.play(0, 57.0f, kSend, 64);
	}();
	// AN OSCILLATOR AND A GENERATOR AFTER IT: the Oscillator modulates, the generator's 0.5 does not.
	{
		SendHolder h;
		h.seat(0, receiverA());
		fs::Settings b;
		b.coarse = 12.0f;
		b.level = 0.0f;
		h.seat(1, b);
		h.generator(1, 0.5f);
		h.gain(1, 0.0f);
		CHECK(same(h.play(0, 57.0f, kSend, 64), noDevice));
		CHECK(h.sendOf(1).path == fr::SendPath::Native);
	}
	// TWO GENERATORS: the first one's 0.5 modulates, the second's 0.25 does not add to it.
	const auto twoGenerators = [&](float first, float second) {
		SendHolder h;
		h.seat(0, receiverA());
		h.generator(1, first);
		h.generator(1, second);
		h.gain(1, 0.0f);
		std::vector<float> out = h.play(0, 57.0f, kSend, 64);
		CHECK(h.sendOf(1).path == fr::SendPath::Post);
		return out;
	};
	const std::vector<float> want = twoGenerators(0.5f, 0.0f);
	CHECK(same(twoGenerators(0.5f, 0.25f), want));
	CHECK(!close(twoGenerators(0.25f, 0.5f), want, 0.02f, 1024)); // and it is the first that counts
}

#include "fx/fmsource/fm_source_slot.h"
#include "sampler_fixture.h"


TEST_CASE("fm rack: no kind but a One-shot Sample holds a voice: Basic, Noise, Sub and Wavetable in a lane, and alone, say voicePlaying false at every block, key down and key up") {
	// A MISSING HOOK IS "NOT PLAYING", as the host reads it: so a holder without one reaches the One-shot's assertion below and shows its tail cut.
	const auto rackPlaying = [](const void* storage, size_t voice) { return fr::kAudioOps.voicePlaying != nullptr && fr::kAudioOps.voicePlaying(storage, voice); };
	REQUIRE(fs::kAudioOps.voicePlaying != nullptr);
	for (const fs::Kind kind : { fs::Kind::Basic, fs::Kind::Noise, fs::Kind::Sub, fs::Kind::Wavetable }) {
		CAPTURE(static_cast<int>(kind));
		fs::Settings s = sawMix();
		s.kind = static_cast<int>(kind);
		// IN A LANE: the holder's answer, voice by voice.
		Holder h;
		h.seat(0, s);
		fr::kAudioOps.resetVoice(h.storage, 0);
		std::vector<float> l(64), r(64);
		feathers::device::NoteContext note;
		note.pitchSemitones = 60.0f;
		note.gate = true;
		bool sounded = false;
		for (int block = 0; block < 64; ++block) {
			note.gate = block < 16; // the key up a quarter of the way in
			fr::kAudioOps.beginPerVoiceBlock(h.storage);
			fr::kAudioOps.processVoice(h.storage, 0, l.data(), r.data(), 64, note);
			REQUIRE_FALSE(rackPlaying(h.storage, 0));
			sounded = sounded || std::any_of(l.begin(), l.end(), [](float v) { return v != 0.0f; });
		}
		CHECK(sounded); // not vacuous: the lane played
		// ALONE (outside a holder): the device's own answer.
		const feathers::device::AudioOps& ops = fs::kAudioOps;
		void* storage = ::operator new(ops.stateBytes, std::align_val_t(ops.stateAlign));
		ops.construct(storage);
		ops.prepare(storage, kRate, 256);
		const fs::Row row = fs::rowOf(s);
		ops.setFields(storage, row.data(), row.size());
		for (int block = 0; block < 64; ++block) {
			note.gate = block < 16;
			ops.setNoteContext(storage, note);
			std::fill(l.begin(), l.end(), 0.0f);
			std::fill(r.begin(), r.end(), 0.0f);
			ops.processStereo(storage, l.data(), r.data(), 64);
			REQUIRE_FALSE(ops.voicePlaying(storage, 0));
		}
		ops.destruct(storage);
		::operator delete(storage, std::align_val_t(ops.stateAlign));
	}
	// AND A ONE-SHOT SAMPLE (its Play control): after its key falls the voice plays on while the read runs off the
	// file (3000 frames, one a host sample at its root), and is let go once the run-off and its tail are over.
	{
		Holder h;
		fs::Settings s;
		s.kind = static_cast<int>(fs::Kind::Sample);
		s.level = 0.7f;
		s.samplePlay = 1; // One-shot
		const DeviceInstanceId id = h.seat(0, s);
		feathers::rack::RackBridge* b = fr::laneOf(h.storage, 0)->bridge();
		REQUIRE(fs::loadSample(b->containerSurfaceOf(id), feathers::test::fixtureSamplePath()).ok);
		b->drain();
		fr::kAudioOps.resetVoice(h.storage, 0);
		std::vector<float> l(64), r(64);
		feathers::device::NoteContext note;
		note.pitchSemitones = 60.0f;
		int lastPlaying = -1;
		for (int block = 0; block < 80; ++block) {
			note.gate = block < 4; // a short key
			fr::kAudioOps.beginPerVoiceBlock(h.storage);
			fr::kAudioOps.processVoice(h.storage, 0, l.data(), r.data(), 64, note);
			if (rackPlaying(h.storage, 0)) {
				lastPlaying = block;
			}
			if (block >= 4 && block < 46) {
				CAPTURE(block);
				CHECK(rackPlaying(h.storage, 0)); // past the key, still running off the file
			}
		}
		CAPTURE(lastPlaying);
		CHECK(lastPlaying >= 46);              // through the run-off (3000 frames: block 47) and into its tail
		CHECK(lastPlaying <= 47 + 256 / 64 + 1); // and let go once the tail is over
	}
}


TEST_CASE("fm rack: a key up releases that voice's joint voice once, at the travel it has reached; the other voice is untouched; a fall and rise in one block, and a retrigger, end not released and latched at the new note") {
	Holder h(2);
	fs::Settings s;
	s.kind = static_cast<int>(fs::Kind::Sample);
	s.level = 0.7f;
	const DeviceInstanceId id = h.seat(0, s);
	feathers::rack::RackBridge* b = fr::laneOf(h.storage, 0)->bridge();
	void* osc = b->containerSurfaceOf(id);
	REQUIRE(osc != nullptr);
	REQUIRE(fs::loadSample(osc, feathers::test::fixtureSamplePath()).ok);
	b->drain();
	fr::kAudioOps.resetVoice(h.storage, 0);
	fr::kAudioOps.resetVoice(h.storage, 1);
	std::vector<float> l(64), r(64);
	feathers::device::NoteContext down;
	down.pitchSemitones = 60.0f;
	down.gate = true;
	feathers::device::NoteContext up = down;
	up.gate = false;
	const auto block = [&](const feathers::device::NoteContext& n0, const feathers::device::NoteContext& n1) {
		fr::kAudioOps.beginPerVoiceBlock(h.storage);
		fr::kAudioOps.processVoice(h.storage, 0, l.data(), r.data(), 64, n0);
		fr::kAudioOps.processVoice(h.storage, 1, l.data(), r.data(), 64, n1);
	};
	for (int i = 0; i < 8; ++i) {
		block(down, down);
	}
	const fmx::Voice* v0 = fr::jointVoiceForTest(h.storage, 0);
	const fmx::Voice* v1 = fr::jointVoiceForTest(h.storage, 1);
	REQUIRE(v0 != nullptr);
	REQUIRE(v1 != nullptr);
	CHECK(v0->samplePosForTest(0) > 0.0); // not vacuous: the read travels
	CHECK_FALSE(v0->sampleReleasedForTest(0));
	// KEY UP ON VOICE 0: released, at the travel it had reached when the key fell (the block's start), once.
	const double travelAtFall = v0->samplePosForTest(0);
	block(up, down);
	CHECK(v0->sampleReleasedForTest(0));
	CHECK(std::fabs(v0->sampleReleasedAtForTest(0) - travelAtFall) <= 64.0 * 4.0); // within the block the fall landed in
	const double at = v0->sampleReleasedAtForTest(0);
	for (int i = 0; i < 4; ++i) {
		block(up, down);
	}
	CHECK(v0->sampleReleasedAtForTest(0) == at); // once: later key-up blocks change nothing
	CHECK_FALSE(v1->sampleReleasedForTest(0));  // the other voice is untouched
	// A RETRIGGER clears it, and latches the new note.
	fr::kAudioOps.resetVoice(h.storage, 0);
	block(down, down);
	CHECK_FALSE(v0->sampleReleasedForTest(0));
	// A FALL AND A RISE IN ONE BLOCK (the release delivered, then the new note): not released, at the new note's start.
	fr::kAudioOps.resetVoice(h.storage, 1);
	block(down, down);
	CHECK_FALSE(v1->sampleReleasedForTest(0));
	CHECK(v1->samplePosForTest(0) <= 64.0 * 4.0);
}

TEST_CASE("fm rack: a key struck again on a voice whose key was up, with no note-on reaching the holder, begins its One-shot Sample again from the play point; a key held throughout does not") {
	// THE ROAD: a mono move that retriggers a voice no longer gated reaches the voice manager's own responders and not `resetVoice`, so the holder sees only the gate: down, up, down.
	Holder h(2);
	fs::Settings s;
	s.kind = static_cast<int>(fs::Kind::Sample);
	s.level = 0.7f;
	s.samplePlay = 1; // One-shot
	const DeviceInstanceId id = h.seat(0, s);
	feathers::rack::RackBridge* b = fr::laneOf(h.storage, 0)->bridge();
	REQUIRE(fs::loadSample(b->containerSurfaceOf(id), feathers::test::fixtureSamplePath()).ok);
	b->drain();
	fr::kAudioOps.resetVoice(h.storage, 0);
	fr::kAudioOps.resetVoice(h.storage, 1);
	std::vector<float> l(64), r(64);
	feathers::device::NoteContext down;
	down.pitchSemitones = 60.0f;
	down.gate = true;
	feathers::device::NoteContext up = down;
	up.gate = false;
	const auto block = [&](const feathers::device::NoteContext& n0, const feathers::device::NoteContext& n1) {
		fr::kAudioOps.beginPerVoiceBlock(h.storage);
		fr::kAudioOps.processVoice(h.storage, 0, l.data(), r.data(), 64, n0);
		fr::kAudioOps.processVoice(h.storage, 1, l.data(), r.data(), 64, n1);
	};
	for (int i = 0; i < 8; ++i) {
		block(down, down);
	}
	for (int i = 0; i < 4; ++i) {
		block(up, down); // voice 0's key is up and its One-shot runs on; voice 1's key stays down
	}
	const fmx::Voice* v0 = fr::jointVoiceForTest(h.storage, 0);
	const fmx::Voice* v1 = fr::jointVoiceForTest(h.storage, 1);
	REQUIRE(v0 != nullptr);
	REQUIRE(v1 != nullptr);
	REQUIRE(v0->sampleReleasedForTest(0));
	const double before = v0->samplePosForTest(0);
	REQUIRE(before > 64.0 * 8.0); // still reading, well along
	const double held = v1->samplePosForTest(0);
	// THE KEY IS STRUCK AGAIN on voice 0: one block of gate. The read is back at the play point, and the release is cleared.
	block(down, down);
	CHECK_FALSE(v0->sampleReleasedForTest(0));
	CHECK(v0->samplePosForTest(0) <= 64.0 * 4.0 + 1.0); // one block from the start (a frame a host sample at the root)
	CHECK(v0->samplePosForTest(0) > 0.0);
	// THE VOICE WHOSE KEY WAS HELD THROUGHOUT is not begun again: its read went on by a block.
	CHECK(v1->samplePosForTest(0) == doctest::Approx(held + 64.0).epsilon(0.02));
}

// ---------------------------------------------------------------------------------------------
// SCENES, ENGINE STAGE: a scene stores an offset from the base in span units, and the lane's engine adds `sum_k weight_k * offset_k * span`
// as one more offset term. The weights are read through the host outside (here a test array standing in for the root's core cells).
// ---------------------------------------------------------------------------------------------

namespace {

namespace rk = feathers::rack;
namespace bp = feathers::backplane;

/// THE HOST OUTSIDE THE LANES, as a test stands it: core cells (4..11 are the eight scene weights, 0 a macro) and the tick window of core source 1.
struct SceneHost {
	std::array<float, 16> core {};
	std::array<float, feathers::device::kTickWindowStride> ramp {};
};

/// A HOLDER WHOSE LANES READ EIGHT SCENE WEIGHTS FROM A HOST OF THEIR OWN.
struct SceneRig {
	static constexpr size_t kFirstWeight = 4;
	SceneHost host;
	std::array<float, 16>& core = host.core;
	Holder h;
	explicit SceneRig(bool publishWeights = true) {
		feathers::device::OuterSources outer;
		outer.host = &host;
		outer.cell = [](const void* hp, bp::Source s) -> const float* {
			const auto* c = &static_cast<const SceneHost*>(hp)->core;
			return !s.isDevice() && s.index < c->size() ? &(*c)[s.index] : nullptr;
		};
		outer.upstream = [](const void*, DeviceInstanceId, bp::Source) { return true; };
		outer.sceneWeights = publishWeights ? kFirstWeight : feathers::device::OuterSources::kNoSceneWeights;
		outer.sceneWeightCount = publishWeights ? rk::kSceneCount : 0;
		outer.window = [](const void* hp, bp::Source s) -> const float* {
			return !s.isDevice() && s.index == 1 ? static_cast<const SceneHost*>(hp)->ramp.data() : nullptr;
		};
		fr::kAudioOps.setOuterSources(h.storage, outer);
		feathers::device::OuterGate gate;
		gate.host = &host;
		gate.upstream = [](const void*, DeviceInstanceId, bp::Source) { return true; };
		fr::kContainerOps.setOuterGate(h.storage, gate);
	}
	void weights(const rk::SceneWeights& w) {
		for (size_t k = 0; k < rk::kSceneCount; ++k) {
			core[kFirstWeight + k] = w[k];
			if (holds) {
				engine(0).setCoreSource(k, w[k]);
			}
		}
	}
	/// THIS LANE'S ENGINE HOLDS THE WEIGHTS ITSELF (the role the root plays in the plugin): it keeps the one stepped incumbent. A host that only
	/// publishes weights serves no winner, and a stepped control inside it plays its base.
	void hold() {
		engine(0).setSceneWeightSource(0);
		holds = true;
	}
	bool holds = false;
	rk::RackEngine& engine(size_t lane) { return fr::laneOf(h.storage, lane)->engine(); }
	/// THE VALUE THE KERNEL IS HANDED for control `key` of the source in `lane`, after a block under the present weights.
	float landed(size_t lane, DeviceInstanceId id, size_t control) {
		h.play(0, 57.0f, 64, 64);
		rk::RackEngine& e = engine(lane);
		size_t count = 0;
		const float* row = e.voiceRow(e.slotOf(id), 0, &count);
		REQUIRE(row != nullptr);
		REQUIRE(control < count);
		return row[control];
	}
	/// THE TABLE THE LANE'S BRIDGE CARRIES, replaced by `table` and published by its owner; the engine installs it at the head of its next block.
	void install(size_t lane, const rk::SceneTable& table) {
		rk::RackBridge* b = fr::laneOf(h.storage, lane)->bridge();
		b->sceneTable() = table;
		b->sceneOwner().service();
	}
	/// The snapshot the lane's owner last published.
	const rk::SceneSnapshot* published(size_t lane) { return fr::laneOf(h.storage, lane)->bridge()->sceneOwner().current(); }
	/// One block, so the engine installs what was published.
	void block() { h.play(0, 57.0f, 64, 64); }
};

size_t controlOfKey(const char* key) {
	for (size_t i = 0; i < fs::kDescriptor.params.size(); ++i) {
		if (std::strcmp(fs::kDescriptor.params[i].key, key) == 0) {
			return i;
		}
	}
	FAIL("no such key");
	return 0;
}

double spanOfKey(const char* key) { return feathers::device::routeSpanOf(fs::kDescriptor.params[controlOfKey(key)]); }

/// THE RESTATEMENT: base plus the weighted offsets in span units, clamped to the declared range, as float.
float blendOf(const char* key, double base, const rk::SceneWeights& w, const rk::SceneOffsets& o, double modOffset = 0.0) {
	const auto& p = fs::kDescriptor.params[controlOfKey(key)];
	double sum = 0.0;
	for (size_t k = 0; k < rk::kSceneCount; ++k) {
		sum += static_cast<double>(w[k]) * static_cast<double>(o[k]);
	}
	return static_cast<float>(std::clamp(base + modOffset + sum * spanOfKey(key), p.min, p.max));
}

fs::Settings levelAt(float level) {
	fs::Settings s = sawMix();
	s.level = level;
	return s;
}

} // namespace

TEST_CASE("scenes: the blend is base plus the weighted offsets in span units, by value, on a continuous control of an FM Source") {
	SceneRig rig;
	const DeviceInstanceId id = rig.h.seat(0, levelAt(0.5f));
	const size_t level = controlOfKey("fmsrc_level"), fine = controlOfKey("fmsrc_fine");
	const float fineBase = rig.landed(0, id, fine);
	REQUIRE(rig.landed(0, id, level) == 0.5f);

	rk::SceneTable table;
	REQUIRE(table.setOffset(id, "fmsrc_level", 0, 0.2f));
	REQUIRE(table.setOffset(id, "fmsrc_level", 1, -0.4f));
	REQUIRE(table.setOffset(id, "fmsrc_fine", 1, 0.25f)); // a control with a wide span: the offset is in ITS span
	rig.install(0, table);

	rk::SceneWeights w {};
	w[0] = 0.25f;
	w[1] = 0.75f;
	rig.weights(w);
	rk::SceneOffsets levelOffsets {}, fineOffsets {};
	levelOffsets[0] = 0.2f;
	levelOffsets[1] = -0.4f;
	fineOffsets[1] = 0.25f;
	const float wantLevel = blendOf("fmsrc_level", 0.5, w, levelOffsets);
	const float wantFine = blendOf("fmsrc_fine", fineBase, w, fineOffsets);
	CHECK(rig.landed(0, id, level) == wantLevel);
	CHECK(wantLevel == doctest::Approx(0.25f).epsilon(1e-6)); // the number a person would work out: 0.5 + 0.25*0.2 - 0.75*0.4
	CHECK(rig.landed(0, id, fine) == wantFine);
	CHECK(wantFine != fineBase); // the second assertion: the first is not vacuous
	CHECK(rig.engine(0).sceneWeightsForTest() == w);

	// WEIGHTS MOVE, THE VALUE FOLLOWS at the next block; weight 0 everywhere is the base.
	w = {};
	w[0] = 1.0f;
	rig.weights(w);
	CHECK(rig.landed(0, id, level) == blendOf("fmsrc_level", 0.5, w, levelOffsets));
	rig.weights({});
	CHECK(rig.landed(0, id, level) == 0.5f);
	CHECK(rig.landed(0, id, fine) == fineBase);
}

TEST_CASE("scenes: a route on top of a scened control adds after the blend, and the readout's probe sums the same") {
	SceneRig rig;
	const DeviceInstanceId id = rig.h.seat(0, levelAt(0.4f));
	const size_t level = controlOfKey("fmsrc_level");
	rk::RackBridge* b = fr::laneOf(rig.h.storage, 0)->bridge();
	const bp::Source macro = bp::Source::outerCore(0);
	const bp::Destination dest = bp::Destination::control(id, level);
	REQUIRE(b->mayRoute(macro, dest));
	b->setRouteAmount(macro, dest, 0.5f);
	b->drain();
	rig.core[0] = 0.5f;

	rk::SceneTable table;
	table.setOffset(id, "fmsrc_level", 2, 0.3f);
	rig.install(0, table);
	rk::SceneWeights w {};
	w[2] = 0.5f;
	rig.weights(w);
	rk::SceneOffsets o {};
	o[2] = 0.3f;
	const double route = 0.5 * 0.5 * spanOfKey("fmsrc_level"); // amount x source x span, the linear transfer
	const float got = rig.landed(0, id, level);
	CHECK(got == doctest::Approx(blendOf("fmsrc_level", 0.4, w, o, route)).epsilon(1e-6));
	// The route alone and the scene alone are each not the sum.
	CHECK(got != doctest::Approx(0.4f + 0.25f).epsilon(1e-4));
	CHECK(got != doctest::Approx(0.4f + 0.15f).epsilon(1e-4));
	// THE AS-MODULATED READOUT'S PROBE: the scene's term sits in the part after the watched route, as the host's modulation does.
	bp::RouteProbe probe;
	REQUIRE(rig.engine(0).probeRoute(id, level, macro, probe));
	CHECK(probe.before == 0.0);
	CHECK(probe.after == doctest::Approx(0.5 * 0.3 * spanOfKey("fmsrc_level")).epsilon(1e-6));
}

TEST_CASE("scenes: the range clamps the landed value and never the stored offset, so Base moved back restores the scene") {
	SceneRig rig;
	const DeviceInstanceId id = rig.h.seat(0, levelAt(0.9f));
	const size_t level = controlOfKey("fmsrc_level");
	rk::SceneTable table;
	table.setOffset(id, "fmsrc_level", 0, 0.3f);
	rig.install(0, table);
	rk::SceneWeights w {};
	w[0] = 1.0f;
	rig.weights(w);
	rk::SceneOffsets o {};
	o[0] = 0.3f;
	rk::RackBridge* b = fr::laneOf(rig.h.storage, 0)->bridge();

	CHECK(rig.landed(0, id, level) == 1.0f); // 0.9 + 0.3 clamps at the top of the range
	CHECK(table.offsetOf(id, "fmsrc_level", 0) == 0.3f);
	b->setField(id, level, 0.5f); // Base moved down: the scene is still 0.3 from it
	b->drain();
	CHECK(rig.landed(0, id, level) == blendOf("fmsrc_level", 0.5, w, o));
	CHECK(rig.landed(0, id, level) == doctest::Approx(0.8f).epsilon(1e-6));
	b->setField(id, level, 0.9f); // and back: the clamp took nothing from it
	b->drain();
	CHECK(rig.landed(0, id, level) == 1.0f);
	b->setField(id, level, 0.2f);
	b->drain();
	CHECK(rig.landed(0, id, level) == doctest::Approx(0.5f).epsilon(1e-6));
	CHECK(table.offsetOf(id, "fmsrc_level", 0) == 0.3f);
	// The offset the AUDIO THREAD holds is the stored one too, whatever the base did.
	const rk::SceneSnapshot& snap = *rig.published(0);
	REQUIRE(snap.rows.size() == 1);
	CHECK(snap.rows[0].offset[0] == 0.3f);
}

TEST_CASE("scenes: an empty table, a null snapshot and an all-zero entry leave the render bit for bit what the reference voice plays") {
	const fs::Settings a = sawMix();
	const fs::Settings d = sub();
	Joint j;
	j.slot = { &a, nullptr, nullptr, &d };
	j.holder.master = 1.0f;
	const auto want = referenceJoint(j, 60.0f, 2).first;
	REQUIRE(*std::max_element(want.begin(), want.end()) > 0.05f);
	for (const int mode : { 0, 1, 2, 3 }) {
		CAPTURE(mode);
		SceneRig rig;
		const DeviceInstanceId ida = rig.h.seat(0, a);
		const DeviceInstanceId idd = rig.h.seat(3, d);
		rig.weights({ 0.5f, 0.25f, 0.25f }); // weights are up, so a zero offset is what keeps the base
		rk::SceneTable table;
		if (mode == 2) {
			table.setOffset(ida, "fmsrc_level", 1, 0.0f); // an entry, every scene 0
			table.setOffset(idd, "fmsrc_coarse", 0, 0.0f);
			table.setOffset(idd, "fmsrc_fine", 3, -0.0f);
		}
		if (mode == 1 || mode == 2) {
			rig.install(0, table);
			rig.install(3, table);
		}
		if (mode == 3) {
			rig.install(0, rk::SceneTable {}); // an empty table publishes nothing
		}
		CHECK(same(rig.h.play(2, 60.0f, kTotal, 64), want));
	}
}

TEST_CASE("scenes: the three writes read back by value, a clear takes the entry out of the engine, and a refused control is counted") {
	SceneRig rig;
	const DeviceInstanceId id = rig.h.seat(0, levelAt(0.5f));
	const size_t level = controlOfKey("fmsrc_level");
	const double span = spanOfKey("fmsrc_level");
	rk::SceneTable t;

	// (1) EDIT with scene 3 as the target: offset = hand - base, in span units; the base is not an argument that moves.
	REQUIRE(t.setFromHand(id, "fmsrc_level", 3, 0.8, 0.5, span));
	CHECK(t.offsetOf(id, "fmsrc_level", 3) == static_cast<float>((0.8 - 0.5) / span));
	CHECK_FALSE(t.setFromHand(id, "fmsrc_level", 8, 0.8, 0.5, span)); // no such scene
	CHECK_FALSE(t.setFromHand(id, "fmsrc_level", 0, 0.8, 0.5, 0.0));  // no span
	REQUIRE(t.setOffset(id, "fmsrc_level", 5, -0.1f));

	// (2) SET SCENE 0 FROM THE PRESENT BLEND: offset_0 = sum_j w_j offset_j, taken before the write.
	rk::SceneWeights w {};
	w[3] = 0.5f;
	w[5] = 0.5f;
	REQUIRE(t.setFromBlend(0, w));
	CHECK(t.offsetOf(id, "fmsrc_level", 0) == static_cast<float>(0.5 * static_cast<double>(t.offsetOf(id, "fmsrc_level", 3)) + 0.5 * -0.1));

	// (3) COPY scene 5 to scene 6.
	REQUIRE(t.copyScene(5, 6));
	CHECK(t.offsetOf(id, "fmsrc_level", 6) == -0.1f);
	CHECK(t.offsetOf(id, "fmsrc_level", 5) == -0.1f);
	CHECK_FALSE(t.copyScene(5, 9));

	// The engine plays what the table says, scene 0 alone at full weight.
	rig.install(0, t);
	rk::SceneWeights only0 {};
	only0[0] = 1.0f;
	rig.weights(only0);
	const float want = static_cast<float>(0.5 + static_cast<double>(t.offsetOf(id, "fmsrc_level", 0)) * span);
	CHECK(rig.landed(0, id, level) == want);
	CHECK(want != 0.5f);

	// CLEAR: the entry goes, and the control is its base again at the very next block.
	REQUIRE(t.clear(id, "fmsrc_level"));
	CHECK_FALSE(t.clear(id, "fmsrc_level"));
	CHECK(t.size() == 0);
	rig.install(0, t);
	CHECK(rig.landed(0, id, level) == 0.5f);

	// WHAT A SCENE MAY NOT HOLD: a stepped control, a control that is no destination, and a device this engine does not run.
	rk::SceneTable bad;
	bad.setOffset(id, "fmsrc_enabled", 0, 1.0f);
	bad.setOffset(id, "fmsrc_nosuchkey", 0, 1.0f);
	bad.setOffset(id + 100, "fmsrc_level", 0, 1.0f);
	rig.install(0, bad);
	rig.block();
	const rk::SceneSnapshot* snap = rig.published(0);
	REQUIRE(snap != nullptr);
	CHECK(snap->placed.empty());
	CHECK(snap->refused.load() == 3);
	// AND THE WRITER'S REFUSAL, by the same rules.
	CHECK(rig.engine(0).sceneAccepts(id, "fmsrc_level"));
	CHECK_FALSE(rig.engine(0).sceneAccepts(id, "fmsrc_enabled"));
	CHECK_FALSE(rig.engine(0).sceneAccepts(id, "fmsrc_nosuchkey"));
	CHECK_FALSE(rig.engine(0).sceneAccepts(id + 100, "fmsrc_level"));
}

TEST_CASE("scenes: a windowed control's per-sample window carries the scene term, held for the tick, after the moving route") {
	namespace bu = feathers::fx::busutil;
	SceneRig rig;
	rk::RackBridge* b = fr::laneOf(rig.h.storage, 0)->bridge();
	const DeviceInstanceId bus = b->addDevice(bu::kTraits.tag);
	REQUIRE(bus != kNoInstance);
	b->drain();
	const size_t gain = static_cast<size_t>(bu::Param::Gain);
	const auto& pd = bu::kDescriptor.params[gain];
	const double span = feathers::device::routeSpanOf(pd);
	const double base = rig.engine(0).fieldAt(rig.engine(0).slotOf(bus), gain);
	const bp::Source moving = bp::Source::outerCore(1);
	const bp::Destination dest = bp::Destination::control(bus, gain);
	REQUIRE(b->mayRoute(moving, dest));
	b->setRouteAmount(moving, dest, 0.5f);
	b->drain();
	// THE SOURCE MOVES ACROSS THE TICK: a straight ramp from 0.1 to 0.5, flat flag clear.
	for (int i = 0; i < feathers::device::kTickWindow; ++i) {
		rig.host.ramp[static_cast<size_t>(i)] = 0.1f + 0.4f * static_cast<float>(i + 1) / 64.0f;
	}
	rig.host.ramp[feathers::device::kTickWindow] = 0.0f;
	rig.core[1] = rig.host.ramp[63];

	rk::SceneTable table;
	table.setOffset(bus, "bus_gain", 4, -0.2f);
	rig.install(0, table);
	REQUIRE(rig.published(0)->rows.size() == 1);
	rk::SceneWeights w {};
	w[4] = 0.5f;
	rig.weights(w);

	std::vector<float> l(64, 0.0f), r(64, 0.0f);
	fr::kAudioOps.processStereo(rig.h.storage, l.data(), r.data(), 64);
	rk::RackEngine& e = rig.engine(0);
	const float* win = e.controlWindowForTest(e.slotOf(bus), gain);
	REQUIRE(win != nullptr);
	REQUIRE_FALSE(feathers::device::tickWindowFlat(win));
	const double sceneTerm = 0.5 * -0.2 * span;
	for (const int i : { 0, 17, 63 }) {
		CAPTURE(i);
		const double routeTerm = 0.5 * static_cast<double>(rig.host.ramp[static_cast<size_t>(i)]) * span;
		const float want = static_cast<float>(std::clamp(base + routeTerm + sceneTerm, pd.min, pd.max));
		CHECK(win[i] == doctest::Approx(want).epsilon(1e-6));
	}
	// and a window without the scene is not the same number (the first assertion is not vacuous)
	CHECK(win[63] != doctest::Approx(static_cast<float>(std::clamp(base + 0.5 * static_cast<double>(rig.host.ramp[63]) * span, pd.min, pd.max))).epsilon(1e-4));
}

TEST_CASE("scenes: one reach predicate: no weights here, or a chain the scenes do not cover, refuses the write and the install") {
	SceneRig rig;
	const DeviceInstanceId id = rig.h.seat(0, levelAt(0.5f));
	rk::RackEngine& e = rig.engine(0);
	const size_t slot = e.slotOf(id);
	rk::SceneTable table;
	table.setOffset(id, "fmsrc_level", 0, 0.2f);
	rk::SceneWeights w {};
	w[0] = 1.0f;
	rig.weights(w);
	const size_t level = controlOfKey("fmsrc_level");

	CHECK(e.sceneReaches(slot)); // weights named by the host, no chain restriction
	e.setSceneScope(id + 1000); // scenes cover another device: this one is outside
	CHECK_FALSE(e.sceneReaches(slot));
	rig.install(0, table);
	rig.block();
	const rk::SceneSnapshot* outside = rig.published(0);
	REQUIRE(outside != nullptr);
	CHECK(outside->placed.empty());
	CHECK(outside->refused.load() == 1);
	CHECK_FALSE(e.sceneAccepts(id, "fmsrc_level"));
	CHECK(rig.landed(0, id, level) == 0.5f);
	e.setSceneScope(kNoInstance); // and a scope that names nothing reaches nothing
	CHECK_FALSE(e.sceneReaches(slot));
	e.setSceneScope(id);
	CHECK(e.sceneReaches(slot));
	rig.install(0, table);
	CHECK(rig.landed(0, id, level) == doctest::Approx(0.7f).epsilon(1e-6));
	CHECK_FALSE(e.sceneReaches(e.slotCount() + 1)); // no such slot
}

TEST_CASE("scenes: a host that never publishes weights resolves bit for bit as before, and takes no entries") {
	const fs::Settings a = sawMix();
	const auto want = reference(a, 57.0f, 0);
	SceneRig rig(false);
	const DeviceInstanceId id = rig.h.seat(0, a);
	rk::SceneTable table;
	table.setOffset(id, "fmsrc_level", 0, -0.5f);
	rig.weights({ 1.0f }); // cells exist in the host, but it does not name them
	rig.install(0, table);
	rig.block();
	const rk::SceneSnapshot* snap = rig.published(0);
	REQUIRE(snap != nullptr);
	CHECK(snap->placed.empty());
	CHECK(snap->refused.load() == 1);
	CHECK(rig.landed(0, id, controlOfKey("fmsrc_level")) == a.level);
	CHECK(rig.engine(0).sceneWeightsForTest() == rk::SceneWeights {});
	CHECK(same(rig.h.play(0, 57.0f, kTotal, 64), want));
}

TEST_CASE("scenes: the writer refuses the hosted Plugin device, a control a DAW slot drives, and a control no route reaches; nothing is stored for them") {
	SceneRig rig;
	rk::RackBridge* b = fr::laneOf(rig.h.storage, 0)->bridge();
	const DeviceInstanceId id = rig.h.seat(0, levelAt(0.5f));
	const DeviceInstanceId plug = b->addDevice(feathers::fx::plugin::kTraits.tag);
	REQUIRE(plug != kNoInstance);
	b->drain();
	rk::SceneOwner& owner = b->sceneOwner();
	const char* bank = feathers::fx::plugin::kDescriptor.params[feathers::fx::plugin::kFirstBank].key;

	CHECK(owner.setOffset(id, "fmsrc_level", 0, 0.1f)); // the ordinary case first, so the refusals below are not a dead writer
	CHECK_FALSE(owner.setOffset(plug, bank, 0, 0.1f)); // the Plugin device: every row of it is shared
	CHECK_FALSE(owner.setOffset(plug, "enabled", 0, 0.1f));
	CHECK_FALSE(owner.setFlag(plug, bank, rk::SceneFlag::PerSound));
	CHECK_FALSE(rig.engine(0).sceneReaches(rig.engine(0).slotOf(plug)));
	CHECK_FALSE(b->sceneTable().has(plug, bank));

	// THE HOST'S BINDING PLAYS NO PART: a control a DAW slot drives takes an offset like any other (the DAW moves the base).
	CHECK(owner.setOffset(id, "fmsrc_fine", 0, 0.1f));
	CHECK(owner.setOffset(id, "fmsrc_level", 1, 0.1f));

	// A CONTROL NO ROUTE CAN REACH, and a stepped one.
	CHECK_FALSE(owner.setOffset(id, "fmsrc_enabled", 0, 1.0f));
	CHECK_FALSE(owner.setOffset(id, "fmsrc_nosuchkey", 0, 1.0f));
}

TEST_CASE("scenes: the owner frees a replaced snapshot only once the engine has installed its successor") {
	SceneRig rig;
	const DeviceInstanceId id = rig.h.seat(0, levelAt(0.5f));
	rk::SceneOwner& owner = fr::laneOf(rig.h.storage, 0)->bridge()->sceneOwner();
	REQUIRE(owner.setOffset(id, "fmsrc_level", 0, 0.1f));
	const rk::SceneSnapshot* first = owner.current();
	REQUIRE(first != nullptr);
	CHECK(owner.retiredCount() == 0);
	CHECK(rig.engine(0).installedSceneSerial() == 0); // no block has run: the engine holds nothing yet
	REQUIRE(owner.setOffset(id, "fmsrc_level", 1, 0.2f)); // a second publish before any block: the first is held back, not freed
	CHECK(owner.retiredCount() == 1);
	rig.block(); // the head of this block installs the CURRENT snapshot
	CHECK(rig.engine(0).installedSceneSerial() == owner.current()->serial);
	owner.service(); // the owner's beat sees it installed and lets the retired one go
	CHECK(owner.retiredCount() == 0);
	// And a table the engine never saw published through a bridge's own beat (a load) is published by that beat.
	rk::RackBridge* b = fr::laneOf(rig.h.storage, 0)->bridge();
	const uint64_t before = owner.current()->serial;
	b->sceneTable().setOffset(id, "fmsrc_level", 2, 0.3f);
	(void)b->service();
	CHECK(owner.current()->serial != before);
	rig.block();
	CHECK(rig.engine(0).installedSceneSerial() == owner.current()->serial);
}

TEST_CASE("scenes: an FM Rack's lanes carry their scenes through the body's save and load into a fresh holder, by value, and a device-less body carries none") {
	std::vector<uint8_t> body;
	DeviceInstanceId id = kNoInstance;
	{
		SceneRig rig;
		id = rig.h.seat(0, levelAt(0.5f));
		rk::SceneTable& t = fr::laneOf(rig.h.storage, 0)->bridge()->sceneTable();
		t.setOffset(id, "fmsrc_level", 3, 0.25f);
		t.setFlag(id, "fmsrc_fine", rk::SceneFlag::Shared);
		const feathers::device::ByteSink sink { &body, [](void* ctx, const uint8_t* data, size_t n) {
			                                       auto* v = static_cast<std::vector<uint8_t>*>(ctx);
			                                       v->insert(v->end(), data, data + n);
		                                       } };
		REQUIRE(fr::kContainerOps.saveState(rig.h.storage, sink));
	}
	{
		SceneRig fresh;
		REQUIRE(fr::kContainerOps.loadState(fresh.h.storage, body.data(), body.size()));
		for (size_t lane = 0; lane < 4; ++lane) {
			fr::laneOf(fresh.h.storage, lane)->bridge()->drain();
		}
		const rk::SceneTable& t = fr::laneOf(fresh.h.storage, 0)->bridge()->sceneTable();
		CHECK(t.offsetOf(id, "fmsrc_level", 3) == 0.25f);
		CHECK(t.offsetOf(id, "fmsrc_level", 0) == 0.0f);
		CHECK(t.flagOf(id, "fmsrc_fine") == rk::SceneFlag::Shared);
		for (size_t lane = 1; lane < 4; ++lane) {
			CHECK(fr::laneOf(fresh.h.storage, lane)->bridge()->sceneTable().empty());
		}
	}
	// A BODY WITH NO SCENES HAS NO SCENES MEMBER: the bytes a plain holder writes do not name the word.
	SceneRig plain;
	plain.h.seat(0, levelAt(0.5f));
	std::vector<uint8_t> plainBody;
	const feathers::device::ByteSink sink { &plainBody, [](void* ctx, const uint8_t* data, size_t n) {
		                                       auto* v = static_cast<std::vector<uint8_t>*>(ctx);
		                                       v->insert(v->end(), data, data + n);
	                                       } };
	REQUIRE(fr::kContainerOps.saveState(plain.h.storage, sink));
	CHECK(std::search(plainBody.begin(), plainBody.end(), std::begin("scenes"), std::end("scenes") - 1) == plainBody.end());
	CHECK(std::search(body.begin(), body.end(), std::begin("scenes"), std::end("scenes") - 1) != body.end());
}

// ---------------------------------------------------------------------------------------------
// SCENES, STEPPED DESTINATIONS: a stepped control takes the offset of the STRONGEST live sound, not a blend; ties go to the lower slot; a challenger
// must lead the incumbent by `kSceneStepHysteresis`. A switch or a Choice is shared until it is opted in.
// ---------------------------------------------------------------------------------------------

namespace {

/// A RIG WITH ONE FM SOURCE WHOSE OCTAVE SHIFT (a stepped number, range -4..4) IS +1 IN SOUND A, +3 IN SOUND B, and nothing in sound C.
struct StepRig {
	SceneRig rig;
	DeviceInstanceId id = kNoInstance;
	size_t oct = 0;
	double span = 0.0;
	StepRig() {
		rig.hold();
		id = rig.h.seat(0, levelAt(0.5f));
		oct = controlOfKey("fmsrc_pitch_oct");
		span = feathers::device::routeSpanOf(fs::kDescriptor.params[oct]);
		rk::SceneTable t;
		t.setOffset(id, "fmsrc_pitch_oct", 0, static_cast<float>(1.0 / span));
		t.setOffset(id, "fmsrc_pitch_oct", 1, static_cast<float>(3.0 / span));
		rig.install(0, t);
	}
	/// What the control lands on under `w`, after one block.
	float at(const rk::SceneWeights& w) {
		rig.weights(w);
		return rig.landed(0, id, oct);
	}
};

} // namespace

TEST_CASE("scenes stepped: the strongest live sound's offset wins by value, never a blend, and a sound with no entry wins as the base") {
	StepRig s;
	CHECK(s.at({ 0.6f, 0.4f }) == 1.0f); // sound A leads: +1 (a blend would be 1.8, rounded 2)
	CHECK(s.rig.engine(0).sceneWinnerForTest() == 0);
	CHECK(s.at({ 0.4f, 0.6f }) == 3.0f); // B leads by 0.2, past the dead band: +3
	CHECK(s.rig.engine(0).sceneWinnerForTest() == 1);
	CHECK(s.at({ 0.1f, 0.1f, 0.8f }) == 0.0f); // C has no entry: the base, not a blend of A and B
	CHECK(s.rig.engine(0).sceneWinnerForTest() == 2);
	CHECK(s.at({}) == 0.0f); // nothing live: the base
	CHECK(s.rig.engine(0).sceneWinnerForTest() == 255);
}

TEST_CASE("scenes stepped: a tie goes to the lower slot, and a dead band holds the incumbent on both sides") {
	{
		StepRig s; // a fresh pick: equal weights, the lower slot
		CHECK(s.at({ 0.5f, 0.5f }) == 1.0f);
		CHECK(s.rig.engine(0).sceneWinnerForTest() == 0);
	}
	StepRig s;
	CHECK(s.at({ 0.7f, 0.3f }) == 1.0f);
	CHECK(s.at({ 0.48f, 0.52f }) == 1.0f); // B leads by 0.04, inside the band: A stays
	CHECK(s.at({ 0.44f, 0.56f }) == 3.0f); // B leads by 0.12: B takes over
	CHECK(s.at({ 0.52f, 0.48f }) == 3.0f); // A leads by 0.04, inside the band: B stays
	CHECK(s.at({ 0.56f, 0.44f }) == 1.0f); // A leads by 0.12: A takes back
	// AN INCUMBENT THAT WENT DARK DOES NOT HOLD: the next pick is fresh.
	CHECK(s.at({ 0.0f, 1.0f }) == 3.0f);
	CHECK(s.at({ 0.5f, 0.5f }) == 3.0f); // B incumbent, A level: B stays (dead band)
}

TEST_CASE("scenes stepped: a switch or a Choice is shared by default, opts in through the flag, and the opt-in is carried by the body") {
	std::vector<uint8_t> body;
	DeviceInstanceId id = kNoInstance;
	const size_t enabled = controlOfKey("fmsrc_enabled");
	{
		SceneRig rig;
		rig.hold();
		id = rig.h.seat(0, levelAt(0.5f));
		rk::SceneOwner& owner = fr::laneOf(rig.h.storage, 0)->bridge()->sceneOwner();
		// SHARED BY DEFAULT: the write is refused, nothing is stored.
		CHECK_FALSE(owner.setOffset(id, "fmsrc_enabled", 1, -1.0f));
		CHECK_FALSE(fr::laneOf(rig.h.storage, 0)->bridge()->sceneTable().has(id, "fmsrc_enabled"));
		// OPTED IN: B switches the oscillator off.
		REQUIRE(owner.setFlag(id, "fmsrc_enabled", rk::SceneFlag::PerSound));
		REQUIRE(owner.setOffset(id, "fmsrc_enabled", 1, -1.0f));
		rig.weights({ 0.3f, 0.7f });
		CHECK(rig.landed(0, id, enabled) == 0.0f);
		rig.weights({ 0.7f, 0.3f });
		CHECK(rig.landed(0, id, enabled) == 1.0f);
		// AND OPTED OUT AGAIN: the flag drops its offsets and refuses new ones.
		REQUIRE(owner.setFlag(id, "fmsrc_enabled", rk::SceneFlag::Shared));
		CHECK_FALSE(owner.setOffset(id, "fmsrc_enabled", 1, -1.0f));
		CHECK(fr::laneOf(rig.h.storage, 0)->bridge()->sceneTable().offsetOf(id, "fmsrc_enabled", 1) == 0.0f);
		rig.weights({ 0.3f, 0.7f });
		CHECK(rig.landed(0, id, enabled) == 1.0f);
		// BACK IN, then saved.
		REQUIRE(owner.setFlag(id, "fmsrc_enabled", rk::SceneFlag::PerSound));
		REQUIRE(owner.setOffset(id, "fmsrc_enabled", 1, -1.0f));
		// A CONTINUOUS CONTROL OPTED OUT takes no offset either.
		REQUIRE(owner.setFlag(id, "fmsrc_level", rk::SceneFlag::Shared));
		CHECK_FALSE(owner.setOffset(id, "fmsrc_level", 1, 0.1f));
		const feathers::device::ByteSink sink { &body, [](void* ctx, const uint8_t* data, size_t n) {
			                                       auto* v = static_cast<std::vector<uint8_t>*>(ctx);
			                                       v->insert(v->end(), data, data + n);
		                                       } };
		REQUIRE(fr::kContainerOps.saveState(rig.h.storage, sink));
	}
	SceneRig fresh;
	fresh.hold();
	REQUIRE(fr::kContainerOps.loadState(fresh.h.storage, body.data(), body.size()));
	for (size_t lane = 0; lane < 4; ++lane) {
		fr::laneOf(fresh.h.storage, lane)->bridge()->drain();
	}
	rk::RackBridge* b = fr::laneOf(fresh.h.storage, 0)->bridge();
	CHECK(b->sceneTable().flagOf(id, "fmsrc_enabled") == rk::SceneFlag::PerSound);
	CHECK(b->sceneTable().offsetOf(id, "fmsrc_enabled", 1) == -1.0f);
	CHECK(b->sceneTable().flagOf(id, "fmsrc_level") == rk::SceneFlag::Shared);
	// THE LOADED PLUGIN PLAYS IT: the same pick at the same weights.
	fresh.weights({ 0.3f, 0.7f });
	CHECK(fresh.landed(0, id, enabled) == 0.0f);
	fresh.weights({ 0.7f, 0.3f });
	CHECK(fresh.landed(0, id, enabled) == 1.0f);
}

TEST_CASE("scenes stepped: when only the weights move (base, span and host offset unchanged) the stepped control follows at the next block, and a held weight changes nothing") {
	StepRig s;
	CHECK(s.at({ 0.9f, 0.1f }) == 1.0f);
	const uint64_t resolvesBefore = s.rig.engine(0).fullResolvesForTest();
	for (int i = 0; i < 3; ++i) {
		CHECK(s.at({ 0.9f, 0.1f }) == 1.0f); // the same weights: the same value, with nothing else touched
	}
	CHECK(s.at({ 0.1f, 0.9f }) == 3.0f); // only the weights moved
	CHECK(s.at({ 0.9f, 0.1f }) == 1.0f);
	// THE ROW WAS NOT RE-RESOLVED WHOLE to see it: the scened control counts as routed, so the cheap pass reads the new winner.
	CHECK(s.rig.engine(0).fullResolvesForTest() == resolvesBefore);
}

TEST_CASE("scenes stepped: a host that publishes weights but serves no winner leaves a stepped control at its base, and the continuous blend is unaffected") {
	SceneRig rig; // publishes weights; `OuterSources::sceneWinner` is unset
	const DeviceInstanceId id = rig.h.seat(0, levelAt(0.5f));
	const size_t oct = controlOfKey("fmsrc_pitch_oct");
	rk::SceneTable t;
	t.setOffset(id, "fmsrc_pitch_oct", 0, 1.0f / 8.0f);
	t.setOffset(id, "fmsrc_level", 0, 0.25f);
	rig.install(0, t);
	rig.weights({ 1.0f });
	CHECK(rig.landed(0, id, oct) == 0.0f); // no winner served: the base, not a pick of the engine's own
	CHECK(rig.landed(0, id, controlOfKey("fmsrc_level")) == 0.75f); // the blend still lands
	CHECK(rig.engine(0).sceneWinnerForTest() == 255);
}
