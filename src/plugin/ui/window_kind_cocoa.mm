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

#if defined(__APPLE__)

#import <AppKit/AppKit.h>
#import <QuartzCore/QuartzCore.h>
#import <objc/runtime.h>

#include <visage_app/application_window.h>
#include <visage_windowing/windowing.h>

#include <cmath>

// THE ONE KIND OF WINDOW ON MACOS: a borderless window that is never made key by showing it, a child of the host's window so it stands above it and moves
// with it, dragged by the window system. Written against AppKit's documented contract and NEVER RUN (no Mac here), which is why it sits behind the switch.
// Windows are named by their content view, as visage and CLAP name them. Positions are backing pixels from the primary screen's top left.

/// A window another remembers without keeping it alive.
@interface FeathersWindowRef : NSObject
@property(nonatomic, weak) NSWindow* window;
@end
@implementation FeathersWindowRef
@end

namespace feathers::ui::window_kind {

namespace {

const char kOwnerKey = 0;

NSView* viewOf(uint64_t id) { return id != 0 ? (__bridge NSView*)reinterpret_cast<void*>(static_cast<uintptr_t>(id)) : nil; }
NSWindow* windowOf(uint64_t id) { return viewOf(id).window; }
CGFloat scaleOf(NSWindow* window) { return window != nil && window.backingScaleFactor > 0 ? window.backingScaleFactor : 1; }
CGFloat screenTop() { return NSMaxY(NSScreen.screens.firstObject.frame); }

/// The window it is to stand above once shown.
void rememberOwner(NSWindow* window, NSWindow* owner) {
	FeathersWindowRef* ref = [[FeathersWindowRef alloc] init];
	ref.window = owner;
	objc_setAssociatedObject(window, &kOwnerKey, ref, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
}
NSWindow* ownerOf(NSWindow* window) { return ((FeathersWindowRef*)objc_getAssociatedObject(window, &kOwnerKey)).window; }

NSRect inside(NSView* view, int x, int y, int width, int height) {
	const CGFloat s = scaleOf(view.window);
	const CGFloat top = view.isFlipped ? y / s : view.bounds.size.height - (y + height) / s;
	return NSMakeRect(x / s, top, width / s, height / s);
}

} // namespace

bool available() noexcept { return switchedOn(); }

uint64_t show(visage::ApplicationWindow& window, int width, int height, uint64_t transientFor) {
	if (width <= 0 || height <= 0) {
		return 0;
	}
	// A BORDERLESS WINDOW ORDERED FRONT, NOT MADE KEY: the host's window keeps the keyboard.
	window.setWindowDecoration(visage::Window::Decoration::Popup);
	window.show(visage::Dimension::nativePixels(width), visage::Dimension::nativePixels(height));
	if (window.window() == nullptr) {
		return 0;
	}
	const auto id = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(window.window()->nativeHandle()));
	NSWindow* made = windowOf(id);
	made.animationBehavior = NSWindowAnimationBehaviorNone;
	[made orderOut:nil]; // visage orders it front as it makes it: out again before the screen is next drawn, until `raise`
	made.level = NSNormalWindowLevel;
	made.hidesOnDeactivate = NO;
	setTransient(id, transientFor);
	return id;
}

void resize(visage::ApplicationWindow& window, int width, int height) {
	// NOT THROUGH visage's SETTER, which animates the frame: the frame is set at once, its top left held, and the view's own notice tells visage. A WINDOW'S
	// CLASS IS NEVER CHANGED to get this: AppKit observes its windows' keys by class, and one whose class was swapped throws when it is deallocated.
	NSWindow* w = window.window() != nullptr ? windowOf(static_cast<uint64_t>(reinterpret_cast<uintptr_t>(window.window()->nativeHandle()))) : nil;
	if (w == nil) {
		window.setWindowDimensions(visage::Dimension::nativePixels(width), visage::Dimension::nativePixels(height));
		return;
	}
	const CGFloat s = scaleOf(w);
	NSRect frame = w.frame;
	frame.origin.y += frame.size.height - height / s;
	frame.size = NSMakeSize(width / s, height / s);
	// AT ONCE, the layer with it: no frame animation and none implicit on the layer under it.
	[CATransaction begin];
	[CATransaction setDisableActions:YES];
	[w setFrame:frame display:YES animate:NO];
	[CATransaction commit];
}

bool position(uint64_t window, int* x, int* y) {
	NSWindow* w = windowOf(window);
	if (w == nil) {
		return false;
	}
	// POINTS from the primary screen's top left: one space across screens of any backing scale, so a place kept on one screen means the same on another.
	*x = static_cast<int>(std::lround(w.frame.origin.x));
	*y = static_cast<int>(std::lround(screenTop() - NSMaxY(w.frame)));
	return true;
}

void moveTo(uint64_t window, int x, int y) {
	NSWindow* w = windowOf(window);
	if (w == nil) {
		return;
	}
	NSRect frame = w.frame;
	frame.origin = NSMakePoint(x, screenTop() - y - frame.size.height);
	// A PLACE NO SCREEN SHOWS (a screen gone, an offset carried to a smaller one) would lose the window: its head must be reachable on some screen, else it
	// is put on its owner's.
	const NSRect head = NSMakeRect(frame.origin.x, NSMaxY(frame) - 28, frame.size.width, 28);
	BOOL reachable = NO;
	for (NSScreen* screen in NSScreen.screens) {
		const NSRect seen = NSIntersectionRect(head, screen.visibleFrame);
		reachable = reachable || (seen.size.width >= 40 && seen.size.height >= 14);
	}
	if (!reachable) {
		NSScreen* screen = ownerOf(w).screen != nil ? ownerOf(w).screen : NSScreen.mainScreen;
		const NSRect area = screen.visibleFrame;
		frame.origin.x = NSMinX(area) + 40;
		frame.origin.y = NSMaxY(area) - 40 - frame.size.height;
	}
	[w setFrameTopLeftPoint:NSMakePoint(frame.origin.x, NSMaxY(frame))];
}

bool pointer(int* x, int* y) {
	const NSPoint p = NSEvent.mouseLocation;
	*x = static_cast<int>(std::lround(p.x));
	*y = static_cast<int>(std::lround(screenTop() - p.y));
	return true;
}

void raise(uint64_t window) {
	NSWindow* w = windowOf(window);
	if (w == nil) {
		return;
	}
	NSWindow* owner = ownerOf(w);
	if (owner != nil && w.parentWindow != owner) {
		[owner addChildWindow:w ordered:NSWindowAbove];
	}
	[w orderFront:nil];
}

void hide(uint64_t window) {
	NSWindow* w = windowOf(window);
	[w.parentWindow removeChildWindow:w]; // a child cannot be ordered out and stay one
	[w orderOut:nil];
}

void setTransient(uint64_t window, uint64_t transientFor) {
	NSWindow* w = windowOf(window);
	if (w == nil) {
		return;
	}
	NSWindow* owner = windowOf(transientFor);
	const bool shown = w.isVisible;
	[w.parentWindow removeChildWindow:w];
	rememberOwner(w, owner);
	if (owner != nil && shown) {
		[owner addChildWindow:w ordered:NSWindowAbove];
	}
}

uint64_t makeChild(uint64_t window, int x, int y, int width, int height) {
	NSView* parent = viewOf(window);
	if (parent == nil) {
		return 0;
	}
	NSView* child = [[NSView alloc] initWithFrame:inside(parent, x, y, width, height)];
	child.autoresizingMask = NSViewMaxXMargin | NSViewMinYMargin;
	// THE PLUGIN'S VIEW IS CLIPPED TO THIS ONE: macOS 14 stopped clipping a view's children to its bounds, and a plugin view taller than its place (a non-flipped parent puts the excess ABOVE it) painted over our head,
	// while a click there still reached the head (hit-testing is by the child's frame, drawing was not).
	child.clipsToBounds = YES;
	[parent addSubview:child];
	return static_cast<uint64_t>(reinterpret_cast<uintptr_t>((__bridge_retained void*)child)); // ours until `destroyChild`
}

void placeChild(uint64_t child, int x, int y, int width, int height) {
	NSView* view = viewOf(child);
	if (view.superview != nil) {
		view.frame = inside(view.superview, x, y, width, height);
	}
}

void destroyChild(uint64_t child) {
	if (child != 0) {
		NSView* view = (__bridge_transfer NSView*)reinterpret_cast<void*>(static_cast<uintptr_t>(child));
		[view removeFromSuperview];
	}
}

// A CHILD OF OURS IS THERE UNTIL `destroyChild`: we hold it.
bool exists(uint64_t window) { return window != 0; }

// A PLUGIN'S VIEW MOVES INTO THE EDITOR'S VIEW AND HOME AGAIN: the view we made for it becomes a subview of another, and what the plugin put inside it goes
// along, told nothing. We hold it throughout (`makeChild`), so leaving its first superview frees nothing. Its size stays what it was; behind the same switch.
bool canMoveChild() noexcept { return available(); }

bool moveChild(uint64_t child, uint64_t parent, int x, int y) {
	NSView* view = viewOf(child);
	NSView* to = viewOf(parent);
	if (view == nil || to == nil || view == to || [to isDescendantOf:view]) {
		return false;
	}
	const NSSize size = view.frame.size;
	const CGFloat s = scaleOf(to.window);
	[view removeFromSuperview];
	[to addSubview:view];
	view.frame = inside(to, x, y, static_cast<int>(std::lround(size.width * s)), static_cast<int>(std::lround(size.height * s)));
	return true;
}

uint64_t topLevel(uint64_t window) { return windowOf(window) != nil ? window : 0; }

bool viewable(uint64_t window) { return windowOf(window).isVisible && !viewOf(window).isHiddenOrHasHiddenAncestor; }

bool within(uint64_t window, uint64_t ancestor) { return window != 0 && ancestor != 0 && [viewOf(window) isDescendantOf:viewOf(ancestor)]; }

// A WINDOW NEVER MADE KEY HAS NO KEYBOARD TO HAND BACK, as far as is known without a Mac.
void handKeyboardBack(uint64_t, uint64_t) {}

bool systemDrag(uint64_t window) {
	NSWindow* w = windowOf(window);
	NSEvent* event = NSApp.currentEvent;
	if (w == nil || event == nil || (event.type != NSEventTypeLeftMouseDown && event.type != NSEventTypeLeftMouseDragged)) {
		return false;
	}
	// ONE MOVER, FROM THE POINTER ON THE SCREEN, in points throughout: where the pointer is against where it was pressed moves the frame from where it stood.
	// The window's own coordinates are never read, and nothing is laid out or drawn by a move.
	const NSPoint grab = NSEvent.mouseLocation;
	const NSPoint from = w.frame.origin;
	for (;;) {
		NSEvent* next = [w nextEventMatchingMask:NSEventMaskLeftMouseDragged | NSEventMaskLeftMouseUp];
		if (next == nil) {
			break;
		}
		if (next.type == NSEventTypeLeftMouseUp) {
			[NSApp postEvent:next atStart:YES]; // the release is the head's to hear
			break;
		}
		const NSPoint at = NSEvent.mouseLocation;
		[w setFrameOrigin:NSMakePoint(from.x + at.x - grab.x, from.y + at.y - grab.y)];
	}
	return true;
}

void setChildShown(uint64_t child, bool shown) { viewOf(child).hidden = shown ? NO : YES; }

double pixelsPerPluginUnit(uint64_t window) noexcept {
	NSWindow* w = windowOf(window);
	if (w != nil) {
		return scaleOf(w);
	}
	return NSScreen.mainScreen != nil && NSScreen.mainScreen.backingScaleFactor > 0 ? NSScreen.mainScreen.backingScaleFactor : 1.0;
}

float drawScaleFor(uint64_t window, float editorScale, uint64_t editor) {
	NSWindow* ours = windowOf(window);
	NSWindow* theirs = windowOf(editor);
	// THE EDITOR'S SCALE IS ITS SCREEN'S BACKING SCALE TIMES ITS ZOOM: the zoom is kept, the backing scale is this window's screen's.
	return ours != nil && theirs != nil ? static_cast<float>(editorScale * scaleOf(ours) / scaleOf(theirs)) : editorScale;
}

double screenUnitsPerLogical(uint64_t editor, float editorScale) {
	NSWindow* theirs = windowOf(editor);
	return theirs != nil ? editorScale / scaleOf(theirs) : editorScale; // points, the unit of `position` and `moveTo`
}

void keepHostLoop(uint64_t) {}

bool pixelAt(uint64_t, int, int, uint32_t*) { return false; }

bool facts(uint64_t window, Facts* out) {
	NSWindow* w = windowOf(window);
	if (w == nil) {
		return false;
	}
	const CGFloat s = scaleOf(w);
	out->width = static_cast<int>(std::lround(viewOf(window).bounds.size.width * s));
	out->height = static_cast<int>(std::lround(viewOf(window).bounds.size.height * s));
	out->takesInput = w.isKeyWindow;
	out->mapped = w.isVisible;
	out->transientFor = static_cast<uint64_t>(reinterpret_cast<uintptr_t>((__bridge void*)ownerOf(w).contentView));
	return true;
}

} // namespace feathers::ui::window_kind

#endif
