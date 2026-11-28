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

#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

// THE HOSTED PLUGIN DEVICE'S SAVED BODY: which plugin it hosts and what that plugin saved, as bytes the device alone reads.
//
//     u8   version (1)
//     u32  format length, then the format ("clap")
//     u32  plugin id length, then the id
//     u32  path length, then the path the plugin was opened from
//     u32  blob length, then the plugin's own state (opaque to us)
//
// Little-endian lengths. `parseBody` is all-or-nothing and bounded by the bytes it is given: a length that runs past the end, a
// version this build does not know, or bytes left over refuse the whole body. A body that parses but names a plugin this build
// cannot host (another format, a file that is gone) is KEPT BYTE FOR BYTE by the device and written back unchanged.

namespace feathers::fx::plugin {

inline constexpr uint8_t kBodyVersion = 1;
/// THE LARGEST BODY THE DEVICE WILL WRITE OR TAKE: a plugin's state blob is bounded here, and a bigger one is refused and never truncated.
inline constexpr size_t kMaxBodyBytes = size_t { 32 } << 20;
/// A STRING FIELD (format, id, path) BEYOND THIS IS NOT A PLUGIN'S NAME.
inline constexpr size_t kMaxNameBytes = 4096;

struct Body {
	std::string format;
	std::string id;
	std::string path;
	std::vector<uint8_t> blob;
};

namespace detail {
inline void putU32(std::vector<uint8_t>& out, uint32_t v) {
	for (int i = 0; i < 4; ++i) {
		out.push_back(static_cast<uint8_t>((v >> (8 * i)) & 0xFFu));
	}
}
inline void putBytes(std::vector<uint8_t>& out, const uint8_t* p, size_t n) {
	putU32(out, static_cast<uint32_t>(n));
	out.insert(out.end(), p, p + n);
}
} // namespace detail

/// THE BODY'S BYTES, or false when it would exceed `kMaxBodyBytes`.
[[nodiscard]] inline bool encodeBody(const Body& b, std::vector<uint8_t>* out) {
	out->clear();
	if (b.format.size() > kMaxNameBytes || b.id.size() > kMaxNameBytes || b.path.size() > kMaxNameBytes
	    || b.blob.size() > kMaxBodyBytes) {
		return false;
	}
	out->push_back(kBodyVersion);
	detail::putBytes(*out, reinterpret_cast<const uint8_t*>(b.format.data()), b.format.size());
	detail::putBytes(*out, reinterpret_cast<const uint8_t*>(b.id.data()), b.id.size());
	detail::putBytes(*out, reinterpret_cast<const uint8_t*>(b.path.data()), b.path.size());
	detail::putBytes(*out, b.blob.data(), b.blob.size());
	return out->size() <= kMaxBodyBytes;
}

/// THE BODY THESE BYTES HOLD, or false for bytes this build cannot read whole (`out` is then untouched).
[[nodiscard]] inline bool parseBody(const uint8_t* data, size_t bytes, Body* out) {
	if (data == nullptr || bytes < 1 || bytes > kMaxBodyBytes || data[0] != kBodyVersion) {
		return false;
	}
	size_t at = 1;
	const auto take = [&](size_t limit, const uint8_t** p, size_t* n) {
		if (bytes - at < 4) {
			return false;
		}
		uint32_t len = 0;
		for (int i = 0; i < 4; ++i) {
			len |= static_cast<uint32_t>(data[at + static_cast<size_t>(i)]) << (8 * i);
		}
		at += 4;
		if (len > limit || len > bytes - at) {
			return false;
		}
		*p = data + at;
		*n = len;
		at += len;
		return true;
	};
	const uint8_t* p[4] = {};
	size_t n[4] = {};
	for (int i = 0; i < 4; ++i) {
		if (!take(i < 3 ? kMaxNameBytes : kMaxBodyBytes, &p[i], &n[i])) {
			return false;
		}
	}
	if (at != bytes) {
		return false;
	}
	out->format.assign(reinterpret_cast<const char*>(p[0]), n[0]);
	out->id.assign(reinterpret_cast<const char*>(p[1]), n[1]);
	out->path.assign(reinterpret_cast<const char*>(p[2]), n[2]);
	out->blob.assign(p[3], p[3] + n[3]);
	return true;
}

} // namespace feathers::fx::plugin
