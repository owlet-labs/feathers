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

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <optional>
#include <string_view>
#include <vector>

// THE SAMPLER'S FILE ROAD: what may be opened, how it is read, and the pointer a patch stores instead of audio.
//
// **A PATCH IS UNTRUSTED DATA, AND SO IS THE FILE IT NAMES.** Every bound is checked BEFORE the memory it guards is
// committed: the byte size before a byte is read, the frame count from the header before the decode buffer exists.
// What may be opened is a regular file (after symlinks are resolved: the TARGET is checked), named with an audio
// extension, opened read-only. A refusal names its reason and never substitutes another file.
//
// MESSAGE THREAD (or a loader thread) only: everything here allocates and may block on the disk.

namespace feathers::fx::sampler {

/// THE LARGEST FILE READ, checked against the file's size before reading: 256 MiB.
inline constexpr uint64_t kMaxFileBytes = 256ull * 1024ull * 1024ull;
/// THE MOST SAMPLES DECODED (frames x channels), checked against the header before the decode buffer is made: ten
/// minutes of stereo at 48 kHz, 230 MB of float.
inline constexpr uint64_t kMaxDecodedSamples = 10ull * 60ull * 48000ull * 2ull;
inline constexpr unsigned kMaxChannels = 2;
inline constexpr unsigned kMinFileRate = 8000;
inline constexpr unsigned kMaxFileRate = 384000;
/// A decoded sample's magnitude is held to this (a float file may carry any number): +18 dB over full scale.
inline constexpr float kMaxSampleMagnitude = 8.0f;
/// A path longer than this is not a path.
inline constexpr size_t kMaxPathBytes = 4096;

/// WHY A FILE WAS NOT TAKEN. `Ok` is a file taken.
enum class LoadError : uint8_t {
	Ok, ///< a file taken (not `None`: X11 defines that name as a macro)
	Missing,        ///< nothing at the path, or it could not be resolved
	NotRegular,     ///< a directory, a device, a FIFO, a socket (after symlinks)
	BadExtension,   ///< not .wav, .aif, .aiff or .flac
	TooLarge,       ///< over `kMaxFileBytes`
	Unreadable,     ///< it could not be opened or read to its end
	Malformed,      ///< the decoder refused its header
	TooLong,        ///< over `kMaxDecodedSamples`
	Truncated,      ///< fewer frames decoded than its header promises
	TooManyChannels,
	BadRate,
	Empty,          ///< no frames
	DifferentFile,  ///< a pointer's size or hash does not match the file found
	BadPath,        ///< the pointer's path is empty or over `kMaxPathBytes`
};
/// A short plain phrase for the card ("missing", "different file", ...). Never names a path.
[[nodiscard]] const char* reasonText(LoadError e) noexcept;

/// FNV-1a, 64 bit, over `bytes` (continuing from `state`): the content hash a pointer carries.
inline constexpr uint64_t kFnvOffset = 0xcbf29ce484222325ull;
[[nodiscard]] uint64_t fnv1a64(const uint8_t* data, size_t bytes, uint64_t state = kFnvOffset) noexcept;

/// Whether the name ends with an audio extension this road reads (case-insensitive).
[[nodiscard]] bool hasAudioExtension(std::string_view path) noexcept;
/// THE FILES A SAMPLE SURFACE TAKES BY A DROP, as the host's drag-and-drop regex (the extensions `hasAudioExtension` takes).
inline constexpr const char* kAudioDropRegex = R"(.*\.([wW][aA][vV]|[aA][iI][fF][fF]?|[fF][lL][aA][cC]))";

/// **THE FILE'S BYTES, BOUNDED.** Resolves `path` (symlinks followed), refuses anything but a regular file with an audio
/// extension, checks the size against `kMaxFileBytes` before reading, opens read-only, and reads it whole (refusing a
/// file that changed size under it). `out` is filled only on `Ok`.
[[nodiscard]] LoadError readFileBounded(const std::string& path, std::vector<uint8_t>& out);

/// A FILE, DECODED: one or two channels of float at the file's own rate, no padding.
struct Decoded {
	LoadError error = LoadError::Unreadable;
	unsigned channels = 0;
	double rate = 0.0;
	size_t frames = 0;
	std::vector<float> left;
	std::vector<float> right; ///< empty for a mono file
};
/// **DECODE BYTES ALREADY READ**: FLAC by its magic, everything else through the WAV/AIFF reader. Every bound is checked on
/// the header before the channel buffers are made; non-finite samples become 0 and magnitudes are held to
/// `kMaxSampleMagnitude`.
[[nodiscard]] Decoded decodeBytes(const uint8_t* data, size_t bytes);

/// **THE USER'S SAMPLE FOLDER**: `$FEATHERS_SAMPLE_ROOT` when set (tests), else `<home>/Documents/Owlet/Feathers/Samples`
/// (`USERPROFILE` on Windows, `HOME` elsewhere). Never created here. Empty when there is no home.
[[nodiscard]] std::string sampleRoot();

/// **WHAT A PATCH STORES IN PLACE OF AUDIO**: where the file is, and what it was.
struct SamplePointer {
	/// True: `path` is relative to the sample folder (a generic, '/'-separated path). False: absolute.
	bool relative = false;
	std::string path;
	uint64_t bytes = 0;
	uint64_t hash = 0;
	bool operator==(const SamplePointer&) const = default;
};
/// THE POINTER FOR A FILE THAT WAS TAKEN from `absolute` (resolved): relative when it sits under `root`, absolute otherwise.
[[nodiscard]] SamplePointer pointerFor(const std::string& absolute, uint64_t bytes, uint64_t hash, const std::string& root);
/// WHERE A POINTER POINTS, under `root` for a relative one. Empty for a pointer that cannot name a file.
[[nodiscard]] std::string resolvePointer(const SamplePointer& p, const std::string& root);
/// Whether a resolved file sits under the sample folder (a note on the card when it does not, not an error).
[[nodiscard]] bool isUnderRoot(const std::string& absolute, const std::string& root);
/// The file's name without its folders, for a label.
[[nodiscard]] std::string displayName(const std::string& path);

/// **A FILE HANDED OVER BY THE DOCUMENT PORTAL** (a sandboxed host's file chooser: `/run/user/<uid>/doc/<id>/<name>`, or
/// `/run/flatpak/doc/<id>/<name>` inside the sandbox): its document id, or nothing for any other path. Such a path is good
/// for this session only, so the pointer a patch stores is the host's own path, when it can be had (`setHostPathMapper`).
[[nodiscard]] std::optional<std::string> documentPortalId(std::string_view path);
/// TEST ONLY: the folders that hold portal documents (each a `.../doc`), in place of the two real ones; empty restores them.
void setDocumentPortalRootsForTest(std::vector<std::string> roots);
/// **THE HOST PATH OF A PORTAL DOCUMENT** (`path` its portal path), or empty when it cannot be had. The plugin installs the
/// one that asks the Documents portal (MESSAGE THREAD, bounded); none installed maps nothing.
using HostPathMapper = std::string (*)(const std::string& path);
void setHostPathMapper(HostPathMapper mapper);
[[nodiscard]] HostPathMapper hostPathMapper();
/// **THE PORTAL'S PATH FOR A HOST FILE ALREADY EXPORTED TO THIS SANDBOX** (`hostPath` a pointer's path that cannot be read here), or empty: the
/// road a recalled pointer tries before it says "Not loaded". The plugin installs the one that asks the Documents portal; none installed finds nothing.
using DocumentPathFinder = std::string (*)(const std::string& hostPath);
void setDocumentPathFinder(DocumentPathFinder finder);
[[nodiscard]] DocumentPathFinder documentPathFinder();
/// **WHERE A TAKEN FILE IS REMEMBERED**: `handed` is the path the editor was given, `resolved` the file it reached. A portal document
/// (named by the HANDED path: the portal's mount resolves to itself) is remembered by the host's own path when the mapper says it, else
/// by the handed path with `survives` false (a place that is gone after this session; the audio loaded is unaffected). Any other file by
/// its resolved path.
struct PointerPlace {
	std::string path;
	bool survives = true;
};
[[nodiscard]] PointerPlace pointerPlaceFor(const std::string& handed, const std::string& resolved);
/// **THE PERSISTENT LINE A FAILED LOAD LEAVES**: "Not loaded: <reason>", and the path (or URI) the editor was handed, so one look
/// says what the host gave. `where` empty: no path to show.
[[nodiscard]] std::string notLoadedLine(std::string_view reason, std::string_view where);
/// THE NOTE A SESSION-ONLY POINTER CARRIES (`PointerPlace::survives` false).
inline constexpr const char* kSessionOnlyNote = "its place is good for this session only (the portal path could not be mapped to the file's own)";

/// **THE BODY** (`device::BodyOps`), little-endian:
///
///     'S' 'M' 'P' '1'   magic
///     u8  version       1
///     u8  kind          0 no sample, 1 relative to the sample folder, 2 absolute
///     u16 reserved      0
///     u64 bytes         the file's size
///     u64 hash          FNV-1a 64 over the file's bytes
///     u32 pathBytes     at most kMaxPathBytes
///     ... path          UTF-8, no terminator
inline constexpr uint8_t kBodyVersion = 1;
inline constexpr size_t kBodyHeaderBytes = 4 + 4 + 8 + 8 + 4;
inline constexpr size_t kMaxBodyBytes = kBodyHeaderBytes + kMaxPathBytes;
/// An empty `path` with `has` false encodes "no sample".
[[nodiscard]] std::vector<uint8_t> encodePointer(bool has, const SamplePointer& p);
/// False, `has`/`out` untouched, for anything this build cannot read.
[[nodiscard]] bool decodePointer(const uint8_t* data, size_t bytes, bool& has, SamplePointer& out);

} // namespace feathers::fx::sampler
