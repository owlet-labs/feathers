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

/// **A PATCH WRITTEN BEFORE CHAIN ORDER WAS TIME ORDER, MADE TO PLAY AS IT SOUNDED** (kStateVersion 55). Until then a Poly device
/// ran inside every voice, before the sum, ahead of every bus device whatever the lane's order said; from 55 a Poly device after a
/// bus device runs after it (`RackEngine::enableFanOut`). So a lane saved before 55 that has a Poly device after a bus device is
/// opened with that device moved to stand just ahead of the first bus device, in the order it already ran in: the same
/// devices in the same arrangement, the order on the screen now the order they played in.
///
/// ONLY WHAT IS KNOWN FROM THE FILE: a device is Poly when its stored row says so (`Traits::perVoiceControl`, and `polyAllowed`),
/// a bus device when it has an audio road and is not Poly and not switched off (a switched-off device hands the dry on, so it is
/// absent), and a container stops the scan — what it holds per voice is its own, and moving a device across it would change the order
/// the voice stage ran in. A Poly device a route switches on, or a device whose tag this build does not know, is not moved.
///
/// Message thread, on the patch just parsed (nothing live). Returns the number of devices moved.
size_t migrateLaneOrder(rack::RackPatch& patch, const device::Catalogue& catalogue, uint32_t laneChain);

} // namespace feathers
