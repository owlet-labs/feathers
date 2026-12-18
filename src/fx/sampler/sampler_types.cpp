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

#include "fx/sampler/sampler_types.h"

#include <algorithm>
#include <cmath>

namespace feathers::fx::sampler {

namespace {

/// AN ABSENT OR NON-FINITE FIELD IS ITS DECLARED DEFAULT (device_row.h's rule), never zero.
[[nodiscard]] float fieldOr(const Row& row, size_t fieldsPresent, Param p) {
	const size_t i = static_cast<size_t>(p);
	const float v = i < fieldsPresent ? row[i] : static_cast<float>(kParamDescs[i].def);
	return std::isfinite(v) ? v : static_cast<float>(kParamDescs[i].def);
}

[[nodiscard]] float rangedOr(const Row& row, size_t fieldsPresent, Param p) {
	const auto& d = kParamDescs[static_cast<size_t>(p)];
	return std::clamp(fieldOr(row, fieldsPresent, p), static_cast<float>(d.min), static_cast<float>(d.max));
}

[[nodiscard]] int choiceOr(const Row& row, size_t fieldsPresent, Param p) {
	const auto& d = kParamDescs[static_cast<size_t>(p)];
	return std::clamp(static_cast<int>(std::lround(fieldOr(row, fieldsPresent, p))), static_cast<int>(d.min),
	                  static_cast<int>(d.max));
}

} // namespace

Settings stateOf(const Row& row, size_t fieldsPresent) {
	Settings s;
	s.enabled = fieldOr(row, fieldsPresent, Param::Enabled) >= 0.5f;
	s.poly = fieldOr(row, fieldsPresent, Param::Poly) >= 0.5f;
	s.root = choiceOr(row, fieldsPresent, Param::Root);
	s.coarse = rangedOr(row, fieldsPresent, Param::Coarse);
	s.fine = rangedOr(row, fieldsPresent, Param::Fine);
	s.start = rangedOr(row, fieldsPresent, Param::Start);
	s.end = rangedOr(row, fieldsPresent, Param::End);
	s.loop = fieldOr(row, fieldsPresent, Param::Loop) >= 0.5f;
	s.loopStart = rangedOr(row, fieldsPresent, Param::LoopStart);
	s.loopEnd = rangedOr(row, fieldsPresent, Param::LoopEnd);
	s.mode = choiceOr(row, fieldsPresent, Param::Mode);
	s.speed = rangedOr(row, fieldsPresent, Param::Speed);
	s.keyFollow = fieldOr(row, fieldsPresent, Param::KeyFollow) >= 0.5f;
	s.level = rangedOr(row, fieldsPresent, Param::Level);
	return s;
}

Row rowOf(const Settings& s) {
	Row row {};
	const auto put = [&row](Param p, float v) { row[static_cast<size_t>(p)] = v; };
	put(Param::Enabled, s.enabled ? 1.0f : 0.0f);
	put(Param::Poly, s.poly ? 1.0f : 0.0f);
	put(Param::Root, static_cast<float>(s.root));
	put(Param::Coarse, s.coarse);
	put(Param::Fine, s.fine);
	put(Param::Start, s.start);
	put(Param::End, s.end);
	put(Param::Loop, s.loop ? 1.0f : 0.0f);
	put(Param::LoopStart, s.loopStart);
	put(Param::LoopEnd, s.loopEnd);
	put(Param::Mode, static_cast<float>(s.mode));
	put(Param::Speed, s.speed);
	put(Param::KeyFollow, s.keyFollow ? 1.0f : 0.0f);
	put(Param::Level, s.level);
	return row;
}

double stepFor(const Settings& s, float notePitch, double fileRate, double hostRate) noexcept {
	const double key = s.keyFollow ? static_cast<double>(notePitch) - static_cast<double>(s.root) : 0.0;
	const double semis = key + static_cast<double>(s.coarse) + static_cast<double>(s.fine) / 100.0;
	const double rate = hostRate > 0.0 ? fileRate / hostRate : 1.0;
	return static_cast<double>(s.speed) * std::exp2(semis / 12.0) * rate;
}

} // namespace feathers::fx::sampler
