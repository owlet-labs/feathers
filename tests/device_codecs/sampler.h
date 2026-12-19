/*
 * Copyright © 2026 Owlet Records
 *
 * This file is part of Feathers.
 *
 * Feathers is free software: you can redistribute it and/or modify it under the
 * terms of the GNU General Public License as published by the Free Software Foundation,
 * either version 3 of the License, or (at your option) any later version.
 *
 * Feathers is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 * without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with this program.
 * If not, see <https://www.gnu.org/licenses/>.
 */

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#pragma once

#include "codec.h"
#include "fx/sampler/sampler_types.h"

#include <algorithm>
#include <cstddef>

namespace feathers::codecs {

/// This device's row codec for tests/test_device_ranges.cpp, registered from its own file (backlog NY.1).
inline constexpr Codec kSamplerCodec { fx::sampler::kTraits.tag, &tripSized<fx::sampler::Row, fx::sampler::Settings, &fx::sampler::stateOf, &fx::sampler::rowOf> };

/// THE ENGINE'S ROW: the device's first `kEngineParamCount` controls (no Poly), decoded with those present and Poly at its default.
inline RowVec tripSamplerEngine(const RowVec& in) {
	fx::sampler::Row row {};
	const size_t n = std::min(in.size(), fx::sampler::kEngineParamCount);
	for (size_t i = 0; i < n; ++i) {
		row[i] = in[i];
	}
	const fx::sampler::Row out = fx::sampler::rowOf(fx::sampler::stateOf(row, fx::sampler::kEngineParamCount));
	return RowVec(out.begin(), out.begin() + static_cast<std::ptrdiff_t>(fx::sampler::kEngineParamCount));
}
inline constexpr Codec kSamplerEngineCodec { fx::sampler::kEngineTraits.tag, &tripSamplerEngine };

} // namespace feathers::codecs
