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

#include "device/utf8_path.h"
#include "fx/fmsource/fm_source_types.h"
#include "fx/wavetable/wavetable_user.h"

#include "dr_wav.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>

namespace feathers::fx::wavetable {

namespace {
// THE DEVICE'S STORAGE IS A `UserHolder` AT ITS START (the Wavetable's state and the Oscillator's both derive from it as their first base).
UserHolder& holderOf(void* storage) { return *static_cast<UserHolder*>(storage); }
const UserHolder& holderOf(const void* storage) { return *static_cast<const UserHolder*>(storage); }
} // namespace

namespace {

std::atomic<long> gLive { 0 };
std::atomic<long> gFreed { 0 };
std::atomic<long> gDecodes { 0 };

constexpr int kFrame = TableSet::kSourceLength;
constexpr uint32_t kMagic = 0x4C425457u; // "WTBL"
constexpr uint32_t kVersion = 1;

ImportResult refuse(const std::string& why) {
	ImportResult r;
	r.message = why;
	return r;
}

std::string name63(const char* name) {
	std::string s;
	for (const char* p = name != nullptr ? name : ""; *p != '\0' && s.size() < static_cast<size_t>(kUserNameBytes - 1); ++p) {
		s.push_back(static_cast<unsigned char>(*p) < 0x20 ? ' ' : *p);
	}
	return s;
}

/// A FILE'S NAME ONLY, from a path with either separator.
std::string fileNameOf(const char* path) {
	const std::string p = path != nullptr ? path : "";
	const size_t at = p.find_last_of("/\\");
	return at == std::string::npos ? p : p.substr(at + 1);
}

uint32_t le32(const uint8_t* p) { return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24); }
void putLe32(uint8_t* p, uint32_t x) {
	for (int i = 0; i < 4; ++i) {
		p[i] = static_cast<uint8_t>((x >> (8 * i)) & 0xFFu);
	}
}

/// THE FRAME SIZE A `clm ` CHUNK DECLARES (text such as "<!>2048 20000000 ..."), or 0 when the file has none.
uint32_t declaredFrameSize(const uint8_t* data, size_t size) {
	size_t pos = 12; // past "RIFF", the size and "WAVE"
	while (pos + 8 <= size) {
		const uint32_t len = le32(data + pos + 4);
		if (std::memcmp(data + pos, "clm ", 4) == 0) {
			const size_t avail = std::min<size_t>(len, size - pos - 8);
			const char* text = reinterpret_cast<const char*>(data + pos + 8);
			size_t i = 0;
			if (avail >= 3 && std::memcmp(text, "<!>", 3) == 0) {
				i = 3;
			}
			uint32_t v = 0;
			bool any = false;
			for (; i < avail && text[i] >= '0' && text[i] <= '9' && v < 100000000u; ++i) {
				v = v * 10u + static_cast<uint32_t>(text[i] - '0');
				any = true;
			}
			return any ? v : 0;
		}
		pos += 8 + static_cast<size_t>(len) + (len & 1u);
	}
	return 0;
}

/// THE SOURCE FRAMES OF A TABLE as the patch holds them: the DC taken out of every frame, then the whole table scaled down only if its peak exceeds one. Returned with whether it was.
bool conditionFrames(std::vector<float>& x, int frames) {
	for (int f = 0; f < frames; ++f) {
		float* row = x.data() + static_cast<size_t>(f) * kFrame;
		double mean = 0.0;
		for (int n = 0; n < kFrame; ++n) {
			mean += static_cast<double>(row[n]);
		}
		const float m = static_cast<float>(mean / kFrame);
		for (int n = 0; n < kFrame; ++n) {
			row[n] -= m;
		}
	}
	float peak = 0.0f;
	for (float v : x) {
		peak = std::max(peak, std::fabs(v));
	}
	if (!(peak > 1.0f)) {
		return false;
	}
	// A hair under one, so that the builder's own check (peak above one) does not scale a second time.
	const float scale = (1.0f - 1.0f / 1048576.0f) / peak;
	for (float& v : x) {
		v *= scale;
	}
	return true;
}

UserSlot::Data* dataFrom(std::vector<float>&& source, int frames, const char* name) {
	auto* d = new UserSlot::Data();
	d->frames = frames;
	const std::string nm = name63(name);
	std::copy(nm.begin(), nm.end(), d->name.begin());
	d->set = TableSet::build(source.data(), frames);
	if (d->set == nullptr) {
		delete d;
		return nullptr;
	}
	d->source = std::move(source);
	return d;
}

ImportResult importConditioned(UserHolder& ops, const float* frames, int n, const char* name, bool tookLeft) {
	if (frames == nullptr || n < 1 || n > kUserMaxFrames) {
		return refuse(n > kUserMaxFrames ? std::to_string(n) + " frames is more than the " + std::to_string(kUserMaxFrames) + " a table can hold" : "there are no frames to import");
	}
	for (size_t i = 0; i < static_cast<size_t>(n) * kFrame; ++i) {
		if (!std::isfinite(frames[i])) {
			return refuse("the samples are not all finite numbers");
		}
	}
	std::vector<float> built(frames, frames + static_cast<size_t>(n) * kFrame);
	const bool scaled = conditionFrames(built, n);
	UserSlot::Data* d = dataFrom(std::move(built), n, name);
	if (d == nullptr) {
		return refuse("the table could not be built");
	}
	ops.user.refusal.clear();
	ops.user.post(d);
	ImportResult r;
	r.ok = true;
	r.frames = n;
	r.tookLeft = tookLeft;
	r.scaledDown = scaled;
	return r;
}

} // namespace

