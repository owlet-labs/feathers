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

#include "native_session.h"

#include <windows.h>

namespace nativesession {

bool available() {
	// a window station we can make a window on: a throwaway message-less STATIC window, made and destroyed
	HWND w = CreateWindowExW(0, L"STATIC", L"", WS_OVERLAPPED, 0, 0, 16, 16, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
	if (w == nullptr) {
		return false;
	}
	DestroyWindow(w);
	return true;
}
bool contentSize(uint64_t handle, int* w, int* h) {
	RECT r {};
	const HWND hw = reinterpret_cast<HWND>(static_cast<uintptr_t>(handle));
	if (!IsWindow(hw) || !GetClientRect(hw, &r)) {
		return false;
	}
	*w = r.right - r.left;
	*h = r.bottom - r.top;
	return true;
}
bool contentClips(uint64_t handle) {
	// the content window's own style clips its children; the FRAME's style also holds WS_CLIPCHILDREN, so it is the content window that is asked
	const HWND hw = reinterpret_cast<HWND>(static_cast<uintptr_t>(handle));
	return IsWindow(hw) && (GetWindowLongPtrW(hw, GWL_STYLE) & WS_CLIPCHILDREN) != 0;
}
bool contentAlive(uint64_t handle) { return IsWindow(reinterpret_cast<HWND>(static_cast<uintptr_t>(handle))) != FALSE; }

} // namespace nativesession
