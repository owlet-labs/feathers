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

#include "fx/fmrack/fm_rack_types.h"
#include "rack/inner_chain.h"
#include "rack/rack_bridge.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <new>
#include <vector>

// A DEVICE WITH A BODY INSIDE AN FM RACK LANE: does the body ride the holder's bundle through a save and a load, where is the size cap, and what does a body the device
// refuses do to the lane. The test device is a pass-through with a body of any size; its body is its payload behind a four-byte magic.

namespace {

namespace fr = feathers::fx::fmrack;
namespace dev = feathers::device;
using feathers::DeviceInstanceId;
using feathers::kNoInstance;

struct BodyDevice {
	std::vector<uint8_t> payload;
};
std::vector<BodyDevice*>& instances() {
	static std::vector<BodyDevice*> v;
	return v;
}
BodyDevice& at(void* s) { return *static_cast<BodyDevice*>(s); }

constexpr size_t kBodyDeviceCap = size_t { 64 } * 1024 * 1024;
const dev::BodyOps kBodyOps {
    .saveState =
        [](const void* storage, const dev::ByteSink& sink) {
	        const auto& d = *static_cast<const BodyDevice*>(storage);
	        sink(d.payload.data(), d.payload.size());
	        return true;
        },
    .loadState =
        [](void* storage, const uint8_t* data, size_t bytes) {
	        if (bytes < 4 || std::memcmp(data, "BODY", 4) != 0) {
		        return false;
	        }
	        at(storage).payload.assign(data, data + bytes);
	        return true;
        },
    .maxBodyBytes = kBodyDeviceCap,
};
constexpr std::array<dev::ParamDesc, 1> kParams { {
    { "bodyt_gain", "Gain", 0.0, 2.0, 1.0, false, dev::Unit::Number, {} },
} };
constexpr dev::AudioOps kOps {
	.stateBytes = sizeof(BodyDevice),
	.stateAlign = alignof(BodyDevice),
	.construct = [](void* s) { instances().push_back(new (s) BodyDevice {}); },
	.destruct =
	    [](void* s) {
		    auto& v = instances();
		    v.erase(std::remove(v.begin(), v.end(), static_cast<BodyDevice*>(s)), v.end());
		    at(s).~BodyDevice();
	    },
	.prepare = [](void*, double, int) {},
	.reset = [](void*) {},
	.setSlot = nullptr,
	.setFields = [](void*, const float*, size_t) {},
	.processStereo = [](void*, float*, float*, int) {},
};
const dev::Descriptor kDesc {
	.traits = { .tag = "bodyT", .name = "Body T", .hasCard = false, .hasExpanded = false, .perVoiceControl = -1 },
	.params = kParams,
	.outputs = {},
	.audio = &kOps,
	.body = &kBodyOps,
};
const dev::Descriptor* find(void*, const char* tag) {
	return dev::sameTag(tag, kDesc.traits.tag) ? &kDesc : nullptr;
}
const dev::Catalogue kCatalogue { nullptr, &find };
const dev::Descriptor* findNothing(void*, const char*) { return nullptr; }
const dev::Catalogue kEmptyCatalogue { nullptr, &findNothing };

struct Holder {
	void* storage = nullptr;
	explicit Holder(const dev::Catalogue& catalogue = kCatalogue) {
		const dev::AudioOps& ops = fr::kAudioOps;
		storage = ::operator new(ops.stateBytes, std::align_val_t(ops.stateAlign));
		ops.construct(storage);
		fr::kContainerOps.adopt(storage, catalogue);
		fr::kContainerOps.setVoices(storage, 2);
		ops.prepare(storage, 48000.0, 256);
	}
	~Holder() {
		fr::kAudioOps.destruct(storage);
		::operator delete(storage, std::align_val_t(fr::kAudioOps.stateAlign));
	}
	Holder(const Holder&) = delete;
	Holder& operator=(const Holder&) = delete;
	feathers::rack::RackBridge* bridge(size_t lane) { return fr::laneOf(storage, lane)->bridge(); }
	DeviceInstanceId seat(size_t lane, const std::vector<uint8_t>& body) {
		const DeviceInstanceId id = bridge(lane)->addDeviceWithBody(kDesc.traits.tag, body.data(), body.size());
		bridge(lane)->drain();
		return id;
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
};

std::vector<uint8_t> payloadOf(size_t bytes, uint8_t seed) {
	std::vector<uint8_t> v(bytes);
	std::memcpy(v.data(), "BODY", 4);
	for (size_t i = 4; i < bytes; ++i) {
		v[i] = static_cast<uint8_t>((i * 2654435761u) >> 13) ^ seed;
	}
	return v;
}

bool holdsPayload(const std::vector<uint8_t>& want) {
	for (const BodyDevice* d : instances()) {
		if (d->payload == want) {
			return true;
		}
	}
	return false;
}

double ms(std::chrono::steady_clock::time_point a) {
	return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - a).count();
}

} // namespace

TEST_CASE("a body in an FM lane's device rides the holder's bundle through a save and a load, and its size is the lane document's, not the raw bytes'") {
	const std::vector<uint8_t> body = payloadOf(size_t { 2 } * 1000 * 1000, 7);
	std::vector<uint8_t> bundle;
	{
		Holder h;
		const DeviceInstanceId id = h.seat(0, body);
		REQUIRE(id != kNoInstance);
		REQUIRE(holdsPayload(body));
		const auto t0 = std::chrono::steady_clock::now();
		REQUIRE(h.save(&bundle));
		std::printf("SAVE 2 MB body: bundle %zu bytes (%.2fx raw), %.1f ms\n", bundle.size(), static_cast<double>(bundle.size()) / static_cast<double>(body.size()), ms(t0));
	}
	REQUIRE(holdsPayload(body) == false); // the first holder is gone, and its devices with it
	Holder fresh;
	const auto t0 = std::chrono::steady_clock::now();
	REQUIRE(fresh.load(bundle));
	std::printf("LOAD 2 MB body: %.1f ms\n", ms(t0));
	CHECK(holdsPayload(body)); // THE BODY CAME BACK, BYTE FOR BYTE, into the device the lane rebuilt
	std::vector<uint8_t> again;
	REQUIRE(fresh.save(&again));
	CHECK(again == bundle); // and a second save writes the same bundle
	CHECK(bundle.size() > body.size());
}