//--------------------------------------------------------------------------------------------------//
// THE SLOT: A POST, AN ADOPTION, A COLLECTION.

UserSlot::Data::Data() { gLive.fetch_add(1, std::memory_order_relaxed); }
UserSlot::Data::~Data() {
	gLive.fetch_sub(1, std::memory_order_relaxed);
	gFreed.fetch_add(1, std::memory_order_relaxed);
}

long UserSlot::liveForTest() noexcept { return gLive.load(std::memory_order_relaxed); }
long UserSlot::freedForTest() noexcept { return gFreed.load(std::memory_order_relaxed); }

UserSlot::~UserSlot() {
	collect();
	delete pending_.exchange(nullptr, std::memory_order_acq_rel);
	delete running_;
	running_ = nullptr;
	mirror_ = nullptr;
}

void UserSlot::collect() noexcept {
	for (auto& slot : retired_) {
		delete slot.exchange(nullptr, std::memory_order_acq_rel);
	}
}

void UserSlot::post(Data* d) {
	collect();
	// A TABLE STILL WAITING is one the audio thread never took, so it is this thread's to free: the exchange hands it back to exactly one owner.
	delete pending_.exchange(d, std::memory_order_acq_rel);
	mirror_ = d;
}

void UserSlot::adopt() noexcept {
	if (pending_.load(std::memory_order_acquire) == nullptr) {
		return;
	}
	// ROOM TO PARK WHAT IT REPLACES comes first: with none (it cannot happen, `post` collects) the pending table waits.
	std::atomic<Data*>* room = nullptr;
	for (auto& slot : retired_) {
		if (slot.load(std::memory_order_acquire) == nullptr) {
			room = &slot;
			break;
		}
	}
	if (room == nullptr) {
		return;
	}
	Data* next = pending_.exchange(nullptr, std::memory_order_acq_rel);
	if (next == nullptr) {
		return;
	}
	Data* old = running_;
	running_ = next;
	if (old != nullptr) {
		room->store(old, std::memory_order_release);
	}
}

//--------------------------------------------------------------------------------------------------//
// THE EDITOR'S API.

ImportResult importFrames(void* storage, const float* frames, int n, const char* name) {
	return importConditioned(holderOf(storage), frames, n, name != nullptr ? name : "", false);
}

