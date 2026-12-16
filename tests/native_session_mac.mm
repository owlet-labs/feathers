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

#import <AppKit/AppKit.h>
#import <CoreGraphics/CoreGraphics.h>

namespace nativesession {

bool available() {
	// a logged-in graphical session (a WindowServer connection): without one an NSWindow cannot be made
	CFDictionaryRef session = CGSessionCopyCurrentDictionary();
	if (session == nullptr) {
		return false;
	}
	CFRelease(session);
	[NSApplication sharedApplication];
	return true;
}
bool contentSize(uint64_t handle, int* w, int* h) {
	NSView* v = (__bridge NSView*)reinterpret_cast<void*>(static_cast<uintptr_t>(handle));
	if (v == nil) {
		return false;
	}
	*w = static_cast<int>(v.frame.size.width + 0.5);
	*h = static_cast<int>(v.frame.size.height + 0.5);
	return true;
}
bool contentClips(uint64_t handle) {
	NSView* v = (__bridge NSView*)reinterpret_cast<void*>(static_cast<uintptr_t>(handle));
	return v != nil && v.clipsToBounds;
}
bool contentAlive(uint64_t handle) {
	NSView* v = (__bridge NSView*)reinterpret_cast<void*>(static_cast<uintptr_t>(handle));
	return v != nil && v.window != nil;
}

} // namespace nativesession
