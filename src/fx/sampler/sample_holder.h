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

#pragma once

#include "device/registry.h"
#include "fx/sampler/sample_data.h"
#include "fx/sampler/sample_file.h"
#include "fx/sampler/sampler_types.h"

#include <cstdint>
#include <memory>
#include <string>

// THE BOUNDED LOADER AND A SAMPLE HELD BY A DEVICE: how a file becomes buffers (checked, read under its byte cap, hashed,
// decoded, cached by what identifies it), and the small holder a device other than the Sampler keeps (the FM Oscillator):
// its publishing slot, the pointer its patch stores, and why it is silent. MESSAGE THREAD, all of it.

namespace feathers::fx::sampler {

/// WHAT A FILE IS WITHOUT READING IT: refused by the same rules as a read (extension, a regular file after links, the byte
/// cap), and named by its resolved path, size and modification time, for the cache.
struct FileFacts {
	LoadError error = LoadError::Missing;
	std::string resolved;
	uint64_t bytes = 0;
	long long mtime = 0;
};

/// THE FACTS OF THE FILE AT `path`, or why it is refused.
[[nodiscard]] FileFacts factsOf(const std::string& path);
/// THE CACHE'S KEY for a file's content: its resolved path, size, modification time and the hash it was verified against.
[[nodiscard]] std::string cacheKey(const FileFacts& f, uint64_t hash);

struct Taken {
	LoadError error = LoadError::Unreadable;
	std::shared_ptr<const SampleBuffers> buffers;
	FileFacts facts;
	uint64_t hash = 0;
};

/// **THE FILE AT `path`, CHECKED, READ, HASHED AND DECODED** — or, when `expect` names it and an unchanged copy is alive, the
/// copy. `expect` (a patch's pointer): a size or hash that does not match is `DifferentFile`, and nothing else is taken.
[[nodiscard]] Taken readSample(const std::string& path, const SamplePointer* expect);
/// **A RECALLED POINTER'S FILE**: `where` (the pointer resolved), and when that cannot be read here (missing, unreadable, not a file) the
/// portal's path for it (`documentPathFinder`), before giving up. `failure` gets the "Not loaded" line naming every path tried, or is
/// cleared when one was read.
/// The finder is asked once per host path this session: a path it could not rescue is remembered until the path is read or a hand
/// load (`forgetUnreachableRecalls`), and a recall of it asks nothing.
[[nodiscard]] Taken readRecalled(const std::string& where, const SamplePointer& p, std::string* failure);
/// FORGET THE RECALLS THE FINDER COULD NOT RESCUE: every hand load that takes a file calls it.
void forgetUnreachableRecalls();

/// A SAMPLE A DEVICE HOLDS: the slot it publishes through (the audio thread adopts at its drain), the pointer the patch stores,
/// and why it is silent (`status`; `Ok` with a pointer is a sample that plays). `outside`: the file is outside the sample folder.
struct SampleHolder {
	SampleSlot slot;
	bool hasPointer = false;
	SamplePointer pointer;
	LoadError status = LoadError::Ok;
	bool outside = false;
	/// THE LAST HAND LOAD'S FAILURE, as its persistent line (`notLoadedLine`), until the next good load or a clear; and whether the pointer is good for this session only.
	std::string failure;
	bool sessionOnly = false;
};

/// A FILE CHOSEN BY HAND: a refusal leaves the sample that was there.
LoadResult holderLoadFile(SampleHolder& h, const std::string& path);
/// NO SAMPLE.
void holderClear(SampleHolder& h);
/// A PATCH'S POINTER, FOLLOWED: the sample if it is the same file; else silence, the pointer kept, and why.
void holderFollow(SampleHolder& h, const SamplePointer& p);
/// THE BODY: the pointer, or nothing with none (`encodePointer`'s bytes).
[[nodiscard]] std::vector<uint8_t> holderBody(const SampleHolder& h);
/// A BODY TAKEN: empty is no sample; bytes this build cannot read are refused (false, nothing changed).
bool holderLoadBody(SampleHolder& h, const uint8_t* data, size_t bytes);

} // namespace feathers::fx::sampler
