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

// THE WAVETABLE'S USER TABLE: an import from a WAV on the message thread, its refusals, the body it is saved as, its publication to the audio thread and the freeing of what it replaces. Every figure is
// restated here (the decoded samples, the DC and scale, the byte layout); the test WAVs are written into the build tree.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"
#include "test_heap.h"

#include "dsp/fm_voice.h"
#include "dsp/wavetable_builtin.h"
#include "fx/fmrack/fm_rack_types.h"
#include "oscillator_wavetable.h"
#include "fx/wavetable/wavetable_user.h"
#include "rack/fragment.h"
#include "rack/inner_chain.h"
#include "rack/rack_bridge.h"
#include "rack/rack_engine.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <new>
#include <string>
#include <vector>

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
void operator delete(void* p) noexcept {
	if (gArmed) {
		++gAllocs; // a free on the audio road counts as an allocation event too
	}
	feathers::test::heapFree(p);
}
void operator delete[](void* p) noexcept { operator delete(p); }
void operator delete(void* p, std::size_t) noexcept { operator delete(p); }
void operator delete[](void* p, std::size_t) noexcept { operator delete(p); }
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
void operator delete(void* p, std::align_val_t) noexcept { operator delete(p); }
void operator delete(void* p, std::size_t, std::align_val_t) noexcept { operator delete(p); }
#pragma GCC diagnostic pop
// THE NOTHROW FORMS, forwarded to the replacements above, so a nothrow allocation (std::stable_sort's buffer) is counted and
// freed by its own pair under ASan too.
#include "nothrow_new_forwarding.h"

