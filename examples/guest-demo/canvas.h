// SPDX-License-Identifier: MIT
//
// The little the editor draws with.

#pragma once

#include <cstdint>
#include <string>

namespace demo {

/// DRAWING IN THE EDITOR'S LOGICAL UNITS (560 x 320): colours are 0xRRGGBB; angles are radians, 0 at three o'clock, clockwise.
struct Canvas {
	virtual ~Canvas() = default;
	virtual void rect(float x, float y, float w, float h, uint32_t rgb) = 0;
	virtual void frame(float x, float y, float w, float h, float thickness, uint32_t rgb) = 0;
	virtual void disc(float cx, float cy, float radius, uint32_t rgb) = 0;
	virtual void arc(float cx, float cy, float radius, float from, float to, float thickness, uint32_t rgb) = 0;
	virtual void line(float x0, float y0, float x1, float y1, float thickness, uint32_t rgb) = 0;
	virtual void text(float x, float y, const std::string& words, uint32_t rgb) = 0;
};

/// WHERE A CONTROL SITS, so that anything drawing about it knows its shape.
enum class Kind { Dial, Slider, Choice, Switch };

struct Control {
	size_t param;
	Kind kind;
	float x; ///< a dial's centre, else the left edge
	float y; ///< a dial's centre, else the top edge
	float w; ///< a dial's radius, else the width
	float h;
};

} // namespace demo
