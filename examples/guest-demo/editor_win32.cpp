// SPDX-License-Identifier: MIT
//
// The editor on Windows: a child window of the host's, drawn with GDI into a back buffer. It lives on the host's own (user interface) thread, which
// is the thread a child window's parent must be on: a timer beat there redraws it when something it shows moved.

#include "editor.h"

#include "canvas.h"
#include "editor_view.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <utility>

namespace demo {
namespace {

constexpr UINT_PTR kBeat = 1;
constexpr UINT kBeatMs = 15;
constexpr wchar_t kClassName[] = L"SlapstickGuestDemoEditor";

/// 0xRRGGBB as GDI's 0x00BBGGRR.
[[nodiscard]] COLORREF colour(uint32_t rgb) {
	return RGB((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF);
}

class GdiCanvas final : public Canvas {
public:
	GdiCanvas(HDC dc, float scale) : dc_(dc), s_(scale) {
		font_ = CreateFontW(-px(13.0f), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
		                    DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
		oldFont_ = static_cast<HFONT>(SelectObject(dc_, font_));
		SetBkMode(dc_, TRANSPARENT);
	}
	~GdiCanvas() override {
		SelectObject(dc_, oldFont_);
		DeleteObject(font_);
	}
	GdiCanvas(const GdiCanvas&) = delete;
	GdiCanvas& operator=(const GdiCanvas&) = delete;

	void rect(float x, float y, float w, float h, uint32_t rgb) override {
		const RECT r { px(x), px(y), px(x) + span(w), px(y) + span(h) };
		HBRUSH brush = CreateSolidBrush(colour(rgb));
		FillRect(dc_, &r, brush);
		DeleteObject(brush);
	}
	void frame(float x, float y, float w, float h, float thickness, uint32_t rgb) override {
		Pen pen(dc_, colour(rgb), span(thickness));
		SelectObject(dc_, GetStockObject(NULL_BRUSH));
		Rectangle(dc_, px(x), px(y), px(x) + span(w), px(y) + span(h));
	}
	void disc(float cx, float cy, float radius, uint32_t rgb) override {
		HBRUSH brush = CreateSolidBrush(colour(rgb));
		HGDIOBJ oldBrush = SelectObject(dc_, brush);
		HGDIOBJ oldPen = SelectObject(dc_, GetStockObject(NULL_PEN));
		Ellipse(dc_, px(cx - radius), px(cy - radius), px(cx + radius) + 1, px(cy + radius) + 1);
		SelectObject(dc_, oldPen);
		SelectObject(dc_, oldBrush);
		DeleteObject(brush);
	}
	void arc(float cx, float cy, float radius, float from, float to, float thickness, uint32_t rgb) override {
		// Angles run clockwise from three o'clock; GDI's Arc runs anticlockwise between two points, so the points are given in the other order.
		Pen pen(dc_, colour(rgb), span(thickness));
		const auto at = [&](float angle, float* x, float* y) {
			*x = cx + radius * std::cos(angle);
			*y = cy + radius * std::sin(angle);
		};
		float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f;
		at(from, &x0, &y0);
		at(to, &x1, &y1);
		SetArcDirection(dc_, AD_CLOCKWISE);
		Arc(dc_, px(cx - radius), px(cy - radius), px(cx + radius), px(cy + radius), px(x0), px(y0), px(x1), px(y1));
	}
	void line(float x0, float y0, float x1, float y1, float thickness, uint32_t rgb) override {
		Pen pen(dc_, colour(rgb), span(thickness));
		MoveToEx(dc_, px(x0), px(y0), nullptr);
		LineTo(dc_, px(x1), px(y1));
	}
	void text(float x, float y, const std::string& words, uint32_t rgb) override {
		SetTextColor(dc_, colour(rgb));
		SetTextAlign(dc_, TA_LEFT | TA_BASELINE);
		TextOutA(dc_, px(x), px(y), words.c_str(), static_cast<int>(words.size()));
	}

private:
	/// A pen for as long as a stroke takes.
	struct Pen {
		Pen(HDC dc, COLORREF rgb, int width) : dc_(dc), pen_(CreatePen(PS_SOLID, width, rgb)), old_(SelectObject(dc, pen_)) {}
		~Pen() {
			SelectObject(dc_, old_);
			DeleteObject(pen_);
		}
		Pen(const Pen&) = delete;
		Pen& operator=(const Pen&) = delete;
		HDC dc_;
		HPEN pen_;
		HGDIOBJ old_;
	};
	[[nodiscard]] int px(float v) const { return static_cast<int>(std::lround(v * s_)); }
	[[nodiscard]] int span(float v) const { return std::max(1, px(v)); }
	HDC dc_;
	float s_;
	HFONT font_ = nullptr;
	HFONT oldFont_ = nullptr;
};

LRESULT CALLBACK windowProc(HWND, UINT, WPARAM, LPARAM);

class Win32Editor final : public Editor {
public:
	Win32Editor(Shared& shared, const clap_host& host, HWND parent, float scale)
	    : view_(shared, host), scale_(scale), w_(static_cast<int>(std::lround(kWidth * scale))), h_(static_cast<int>(std::lround(kHeight * scale))) {
		HMODULE module = nullptr;
		GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(&windowProc), &module);
		WNDCLASSW cls {};
		if (GetClassInfoW(module, kClassName, &cls) == 0) {
			cls.lpfnWndProc = windowProc;
			cls.hInstance = module;
			cls.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
			cls.lpszClassName = kClassName;
			RegisterClassW(&cls);
		}
		window_ = CreateWindowExW(0, kClassName, L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS, 0, 0, w_, h_, parent, nullptr, module, this);
		if (window_ == nullptr) {
			return;
		}
		HDC screen = GetDC(window_);
		buffer_ = CreateCompatibleDC(screen);
		bitmap_ = CreateCompatibleBitmap(screen, w_, h_);
		ReleaseDC(window_, screen);
		oldBitmap_ = SelectObject(buffer_, bitmap_);
		draw();
		SetTimer(window_, kBeat, kBeatMs, nullptr);
	}
	~Win32Editor() override {
		if (window_ != nullptr) {
			KillTimer(window_, kBeat);
			SetWindowLongPtrW(window_, GWLP_USERDATA, 0);
			DestroyWindow(window_);
		}
		if (buffer_ != nullptr) {
			SelectObject(buffer_, oldBitmap_);
			DeleteObject(bitmap_);
			DeleteDC(buffer_);
		}
	}
	[[nodiscard]] bool ok() const { return window_ != nullptr && buffer_ != nullptr; }

	LRESULT handle(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
		switch (message) {
		case WM_LBUTTONDOWN:
			SetCapture(window);
			view_.press(static_cast<float>(GET_X_LPARAM(lparam)) / scale_, static_cast<float>(GET_Y_LPARAM(lparam)) / scale_);
			return 0;
		case WM_MOUSEMOVE:
			if (view_.engaged()) {
				view_.move(static_cast<float>(GET_X_LPARAM(lparam)) / scale_, static_cast<float>(GET_Y_LPARAM(lparam)) / scale_);
			}
			return 0;
		case WM_LBUTTONUP:
			view_.release();
			if (GetCapture() == window) {
				ReleaseCapture();
			}
			return 0;
		case WM_CAPTURECHANGED:
			view_.release(); // the hand was taken away mid-gesture: end it, so the host is not left inside one
			return 0;
		case WM_TIMER:
			if (wparam == kBeat && view_.dirty()) {
				draw();
			}
			return 0;
		case WM_ERASEBKGND:
			return 1;
		case WM_PAINT: {
			PAINTSTRUCT paint {};
			HDC dc = BeginPaint(window, &paint);
			if (buffer_ != nullptr) {
				BitBlt(dc, 0, 0, w_, h_, buffer_, 0, 0, SRCCOPY);
			}
			EndPaint(window, &paint);
			return 0;
		}
		default:
			return DefWindowProcW(window, message, wparam, lparam);
		}
	}

private:
	void draw() {
		if (buffer_ == nullptr) {
			return;
		}
		{
			GdiCanvas canvas(buffer_, scale_);
			view_.draw(canvas);
		}
		InvalidateRect(window_, nullptr, FALSE);
	}

	View view_;
	float scale_;
	int w_;
	int h_;
	HWND window_ = nullptr;
	HDC buffer_ = nullptr;
	HBITMAP bitmap_ = nullptr;
	HGDIOBJ oldBitmap_ = nullptr;
};

LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
	if (message == WM_NCCREATE) {
		// The editor comes in with the creation: from here on the window's messages are its own.
		SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(reinterpret_cast<const CREATESTRUCTW*>(lparam)->lpCreateParams));
		return DefWindowProcW(window, message, wparam, lparam);
	}
	auto* editor = reinterpret_cast<Win32Editor*>(GetWindowLongPtrW(window, GWLP_USERDATA));
	if (editor == nullptr) {
		return DefWindowProcW(window, message, wparam, lparam);
	}
	return editor->handle(window, message, wparam, lparam);
}

} // namespace

std::unique_ptr<Editor> Editor::open(Shared& shared, const clap_host& host, uint64_t parent, double scale) {
	if (parent == 0) {
		return nullptr;
	}
	auto editor = std::make_unique<Win32Editor>(shared, host, reinterpret_cast<HWND>(static_cast<uintptr_t>(parent)), scale > 0.0 ? static_cast<float>(scale) : 1.0f);
	return editor->ok() ? std::unique_ptr<Editor>(std::move(editor)) : nullptr;
}

} // namespace demo
