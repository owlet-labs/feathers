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

// THE PROBE'S NATIVE VIEW (Windows and macOS only): what a plugin's editor does at attach, in the smallest real form: a child window (HWND) or subview (NSView) of the parent the host gave it, sized as the host sizes it, taken
// down when the view is removed. It says nothing of how a vendor's toolkit paints; it lets a test read, from the operating system, what the host handed over. Nothing here includes the SDK or Feathers.
#pragma once

#include <cstdint>

#if defined(_WIN32) || defined(__APPLE__)
#define PROBE_NATIVE 1
#endif

namespace probe_native {

// What the test reads back (read live from the OS at the moment of the call, except what is marked as recorded at removed()).
struct Report {
	int32_t enabled;            // the mode the view was made under (0 none)
	int32_t typeOk;             // recorded at attached(): the platform type string was this platform's native one
	int32_t made;               // a child was made
	int32_t childOfParent;      // live: the child's parent is the handle attached() was given
	int32_t childW, childH;     // live: the child's size (pixels on Windows, points on macOS)
	int32_t childAlive;         // live: the child still exists and is in a parent
	int32_t parentAliveAtRemoved; // recorded at removed(): the parent was still a live window/view in a window when the plugin was told to remove its view
	int32_t removedCalled;
};

#if defined(PROBE_NATIVE)
void* attach(void* parent, int w, int h);          // the child, or nullptr
void resize(void* child, int w, int h);
bool childOf(void* child, void* parent);
bool size(void* child, int* w, int* h);
bool alive(void* child);                           // exists and is attached to a parent
bool parentAlive(void* parent);                    // a live window (HWND), or a view that is in a window (NSView)
void detach(void* child);                          // destroy / remove from its parent
void release(void* child);                         // drop what we hold (a no-op on Windows)
#endif

} // namespace probe_native