ImportResult importWavBytes(void* storage, const uint8_t* data, size_t bytes, const char* name) {
	UserHolder& ops = holderOf(storage);
	if (data == nullptr || bytes == 0) {
		return refuse("the file is empty");
	}
	if (bytes > kMaxImportFileBytes) {
		return refuse("the file is larger than a 256-frame table can be");
	}
	if (bytes < 12 || std::memcmp(data, "RIFF", 4) != 0 || std::memcmp(data + 8, "WAVE", 4) != 0) {
		return refuse("the file is not a WAV file");
	}
	const uint32_t declared = declaredFrameSize(data, bytes);
	if (declared != 0 && declared != static_cast<uint32_t>(kFrame)) {
		return refuse("the file declares a frame size of " + std::to_string(declared) + ", not " + std::to_string(kFrame));
	}
	drwav wav;
	if (!drwav_init_memory(&wav, data, bytes, nullptr)) {
		return refuse("the file could not be read as a WAV file");
	}
	struct Uninit {
		drwav* w;
		~Uninit() { drwav_uninit(w); }
	} guard { &wav };
	if (wav.translatedFormatTag != DR_WAVE_FORMAT_PCM && wav.translatedFormatTag != DR_WAVE_FORMAT_IEEE_FLOAT) {
		return refuse("compressed WAV files are not supported: use PCM or float samples");
	}
	if (wav.channels < 1 || wav.channels > 2) {
		return refuse(std::to_string(wav.channels) + " channels are not supported: use a mono or stereo file");
	}
	const uint64_t samples = wav.totalPCMFrameCount;
	if (samples == 0) {
		return refuse("the file holds no samples");
	}
	// THE COUNT IS JUDGED FROM THE HEADER, BEFORE ANY SAMPLE IS DECODED.
	if (samples % static_cast<uint64_t>(kFrame) != 0) {
		return refuse(std::to_string(samples) + " samples is not a whole number of " + std::to_string(kFrame) + "-sample frames");
	}
	const uint64_t frames = samples / static_cast<uint64_t>(kFrame);
	if (frames > static_cast<uint64_t>(kUserMaxFrames)) {
		return refuse(std::to_string(frames) + " frames is more than the " + std::to_string(kUserMaxFrames) + " a table can hold");
	}
	gDecodes.fetch_add(1, std::memory_order_relaxed);
	std::vector<float> all(static_cast<size_t>(samples) * wav.channels);
	if (drwav_read_pcm_frames_f32(&wav, samples, all.data()) != samples) {
		return refuse("the file ends before its samples do");
	}
	std::vector<float> left;
	const float* use = all.data();
	if (wav.channels == 2) {
		left.resize(static_cast<size_t>(samples));
		for (size_t i = 0; i < left.size(); ++i) {
			left[i] = all[2 * i];
		}
		use = left.data();
	}
	return importConditioned(ops, use, static_cast<int>(frames), name != nullptr ? name : "", wav.channels == 2);
}

ImportResult importFile(void* storage, const char* path) {
	if (path == nullptr || *path == '\0') {
		return refuse("no file was chosen");
	}
	std::ifstream in(feathers::pathFromUtf8(path), std::ios::binary | std::ios::ate);
	if (!in) {
		return refuse("the file could not be opened");
	}
	// THE SIZE IS JUDGED BEFORE A BYTE IS READ.
	const std::streamoff size = in.tellg();
	if (size <= 0) {
		return refuse("the file is empty");
	}
	if (static_cast<uint64_t>(size) > kMaxImportFileBytes) {
		return refuse("the file is larger than a 256-frame table can be");
	}
	std::vector<uint8_t> bytes(static_cast<size_t>(size));
	in.seekg(0);
	if (!in.read(reinterpret_cast<char*>(bytes.data()), size)) {
		return refuse("the file could not be read");
	}
	return importWavBytes(storage, bytes.data(), bytes.size(), fileNameOf(path).c_str());
}

const char* importedName(const void* storage) {
	const UserSlot::Data* d = holderOf(storage).user.current();
	return d != nullptr && d->set != nullptr ? d->name.data() : "";
}

bool hasImported(const void* storage) {
	const UserSlot::Data* d = holderOf(storage).user.current();
	return d != nullptr && d->set != nullptr;
}

void clearImported(void* storage) {
	UserHolder& ops = holderOf(storage);
	if (!hasImported(storage)) {
		ops.user.refusal.clear();
		return;
	}
	ops.user.refusal.clear();
	ops.user.post(new UserSlot::Data()); // an empty record: "no table"
}

void setSaveFailsForTest(void* storage, bool fails) {
	holderOf(storage).user.saveFailsForTest = fails;
}

std::string unavailableReason(const void* storage) {
	if (hasImported(storage)) {
		return {};
	}
	const std::string& why = holderOf(storage).user.refusal;
	return why.empty() ? "No table has been imported: import a WAV file of 2048-sample frames." : why;
}

std::string positionReason(const void* storage, int table) {
	if (table == fmsource::kImportedTable && hasImported(storage) && holderOf(storage).user.current()->frames == 1) {
		return "The imported table has one frame, so Position does nothing.";
	}
	return {};
}

void adoptPending(void* storage) noexcept { holderOf(storage).user.adopt(); }

const TableSet* adoptedTable(const void* storage) noexcept { return holderOf(storage).user.running(); }

