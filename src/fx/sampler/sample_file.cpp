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

#include "fx/sampler/sample_file.h"

#include "device/utf8_path.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <system_error>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-conversion"
#pragma GCC diagnostic ignored "-Wconversion"
#endif
#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif
// THE DECLARATIONS ONLY: both libraries are implemented once, in fx/conv/ir_file.cpp, which this library also holds.
#include "dr_flac.h"
#include "dr_wav.h"
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

namespace feathers::fx::sampler {

namespace fs = std::filesystem;

const char* reasonText(LoadError e) noexcept {
	switch (e) {
	case LoadError::Ok: return "";
	case LoadError::Missing: return "missing";
	case LoadError::NotRegular: return "not a file";
	case LoadError::BadExtension: return "not a WAV, AIFF or FLAC file";
	case LoadError::TooLarge: return "too large (over 256 MB)";
	case LoadError::Unreadable: return "cannot be read";
	case LoadError::Malformed: return "not a readable audio file";
	case LoadError::TooLong: return "too long (over 10 minutes of stereo)";
	case LoadError::Truncated: return "cut short";
	case LoadError::TooManyChannels: return "more than two channels";
	case LoadError::BadRate: return "unsupported sample rate";
	case LoadError::Empty: return "empty";
	case LoadError::DifferentFile: return "different file";
	case LoadError::BadPath: return "no usable path";
	}
	return "cannot be read";
}

uint64_t fnv1a64(const uint8_t* data, size_t bytes, uint64_t state) noexcept {
	constexpr uint64_t kPrime = 0x100000001b3ull;
	for (size_t i = 0; i < bytes; ++i) {
		state ^= static_cast<uint64_t>(data[i]);
		state *= kPrime;
	}
	return state;
}

namespace {

bool endsWithNoCase(std::string_view s, std::string_view tail) noexcept {
	if (s.size() < tail.size()) {
		return false;
	}
	const std::string_view end = s.substr(s.size() - tail.size());
	for (size_t i = 0; i < tail.size(); ++i) {
		if (std::tolower(static_cast<unsigned char>(end[i])) != std::tolower(static_cast<unsigned char>(tail[i]))) {
			return false;
		}
	}
	return true;
}

/// THE PATH WITH EVERY SYMLINK RESOLVED, or empty when nothing is there.
fs::path resolved(const std::string& path) {
	std::error_code ec;
	const fs::path p = feathers::pathFromUtf8(path);
	fs::path real = fs::canonical(p, ec);
	if (ec) {
		return {};
	}
	return real;
}

} // namespace

bool hasAudioExtension(std::string_view path) noexcept {
	return endsWithNoCase(path, ".wav") || endsWithNoCase(path, ".aif") || endsWithNoCase(path, ".aiff")
	       || endsWithNoCase(path, ".flac");
}

LoadError readFileBounded(const std::string& path, std::vector<uint8_t>& out) {
	if (path.empty() || path.size() > kMaxPathBytes) {
		return LoadError::BadPath;
	}
	if (!hasAudioExtension(path)) {
		return LoadError::BadExtension;
	}
	const fs::path real = resolved(path);
	if (real.empty()) {
		return LoadError::Missing;
	}
	std::error_code ec;
	// THE TARGET'S KIND, NOT THE LINK'S: `canonical` resolved every link, so this is what an open would reach.
	const fs::file_status st = fs::status(real, ec);
	if (ec || !fs::exists(st)) {
		return LoadError::Missing;
	}
	if (!fs::is_regular_file(st)) {
		return LoadError::NotRegular;
	}
	const uintmax_t size = fs::file_size(real, ec);
	if (ec) {
		return LoadError::Unreadable;
	}
	if (size > kMaxFileBytes) {
		return LoadError::TooLarge;
	}
	if (size == 0) {
		return LoadError::Empty;
	}
	std::vector<uint8_t> bytes;
#if !defined(_WIN32)
	// OPENED WITHOUT FOLLOWING A LINK AND WITHOUT BLOCKING, then asked again what it is: a FIFO or a device swapped in after
	// the check above is refused here rather than read (a FIFO's open would otherwise wait for a writer).
	const int fd = ::open(real.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
	if (fd < 0) {
		return LoadError::Unreadable;
	}
	struct stat fst {};
	if (::fstat(fd, &fst) != 0) {
		::close(fd);
		return LoadError::Unreadable;
	}
	if (!S_ISREG(fst.st_mode)) {
		::close(fd);
		return LoadError::NotRegular;
	}
	if (static_cast<uintmax_t>(fst.st_size) != size || static_cast<uint64_t>(fst.st_size) > kMaxFileBytes) {
		::close(fd);
		return static_cast<uint64_t>(fst.st_size) > kMaxFileBytes ? LoadError::TooLarge : LoadError::Unreadable;
	}
	bytes.resize(static_cast<size_t>(size));
	size_t got = 0;
	while (got < bytes.size()) {
		const ssize_t n = ::read(fd, bytes.data() + got, bytes.size() - got);
		if (n < 0 && errno == EINTR) {
			continue;
		}
		if (n <= 0) {
			break;
		}
		got += static_cast<size_t>(n);
	}
	// ONE BYTE MORE MEANS THE FILE GREW WHILE IT WAS READ: refused, rather than taking a prefix of something else.
	uint8_t extra = 0;
	const ssize_t more = ::read(fd, &extra, 1);
	::close(fd);
	if (got != bytes.size() || more != 0) {
		return LoadError::Unreadable;
	}
#else
	std::ifstream in(real, std::ios::binary);
	if (!in) {
		return LoadError::Unreadable;
	}
	bytes.resize(static_cast<size_t>(size));
	in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
	if (static_cast<size_t>(in.gcount()) != bytes.size()) {
		return LoadError::Unreadable;
	}
	char extra = 0;
	if (in.read(&extra, 1); in.gcount() != 0) {
		return LoadError::Unreadable;
	}
#endif
	out = std::move(bytes);
	return LoadError::Ok;
}

namespace {

float clean(float x) noexcept {
	if (!std::isfinite(x)) {
		return 0.0f;
	}
	return std::clamp(x, -kMaxSampleMagnitude, kMaxSampleMagnitude);
}

/// THE HEADER'S PROMISE, checked before a buffer is made.
LoadError admit(unsigned channels, uint64_t rate, uint64_t frames) noexcept {
	if (channels == 0) {
		return LoadError::Malformed;
	}
	if (channels > kMaxChannels) {
		return LoadError::TooManyChannels;
	}
	if (rate < kMinFileRate || rate > kMaxFileRate) {
		return LoadError::BadRate;
	}
	if (frames == 0) {
		return LoadError::Empty;
	}
	if (frames > kMaxDecodedSamples / channels) {
		return LoadError::TooLong;
	}
	return LoadError::Ok;
}

/// READ IN CHUNKS, DE-INTERLEAVED AS IT GOES: the decode never holds a second, interleaved copy of the file.
template <typename ReadFn>
LoadError pull(Decoded& d, uint64_t frames, ReadFn&& read) {
	d.left.assign(static_cast<size_t>(frames), 0.0f);
	if (d.channels == 2) {
		d.right.assign(static_cast<size_t>(frames), 0.0f);
	}
	constexpr uint64_t kChunk = 4096;
	std::array<float, kChunk * kMaxChannels> buf {};
	uint64_t at = 0;
	while (at < frames) {
		const uint64_t want = std::min(kChunk, frames - at);
		const uint64_t got = read(want, buf.data());
		if (got == 0) {
			break;
		}
		for (uint64_t i = 0; i < got; ++i) {
			d.left[static_cast<size_t>(at + i)] = clean(buf[static_cast<size_t>(i * d.channels)]);
			if (d.channels == 2) {
				d.right[static_cast<size_t>(at + i)] = clean(buf[static_cast<size_t>(i * 2 + 1)]);
			}
		}
		at += got;
		if (got < want) {
			break;
		}
	}
	if (at < frames) {
		d.left.clear();
		d.right.clear();
		return LoadError::Truncated;
	}
	d.frames = static_cast<size_t>(frames);
	return LoadError::Ok;
}

/// **WHETHER THE AUDIO CHUNK RUNS PAST THE FILE'S END** (RIFF/WAVE's `data`, AIFF's `SSND`). The WAV reader takes a
/// chunk cut short at the end of the bytes it was handed as a shorter file, so a truncated file would play as if whole;
/// the chunk's declared size is read here, the chunk walk bounded by the bytes there are.
bool audioChunkCutShort(const uint8_t* data, size_t bytes) noexcept {
	const bool riff = std::memcmp(data, "RIFF", 4) == 0 && std::memcmp(data + 8, "WAVE", 4) == 0;
	const bool aiff = std::memcmp(data, "FORM", 4) == 0 && (std::memcmp(data + 8, "AIFF", 4) == 0 || std::memcmp(data + 8, "AIFC", 4) == 0);
	if (!riff && !aiff) {
		return false;
	}
	size_t at = 12;
	while (at + 8 <= bytes) {
		const uint8_t* c = data + at;
		const uint64_t size = riff ? (static_cast<uint64_t>(c[4]) | static_cast<uint64_t>(c[5]) << 8 | static_cast<uint64_t>(c[6]) << 16 | static_cast<uint64_t>(c[7]) << 24)
		                           : (static_cast<uint64_t>(c[4]) << 24 | static_cast<uint64_t>(c[5]) << 16 | static_cast<uint64_t>(c[6]) << 8 | static_cast<uint64_t>(c[7]));
		const bool audio = riff ? std::memcmp(c, "data", 4) == 0 : std::memcmp(c, "SSND", 4) == 0;
		if (audio) {
			return at + 8 + size > bytes;
		}
		at += 8 + static_cast<size_t>(std::min<uint64_t>(size + (size & 1u), bytes)); // chunks are padded to an even size
	}
	return false;
}

} // namespace

Decoded decodeBytes(const uint8_t* data, size_t bytes) {
	Decoded d;
	if (data == nullptr || bytes < 12) {
		d.error = LoadError::Malformed;
		return d;
	}
	if (std::memcmp(data, "fLaC", 4) == 0) {
		drflac* flac = drflac_open_memory(data, bytes, nullptr);
		if (flac == nullptr) {
			d.error = LoadError::Malformed;
			return d;
		}
		d.error = admit(flac->channels, flac->sampleRate, flac->totalPCMFrameCount);
		if (d.error == LoadError::Ok) {
			d.channels = flac->channels;
			d.rate = static_cast<double>(flac->sampleRate);
			d.error = pull(d, flac->totalPCMFrameCount,
			               [&](uint64_t n, float* out) { return static_cast<uint64_t>(drflac_read_pcm_frames_f32(flac, n, out)); });
		}
		drflac_close(flac);
		return d;
	}
	if (audioChunkCutShort(data, bytes)) {
		d.error = LoadError::Truncated;
		return d;
	}
	drwav wav;
	if (!drwav_init_memory(&wav, data, bytes, nullptr)) {
		d.error = LoadError::Malformed;
		return d;
	}
	d.error = admit(wav.channels, wav.sampleRate, wav.totalPCMFrameCount);
	if (d.error == LoadError::Ok) {
		d.channels = wav.channels;
		d.rate = static_cast<double>(wav.sampleRate);
		d.error = pull(d, wav.totalPCMFrameCount,
		               [&](uint64_t n, float* out) { return static_cast<uint64_t>(drwav_read_pcm_frames_f32(&wav, n, out)); });
	}
	drwav_uninit(&wav);
	return d;
}

std::string sampleRoot() {
	if (const char* root = std::getenv("FEATHERS_SAMPLE_ROOT"); root != nullptr && *root != '\0') {
		return std::string(root);
	}
#if defined(_WIN32)
	const char* home = std::getenv("USERPROFILE");
#else
	const char* home = std::getenv("HOME");
#endif
	if (home == nullptr || *home == '\0') {
		return {};
	}
	return feathers::utf8Of(fs::path(home) / "Documents" / "Owlet" / "Feathers" / "Samples");
}

namespace {

/// THE FOLDER, RESOLVED (it may itself be a link), or its lexical form when it does not exist yet.
fs::path rootPath(const std::string& root) {
	if (root.empty()) {
		return {};
	}
	std::error_code ec;
	const fs::path p = feathers::pathFromUtf8(root);
	fs::path real = fs::weakly_canonical(p, ec);
	return ec ? p.lexically_normal() : real;
}

/// `child` relative to `base` when it sits under it, else empty.
fs::path under(const fs::path& child, const fs::path& base) {
	if (base.empty()) {
		return {};
	}
	const fs::path rel = child.lexically_relative(base);
	if (rel.empty() || rel.is_absolute()) {
		return {};
	}
	const auto first = rel.begin();
	if (first == rel.end() || *first == ".." || *first == ".") {
		return {};
	}
	return rel;
}

} // namespace

bool isUnderRoot(const std::string& absolute, const std::string& root) {
	return !under(feathers::pathFromUtf8(absolute).lexically_normal(), rootPath(root)).empty();
}

namespace {

std::vector<std::string>& portalRootsForTest() {
	static std::vector<std::string> roots;
	return roots;
}

std::atomic<HostPathMapper> gHostPathMapper { nullptr };

/// THE ID AFTER `root/` in `path` (its first component, a document directory), when there is one and a name after it.
std::optional<std::string> idUnder(std::string_view path, std::string_view root) {
	if (root.empty() || path.size() <= root.size() + 1 || path.substr(0, root.size()) != root || path[root.size()] != '/') {
		return std::nullopt;
	}
	const std::string_view rest = path.substr(root.size() + 1);
	const size_t slash = rest.find('/');
	if (slash == 0 || slash == std::string_view::npos || slash + 1 >= rest.size()) {
		return std::nullopt;
	}
	return std::string(rest.substr(0, slash));
}

} // namespace

std::optional<std::string> documentPortalId(std::string_view path) {
	const std::vector<std::string>& test = portalRootsForTest();
	if (!test.empty()) {
		for (const std::string& root : test) {
			if (auto id = idUnder(path, root)) {
				return id;
			}
		}
		return std::nullopt;
	}
	// `/run/flatpak/doc/<id>/...`, and `/run/user/<digits>/doc/<id>/...`.
	if (auto id = idUnder(path, "/run/flatpak/doc")) {
		return id;
	}
	constexpr std::string_view kUser = "/run/user/";
	if (path.substr(0, kUser.size()) != kUser) {
		return std::nullopt;
	}
	size_t at = kUser.size();
	while (at < path.size() && std::isdigit(static_cast<unsigned char>(path[at])) != 0) {
		++at;
	}
	if (at == kUser.size()) {
		return std::nullopt;
	}
	return idUnder(path, std::string(path.substr(0, at)) + "/doc");
}

void setDocumentPortalRootsForTest(std::vector<std::string> roots) { portalRootsForTest() = std::move(roots); }

void setHostPathMapper(HostPathMapper mapper) { gHostPathMapper.store(mapper, std::memory_order_release); }

namespace {
std::atomic<DocumentPathFinder> gDocumentPathFinder { nullptr };
} // namespace

void setDocumentPathFinder(DocumentPathFinder finder) { gDocumentPathFinder.store(finder, std::memory_order_release); }

DocumentPathFinder documentPathFinder() { return gDocumentPathFinder.load(std::memory_order_acquire); }

HostPathMapper hostPathMapper() { return gHostPathMapper.load(std::memory_order_acquire); }

PointerPlace pointerPlaceFor(const std::string& handed, const std::string& resolved) {
	if (!documentPortalId(handed).has_value()) {
		return { resolved, true };
	}
	const HostPathMapper map = hostPathMapper();
	const std::string host = map != nullptr ? map(handed) : std::string {};
	if (host.empty()) {
		return { handed, false };
	}
	return { host, true };
}

std::string notLoadedLine(std::string_view reason, std::string_view where) {
	std::string line = "Not loaded: ";
	line += reason.empty() ? std::string_view("the file could not be read") : reason;
	if (!where.empty()) {
		line += " (";
		line += where;
		line += ")";
	}
	return line;
}

SamplePointer pointerFor(const std::string& absolute, uint64_t bytes, uint64_t hash, const std::string& root) {
	SamplePointer p;
	p.bytes = bytes;
	p.hash = hash;
	const fs::path abs = feathers::pathFromUtf8(absolute).lexically_normal();
	const fs::path rel = under(abs, rootPath(root));
	if (!rel.empty()) {
		p.relative = true;
		const std::u8string g = rel.generic_u8string();
		p.path.assign(g.begin(), g.end());
	}
	else {
		p.relative = false;
		p.path = feathers::utf8Of(abs);
	}
	return p;
}

std::string resolvePointer(const SamplePointer& p, const std::string& root) {
	if (p.path.empty() || p.path.size() > kMaxPathBytes) {
		return {};
	}
	if (!p.relative) {
		return p.path;
	}
	if (root.empty()) {
		return {};
	}
	const fs::path rel = feathers::pathFromUtf8(p.path);
	if (rel.is_absolute() || rel.has_root_name()) {
		return {};
	}
	return feathers::utf8Of((feathers::pathFromUtf8(root) / rel).lexically_normal());
}

std::string displayName(const std::string& path) {
	return feathers::utf8Of(feathers::pathFromUtf8(path).filename());
}

namespace {

void put(std::vector<uint8_t>& out, uint64_t v, int bytes) {
	for (int i = 0; i < bytes; ++i) {
		out.push_back(static_cast<uint8_t>(v >> (8 * i)));
	}
}

uint64_t get(const uint8_t* p, int bytes) noexcept {
	uint64_t v = 0;
	for (int i = 0; i < bytes; ++i) {
		v |= static_cast<uint64_t>(p[i]) << (8 * i);
	}
	return v;
}

} // namespace

std::vector<uint8_t> encodePointer(bool has, const SamplePointer& p) {
	std::vector<uint8_t> out;
	const bool any = has && !p.path.empty() && p.path.size() <= kMaxPathBytes;
	out.reserve(kBodyHeaderBytes + (any ? p.path.size() : 0));
	out.insert(out.end(), { 'S', 'M', 'P', '1' });
	out.push_back(kBodyVersion);
	out.push_back(any ? (p.relative ? 1 : 2) : 0);
	put(out, 0, 2);
	put(out, any ? p.bytes : 0, 8);
	put(out, any ? p.hash : 0, 8);
	put(out, any ? p.path.size() : 0, 4);
	if (any) {
		out.insert(out.end(), p.path.begin(), p.path.end());
	}
	return out;
}

bool decodePointer(const uint8_t* data, size_t bytes, bool& has, SamplePointer& out) {
	if (data == nullptr || bytes < kBodyHeaderBytes || bytes > kMaxBodyBytes || std::memcmp(data, "SMP1", 4) != 0) {
		return false;
	}
	if (data[4] != kBodyVersion || get(data + 6, 2) != 0) {
		return false;
	}
	const uint8_t kind = data[5];
	if (kind > 2) {
		return false;
	}
	const uint64_t size = get(data + 8, 8);
	const uint64_t hash = get(data + 16, 8);
	const uint64_t pathBytes = get(data + 24, 4);
	if (pathBytes > kMaxPathBytes || kBodyHeaderBytes + pathBytes != bytes) {
		return false;
	}
	if (kind == 0) {
		if (pathBytes != 0 || size != 0 || hash != 0) {
			return false;
		}
		has = false;
		out = {};
		return true;
	}
	if (pathBytes == 0) {
		return false;
	}
	SamplePointer p;
	p.relative = kind == 1;
	p.bytes = size;
	p.hash = hash;
	p.path.assign(reinterpret_cast<const char*>(data + kBodyHeaderBytes), static_cast<size_t>(pathBytes));
	if (p.path.find('\0') != std::string::npos) {
		return false;
	}
	has = true;
	out = std::move(p);
	return true;
}

} // namespace feathers::fx::sampler
