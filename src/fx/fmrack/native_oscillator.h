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
 */

#pragma once

#include "fx/wavetable/wavetable_types.h"

#include "device/device.h"

namespace feathers::fx::fmrack {

/// **A LANE'S NATIVE OSCILLATOR** is a device the FM voice kernel renders itself (a slot of `fmx::Voice`), as opposed to a generator whose own audio the lane carries. It is decided by the
/// "fm_native" tag, which every such device declares (the Oscillator, the Wavetable), so a new one joins by declaring it and no list of devices is kept here.
[[nodiscard]] inline bool isNativeOscillator(const device::Descriptor* d) {
	if (d == nullptr) {
		return false;
	}
	for (const char* t : d->traits.tags) {
		if (t != nullptr && device::sameTag(t, "fm_native")) {
			return true;
		}
	}
	return false;
}

/// Whether a native oscillator is the Wavetable, whose row is read as a table slot (the one thing the holder tells apart).
[[nodiscard]] inline bool isWavetable(const device::Descriptor* d) {
	return d != nullptr && device::sameTag(d->traits.tag, wavetable::kTraits.tag);
}

} // namespace feathers::fx::fmrack