const TableSet* importedSet(const void* storage) {
	const UserSlot::Data* d = holderOf(storage).user.current();
	return d != nullptr ? d->set.get() : nullptr;
}

std::shared_ptr<const TableSet> importedSetHeld(const void* storage) {
	const UserSlot::Data* d = holderOf(storage).user.current();
	return d != nullptr ? d->set : nullptr;
}

const std::vector<float>* importedSourceForTest(const void* storage) {
	const UserSlot::Data* d = holderOf(storage).user.current();
	return d != nullptr && d->set != nullptr ? &d->source : nullptr;
}
const TableSet* importedSetForTest(const void* storage) {
	const UserSlot::Data* d = holderOf(storage).user.current();
	return d != nullptr ? d->set.get() : nullptr;
}
long wavDecodesForTest() noexcept { return gDecodes.load(std::memory_order_relaxed); }

//--------------------------------------------------------------------------------------------------//
// THE BODY.

const device::BodyOps kBodyOps {
    .saveState =
        [](const void* storage, const device::ByteSink& sink) {
	        if (holderOf(storage).user.saveFailsForTest) {
		        return false;
	        }
	        const UserSlot::Data* d = holderOf(storage).user.current();
	        if (d == nullptr || d->set == nullptr) {
		        return true; // no table: no body
	        }
	        std::vector<uint8_t> out(kBodyHeaderBytes + d->source.size() * 4);
	        putLe32(out.data(), kMagic);
	        putLe32(out.data() + 4, kVersion);
	        putLe32(out.data() + 8, static_cast<uint32_t>(d->frames));
	        putLe32(out.data() + 12, static_cast<uint32_t>(kFrame));
	        std::memcpy(out.data() + 16, d->name.data(), kUserNameBytes);
	        uint8_t* at = out.data() + kBodyHeaderBytes;
	        for (float v : d->source) {
		        uint32_t b = 0;
		        std::memcpy(&b, &v, 4);
		        putLe32(at, b);
		        at += 4;
	        }
	        sink(out.data(), out.size());
	        return true;
        },
    .loadState =
        [](void* storage, const uint8_t* data, size_t bytes) {
	        UserHolder& ops = holderOf(storage);
	        if (bytes == 0) {
		        // AN EMPTY BODY IS "NO TABLE" (what this device writes with none, and what a cleared table is stored as): not a body to refuse.
		        clearImported(storage);
		        return true;
	        }
	        const auto refused = [&](const char* why) {
		        ops.user.refusal = std::string("The saved table could not be read: ") + why + ".";
		        return false;
	        };
	        if (data == nullptr || bytes < kBodyHeaderBytes) {
		        return refused("it is too short");
	        }
	        if (le32(data) != kMagic) {
		        return refused("it is not a wavetable");
	        }
	        if (le32(data + 4) != kVersion) {
		        return refused("it was written by a different version");
	        }
	        const uint32_t frames = le32(data + 8);
	        if (le32(data + 12) != static_cast<uint32_t>(kFrame)) {
		        return refused("its frames are not 2048 samples");
	        }
	        if (frames < 1 || frames > static_cast<uint32_t>(kUserMaxFrames)) {
		        return refused("its frame count is out of range");
	        }
	        if (bytes != kBodyHeaderBytes + static_cast<size_t>(frames) * kFrame * 4) {
		        return refused("its length does not match its frame count");
	        }
	        if (data[16 + kUserNameBytes - 1] != 0) {
		        return refused("its name is not terminated");
	        }
	        std::vector<float> source(static_cast<size_t>(frames) * kFrame);
	        const uint8_t* p = data + kBodyHeaderBytes;
	        for (float& v : source) {
		        const uint32_t b = le32(p);
		        std::memcpy(&v, &b, 4);
		        p += 4;
		        if (!std::isfinite(v)) {
			        return refused("it holds a sample that is not a number");
		        }
	        }
	        // THE SOURCE IS TAKEN AS IT STANDS (the DC is out and the scale on already), so the set is the one that was saved.
	        UserSlot::Data* d = dataFrom(std::move(source), static_cast<int>(frames), reinterpret_cast<const char*>(data + 16));
	        if (d == nullptr) {
		        return refused("the table could not be built");
	        }
	        ops.user.refusal.clear();
	        ops.user.post(d);
	        return true;
        },
    .maxBodyBytes = kMaxBodyBytes,
};

} // namespace feathers::fx::wavetable
