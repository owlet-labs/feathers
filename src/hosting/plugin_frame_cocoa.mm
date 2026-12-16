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

#if defined(__APPLE__)

// **THE PLUGIN FRAME ON MACOS** — written against AppKit's documented contract and NEVER RUN (no Mac here): an `NSWindow` whose content view paints the margin we own, with a container `NSView`
// inside it that the plugin is parented into (CLAP's `CLAP_WINDOW_API_COCOA`, an `NSView*`).
//
// **SIZES ARE LOGICAL POINTS.** A Cocoa plugin editor is sized in points and the system scales it for the display, so `contentWidth` and `contentHeight` are points, the margin is 6 points whatever
// `scale` says, and the owner does NOT call `gui.set_scale` (CLAP leaves scaling to the OS on macOS; `ClapGuest` skips it there).
//
// **MAIN THREAD, NO RUN LOOP OF OUR OWN.** Everything here is the host's main thread, and the window is serviced by the host's `NSApplication` loop: `fd()` is -1, `pump()` does nothing, and close and
// Escape reach the owner from the window's delegate and its key handling as callbacks. Not retained past the frame: ARC owns the window, `close` releases it.

#import <AppKit/AppKit.h>

#include <algorithm>
#include <cstdlib>

@interface FeathersFrameView : NSView
@property(nonatomic, assign) BOOL glow;
@property(nonatomic, assign) uint32_t glowRgb;
@property(nonatomic, assign) CGFloat margin;
@end

@implementation FeathersFrameView
- (BOOL)isFlipped {
	return YES; // origin at the top left, as the frame's rectangles are stated
}
- (void)drawRect:(NSRect)dirty {
	(void)dirty;
	const NSRect b = self.bounds;
	NSColor* fill = _glow ? [NSColor colorWithSRGBRed:((_glowRgb >> 16) & 0xFF) / 255.0 green:((_glowRgb >> 8) & 0xFF) / 255.0 blue:(_glowRgb & 0xFF) / 255.0 alpha:1.0]
	                      : [NSColor colorWithSRGBRed:0x20 / 255.0 green:0x23 / 255.0 blue:0x2e / 255.0 alpha:1.0];
	[fill setFill];
	NSRectFill(NSMakeRect(0, 0, b.size.width, _margin));
	NSRectFill(NSMakeRect(0, b.size.height - _margin, b.size.width, _margin));
	NSRectFill(NSMakeRect(0, _margin, _margin, b.size.height - 2 * _margin));
	NSRectFill(NSMakeRect(b.size.width - _margin, _margin, _margin, b.size.height - 2 * _margin));
	NSColor* edge = _glow ? fill : [NSColor colorWithSRGBRed:0x3a / 255.0 green:0x3f / 255.0 blue:0x50 / 255.0 alpha:1.0];
	[edge setStroke];
	NSFrameRect(b);
}
@end

/// THE WINDOW: Escape and the close button reach the owner; neither closes anything here.
@interface FeathersFrameWindow : NSWindow <NSWindowDelegate>
@property(nonatomic, assign) feathers::hosting::PluginFrame::Callbacks* callbacks;
@end

@implementation FeathersFrameWindow
- (BOOL)canBecomeKeyWindow {
	return YES;
}
- (BOOL)windowShouldClose:(id)sender {
	(void)sender;
	if (_callbacks != nullptr && _callbacks->closeRequested != nullptr) {
		_callbacks->closeRequested(_callbacks->ctx); // the owner closes the editor, then destroys the frame
	}
	return NO;
}
- (void)cancelOperation:(id)sender {
	(void)sender;
	if (_callbacks != nullptr && _callbacks->escape != nullptr) {
		_callbacks->escape(_callbacks->ctx);
	}
}
@end

namespace feathers::hosting {

namespace {

constexpr int kBaseMargin = 6;

class FrameCocoa final : public PluginFrame {
public:
	FrameCocoa(uint64_t transientFor, const std::string& title, uint32_t w, uint32_t h) : margin_(kBaseMargin), width_(w), height_(h) {
		const NSRect rect = NSMakeRect(0, 0, w + 2.0 * margin_, h + 2.0 * margin_);
		window_ = [[FeathersFrameWindow alloc] initWithContentRect:rect
		                                                 styleMask:(NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable)
		                                                   backing:NSBackingStoreBuffered
		                                                     defer:NO];
		window_.releasedWhenClosed = NO;
		window_.delegate = window_;
		window_.callbacks = &callbacks_;
		view_ = [[FeathersFrameView alloc] initWithFrame:rect];
		view_.margin = margin_;
		view_.autoresizesSubviews = NO;
		window_.contentView = view_;
		container_ = [[NSView alloc] initWithFrame:NSMakeRect(margin_, margin_, w, h)];
		container_.autoresizingMask = NSViewNotSizable;
		// THE PLUGIN'S VIEW IS CLIPPED TO THE CONTAINER: macOS 14 stopped clipping a view's children to its bounds by default, so a plugin view larger than the container painted over the margin we own.
		container_.clipsToBounds = YES;
		[view_ addSubview:container_];
		setTitle(title);
		// STAYS ABOVE THE HOST'S WINDOW when it was given one (the NSView of the host's editor).
		if (transientFor != 0) {
			NSView* parent = (__bridge NSView*)reinterpret_cast<void*>(static_cast<uintptr_t>(transientFor));
			if (parent.window != nil) {
				[parent.window addChildWindow:window_ ordered:NSWindowAbove];
			}
		}
	}

