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

#include "fx/chorus/chorus_types.h"

#include "device/format_value.h"

#include <cstdio>
#include <string>

namespace feathers::fx::chorus {

namespace {

/// WHERE A CONTROL'S VALUE COMES FROM WHEN THE ROW DOES NOT CARRY IT — its DECLARED default, never zero.
[[nodiscard]] float fieldOr(const Row& row, size_t fieldsPresent, Param p) {
	const size_t i = static_cast<size_t>(p);
	return i < fieldsPresent ? row[i] : static_cast<float>(kParamDescs[i].def);
}

/// THE VALUE CLAMPED TO ITS RANGE, a non-finite one read as the default.
[[nodiscard]] float rangedOr(const Row& row, size_t fieldsPresent, Param p) {
	const auto& d = kParamDescs[static_cast<size_t>(p)];
	const float v = fieldOr(row, fieldsPresent, p);
	return std::clamp(std::isfinite(v) ? v : static_cast<float>(d.def), static_cast<float>(d.min), static_cast<float>(d.max));
}

[[nodiscard]] int choiceOr(const Row& row, size_t fieldsPresent, Param p) {
	return static_cast<int>(std::lround(rangedOr(row, fieldsPresent, p)));
}

} // namespace

Settings stateOf(const Row& row, size_t fieldsPresent) {
	Settings s;
	s.enabled = fieldOr(row, fieldsPresent, Param::Enabled) >= 0.5f;
	s.mode = static_cast<Mode>(choiceOr(row, fieldsPresent, Param::Mode));
	s.voices = choiceOr(row, fieldsPresent, Param::Voices);
	s.delayLog2 = rangedOr(row, fieldsPresent, Param::Delay);
	s.depth = rangedOr(row, fieldsPresent, Param::Depth);
	s.rateLog2 = rangedOr(row, fieldsPresent, Param::Rate);
	s.sync = static_cast<uint32_t>(choiceOr(row, fieldsPresent, Param::Sync));
	s.shape = static_cast<Shape>(choiceOr(row, fieldsPresent, Param::Shape));
	s.seed = static_cast<uint32_t>(choiceOr(row, fieldsPresent, Param::Seed));
	s.width = rangedOr(row, fieldsPresent, Param::Width);
	s.offsetDegrees = rangedOr(row, fieldsPresent, Param::Offset);
	s.feedback = rangedOr(row, fieldsPresent, Param::Feedback);
	s.hpLog2 = rangedOr(row, fieldsPresent, Param::Hp);
	s.lpLog2 = rangedOr(row, fieldsPresent, Param::Lp);
	s.mix = rangedOr(row, fieldsPresent, Param::Mix);
	s.monoSafeOn = fieldOr(row, fieldsPresent, Param::MonoSafeOn) >= 0.5f;
	s.monoSafe = rangedOr(row, fieldsPresent, Param::MonoSafe);
	s.poly = fieldOr(row, fieldsPresent, Param::Poly) >= 0.5f;
	s.retrig = static_cast<Retrig>(choiceOr(row, fieldsPresent, Param::Retrig));
	return s;
}

Row rowOf(const Settings& s) {
	Row row {};
	row[static_cast<size_t>(Param::Enabled)] = s.enabled ? 1.0f : 0.0f;
	row[static_cast<size_t>(Param::Mode)] = static_cast<float>(s.mode);
	row[static_cast<size_t>(Param::Voices)] = static_cast<float>(s.voices);
	row[static_cast<size_t>(Param::Delay)] = s.delayLog2;
	row[static_cast<size_t>(Param::Depth)] = s.depth;
	row[static_cast<size_t>(Param::Rate)] = s.rateLog2;
	row[static_cast<size_t>(Param::Sync)] = static_cast<float>(s.sync);
	row[static_cast<size_t>(Param::Shape)] = static_cast<float>(s.shape);
	row[static_cast<size_t>(Param::Seed)] = static_cast<float>(s.seed);
	row[static_cast<size_t>(Param::Width)] = s.width;
	row[static_cast<size_t>(Param::Offset)] = s.offsetDegrees;
	row[static_cast<size_t>(Param::Feedback)] = s.feedback;
	row[static_cast<size_t>(Param::Hp)] = s.hpLog2;
	row[static_cast<size_t>(Param::Lp)] = s.lpLog2;
	row[static_cast<size_t>(Param::Mix)] = s.mix;
	row[static_cast<size_t>(Param::MonoSafeOn)] = s.monoSafeOn ? 1.0f : 0.0f;
	row[static_cast<size_t>(Param::MonoSafe)] = s.monoSafe;
	row[static_cast<size_t>(Param::Poly)] = s.poly ? 1.0f : 0.0f;
	row[static_cast<size_t>(Param::Retrig)] = static_cast<float>(s.retrig);
	return row;
}

namespace {

bool formatText(size_t control, double value, const device::TextView&, char* out, size_t size) {
	if (out == nullptr || size == 0) {
		return false;
	}
	switch (static_cast<Param>(control)) {
	case Param::Delay: {
		// A TIME ALL THE WAY DOWN: the LogSeconds convention would print the bottom "off", and a 1.5 ms delay is a real one.
		const std::string text = device::printSeconds(std::exp2(value));
		std::snprintf(out, size, "%s", text.c_str());
		return true;
	}
	case Param::Lp:
		if (lpOpen(value)) {
			// THE ENGINE BYPASSES THE LOWPASS HERE, so a frequency would describe a filter that is not running.
			std::snprintf(out, size, "open");
			return true;
		}
		return false;
	case Param::Rate: {
		// A SWEEP'S RATE IS MOSTLY UNDER ONE HERTZ: two decimals under 1 Hz, one under 10, whole above.
		const double hz = std::exp2(value);
		std::snprintf(out, size, hz < 1.0 ? "%.2f Hz" : (hz < 10.0 ? "%.1f Hz" : "%.0f Hz"), hz);
		return true;
	}
	default:
		return false;
	}
}

} // namespace

const device::TextOps kTextOps { .format = &formatText };

} // namespace feathers::fx::chorus
