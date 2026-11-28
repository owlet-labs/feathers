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

#include "plugin/ui/menu_anchor.h"
#include "plugin/ui/text_field.h"

#include <functional>

#include <visage/ui.h>

// **WHAT A CARD LEAVES BEHIND WHEN IT IS RETIRED** — a card whose device has gone is taken off the screen, but a popup menu opened from one of its controls is a frame of the window and not of the card, and a text entry
// open on one of its boxes keeps the keyboard (and a lane's selection keys stand down while any field edits). Both are put away here, BEFORE the card leaves its parent, by every host that retires cards (the fx lane,
// the modulator strip, a chain column, the rack editor): the menu is closed (its pick, were it delivered, would address a device that is not there) and an open field is hidden, which ends its edit without a commit.

namespace feathers::ui {

inline void closeTransientsUnder(visage::Frame& card) {
	std::function<void(visage::Frame&)> walk = [&](visage::Frame& f) {
		dismissMenuOf(f); // a no-op unless this very frame owns the open menu
		if (auto* field = dynamic_cast<TextField*>(&f); field != nullptr && field->editing()) {
			field->setVisible(false); // an edit ends by being hidden, never by a commit
		}
		for (visage::Frame* child : f.children()) {
			walk(*child);
		}
	};
	walk(card);
}

} // namespace feathers::ui
