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
#include <utility>
#include <vector>

// THE HOSTED PLUGIN DEVICE'S SAVED BODY: which plugin it hosts and what that plugin saved, as bytes the device alone reads.
//
//     u8   version (3; 2 is read, with no exports)
//     u32  format length, then the format ("clap")
//     u32  plugin id length, then the id
//     u32  path length, then the path the plugin was opened from (display only: never opened)
//     u32  binding count (0..240), then per binding: u32 parameter id, u32 name length + name, f64 min, f64 max, u8 flags (1 stepped, 2 modulatable, 4 resting)
//     u32  export count (0..16), then per export: u32 output id, u32 name length + name, u8 flags (1 bipolar, 2 stereo; others passed over)      (version 3)
//     u32  blob length, then the plugin's own state (opaque to us)
//
// Little-endian lengths. `parseBody` is all-or-nothing and bounded by the bytes it is given: a length that runs past the end, a
// version this build does not know, or bytes left over refuse the whole body. A body that parses but names a plugin this build
// cannot host (another format, a file that is gone) is KEPT BYTE FOR BYTE by the device and written back unchanged.

namespace feathers::fx::plugin {

inline constexpr uint8_t kBodyVersion = 3;
/// THE VERSION BEFORE THE EXPORT BANK: read, as a body whose exports were never set (the device then prefills them).
inline constexpr uint8_t kBodyVersionNoExports = 2;
/// THE LARGEST BODY THE DEVICE WILL WRITE OR TAKE: a plugin's state blob is bounded here, and a bigger one is refused and never truncated.
inline constexpr size_t kMaxBodyBytes = size_t { 32 } << 20;
/// A STRING FIELD (format, id, path, a parameter's name) BEYOND THIS IS NOT A PLUGIN'S NAME.
inline constexpr size_t kMaxNameBytes = 4096;
/// HOW MANY OF THE PLUGIN'S PARAMETERS THE DEVICE'S CONTROLS CAN BE BOUND TO.
inline constexpr size_t kBankSize = 240;

/// ONE BOUND PARAMETER, as the body carries it: the plugin's own id and the declaration it had when it was bound (its name, range and
/// whether it is stepped), so a card can name the control and the mapping is known even while the plugin is missing.
struct Binding {
	uint32_t id = 0;
	std::string name;
	double min = 0.0;
	double max = 1.0;
	bool stepped = false;
	/// The plugin allows a host to modulate it (CLAP's `IS_MODULATABLE`), as it declared when this was bound.
	bool modulatable = false;
	/// **GIVEN ITS CONTROL BY THE HOST AND TAKEN BY NOBODY**: the control mirrors the plugin and drives nothing, and the plugin's own state is the truth for
	/// it. A hand, a route or a host pin takes it, for good.
	bool resting = false;

	friend bool operator==(const Binding&, const Binding&) = default;
};

/// ONE BOUND EXPORT, as the body carries it: the plugin's own output id and what it declared when it was bound, so a card can name it and a route keeps its
/// polarity while the plugin is missing.
struct ExportBinding {
	uint32_t id = 0;
	std::string name;
	bool bipolar = false;
	bool stereo = false;

