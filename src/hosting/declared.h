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
#pragma once

#include "device/registry.h"
#include "guest/declaration.h"

#include <cstdint>
#include <deque>
#include <filesystem>
#include <string>
#include <vector>

// **A PLUGIN THAT DECLARES ITSELF** (the opt-in's level 3, `guest/declaration.h`): what it says, read through its table; whether a host can take it, with the
// reason when not; and, when it can, the controls and sources in the device vocabulary, owned here for the life of the process so that nothing built on
// them is ever left pointing at freed text. MESSAGE THREAD.

namespace feathers::hosting {

/// WHAT A PLUGIN SAID, copied out of its table.
struct Declaration {
	struct Control {
		std::string key;
		std::string name;
		std::string tooltip;
		uint32_t kind = OWLET_CONTROL_NUMBER;
		uint32_t flags = 0;
		uint32_t unit = OWLET_UNIT_NUMBER;
		double min = 0.0;
		double max = 1.0;
		double def = 0.0;
		std::vector<std::string> choices;
		uint32_t gate = OWLET_NONE;
		uint32_t gateMask = 0;
		uint32_t paramId = OWLET_NONE;
		friend bool operator==(const Control&, const Control&) = default;
	};
	struct Source {
		std::string key;
		std::string name;
		uint32_t flags = 0;
		friend bool operator==(const Source&, const Source&) = default;
	};
	std::vector<Control> controls;
	std::vector<Source> sources;
	std::vector<std::string> retired;
	friend bool operator==(const Declaration&, const Declaration&) = default;
};

/// THE HOST'S OWN MARK on a control kept from a saved declaration that the live one no longer has: it keeps its value in the patch and is shown nowhere. A
/// plugin cannot say it (reading a live table takes it off).
inline constexpr uint32_t kRetainedControl = 1u << 31;
/// THE HOST'S OWN MARK on a parameter the plugin does NOT declare, offered beside the declared controls under the key `plainKey` and reached by the format's
/// parameter events. A plugin cannot say it either.
inline constexpr uint32_t kPlainControl = 1u << 30;
/// The key an undeclared parameter is saved under: `param.<id>`. No declared key may begin `param.`.
[[nodiscard]] inline std::string plainKey(uint32_t paramId) { return "param." + std::to_string(paramId); }
/// The most controls one declaration may have: a device's fields less the room a hosting device keeps for its own.
inline constexpr size_t kMaxDeclaredControls = device::kMaxDeviceFields - 8;
/// The most choices a declared choice control may have.
inline constexpr uint32_t kMaxDeclaredChoices = 256;
/// THE MOST BYTES A DECLARATION MAY TAKE AS KEPT (`encodeDeclaration`): it travels inside a saved patch. A longer one is not taken, live or saved.
inline constexpr size_t kMaxDeclarationBytes = 256u * 1024u;

/// READ A PLUGIN'S TABLE: every entry used only inside the table's `size`, every string terminated, every count held to what a host could take. False with the
/// reason in `why` for a table that cannot be read.
/// A CONTROL OF A KIND THIS HOST DOES NOT KNOW IS LEFT OUT, and a gate on it with it; `at`, when asked, says where in the plugin's table each control
/// kept stands (what the plugin's control events count by).
[[nodiscard]] bool readDeclaration(const owlet_plugin_declaration* table, Declaration* out, std::string* why, std::vector<uint32_t>* at = nullptr);

/// WHAT A DEVICE IS WHEN THE LIVE DECLARATION IS NOT THE SAVED ONE: the live controls and sources as they stand, then the saved ones whose keys the live
/// declaration lacks (controls marked `kRetainedControl`, gated by nothing) — but a saved undeclared parameter that a live control now stands for is that
/// control's (`DeclaredShape::carried`). Where all of it is more than a device holds, undeclared parameters the patch never had are left out, from the end.
[[nodiscard]] Declaration mergeDeclarations(const Declaration& live, const Declaration& saved);

/// MAY A HOST TAKE IT: empty when so, else the first rule it breaks, in words for a card.
[[nodiscard]] std::string admissionRefusal(const Declaration& d);

/// **A DECLARATION AS BYTES**, for keeping (a cache, a saved body): self-contained and versioned. Reading refuses anything that is not exactly one declaration
/// within the limits above, whole.
[[nodiscard]] std::vector<uint8_t> encodeDeclaration(const Declaration& d);
[[nodiscard]] bool parseDeclaration(const uint8_t* data, size_t bytes, Declaration* out);

/// **WHAT PLUGIN FILES HAVE BEEN SEEN TO DECLARE**, so that it can be answered without running them: by plugin id, each entry good only for the file it was
/// read from while that file's size and time are as they were. A declaration a host refuses is kept with the reason, so that it is not read again for nothing.
class DeclarationCache {
public:
	struct Entry {
		std::string pluginId;
		std::string path;
		uint64_t size = 0;
		int64_t mtime = 0;
		/// Empty for a declaration that was taken.
		std::string refusal;
		Declaration said;
	};
	/// What a file holds. False (and empty) for a file that is missing or is not a cache this build wrote whole.
	bool load(const std::filesystem::path& file);
	/// Written beside the file and renamed over it, so that a reader never sees half.
	bool save(const std::filesystem::path& file) const;
	/// Replaces what was known of the same plugin from the same file.
	void put(Entry entry);
	/// The entry for this plugin from this file as it is now, or null.
	[[nodiscard]] const Entry* find(const std::string& pluginId, const std::string& path, uint64_t size, int64_t mtime) const;
	[[nodiscard]] size_t size() const noexcept { return entries_.size(); }

private:
	std::vector<Entry> entries_;
};

/// A PLUGIN'S OWN TAG, made from its id: `g` and seven characters. The id stays the truth; two ids may share a tag, which whoever files devices must check.
[[nodiscard]] device::Tag tagFor(const std::string& pluginId);

/// AN ADMITTED DECLARATION IN THE DEVICE VOCABULARY. Address-stable and immutable for the life of the process.
struct DeclaredShape {
	std::string pluginId;
	Declaration said;
	device::Tag tag {};
	std::vector<device::ParamDesc> params;
	std::vector<device::SourceDesc> outputs;
	/// The text the descriptors point into.
	std::deque<std::string> text;
	std::deque<std::vector<const char*>> choiceNames;
	/// For each declared control that is a parameter: what a patch saved under that parameter's own key (value, route, host pin) is now that control's.
	std::vector<device::RetiredKey> carried;
};

/// THE SHAPE FOR `pluginId`'s declaration: the same one for the same words, a new one beside it when the words change (the old stays valid). Null, with the
/// reason, for a declaration a host cannot take.
[[nodiscard]] const DeclaredShape* admitDeclaration(const std::string& pluginId, const Declaration& d, std::string* why);

} // namespace feathers::hosting
