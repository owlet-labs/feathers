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

#include "fx/wavetable/wavetable_types.h"

#include <algorithm>
#include <cmath>

namespace feathers::fx::wavetable {

namespace {

/// WHERE A CONTROL'S VALUE COMES FROM WHEN THE ROW DOES NOT CARRY IT: its declared default, never zero.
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
	return std::clamp(static_cast<int>(std::lround(fieldOr(row, fieldsPresent, p))), static_cast<int>(d.min), static_cast<int>(d.max));
}

} // namespace

Settings stateOf(const Row& row, size_t fieldsPresent) {
	Settings s;
	s.enabled = fieldOr(row, fieldsPresent, Param::Enabled) >= 0.5f;
	s.level = rangedOr(row, fieldsPresent, Param::Level);
	s.pitchOct = choiceOr(row, fieldsPresent, Param::PitchOct);
	s.pitchSemi = choiceOr(row, fieldsPresent, Param::PitchSemi);
	s.coarse = rangedOr(row, fieldsPresent, Param::Coarse);
	s.fine = rangedOr(row, fieldsPresent, Param::Fine);
	s.table = choiceOr(row, fieldsPresent, Param::Table);
	s.position = rangedOr(row, fieldsPresent, Param::Position);
	s.poly = fieldOr(row, fieldsPresent, Param::Poly) >= 0.5f;
	s.removeFund = fieldOr(row, fieldsPresent, Param::RemoveFund) >= 0.5f;
	s.frameNorm = fieldOr(row, fieldsPresent, Param::FrameNorm) >= 0.5f;
	s.ratioNum = choiceOr(row, fieldsPresent, Param::RatioNum);
	s.ratioDen = choiceOr(row, fieldsPresent, Param::RatioDen);
	s.stackCount = choiceOr(row, fieldsPresent, Param::StackCount);
	s.stackDetune = rangedOr(row, fieldsPresent, Param::StackDetune);
	s.stackSpread = rangedOr(row, fieldsPresent, Param::StackSpread);
	for (size_t w = 0; w < fmsource::kWarpSlots; ++w) {
		const size_t at = static_cast<size_t>(Param::Warp1Type) + 4 * w;
		s.warp[w].type = choiceOr(row, fieldsPresent, static_cast<Param>(at));
		s.warp[w].amount = rangedOr(row, fieldsPresent, static_cast<Param>(at + 1));
		s.warp[w].in = choiceOr(row, fieldsPresent, static_cast<Param>(at + 2));
		s.warp[w].var = rangedOr(row, fieldsPresent, static_cast<Param>(at + 3));
	}
	return s;
}

Row rowOf(const Settings& s) {
	Row row {};
	row[static_cast<size_t>(Param::Enabled)] = s.enabled ? 1.0f : 0.0f;
	row[static_cast<size_t>(Param::Level)] = s.level;
	row[static_cast<size_t>(Param::PitchOct)] = static_cast<float>(s.pitchOct);
	row[static_cast<size_t>(Param::PitchSemi)] = static_cast<float>(s.pitchSemi);
	row[static_cast<size_t>(Param::Coarse)] = s.coarse;
	row[static_cast<size_t>(Param::Fine)] = s.fine;
	row[static_cast<size_t>(Param::Table)] = static_cast<float>(s.table);
	row[static_cast<size_t>(Param::Position)] = s.position;
	row[static_cast<size_t>(Param::Poly)] = s.poly ? 1.0f : 0.0f;
	row[static_cast<size_t>(Param::RemoveFund)] = s.removeFund ? 1.0f : 0.0f;
	row[static_cast<size_t>(Param::FrameNorm)] = s.frameNorm ? 1.0f : 0.0f;
	row[static_cast<size_t>(Param::RatioNum)] = static_cast<float>(s.ratioNum);
	row[static_cast<size_t>(Param::RatioDen)] = static_cast<float>(s.ratioDen);
	row[static_cast<size_t>(Param::StackCount)] = static_cast<float>(s.stackCount);
	row[static_cast<size_t>(Param::StackDetune)] = s.stackDetune;
	row[static_cast<size_t>(Param::StackSpread)] = s.stackSpread;
	for (size_t w = 0; w < fmsource::kWarpSlots; ++w) {
		const size_t at = static_cast<size_t>(Param::Warp1Type) + 4 * w;
		row[at] = static_cast<float>(s.warp[w].type);
		row[at + 1] = s.warp[w].amount;
		row[at + 2] = static_cast<float>(s.warp[w].in);
		row[at + 3] = s.warp[w].var;
	}
	return row;
}

} // namespace feathers::fx::wavetable
