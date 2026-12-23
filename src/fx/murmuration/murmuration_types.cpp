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

#include "fx/murmuration/murmuration_types.h"

#include <algorithm>
#include <cmath>

namespace feathers::fx::murmuration {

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
	row[static_cast<size_t>(Param::Enabled)] = s.enabled ? 1.0f : 0.0f;
	row[static_cast<size_t>(Param::Flock)] = static_cast<float>(s.flock);
	row[static_cast<size_t>(Param::Mode)] = static_cast<float>(s.mode);
	row[static_cast<size_t>(Param::GrainSize)] = s.grainSize;
	row[static_cast<size_t>(Param::GrainVar)] = s.grainVar;
	row[static_cast<size_t>(Param::Envelope)] = s.envelope;
	row[static_cast<size_t>(Param::Steps)] = static_cast<float>(s.steps);
	row[static_cast<size_t>(Param::Reverse)] = s.reverse;
	row[static_cast<size_t>(Param::Harmonics)] = s.harmonics;
	row[static_cast<size_t>(Param::Swoop)] = s.swoop;
	row[static_cast<size_t>(Param::Ratchet)] = s.ratchet;
	row[static_cast<size_t>(Param::Cohesion)] = s.cohesion;
	row[static_cast<size_t>(Param::Reaction)] = s.reaction;
	row[static_cast<size_t>(Param::Regroup)] = s.regroup;
	row[static_cast<size_t>(Param::Altitude)] = s.altitude;
	row[static_cast<size_t>(Param::Wingspan)] = s.wingspan;
	row[static_cast<size_t>(Param::Depth)] = s.depth;
	row[static_cast<size_t>(Param::Distance)] = s.distance;
	row[static_cast<size_t>(Param::Linger)] = s.linger;
	row[static_cast<size_t>(Param::ArpKind)] = static_cast<float>(s.arpKind);
	for (size_t k = 0; k < kArpKinds; ++k) {
		row[static_cast<size_t>(kArpValueParams[k])] = s.arpValue[k];
	}
	row[static_cast<size_t>(Param::Sync)] = static_cast<float>(s.sync);
	row[static_cast<size_t>(Param::Rate)] = s.rate;
	row[static_cast<size_t>(Param::Regen)] = s.regen;
	row[static_cast<size_t>(Param::Tone)] = s.tone;
	row[static_cast<size_t>(Param::Startle)] = s.startle ? 1.0f : 0.0f;
	row[static_cast<size_t>(Param::MotionKind)] = static_cast<float>(s.motionKind);
	for (size_t k = 0; k < kMotionKinds; ++k) {
		row[static_cast<size_t>(kMotionValueParams[k])] = s.motionValue[k];
	}
	row[static_cast<size_t>(Param::MotionRate)] = s.motionRate;
	row[static_cast<size_t>(Param::MotionDepth)] = s.motionDepth;
	row[static_cast<size_t>(Param::Twin)] = s.twin;
	row[static_cast<size_t>(Param::TwinPitch)] = s.twinPitch;
	row[static_cast<size_t>(Param::TwinKey)] = s.twinKey ? 1.0f : 0.0f;
	row[static_cast<size_t>(Param::TwinSemis)] = s.twinSemis;
	row[static_cast<size_t>(Param::TwinSpread)] = s.twinSpread;
	row[static_cast<size_t>(Param::TwinVar)] = s.twinVar;
	row[static_cast<size_t>(Param::Roost)] = s.roost ? 1.0f : 0.0f;
	row[static_cast<size_t>(Param::Trig)] = s.trig;
	row[static_cast<size_t>(Param::Notes)] = s.notes ? 1.0f : 0.0f;
	row[static_cast<size_t>(Param::HpWet)] = s.hpWet;
	row[static_cast<size_t>(Param::SubThru)] = s.subThru ? 1.0f : 0.0f;
	row[static_cast<size_t>(Param::Mix)] = s.mix;
	row[static_cast<size_t>(Param::Seed)] = static_cast<float>(s.seed);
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
	Settings& s = out.settings;
	s.enabled = read(Param::Enabled) >= 0.5f;
	s.flock = static_cast<int>(std::lround(read(Param::Flock)));
	s.mode = static_cast<int>(std::lround(read(Param::Mode)));
	s.grainSize = read(Param::GrainSize);
	s.grainVar = read(Param::GrainVar);
	s.envelope = read(Param::Envelope);
	s.steps = static_cast<int>(std::lround(read(Param::Steps)));
	s.reverse = read(Param::Reverse);
	s.harmonics = read(Param::Harmonics);
	s.swoop = read(Param::Swoop);
	s.ratchet = read(Param::Ratchet);
	s.cohesion = read(Param::Cohesion);
	s.reaction = read(Param::Reaction);
	s.regroup = read(Param::Regroup);
	s.altitude = read(Param::Altitude);
	s.wingspan = read(Param::Wingspan);
	s.depth = read(Param::Depth);
	s.distance = read(Param::Distance);
	s.linger = read(Param::Linger);
	s.arpKind = std::clamp(static_cast<int>(std::lround(read(Param::ArpKind))), 0, static_cast<int>(kArpKinds) - 1);
	for (size_t k = 0; k < kArpKinds; ++k) {
		s.arpValue[k] = read(kArpValueParams[k]);
	}
	s.sync = static_cast<int>(std::lround(read(Param::Sync)));
	s.rate = read(Param::Rate);
	s.regen = read(Param::Regen);
	s.tone = read(Param::Tone);
	s.startle = read(Param::Startle) >= 0.5f;
	s.motionKind = std::clamp(static_cast<int>(std::lround(read(Param::MotionKind))), 0, static_cast<int>(kMotionKinds) - 1);
	for (size_t k = 0; k < kMotionKinds; ++k) {
		s.motionValue[k] = read(kMotionValueParams[k]);
	}
	s.motionRate = read(Param::MotionRate);
	s.motionDepth = read(Param::MotionDepth);
	s.twin = read(Param::Twin);
	s.twinPitch = read(Param::TwinPitch);
	s.twinKey = read(Param::TwinKey) >= 0.5f;
	s.twinSemis = read(Param::TwinSemis);
	s.twinSpread = read(Param::TwinSpread);
	s.twinVar = read(Param::TwinVar);
	s.roost = read(Param::Roost) >= 0.5f;
	s.trig = read(Param::Trig);
	s.notes = read(Param::Notes) >= 0.5f;
	s.hpWet = read(Param::HpWet);
	s.subThru = read(Param::SubThru) >= 0.5f;
	s.mix = read(Param::Mix);
	s.seed = static_cast<int>(std::lround(read(Param::Seed)));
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

} // namespace feathers::fx::murmuration