namespace {

namespace fr = feathers::fx::fmrack;
namespace wtd = feathers::tests::wtd;
namespace fmx = feathers::fmx;
namespace dev = feathers::device;
namespace fs = std::filesystem;
using feathers::DeviceInstanceId;
using feathers::kNoInstance;

constexpr double kRate = 48000.0;
constexpr int kFrame = 2048;
constexpr double kPi = 3.14159265358979323846;

const dev::Descriptor* find(void*, const char* tag) { return dev::sameTag(tag, wtd::kTraits.tag) ? &wtd::kDescriptor : nullptr; }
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
		const fr::Row row = fr::rowOf(s);
		ops.setFields(storage, row.data(), row.size());
	}
	~Holder() {
		fr::kAudioOps.destruct(storage);
		::operator delete(storage, std::align_val_t(fr::kAudioOps.stateAlign));
	}
	Holder(const Holder&) = delete;
	Holder& operator=(const Holder&) = delete;
	feathers::rack::RackBridge* bridge(size_t lane) const { return fr::laneOf(storage, lane)->bridge(); }
	DeviceInstanceId seat(size_t lane, const wtd::Settings& s, const std::vector<uint8_t>* body = nullptr) {
		auto* b = bridge(lane);
		const DeviceInstanceId id = body != nullptr ? b->addDeviceWithBody(wtd::kTraits.tag, body->data(), body->size()) : b->addDevice(wtd::kTraits.tag);
		REQUIRE(id != kNoInstance);
		// THESE FIXTURES PIN THE TABLE AS IMPORTED (the kernel's raw read is their oracle): the frame levelling, on by default in the device, is off here; its own cases are in test_wavetable_norm.
		wtd::Row row = wtd::rowOf(s);
		row[static_cast<size_t>(wtd::Param::FrameNorm)] = 0.0f;
		for (size_t i = 0; i < row.size(); ++i) {
			b->setField(id, i, row[i]);
		}
		b->drain();
		return id;
	}
	/// THE DEVICE'S OWN STORAGE (the editor's handle for the import API).
	void* deviceStorage(size_t lane, size_t position = 0) const {
		feathers::rack::RackEngine& e = fr::laneOf(storage, lane)->engine();
		const size_t at = e.deviceAtPosition(position);
		REQUIRE(at != feathers::rack::RackEngine::kNoSlot);
		return e.slotAtLane(at).storage.get();
	}
	std::vector<float> play(size_t voice, float pitch, int total, int cut, bool startNote = true, bool count = false) {
		if (startNote) {
			fr::kAudioOps.resetVoice(storage, voice);
		}
		std::vector<float> l(static_cast<size_t>(total), 0.0f), r(static_cast<size_t>(total), 0.0f);
		dev::NoteContext note;
		note.pitchSemitones = pitch;
		note.gate = true;
		for (int at = 0; at < total; at += cut) {
			const int n = std::min(cut, total - at);
			gArmed = count;
			fr::kAudioOps.beginPerVoiceBlock(storage);
			fr::kAudioOps.processVoice(storage, voice, l.data() + at, r.data() + at, n, note);
			gArmed = false;
		}
		return l;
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

double hzOf(float pitch) { return 440.0 * std::exp2((static_cast<double>(pitch) - 69.0) / 12.0); }

wtd::Settings importedSettings(float position = 0.0f) {
	wtd::Settings s;
	s.table = wtd::kImportedTable;
	s.position = position;
	return s;
}

/// THE KERNEL'S EXPECTATION for lane A reading `set` at `position`.
std::vector<float> kernelOf(const feathers::TableSet* set, float position, float pitch, int total, int swapAt = -1, const feathers::TableSet* swapTo = nullptr) {
	fmx::Controls c;
	for (fmx::SlotControls& s : c.slot) {
		s = feathers::fx::fmsource::offSlot();
	}
	const auto slot = [&](const feathers::TableSet* t) {
		fmx::SlotControls a;
		a.kind = fmx::Kind::Table;
		a.table = t;
		a.tableSerial = t != nullptr ? t->buildSerial() : 0;
		a.position = position;
		a.level = 1.0f;
		return a;
	};
	c.slot[0] = slot(set);
	c.master = 1.0f;
	fmx::Voice v;
	v.setSampleRate(kRate);
	v.reset();
	v.setControls(c);
	v.noteOn(hzOf(pitch), feathers::fx::fmsource::noiseSeedFor(0, pitch));
	std::vector<float> out(static_cast<size_t>(total));
	for (int at = 0; at < total; at += fmx::kMaxHost) {
		if (swapTo != nullptr && at == swapAt) {
			c.slot[0] = slot(swapTo);
			v.setControls(c);
		}
		v.renderMono(out.data() + at, fmx::kMaxHost);
	}
	return out;
}

double maxDiff(const std::vector<float>& a, const std::vector<float>& b, size_t from = 0) {
	REQUIRE(a.size() == b.size());
	double d = 0.0;
	for (size_t i = from; i < a.size(); ++i) {
		d = std::max(d, std::fabs(static_cast<double>(a[i]) - static_cast<double>(b[i])));
	}
	return d;
}

//--------------------------------------------------------------------------------------------------//
// THE TEST SIGNAL AND THE WAV WRITER.

/// Frame `f` of `frames`: partials 1..20 at 0.2 / k with a phase per frame, and a DC of `dc`. Peak under one for dc 0.1.
std::vector<double> signal(int frames, double dc, double gain = 1.0) {
	std::vector<double> x(static_cast<size_t>(frames) * kFrame);
	for (int f = 0; f < frames; ++f) {
		for (int n = 0; n < kFrame; ++n) {
			double v = dc;
			for (int k = 1; k <= 20; ++k) {
				v += 0.2 / k * std::sin(2.0 * kPi * k * n / kFrame + 0.7 * f + 0.3 * k);
			}
			x[static_cast<size_t>(f) * kFrame + static_cast<size_t>(n)] = gain * v;
		}
	}
	return x;
}

void put16(std::vector<uint8_t>& v, uint32_t x) {
	v.push_back(static_cast<uint8_t>(x & 0xFF));
	v.push_back(static_cast<uint8_t>((x >> 8) & 0xFF));
}
void put32(std::vector<uint8_t>& v, uint32_t x) {
	put16(v, x & 0xFFFF);
	put16(v, x >> 16);
}
void putId(std::vector<uint8_t>& v, const char* id) { v.insert(v.end(), id, id + 4); }

struct WavSpec {
	int tag = 1;      // 1 PCM, 3 float, 6 a-law
	int bits = 16;
	int channels = 1;
	std::string clm;  // a `clm ` chunk's text, none if empty
};

/// A WAV of `samples` (interleaved, -1..1) and the floats a reader should decode from it (what the encoding makes of them).
std::vector<uint8_t> wavOf(const WavSpec& w, const std::vector<double>& samples, std::vector<float>* decoded = nullptr) {
	std::vector<uint8_t> data;
	if (decoded != nullptr) {
		decoded->clear();
	}
	for (double x : samples) {
		float d = 0.0f;
		if (w.tag == 3) {
			const float f = static_cast<float>(x);
			uint32_t b;
			std::memcpy(&b, &f, 4);
			put32(data, b);
			d = f;
		}
		else if (w.bits == 16) {
			const long v = std::lrint(std::clamp(x, -1.0, 1.0) * 32767.0);
			put16(data, static_cast<uint32_t>(v) & 0xFFFFu);
			d = static_cast<float>(static_cast<double>(v) / 32768.0);
		}
		else if (w.bits == 24) {
			const long v = std::lrint(std::clamp(x, -1.0, 1.0) * 8388607.0);
			data.push_back(static_cast<uint8_t>(v & 0xFF));
			data.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
			data.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
			d = static_cast<float>(static_cast<double>(v) / 8388608.0);
		}
		else { // 8-bit, a-law tag: any byte
			data.push_back(static_cast<uint8_t>(static_cast<int>(x * 100.0) + 128));
		}
		if (decoded != nullptr) {
			decoded->push_back(d);
		}
	}
	std::vector<uint8_t> out;
	putId(out, "RIFF");
	put32(out, 0);
	putId(out, "WAVE");
	putId(out, "fmt ");
	put32(out, 16);
	put16(out, static_cast<uint32_t>(w.tag));
	put16(out, static_cast<uint32_t>(w.channels));
	put32(out, 44100);
	put32(out, static_cast<uint32_t>(44100 * w.channels * w.bits / 8));
	put16(out, static_cast<uint32_t>(w.channels * w.bits / 8));
	put16(out, static_cast<uint32_t>(w.bits));
	if (!w.clm.empty()) {
		putId(out, "clm ");
		put32(out, static_cast<uint32_t>(w.clm.size()));
		out.insert(out.end(), w.clm.begin(), w.clm.end());
		if (w.clm.size() % 2 != 0) {
			out.push_back(0);
		}
	}
	putId(out, "data");
	put32(out, static_cast<uint32_t>(data.size()));
	out.insert(out.end(), data.begin(), data.end());
	const uint32_t riff = static_cast<uint32_t>(out.size() - 8);
	out[4] = static_cast<uint8_t>(riff & 0xFF);
	out[5] = static_cast<uint8_t>((riff >> 8) & 0xFF);
	out[6] = static_cast<uint8_t>((riff >> 16) & 0xFF);
	out[7] = static_cast<uint8_t>((riff >> 24) & 0xFF);
	return out;
}

/// WHERE THE TEST FILES GO: a directory in the build tree.
std::string scratch(const char* name) {
	const fs::path dir = fs::path(FEATHERS_TEST_TMP) / "wavetable_import_scratch";
	fs::create_directories(dir);
	return (dir / name).string();
}
std::string write(const char* name, const std::vector<uint8_t>& bytes) {
	const std::string p = scratch(name);
	std::ofstream f(p, std::ios::binary | std::ios::trunc);
	f.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
	return p;
}

/// THE SOURCE A TABLE IS EXPECTED TO HOLD: each frame less its mean (as float, the way the import does it).
std::vector<float> dcRemoved(const std::vector<float>& x, int frames) {
	std::vector<float> y = x;
	for (int f = 0; f < frames; ++f) {
		double mean = 0.0;
		for (int n = 0; n < kFrame; ++n) {
			mean += static_cast<double>(x[static_cast<size_t>(f) * kFrame + static_cast<size_t>(n)]);
		}
		const float m = static_cast<float>(mean / kFrame);
		for (int n = 0; n < kFrame; ++n) {
			y[static_cast<size_t>(f) * kFrame + static_cast<size_t>(n)] -= m;
		}
	}
	return y;
}

bool sourceIs(void* dev, const std::vector<float>& want, double tol) {
	const std::vector<float>* got = wtd::importedSourceForTest(dev);
	if (got == nullptr || got->size() != want.size()) {
		return false;
	}
	for (size_t i = 0; i < want.size(); ++i) {
		if (std::fabs((*got)[i] - want[i]) > tol) {
			return false;
		}
	}
	return true;
}

/// THE BUILT TABLE'S FRAME 0 AGAINST THE SOURCE: mip 0 has 4096 points over the source's 2048, and holds every partial the source does (the test signal stops at 20), so its even points are the source's.
double frameZeroGap(void* dev, const std::vector<float>& want) {
	const feathers::TableSet* t = wtd::importedSetForTest(dev);
	REQUIRE(t != nullptr);
	double d = 0.0;
	for (int n = 0; n < kFrame; ++n) {
		d = std::max(d, std::fabs(static_cast<double>(t->row(0, 0)[2 * n]) - static_cast<double>(want[static_cast<size_t>(n)])));
	}
	return d;
}

} // namespace

