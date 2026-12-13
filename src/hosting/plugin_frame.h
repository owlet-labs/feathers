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

#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

// **THE WINDOW A HOSTED PLUGIN'S EDITOR SITS IN, AND THE FRAME WE DRAW AROUND IT.** A plain titled top-level window owned by the host side, with a margin
// all round and a child window inside it that the plugin takes as its parent (`set_parent`): so the editor is the plugin's own and the margin is ours. The margin
// is where we draw — and the only thing we draw: a quiet border, or, while a control of ours is armed for assignment, the host's assign glow.
//
// WHY NOT A visage WINDOW, AS THE EXPANDED PANELS ARE. The plugin's window is a foreign native child that paints above anything a GPU surface under it draws, so a
// GPU window would add a swap chain and a second visage window per editor (the case `test_gui_windowed` records as unsafe in a busy process) to paint four
// strips of one colour. This is a handful of Xlib calls on a connection of its own, whose descriptor the host's event loop polls.
//
// ONE FILE PER PLATFORM: `plugin_frame.cpp` is X11 (Linux), `plugin_frame_win32.cpp` a Win32 top-level window with a child window, `plugin_frame_cocoa.mm` an NSWindow with a container NSView. Windows and macOS have no descriptor to poll (`fd()` is -1): the host's own loop services the window. Sizes are PHYSICAL PIXELS on Windows and X11 (the margin scales), LOGICAL POINTS on macOS (the margin does not).

namespace feathers::hosting {

class PluginFrame {
public:
	/// WHAT THE FRAME TELLS ITS OWNER, from `pump`. Each may be null.
	struct Callbacks {
		void* ctx = nullptr;
		/// The user closed the window (its title bar's close).
		void (*closeRequested)(void* ctx) = nullptr;
		/// Escape was pressed in the frame: the owner's cancel gesture.
		void (*escape)(void* ctx) = nullptr;
	};

	virtual ~PluginFrame() = default;
	PluginFrame(const PluginFrame&) = delete;
	PluginFrame& operator=(const PluginFrame&) = delete;

	/// A FRAME FOR AN EDITOR OF `contentWidth` x `contentHeight` PIXELS at `scale` (the margin scales with it). `transientFor` is the native window it stays above (0:
	/// none). Not shown. Null when this platform has none or the display cannot be opened. MESSAGE THREAD.
	[[nodiscard]] static std::unique_ptr<PluginFrame> create(uint64_t transientFor, const std::string& title, uint32_t contentWidth,
	                                                         uint32_t contentHeight, double scale);

	/// THE NATIVE WINDOW THE PLUGIN IS GIVEN AS ITS PARENT, and the frame's own.
	[[nodiscard]] virtual uint64_t contentWindow() const = 0;
	[[nodiscard]] virtual uint64_t windowId() const = 0;

	struct Rect {
		int x = 0;
		int y = 0;
		int width = 0;
		int height = 0;
	};
	/// WHERE THE CONTENT SITS INSIDE THE FRAME, and the margin around it, in pixels.
	[[nodiscard]] virtual Rect contentRect() const = 0;
	[[nodiscard]] virtual int margin() const = 0;
	/// RESIZE FOR AN EDITOR OF A NEW SIZE.
	virtual void setContentSize(uint32_t width, uint32_t height) = 0;
	virtual void show() = 0;
	virtual void hide() = 0;
	virtual void setTitle(const std::string& title) = 0;
	/// THE HOST'S SCALE CHANGED: a frame with furniture of its own draws it at the new one (the content size follows through `setContentSize`).
	virtual void setScale(double scale) { (void)scale; }

	/// **THE ASSIGN GLOW**: on, the margin is drawn in `rgb` (0xRRGGBB); off, it is the quiet border. `glow()` is the state the drawing is made from.
	virtual void setGlow(bool on, uint32_t rgb) = 0;
	[[nodiscard]] virtual bool glow() const = 0;

	/// THE DESCRIPTOR TO POLL (readable when events wait), and the pump that handles them. Both MESSAGE THREAD.
	[[nodiscard]] virtual int fd() const = 0;
	virtual void pump() = 0;
	void setCallbacks(const Callbacks& cb) { callbacks_ = cb; }

	/// READ ONE PIXEL OF WHAT THE FRAME SHOWS (0xRRGGBB), the plugin's content included: for a test that asks what is on the screen.
	[[nodiscard]] virtual bool pixelAt(int x, int y, uint32_t* rgb) const = 0;

protected:
	PluginFrame() = default;
	Callbacks callbacks_ {};
};

#if defined(__linux__)
/// HOW MANY X ERRORS THE PLAIN FRAME'S TOLERANT HANDLER HAS IGNORED in this process (see plugin_frame.cpp: it is in place only while a plain frame stands and the process had no handler of its own). For a case and a log line.
[[nodiscard]] uint64_t plainFrameXErrorsSeen() noexcept;
#endif

/// WHO MAKES THE FRAME, where a host of the device has a window of its own kind for it; the arguments are `PluginFrame::create`'s. Empty, the plain frame is made.
using PluginFrameMaker = std::function<std::unique_ptr<PluginFrame>(uint64_t transientFor, const std::string& title, uint32_t contentWidth, uint32_t contentHeight, double scale)>;

} // namespace feathers::hosting
