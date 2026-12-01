// SPDX-License-Identifier: MIT
//
// Without the opt-in: nothing to draw, no click taken, no extension offered.

#pragma once

#include "canvas.h"
#include "demo.h"

namespace demo {

struct Uptake {
	Uptake(const clap_host&, Shared&) {}
	/// Where the control stands, 0..1, if somebody other than its own value says so.
	[[nodiscard]] float shown(const Control&, float own) const { return own; }
	void drawUnder(Canvas&, const Control&, float) const {}
	void drawOver(Canvas&, const Control&, float) const {}
	void editing() const {}
	[[nodiscard]] bool takePress(const Control&) const { return false; }
	[[nodiscard]] const Control* dragging() const { return nullptr; }
	void drag(double) const {}
	void release() {}
	/// A number that moves when what `drawUnder` and `drawOver` would draw moves.
	[[nodiscard]] uint64_t drawn() const { return 0; }
	void start(const clap_host&) {}
	[[nodiscard]] bool take(const clap_event_header&) { return false; }
	[[nodiscard]] bool say(const Gesture&, const clap_output_events&) const { return false; }
	[[nodiscard]] const void* pluginExtension(const char*) const { return nullptr; }
};

} // namespace demo
