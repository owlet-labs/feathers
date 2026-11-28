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

// THE OLD-STATE FIXTURES' SHARED HALF (included by the generators in test_clap_render.cpp, test_rack_clap.cpp and test_rack_plugin.cpp, only under
// FEATHERS_OLD_STATE_GEN, on the OLD code): the manifest writer and the describers that read every fact from the OLD binary's own getters.
// Writes only under the directory in FEATHERS_OLD_STATE_DIR (given on the command line); the generator cases skip themselves without it.

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>

namespace {

namespace oldstate {

namespace pr = feathers::rack::parallel;
namespace flt = feathers::fx::filter;

[[maybe_unused]] std::string outDir() {
	const char* dir = std::getenv("FEATHERS_OLD_STATE_DIR");
	return dir != nullptr ? std::string(dir) : std::string();
}

[[maybe_unused]] void writeFile(const std::string& name, const void* data, size_t size) {
	std::ofstream out(outDir() + "/" + name, std::ios::binary);
	out.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
	REQUIRE(out.good());
}

struct Manifest {
	std::ostringstream text;
	void line(const std::string& s) { text << s << "\n"; }
};

[[maybe_unused]] std::string f6(double v) {
	char buffer[64];
	std::snprintf(buffer, sizeof(buffer), "%.6f", v);
	return buffer;
}

/// ONE ROUTE, as text: the source (a macro, or a device's output), the target device by tag and control by key, the depth and the curve.
[[maybe_unused]] void describeRoute(Manifest& m, const std::string& where, feathers::rack::RackBridge& bridge, const feathers::device::Route& r) {
	std::string source = r.source.device == feathers::kNoInstance ? "macro " + std::to_string(r.source.index + 1) : "output ";
	if (r.source.device != feathers::kNoInstance) {
		const feathers::device::Descriptor* sd = bridge.descriptorOf(r.source.device);
		source += std::string(sd != nullptr ? sd->traits.tag : "?") + " " + std::to_string(r.source.index);
	}
	const feathers::device::Descriptor* dd = bridge.descriptorOf(r.destination.device);
	std::string dest = dd != nullptr && r.destination.index < dd->params.size()
	                       ? std::string(dd->traits.tag) + "." + dd->params[r.destination.index].key
	                       : "?";
	const size_t position = bridge.positionOf(r.destination.device);
	m.line("route " + where + " source " + source + " target " + dest + " at " + std::to_string(position) + " amount " + f6(r.amount) + " transfer " + std::to_string(static_cast<int>(r.transfer)));
}

[[maybe_unused]] void describeBridgeRoutes(Manifest& m, const std::string& where, feathers::rack::RackBridge& bridge) {
	bridge.forEachRoute([&](const feathers::device::Route& r) { describeRoute(m, where, bridge, r); });
}

/// A RACK'S MACROS (name, type, polarity) and every chain's routes, recursing into a Rack held in a chain.
[[maybe_unused]] void describeRack(Manifest& m, const std::string& where, pr::Rack& rack) {
	for (size_t n = 0; n < 8; ++n) {
		m.line("macro " + where + " " + std::to_string(n + 1) + " name \"" + rack.macroName(n) + "\" renamed " + std::to_string(rack.macroRenamed(n))
		       + " type " + std::to_string(static_cast<int>(rack.macroType(n))) + " bipolar " + std::to_string(rack.macroBipolar(n)));
	}
	for (size_t c = 0; c < rack.chainCount(); ++c) {
		feathers::rack::RackBridge* bridge = rack.chainAt(c)->bridge();
		if (bridge == nullptr) {
			continue;
		}
		const std::string label = where + "/chain" + std::to_string(c);
		describeBridgeRoutes(m, label, *bridge);
		for (size_t k = 0; k < bridge->chainLength(); ++k) {
			const feathers::DeviceInstanceId id = bridge->deviceAtPosition(k);
			const feathers::device::Descriptor* d = bridge->descriptorOf(id);
			if (d != nullptr && feathers::device::sameTag(d->traits.tag, pr::kTraits.tag)) {
				if (pr::Rack* inner = pr::rackOf(bridge->containerSurfaceOf(id))) {
					describeRack(m, label + "/rack", *inner);
				}
			}
		}
	}
}

/// A CHAIN DEVICE'S MACROS and routes.
[[maybe_unused]] void describeChain(Manifest& m, const std::string& where, feathers::rack::RackBridge& bridge) {
	for (size_t n = 0; n < 8; ++n) {
		m.line("macro " + where + " " + std::to_string(n + 1) + " name \"" + bridge.macroName(n) + "\" renamed " + std::to_string(bridge.macroRenamed(n))
		       + " type " + std::to_string(static_cast<int>(bridge.macroType(n))) + " bipolar " + std::to_string(bridge.macroBipolar(n)));
	}
	describeBridgeRoutes(m, where, bridge);
}

[[maybe_unused]] std::string manifestText(Manifest& m) { return m.text.str(); }

} // namespace oldstate

} // namespace
