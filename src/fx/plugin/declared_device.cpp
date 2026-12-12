/*
 * Copyright © 2026 Owlet Records
 *
 * This file is part of Feathers.
 *
 * Feathers is free software: you can redistribute it and/or modify it under the terms of the GNU
 * General Public License as published by the Free Software Foundation, either version 3 of the
 * License, or (at your option) any later version.
 *
 * Feathers is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without
 * even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with Feathers. If not,
 * see <https://www.gnu.org/licenses/>.
 */
#include "fx/plugin/declared_device.h"

#include "fx/plugin/plugin_types.h"

#include <filesystem>
#include <system_error>

#include "fx/plugin/plugin_body.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <deque>
#include <new>

namespace feathers::fx::plugin::declared {

namespace {

constexpr uint8_t kBodyVersionByte = 1;
constexpr uint32_t kMagic = 0x42434544u; // "DECB"
constexpr uint32_t kMaxName = 1024;
constexpr uint32_t kMaxPath = 4096;

void putU32(std::vector<uint8_t>& out, uint32_t v) {
	for (int i = 0; i < 4; ++i) {
		out.push_back(static_cast<uint8_t>(v >> (8 * i)));
	}
}

void putBytes(std::vector<uint8_t>& out, const void* data, size_t n) {
	putU32(out, static_cast<uint32_t>(n));
	const auto* p = static_cast<const uint8_t*>(data);
	out.insert(out.end(), p, p + n);
}

/// Every read checked: after a failure the rest answer nothing.
struct Reader {
	const uint8_t* at;
	size_t left;
	bool ok = true;
	uint32_t u32() {
		uint32_t v = 0;
		ok = ok && left >= 4;
		if (ok) {
			for (int i = 0; i < 4; ++i) {
				v |= static_cast<uint32_t>(at[i]) << (8 * i);
			}
			at += 4;
			left -= 4;
		}
		return v;
	}
	/// The next counted run of at most `most` bytes.
	std::pair<const uint8_t*, size_t> run(size_t most) {
		const uint32_t n = u32();
		ok = ok && n <= most && n <= left;
		if (!ok) {
			return { nullptr, 0 };
		}
		const uint8_t* from = at;
		at += n;
		left -= n;
		return { from, n };
	}
	std::string text(size_t most) {
		const auto [from, n] = run(most);
		return from != nullptr ? std::string(reinterpret_cast<const char*>(from), n) : std::string {};
	}
};

struct Known {
	const hosting::DeclaredShape* shape = nullptr;
	std::string name;
	/// The shape's tag with an end to it, as a descriptor names itself.
	std::string tag;
	uint64_t serial = 0;
	/// The declared controls, then the host's own enable (`host.enable`).
	std::vector<device::ParamDesc> params;
	device::Descriptor descriptor {};
};

/// THE TAGS KNOWN: slots filled once, in order, and read without a lock. What a slot points at is never freed.
constexpr size_t kMaxKnown = 512;
std::array<std::atomic<const Known*>, kMaxKnown> slots {};

std::deque<Known>& storage() {
	static auto* all = new std::deque<Known>;
	return *all;
}

const Known* knownBy(const char* tag) noexcept {
	for (const auto& slot : slots) {
		const Known* k = slot.load(std::memory_order_acquire);
		if (k == nullptr) {
			break;
		}
		if (device::sameTag(k->descriptor.traits.tag, tag)) {
			return k;
		}
	}
	return nullptr;
}

} // namespace

bool encodeBody(const Body& body, std::vector<uint8_t>* out) {
	out->clear();
	const std::vector<uint8_t> said = hosting::encodeDeclaration(body.said);
	if (body.pluginId.empty() || body.pluginId.size() > kMaxName || body.name.size() > kMaxName || body.path.size() > kMaxPath
	    || said.size() > hosting::kMaxDeclarationBytes || body.state.size() > kMaxBodyBytes) {
		return false;
	}
	putU32(*out, kMagic);
	out->push_back(kBodyVersionByte);
	putBytes(*out, body.pluginId.data(), body.pluginId.size());
	putBytes(*out, body.name.data(), body.name.size());
	putBytes(*out, body.path.data(), body.path.size());
	putBytes(*out, said.data(), said.size());
	putBytes(*out, body.state.data(), body.state.size());
	return out->size() <= kMaxBodyBytes;
}

bool parseBody(const uint8_t* data, size_t bytes, Body* out) {
	if (data == nullptr || bytes > kMaxBodyBytes) {
		return false;
	}
	Reader r { data, bytes };
	if (r.u32() != kMagic || !r.ok || r.left < 1 || *r.at != kBodyVersionByte) {
		return false;
	}
	++r.at;
	--r.left;
	Body body;
	body.pluginId = r.text(kMaxName);
	body.name = r.text(kMaxName);
	body.path = r.text(kMaxPath);
	const auto [said, saidBytes] = r.run(hosting::kMaxDeclarationBytes);
	if (said == nullptr || !hosting::parseDeclaration(said, saidBytes, &body.said)) {
		return false;
	}
	const auto [state, stateBytes] = r.run(kMaxBodyBytes);
	if (state != nullptr) {
		body.state.assign(state, state + stateBytes);
	}
	if (!r.ok || r.left != 0 || body.pluginId.empty()) {
		return false;
	}
	*out = std::move(body);
	return true;
}

namespace {
/// `learn`, with what the plugin declares now where the caller has just read it (`now`); else it is looked for.
const device::Descriptor* learnAsNow(const char* tag, const uint8_t* data, size_t bytes, std::string* why, const hosting::Declaration* now) {
	std::string reason;
	std::string& say = why != nullptr ? *why : reason;
	say.clear();
	Body body;
	if (tag == nullptr || !parseBody(data, bytes, &body)) {
		say = "its saved contents cannot be read";
		return nullptr;
	}
	const device::Tag own = hosting::tagFor(body.pluginId);
	if (!device::sameTag(own.data(), tag)) {
		say = "it is filed under another plugin's tag";
		return nullptr;
	}
	if (const Known* k = knownBy(tag); k != nullptr) {
		if (k->shape->pluginId != body.pluginId) {
			say = "another plugin holds its tag";
			return nullptr;
		}
		// KNOWN ALREADY: the saved declaration must still be one a host would take.
		say = hosting::admissionRefusal(body.said);
		return say.empty() ? &k->descriptor : nullptr;
	}
	say = hosting::admissionRefusal(body.said);
	if (!say.empty()) {
		return nullptr;
	}
	// THE LIVE DECLARATION WINS where the plugin is here and a host can take it: the device is made of what it declares now, with what only the patch knows of
	// kept beside it. A plugin that is not here (or whose declaration, so merged, a host would not take) leaves the saved one.
	hosting::Declaration said = body.said;
	hosting::Declaration live;
	if (now != nullptr) {
		live = *now;
	}
	if ((now != nullptr || liveDeclarationOf(body.pluginId, &live)) && hosting::admissionRefusal(live).empty()) {
		if (hosting::Declaration merged = hosting::mergeDeclarations(live, body.said); hosting::admissionRefusal(merged).empty()) {
			said = std::move(merged);
		}
	}
	const hosting::DeclaredShape* shape = hosting::admitDeclaration(body.pluginId, said, &say);
	if (shape == nullptr) {
		return nullptr;
	}
	size_t at = 0;
	while (at < kMaxKnown && slots[at].load(std::memory_order_relaxed) != nullptr) {
		++at;
	}
	if (at == kMaxKnown) {
		say = "too many declared plugins in one session";
		return nullptr;
	}
	static uint64_t serial = 0;
	Known& k = storage().emplace_back();
	k.shape = shape;
	k.name = body.name.empty() ? body.pluginId : body.name;
	k.serial = ++serial;
	k.tag.assign(shape->tag.begin(), shape->tag.end());
	k.params = shape->params;
	device::ParamDesc enable = kDescriptor.params[kEnableControl];
	enable.key = "host.enable";
	k.params.push_back(enable);
	k.descriptor = device::Descriptor {
		.traits = { .tag = k.tag.c_str(), .name = k.name.c_str(), .hasCard = false, .hasExpanded = false, .perVoiceControl = -1,
		            .enableControl = static_cast<int>(shape->params.size()),
		            .retiredKeys = shape->carried,
		            // ITS SOURCES COME FROM THE PLUGIN'S PROCESS CALLS, as the Plugin device's exports do.
		            .outputsFromAudio = !shape->outputs.empty() },
		.params = k.params,
		.outputs = shape->outputs,
		.audio = &declaredAudioOps(),
		.mod = shape->outputs.empty() ? nullptr : &declaredModOps(),
		.notes = &kNoteOps,
		.body = &declaredBodyOps(),
		.category = device::Category::Utility,
	};
	slots[at].store(&k, std::memory_order_release);
	return &k.descriptor;
}
} // namespace

const device::Descriptor* learn(const char* tag, const uint8_t* data, size_t bytes, std::string* why) { return learnAsNow(tag, data, bytes, why, nullptr); }

const device::Descriptor* find(const char* tag) noexcept {
	const Known* k = tag != nullptr ? knownBy(tag) : nullptr;
	return k != nullptr ? &k->descriptor : nullptr;
}

const hosting::DeclaredShape* shapeOf(const std::string& pluginId) noexcept {
	const device::Tag tag = hosting::tagFor(pluginId);
	const Known* k = knownBy(tag.data());
	return k != nullptr && k->shape->pluginId == pluginId ? k->shape : nullptr;
}

namespace {
/// What picked files declared, while they stand. MESSAGE THREAD.
hosting::DeclarationCache& remembered() {
	static hosting::DeclarationCache seen;
	return seen;
}
} // namespace

std::string arrivalFor(const std::string& pluginId, const std::string& name, const std::string& path, std::vector<uint8_t>* body) {
	body->clear();
	hosting::DeclarationCache& seen = remembered();
	std::error_code sizeFailed;
	std::error_code timeFailed;
	const auto size = static_cast<uint64_t>(std::filesystem::file_size(path, sizeFailed));
	const auto mtime = static_cast<int64_t>(std::filesystem::last_write_time(path, timeFailed).time_since_epoch().count());
	const bool dated = !sizeFailed && !timeFailed; // a bundle has no size of its own: read every time
	const hosting::DeclarationCache::Entry* known = dated ? seen.find(pluginId, path, size, mtime) : nullptr;
	hosting::DeclarationCache::Entry read;
	if (known == nullptr) {
		read = { pluginId, path, dated ? size : 0u, dated ? mtime : 0, {}, {} };
		read.refusal = declarationIn(path, pluginId, &read.said) ? hosting::admissionRefusal(read.said) : std::string("it declares nothing");
		if (dated) {
			seen.put(read);
		}
		known = &read;
	}
	if (!known->refusal.empty()) {
		return {};
	}
	Body made;
	made.pluginId = pluginId;
	made.name = name;
	made.path = path;
	made.said = known->said;
	// WITHOUT THE UNDECLARED PARAMETERS: the device takes them from the plugin, and a parameter the patch does not name yet takes the plugin's own value.
	std::erase_if(made.said.controls, [](const hosting::Declaration::Control& c) { return (c.flags & hosting::kPlainControl) != 0u; });
	const device::Tag tag = hosting::tagFor(pluginId);
	const std::string tagged(tag.begin(), tag.end());
	if (!encodeBody(made, body) || learnAsNow(tagged.c_str(), body->data(), body->size(), nullptr, &known->said) == nullptr) {
		body->clear();
		return {};
	}
	return tagged;
}

const hosting::DeclaredShape* shapeOfDescriptor(const device::Descriptor* descriptor) noexcept {
	for (const auto& slot : slots) {
		const Known* k = slot.load(std::memory_order_acquire);
		if (k == nullptr) {
			break;
		}
		if (&k->descriptor == descriptor) {
			return k->shape;
		}
	}
	return nullptr;
}

uint64_t serialOf(const device::Descriptor* descriptor) noexcept {
	for (const auto& slot : slots) {
		const Known* k = slot.load(std::memory_order_acquire);
		if (k == nullptr) {
			break;
		}
		if (&k->descriptor == descriptor) {
			return k->serial;
		}
	}
	return 0;
}

void forgetAllForTest() {
	for (auto& slot : slots) {
		slot.store(nullptr, std::memory_order_release);
	}
	remembered() = {};
}

} // namespace feathers::fx::plugin::declared