TEST_CASE("import: PCM 16, PCM 24, float, mono, a stereo file's left, one frame, 256 frames and a clm chunk of 2048 are all taken, DC out, the built table's frame 0 the source") {
	struct Case {
		const char* name;
		WavSpec spec;
		int frames;
	};
	const Case cases[] = {
		{ "pcm16.wav", { 1, 16, 1, "" }, 3 },   { "pcm24.wav", { 1, 24, 1, "" }, 2 },          { "float.wav", { 3, 32, 1, "" }, 2 },
		{ "stereo.wav", { 1, 16, 2, "" }, 2 }, { "one.wav", { 1, 16, 1, "" }, 1 },            { "max.wav", { 1, 16, 1, "" }, 256 },
		{ "clm.wav", { 1, 16, 1, "<!>2048 20000000" }, 2 },
	};
	Holder h;
	h.seat(0, importedSettings());
	void* dev = h.deviceStorage(0);
	for (const Case& c : cases) {
		INFO(c.name);
		const std::vector<double> x = signal(c.frames, 0.1);
		std::vector<double> interleaved;
		if (c.spec.channels == 2) {
			for (double v : x) {
				interleaved.push_back(v);
				interleaved.push_back(-0.5 * v); // a right channel that is not the left
			}
		}
		else {
			interleaved = x;
		}
		std::vector<float> decoded;
		const std::vector<uint8_t> bytes = wavOf(c.spec, interleaved, &decoded);
		std::vector<float> left;
		for (size_t i = 0; i < decoded.size(); i += static_cast<size_t>(c.spec.channels)) {
			left.push_back(decoded[i]);
		}
		const std::string path = write(c.name, bytes);
		const wtd::ImportResult r = wtd::importFile(dev, path.c_str());
		REQUIRE(r.ok);
		CHECK(r.frames == c.frames);
		CHECK(r.tookLeft == (c.spec.channels == 2));
		CHECK_FALSE(r.scaledDown);
		CHECK(std::string(wtd::importedName(dev)) == c.name); // the file's name, no path
		CHECK(wtd::hasImported(dev));
		const std::vector<float> want = dcRemoved(left, c.frames);
		CHECK(sourceIs(dev, want, 2e-7));
		CHECK(frameZeroGap(dev, want) < 3e-4);
		CHECK(wtd::importedSetForTest(dev)->frames() == c.frames);
	}
}

