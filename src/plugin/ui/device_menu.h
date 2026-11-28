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

#include "device/device_groups.h"
#include "plugin/ui/device_shortcuts.h"
#include "plugin/ui/plugin_offer.h"

#include <algorithm>
#include <cstring>

#include <visage/ui.h>

#include <vector>

// THE ADD MENU'S SHAPE, WRITTEN ONCE FOR EVERY LANE THAT HAS ONE — the fx lane, the modulator strip and
// a chain's column (which is also SKLITTER's inner lane) all file their offer through this, so the three
// cannot drift into three taxonomies.
//
// THE RULES, AND THEY ARE THE SAME EVERYWHERE:
//   - one submenu per category, in `device::Category` order, devices alphabetical inside;
//   - a category with ONE device is still a submenu — the heading is where a player learns what kind of
//     thing it is, and a menu whose rows are sometimes headings and sometimes devices has two shapes;
//   - a menu whose whole offer is ONE category is FLAT (the modulator strip, which offers modulators
//     only): a single heading would be one extra hover that tells the player nothing;
//   - a category nothing is eligible for is absent, because `groupByCategory` never makes it.
//
// A ROW'S ID IS ITS INDEX IN THE OFFER, so the root's `onSelection` — which visage calls for a pick at
// any depth — reads exactly what it read when the menu was flat. `enabled(i)` greys a device, never a
// heading: a disabled heading cannot be hovered open, and "Chain full" should still show a player what
// they could have had.

namespace feathers::ui {

/// THE CATEGORY ORDER IS FIXED: no call site promotes a category, so a heading sits in the same place relative to the others wherever the
/// menu is opened (a category the site does not offer is absent, never a reason to move another).
template <typename Enabled>
void addCategorisedDevices(visage::PopupMenu& menu, const std::vector<const device::Descriptor*>& offered,
                           Enabled&& enabled, const PluginOffer* plugins = nullptr) {
	const std::vector<device::CategoryGroup> groups = device::groupByCategory(offered);
	const auto row = [&](visage::PopupMenu& into, size_t i) {
		into.addOption(static_cast<int>(i), offered[i]->traits.name).enable(enabled(i));
	};
	// THE SHORTCUTS (`device_shortcuts.h`): a device that arrives set up, offered wherever the Rack is, in its category and after the devices.
	const auto shortcuts = [&](visage::PopupMenu& into, device::Category category) {
		for (size_t k = 0; k < kAddShortcuts.size(); ++k) {
			for (size_t i = 0; i < offered.size(); ++i) {
				if (offered[i]->category == category && std::strcmp(offered[i]->traits.tag, kAddShortcuts[k].tag) == 0) {
					into.addOption(static_cast<int>(offered.size() + k), kAddShortcuts[k].name).enable(enabled(i));
				}
			}
		}
	};
	// THE SCANNED PLUGINS (`plugin_offer.h`), a submenu of their own after the categories, only when the site offers them and a scan found something or blocked something.
	const auto pluginsMenu = [&]() {
		if (plugins == nullptr || plugins->empty()) {
			return;
		}
		visage::PopupMenu sub("Plugins");
		const int base = static_cast<int>(pluginRowBase(offered.size()));
		for (size_t k = 0; k < plugins->plugins.size(); ++k) {
			sub.addOption(base + static_cast<int>(k), pluginRowLabel(plugins->plugins[k]));
		}
		if (!plugins->plugins.empty()) {
			sub.addBreak();
		}
		sub.addOption(base + static_cast<int>(plugins->plugins.size()), "Rescan plugins");
		for (size_t j = 0; j < plugins->blocked.size(); ++j) {
			const hosting::BlockedFile& b = plugins->blocked[j];
			sub.addOption(base + static_cast<int>(plugins->plugins.size() + 1 + j),
			              "Retry " + std::filesystem::path(b.path).filename().string() + " (blocked: " + b.reason + ")");
		}
		menu.addSubMenu(std::move(sub));
	};
	if (groups.size() == 1) {
		for (const size_t i : groups.front().members) {
			row(menu, i);
		}
		shortcuts(menu, groups.front().category);
		pluginsMenu();
		return;
	}
	for (const device::CategoryGroup& g : groups) {
		visage::PopupMenu sub(device::categoryName(g.category));
		for (const size_t i : g.members) {
			row(sub, i);
		}
		shortcuts(sub, g.category);
		menu.addSubMenu(std::move(sub));
	}
	pluginsMenu();
}

} // namespace feathers::ui
