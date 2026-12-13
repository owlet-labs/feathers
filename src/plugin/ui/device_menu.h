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

/// THE "Third Party" SECTION AS A MENU MODEL, rows carrying the ids `pluginPickOfId` reads (`pluginRowBase(offeredDevices) + index into offer.plugins`). Null when there is nothing to
/// show (no plugin and nothing blocked): a menu with no scan to report has no section. The caller adds the returned menu as a submenu.
[[nodiscard]] inline visage::PopupMenu thirdPartySection(size_t offeredDevices, const PluginOffer& offer) {
	visage::PopupMenu section(kThirdPartyHeading);
	const int base = static_cast<int>(pluginRowBase(offeredDevices));
	const std::vector<VendorGroup> groups = groupByVendor(offer.plugins);
	if (thirdPartyIsFlat(offer.plugins)) {
		for (const VendorGroup& g : groups) {
			for (const size_t i : g.members) {
				section.addOption(base + static_cast<int>(i), pluginRowLabelIn(offer.plugins, i));
			}
		}
	}
	else {
		for (const VendorGroup& g : groups) {
			visage::PopupMenu sub(g.vendor);
			for (const size_t i : g.members) {
				sub.addOption(base + static_cast<int>(i), pluginRowName(offer.plugins, i));
			}
			section.addSubMenu(std::move(sub));
		}
	}
	if (!offer.plugins.empty()) {
		section.addBreak();
	}
	section.addOption(base + static_cast<int>(offer.plugins.size()), "Rescan plugins");
	for (size_t j = 0; j < offer.blocked.size(); ++j) {
		const hosting::BlockedFile& b = offer.blocked[j];
		section.addOption(base + static_cast<int>(offer.plugins.size() + 1 + j),
		                  "Retry " + hosting::utf8Of(hosting::pathOfUtf8(b.path).filename()) + " (blocked: " + b.reason + ")");
	}
	return section;
}

/// WHAT A RESCAN OR A RETRY DOES, on the process's directory and off the UI thread.
inline void applyPluginAction(const PluginPick& pick) {
	if (pick.kind == PluginPick::Kind::Retry) {
		(void)hosting::pluginDirectory().unblock(pick.path);
	}
	if (pick.kind == PluginPick::Kind::Retry || pick.kind == PluginPick::Kind::Rescan) {
		hosting::pluginDirectory().rescan();
	}
}

/// WHETHER A DEVICE SAYS `tag` OF ITSELF (`Traits::tags`).
[[nodiscard]] inline bool declaresTag(const device::Descriptor& d, const char* tag) {
	return std::any_of(d.traits.tags.begin(), d.traits.tags.end(), [tag](const char* t) { return std::strcmp(t, tag) == 0; });
}

/// A HEADING OF ONE SITE'S OWN, ahead of the categories: the devices declaring `tag` are filed under `heading` and not again below.
struct MenuLead {
	const char* tag;
	const char* heading;
};

/// THE CATEGORY ORDER IS FIXED: no call site promotes a category, so a heading sits in the same place relative to the others wherever the
/// menu is opened (a category the site does not offer is absent, never a reason to move another).
template <typename Enabled>
void addCategorisedDevices(visage::PopupMenu& menu, const std::vector<const device::Descriptor*>& offered,
                           Enabled&& enabled, const PluginOffer* plugins = nullptr, const MenuLead* lead = nullptr) {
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
	// THE SCANNED PLUGINS (`plugin_offer.h`): a "Third Party" section of their own after our categories, only when the site offers them and a scan found or blocked something.
	const auto pluginsMenu = [&]() {
		if (plugins == nullptr || plugins->empty()) {
			return;
		}
		menu.addSubMenu(thirdPartySection(offered.size(), *plugins));
	};
	bool led = false;
	if (lead != nullptr) {
		visage::PopupMenu sub(lead->heading);
		for (size_t i = 0; i < offered.size(); ++i) {
			if (declaresTag(*offered[i], lead->tag)) {
				row(sub, i);
				led = true;
			}
		}
		if (led) {
			menu.addSubMenu(std::move(sub));
		}
	}
	if (groups.size() == 1 && !led) {
		for (const size_t i : groups.front().members) {
			row(menu, i);
		}
		shortcuts(menu, groups.front().category);
		pluginsMenu();
		return;
	}
	for (const device::CategoryGroup& g : groups) {
		visage::PopupMenu sub(device::categoryName(g.category));
		size_t rows = 0;
		for (const size_t i : g.members) {
			if (!(led && declaresTag(*offered[i], lead->tag))) {
				row(sub, i);
				++rows;
			}
		}
		shortcuts(sub, g.category);
		if (rows > 0) {
			menu.addSubMenu(std::move(sub));
		}
	}
	pluginsMenu();
}

} // namespace feathers::ui
