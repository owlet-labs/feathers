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
#include <map>
#include <mutex>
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
	f.resolved = feathers::utf8Of(real);
	f.bytes = static_cast<uint64_t>(size);
	f.error = LoadError::Ok;
	return f;
}

std::string cacheKey(const FileFacts& f, uint64_t hash) {
	// BY CONTENT: the path, the size and the hash of the bytes read. A modification time is no part of it (a rewrite within one tick, or one that restores the time, keeps it).
	return f.resolved + '\n' + std::to_string(f.bytes) + '\n' + std::to_string(hash);
}



/// **THE FILE AT `path`, CHECKED, READ, HASHED AND DECODED** — or, when `expect` names it and a copy decoded from the same bytes is alive, that
/// copy (the decode is skipped, never the read: a file's identity is its content). `expect` (a patch's pointer): a size or hash that does not match is `DifferentFile`, and nothing else is taken.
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
	if (expect != nullptr) {
		// THE BYTES ARE THE POINTER'S (size and hash match what was read just now): a copy decoded from the same bytes is this file's, so only the decode is skipped.
		if (auto hit = cachedBuffers(cacheKey(t.facts, t.hash)); hit != nullptr) {
			t.buffers = std::move(hit);
			t.error = LoadError::Ok;
			return t;
		}
	}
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

namespace {
// THE RECALLS THE FINDER COULD NOT RESCUE, this session: host path to the portal path it gave ("" for none). A recall of one of them
// asks the finder nothing (a patch reloaded, an undo, an edit that reloads a body would each cost a bounded bus round trip
// otherwise). An entry goes when its host path is read, or when a hand load clears them all (a file just picked may be one the
// portal now holds). Message thread; the lock is for a host that loads state from another non-audio thread.
std::mutex gUnreachableMutex;
std::map<std::string, std::string>& unreachableRecalls() {
	static std::map<std::string, std::string> m;
	return m;
}
void forgetUnreachable(const std::string& where) {
	const std::lock_guard<std::mutex> lock(gUnreachableMutex);
	unreachableRecalls().erase(where);
}
} // namespace

void forgetUnreachableRecalls() {
	const std::lock_guard<std::mutex> lock(gUnreachableMutex);
	unreachableRecalls().clear();
}

Taken readRecalled(const std::string& where, const SamplePointer& p, std::string* failure) {
	Taken t = readSample(where, &p);
	std::string tried = where;
	const bool unreachable = t.error == LoadError::Missing || t.error == LoadError::Unreadable || t.error == LoadError::NotRegular;
	if (t.error == LoadError::Ok) {
		forgetUnreachable(where);
	}
	else if (unreachable) {
		if (const DocumentPathFinder find = documentPathFinder(); find != nullptr) {
			std::string doc;
			bool known = false;
			{
				const std::lock_guard<std::mutex> lock(gUnreachableMutex);
				if (const auto at = unreachableRecalls().find(where); at != unreachableRecalls().end()) {
					known = true;
					doc = at->second;
				}
			}
			if (!known) {
				doc = find(where);
			}
			if (!doc.empty() && doc != where) {
				Taken viaPortal = readSample(doc, &p);
				tried += ", then " + doc;
				if (viaPortal.error == LoadError::Ok) {
					t = std::move(viaPortal);
				}
			}
			if (t.error == LoadError::Ok) {
				forgetUnreachable(where);
			}
			else if (!known) {
				const std::lock_guard<std::mutex> lock(gUnreachableMutex);
				unreachableRecalls()[where] = doc;
			}
		}
	}
	if (failure != nullptr) {
		*failure = t.error == LoadError::Ok ? std::string {} : notLoadedLine(reasonText(t.error), tried);
	}
	return t;
}

LoadResult holderLoadFile(SampleHolder& h, const std::string& path) {
	Taken t = readSample(path, nullptr);
	if (t.error != LoadError::Ok) {
		h.failure = notLoadedLine(reasonText(t.error), path);
		return LoadResult { false, reasonText(t.error) };
	}
	const std::string root = sampleRoot();
	const PointerPlace place = pointerPlaceFor(path, t.facts.resolved); // a portal document by the host's own path, when the portal says it
	h.hasPointer = true;
	h.pointer = pointerFor(place.path, t.facts.bytes, t.hash, root);
	h.status = LoadError::Ok;
	h.outside = !isUnderRoot(place.path, root);
	h.sessionOnly = !place.survives;
	h.failure.clear();
	forgetUnreachableRecalls();
	h.slot.post(makeSampleData(std::move(t.buffers), displayName(t.facts.resolved)));
	return LoadResult { true, {} };
}

void holderClear(SampleHolder& h) {
	h.hasPointer = false;
	h.pointer = {};
	h.status = LoadError::Ok;
	h.outside = false;
	h.sessionOnly = false;
	h.failure.clear();
	h.slot.post(makeSampleData(nullptr, {}));
}

void holderFollow(SampleHolder& h, const SamplePointer& p) {
	h.hasPointer = true;
	h.pointer = p;
	const std::string root = sampleRoot();
	const std::string where = resolvePointer(p, root);
	h.sessionOnly = documentPortalId(where).has_value();
	if (where.empty()) {
		h.status = LoadError::BadPath;
		h.outside = false;
		h.slot.post(makeSampleData(nullptr, {}));
		return;
	}
	Taken t = readRecalled(where, p, &h.failure);
	h.status = t.error;
	h.outside = t.error == LoadError::Ok && !isUnderRoot(where, root);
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
