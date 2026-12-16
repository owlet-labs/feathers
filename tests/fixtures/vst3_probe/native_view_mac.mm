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

#import <AppKit/AppKit.h>

namespace probe_native {

void* attach(void* parent, int w, int h) {
	NSView* p = (__bridge NSView*)parent;
	NSView* v = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, w, h)];
	[p addSubview:v]; // a nil parent leaves it unattached
	return (void*)CFBridgingRetain(v);
}
void resize(void* child, int w, int h) { ((__bridge NSView*)child).frame = NSMakeRect(0, 0, w, h); }
bool childOf(void* child, void* parent) { return child != nullptr && parent != nullptr && ((__bridge NSView*)child).superview == (__bridge NSView*)parent; }
bool size(void* child, int* w, int* h) {
	if (child == nullptr) {
		return false;
	}
	const NSSize s = ((__bridge NSView*)child).frame.size;
	*w = static_cast<int>(s.width + 0.5);
	*h = static_cast<int>(s.height + 0.5);
	return true;
}
bool alive(void* child) { return child != nullptr && ((__bridge NSView*)child).superview != nil; }
bool parentAlive(void* parent) { return parent != nullptr && ((__bridge NSView*)parent).window != nil; }
void detach(void* child) {
	if (child != nullptr) {
		[(__bridge NSView*)child removeFromSuperview];
	}
}
void release(void* child) {
	if (child != nullptr) {
		CFRelease(child);
	}
}

} // namespace probe_native
