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

#include "fx/fmsource/fm_source_types.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace feathers::fx::fmsource {

namespace {

/// WHERE A CONTROL'S VALUE COMES FROM WHEN THE ROW DOES NOT CARRY IT — its DECLARED default, never zero.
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
	s.kind = choiceOr(row, fieldsPresent, Param::Kind);
	s.sine = rangedOr(row, fieldsPresent, Param::Sine);
	s.triangle = rangedOr(row, fieldsPresent, Param::Triangle);
	s.saw = rangedOr(row, fieldsPresent, Param::Saw);
	s.square = rangedOr(row, fieldsPresent, Param::Square);
	s.coarse = rangedOr(row, fieldsPresent, Param::Coarse);
	s.fine = rangedOr(row, fieldsPresent, Param::Fine);
	s.level = rangedOr(row, fieldsPresent, Param::Level);
	s.phase = rangedOr(row, fieldsPresent, Param::Phase);
	s.color = rangedOr(row, fieldsPresent, Param::Color);
	s.octave = choiceOr(row, fieldsPresent, Param::Octave);
	s.poly = fieldOr(row, fieldsPresent, Param::Poly) >= 0.5f;
	s.pitchOct = choiceOr(row, fieldsPresent, Param::PitchOct);
	s.pitchSemi = choiceOr(row, fieldsPresent, Param::PitchSemi);
	s.ratioNum = choiceOr(row, fieldsPresent, Param::RatioNum);
	s.ratioDen = choiceOr(row, fieldsPresent, Param::RatioDen);
	s.stackCount = choiceOr(row, fieldsPresent, Param::StackCount);
	s.stackDetune = rangedOr(row, fieldsPresent, Param::StackDetune);
	s.stackSpread = rangedOr(row, fieldsPresent, Param::StackSpread);
	s.table = choiceOr(row, fieldsPresent, Param::Table);
	s.position = rangedOr(row, fieldsPresent, Param::Position);
	s.removeFund = fieldOr(row, fieldsPresent, Param::RemoveFund) >= 0.5f;
	s.frameNorm = fieldOr(row, fieldsPresent, Param::FrameNorm) >= 0.5f;
	s.sampleRoot = choiceOr(row, fieldsPresent, Param::SampleRoot);
	s.sampleStart = rangedOr(row, fieldsPresent, Param::SampleStart);
	s.sampleEnd = rangedOr(row, fieldsPresent, Param::SampleEnd);
	s.sampleLoopMode = choiceOr(row, fieldsPresent, Param::SampleLoop);
	s.samplePlay = choiceOr(row, fieldsPresent, Param::SamplePlay);
	s.sampleLoopStart = rangedOr(row, fieldsPresent, Param::SampleLoopStart);
	s.sampleLoopEnd = rangedOr(row, fieldsPresent, Param::SampleLoopEnd);
	s.sampleCrossfade = rangedOr(row, fieldsPresent, Param::SampleCrossfade);
	s.sampleFadeIn = rangedOr(row, fieldsPresent, Param::SampleFadeIn);
	s.sampleFadeOut = rangedOr(row, fieldsPresent, Param::SampleFadeOut);
	s.sampleSpeed = rangedOr(row, fieldsPresent, Param::SampleSpeed);
	s.sampleReverse = fieldOr(row, fieldsPresent, Param::SampleReverse) >= 0.5f;
	s.sampleKeyFollow = rangedOr(row, fieldsPresent, Param::SampleKeyFollow);
	s.samplePlayStyle = choiceOr(row, fieldsPresent, Param::SamplePlayStyle);
	s.sampleOffset = rangedOr(row, fieldsPresent, Param::SampleOffset);
	for (size_t w = 0; w < kWarpSlots; ++w) {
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
	row[static_cast<size_t>(Param::Kind)] = static_cast<float>(s.kind);
	row[static_cast<size_t>(Param::Sine)] = s.sine;
	row[static_cast<size_t>(Param::Triangle)] = s.triangle;
	row[static_cast<size_t>(Param::Saw)] = s.saw;
	row[static_cast<size_t>(Param::Square)] = s.square;
	row[static_cast<size_t>(Param::Coarse)] = s.coarse;
	row[static_cast<size_t>(Param::Fine)] = s.fine;
	row[static_cast<size_t>(Param::Level)] = s.level;
	row[static_cast<size_t>(Param::Phase)] = s.phase;
	row[static_cast<size_t>(Param::Color)] = s.color;
	row[static_cast<size_t>(Param::Octave)] = static_cast<float>(s.octave);
	row[static_cast<size_t>(Param::Poly)] = s.poly ? 1.0f : 0.0f;
	row[static_cast<size_t>(Param::PitchOct)] = static_cast<float>(s.pitchOct);
	row[static_cast<size_t>(Param::PitchSemi)] = static_cast<float>(s.pitchSemi);
	row[static_cast<size_t>(Param::RatioNum)] = static_cast<float>(s.ratioNum);
	row[static_cast<size_t>(Param::RatioDen)] = static_cast<float>(s.ratioDen);
	row[static_cast<size_t>(Param::StackCount)] = static_cast<float>(s.stackCount);
	row[static_cast<size_t>(Param::StackDetune)] = s.stackDetune;
	row[static_cast<size_t>(Param::StackSpread)] = s.stackSpread;
	row[static_cast<size_t>(Param::Table)] = static_cast<float>(s.table);
	row[static_cast<size_t>(Param::Position)] = s.position;
	row[static_cast<size_t>(Param::RemoveFund)] = s.removeFund ? 1.0f : 0.0f;
	row[static_cast<size_t>(Param::FrameNorm)] = s.frameNorm ? 1.0f : 0.0f;
	row[static_cast<size_t>(Param::SampleRoot)] = static_cast<float>(s.sampleRoot);
	row[static_cast<size_t>(Param::SampleStart)] = s.sampleStart;
	row[static_cast<size_t>(Param::SampleEnd)] = s.sampleEnd;
	row[static_cast<size_t>(Param::SampleLoop)] = static_cast<float>(s.sampleLoopMode);
	row[static_cast<size_t>(Param::SamplePlay)] = static_cast<float>(s.samplePlay);
	row[static_cast<size_t>(Param::SampleLoopStart)] = s.sampleLoopStart;
	row[static_cast<size_t>(Param::SampleLoopEnd)] = s.sampleLoopEnd;
	row[static_cast<size_t>(Param::SampleCrossfade)] = s.sampleCrossfade;
	row[static_cast<size_t>(Param::SampleFadeIn)] = s.sampleFadeIn;
	row[static_cast<size_t>(Param::SampleFadeOut)] = s.sampleFadeOut;
	row[static_cast<size_t>(Param::SampleSpeed)] = s.sampleSpeed;
	row[static_cast<size_t>(Param::SampleReverse)] = s.sampleReverse ? 1.0f : 0.0f;
	row[static_cast<size_t>(Param::SampleKeyFollow)] = s.sampleKeyFollow;
	row[static_cast<size_t>(Param::SamplePlayStyle)] = static_cast<float>(s.samplePlayStyle);
	row[static_cast<size_t>(Param::SampleOffset)] = s.sampleOffset;
	for (size_t w = 0; w < kWarpSlots; ++w) {
		const size_t at = static_cast<size_t>(Param::Warp1Type) + 4 * w;
		row[at] = static_cast<float>(s.warp[w].type);
		row[at + 1] = s.warp[w].amount;
		row[at + 2] = static_cast<float>(s.warp[w].in);
		row[at + 3] = s.warp[w].var;
	}
	return row;
}

uint32_t noiseSeedFor(size_t voice, float pitchSemitones) {
	uint32_t bits = 0;
	std::memcpy(&bits, &pitchSemitones, sizeof(bits));
	uint64_t z = (static_cast<uint64_t>(voice) << 32) ^ bits ^ 0x46D5A1B3C9E7F281ull;
	z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
	z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
	z ^= z >> 31;
	return static_cast<uint32_t>(z);
}

} // namespace feathers::fx::fmsource