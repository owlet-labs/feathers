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

#include "fx/plugin/declared_device.h"
#include "fx/plugin/plugin_types.h"
#include "hosting/module.h"
#include "hosting/plugin_directory.h"
#include "plugin/ui/device_shortcuts.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

// **THE SCANNED PLUGINS, AS AN ADD MENU OFFERS THEM** — a "Third Party" section after our own categories, apart from our devices: one submenu per CREATOR (the descriptor's vendor
// string, trimmed; none is "Unknown"), plugins by name within it, both sorted without regard to case; a section whose plugins all share one vendor and number no more than
// `kThirdPartyFlatMax` is a flat list instead. Adding one creates a `plugin` device whose body names that plugin's id. The section's foot is "Rescan plugins", then a "Retry" row
// for each file the scan has blocklisted. With nothing found and
// nothing blocklisted there is no submenu at all (nothing is offered that does nothing), and with the `hostPlugins` preference off there is never one.
//
// A ROW'S ID follows the devices' and the shortcuts' (`device_menu.h`): `offered + shortcuts + k`. An instrument is offered only in a menu whose site has a note road (the Rack's
// chain); a note effect is not offered anywhere yet (the scan lists it as unsupported, with that reason).

namespace feathers::ui {

struct PluginOffer {
	std::vector<hosting::PluginInfo> plugins;
	std::vector<hosting::BlockedFile> blocked;
	[[nodiscard]] bool empty() const noexcept { return plugins.empty() && blocked.empty(); }
};

/// THE OFFER NOW, from the process's directory (the cache; no plugin file is opened).
/// `noteRoad`: the site this menu belongs to gives its devices notes (the Rack's chain does; the synth's FX lane and its FM lanes do not): only then are INSTRUMENTS in the offer.
/// Elsewhere they are left out, not greyed: a device that could never sound is not drawn (the honesty rule).
[[nodiscard]] inline PluginOffer currentPluginOffer(bool noteRoad = false) {
	PluginOffer offer;
	if (hosting::hostingEnabled()) {
		offer.plugins = hosting::pluginDirectory().offered(noteRoad);
		offer.blocked = hosting::pluginDirectory().blocked();
	}
	return offer;
}

/// WHAT A PICK OF A PLUGINS-SUBMENU ROW MEANS.
struct PluginPick {
	enum class Kind { None, Add, Rescan, Retry };
	Kind kind = Kind::None;
	const hosting::PluginInfo* plugin = nullptr; ///< for Add
	std::string path;                            ///< for Retry
};

[[nodiscard]] inline size_t pluginRowBase(size_t offeredDevices) { return offeredDevices + kAddShortcuts.size(); }

[[nodiscard]] inline PluginPick pluginPickOfId(size_t offeredDevices, int id, const PluginOffer& offer) {
	PluginPick pick;
	if (id < 0 || static_cast<size_t>(id) < pluginRowBase(offeredDevices)) {
		return pick;
	}
	const size_t k = static_cast<size_t>(id) - pluginRowBase(offeredDevices);
	if (k < offer.plugins.size()) {
		pick.kind = PluginPick::Kind::Add;
		pick.plugin = &offer.plugins[k];
	}
	else if (k == offer.plugins.size() && !offer.empty()) {
		pick.kind = PluginPick::Kind::Rescan;
	}
	else if (k > offer.plugins.size() && k - offer.plugins.size() - 1 < offer.blocked.size()) {
		pick.kind = PluginPick::Kind::Retry;
		pick.path = offer.blocked[k - offer.plugins.size() - 1].path;
	}
	return pick;
}

/// THE BODY OF A NEW `plugin` DEVICE THAT NAMES `plugin`: format and id, with the file it was found in as a hint for display.
[[nodiscard]] inline std::vector<uint8_t> pluginBodyFor(const hosting::PluginInfo& plugin) {
	fx::plugin::Body body;
	body.format = plugin.format;
	body.id = plugin.id;
	body.path = plugin.path;
	std::vector<uint8_t> bytes;
	(void)fx::plugin::encodeBody(body, &bytes);
	return bytes;
}

/// HOW A PICKED PLUGIN ARRIVES in a chain: the device to add and the body to add it with. A plugin that declares itself is a device of its own
/// (`fx::plugin::declared`); any other is the `plugin` device naming it.
struct PluginArrival {
	std::string tag;
	std::vector<uint8_t> body;
};
[[nodiscard]] inline PluginArrival pluginArrivalFor(const hosting::PluginInfo& plugin) {
	PluginArrival a;
	a.tag = fx::plugin::declared::arrivalFor(plugin.id, plugin.name, plugin.path, &a.body);
	if (a.tag.empty()) {
		a.tag = fx::plugin::kTraits.tag;
		a.body = pluginBodyFor(plugin);
	}
	return a;
}

/// THE ROW'S WORDS: the plugin's name (the vendor is the submenu's heading, or, in a flat list, follows in brackets).
[[nodiscard]] inline std::string pluginRowLabel(const hosting::PluginInfo& p) { return p.vendor.empty() ? p.name : p.name + " (" + p.vendor + ")"; }

/// A SECTION WITH ONE VENDOR AND NO MORE PLUGINS THAN THIS IS A FLAT LIST.
inline constexpr size_t kThirdPartyFlatMax = 8;
inline constexpr const char* kThirdPartyHeading = "Third Party";
inline constexpr const char* kUnknownVendor = "Unknown";

[[nodiscard]] inline std::string trimmed(const std::string& s) {
	size_t a = 0;
	size_t b = s.size();
	while (a < b && std::isspace(static_cast<unsigned char>(s[a])) != 0) {
		++a;
	}
	while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1])) != 0) {
		--b;
	}
	return s.substr(a, b - a);
}
[[nodiscard]] inline std::string lowered(std::string s) {
	std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	return s;
}
/// THE VENDOR A PLUGIN IS FILED UNDER.
[[nodiscard]] inline std::string vendorOf(const hosting::PluginInfo& p) {
	const std::string v = trimmed(p.vendor);
	return v.empty() ? kUnknownVendor : v;
}