TEST_CASE("import: each refusal says why, names no path, and leaves the table that was there") {
	Holder h;
	h.seat(0, importedSettings());
	void* dev = h.deviceStorage(0);
	const std::vector<double> good = signal(2, 0.05);
	std::vector<float> decoded;
	REQUIRE(wtd::importFile(dev, write("keep.wav", wavOf({ 1, 16, 1, "" }, good, &decoded)).c_str()).ok);
	const std::vector<float> keep = dcRemoved(decoded, 2);
	struct Refusal {
		const char* name;
		std::vector<uint8_t> bytes;
		const char* message;
	};
	const WavSpec pcm { 1, 16, 1, "" };
	const std::vector<Refusal> refusals = {
		{ "odd.wav", wavOf(pcm, std::vector<double>(2049, 0.1)), "2049 samples is not a whole number of 2048-sample frames" },
		{ "many.wav", wavOf(pcm, std::vector<double>(257 * 2048, 0.1)), "257 frames is more than the 256 a table can hold" },
		{ "clm.wav", wavOf({ 1, 16, 1, "<!>1024 20000000" }, std::vector<double>(2048, 0.1)), "the file declares a frame size of 1024, not 2048" },
		{ "empty.wav", {}, "the file is empty" },
		{ "junk.wav", std::vector<uint8_t>(500, 0x5A), "the file is not a WAV file" },
		{ "alaw.wav", wavOf({ 6, 8, 1, "" }, std::vector<double>(2048, 0.1)), "compressed WAV files are not supported: use PCM or float samples" },
		{ "three.wav", wavOf({ 1, 16, 3, "" }, std::vector<double>(3 * 2048, 0.1)), "3 channels are not supported: use a mono or stereo file" },
		{ "none.wav", wavOf(pcm, {}), "the file holds no samples" },
	};
	for (const Refusal& r : refusals) {
		INFO(r.name);
		const wtd::ImportResult res = wtd::importFile(dev, write(r.name, r.bytes).c_str());
		CHECK_FALSE(res.ok);
		CHECK(res.message == r.message);
		CHECK(res.message.find('/') == std::string::npos);
		CHECK(res.message.find(FEATHERS_TEST_TMP) == std::string::npos);
		CHECK(std::string(wtd::importedName(dev)) == "keep.wav"); // the table that was there stands
		CHECK(sourceIs(dev, keep, 2e-7));
	}
	// A FILE THAT DOES NOT EXIST, and a path that names nothing.
	CHECK_FALSE(wtd::importFile(dev, scratch("missing.wav").c_str()).ok);
	CHECK_FALSE(wtd::importFile(dev, "").ok);
	CHECK(sourceIs(dev, keep, 2e-7));
}

