/*
 * Copyright © 2026 Owlet Records
 *
 * This file is part of Feathers.
 *
 * Feathers is free software: you can redistribute it and/or modify it under the terms of the GNU General Public
 * License as published by the Free Software Foundation, either version 3 of the License, or (at your option) any
 * later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied
 * warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with Feathers. If not, see
 * <https://www.gnu.org/licenses/>.
 *
 * --- Additional terms under GNU GPL version 3 section 7 ---
 * This file requires preservation of the above copyright notice and author attribution in all copies or substantial
 * portions of this file.
 */

#include "fx/tshaper/tshaper_types.h"

#include <algorithm>
#include <cmath>

namespace feathers::fx::tshaper {

float gainOf(float envelope, double exponent) noexcept {
	if (exponent == 0.0) {
		return 1.0f; // the neutral patch's claim, exactly: no power is taken of anything
	}
	const float env = std::max(envelope, kEnvelopeFloor);
	// THE UPPER CLAMP IS THE SAFETY HALF OF THE FLOOR'S STORY: a negative exponent on the floor amplifies without
	// bound ((1e-5)^-2 = 1e10 per law), so the law's gain never passes kGainCeiling — see its declaration for the
	// arithmetic. The lower end is NOT clamped: an attenuating law stays exactly env^exponent, and silence ends in
	// exact zero through the floor, as always.
	return std::min(std::pow(env, static_cast<float>(exponent)), kGainCeiling);
}

//--------------------------------------------------------------------------------------------------//
// THE ROW.                                                                                              //
//--------------------------------------------------------------------------------------------------//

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
	row[static_cast<size_t>(Param::Amount)] = s.amount;
	row[static_cast<size_t>(Param::Attack)] = s.attack;
	row[static_cast<size_t>(Param::Pump)] = s.pump;
	row[static_cast<size_t>(Param::Sustain)] = s.sustain;
	row[static_cast<size_t>(Param::Clip)] = s.clip ? 1.0f : 0.0f;
	row[static_cast<size_t>(Param::Mix)] = s.mix;
	row[static_cast<size_t>(Param::AttackTime)] = s.attackTime;
	row[static_cast<size_t>(Param::PumpTime)] = s.pumpTime;
	row[static_cast<size_t>(Param::SustainTime)] = s.sustainTime;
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
	s.amount = read(Param::Amount);
	s.attack = read(Param::Attack);
	s.pump = read(Param::Pump);
	s.sustain = read(Param::Sustain);
	s.clip = read(Param::Clip) >= 0.5f;
	s.mix = read(Param::Mix);
	s.attackTime = read(Param::AttackTime);
	s.pumpTime = read(Param::PumpTime);
	s.sustainTime = read(Param::SustainTime);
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

} // namespace feathers::fx::tshaper