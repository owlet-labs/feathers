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

#include "fx/marble/marble_types.h"

#include <algorithm>
#include <cmath>

namespace feathers::fx::marble {

namespace {

const device::ParamDesc* descOf(Param param) {
	const auto index = static_cast<size_t>(param);
	if (index >= std::size(kParamDescs)) {
		return nullptr;
	}
	return &kParamDescs[index];
}

float coerce(const device::ParamDesc& desc, float value) {
	if (!std::isfinite(value)) {
		return static_cast<float>(desc.def);
	}
	const float clamped = device::coerceControl(desc, value);
	return desc.stepped ? static_cast<float>(std::lround(clamped)) : clamped;
}

} // namespace

Row rowOf(const State& state) {
	Row row {};
	const Settings& s = state.settings;
	const auto put = [&](Param p, float v) { row[static_cast<size_t>(p)] = v; };
	put(Param::Enabled, s.enabled ? 1.0f : 0.0f);
	put(Param::FeedHits, s.feedHits ? 1.0f : 0.0f);
	put(Param::FeedClock, s.feedClock ? 1.0f : 0.0f);
	put(Param::FeedNotes, s.feedNotes ? 1.0f : 0.0f);
	put(Param::Trig, s.trig);
	put(Param::Rate, static_cast<float>(s.rate));
	put(Param::Poisson, s.poisson ? 1.0f : 0.0f);
	put(Param::Size, s.size);
	put(Param::Sync, s.sync ? 1.0f : 0.0f);
	put(Param::Height, s.height);
	put(Param::HeightBeats, static_cast<float>(s.heightBeats));
	put(Param::Bounce, s.bounce);
	put(Param::BounceVar, s.bounceVar);
	put(Param::Spin, s.spin);
	put(Param::Wobble, s.wobble);
	put(Param::Levels, static_cast<float>(s.levels));
	put(Param::Slope, s.slope);
	put(Param::Rumble, s.rumble);
	put(Param::Width, s.width);
	put(Param::Clack, s.clack);
	put(Param::ClackMaterial, static_cast<float>(s.clackMaterial));
	for (size_t k = 0; k < kClackKindCount; ++k) {
		row[static_cast<size_t>(Param::ClackGlass) + k] = s.clackValues[k];
	}
	put(Param::ClackVar, s.clackVar);
	put(Param::ObstacleKind, static_cast<float>(s.obstacleKind));
	put(Param::SpaceKind, static_cast<float>(s.spaceKind));
	for (size_t k = 0; k < kObstacleKinds; ++k) {
		row[static_cast<size_t>(Param::ObstacleGaps) + k] = s.obstacleValues[k];
	}
	for (size_t k = 0; k < kSpaceKinds; ++k) {
		row[static_cast<size_t>(Param::SpaceDepth) + k] = s.spaceValues[k];
	}
	put(Param::ObstacleAmount, s.obstacleAmount);
	put(Param::SpaceAmount, s.spaceAmount);
	put(Param::HpWet, s.hpWet);
	put(Param::SubThru, s.subThru ? 1.0f : 0.0f);
	put(Param::Mix, s.mix);
	put(Param::Seed, static_cast<float>(s.seed));
	return row;
}

State stateOf(const Row& row, size_t fieldsPresent) {
	State out {};
	const auto read = [&](Param p) {
		const device::ParamDesc* d = descOf(p);
		if (d == nullptr) {
			return 0.0f;
		}
		return static_cast<size_t>(p) < fieldsPresent ? coerce(*d, row[static_cast<size_t>(p)])
		                                              : static_cast<float>(d->def);
	};
	const auto readInt = [&](Param p) { return static_cast<int>(std::lround(read(p))); };
	Settings& s = out.settings;
	s.enabled = read(Param::Enabled) >= 0.5f;
	s.feedHits = read(Param::FeedHits) >= 0.5f;
	s.feedClock = read(Param::FeedClock) >= 0.5f;
	s.feedNotes = read(Param::FeedNotes) >= 0.5f;
	s.trig = read(Param::Trig);
	s.rate = std::clamp(readInt(Param::Rate), 0, static_cast<int>(device::kDivisionCount) - 1);
	s.poisson = read(Param::Poisson) >= 0.5f;
	s.size = read(Param::Size);
	s.sync = read(Param::Sync) >= 0.5f;
	s.height = read(Param::Height);
	s.heightBeats = std::clamp(readInt(Param::HeightBeats), 0, static_cast<int>(kHeightDivisionCount) - 1);
	s.bounce = read(Param::Bounce);
	s.bounceVar = read(Param::BounceVar);
	s.spin = read(Param::Spin);
	s.wobble = read(Param::Wobble);
	s.levels = std::clamp(readInt(Param::Levels), 1, kMaxLevels);
	s.slope = read(Param::Slope);
	s.rumble = read(Param::Rumble);
	s.width = read(Param::Width);
	s.clack = read(Param::Clack);
	s.clackMaterial = std::clamp(readInt(Param::ClackMaterial), 0, static_cast<int>(kClackKinds) - 1);
	for (size_t k = 0; k < kClackKindCount; ++k) {
		s.clackValues[k] = read(static_cast<Param>(static_cast<int>(Param::ClackGlass) + static_cast<int>(k)));
	}
	s.clackVar = read(Param::ClackVar);
	s.obstacleKind = std::clamp(readInt(Param::ObstacleKind), 0, static_cast<int>(kObstacleKinds) - 1);
	s.spaceKind = std::clamp(readInt(Param::SpaceKind), 0, static_cast<int>(kSpaceKinds) - 1);
	for (size_t k = 0; k < kObstacleKinds; ++k) {
		s.obstacleValues[k] = read(static_cast<Param>(static_cast<int>(Param::ObstacleGaps) + static_cast<int>(k)));
	}
	for (size_t k = 0; k < kSpaceKinds; ++k) {
		s.spaceValues[k] = read(static_cast<Param>(static_cast<int>(Param::SpaceDepth) + static_cast<int>(k)));
	}
	s.obstacleAmount = read(Param::ObstacleAmount);
	s.spaceAmount = read(Param::SpaceAmount);
	s.hpWet = read(Param::HpWet);
	s.subThru = read(Param::SubThru) >= 0.5f;
	s.mix = read(Param::Mix);
	s.seed = readInt(Param::Seed);
	return out;
}

float valueOf(const State& state, Param param) {
	return rowOf(state)[static_cast<size_t>(param)];
}

void setValueOf(State* state, Param param, float value) {
	Row row = rowOf(*state);
	row[static_cast<size_t>(param)] = value;
	*state = stateOf(row, static_cast<size_t>(Param::kCount));
}

} // namespace feathers::fx::marble