TEST_CASE("import: a file over the size bound is refused before it is read or decoded") {
	Holder h;
	h.seat(0, importedSettings());
	void* dev = h.deviceStorage(0);
	// A HEADER THAT WOULD DECODE (a whole-frame mono 16-bit file) followed by padding past the bound: were the decoder to run it would accept the first 2048 samples.
	std::vector<uint8_t> bytes = wavOf({ 1, 16, 1, "" }, std::vector<double>(2048, 0.1));
	bytes.resize(wtd::kMaxImportFileBytes + 1, 0);
	const long before = wtd::wavDecodesForTest();
	const wtd::ImportResult r = wtd::importFile(dev, write("big.wav", bytes).c_str());
	CHECK_FALSE(r.ok);
	CHECK(r.message == "the file is larger than a 256-frame table can be");
	CHECK(wtd::wavDecodesForTest() == before); // the decoder never ran
	CHECK_FALSE(wtd::hasImported(dev));
	// AT THE BOUND IT IS NOT REFUSED FOR ITS SIZE (and the decoder runs).
	bytes.resize(wtd::kMaxImportFileBytes);
	const wtd::ImportResult atBound = wtd::importFile(dev, write("bound.wav", bytes).c_str());
	CHECK(atBound.message.find("larger") == std::string::npos);
	CHECK(wtd::wavDecodesForTest() == before + 1);
	// THE LARGEST LEGAL FILE (256 frames, stereo float) is inside the bound.
	CHECK(wavOf({ 3, 32, 2, "" }, std::vector<double>(static_cast<size_t>(256) * 2048 * 2, 0.1)).size() <= wtd::kMaxImportFileBytes);
}

TEST_CASE("import: a peak above one scales the whole table down once; a peak under one is left alone") {
	Holder h;
	h.seat(0, importedSettings());
	void* dev = h.deviceStorage(0);
	const std::vector<double> loud = signal(2, 0.0, 2.5); // float samples above one
	std::vector<float> decoded;
	const wtd::ImportResult r = wtd::importFile(dev, write("loud.wav", wavOf({ 3, 32, 1, "" }, loud, &decoded)).c_str());
	REQUIRE(r.ok);
	CHECK(r.scaledDown);
	const std::vector<float> flat = dcRemoved(decoded, 2);
	float peak = 0.0f;
	for (float v : flat) {
		peak = std::max(peak, std::fabs(v));
	}
	REQUIRE(peak > 1.0f);
	const float scale = (1.0f - 1.0f / 1048576.0f) / peak;
	std::vector<float> want = flat;
	for (float& v : want) {
		v *= scale; // one factor for every frame
	}
	CHECK(sourceIs(dev, want, 1e-6));
	CHECK_FALSE(wtd::importedSetForTest(dev)->scaledDown()); // scaled once, not again by the builder
	// a quiet one
	const wtd::ImportResult q = wtd::importFile(dev, write("quiet.wav", wavOf({ 1, 16, 1, "" }, signal(1, 0.0, 0.5))).c_str());
	REQUIRE(q.ok);
	CHECK_FALSE(q.scaledDown);
}

TEST_CASE("import: saved and loaded into a fresh instance in an FM lane, the table renders bit for bit, and the body is the size the layout predicts") {
	std::vector<uint8_t> bundle;
	std::vector<float> first;
	const std::vector<double> x = signal(4, 0.2);
	std::vector<float> decoded;
	const std::vector<uint8_t> file = wavOf({ 1, 24, 1, "" }, x, &decoded);
	{
		Holder h;
		h.seat(0, importedSettings(0.4f));
		void* dev = h.deviceStorage(0);
		REQUIRE(wtd::importFile(dev, write("round.wav", file).c_str()).ok);
		first = h.play(0, 57.0f, 2048, 64);
		// THE BODY: a header of 80 bytes and the source as float32.
		std::vector<uint8_t> body;
		const dev::ByteSink sink { &body, [](void* ctx, const uint8_t* d, size_t n) {
			                          auto* v = static_cast<std::vector<uint8_t>*>(ctx);
			                          v->insert(v->end(), d, d + n);
		                          } };
		REQUIRE(wtd::kBodyOps.saveState(dev, sink));
		CHECK(body.size() == 80 + 4 * 2048 * 4);
		CHECK(wtd::kBodyHeaderBytes == 80);
		CHECK(std::memcmp(body.data(), "WTBL", 4) == 0);
		CHECK(body[8] == 4); // the frame count, little endian
		CHECK(body[12 + 1] == 8); // 2048 = 0x0800
		CHECK(std::string(reinterpret_cast<const char*>(body.data() + 16)) == "round.wav");
		CHECK(wtd::kMaxBodyBytes == 80 + 256 * 2048 * 4);
		REQUIRE(h.save(&bundle));
		// THE SOUND IS THE KERNEL'S, reading the imported set.
		const std::vector<float> want = kernelOf(wtd::importedSetForTest(dev), 0.4f, 57.0f, 2048);
		CHECK(maxDiff(first, want) < 1e-5);
		CHECK(maxDiff(first, std::vector<float>(first.size(), 0.0f)) > 0.05);
	}
	Holder fresh;
	REQUIRE(fresh.load(bundle));
	void* dev = fresh.deviceStorage(0);
	REQUIRE(wtd::hasImported(dev));
	CHECK(std::string(wtd::importedName(dev)) == "round.wav");
	const std::vector<float> again = fresh.play(0, 57.0f, 2048, 64);
	CHECK(std::memcmp(first.data(), again.data(), first.size() * sizeof(float)) == 0); // BIT FOR BIT
	std::vector<uint8_t> bundle2;
	REQUIRE(fresh.save(&bundle2));
	CHECK(bundle2 == bundle);
}