	friend bool operator==(const ExportBinding&, const ExportBinding&) = default;
};

struct Body {
	std::string format;
	std::string id;
	std::string path;
	/// THE BOUND CONTROLS, control 0 first: control `k` of the bank drives the plugin's parameter `bindings[k].id`. A prefix: unbound controls are absent.
	std::vector<Binding> bindings;
	/// THE BOUND EXPORTS, export 0 first (a prefix), and whether they were ever set: a body read from version 2 has not been, and is prefilled.
	std::vector<ExportBinding> exports;
	bool exportsSet = false;
	std::vector<uint8_t> blob;
};

namespace detail {
inline void putU32(std::vector<uint8_t>& out, uint32_t v) {
	for (int i = 0; i < 4; ++i) {
		out.push_back(static_cast<uint8_t>((v >> (8 * i)) & 0xFFu));
	}
}
inline void putU64(std::vector<uint8_t>& out, uint64_t v) {
	for (int i = 0; i < 8; ++i) {
		out.push_back(static_cast<uint8_t>((v >> (8 * i)) & 0xFFu));
	}
}
inline void putBytes(std::vector<uint8_t>& out, const uint8_t* p, size_t n) {
	putU32(out, static_cast<uint32_t>(n));
	out.insert(out.end(), p, p + n);
}
inline void putDouble(std::vector<uint8_t>& out, double d) {
	uint64_t bits = 0;
	std::memcpy(&bits, &d, sizeof(bits));
	putU64(out, bits);
}
} // namespace detail

/// THE BODY'S BYTES, or false when it would exceed `kMaxBodyBytes`.
[[nodiscard]] inline bool encodeBody(const Body& b, std::vector<uint8_t>* out) {
	out->clear();
	if (b.format.size() > kMaxNameBytes || b.id.size() > kMaxNameBytes || b.path.size() > kMaxNameBytes
	    || b.blob.size() > kMaxBodyBytes || b.bindings.size() > kBankSize || b.exports.size() > kBankSize) {
		return false;
	}
	out->push_back(kBodyVersion);
	detail::putBytes(*out, reinterpret_cast<const uint8_t*>(b.format.data()), b.format.size());
	detail::putBytes(*out, reinterpret_cast<const uint8_t*>(b.id.data()), b.id.size());
	detail::putBytes(*out, reinterpret_cast<const uint8_t*>(b.path.data()), b.path.size());
	detail::putU32(*out, static_cast<uint32_t>(b.bindings.size()));
	for (const Binding& g : b.bindings) {
		if (g.name.size() > kMaxNameBytes) {
			return false;
		}
		detail::putU32(*out, g.id);
		detail::putBytes(*out, reinterpret_cast<const uint8_t*>(g.name.data()), g.name.size());
		detail::putDouble(*out, g.min);
		detail::putDouble(*out, g.max);
		out->push_back(static_cast<uint8_t>((g.stepped ? 1 : 0) | (g.modulatable ? 2 : 0) | (g.resting ? 4 : 0)));
	}
	detail::putU32(*out, static_cast<uint32_t>(b.exports.size()));
	for (const ExportBinding& e : b.exports) {
		if (e.name.size() > kMaxNameBytes) {
			return false;
		}
		detail::putU32(*out, e.id);
		detail::putBytes(*out, reinterpret_cast<const uint8_t*>(e.name.data()), e.name.size());
		out->push_back(static_cast<uint8_t>((e.bipolar ? 1 : 0) | (e.stereo ? 2 : 0)));
	}
	detail::putBytes(*out, b.blob.data(), b.blob.size());
	return out->size() <= kMaxBodyBytes;
}

/// THE BODY THESE BYTES HOLD, or false for bytes this build cannot read whole (`out` is then untouched).
[[nodiscard]] inline bool parseBody(const uint8_t* data, size_t bytes, Body* out) {
	if (data == nullptr || bytes < 1 || bytes > kMaxBodyBytes || (data[0] != kBodyVersion && data[0] != kBodyVersionNoExports)) {
		return false;
	}
	size_t at = 1;
	const auto u32 = [&](uint32_t* v) {
		if (bytes - at < 4) {
			return false;
		}
		*v = 0;
		for (int i = 0; i < 4; ++i) {
			*v |= static_cast<uint32_t>(data[at + static_cast<size_t>(i)]) << (8 * i);
		}
		at += 4;
		return true;
	};
	const auto span = [&](size_t limit, const uint8_t** p, size_t* n) {
		uint32_t len = 0;
		if (!u32(&len) || len > limit || len > bytes - at) {
			return false;
		}
		*p = data + at;
		*n = len;
		at += len;
		return true;
	};
	const auto f64 = [&](double* d) {
		if (bytes - at < 8) {
			return false;
		}
		uint64_t bits = 0;
		for (int i = 0; i < 8; ++i) {
			bits |= static_cast<uint64_t>(data[at + static_cast<size_t>(i)]) << (8 * i);
		}
		at += 8;
		std::memcpy(d, &bits, sizeof(*d));
		return true;
	};
	Body b;
	const uint8_t* p = nullptr;
	size_t n = 0;
	if (!span(kMaxNameBytes, &p, &n)) {
		return false;
	}
	b.format.assign(reinterpret_cast<const char*>(p), n);
	if (!span(kMaxNameBytes, &p, &n)) {
		return false;
	}
	b.id.assign(reinterpret_cast<const char*>(p), n);
	if (!span(kMaxNameBytes, &p, &n)) {
		return false;
	}
	b.path.assign(reinterpret_cast<const char*>(p), n);
	uint32_t count = 0;
	if (!u32(&count) || count > kBankSize) {
		return false;
	}
	for (uint32_t i = 0; i < count; ++i) {
		Binding g;
		if (!u32(&g.id) || !span(kMaxNameBytes, &p, &n)) {
			return false;
		}
		g.name.assign(reinterpret_cast<const char*>(p), n);
		if (!f64(&g.min) || !f64(&g.max) || bytes - at < 1) {
			return false;
		}
		const uint8_t flags = data[at++];
		g.stepped = (flags & 1) != 0;
		g.modulatable = (flags & 2) != 0;
		g.resting = (flags & 4) != 0;
		b.bindings.push_back(std::move(g));
	}
	if (data[0] >= kBodyVersion) {
		uint32_t exports = 0;
		if (!u32(&exports) || exports > kBankSize) {
			return false;
		}
		for (uint32_t i = 0; i < exports; ++i) {
			ExportBinding e;
			if (!u32(&e.id) || !span(kMaxNameBytes, &p, &n)) {
				return false;
			}
			e.name.assign(reinterpret_cast<const char*>(p), n);
			if (bytes - at < 1) {
				return false;
			}
			const uint8_t flags = data[at++];
			e.bipolar = (flags & 1) != 0;
			e.stereo = (flags & 2) != 0;
			b.exports.push_back(std::move(e));
		}
		b.exportsSet = true;
	}
	if (!span(kMaxBodyBytes, &p, &n)) {
		return false;
	}
	b.blob.assign(p, p + n);
	if (at != bytes) {
		return false;
	}
	*out = std::move(b);
	return true;
}

} // namespace feathers::fx::plugin
