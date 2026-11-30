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

// THE SYNTH'S OWN MACROS, AS A PATCH CARRIES THEM (included by test_clap_render.cpp, after the stream helpers it uses).
//
// Today the synth's four macros are host parameters 0x80/0x90/0xA0/0xB0, their structure (polarity, type, name) is block "macros" of the state, and every
// route from one names it as a core source. THIS FILE IS THE ONE PLACE THAT KNOWS THAT: `readMacroStructure` and `readMacroRoutes` are where the cases
// below read "where macro n lives", and a later stage that moves the macros repoints those two functions, not the manifests or the cases.
//
// Facts are text lines, one per fact, read from a running plugin that has LOADED the blob (the same function writes a manifest and checks one).

#pragma once

#include <algorithm>
#include <cstdio>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace {

namespace sm {

constexpr size_t kMacros = feathers::kMacroCount;

std::string num(double v) {
	char buffer[64];
	std::snprintf(buffer, sizeof(buffer), "%.6f", v);
	return buffer;
}

/// THE PLUGIN'S OWN SAVE, as bytes.
std::vector<uint8_t> saveBytes(const clap_plugin* p) {
	const auto* state = static_cast<const clap_plugin_state*>(p->get_extension(p, CLAP_EXT_STATE));
	REQUIRE(state != nullptr);
	StateBytes saved;
	clap_ostream out = saved.out();
	REQUIRE(state->save(p, &out));
	return saved.bytes;
}

bool loadBytes(const clap_plugin* p, const std::vector<uint8_t>& bytes) {
	const auto* state = static_cast<const clap_plugin_state*>(p->get_extension(p, CLAP_EXT_STATE));
	REQUIRE(state != nullptr);
	StateBytes in;
	in.bytes = bytes;
	clap_istream stream = in.in();
	return state->load(p, &stream);
}

double paramValue(const clap_plugin* p, clap_id id) {
	const auto* params = static_cast<const clap_plugin_params*>(p->get_extension(p, CLAP_EXT_PARAMS));
	REQUIRE(params != nullptr);
	double value = -1.0;
	REQUIRE(params->get_value(p, id, &value));
	return value;
}

std::string paramName(const clap_plugin* p, clap_id id) {
	const auto* params = static_cast<const clap_plugin_params*>(p->get_extension(p, CLAP_EXT_PARAMS));
	for (uint32_t i = 0; i < params->count(p); ++i) {
		clap_param_info info {};
		if (params->get_info(p, i, &info) && info.id == id) {
			return info.name;
		}
	}
	FAIL("no parameter " << id);
	return {};
}

clap_id macroParamId(size_t n) { return static_cast<clap_id>(feathers::ParamId::Macro1) + static_cast<clap_id>(0x10 * n); }

/// **HELPER 1 OF 2 — WHERE A MACRO'S VALUE AND STRUCTURE LIVE.** Its value and the name the host is shown: the host parameter. Its polarity, type and name: since
/// the macros moved (synth Macros 8 plan, S2) fields `Bipolar n` and `Type n` and output label `macro_n` of the strip's BOUND Macros 8, read from the chains
/// block of the plugin's own save (before the move: block "macros").
struct MacroStructure {
	std::array<double, kMacros> value {};
	std::array<std::string, kMacros> paramName {};
	feathers::MacroModes modes;
};

/// THE CHAINS BLOCK OF A SAVE, parsed.
feathers::rack::RackPatch chainsOf(const clap_plugin* p) {
	const std::vector<uint8_t> bytes = saveBytes(p);
	StateBytes slice = from(bytes, "FSC1");
	clap_istream in = slice.in();
	feathers::rack::RackPatch patch;
	bool present = false;
	REQUIRE(feathers::loadChainsBlock(&in, &patch, &present));
	REQUIRE(present);
	return patch;
}

/// THE BOUND MACROS 8 IN A PATCH: the device of that tag whose `bound` value is on, or null.
const feathers::rack::RackPatch::Device* boundMacrosIn(const feathers::rack::RackPatch& patch) {
	for (const auto& d : patch.device) {
		if (std::string(d.tag.data()) != "MACROS8") {
			continue;
		}
		for (const auto& v : d.values) {
			if (v.key == "bound" && ((v.kind == feathers::rack::RackPatch::Value::Kind::Number && v.number >= 0.5f)
			                         || (v.kind == feathers::rack::RackPatch::Value::Kind::Label && v.text == "On"))) {
				return &d;
			}
		}
	}
	return nullptr;
}

MacroStructure readMacroStructure(const clap_plugin* p) {
	MacroStructure out;
	for (size_t n = 0; n < kMacros; ++n) {
		out.value[n] = paramValue(p, macroParamId(n));
		out.paramName[n] = paramName(p, macroParamId(n));
	}
	const feathers::rack::RackPatch patch = chainsOf(p);
	const auto* macros = boundMacrosIn(patch);
	REQUIRE(macros != nullptr);
	for (size_t n = 0; n < kMacros; ++n) {
		const std::string k = std::to_string(n + 1);
		for (const auto& v : macros->values) {
			if (v.key == "bipolar_" + k) {
				out.modes.bipolar[n] = (v.kind == feathers::rack::RackPatch::Value::Kind::Label ? v.text == "On" : v.number >= 0.5f) ? 1 : 0;
			}
			else if (v.key == "type_" + k) {
				if (v.kind == feathers::rack::RackPatch::Value::Kind::Label) {
					static const char* const kNames[] = { "Knob", "Latch", "Momentary", "Relative" };
					for (size_t t = 0; t < 4; ++t) {
						if (v.text == kNames[t]) {
							out.modes.type[n] = static_cast<feathers::device::MacroType>(t);
						}
					}
				}
				else {
					out.modes.type[n] = static_cast<feathers::device::MacroType>(static_cast<int>(v.number));
				}
			}
		}
		for (const auto& label : macros->labels) {
			if (label.key == "macro_" + k) {
				out.modes.name[n] = label.text;
			}
		}
	}
	return out;
}

/// **HELPER 2 OF 2 — WHERE A ROUTE FROM A MACRO (OR A WEIGHT, OR THE STACK INDEX) LIVES.** The chains block of the plugin's own save, each route's source a host
/// kind and an index; a route from the bound Macros 8's output n is printed as the built-in macro n it was (`macro:n`), so the manifests written by the old binary hold.
/// A line per route, the device ends named by tag, the n-th of that tag, and the control's key (never an instance id).
std::vector<std::string> readMacroRoutes(const clap_plugin* p) {
	const feathers::rack::RackPatch patch = chainsOf(p);
	const auto* bound = boundMacrosIn(patch);
	// THE n-th OF A TAG: counted over the devices in record order.
	std::map<uint32_t, std::string> names;
	{
		std::map<std::string, size_t> counts;
		for (const auto& d : patch.device) {
			const std::string tag = d.tag.data();
			names[d.instanceId] = tag + "#" + std::to_string(counts[tag]++);
		}
	}
	const auto end = [&](const feathers::rack::PatchCoord& c, bool isSource) {
		std::ostringstream out;
		if (isSource) {
			static const char* const kKinds[] = { "macro", "weight", "device", "outer", "stack", "export", "cexport" };
			if (c.kind == static_cast<uint32_t>(feathers::rack::SourceKind::Device) && bound != nullptr && c.a == bound->instanceId
			    && c.key.rfind("macro_", 0) == 0) {
				out << "macro:" << (std::stoi(c.key.substr(6)) - 1);
				return out.str();
			}
			out << (c.kind < 7 ? kKinds[c.kind] : "kind?") << ":";
			if (c.kind == static_cast<uint32_t>(feathers::rack::SourceKind::Device)) {
				out << names[c.a] << "." << c.key;
			}
			else {
				out << c.a;
			}
		}
		else {
			static const char* const kKinds[] = { "param", "device", "internal" };
			out << (c.kind < 3 ? kKinds[c.kind] : "kind?") << ":";
			if (c.kind == static_cast<uint32_t>(feathers::rack::DestKind::Device)) {
				out << names[c.a] << "." << c.key;
			}
			else {
				out << "0x" << std::hex << c.a;
			}
		}
		return out.str();
	};
	// THE OLD RECORD'S ORDER, which the manifests hold: the strip's device routes first, then the built-in macros by index, then the other core sources (the
	// weights, the stack index). A macro is a device output now, so the lines are put back in that order — stable within a group.
	struct Line {
		int group;
		int key;
		size_t seq;
		std::string text;
	};
	std::vector<Line> ordered;
	for (const auto& r : patch.route) {
		const bool isMacro = r.source.kind == static_cast<uint32_t>(feathers::rack::SourceKind::Device) && bound != nullptr && r.source.a == bound->instanceId
		                     && r.source.key.rfind("macro_", 0) == 0;
		const bool isDevice = r.source.kind == static_cast<uint32_t>(feathers::rack::SourceKind::Device);
		const int group = isMacro ? 1 : (isDevice ? 0 : 2);
		ordered.push_back({ group, isMacro ? std::stoi(r.source.key.substr(6)) : (group == 2 ? static_cast<int>(r.source.kind) * 1000 + static_cast<int>(r.source.a) : 0), ordered.size(),
		                    "route " + end(r.source, true) + " -> " + end(r.destination, false) + " amount " + num(r.amount) + " transfer "
		                        + std::to_string(static_cast<int>(r.transfer)) });
	}
	std::stable_sort(ordered.begin(), ordered.end(), [](const Line& a, const Line& b) { return a.group != b.group ? a.group < b.group : a.key < b.key; });
	std::vector<std::string> lines;
	for (const Line& l : ordered) {
		lines.push_back(l.text);
	}
	return lines;
}

/// One engine probe: the lane device at `position`'s control `control`, read as the engine ran it.
struct Probe {
	uint32_t position = 0;
	std::string control;
};

/// EVERY FACT, as text, from a plugin that has loaded a blob and settled (and whose probes are named).
std::vector<std::string> describe(HostedPlugin& host, const std::vector<Probe>& probes) {
	const clap_plugin* p = host.plugin();
	std::vector<std::string> lines;
	const MacroStructure macros = readMacroStructure(p);
	static const char* const kTypes[] = { "Knob", "Latch", "Momentary", "Relative" };
	for (size_t n = 0; n < kMacros; ++n) {
		lines.push_back("macro " + std::to_string(n + 1) + " value " + num(macros.value[n]) + " param \"" + macros.paramName[n] + "\" type "
		                + kTypes[static_cast<size_t>(macros.modes.type[n])] + " bipolar " + std::to_string(macros.modes.bipolar[n]) + " name \""
		                + macros.modes.name[n] + "\"");
	}
	for (const std::string& r : readMacroRoutes(p)) {
		lines.push_back(r);
	}
	const auto* chain = testChainOf(p);
	for (const Probe& probe : probes) {
		double base = -1.0;
		double resolved = -1.0;
		REQUIRE(chain->engine_control(p, probe.position, probe.control.c_str(), &base, &resolved));
		lines.push_back("resolved " + std::to_string(probe.position) + " \"" + probe.control + "\" base " + num(base) + " resolved " + num(resolved));
	}
	return lines;
}

/// THE FIRST 64 LEFT SAMPLES after eight blocks of a held middle C (what the plugin makes just after a load), and of the same note 200 blocks on.
struct Renders {
	std::vector<float> first;
	std::vector<float> late;
};

Renders render(HostedPlugin& host) {
	EventList events;
	events.pushNote(CLAP_EVENT_NOTE_ON, 0, 60, 1, 1.0);
	Renders out;
	for (int b = 0; b < 8; ++b) {
		host.run(256, events);
		events.clear();
	}
	out.first.assign(host.left().begin(), host.left().begin() + 64);
	for (int b = 0; b < 200; ++b) {
		host.run(256, events);
	}
	out.late.assign(host.left().begin(), host.left().begin() + 64);
	return out;
}

[[maybe_unused]] std::string samples(const std::vector<float>& v) {
	std::string out;
	for (size_t i = 0; i < v.size(); ++i) {
		out += num(v[i]) + (i + 1 < v.size() ? " " : "");
	}
	return out;
}

/// A MANIFEST, parsed: its fact lines, the probes it names, and the two stored renders.
struct Manifest {
	std::vector<std::string> facts;
	std::vector<Probe> probes;
	std::vector<float> first;
	std::vector<float> late;
};

Manifest readManifest(const std::string& path) {
	std::ifstream in(path);
	REQUIRE_MESSAGE(in.good(), "cannot open " << path);
	Manifest m;
	std::string line;
	while (std::getline(in, line)) {
		if (line.rfind("probe ", 0) == 0) {
			std::istringstream words(line.substr(6));
			Probe probe;
			words >> probe.position;
			std::getline(words, probe.control);
			probe.control.erase(0, probe.control.find_first_not_of(' '));
			m.probes.push_back(probe);
		}
		else if (line.rfind("render ", 0) == 0 || line.rfind("renderlate ", 0) == 0) {
			std::istringstream words(line.substr(line.find(' ') + 1));
			std::vector<float>& into = line.rfind("render ", 0) == 0 ? m.first : m.late;
			float s = 0.0f;
			while (words >> s) {
				into.push_back(s);
			}
		}
		else if (!line.empty() && line.rfind("scenario ", 0) != 0) {
			m.facts.push_back(line);
		}
	}
	return m;
}

/// TWO FACT LINES AGREE when their words do: a number within 1e-5 of the other, any other word exactly.
bool sameFact(const std::string& a, const std::string& b) {
	std::istringstream wa(a);
	std::istringstream wb(b);
	std::string x;
	std::string y;
	while (true) {
		const bool gotA = static_cast<bool>(wa >> x);
		const bool gotB = static_cast<bool>(wb >> y);
		if (gotA != gotB) {
			return false;
		}
		if (!gotA) {
			return true;
		}
		char* endX = nullptr;
		char* endY = nullptr;
		const double vx = std::strtod(x.c_str(), &endX);
		const double vy = std::strtod(y.c_str(), &endY);
		const bool numX = endX != nullptr && *endX == '\0' && !x.empty() && x.rfind("0x", 0) != 0;
		const bool numY = endY != nullptr && *endY == '\0' && !y.empty() && y.rfind("0x", 0) != 0;
		if (numX && numY) {
			if (std::fabs(vx - vy) > 1e-5) {
				return false;
			}
		}
		else if (x != y) {
			return false;
		}
	}
}

} // namespace sm

} // namespace
