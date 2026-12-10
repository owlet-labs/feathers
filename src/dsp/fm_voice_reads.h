/*
 * Copyright © 2026 Owlet Records
 *
 * This file is part of Feathers.
 *
 * Feathers is free software: you can redistribute it and/or modify it under the
 * terms of the GNU General Public License as published by the Free Software Foundation,
 * either version 3 of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 * without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with this program.
 * If not, see <https://www.gnu.org/licenses/>.
 */

#pragma once

#include "dsp/compiler_attrs.h"
#include "dsp/basic_shapes.h"

#include <cmath>

namespace feathers::fmx {

// THE TABLE READS the FM voice's slot loops use, as `shapes_detail::lerpAt`, `evalShapesUnit` and `evalShapes` (basic_shapes.h) with the same arithmetic, forced inline: this file's slot loops are many and large, and the compiler stops inlining the plain ones into them (a call per sample, about 8 percent of a lone slot).
FEATHERS_ALWAYS_INLINE inline float lerpInl(const float* row, int len, double wrapped) {
	const double u = wrapped * static_cast<double>(len);
	int idx = static_cast<int>(u);
	if (idx >= len) {
		idx = len - 1;
	}
	const float frac = static_cast<float>(u - static_cast<double>(idx));
	return row[idx] + (row[idx + 1] - row[idx]) * frac;
}

FEATHERS_ALWAYS_INLINE inline float readShapes(const ShapesWeights& w, int mip, double wrapped) {
	using namespace shapes_detail;
	float out = 0.0f;
	if (w.sine != 0.0f) {
		out += w.sine * lerpInl(gSine, kShapesTableSize, wrapped);
	}
	if (w.triangle == 0.0f && w.saw == 0.0f && w.square == 0.0f) {
		return out;
	}
	const int m = mip < 0 ? 0 : (mip >= kShapesMipCount ? kShapesMipCount - 1 : mip);
	const int at = shapesMipOffset(m);
	const int len = shapesMipLength(m);
	if (w.triangle != 0.0f) {
		out += w.triangle * lerpInl(gLadders[0] + at, len, wrapped);
	}
	if (w.saw != 0.0f) {
		out += w.saw * lerpInl(gLadders[1] + at, len, wrapped);
	}
	if (w.square != 0.0f) {
		out += w.square * lerpInl(gLadders[2] + at, len, wrapped);
	}
	return out;
}

FEATHERS_ALWAYS_INLINE inline float readUnitInl(const ShapesWeights& w, int mip, double phase) { return readShapes(w, mip, phase >= 1.0 ? 0.0 : phase); }
FEATHERS_ALWAYS_INLINE inline float readInl(const ShapesWeights& w, int mip, double phase01) { return readShapes(w, mip, phase01 - std::floor(phase01)); }

} // namespace feathers::fmx