/// ONE VENDOR'S PLUGINS: indices into the offer's `plugins`, by name without regard to case.
struct VendorGroup {
	std::string vendor;
	std::vector<size_t> members;
};
/// THE VENDORS IN ORDER (without regard to case; vendors differing only in case are one), each with its plugins in order. The ORDER of the groups and of their members is the menu's.
[[nodiscard]] inline std::vector<VendorGroup> groupByVendor(const std::vector<hosting::PluginInfo>& plugins) {
	std::map<std::string, VendorGroup> byKey;
	for (size_t i = 0; i < plugins.size(); ++i) {
		const std::string vendor = vendorOf(plugins[i]);
		VendorGroup& g = byKey[lowered(vendor)];
		if (g.vendor.empty()) {
			g.vendor = vendor;
		}
		g.members.push_back(i);
	}
	std::vector<VendorGroup> out;
	for (auto& [key, g] : byKey) {
		std::stable_sort(g.members.begin(), g.members.end(), [&](size_t a, size_t b) { return lowered(plugins[a].name) < lowered(plugins[b].name); });
		out.push_back(std::move(g));
	}
	return out;
}

/// **THE FILE KIND A ROW IS TOLD APART BY, ONLY WHEN IT NEEDS TELLING**: ".clap" or ".vst3" when another offered row of the same vendor has the same name (without regard to case or edge spaces) and
/// is the other kind of file; empty for a row whose name is its own. The file's extension names no mark, and is what a user's file manager already shows. Index i is into plugins.
[[nodiscard]] inline std::string pluginKindTag(const std::vector<hosting::PluginInfo>& plugins, size_t i) {
	const hosting::PluginInfo& me = plugins[i];
	for (size_t j = 0; j < plugins.size(); ++j) {
		const hosting::PluginInfo& other = plugins[j];
		if (j != i && other.format != me.format && lowered(trimmed(other.name)) == lowered(trimmed(me.name)) && lowered(vendorOf(other)) == lowered(vendorOf(me))) {
			return me.format == "vst3" ? ".vst3" : ".clap";
		}
	}
	return {};
}

/// THE ROW'S WORDS INSIDE ITS VENDOR'S SUBMENU: the name, and the kind when the name alone would not tell two rows apart.
[[nodiscard]] inline std::string pluginRowName(const std::vector<hosting::PluginInfo>& plugins, size_t i) {
	const std::string tag = pluginKindTag(plugins, i);
	return tag.empty() ? plugins[i].name : plugins[i].name + " (" + tag + ")";
}

/// THE ROW'S WORDS IN A FLAT LIST (pluginRowLabel, with the kind beside the vendor when it is needed).
[[nodiscard]] inline std::string pluginRowLabelIn(const std::vector<hosting::PluginInfo>& plugins, size_t i) {
	const hosting::PluginInfo& p = plugins[i];
	const std::string tag = pluginKindTag(plugins, i);
	if (tag.empty()) {
		return pluginRowLabel(p);
	}
	return p.vendor.empty() ? p.name + " (" + tag + ")" : p.name + " (" + p.vendor + ", " + tag + ")";
}

/// WHETHER THE SECTION IS A FLAT LIST (see the header).
[[nodiscard]] inline bool thirdPartyIsFlat(const std::vector<hosting::PluginInfo>& plugins) {
	return groupByVendor(plugins).size() <= 1 && plugins.size() <= kThirdPartyFlatMax;
}

} // namespace feathers::ui
