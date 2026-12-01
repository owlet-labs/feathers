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
#include "hosting/declared.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <fstream>
#include <memory>
#include <set>
#include <system_error>

namespace feathers::hosting {

namespace {

constexpr uint32_t kMaxRetired = 4096;

/// Whether `table` is large enough to hold the entry at `member`.
template <typename F>
bool holds(const owlet_plugin_declaration& table, F owlet_plugin_declaration::*member) {
	const auto* base = reinterpret_cast<const char*>(&table);
	const auto at = static_cast<size_t>(reinterpret_cast<const char*>(&(table.*member)) - base);
	return table.size >= at + sizeof(F) && (table.*member) != nullptr;
}

template <size_t N>
std::string words(const char (&text)[N]) {
	return std::string(text, strnlen(text, N));
}

/// A name or a sentence of a length a table can carry, with no end inside it.
bool goodText(const std::string& s) { return s.size() < OWLET_NAME_SIZE && s.find('\0') == std::string::npos; }

bool goodKey(const std::string& key) {
	return !key.empty() && key.size() < OWLET_KEY_SIZE
	       && std::all_of(key.begin(), key.end(), [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '.'; });
}

device::Unit unitOf(uint32_t unit) {
	if (unit == OWLET_UNIT_PERCENT) {
		return device::Unit::Percent;
	}
	return unit == OWLET_UNIT_DECIBEL ? device::Unit::Decibel : device::Unit::Number; // hertz and seconds are linear here, and said as numbers
}

} // namespace

bool readDeclaration(const owlet_plugin_declaration* table, Declaration* out, std::string* why, std::vector<uint32_t>* at) {
	const auto refuse = [&](const char* reason) {
		*why = reason;
		return false;
	};
	*out = {};
	if (table == nullptr || table->size < sizeof(uint32_t) || !holds(*table, &owlet_plugin_declaration::control_count)
	    || !holds(*table, &owlet_plugin_declaration::control_info)) {
		return refuse("the plugin's declaration table is incomplete");
	}
	const uint32_t controls = table->control_count(table->ctx);
	if (controls > kMaxDeclaredControls) {
		return refuse("it declares more controls than a device can hold");
	}
	std::vector<uint32_t> kept; // the table index of each control taken
	std::vector<uint32_t> placed(controls, OWLET_NONE); // and where each index of the table went
	for (uint32_t i = 0; i < controls; ++i) {
		auto info = std::make_unique<owlet_control_info>();
		std::memset(info.get(), 0, sizeof(*info));
		info->size = sizeof(*info);
		info->gate = OWLET_NONE;
		info->param_id = OWLET_NONE;
		if (!table->control_info(table->ctx, i, info.get())) {
			return refuse("a control it declares cannot be read");
		}
		if (info->kind > OWLET_CONTROL_CHOICE) {
			continue; // a kind this host does not know: the rest stands
		}
		placed[i] = static_cast<uint32_t>(out->controls.size());
		kept.push_back(i);
		Declaration::Control c;
		c.key = words(info->key);
		c.name = words(info->name);
		c.tooltip = words(info->tooltip);
		c.kind = info->kind;
		c.flags = info->flags & ~(kRetainedControl | kPlainControl);
		c.unit = info->unit;
		c.min = info->min;
		c.max = info->max;
		c.def = info->def;
		c.gate = info->gate;
		c.gateMask = info->gate_mask;
		c.paramId = info->param_id;
		if (c.kind == OWLET_CONTROL_CHOICE) {
			if (info->choices > kMaxDeclaredChoices || !holds(*table, &owlet_plugin_declaration::choice_name)) {
				return refuse("a choice it declares has too many entries, or no names");
			}
			for (uint32_t n = 0; n < info->choices; ++n) {
				char name[OWLET_NAME_SIZE] = {};
				if (!table->choice_name(table->ctx, i, n, name, sizeof(name))) {
					return refuse("a choice's name cannot be read");
				}
				c.choices.push_back(words(name));
			}
		}
		out->controls.push_back(std::move(c));
	}
	// A GATE counts by the table's own indices: it follows the control it names, and goes with one left out. One naming nothing is left for admission to refuse.
	for (Declaration::Control& c : out->controls) {
		if (c.gate < placed.size()) {
			c.gate = placed[c.gate];
			c.gateMask = c.gate == OWLET_NONE ? 0u : c.gateMask;
		}
	}
	if (at != nullptr) {
		*at = std::move(kept);
	}
	if (holds(*table, &owlet_plugin_declaration::source_count) && holds(*table, &owlet_plugin_declaration::source_info)) {
		const uint32_t sources = table->source_count(table->ctx);
		if (sources > device::kMaxDeviceOutputs) {
			return refuse("it declares more sources than a device can have");
		}
		for (uint32_t i = 0; i < sources; ++i) {
			auto info = std::make_unique<owlet_source_info>();
			std::memset(info.get(), 0, sizeof(*info));
			info->size = sizeof(*info);
			if (!table->source_info(table->ctx, i, info.get())) {
				return refuse("a source it declares cannot be read");
			}
			out->sources.push_back({ words(info->key), words(info->name), info->flags });
		}
	}
	if (holds(*table, &owlet_plugin_declaration::retired_count) && holds(*table, &owlet_plugin_declaration::retired_key)) {
		const uint32_t retired = std::min<uint32_t>(table->retired_count(table->ctx), kMaxRetired);
		for (uint32_t i = 0; i < retired; ++i) {
			char key[OWLET_KEY_SIZE] = {};
			if (table->retired_key(table->ctx, i, key, sizeof(key))) {
				out->retired.push_back(words(key));
			}
		}
	}
	return true;
}

std::string admissionRefusal(const Declaration& d) {
	if (d.controls.empty()) {
		return "it declares no controls";
	}
	if (d.controls.size() > kMaxDeclaredControls || d.sources.size() > device::kMaxDeviceOutputs) {
		return "it declares more than a device can hold";
	}
	const std::set<std::string> retired(d.retired.begin(), d.retired.end());
	std::set<std::string> keys;
	for (size_t i = 0; i < d.controls.size(); ++i) {
		const Declaration::Control& c = d.controls[i];
		const std::string who = "control '" + c.key + "'";
		if (!goodKey(c.key)) {
			return who + ": a key is made of a-z, 0-9, _ and .";
		}
		if (c.key.rfind("host.", 0) == 0) {
			return who + ": a key beginning host. is the host's own";
		}
		// AN UNDECLARED PARAMETER'S ENTRY is a number under its own parameter's key, and nothing else is under such a key.
		const bool plain = (c.flags & kPlainControl) != 0u;
		if ((plain || c.key.rfind("param.", 0) == 0) && !(plain && c.kind == OWLET_CONTROL_NUMBER && c.paramId != OWLET_NONE && c.key == plainKey(c.paramId))) {
			return who + ": a key beginning param. is the host's own";
		}
		if (!keys.insert(c.key).second) {
			return who + ": declared twice";
		}
		if (retired.count(c.key) != 0 && (c.flags & kRetainedControl) == 0u) {
			return who + ": reuses a retired key";
		}
		if (c.name.empty()) {
			return who + ": has no name";
		}
		if (!goodText(c.name) || !goodText(c.tooltip) || !std::all_of(c.choices.begin(), c.choices.end(), goodText) || c.choices.size() > kMaxDeclaredChoices) {
			return who + ": a text too long or broken";
		}
		if (c.kind > OWLET_CONTROL_CHOICE) {
			return who + ": a kind this host does not know";
		}
		if (c.kind == OWLET_CONTROL_NUMBER && !(std::isfinite(c.min) && std::isfinite(c.max) && c.min < c.max && c.def >= c.min && c.def <= c.max)) {
			return who + ": its range or default makes no sense";
		}
		if (c.kind == OWLET_CONTROL_CHOICE
		    && (c.choices.size() < 2 || std::any_of(c.choices.begin(), c.choices.end(), [](const std::string& n) { return n.empty(); })
		        || !(c.def >= 0.0 && c.def < static_cast<double>(c.choices.size()) && c.def == std::floor(c.def)))) {
			return who + ": a choice needs two named entries or more, and a default among them";
		}
		if (c.kind == OWLET_CONTROL_SWITCH && c.def != 0.0 && c.def != 1.0) {
			return who + ": a switch rests at 0 or 1";
		}
		if (c.gate != OWLET_NONE) {
			// THE GATE IS A SWITCH OR A CHOICE OF AT MOST 32, declared among the first 32 and not the control itself.
			const bool real = c.gate < 32u && c.gate < d.controls.size() && c.gate != i && c.gateMask != 0u;
			const Declaration::Control* g = real ? &d.controls[c.gate] : nullptr;
			if (g == nullptr || !(g->kind == OWLET_CONTROL_SWITCH || (g->kind == OWLET_CONTROL_CHOICE && g->choices.size() <= 32))) {
				return who + ": it is gated by something that cannot gate it";
			}
		}
	}
	std::set<std::string> sources;
	for (const Declaration::Source& s : d.sources) {
		if (!goodKey(s.key) || !sources.insert(s.key).second || s.name.empty() || !goodText(s.name)) {
			return "source '" + s.key + "': needs a key of its own and a name";
		}
	}
	if (d.retired.size() > kMaxRetired || !std::all_of(d.retired.begin(), d.retired.end(), goodKey)) {
		return "its retired keys are not keys, or are too many";
	}
	if (encodeDeclaration(d).size() > kMaxDeclarationBytes) {
		return "it says more than a saved patch keeps";
	}
	return {};
}

namespace {

constexpr uint32_t kDeclarationVersion = 1;
constexpr uint32_t kCacheVersion = 1;
constexpr uint32_t kCacheMagic = 0x4C434544u; // "DECL"
constexpr uint32_t kMaxText = 4096;
constexpr uint32_t kMaxEntries = 4096;
constexpr uint64_t kMaxCacheBytes = 64u << 20;

/// LITTLE-ENDIAN whatever the machine, strings by length.
struct Writer {
	std::vector<uint8_t> out;
	void u32(uint32_t v) {
		for (int i = 0; i < 4; ++i) {
			out.push_back(static_cast<uint8_t>(v >> (8 * i)));
		}
	}
	void u64(uint64_t v) {
		u32(static_cast<uint32_t>(v));
		u32(static_cast<uint32_t>(v >> 32));
	}
	void f64(double v) { u64(std::bit_cast<uint64_t>(v)); }
	void text(const std::string& s) {
		const auto n = static_cast<uint32_t>(std::min<size_t>(s.size(), kMaxText));
		u32(n);
		out.insert(out.end(), s.begin(), s.begin() + n);
	}
};

/// Every read is checked; once one fails the rest answer nothing and `ok` stays false.
struct Reader {
	const uint8_t* at;
	size_t left;
	bool ok = true;
	bool take(size_t n) {
		ok = ok && n <= left;
		return ok;
	}
	uint32_t u32() {
		uint32_t v = 0;
		if (take(4)) {
			for (int i = 0; i < 4; ++i) {
				v |= static_cast<uint32_t>(at[i]) << (8 * i);
			}
			at += 4;
			left -= 4;
		}
		return v;
	}
	uint64_t u64() {
		const uint64_t low = u32();
		return low | (static_cast<uint64_t>(u32()) << 32);
	}
	double f64() { return std::bit_cast<double>(u64()); }
	std::string text() {
		const uint32_t n = u32();
		std::string s;
		ok = ok && n <= kMaxText;
		if (take(n)) {
			s.assign(reinterpret_cast<const char*>(at), n);
			at += n;
			left -= n;
		}
		return s;
	}
	/// A count of things, none when it is over `most` (and then not ok).
	uint32_t count(uint32_t most) {
		const uint32_t n = u32();
		ok = ok && n <= most;
		return ok ? n : 0u;
	}
};

void write(Writer& w, const Declaration& d) {
	w.u32(kDeclarationVersion);
	w.u32(0u); // a word once used, written 0 and passed over
	w.u32(static_cast<uint32_t>(d.controls.size()));
	for (const Declaration::Control& c : d.controls) {
		w.text(c.key);
		w.text(c.name);
		w.text(c.tooltip);
		w.u32(c.kind);
		w.u32(c.flags);
		w.u32(c.unit);
		w.f64(c.min);
		w.f64(c.max);
		w.f64(c.def);
		w.u32(static_cast<uint32_t>(c.choices.size()));
		for (const std::string& n : c.choices) {
			w.text(n);
		}
		w.u32(c.gate);
		w.u32(c.gateMask);
		w.u32(c.paramId);
	}
	w.u32(static_cast<uint32_t>(d.sources.size()));
	for (const Declaration::Source& s : d.sources) {
		w.text(s.key);
		w.text(s.name);
		w.u32(s.flags);
	}
	w.u32(static_cast<uint32_t>(d.retired.size()));
	for (const std::string& key : d.retired) {
		w.text(key);
	}
}

void read(Reader& r, Declaration* d) {
	*d = {};
	r.ok = r.ok && r.u32() == kDeclarationVersion;
	(void)r.u32(); // a word once used
	for (uint32_t i = 0, n = r.count(static_cast<uint32_t>(kMaxDeclaredControls)); i < n && r.ok; ++i) {
		Declaration::Control c;
		c.key = r.text();
		c.name = r.text();
		c.tooltip = r.text();
		c.kind = r.u32();
		c.flags = r.u32();
		c.unit = r.u32();
		c.min = r.f64();
		c.max = r.f64();
		c.def = r.f64();
		for (uint32_t k = 0, choices = r.count(kMaxDeclaredChoices); k < choices && r.ok; ++k) {
			c.choices.push_back(r.text());
		}
		c.gate = r.u32();
		c.gateMask = r.u32();
		c.paramId = r.u32();
		d->controls.push_back(std::move(c));
	}
	for (uint32_t i = 0, n = r.count(static_cast<uint32_t>(device::kMaxDeviceOutputs)); i < n && r.ok; ++i) {
		Declaration::Source s;
		s.key = r.text();
		s.name = r.text();
		s.flags = r.u32();
		d->sources.push_back(std::move(s));
	}
	for (uint32_t i = 0, n = r.count(kMaxRetired); i < n && r.ok; ++i) {
		d->retired.push_back(r.text());
	}
}

} // namespace

std::vector<uint8_t> encodeDeclaration(const Declaration& d) {
	Writer w;
	write(w, d);
	return std::move(w.out);
}

bool parseDeclaration(const uint8_t* data, size_t bytes, Declaration* out) {
	if (data == nullptr || bytes > kMaxDeclarationBytes) {
		return false;
	}
	Reader r { data, bytes };
	Declaration d;
	read(r, &d);
	if (!r.ok || r.left != 0) {
		return false;
	}
	*out = std::move(d);
	return true;
}

bool DeclarationCache::load(const std::filesystem::path& file) {
	entries_.clear();
	std::ifstream in(file, std::ios::binary | std::ios::ate);
	if (!in) {
		return false;
	}
	const std::streamoff length = in.tellg();
	if (length <= 0 || static_cast<uint64_t>(length) > kMaxCacheBytes) {
		return false;
	}
	std::vector<uint8_t> bytes(static_cast<size_t>(length));
	in.seekg(0);
	if (!in.read(reinterpret_cast<char*>(bytes.data()), length)) {
		return false;
	}
	Reader r { bytes.data(), bytes.size() };
	r.ok = r.u32() == kCacheMagic && r.u32() == kCacheVersion;
	std::vector<Entry> read_;
	for (uint32_t i = 0, n = r.count(kMaxEntries); i < n && r.ok; ++i) {
		Entry e;
		e.pluginId = r.text();
		e.path = r.text();
		e.size = r.u64();
		e.mtime = static_cast<int64_t>(r.u64());
		e.refusal = r.text();
		read(r, &e.said);
		read_.push_back(std::move(e));
	}
	if (!r.ok || r.left != 0) {
		return false;
	}
	entries_ = std::move(read_);
	return true;
}

bool DeclarationCache::save(const std::filesystem::path& file) const {
	Writer w;
	w.u32(kCacheMagic);
	w.u32(kCacheVersion);
	w.u32(static_cast<uint32_t>(entries_.size()));
	for (const Entry& e : entries_) {
		w.text(e.pluginId);
		w.text(e.path);
		w.u64(e.size);
		w.u64(static_cast<uint64_t>(e.mtime));
		w.text(e.refusal);
		write(w, e.said);
	}
	std::error_code error;
	std::filesystem::create_directories(file.parent_path(), error);
	std::filesystem::path beside = file;
	beside += ".new";
	{
		std::ofstream out(beside, std::ios::binary | std::ios::trunc);
		if (!out.write(reinterpret_cast<const char*>(w.out.data()), static_cast<std::streamsize>(w.out.size())) || !out.flush()) {
			return false;
		}
	}
	std::filesystem::rename(beside, file, error);
	return !error;
}

void DeclarationCache::put(Entry entry) {
	std::erase_if(entries_, [&](const Entry& e) { return e.pluginId == entry.pluginId && e.path == entry.path; });
	if (entries_.size() >= kMaxEntries) {
		entries_.erase(entries_.begin()); // the oldest
	}
	entries_.push_back(std::move(entry));
}

const DeclarationCache::Entry* DeclarationCache::find(const std::string& pluginId, const std::string& path, uint64_t size, int64_t mtime) const {
	for (const Entry& e : entries_) {
		if (e.pluginId == pluginId && e.path == path && e.size == size && e.mtime == mtime) {
			return &e;
		}
	}
	return nullptr;
}

device::Tag tagFor(const std::string& pluginId) {
	uint64_t h = 1469598103934665603ull;
	for (const char c : pluginId) {
		h = (h ^ static_cast<uint8_t>(c)) * 1099511628211ull;
	}
	static constexpr char kDigits[] = "abcdefghijklmnopqrstuvwxyz234567";
	device::Tag tag {};
	tag[0] = 'g';
	for (size_t i = 1; i < device::kTagBytes; ++i, h >>= 5) {
		tag[i] = kDigits[h & 31u];
	}
	return tag;
}

Declaration mergeDeclarations(const Declaration& live, const Declaration& saved) {
	Declaration m = live;
	for (const Declaration::Control& c : saved.controls) {
		const bool covered = (c.flags & kPlainControl) != 0u && std::any_of(live.controls.begin(), live.controls.end(), [&](const Declaration::Control& l) {
			return (l.flags & kPlainControl) == 0u && l.paramId == c.paramId;
		});
		if (!covered && std::none_of(live.controls.begin(), live.controls.end(), [&](const Declaration::Control& l) { return l.key == c.key; })) {
			Declaration::Control kept = c;
			kept.flags |= kRetainedControl;
			kept.gate = OWLET_NONE;
			kept.gateMask = 0;
			m.controls.push_back(std::move(kept));
		}
	}
	for (const Declaration::Source& s : saved.sources) {
		if (std::none_of(live.sources.begin(), live.sources.end(), [&](const Declaration::Source& l) { return l.key == s.key; })) {
			m.sources.push_back(s);
		}
	}
	for (size_t i = m.controls.size(); i-- > 0 && m.controls.size() > kMaxDeclaredControls;) {
		const Declaration::Control& c = m.controls[i];
		if ((c.flags & (kPlainControl | kRetainedControl)) == kPlainControl
		    && std::none_of(saved.controls.begin(), saved.controls.end(), [&](const Declaration::Control& s) { return s.key == c.key; })) {
			m.controls.erase(m.controls.begin() + static_cast<std::ptrdiff_t>(i));
		}
	}
	return m;
}

const DeclaredShape* admitDeclaration(const std::string& pluginId, const Declaration& d, std::string* why) {
	*why = admissionRefusal(d);
	if (!why->empty()) {
		return nullptr;
	}
	// NEVER FREED: a device built on a shape may live as long as the process, and a changed declaration gets a shape of its own.
	static auto* shapes = new std::vector<std::unique_ptr<DeclaredShape>>;
	for (const auto& shape : *shapes) {
		if (shape->pluginId == pluginId && shape->said == d) {
			return shape.get();
		}
	}
	auto shape = std::make_unique<DeclaredShape>();
	shape->pluginId = pluginId;
	shape->said = d;
	shape->tag = tagFor(pluginId);
	const auto keep = [&](const std::string& s) { return shape->text.emplace_back(s).c_str(); };
	for (const Declaration::Control& c : d.controls) {
		device::ParamDesc p {};
		p.key = keep(c.key);
		p.name = keep(c.name);
		p.min = c.min;
		p.max = c.max;
		p.def = c.def;
		p.stepped = c.kind != OWLET_CONTROL_NUMBER || (c.flags & OWLET_CONTROL_STEPPED) != 0u;
		p.unit = unitOf(c.unit);
		if (c.kind == OWLET_CONTROL_SWITCH || c.kind == OWLET_CONTROL_CHOICE) {
			std::vector<const char*>& names = shape->choiceNames.emplace_back();
			if (c.kind == OWLET_CONTROL_SWITCH) {
				names = { "Off", "On" };
			}
			else {
				for (const std::string& n : c.choices) {
					names.push_back(keep(n));
				}
			}
			p.unit = device::Unit::Choice;
			p.min = 0.0;
			p.max = static_cast<double>(names.size() - 1);
			p.names = std::span<const char* const>(names.data(), names.size());
		}
		p.modulatable = (c.flags & OWLET_CONTROL_MODULATABLE) != 0u;
		p.offsetsMayLeaveRange = (c.flags & OWLET_CONTROL_UNBOUNDED) != 0u;
		p.tooltip = c.tooltip.empty() ? nullptr : keep(c.tooltip);
		p.stereo = p.modulatable && (c.flags & OWLET_CONTROL_STEREO) != 0u; // only a destination can be stereo
		if (c.gate != OWLET_NONE) {
			p.gateControl = static_cast<int16_t>(c.gate);
			p.gateMask = c.gateMask;
		}
		shape->params.push_back(p);
	}
	for (const Declaration::Source& s : d.sources) {
		device::SourceDesc out {};
		out.key = keep(s.key);
		out.name = keep(s.name);
		out.bipolar = (s.flags & OWLET_SOURCE_BIPOLAR) != 0u;
		out.pairAlways = (s.flags & OWLET_SOURCE_STEREO) != 0u;
		shape->outputs.push_back(out);
	}
	for (const Declaration::Control& c : d.controls) {
		if ((c.flags & (kPlainControl | kRetainedControl)) == 0u && c.paramId != OWLET_NONE) {
			device::RetiredKey was { keep(plainKey(c.paramId)), "-", "the plugin declares this parameter now", keep(c.key) };
			was.followedByRoutes = true;
			shape->carried.push_back(was);
		}
	}
	shapes->push_back(std::move(shape));
	return shapes->back().get();
}

} // namespace feathers::hosting
