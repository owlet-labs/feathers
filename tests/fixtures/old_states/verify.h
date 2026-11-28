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

// THE OLD-STATE FIXTURES, ASSERTED IN THE NEW WORLD (macros-old-state-cases-m): one `Level` is a container that now holds its macros in a lane
// (a Rack or a Chain), and `verifyLevel` checks every manifest fact about it by value: type and polarity on the bound Macros 8, the name as the M
// output's label, each route now from that M output with the same target, depth and curve (and the old core-source route gone), the macro's value
// on the container's own parameter and on the bound Macros 8's knob.

#include "manifest.h"

#include "device/endpoint.h"
#include "mod/macros8/macros8_types.h"
#include "rack/inner_chain.h"
#include "rack/rack_bridge.h"

#include <cctype>
#include <functional>
#include <map>

namespace oldstate {

namespace nr = feathers::rack;

struct Level {
	nr::RackBridge* lane = nullptr;
	nr::InnerChain* laneChain = nullptr;
	std::function<nr::RackBridge*(size_t)> chain;       ///< the bridge of chain n (a Chain device: itself, whatever n)
	std::function<double(size_t)> macroParam;           ///< macro n's value on the container's own Macro n parameter; null when not readable
};

inline feathers::DeviceInstanceId boundMacros(const Level& level) {
	REQUIRE(level.lane != nullptr);
	REQUIRE(level.lane->chainLength() >= 1);
	const feathers::DeviceInstanceId id = level.lane->deviceAtPosition(0);
	const feathers::device::Descriptor* d = level.lane->descriptorOf(id);
	REQUIRE(d != nullptr);
	REQUIRE(feathers::device::sameTag(d->traits.tag, feathers::mod::macros8::kTraits.tag));
	CHECK(level.lane->fieldAt(id, feathers::mod::macros8::kBoundField) >= 0.5f);
	return id;
}

/// THE DEVICE OF `tag` AT `position` in the chain (the position the old binary reported), or none when that place holds another kind.
inline feathers::DeviceInstanceId deviceWithTag(nr::RackBridge& bridge, const std::string& tag, size_t position = 0) {
	const feathers::DeviceInstanceId id = bridge.deviceAtPosition(position);
	const feathers::device::Descriptor* d = id != feathers::kNoInstance ? bridge.descriptorOf(id) : nullptr;
	return d != nullptr && tag == d->traits.tag ? id : feathers::kNoInstance;
}

inline size_t controlWithKey(nr::RackBridge& bridge, feathers::DeviceInstanceId id, const std::string& key) {
	const feathers::device::Descriptor* d = bridge.descriptorOf(id);
	REQUIRE(d != nullptr);
	for (size_t i = 0; i < d->params.size(); ++i) {
		if (key == d->params[i].key) {
			return i;
		}
	}
	FAIL("no control keyed " << key);
	return 0;
}

/// EVERY ROUTE OF THE MANIFEST AT THE LEVEL NAMED `where`, now from the bound Macros 8's M output `macros` (the lane's device id): same target, depth and
/// curve, and the old core-source route gone.
inline void verifyRoutes(const Fixture& f, const std::string& where, const Level& level, feathers::DeviceInstanceId macros) {
	for (const RouteFact& r : f.routes) {
		std::string levelOf = r.where;
		size_t chainAt = 0;
		const size_t slash = r.where.rfind("/chain");
		if (slash != std::string::npos && r.where.find('/', slash + 1) == std::string::npos && std::isdigit(static_cast<unsigned char>(r.where[slash + 6])) != 0) {
			levelOf = r.where.substr(0, slash);
			chainAt = static_cast<size_t>(std::atoi(r.where.c_str() + slash + 6));
		}
		if (levelOf != where) {
			continue;
		}
		CAPTURE(r.where);
		CAPTURE(r.key);
		nr::RackBridge* bridge = level.chain(chainAt);
		REQUIRE(bridge != nullptr);
		const feathers::DeviceInstanceId target = deviceWithTag(*bridge, r.tag, r.position);
		REQUIRE(target != feathers::kNoInstance);
		const feathers::backplane::Destination dest = feathers::backplane::Destination::control(target, controlWithKey(*bridge, target, r.key));
		// FROM THE M OUTPUT NOW: same depth, same curve; and nothing left on the old core source.
		const feathers::backplane::Source now = feathers::backplane::Source::laneOutput(macros, r.macro);
		CHECK(bridge->routeAmount(now, dest) == doctest::Approx(static_cast<float>(r.amount)).epsilon(1e-6).scale(1.0));
		CHECK(static_cast<int>(bridge->routeTransfer(now, dest)) == r.transfer);
		CHECK(bridge->routeAmount(feathers::backplane::Source::core(r.macro), dest) == 0.0f);
	}
}

/// EVERY FACT OF THE MANIFEST ABOUT THE LEVEL NAMED `where`. `knobs`: also read each macro's value off the bound Macros 8's output cell (the engine must have run).
inline void verifyLevel(const Fixture& f, const std::string& where, const Level& level, bool knobs) {
	namespace mm = feathers::mod::macros;
	constexpr size_t kN = feathers::mod::macros8::kMacroCount;
	CAPTURE(where);
	const feathers::DeviceInstanceId macros = boundMacros(level);
	for (const MacroFact& m : f.macros) {
		if (m.where != where) {
			continue;
		}
		CAPTURE(m.n);
		// TYPE AND POLARITY are the Macros 8's own parameters, by value.
		CHECK(level.lane->fieldAt(macros, mm::typeField(kN, m.n)) == static_cast<float>(m.type));
		CHECK(level.lane->fieldAt(macros, mm::bipolarField(kN, m.n)) == (m.bipolar ? 1.0f : 0.0f));
		// THE NAME is the M output's label; an unnamed macro carries no label of its own.
		if (m.renamed) {
			CHECK(level.lane->outputLabel(macros, m.n) == m.name);
			CHECK(level.lane->outputRelabelled(macros, m.n));
		}
		else {
			CHECK_FALSE(level.lane->outputRelabelled(macros, m.n));
		}
	}
	for (const ValueFact& v : f.values) {
		if (v.where != where) {
			continue;
		}
		CAPTURE(v.n);
		if (level.macroParam) {
			CHECK(level.macroParam(v.n) == doctest::Approx(v.value).epsilon(1e-6).scale(1.0));
		}
		if (knobs && level.laneChain != nullptr) {
			const float* cell = level.laneChain->engine().sourceCell(feathers::backplane::Source::output(macros, v.n));
			REQUIRE(cell != nullptr);
			// THE KNOB IS THE PARAMETER (bound): the output cell carries the old macro's value, as the source the routes read: a bipolar macro's is 2v - 1.
			bool bipolar = false;
			for (const MacroFact& m : f.macros) {
				bipolar = bipolar || (m.where == where && m.n == v.n && m.bipolar);
			}
			CHECK(static_cast<double>(*cell) == doctest::Approx(bipolar ? 2.0 * v.value - 1.0 : v.value).epsilon(1e-5).scale(1.0));
		}
	}
	verifyRoutes(f, where, level, macros);
}

/// THE RENDER AGREES with the old binary's first 64 samples within 1e-5 x the stored peak.
inline void verifyRender(const std::vector<float>& expected, const std::vector<float>& now) {
	REQUIRE(expected.size() == 64);
	REQUIRE(now.size() >= 64);
	const double bound = 1e-5 * peakOf(expected);
	REQUIRE(bound > 0.0);
	double worst = 0.0;
	for (size_t i = 0; i < 64; ++i) {
		worst = std::max(worst, std::fabs(static_cast<double>(now[i]) - static_cast<double>(expected[i])));
	}
	if (std::getenv("OLDSTATE_DUMP") != nullptr) {
		std::string row;
		for (size_t i = 0; i < 64; i += 4) {
			row += std::to_string(expected[i]) + "/" + std::to_string(now[i]) + " ";
		}
		MESSAGE("old/new " << row);
	}
	CHECK_MESSAGE(worst <= bound, "worst sample difference " << worst << " against the bound " << bound);
}

} // namespace oldstate
