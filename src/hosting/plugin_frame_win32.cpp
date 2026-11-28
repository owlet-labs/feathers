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

#include "hosting/plugin_frame.h"

#if defined(_WIN32)

// **THE PLUGIN FRAME ON WINDOWS** — written against Win32's documented contract and NEVER RUN (no Windows here): a top-level window with a margin we paint, and a child window inside it that the plugin
// takes as its parent (CLAP's `CLAP_WINDOW_API_WIN32`, an `HWND`).
//
// **SIZES ARE PHYSICAL PIXELS.** A Win32 plugin editor is sized in device pixels, so `contentWidth` and `contentHeight` are pixels, the margin is `ceil(6 * scale)` pixels (`scale` is the
// monitor's DPI over 96, which the owner hands the plugin through `gui.set_scale` as well), and the frame's outer size is the client size grown by `AdjustWindowRectEx` for the title bar.
//
// **NO MESSAGE LOOP OF OUR OWN.** The frame is created on the host's main thread, so its messages arrive through the host's own loop: `fd()` is -1 (a Windows host has no descriptor to poll and
// the posix-fd road is never offered here) and `pump()` does nothing. Close and Escape reach the owner from the window procedure, as callbacks.

#ifndef NOMINMAX
#define NOMINMAX // std::min and std::max, not the macros
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <cmath>

namespace feathers::hosting {

namespace {

constexpr int kBaseMargin = 6;
constexpr COLORREF kQuiet = RGB(0x20, 0x23, 0x2e);
constexpr COLORREF kQuietEdge = RGB(0x3a, 0x3f, 0x50);
constexpr wchar_t kFrameClass[] = L"FeathersPluginFrame";
constexpr wchar_t kContentClass[] = L"FeathersPluginContent";

std::wstring widen(const std::string& utf8) {
	if (utf8.empty()) {
		return {};
	}
	const int n = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
	std::wstring out(static_cast<size_t>(std::max(n, 0)), L'\0');
	if (n > 0) {
		MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), n);
	}
	return out;
}

