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
#include "plugin/ui/window_kind.h"

#if defined(__APPLE__)

#import <AppKit/AppKit.h>

#include <visage/app.h>

// ESCAPE ON MACOS: a monitor of this application's own key events for the life of a mode, which takes an Escape that closes the mode and passes everything
// else on. Written against AppKit's documented contract and NEVER RUN.

namespace feathers::ui {

struct EscapeGrab::Impl {
	id monitor = nil;
	uint64_t editor = 0;
	bool mode = false;
	bool hidden = false;
	std::function<bool()> cancel;

	[[nodiscard]] NSView* editorView() const { return editor != 0 ? (__bridge NSView*)reinterpret_cast<void*>(static_cast<uintptr_t>(editor)) : nil; }

	void release() {
		if (monitor != nil) {
			[NSEvent removeMonitor:monitor];
			monitor = nil;
		}
	}

	void engage() {
		monitor = [NSEvent addLocalMonitorForEventsMatchingMask:NSEventMaskKeyDown
		                                                handler:^NSEvent*(NSEvent* event) {
			                                                constexpr unsigned short kEscape = 53;
			                                                constexpr NSEventModifierFlags kReal = NSEventModifierFlagShift | NSEventModifierFlagControl
			                                                                                       | NSEventModifierFlagOption | NSEventModifierFlagCommand;
			                                                if (event.keyCode != kEscape || (event.modifierFlags & kReal) != 0) {
				                                                return event;
			                                                }
			                                                NSView* view = editorView();
			                                                NSResponder* first = event.window.firstResponder;
			                                                // THE EDITOR'S OWN VIEW WITH THE KEYBOARD ANSWERS ITS OWN KEYS.
			                                                if ([first isKindOfClass:NSView.class] && view != nil && [(NSView*)first isDescendantOf:view]) {
				                                                return event;
			                                                }
			                                                return mode && cancel && cancel() ? nil : event;
		                                                }];
	}
};

EscapeGrab::EscapeGrab() : impl_(std::make_unique<Impl>()) {}

EscapeGrab::~EscapeGrab() { impl_->release(); }

void EscapeGrab::sync(bool mode, const visage::ApplicationWindow* editor, const std::vector<uint64_t>&, const std::function<bool()>& cancel) {
	impl_->editor = editor != nullptr && editor->window() != nullptr ? static_cast<uint64_t>(reinterpret_cast<uintptr_t>(editor->window()->nativeHandle())) : 0;
	impl_->mode = mode;
	impl_->cancel = cancel;
	const bool wanted = window_kind::switchedOn() && mode && !impl_->hidden && impl_->editorView().window != nil;
	if (wanted && impl_->monitor == nil) {
		impl_->engage();
	}
	else if (!wanted) {
		impl_->release();
	}
}

void EscapeGrab::editorShown(bool shown) {
	impl_->hidden = !shown;
	impl_->release();
}

bool EscapeGrab::held() const noexcept { return impl_->monitor != nil; }

} // namespace feathers::ui

#endif