TEST_CASE("import: a body the device refuses leaves it on silence with the reason, its bytes carried, and refuses every damaged header") {
	// THE GOOD BODY to damage.
	std::vector<uint8_t> good;
	{
		Holder h;
		h.seat(0, importedSettings());
		void* dev = h.deviceStorage(0);
		REQUIRE(wtd::importFrames(dev, std::vector<float>(2048 * 2, 0.0f).data(), 2, "z").ok);
		const dev::ByteSink sink { &good, [](void* ctx, const uint8_t* d, size_t n) {
			                          auto* v = static_cast<std::vector<uint8_t>*>(ctx);
			                          v->insert(v->end(), d, d + n);
		                          } };
		REQUIRE(wtd::kBodyOps.saveState(dev, sink));
	}
	REQUIRE(good.size() == 80 + 2 * 2048 * 4);
	Holder h;
	h.seat(0, importedSettings());
	void* dev = h.deviceStorage(0);
	const auto damaged = [&](const char* what, const std::function<void(std::vector<uint8_t>&)>& edit) {
		std::vector<uint8_t> b = good;
		edit(b);
		INFO(what);
		CHECK_FALSE(wtd::kBodyOps.loadState(dev, b.data(), b.size()));
		CHECK_FALSE(wtd::hasImported(dev));
		CHECK(wtd::unavailableReason(dev).find("The saved table could not be read") == 0);
	};
	damaged("magic", [](auto& b) { b[0] = 'X'; });
	damaged("version", [](auto& b) { b[4] = 9; });
	damaged("frame size", [](auto& b) { b[13] = 4; });
	damaged("zero frames", [](auto& b) { b[8] = 0; });
	damaged("257 frames", [](auto& b) { b[8] = 1; b[9] = 1; });
	damaged("length", [](auto& b) { b.pop_back(); });
	damaged("short", [](auto& b) { b.resize(40); });
	damaged("name", [](auto& b) { b[16 + 63] = 'x'; });
	damaged("not a number", [](auto& b) { b[80 + 3] = 0x7F; b[80 + 2] = 0xC0; });
	// THE ROAD A LANE TAKES (the existing one): the device stays in its lane with no instance running, so the lane is silent, the host reports the refusal, and the bytes are carried.
	std::vector<uint8_t> bad = good;
	bad[0] = 'X';
	std::vector<uint8_t> bundle;
	{
		Holder k;
		const DeviceInstanceId id = k.seat(0, importedSettings(), &bad);
		REQUIRE(id != kNoInstance);
		CHECK(k.bridge(0)->bodyRefusalOf(id) != nullptr);
		const std::vector<float> silent = k.play(0, 57.0f, 1024, 64);
		bool zero = true;
		for (float v : silent) {
			zero = zero && v == 0.0f;
		}
		CHECK(zero);
		REQUIRE(k.save(&bundle));
	}
	Holder fresh;
	REQUIRE(fresh.load(bundle));
	CHECK(fresh.bridge(0)->chainLength() == 1);
	std::vector<uint8_t> again;
	REQUIRE(fresh.save(&again));
	CHECK(again == bundle);
}

