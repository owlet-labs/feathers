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

#include <cstdint>

namespace visage {
class ApplicationWindow;
}

// THE ONE KIND OF WINDOW a detached surface of ours is: borderless (our header is its only furniture), transient for the host's top-level window, and asking
// the window manager for no keyboard focus, so the host's keys keep working while a hand is on it. Everything that differs between platforms is behind this
// file; where a platform has no implementation yet, `available` is false and a caller keeps its plain road. Native pixels throughout. MESSAGE THREAD.

namespace feathers::ui::window_kind {

[[nodiscard]] bool available() noexcept;

/// Show `window` (not yet shown) as the kind, `width` x `height` native pixels, above the top-level window that holds `transientFor` (0: none).
/// Returns the native window, 0 when it could not be made.
uint64_t show(visage::ApplicationWindow& window, int width, int height, uint64_t transientFor);
/// Resize the shown window.
void resize(visage::ApplicationWindow& window, int width, int height);
/// Where the window's top-left stands on the screen, and moving it there.
[[nodiscard]] bool position(uint64_t window, int* x, int* y);
void moveTo(uint64_t window, int x, int y);
/// Where the pointer is on the screen.
[[nodiscard]] bool pointer(int* x, int* y);
void raise(uint64_t window);
void hide(uint64_t window);
/// Stand above the top-level window that holds `transientFor` from now on (the editor may sit in another host window than when the window was shown).
void setTransient(uint64_t window, uint64_t transientFor);

/// **A NATIVE CHILD** of a shown window, for a plugin to put its editor in: made, moved and sized, destroyed. 0 when it could not be made.
[[nodiscard]] uint64_t makeChild(uint64_t window, int x, int y, int width, int height);
void placeChild(uint64_t child, int x, int y, int width, int height);
void destroyChild(uint64_t child);

/// TEST ONLY — the colour (0xRRGGBB) the server shows at a point of the window.
[[nodiscard]] bool pixelAt(uint64_t window, int x, int y, uint32_t* rgb);
/// TEST ONLY — the window's size, whether it asks for input, and the window it is transient for.
struct Facts {
	int width = 0;
	int height = 0;
	bool takesInput = true;
	bool mapped = false;
	uint64_t transientFor = 0;
};
[[nodiscard]] bool facts(uint64_t window, Facts* out);

} // namespace feathers::ui::window_kind