TEST_CASE("the lane's body cap: where a save stops writing, and what it answers") {
	for (const size_t mb : { size_t { 8 }, size_t { 16 }, size_t { 22 }, size_t { 23 }, size_t { 24 }, size_t { 25 }, size_t { 31 } }) {
		const std::vector<uint8_t> body = payloadOf(mb * 1000 * 1000, 3);
		Holder h;
		const DeviceInstanceId id = h.seat(0, body);
		std::vector<uint8_t> bundle;
		const auto t0 = std::chrono::steady_clock::now();
		const bool ok = id != kNoInstance && h.save(&bundle);
		std::printf("CAP %2zu MB raw body: seated %d, save %s, bundle %zu bytes, %.0f ms\n", mb, id != kNoInstance ? 1 : 0, ok ? "ok" : "REFUSED", bundle.size(), ms(t0));
	}
	// A RAW BODY OF 2 MB IS WELL INSIDE.
	Holder h;
	REQUIRE(h.seat(0, payloadOf(size_t { 2 } * 1000 * 1000, 1)) != kNoInstance);
	std::vector<uint8_t> bundle;
	CHECK(h.save(&bundle));
}

TEST_CASE("a body the device refuses: the device is kept, its bytes are carried unchanged and reported, and the rest of the lane loads") {
	std::vector<uint8_t> bad(5000, 0xC7); // no magic: the device's loadState says no
	std::vector<uint8_t> good = payloadOf(40000, 9);
	std::vector<uint8_t> bundle;
	DeviceInstanceId badId = kNoInstance;
	{
		Holder h;
		badId = h.seat(0, bad);
		const DeviceInstanceId goodId = h.seat(1, good);
		REQUIRE(badId != kNoInstance);
		REQUIRE(goodId != kNoInstance);
		std::printf("REFUSED at seat: bodyRefusalOf = %s; lane 0 length %zu\n", h.bridge(0)->bodyRefusalOf(badId) != nullptr ? h.bridge(0)->bodyRefusalOf(badId)->c_str() : "(none)", h.bridge(0)->chainLength());
		REQUIRE(h.save(&bundle));
	}
	Holder fresh;
	const bool ok = fresh.load(bundle);
	std::printf("LOAD of a bundle holding a refused body: loadState %s; lane 0 length %zu, lane 1 length %zu, good body restored %d\n", ok ? "true" : "FALSE",
	            fresh.bridge(0)->chainLength(), fresh.bridge(1)->chainLength(), holdsPayload(good) ? 1 : 0);
	CHECK(ok);
	CHECK(fresh.bridge(0)->chainLength() == 1); // the device is kept, not dropped
	CHECK(holdsPayload(good));                  // and the other lane's device took its body
	const DeviceInstanceId keptId = fresh.bridge(0)->deviceAtPosition(0);
	REQUIRE(keptId != kNoInstance);
	CHECK(fresh.bridge(0)->bodyRefusalOf(keptId) != nullptr); // reported
	std::vector<uint8_t> again;
	REQUIRE(fresh.save(&again));
	CHECK(again == bundle); // the refused bytes are carried: a save writes the bundle it read
}

TEST_CASE("a refused inner body is carried through a restart of the engine byte for byte, twice, and the lane's other device still has its own") {
	std::vector<uint8_t> bad(5000, 0xC7);
	std::vector<uint8_t> good = payloadOf(40000, 9);
	std::vector<uint8_t> bundle;
	{
		Holder h;
		REQUIRE(h.seat(0, bad) != kNoInstance);
		REQUIRE(h.seat(1, good) != kNoInstance);
		REQUIRE(h.save(&bundle));
	}
	Holder fresh;
	REQUIRE(fresh.load(bundle));
	for (const double rate : { 44100.0, 96000.0 }) {
		fr::kAudioOps.prepare(fresh.storage, rate, 256);
		std::vector<uint8_t> again;
		REQUIRE(fresh.save(&again));
		CHECK(again == bundle);
		CHECK(holdsPayload(good));
		CHECK(fresh.bridge(0)->bodyRefusalOf(fresh.bridge(0)->deviceAtPosition(0)) != nullptr);
	}
}

TEST_CASE("devices this build lacks in two lanes of an FM rack body are two notes, in lane order, each led by its lane's letter, taken once") {
	std::vector<uint8_t> bundle;
	{
		Holder h;
		REQUIRE(h.seat(1, payloadOf(300, 3)) != kNoInstance);
		REQUIRE(h.seat(3, payloadOf(300, 4)) != kNoInstance);
		REQUIRE(h.save(&bundle));
	}
	Holder fresh(kEmptyCatalogue); // a build that has no device by that tag
	REQUIRE(fresh.load(bundle));
	const std::vector<std::string> notes = fr::takeLoadNotes(fresh.storage);
	REQUIRE(notes.size() == 2);
	CHECK(notes[0] == "Lane B: Loaded with changes: 'bodyT' is not a device this build has (kept in its place)");
	CHECK(notes[1] == "Lane D: Loaded with changes: 'bodyT' is not a device this build has (kept in its place)");
	CHECK(fr::takeLoadNotes(fresh.storage).empty());
}