COLORREF colourOf(uint32_t rgb) { return RGB((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF); }

class FrameWin32;
LRESULT CALLBACK frameProc(HWND, UINT, WPARAM, LPARAM);

class FrameWin32 final : public PluginFrame {
public:
	FrameWin32(HWND owner, const std::string& title, uint32_t w, uint32_t h, double scale)
	    : margin_(std::max(1, static_cast<int>(std::ceil(kBaseMargin * scale)))), width_(w), height_(h) {
		const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
		RECT r { 0, 0, static_cast<LONG>(w) + 2 * margin_, static_cast<LONG>(h) + 2 * margin_ };
		AdjustWindowRectEx(&r, style, FALSE, 0);
		frame_ = CreateWindowExW(0, kFrameClass, widen(title).c_str(), style, CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top, owner, nullptr,
		                         GetModuleHandleW(nullptr), this);
		content_ = CreateWindowExW(0, kContentClass, L"", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, margin_, margin_, static_cast<int>(w),
		                           static_cast<int>(h), frame_, nullptr, GetModuleHandleW(nullptr), nullptr);
	}

	~FrameWin32() override {
		// THE PLUGIN'S WINDOW IS GONE BEFORE THIS (the owner closes the editor first); destroying the frame destroys the content child with it.
		if (frame_ != nullptr) {
			SetWindowLongPtrW(frame_, GWLP_USERDATA, 0);
			DestroyWindow(frame_);
		}
	}

	[[nodiscard]] bool ok() const { return frame_ != nullptr && content_ != nullptr; }

	uint64_t contentWindow() const override { return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(content_)); }
	uint64_t windowId() const override { return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(frame_)); }
	Rect contentRect() const override { return { margin_, margin_, static_cast<int>(width_), static_cast<int>(height_) }; }
	int margin() const override { return margin_; }

	void setContentSize(uint32_t w, uint32_t h) override {
		width_ = w;
		height_ = h;
		const DWORD style = static_cast<DWORD>(GetWindowLongPtrW(frame_, GWL_STYLE));
		RECT r { 0, 0, static_cast<LONG>(w) + 2 * margin_, static_cast<LONG>(h) + 2 * margin_ };
		AdjustWindowRectEx(&r, style, FALSE, 0);
		SetWindowPos(content_, nullptr, margin_, margin_, static_cast<int>(w), static_cast<int>(h), SWP_NOZORDER | SWP_NOACTIVATE);
		SetWindowPos(frame_, nullptr, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
	}
	void show() override {
		ShowWindow(frame_, SW_SHOW);
		UpdateWindow(frame_);
	}
	void hide() override { ShowWindow(frame_, SW_HIDE); }
	void setTitle(const std::string& title) override { SetWindowTextW(frame_, widen(title).c_str()); }

	void setGlow(bool on, uint32_t rgb) override {
		glow_ = on;
		glowRgb_ = rgb & 0xFFFFFFu;
		InvalidateRect(frame_, nullptr, FALSE);
		UpdateWindow(frame_);
	}
	bool glow() const override { return glow_; }

	// NO DESCRIPTOR AND NO PUMP: the host's loop delivers this window's messages.
	int fd() const override { return -1; }
	void pump() override {}

	bool pixelAt(int x, int y, uint32_t* rgb) const override {
		POINT p { x, y };
		if (!ClientToScreen(frame_, &p)) {
			return false;
		}
		HDC screen = GetDC(nullptr);
		const COLORREF c = GetPixel(screen, p.x, p.y);
		ReleaseDC(nullptr, screen);
		if (c == CLR_INVALID) {
			return false;
		}
		*rgb = (static_cast<uint32_t>(GetRValue(c)) << 16) | (static_cast<uint32_t>(GetGValue(c)) << 8) | GetBValue(c);
		return true;
	}

	/// THE WINDOW PROCEDURE'S HANDLING, from `frameProc`.
	LRESULT handle(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
		switch (msg) {
		case WM_CLOSE:
			if (callbacks_.closeRequested != nullptr) {
				callbacks_.closeRequested(callbacks_.ctx); // the owner closes the editor, then destroys the frame: never destroyed from here
			}
			return 0;
		case WM_KEYDOWN:
			if (wp == VK_ESCAPE) {
				if (callbacks_.escape != nullptr) {
					callbacks_.escape(callbacks_.ctx);
				}
				return 0;
			}
			break;
		case WM_ERASEBKGND:
			return 1; // painted whole in WM_PAINT
		case WM_PAINT: {
			PAINTSTRUCT ps;
			HDC dc = BeginPaint(hwnd, &ps);
			paint(dc);
			EndPaint(hwnd, &ps);
			return 0;
		}
		default:
			break;
		}
		return DefWindowProcW(hwnd, msg, wp, lp);
	}

private:
	/// THE MARGIN, IN FOUR STRIPS (the content child covers the rest, and WS_CLIPCHILDREN keeps us off it): the glow while armed, the quiet border otherwise, and a one-pixel edge.
	void paint(HDC dc) {
		RECT client;
		GetClientRect(frame_, &client);
		const int w = client.right - client.left;
		const int h = client.bottom - client.top;
		HBRUSH fill = CreateSolidBrush(glow_ ? colourOf(glowRgb_) : kQuiet);
		const RECT strips[4] = { { 0, 0, w, margin_ }, { 0, h - margin_, w, h }, { 0, margin_, margin_, h - margin_ }, { w - margin_, margin_, w, h - margin_ } };
		for (const RECT& s : strips) {
			FillRect(dc, &s, fill);
		}
		DeleteObject(fill);
		HBRUSH edge = CreateSolidBrush(glow_ ? colourOf(glowRgb_) : kQuietEdge);
		const RECT whole { 0, 0, w, h };
		FrameRect(dc, &whole, edge);
		DeleteObject(edge);
	}

	HWND frame_ = nullptr;
	HWND content_ = nullptr;
	int margin_ = 0;
	uint32_t width_ = 0;
	uint32_t height_ = 0;
	bool glow_ = false;
	uint32_t glowRgb_ = 0;
};

LRESULT CALLBACK frameProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
	if (msg == WM_NCCREATE) {
		const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lp);
		SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
	}
	auto* self = reinterpret_cast<FrameWin32*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
	return self != nullptr ? self->handle(hwnd, msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT CALLBACK contentProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) { return DefWindowProcW(hwnd, msg, wp, lp); }

bool registerClasses() {
	static const bool done = [] {
		WNDCLASSEXW frame {};
		frame.cbSize = sizeof(frame);
		frame.lpfnWndProc = frameProc;
		frame.hInstance = GetModuleHandleW(nullptr);
		frame.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512)) /* IDC_ARROW, spelled wide whatever UNICODE says */;
		frame.lpszClassName = kFrameClass;
		WNDCLASSEXW content = frame;
		content.lpfnWndProc = contentProc;
		content.lpszClassName = kContentClass;
		return RegisterClassExW(&frame) != 0 && RegisterClassExW(&content) != 0;
	}();
	return done;
}

} // namespace

std::unique_ptr<PluginFrame> PluginFrame::create(uint64_t transientFor, const std::string& title, uint32_t contentWidth, uint32_t contentHeight,
                                                 double scale) {
	if (contentWidth == 0 || contentHeight == 0 || !registerClasses()) {
		return nullptr;
	}
	auto frame = std::make_unique<FrameWin32>(reinterpret_cast<HWND>(static_cast<uintptr_t>(transientFor)), title, contentWidth, contentHeight, scale);
	return frame->ok() ? std::unique_ptr<PluginFrame>(std::move(frame)) : nullptr;
}

} // namespace feathers::hosting

#endif
