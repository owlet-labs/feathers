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
#include "plugin/ui/escape_grab.h"

#include <visage/app.h>

#if defined(__linux__)
#include "plugin/ui/window_kind.h"

#include <X11/Xlib.h>
#include <X11/keysym.h>

#include <algorithm>
#elif defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "plugin/ui/window_kind.h"

#include <algorithm>
#endif

namespace feathers::ui {

#if defined(__linux__)

namespace {

/// THE SERVER'S REFUSAL, HEARD FOR OUR CONNECTION ALONE: Xlib has one error handler a process, so everybody else's errors go on to whoever was there.
::Display* trapped = nullptr;
bool refusedByServer = false;
XErrorHandler previousHandler = nullptr;

int hearRefusal(::Display* display, XErrorEvent* error) {
	if (display == trapped) {
		refusedByServer = true;
		return 0;
	}
	return previousHandler != nullptr ? previousHandler(display, error) : 0;
}

/// The bit a lock key sets, 0 for a key the keyboard has no modifier for.
unsigned lockBit(::Display* display, KeySym key) {
	const KeyCode code = XKeysymToKeycode(display, key);
	XModifierKeymap* map = code != 0 ? XGetModifierMapping(display) : nullptr;
	unsigned bit = 0;
	for (int i = 0; map != nullptr && i < 8 * map->max_keypermod; ++i) {
		if (map->modifiermap[i] == code) {
			bit = 1u << (i / map->max_keypermod);
		}
	}
	if (map != nullptr) {
		XFreeModifiermap(map);
	}
	return bit;
}

} // namespace

struct EscapeGrab::Impl {
	/// Open exactly while the grab is held: closing it lets go of everything.
	::Display* display = nullptr;
	std::vector<uint64_t> targets;
	uint64_t editor = 0;
	/// An Escape we took is still down: its release is ours too, so the grab waits for it.
	bool down = false;
	/// Somebody else holds the key: not asked again for this mode.
	bool refused = false;
	/// The host has hidden or destroyed the editor, whether or not its window is still mapped.
	bool hidden = false;

	void drain(bool mode, const std::function<bool()>* cancel) {
		while (display != nullptr && XPending(display) > 0) {
			XEvent event {};
			XNextEvent(display, &event);
			if (event.type == KeyRelease) {
				down = false;
				continue;
			}
			if (event.type != KeyPress) {
				continue;
			}
			::Window focus = 0;
			int revert = 0;
			XGetInputFocus(display, &focus, &revert);
			// THE EDITOR'S OWN WINDOW ANSWERS ITS OWN KEYS.
			const bool editors = window_kind::within(static_cast<uint64_t>(focus), editor);
			const Time at = event.xkey.time;
			if (mode && !editors && cancel != nullptr && (*cancel)()) {
				down = true;
				if (display != nullptr) {
					XAllowEvents(display, AsyncKeyboard, at);
				}
			}
			else if (display != nullptr) {
				XAllowEvents(display, ReplayKeyboard, at);
			}
			if (display != nullptr) {
				XFlush(display);
			}
		}
	}

	void release() {
		if (display == nullptr) {
			return;
		}
		XSync(display, False);
		drain(false, nullptr); // a press still waiting is not ours
		XSync(display, False);
		XCloseDisplay(display);
		display = nullptr;
		targets.clear();
		down = false;
	}