	~FrameCocoa() override {
		// THE PLUGIN'S VIEW IS GONE BEFORE THIS (the owner closes the editor first).
		window_.callbacks = nullptr;
		[window_.parentWindow removeChildWindow:window_];
		[window_ close];
		window_ = nil;
	}

	uint64_t contentWindow() const override { return static_cast<uint64_t>(reinterpret_cast<uintptr_t>((__bridge void*)container_)); }
	uint64_t windowId() const override { return static_cast<uint64_t>(reinterpret_cast<uintptr_t>((__bridge void*)window_)); }
	Rect contentRect() const override { return { margin_, margin_, static_cast<int>(width_), static_cast<int>(height_) }; }
	int margin() const override { return margin_; }

	void setContentSize(uint32_t w, uint32_t h) override {
		width_ = w;
		height_ = h;
		[window_ setContentSize:NSMakeSize(w + 2.0 * margin_, h + 2.0 * margin_)];
		container_.frame = NSMakeRect(margin_, margin_, w, h);
		view_.needsDisplay = YES;
	}
	void show() override {
		[window_ makeKeyAndOrderFront:nil];
		logGeometry();
	}
	// WHAT IS WHERE, for a report of a band the plugin does not fill: with FEATHERS_PLUGIN_FRAME_LOG set, the window's content size, the container's frame, and each of the plugin's views (frame, autoresizing mask, whether it
	// is flipped) go to the system log, in points, with the display's backing scale. A plugin view shorter than the container shows as a gap at the container's TOP (a non-flipped container puts its child at the bottom left).
	void logGeometry() const {
		if (getenv("FEATHERS_PLUGIN_FRAME_LOG") == nullptr) {
			return;
		}
		const NSSize c = window_.contentView.frame.size;
		NSLog(@"feathers frame: content %.1f x %.1f, container (%.1f, %.1f) %.1f x %.1f, backing scale %.2f, margin %d", c.width, c.height, container_.frame.origin.x, container_.frame.origin.y,
		      container_.frame.size.width, container_.frame.size.height, window_.backingScaleFactor, margin_);
		for (NSView* sub in container_.subviews) {
			NSLog(@"feathers frame:   plugin view (%.1f, %.1f) %.1f x %.1f, mask %lu, flipped %d, layer %d", sub.frame.origin.x, sub.frame.origin.y, sub.frame.size.width, sub.frame.size.height,
			      static_cast<unsigned long>(sub.autoresizingMask), sub.isFlipped ? 1 : 0, sub.layer != nil ? 1 : 0);
		}
	}
	void hide() override { [window_ orderOut:nil]; }
	void setTitle(const std::string& title) override { window_.title = [NSString stringWithUTF8String:title.c_str()]; }

	void setGlow(bool on, uint32_t rgb) override {
		glow_ = on;
		view_.glow = on;
		view_.glowRgb = rgb & 0xFFFFFFu;
		view_.needsDisplay = YES;
	}
	bool glow() const override { return glow_; }

	// NO DESCRIPTOR AND NO PUMP: the host's run loop services this window.
	int fd() const override { return -1; }
	void pump() override {}

	bool pixelAt(int x, int y, uint32_t* rgb) const override {
		NSBitmapImageRep* rep = [view_ bitmapImageRepForCachingDisplayInRect:view_.bounds];
		if (rep == nil) {
			return false;
		}
		[view_ cacheDisplayInRect:view_.bounds toBitmapImageRep:rep];
		NSColor* c = [[rep colorAtX:x y:y] colorUsingColorSpace:[NSColorSpace sRGBColorSpace]];
		if (c == nil) {
			return false;
		}
		*rgb = (static_cast<uint32_t>(c.redComponent * 255.0 + 0.5) << 16) | (static_cast<uint32_t>(c.greenComponent * 255.0 + 0.5) << 8) |
		       static_cast<uint32_t>(c.blueComponent * 255.0 + 0.5);
		return true;
	}

private:
	FeathersFrameWindow* window_ = nil;
	FeathersFrameView* view_ = nil;
	NSView* container_ = nil;
	int margin_ = 0;
	uint32_t width_ = 0;
	uint32_t height_ = 0;
	bool glow_ = false;
};

} // namespace

std::unique_ptr<PluginFrame> PluginFrame::create(uint64_t transientFor, const std::string& title, uint32_t contentWidth, uint32_t contentHeight,
                                                 double scale) {
	(void)scale; // points: the system scales (see the header of this file)
	if (![NSThread isMainThread] || contentWidth == 0 || contentHeight == 0) {
		return nullptr;
	}
	return std::make_unique<FrameCocoa>(transientFor, title, contentWidth, contentHeight);
}

} // namespace feathers::hosting

#endif
