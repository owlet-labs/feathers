/*
 * Copyright © 2026 Owlet Records
 *
 * This file is part of Feathers.
 *
 * Feathers is free software: you can redistribute it and/or modify it under the terms of the GNU General Public
 * License as published by the Free Software Foundation, either version 3 of the License, or (at your option) any
 * later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied
 * warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with Feathers. If not, see
 * <https://www.gnu.org/licenses/>.
 *
 * --- Additional terms under GNU GPL version 3 section 7 ---
 * This file requires preservation of the above copyright notice and author attribution in all copies or substantial
 * portions of this file.
 */

#pragma once

#include "plugin/ui/card_factory.h"
#include "fx/marble/marble_types.h"
#include "plugin/ui/marble_card.h"

// This device's card, registered from its own file (backlog NY.1). The device's device.cmake names it
// (CARD_INCLUDE / CARD_REG) and the generated table picks it up.

namespace feathers::ui::cards {

// MARBLE RUN — the track as the hero, the fall and the tilt its handles, Bounce a fader beside it (`marble_card.h`).
inline constexpr CardReg kMarbleCard {
	fx::marble::kTraits.tag,
	  [](backplane::DeviceHost& h, WidgetRegistry& r, DeviceInstanceId s, Notifier* n, ModState*,
	     EditHistory*) -> std::unique_ptr<FxCard> {
		  return std::make_unique<MarbleCard>(h, r, s, n);
	  },
	nullptr };

} // namespace feathers::ui::cards
