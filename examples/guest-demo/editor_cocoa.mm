// SPDX-License-Identifier: MIT
//
// The editor on macOS: an NSView added to the host's view, drawn with Core Graphics. It lives on the host's main thread; a timer beat on that thread
// asks for a redraw when something it shows moved. Built with ARC.

#include "editor.h"

#include "canvas.h"
#include "editor_view.h"

#import <Cocoa/Cocoa.h>
#import <CoreText/CoreText.h>

#include <cmath>

/// THE VIEW: a thin shell. Everything it draws and every press it takes is the shared View's.
@interface SlapstickEditorView : NSView
@property(nonatomic, assign) demo::View* shown;
@end

namespace demo {
namespace {

constexpr NSTimeInterval kBeat = 0.015;

class CgCanvas final : public Canvas {
public:
	explicit CgCanvas(CGContextRef context) : c_(context) {}
	void rect(float x, float y, float w, float h, uint32_t rgb) override {
		fill(rgb);
		CGContextFillRect(c_, CGRectMake(x, y, w, h));
	}
	void frame(float x, float y, float w, float h, float thickness, uint32_t rgb) override {
		stroke(rgb, thickness);
		CGContextStrokeRect(c_, CGRectMake(x, y, w, h));
	}
	void disc(float cx, float cy, float radius, uint32_t rgb) override {
		fill(rgb);
		CGContextFillEllipseInRect(c_, CGRectMake(cx - radius, cy - radius, 2.0f * radius, 2.0f * radius));
	}
	void arc(float cx, float cy, float radius, float from, float to, float thickness, uint32_t rgb) override {
		stroke(rgb, thickness);
		CGContextBeginPath(c_);
		// The view is flipped (y down), so angles that grow run clockwise on the screen, as the Canvas says.
		CGContextAddArc(c_, cx, cy, radius, from, to, 0);
		CGContextStrokePath(c_);
	}
	void line(float x0, float y0, float x1, float y1, float thickness, uint32_t rgb) override {
		stroke(rgb, thickness);
		CGContextBeginPath(c_);
		CGContextMoveToPoint(c_, x0, y0);
		CGContextAddLineToPoint(c_, x1, y1);
		CGContextStrokePath(c_);
	}
	void text(float x, float y, const std::string& words, uint32_t rgb) override {
		fill(rgb);
		CTFontRef font = CTFontCreateWithName(CFSTR("Helvetica"), 13.0, nullptr);
		const void* keys[] = { kCTFontAttributeName, kCTForegroundColorFromContextAttributeName };
		const void* values[] = { font, kCFBooleanTrue };
		CFDictionaryRef attributes = CFDictionaryCreate(nullptr, keys, values, 2, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
		CFStringRef string = CFStringCreateWithCString(nullptr, words.c_str(), kCFStringEncodingUTF8);
		CFAttributedStringRef styled = CFAttributedStringCreate(nullptr, string, attributes);
		CTLineRef line = CTLineCreateWithAttributedString(styled);
		CGContextSaveGState(c_);
		CGContextSetTextMatrix(c_, CGAffineTransformMakeScale(1.0, -1.0)); // upright in a flipped view
		CGContextSetTextPosition(c_, x, y);
		CTLineDraw(line, c_);
		CGContextRestoreGState(c_);
		CFRelease(line);
		CFRelease(styled);
		CFRelease(string);
		CFRelease(attributes);
		CFRelease(font);
	}

private:
	static CGFloat part(uint32_t rgb, int shift) { return static_cast<CGFloat>((rgb >> shift) & 0xFF) / 255.0; }
	void fill(uint32_t rgb) { CGContextSetRGBFillColor(c_, part(rgb, 16), part(rgb, 8), part(rgb, 0), 1.0); }
	void stroke(uint32_t rgb, float thickness) {
		CGContextSetRGBStrokeColor(c_, part(rgb, 16), part(rgb, 8), part(rgb, 0), 1.0);
		CGContextSetLineWidth(c_, thickness);
		CGContextSetLineCap(c_, kCGLineCapButt);
	}
	CGContextRef c_;
};

} // namespace
} // namespace demo

@implementation SlapstickEditorView
- (BOOL)isFlipped {
	return YES;
}
- (BOOL)acceptsFirstMouse:(NSEvent*)event {
	(void)event;
	return YES;
}
- (void)drawRect:(NSRect)dirty {
	(void)dirty;
	if (self.shown == nullptr) {
		return;
	}
	demo::CgCanvas canvas([[NSGraphicsContext currentContext] CGContext]);
	self.shown->draw(canvas);
}
- (void)mouseDown:(NSEvent*)event {
	if (self.shown != nullptr) {
		const NSPoint at = [self convertPoint:[event locationInWindow] fromView:nil];
		self.shown->press(static_cast<float>(at.x), static_cast<float>(at.y));
	}
}
- (void)mouseDragged:(NSEvent*)event {
	if (self.shown != nullptr && self.shown->engaged()) {
		const NSPoint at = [self convertPoint:[event locationInWindow] fromView:nil];
		self.shown->move(static_cast<float>(at.x), static_cast<float>(at.y));
	}
}
- (void)mouseUp:(NSEvent*)event {
	(void)event;
	if (self.shown != nullptr) {
		self.shown->release();
	}
}
@end

namespace demo {
namespace {

class CocoaEditor final : public Editor {
public:
	CocoaEditor(Shared& shared, const clap_host& host, NSView* parent) : view_(shared, host) {
		surface_ = [[SlapstickEditorView alloc] initWithFrame:NSMakeRect(0, 0, kWidth, kHeight)];
		surface_.shown = &view_;
		[parent addSubview:surface_];
		SlapstickEditorView* surface = surface_;
		demo::View* shown = &view_;
		timer_ = [NSTimer timerWithTimeInterval:kBeat
		                                repeats:YES
		                                  block:^(NSTimer*) {
			                                  if (shown->dirty()) {
				                                  [surface setNeedsDisplay:YES];
			                                  }
		                                  }];
		[[NSRunLoop mainRunLoop] addTimer:timer_ forMode:NSRunLoopCommonModes];
	}
	~CocoaEditor() override {
		[timer_ invalidate];
		timer_ = nil;
		surface_.shown = nullptr;
		[surface_ removeFromSuperview];
		surface_ = nil;
	}

private:
	View view_;
	SlapstickEditorView* surface_ = nil;
	NSTimer* timer_ = nil;
};

} // namespace

std::unique_ptr<Editor> Editor::open(Shared& shared, const clap_host& host, uint64_t parent, double scale) {
	(void)scale; // points, not pixels: the system scales a view itself
	if (parent == 0) {
		return nullptr;
	}
	return std::make_unique<CocoaEditor>(shared, host, (__bridge NSView*)reinterpret_cast<void*>(static_cast<uintptr_t>(parent)));
}

} // namespace demo
