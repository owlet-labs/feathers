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

#include "fx/sampler/sample_holder.h"

#include "device/utf8_path.h"

#include <filesystem>
#include <system_error>
#include <utility>

namespace feathers::fx::sampler {

namespace fs = std::filesystem;


FileFacts factsOf(const std::string& path) {
	FileFacts f;
	if (path.empty() || path.size() > kMaxPathBytes) {
		f.error = LoadError::BadPath;
		return f;
	}
	if (!hasAudioExtension(path)) {
		f.error = LoadError::BadExtension;
		return f;
	}
	std::error_code ec;
	const fs::path real = fs::canonical(feathers::pathFromUtf8(path), ec);
	if (ec) {
		f.error = LoadError::Missing;
		return f;
	}
	const fs::file_status st = fs::status(real, ec);
	if (ec || !fs::exists(st)) {
		f.error = LoadError::Missing;
		return f;
	}
	if (!fs::is_regular_file(st)) {
		f.error = LoadError::NotRegular;
		return f;
	}
	const uintmax_t size = fs::file_size(real, ec);
	if (ec) {
		f.error = LoadError::Unreadable;
		return f;
	}
	if (size > kMaxFileBytes) {
		f.error = LoadError::TooLarge;
		return f;
	}
	const auto when = fs::last_write_time(real, ec);
	f.mtime = ec ? 0 : static_cast<long long>(when.time_since_epoch().count());
	f.resolved = feathers::utf8Of(real);
	f.bytes = static_cast<uint64_t>(size);
	f.error = LoadError::Ok;
	return f;
}

std::string cacheKey(const FileFacts& f, uint64_t hash) {
	return f.resolved + '\n' + std::to_string(f.bytes) + '\n' + std::to_string(f.mtime) + '\n' + std::to_string(hash);
}



/// **THE FILE AT `path`, CHECKED, READ, HASHED AND DECODED** — or, when `expect` names it and an unchanged copy is alive, the
/// copy. `expect` (a patch's pointer): a size or hash that does not match is `DifferentFile`, and nothing else is taken.
Taken readSample(const std::string& path, const SamplePointer* expect) {
	Taken t;
	t.facts = factsOf(path);
	if (t.facts.error != LoadError::Ok) {
		t.error = t.facts.error;
		return t;
	}
	if (expect != nullptr) {
		if (t.facts.bytes != expect->bytes) {
			t.error = LoadError::DifferentFile;
			return t;
		}
		if (auto hit = cachedBuffers(cacheKey(t.facts, expect->hash)); hit != nullptr) {
			t.buffers = std::move(hit);
			t.hash = expect->hash;
			t.error = LoadError::Ok;
			return t;
		}
	}
	std::vector<uint8_t> bytes;
	t.error = readFileBounded(t.facts.resolved, bytes);
	if (t.error != LoadError::Ok) {
		return t;
	}
	t.hash = fnv1a64(bytes.data(), bytes.size());
	if (expect != nullptr && (t.hash != expect->hash || bytes.size() != expect->bytes)) {
		t.error = LoadError::DifferentFile;
		return t;
	}
	t.facts.bytes = bytes.size();
	const Decoded d = decodeBytes(bytes.data(), bytes.size());
	bytes.clear();
	bytes.shrink_to_fit();
	if (d.error != LoadError::Ok) {
		t.error = d.error;
		return t;
	}
	t.buffers = buildSampleBuffers(d);
	if (t.buffers == nullptr) {
		t.error = LoadError::Empty;
		return t;
	}
	rememberBuffers(cacheKey(t.facts, t.hash), t.buffers);
	t.error = LoadError::Ok;
	return t;
}

LoadResult holderLoadFile(SampleHolder& h, const std::string& path) {
	Taken t = readSample(path, nullptr);
	if (t.error != LoadError::Ok) {
		return LoadResult { false, reasonText(t.error) };
	}
	const std::string root = sampleRoot();
	h.hasPointer = true;
	h.pointer = pointerFor(t.facts.resolved, t.facts.bytes, t.hash, root);
	h.status = LoadError::Ok;
	h.outside = !isUnderRoot(t.facts.resolved, root);
	h.slot.post(makeSampleData(std::move(t.buffers), displayName(t.facts.resolved)));
	return LoadResult { true, {} };
}

void holderClear(SampleHolder& h) {
	h.hasPointer = false;
	h.pointer = {};
	h.status = LoadError::Ok;
	h.outside = false;
	h.slot.post(makeSampleData(nullptr, {}));
}

void holderFollow(SampleHolder& h, const SamplePointer& p) {
	h.hasPointer = true;
	h.pointer = p;
	const std::string root = sampleRoot();
	const std::string where = resolvePointer(p, root);
	if (where.empty()) {
		h.status = LoadError::BadPath;
		h.outside = false;
		h.slot.post(makeSampleData(nullptr, {}));
		return;
	}
	Taken t = readSample(where, &p);
	h.status = t.error;
	h.outside = t.error == LoadError::Ok && !isUnderRoot(t.facts.resolved, root);
	h.slot.post(makeSampleData(t.error == LoadError::Ok ? std::move(t.buffers) : nullptr, displayName(where)));
}

std::vector<uint8_t> holderBody(const SampleHolder& h) {
	return h.hasPointer ? encodePointer(true, h.pointer) : std::vector<uint8_t> {};
}

bool holderLoadBody(SampleHolder& h, const uint8_t* data, size_t bytes) {
	if (bytes == 0) {
		holderClear(h);
		return true;
	}
	bool has = false;
	SamplePointer p;
	if (!decodePointer(data, bytes, has, p)) {
		return false;
	}
	if (!has) {
		holderClear(h);
		return true;
	}
	holderFollow(h, p);
	return true;
}

} // namespace feathers::fx::sampler
