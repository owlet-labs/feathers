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

#include "fx/plugin/plugin_types.h"
#include "hosting/plugin_directory.h"
#include "plugin/ui/device_shortcuts.h"

#include <string>
#include <vector>

// **THE SCANNED PLUGINS, AS AN ADD MENU OFFERS THEM** — a "Plugins" submenu after the categories: each audio-effect plugin a scan found by name and vendor (adding one
// creates a `plugin` device whose body names that plugin's id), then "Rescan plugins", then a "Retry" row for each file the scan has blocklisted. With nothing found and
// nothing blocklisted there is no submenu at all (nothing is offered that does nothing), and with the `hostPlugins` preference off there is never one.
//
// A ROW'S ID follows the devices' and the shortcuts' (`device_menu.h`): `offered + shortcuts + k`. Instruments and note effects are left out of the offer: the Plugin device has no
// note road yet (the scan lists them as unsupported, with that reason).

namespace feathers::ui {

struct PluginOffer {
	std::vector<hosting::PluginInfo> plugins;
	std::vector<hosting::BlockedFile> blocked;
	[[nodiscard]] bool empty() const noexcept { return plugins.empty() && blocked.empty(); }
};

/// THE OFFER NOW, from the process's directory (the cache; no plugin file is opened).
[[nodiscard]] inline PluginOffer currentPluginOffer() {
	PluginOffer offer;
	if (hosting::hostingEnabled()) {
		offer.plugins = hosting::pluginDirectory().offered();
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
	body.format = fx::plugin::kFormatClap;
	body.id = plugin.id;
	body.path = plugin.path;
	std::vector<uint8_t> bytes;
	(void)fx::plugin::encodeBody(body, &bytes);
	return bytes;
}

/// THE ROW'S WORDS: the plugin's name and its vendor.
[[nodiscard]] inline std::string pluginRowLabel(const hosting::PluginInfo& p) { return p.vendor.empty() ? p.name : p.name + " (" + p.vendor + ")"; }

/// WHAT A RESCAN OR A RETRY DOES, on the process's directory and off the UI thread.
inline void applyPluginAction(const PluginPick& pick) {
	if (pick.kind == PluginPick::Kind::Retry) {
		(void)hosting::pluginDirectory().unblock(pick.path);
	}
	if (pick.kind == PluginPick::Kind::Retry || pick.kind == PluginPick::Kind::Rescan) {
		hosting::pluginDirectory().rescan();
	}
}

} // namespace feathers::ui
