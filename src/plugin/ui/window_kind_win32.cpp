/*
 * Copyright © 2026 Owlet Records
 *
 * This file is part of Feathers.
 *
 * Feathers is free software: you can redistribute it and/or modify it under the terms of the GNU
 * General Public License as published by the Free Software Foundation, either version 3 of the
 * License, or (at your option) any later version.
 *
 * Feathers is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without
 * even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with Feathers. If not,
 * see <https://www.gnu.org/licenses/>.
 */
#include "plugin/ui/window_kind.h"

#if defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <commctrl.h>

#include <visage_app/application_window.h>
#include <visage_windowing/windowing.h>

#include <map>

// THE ONE KIND OF WINDOW ON WINDOWS: a popup that never activates (`WS_EX_NOACTIVATE`, a tool window), owned by the host's top-level window, so it stands above
// it and goes where it goes. Written against the platform's documented contract and NEVER RUN (no Windows here), which is why it sits behind the switch.

namespace feathers::ui::window_kind {

namespace {

HWND hwndOf(uint64_t window) { return reinterpret_cast<HWND>(static_cast<uintptr_t>(window)); }
uint64_t idOf(HWND window) { return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(window)); }

/// The owner each hidden window had, to be given back when it is raised. MESSAGE THREAD.
std::map<HWND, HWND>& owners() {
	static std::map<HWND, HWND> kept;
	return kept;
}

/// **WHY THIS GUARD STANDS WHATEVER THE SWITCH SAYS.** visage's procedure for a top-level window answers `WM_DESTROY` by posting `WM_QUIT` once it knows of no
/// other window of its own. Our windows are owned by the host's: destroying that destroys ours from outside, and the posted quit would end the HOST's message
/// loop. The window is made unknown to that procedure before it sees the message.
LRESULT CALLBACK guard(HWND window, UINT message, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR) {
	if (message == WM_DESTROY) {
		SetWindowLongPtrW(window, GWLP_USERDATA, 0);
		owners().erase(window);
		RemoveWindowSubclass(window, guard, id);
	}
	return DefSubclassProc(window, message, w, l);
}

/// NOTHING IS ACTIVATED AND NO FOCUS MOVES on this thread while one stands: visage shows a window as an ordinary one, which would take both from the host.
class KeepFocus {
public:
	KeepFocus() : hook_(SetWindowsHookExW(WH_CBT, &KeepFocus::refuse, nullptr, GetCurrentThreadId())) {}
	~KeepFocus() {
		if (hook_ != nullptr) {
			UnhookWindowsHookEx(hook_);
		}
	}
	KeepFocus(const KeepFocus&) = delete;
	KeepFocus& operator=(const KeepFocus&) = delete;

private:
	static LRESULT CALLBACK refuse(int code, WPARAM w, LPARAM l) {
		if (code == HCBT_ACTIVATE || code == HCBT_SETFOCUS) {
			return 1;
		}
		return CallNextHookEx(nullptr, code, w, l);
	}
	HHOOK hook_ = nullptr;
};

HWND rootOf(uint64_t window) { return window != 0 ? GetAncestor(hwndOf(window), GA_ROOT) : nullptr; }

void own(HWND window, HWND owner) { SetWindowLongPtrW(window, GWLP_HWNDPARENT, reinterpret_cast<LONG_PTR>(owner)); }

} // namespace

bool available() noexcept { return switchedOn(); }

void keepHostLoop(uint64_t window) {
	if (window != 0) {
		SetWindowSubclass(hwndOf(window), guard, 1, 0);
	}
}

uint64_t show(visage::ApplicationWindow& window, int width, int height, uint64_t transientFor) {
	if (width <= 0 || height <= 0) {
		return 0;
	}
	{
		const KeepFocus unmoved;
		window.setWindowDecoration(visage::Window::Decoration::Popup);
		window.show(visage::Dimension::nativePixels(width), visage::Dimension::nativePixels(height));
	}
	if (window.window() == nullptr) {
		return 0;
	}
	const HWND w = static_cast<HWND>(window.window()->nativeHandle());
	keepHostLoop(idOf(w));
	SetWindowLongPtrW(w, GWL_EXSTYLE, GetWindowLongPtrW(w, GWL_EXSTYLE) | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW);
	SetWindowLongPtrW(w, GWL_STYLE, GetWindowLongPtrW(w, GWL_STYLE) | WS_CLIPCHILDREN);
	own(w, rootOf(transientFor));
	SetWindowPos(w, HWND_TOP, 0, 0, width, height, SWP_NOMOVE | SWP_NOACTIVATE | SWP_FRAMECHANGED);
	// visage shows it as it makes it, at a place of its own: out of sight again at once, until `raise` shows it placed.
	ShowWindow(w, SW_HIDE);
	return idOf(w);
}

