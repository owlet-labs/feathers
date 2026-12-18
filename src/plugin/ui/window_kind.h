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

/// **THE SWITCH, where the kind is not yet the default** (Windows and macOS, where nobody has run it): the preference `newPluginWindows`, off until set, with
/// `FEATHERS_PLUGIN_WINDOW=1` or `=0` over it. Asked when a window is about to be made, so it holds for the next one opened. Elsewhere there is no switch and
/// the kind is on. It goes when the kind becomes the default there.
inline constexpr const char* kSwitchKey = "newPluginWindows";
[[nodiscard]] bool switchable() noexcept;
void setSwitch(bool on) noexcept;
[[nodiscard]] bool switchedOn() noexcept;
/// TEST ONLY — behave as a platform with the switch does.
void setSwitchableForTest(bool on) noexcept;

/// Hand a drag of the window, just begun by a press, to the window system where it drags better than we do (macOS). True when it took it.
[[nodiscard]] bool systemDrag(uint64_t window);
/// How many of `window`'s native pixels one unit of a plugin editor's size is (0: a window not yet made): 1 where a plugin speaks pixels; where it speaks
/// points (macOS), the backing scale of the screen the window is on, never the editor's zoom, which a plugin does not take there.
[[nodiscard]] double pixelsPerPluginUnit(uint64_t window) noexcept;
/// **A WINDOW OF visage's OWN, DESTROYED BY THE SYSTEM** (an owner window going takes it along), must not end the host's message loop: Windows only, and a
/// no-op elsewhere. Called on every top-level window of ours as it is made, whatever the switch says later.
void keepHostLoop(uint64_t window);

/// Make `window` (not yet shown) one of the kind, `width` x `height` native pixels, above the top-level window that holds `transientFor` (0: none).
/// Returns the native window, 0 when it could not be made. IT IS LEFT OUT OF SIGHT: placed and laid out first, then shown by `raise`, so that it never
/// appears at a place or a size it is about to leave.
uint64_t show(visage::ApplicationWindow& window, int width, int height, uint64_t transientFor);
/// Resize the shown window.
void resize(visage::ApplicationWindow& window, int width, int height);
/// DRAW THIS WINDOW, `width` by `height` native pixels, AT `scale`: set on the native window, which is what visage's top frame reads on every resize (a scale
/// set on the frames alone is overwritten by the window's own), and laid out at once. Nothing without a native window.
void applyScale(visage::ApplicationWindow& window, float scale, int width, int height);
/// Show or hide a child made by `makeChild`: it stands above everything its window draws, so it steps aside while a menu of ours is open there.
void setChildShown(uint64_t child, bool shown);
/// THE SCALE `window` IS TO BE DRAWN AT, where the editor (`editor`, its window) draws at `editorScale`: the same number where a screen's units are pixels;
/// on macOS the editor's zoom over the backing scale of the screen THIS window is on, which may be another than the editor's.
[[nodiscard]] float drawScaleFor(uint64_t window, float editorScale, uint64_t editor);
/// How far one logical unit of the editor's reaches in the units `position` and `moveTo` speak.
[[nodiscard]] double screenUnitsPerLogical(uint64_t editor, float editorScale);
/// The scale the window is being drawn at (0 without a native window).
[[nodiscard]] float scaleOf(const visage::ApplicationWindow& window);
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
/// Whether the window is still there (a host that destroys a window takes everything in it).
[[nodiscard]] bool exists(uint64_t window);
/// **A CHILD MOVED INTO ANOTHER WINDOW** at (x, y), with whatever sits in it, which is told nothing: a plugin's view into the editor, and home again. False
/// where this platform cannot, or either window is gone.
[[nodiscard]] bool canMoveChild() noexcept;
[[nodiscard]] bool moveChild(uint64_t child, uint64_t parent, int x, int y);

/// The top-level window that holds `window` (0: none), whether a window is on screen, and whether `window` is `ancestor` or inside it.
[[nodiscard]] uint64_t topLevel(uint64_t window);
[[nodiscard]] bool viewable(uint64_t window);
[[nodiscard]] bool within(uint64_t window, uint64_t ancestor);

/// **THE KEYBOARD, HANDED BACK.** A window of ours asks for no focus, but what sits in it (a plugin's editor) may take it. Called on a beat with the window and
/// the child the plugin was given: once the pointer has left the window with no button held, the focus returns to whoever had it before. NOT while the pointer
/// is on a window of the plugin's own (transient for the window or the child, or an override-redirect popup of the same client as what it put in the child), nor
/// while anybody holds the pointer grabbed: a menu or a second window of the plugin's keeps the keyboard it needs. X11 also hands it back a moment after any click or
/// drag is released over the plugin, unless the pointer there is a text cursor (the plugin's field is being typed in); the shape is read through XFixes opened at run
/// time, and where that is absent a drag hands back and a click does not.
void handKeyboardBack(uint64_t window, uint64_t child);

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