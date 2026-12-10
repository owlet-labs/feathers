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
 *
 * --- Additional terms under GNU GPL version 3 section 7 ---
 * This file requires preservation of the above copyright notice and author attribution
 * in all copies or substantial portions of this file.
 */
#pragma once

#include <algorithm>
#include <cmath>
#include <vector>

// THE STACK, AS A PICTURE: faint copies of the drawn cycle standing either side of it, one for each part of the stack up to `kMaxCopies`, further apart the more the parts are detuned. A SCHEMATIC, as the parts' real phases drift apart
// with their detune and are never at a fixed offset: it says "this is N voices and they are spread by about this much", not where each one is at an instant.

namespace feathers::ui {

struct StackDepiction {
	static constexpr int kMaxCopies = 8;
	/// The widest the copies stand from the cycle, in turns, however far the detune.
	static constexpr double kWidest = 0.12;
	/// The offset of each faint copy from the cycle, in turns, left to right; empty for a stack of one part. The middle part of an odd stack is the cycle itself and is not repeated.
	[[nodiscard]] static std::vector<double> offsets(int parts, double detuneCents) {
		std::vector<double> out;
		if (parts < 2) {
			return out;
		}
		const int shown = std::min(parts, kMaxCopies);
		const double reach = std::clamp(std::abs(detuneCents) / 50.0 * 0.06, 0.012, kWidest);
		for (int j = 0; j < shown; ++j) {
			const double s = shown == 1 ? 0.0 : (2.0 * j / (shown - 1)) - 1.0; // -1 .. 1
			if (std::abs(s) < 1.0e-9) {
				continue;
			}
			out.push_back(s * reach);
		}
		return out;
	}
};

} // namespace feathers::ui