void resize(visage::ApplicationWindow& window, int width, int height) {
	window.setWindowDimensions(visage::Dimension::nativePixels(width), visage::Dimension::nativePixels(height));
	if (window.window() != nullptr) {
		SetWindowPos(static_cast<HWND>(window.window()->nativeHandle()), nullptr, 0, 0, width, height, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
	}
}

bool position(uint64_t window, int* x, int* y) {
	RECT r {};
	if (window == 0 || !GetWindowRect(hwndOf(window), &r)) {
		return false;
	}
	*x = static_cast<int>(r.left);
	*y = static_cast<int>(r.top);
	return true;
}

void moveTo(uint64_t window, int x, int y) {
	if (window != 0) {
		SetWindowPos(hwndOf(window), nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
	}
}

bool pointer(int* x, int* y) {
	POINT p {};
	if (!GetCursorPos(&p)) {
		return false;
	}
	*x = static_cast<int>(p.x);
	*y = static_cast<int>(p.y);
	return true;
}

void raise(uint64_t window) {
	if (window == 0) {
		return;
	}
	const HWND w = hwndOf(window);
	if (const auto it = owners().find(w); it != owners().end()) {
		own(w, IsWindow(it->second) ? it->second : nullptr);
		owners().erase(it);
	}
	ShowWindow(w, SW_SHOWNOACTIVATE);
	SetWindowPos(w, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

void hide(uint64_t window) {
	if (window == 0) {
		return;
	}
	const HWND w = hwndOf(window);
	ShowWindow(w, SW_HIDE);
	// OUT FROM UNDER ITS OWNER while hidden: the host may destroy that window with the editor, and an owned window goes with its owner.
	if (const HWND owner = GetWindow(w, GW_OWNER); owner != nullptr) {
		owners()[w] = owner;
		own(w, nullptr);
	}
}

void setTransient(uint64_t window, uint64_t transientFor) {
	if (window == 0) {
		return;
	}
	const HWND w = hwndOf(window);
	owners().erase(w);
	own(w, rootOf(transientFor));
}

uint64_t makeChild(uint64_t window, int x, int y, int width, int height) {
	if (window == 0) {
		return 0;
	}
	return idOf(CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, x, y, width, height, hwndOf(window), nullptr,
	                            GetModuleHandleW(nullptr), nullptr));
}

void placeChild(uint64_t child, int x, int y, int width, int height) {
	if (child != 0) {
		SetWindowPos(hwndOf(child), nullptr, x, y, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
	}
}

void setChildShown(uint64_t child, bool shown) {
	if (child != 0) {
		ShowWindow(hwndOf(child), shown ? SW_SHOWNA : SW_HIDE);
	}
}

void destroyChild(uint64_t child) {
	if (child != 0) {
		DestroyWindow(hwndOf(child));
	}
}

bool exists(uint64_t window) { return window != 0 && IsWindow(hwndOf(window)) != 0; }

// A PLUGIN'S VIEW MOVES INTO THE EDITOR'S WINDOW AND HOME AGAIN: a child window takes another parent, and what the plugin put inside it goes along, told
// nothing. Both are windows of this thread (the host's message thread makes and moves them), which `SetParent` needs. Behind the same switch as the kind.
bool canMoveChild() noexcept { return available(); }

bool moveChild(uint64_t child, uint64_t parent, int x, int y) {
	if (!exists(child) || !exists(parent) || child == parent || within(parent, child)) {
		return false;
	}
	const HWND c = hwndOf(child);
	SetLastError(0);
	if (SetParent(c, hwndOf(parent)) == nullptr && GetLastError() != 0) {
		return false;
	}
	SetWindowPos(c, HWND_TOP, x, y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
	return true;
}

uint64_t topLevel(uint64_t window) { return idOf(rootOf(window)); }

bool viewable(uint64_t window) { return window != 0 && IsWindowVisible(hwndOf(window)) != 0; }

bool within(uint64_t window, uint64_t ancestor) {
	return window != 0 && ancestor != 0 && (window == ancestor || IsChild(hwndOf(ancestor), hwndOf(window)) != 0);
}

void handKeyboardBack(uint64_t window, uint64_t) {
	static HWND before = nullptr;
	if (window == 0) {
		return;
	}
	const HWND w = hwndOf(window);
	const HWND focus = GetFocus();
	if (focus == nullptr || !(focus == w || IsChild(w, focus))) {
		before = focus; // who had it before anything of ours took it
		return;
	}
	POINT p {};
	if (!GetCursorPos(&p) || GetCapture() != nullptr || GetKeyState(VK_LBUTTON) < 0 || GetKeyState(VK_RBUTTON) < 0 || GetKeyState(VK_MBUTTON) < 0) {
		return;
	}
	// THE POINTER ON OUR WINDOW, or on one owned by it or by one it owns (a plugin's menu or second window): the keyboard stays.
	for (HWND under = WindowFromPoint(p); under != nullptr; under = GetWindow(GetAncestor(under, GA_ROOT), GW_OWNER)) {
		if (under == w || IsChild(w, under)) {
			return;
		}
	}
	if (before != nullptr && IsWindow(before)) {
		SetFocus(before);
	}
}

bool systemDrag(uint64_t) { return false; }

double pixelsPerPluginUnit(uint64_t) noexcept { return 1.0; }

bool pixelAt(uint64_t, int, int, uint32_t*) { return false; }

bool facts(uint64_t window, Facts* out) {
	RECT r {};
	if (window == 0 || !GetClientRect(hwndOf(window), &r)) {
		return false;
	}
	out->width = static_cast<int>(r.right - r.left);
	out->height = static_cast<int>(r.bottom - r.top);
	out->takesInput = (GetWindowLongPtrW(hwndOf(window), GWL_EXSTYLE) & WS_EX_NOACTIVATE) == 0;
	out->mapped = IsWindowVisible(hwndOf(window)) != 0;
	out->transientFor = idOf(GetWindow(hwndOf(window), GW_OWNER));
	return true;
}

} // namespace feathers::ui::window_kind

#endif