TEST_CASE("import: Imported with no table is exact silence and says why; with one it sounds, and clearing it goes quiet again") {
	Holder h;
	h.seat(0, importedSettings());
	void* dev = h.deviceStorage(0);
	CHECK(wtd::unavailableReason(dev).find("No table has been imported") == 0);
	const std::vector<float> none = h.play(0, 57.0f, 1024, 64);
	CHECK(std::all_of(none.begin(), none.end(), [](float v) { return v == 0.0f; }));
	const std::vector<double> one = signal(1, 0.0);
	const std::vector<float> oneF(one.begin(), one.end());
	REQUIRE(wtd::importFrames(dev, oneF.data(), 1, "p").ok);
	CHECK(wtd::unavailableReason(dev).empty());
	CHECK(wtd::positionReason(dev, wtd::kImportedTable).find("one frame") != std::string::npos);
	const std::vector<float> some = h.play(0, 57.0f, 1024, 64);
	CHECK(maxDiff(some, none) > 0.05);
	wtd::clearImported(dev);
	CHECK_FALSE(wtd::hasImported(dev));
	const std::vector<float> gone = h.play(0, 57.0f, 1024, 64);
	CHECK(std::all_of(gone.begin(), gone.end(), [](float v) { return v == 0.0f; }));
}

TEST_CASE("import: a swap under held notes is a jump, allocates and frees nothing on the audio road, and frees the old table only after a drain, on the message thread") {
	Holder h;
	h.seat(0, importedSettings(0.3f));
	void* dev = h.deviceStorage(0);
	const long live0 = wtd::UserSlot::liveForTest();
	const long freed0 = wtd::UserSlot::freedForTest();
	const std::vector<float> a = [] { std::vector<float> v(2048 * 3); const auto s = signal(3, 0.0); for (size_t i = 0; i < v.size(); ++i) { v[i] = static_cast<float>(s[i]); } return v; }();
	const std::vector<float> b = [] { std::vector<float> v(2048 * 3); const auto s = signal(3, 0.0, 0.6); for (size_t i = 0; i < v.size(); ++i) { v[i] = static_cast<float>(s[(i * 7) % s.size()]); } return v; }();
	REQUIRE(wtd::importFrames(dev, a.data(), 3, "a").ok);
	const feathers::TableSet* setA = wtd::importedSetForTest(dev);
	CHECK(wtd::UserSlot::liveForTest() == live0 + 1);
	(void)h.play(0, 57.0f, 128, 64); // the drain takes A into use
	CHECK(wtd::adoptedTable(dev) == setA);
	std::vector<float> first = h.play(0, 57.0f, 512, 64, true, true);
	// B IS POSTED: A is still the one in use, and nothing has been freed.
	REQUIRE(wtd::importFrames(dev, b.data(), 3, "b").ok);
	const feathers::TableSet* setB = wtd::importedSetForTest(dev);
	CHECK(setB != setA);
	CHECK(wtd::adoptedTable(dev) == setA);
	CHECK(wtd::UserSlot::freedForTest() == freed0);
	CHECK(wtd::UserSlot::liveForTest() == live0 + 2);
	CHECK(setA->frames() == 3); // still readable
	// THE DRAIN adopts B (the audio road allocates and frees nothing), and A is parked, not freed.
	gAllocs = 0;
	std::vector<float> second = h.play(0, 57.0f, 512, 64, false, true);
	CHECK(gAllocs == 0);
	CHECK(wtd::adoptedTable(dev) == setB);
	CHECK(wtd::UserSlot::freedForTest() == freed0);
	CHECK(wtd::UserSlot::liveForTest() == live0 + 2);
	// THE JUMP: table A for 512 samples, then B at once (read while A still stands: the next post frees it).
	first.insert(first.end(), second.begin(), second.end());
	const std::vector<float> want = kernelOf(setA, 0.3f, 57.0f, 1024, 512, setB);
	CHECK(maxDiff(first, want) < 1e-5);
	CHECK(maxDiff(first, kernelOf(setA, 0.3f, 57.0f, 1024), 512) > 0.01);
	// THE MESSAGE THREAD'S NEXT POST frees it.
	wtd::clearImported(dev);
	CHECK(wtd::UserSlot::freedForTest() == freed0 + 1);
	CHECK(wtd::UserSlot::liveForTest() == live0 + 2); // B and the empty record
}

TEST_CASE("import: a duplicate of the device carries the table") {
	Holder h;
	const DeviceInstanceId id = h.seat(0, importedSettings(0.6f));
	void* dev = h.deviceStorage(0);
	std::vector<float> src(2048 * 2);
	const auto s = signal(2, 0.0);
	for (size_t i = 0; i < src.size(); ++i) {
		src[i] = static_cast<float>(s[i]);
	}
	REQUIRE(wtd::importFrames(dev, src.data(), 2, "dup").ok);
	feathers::rack::RackBridge* b = h.bridge(0);
	const std::vector<DeviceInstanceId> ids { id };
	const feathers::rack::Fragment f = feathers::rack::liftFragment(*b, ids);
	REQUIRE_FALSE(f.empty());
	const feathers::rack::PlaceResult placed = feathers::rack::placeFragment(*b, f, 1, feathers::rack::PlaceIds::Fresh, false);
	REQUIRE(placed.placed.size() == 1);
	b->drain();
	REQUIRE(b->chainLength() == 2);
	void* copy = h.deviceStorage(0, 1);
	REQUIRE(copy != nullptr);
	CHECK(copy != dev);
	REQUIRE(wtd::hasImported(copy));
	CHECK(std::string(wtd::importedName(copy)) == "dup");
	CHECK(*wtd::importedSourceForTest(copy) == *wtd::importedSourceForTest(dev));
}