	void engage(const std::vector<uint64_t>& wanted) {
		display = XOpenDisplay(nullptr);
		if (display == nullptr) {
			return;
		}
		trapped = display;
		refusedByServer = false;
		previousHandler = XSetErrorHandler(&hearRefusal);
		const KeyCode escape = XKeysymToKeycode(display, XK_Escape);
		const unsigned locks[] = { LockMask, lockBit(display, XK_Num_Lock), lockBit(display, XK_Scroll_Lock) };
		std::vector<unsigned> variants { 0u };
		for (const unsigned lock : locks) {
			for (size_t i = 0, n = variants.size(); lock != 0 && i < n; ++i) {
				if (const unsigned both = variants[i] | lock; std::find(variants.begin(), variants.end(), both) == variants.end()) {
					variants.push_back(both);
				}
			}
		}
		for (const uint64_t target : wanted) {
			for (const unsigned modifiers : variants) {
				// THE KEYBOARD WAITS (synchronous) UNTIL WE SAY WHOSE THE PRESS IS.
				XGrabKey(display, escape, modifiers, static_cast<::Window>(target), False, GrabModeAsync, GrabModeSync);
			}
		}
		XSync(display, False);
		XSetErrorHandler(previousHandler);
		trapped = nullptr;
		if (refusedByServer) {
			XCloseDisplay(display);
			display = nullptr;
			refused = true;
			return;
		}
		targets = wanted;
	}
};

EscapeGrab::EscapeGrab() : impl_(std::make_unique<Impl>()) {}

EscapeGrab::~EscapeGrab() { impl_->release(); }

void EscapeGrab::sync(bool mode, const visage::ApplicationWindow* editor, const std::vector<uint64_t>& own, const std::function<bool()>& cancel) {
	const uint64_t window =
	    editor != nullptr && editor->window() != nullptr ? static_cast<uint64_t>(reinterpret_cast<uintptr_t>(editor->window()->nativeHandle())) : 0;
	impl_->drain(mode, &cancel);
	if (!mode) {
		impl_->refused = false;
	}
	const bool shown = window != 0 && window_kind::viewable(window);
	std::vector<uint64_t> wanted;
	if (mode && shown && !impl_->hidden && !impl_->refused) {
		if (const uint64_t top = window_kind::topLevel(window); top != 0) {
			wanted.push_back(top);
			wanted.insert(wanted.end(), own.begin(), own.end());
		}
	}
	if (impl_->display != nullptr && wanted == impl_->targets) {
		return;
	}
	if (impl_->display != nullptr && wanted.empty() && impl_->down && shown) {
		return; // the key we took is still down
	}
	impl_->release();
	if (!wanted.empty()) {
		impl_->editor = window;
		impl_->engage(wanted);
	}
}

void EscapeGrab::editorShown(bool shown) {
	impl_->hidden = !shown;
	impl_->release();
}

bool EscapeGrab::held() const noexcept { return impl_->display != nullptr; }

#elif defined(_WIN32)

// ESCAPE ON WINDOWS: a keyboard hook on the editor's own thread alone, for the life of a mode, which takes an Escape that closes the mode and passes every
// other key on. NEVER RUN (no Windows here).

struct EscapeGrab::Impl {
	HHOOK hook = nullptr;
	HWND editor = nullptr;
	bool mode = false;
	bool hidden = false;
	/// An Escape we took is still down: its release is ours too.
	bool took = false;
	std::function<bool()> cancel;

	/// Every grab listening, so that the hook can find them. MESSAGE THREAD.
	static std::vector<Impl*>& listening() {
		static std::vector<Impl*> all;
		return all;
	}

	static LRESULT CALLBACK heard(int code, WPARAM key, LPARAM info) {
		if (code == HC_ACTION && key == VK_ESCAPE) {
			const bool up = (static_cast<uint32_t>(info) & 0x80000000u) != 0u;
			const bool plain = GetKeyState(VK_SHIFT) >= 0 && GetKeyState(VK_CONTROL) >= 0 && GetKeyState(VK_MENU) >= 0;
			const std::vector<Impl*> all = listening(); // a close may take one off the list
			for (Impl* grab : all) {
				if (std::find(listening().begin(), listening().end(), grab) == listening().end()) {
					continue;
				}
				if (up && grab->took) {
					grab->took = false;
					return 1;
				}
				const HWND focus = GetFocus();
				// THE EDITOR'S OWN WINDOW ANSWERS ITS OWN KEYS.
				const bool editors = focus != nullptr && (focus == grab->editor || IsChild(grab->editor, focus));
				if (!up && plain && !editors && grab->mode && grab->cancel && grab->cancel()) {
					grab->took = true;
					return 1;
				}
			}
		}
		return CallNextHookEx(nullptr, code, key, info);
	}

	void engage() {
		hook = SetWindowsHookExW(WH_KEYBOARD, &Impl::heard, nullptr, GetCurrentThreadId());
		if (hook != nullptr) {
			listening().push_back(this);
		}
	}

	void release() {
		if (hook != nullptr) {
			UnhookWindowsHookEx(hook);
			hook = nullptr;
		}
		std::erase(listening(), this);
		took = false;
	}
};

EscapeGrab::EscapeGrab() : impl_(std::make_unique<Impl>()) {}

EscapeGrab::~EscapeGrab() { impl_->release(); }

void EscapeGrab::sync(bool mode, const visage::ApplicationWindow* editor, const std::vector<uint64_t>&, const std::function<bool()>& cancel) {
	impl_->editor = editor != nullptr && editor->window() != nullptr ? static_cast<HWND>(editor->window()->nativeHandle()) : nullptr;
	impl_->mode = mode;
	impl_->cancel = cancel;
	const bool wanted = window_kind::switchedOn() && mode && !impl_->hidden && impl_->editor != nullptr && IsWindowVisible(impl_->editor);
	if (wanted && impl_->hook == nullptr) {
		impl_->engage();
	}
	else if (!wanted && !impl_->took) {
		impl_->release();
	}
}

void EscapeGrab::editorShown(bool shown) {
	impl_->hidden = !shown;
	impl_->release();
}

bool EscapeGrab::held() const noexcept { return impl_->hook != nullptr; }

#elif !defined(__APPLE__)

struct EscapeGrab::Impl {};

EscapeGrab::EscapeGrab() = default;
EscapeGrab::~EscapeGrab() = default;
void EscapeGrab::sync(bool, const visage::ApplicationWindow*, const std::vector<uint64_t>&, const std::function<bool()>&) {}
void EscapeGrab::editorShown(bool) {}
bool EscapeGrab::held() const noexcept { return false; }

#endif

} // namespace feathers::ui
