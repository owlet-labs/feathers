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

#include "device/registry.h"
#include "rack/rack_state.h"

#include <cstddef>
#include <cstdint>

namespace feathers {

/// **WHAT A LOAD DID TO A LANE SAVED BEFORE CHAIN ORDER WAS TIME ORDER.**
struct LaneMigration {
	/// Poly devices (and Chains that hold only Poly devices) moved ahead of the bus device they used to run before, here and inside Chains.
	size_t moved = 0;
	/// Poly switches switched off inside a Rack's chains, where no voice reached them and they ran on the bus (they now fan out, so the patch keeps its sound).
	size_t cleared = 0;
	/// Chains that hold Poly AND bus devices and stand after a bus device: their Poly devices used to run before it and now run at the Chain's place. Not
	/// exactly preservable (it would take splitting the Chain), so reported, not changed.
	size_t unpreserved = 0;
	[[nodiscard]] size_t changed() const noexcept { return moved + cleared; }
};

/// **A PATCH WRITTEN BEFORE CHAIN ORDER WAS TIME ORDER, MADE TO PLAY AS IT SOUNDED** (kStateVersion 57). Until then a Poly device ran inside every
/// voice, before the sum, ahead of every bus device whatever the lane's order said; from 55 a Poly device after a bus device runs after it
/// (`RackEngine::enableFanOut`), and from 57 so does one inside a Chain or a Rack. So a lane saved before has each such device moved to stand just
/// ahead of the first bus device, in the order it already ran in: the same devices in the same arrangement, the order on the screen now the order they
/// played in. The same is done inside every Chain, and a Poly switch on inside a Rack's chain (greyed there, and run once on the bus) is switched off.
///
/// ONLY WHAT IS KNOWN FROM THE FILE: a device is Poly when its stored row says so (`Traits::perVoiceControl`, and `polyAllowed`), a bus device when
/// it has an audio road and is not Poly and not switched off (a switched-off device hands the dry on, so it is absent). A Chain whose audio devices are
/// all Poly counts as a Poly device (it ran in the voices), one with none as a bus device; one holding both, or a device whose tag this build does not
/// know, stops the scan. A Poly device a route switches on is not seen.
///
/// Message thread, on the patch just parsed (nothing live); container bodies are rewritten in place.
///
/// `movePlainPoly`: false for a stream of 55 or 56, whose lane already ran a plain Poly device at its place (only Chains, and what is inside them, moved
/// with 57); true for an older one, whose Poly devices all ran in the voices first. Inside a Chain it is always true: a Chain's own engine ran its
/// Poly devices first until 57.
LaneMigration migrateLaneOrder(rack::RackPatch& patch, const device::Catalogue& catalogue, uint32_t laneChain, bool movePlainPoly = true);

} // namespace feathers
