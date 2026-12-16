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

#include "native_view.h"

#include <windows.h>

namespace probe_native {

namespace {
const wchar_t kClass[] = L"FeathersProbeEditorChild";
HINSTANCE thisModule() {
	HMODULE m = nullptr;
	GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(&thisModule), &m);
	return m;
}
} // namespace

void* attach(void* parent, int w, int h) {
	static bool registered = false;
	if (!registered) {
		WNDCLASSW wc {};
		wc.lpfnWndProc = DefWindowProcW;
		wc.hInstance = thisModule();
		wc.lpszClassName = kClass;
		RegisterClassW(&wc); // a second registration (another load of the bundle) fails and the first stands
		registered = true;
	}
	return CreateWindowExW(0, kClass, L"", WS_CHILD | WS_VISIBLE, 0, 0, w, h, static_cast<HWND>(parent), nullptr, thisModule(), nullptr);
}
void resize(void* child, int w, int h) { SetWindowPos(static_cast<HWND>(child), nullptr, 0, 0, w, h, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE); }
bool childOf(void* child, void* parent) { return child != nullptr && parent != nullptr && GetParent(static_cast<HWND>(child)) == static_cast<HWND>(parent); }
bool size(void* child, int* w, int* h) {
	RECT r {};
	if (child == nullptr || !GetClientRect(static_cast<HWND>(child), &r)) {
		return false;
	}
	*w = r.right - r.left;
	*h = r.bottom - r.top;
	return true;
}
bool alive(void* child) { return child != nullptr && IsWindow(static_cast<HWND>(child)) != FALSE; }
bool parentAlive(void* parent) { return parent != nullptr && IsWindow(static_cast<HWND>(parent)) != FALSE; }
void detach(void* child) {
	if (child != nullptr) {
		DestroyWindow(static_cast<HWND>(child));
	}
}
void release(void*) {}

} // namespace probe_native