TEST_CASE("import: a held set outlives a replacing import and a clear, reads what it read, and is the last owner when the owner lets go") {
	Holder h;
	h.seat(0, importedSettings(0.3f));
	void* dev = h.deviceStorage(0);
	const std::vector<float> a = [] { std::vector<float> v(2048 * 3); const auto s = signal(3, 0.0); for (size_t i = 0; i < v.size(); ++i) { v[i] = static_cast<float>(s[i]); } return v; }();
	const std::vector<float> b = [] { std::vector<float> v(2048 * 2); const auto s = signal(2, 0.0, 0.6); for (size_t i = 0; i < v.size(); ++i) { v[i] = static_cast<float>(s[(i * 7) % s.size()]); } return v; }();
	REQUIRE(wtd::importFrames(dev, a.data(), 3, "a").ok);
	const std::shared_ptr<const feathers::TableSet> held = wtd::importedSetHeld(dev);
	REQUIRE(held != nullptr);
	CHECK(held.get() == wtd::importedSet(dev));
	CHECK(held.use_count() >= 2); // the owner's and ours: a real shared reference, not an alias
	std::vector<float> before;
	for (int f = 0; f < held->frames(); ++f) {
		for (int i = 0; i < 64; ++i) {
			before.push_back(held->row(f, 3)[i * 16]);
		}
	}
	const long freed0 = wtd::UserSlot::freedForTest();
	REQUIRE(wtd::importFrames(dev, b.data(), 2, "b").ok); // replaces it: the owner's record of A is freed, A's set is not
	wtd::clearImported(dev);
	CHECK(wtd::UserSlot::freedForTest() > freed0); // the owner let go
	CHECK(held.use_count() == 1);                  // we are the last owner of a set that is still whole
	CHECK(held->frames() == 3);
	std::vector<float> after;
	for (int f = 0; f < held->frames(); ++f) {
		for (int i = 0; i < 64; ++i) {
			after.push_back(held->row(f, 3)[i * 16]);
		}
	}
	CHECK(after == before);
	CHECK(std::any_of(before.begin(), before.end(), [](float v) { return v != 0.0f; }));
	CHECK(wtd::importedSetHeld(dev) == nullptr); // cleared: nothing to hold now
}

TEST_CASE("import: with Remove Fundamental on, an imported table through the device plays as the table whose fundamental was zeroed at import, and the device without it does not") {
	const std::vector<float> a = [] { std::vector<float> v(2048 * 3); const auto s = signal(3, 0.0); for (size_t i = 0; i < v.size(); ++i) { v[i] = static_cast<float>(s[i]); } return v; }();
	std::vector<float> zeroed = a; // the same frames with their first harmonic taken out here, by an independent sum
	for (int f = 0; f < 3; ++f) {
		float* x = zeroed.data() + static_cast<size_t>(f) * 2048;
		double ca = 0.0, sb = 0.0;
		for (int i = 0; i < 2048; ++i) {
			ca += static_cast<double>(x[i]) * std::cos(2.0 * kPi * i / 2048.0);
			sb += static_cast<double>(x[i]) * std::sin(2.0 * kPi * i / 2048.0);
		}
		ca *= 2.0 / 2048.0;
		sb *= 2.0 / 2048.0;
		for (int i = 0; i < 2048; ++i) {
			x[i] = static_cast<float>(static_cast<double>(x[i]) - ca * std::cos(2.0 * kPi * i / 2048.0) - sb * std::sin(2.0 * kPi * i / 2048.0));
		}
	}
	const auto played = [&](const std::vector<float>& frames, bool remove) {
		Holder h;
		wtd::Settings s = importedSettings(0.4f);
		s.removeFund = remove;
		h.seat(0, s);
		void* dev = h.deviceStorage(0);
		REQUIRE(wtd::importFrames(dev, frames.data(), 3, "t").ok);
		return h.play(0, 69.0f, 4096, 64);
	};
	const std::vector<float> on = played(a, true);
	const std::vector<float> want = played(zeroed, false);
	const std::vector<float> off = played(a, false);
	CHECK(maxDiff(on, want, 1024) < 1.0e-5);
	CHECK(maxDiff(off, want, 1024) > 0.01); // the switch is heard
}
