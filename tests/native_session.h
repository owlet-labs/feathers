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

// WHAT THE NATIVE EDITOR TEST ASKS OF THE OPERATING SYSTEM (Windows, macOS), in one place per platform.
#pragma once

#include <cstdint>

namespace nativesession {

/// A window session exists: a window can be made. The test exits 77 (skipped) where it does not.
[[nodiscard]] bool available();
/// The size of the frame's content window / view (pixels on Windows, points on macOS); false if it does not exist.
[[nodiscard]] bool contentSize(uint64_t handle, int* w, int* h);
/// The frame's content window / view clips its children (WS_CLIPCHILDREN / clipsToBounds): what is in it cannot paint outside it.
[[nodiscard]] bool contentClips(uint64_t handle);
/// The content window / view still exists (and, on macOS, is in a window).
[[nodiscard]] bool contentAlive(uint64_t handle);

} // namespace nativesession
