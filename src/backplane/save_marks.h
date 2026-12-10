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

#include <algorithm>
#include <vector>

// **WHAT A DEVICE'S SAVE CAN SAY BESIDES ITS BYTES.** A body saver answers true or false and writes bytes; a saver that succeeded by writing LESS than it should (a plugin that could not serialise its state and wrote who it
// is) has nowhere to say so. It marks its own storage here, on the message thread where every save runs, and the one reading the save (`patchDeviceOfRow`) clears the mark before it asks and takes it after. Header-only and
// free of every other layer, so a device and the record-to-patch road can share it without a dependency between them.
namespace feathers::savemarks {

[[nodiscard]] inline std::vector<const void*>& identityOnlyMarks() {
	thread_local std::vector<const void*> marks;
	return marks;
}

/// THE DEVICE AT `storage` WROTE ITS IDENTITY WITHOUT ITS STATE, this save.
inline void markIdentityOnly(const void* storage) {
	identityOnlyMarks().push_back(storage);
}

/// FORGET ANY MARK FOR `storage` (before asking it to save, so a mark left by another road cannot be read as this one's).
inline void clearIdentityOnly(const void* storage) {
	std::vector<const void*>& m = identityOnlyMarks();
	m.erase(std::remove(m.begin(), m.end(), storage), m.end());
}

/// WHETHER THE LAST SAVE OF `storage` WROTE ITS IDENTITY ONLY, and forget it.
[[nodiscard]] inline bool takeIdentityOnly(const void* storage) {
	std::vector<const void*>& m = identityOnlyMarks();
	const auto it = std::find(m.begin(), m.end(), storage);
	if (it == m.end()) {
		return false;
	}
	m.erase(it);
	return true;
}

} // namespace feathers::savemarks
