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

// THE OLD-STATE FIXTURES' READER (macros-old-state-cases-m): the blob and manifest the OLD binary wrote (tests/fixtures/old_states/), parsed into
// the facts a case asserts by value in the new world. Standard library and doctest only.

#include "doctest.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

namespace oldstate {

struct MacroFact {
	std::string where; ///< "rack", "chain", "outer", "outer/chain0/rack"
	size_t n = 0;      ///< 0-based
	std::string name;
	bool renamed = false;
	int type = 0;
	bool bipolar = false;
};
struct ValueFact {
	std::string where;
	size_t n = 0;
	double value = 0.0;
};
struct RouteFact {
	std::string where; ///< "rack/chain1", "chain", "outer/chain0/rack/chain0"
	size_t macro = 0;  ///< 0-based macro the route came from
	std::string tag;   ///< the target device's tag
	std::string key;   ///< the target control's key
	size_t position = 0; ///< where the target stands in its chain (two devices may share a tag)
	double amount = 0.0;
	int transfer = 0;
};
struct HostFact {
	uint32_t id = 0;
	double value = 0.0;
	std::string name; ///< empty when the manifest did not record one
};

struct Fixture {
	std::vector<uint8_t> state;
	std::vector<MacroFact> macros;
	std::vector<ValueFact> values;
	std::vector<RouteFact> routes;
	std::vector<HostFact> hosts;
	std::vector<float> render; ///< 64 left samples after the first eight blocks of a loaded blob; empty when the scenario has none
	std::vector<float> renderLate; ///< 64 samples of the same held note 200 blocks on
};

inline std::vector<uint8_t> readBytes(const std::string& path) {
	std::ifstream in(path, std::ios::binary);
	REQUIRE_MESSAGE(in.good(), "cannot open " << path);
	return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
}

/// THE QUOTED NAME in `line` after the word `key`, or empty.
inline std::string quotedAfter(const std::string& line, const std::string& key) {
	const size_t at = line.find(key + " \"");
	if (at == std::string::npos) {
		return {};
	}
	const size_t from = at + key.size() + 2;
	return line.substr(from, line.find('"', from) - from);
}

inline Fixture load(const char* name) {
	const std::string base = std::string(FEATHERS_OLD_STATE_FIXTURES) + "/" + name;
	Fixture f;
	const std::vector<uint8_t> state = readBytes(base + ".state");
	f.state = state;
	const std::vector<uint8_t> text = readBytes(base + ".manifest");
	std::istringstream lines(std::string(text.begin(), text.end()));
	std::string line;
	while (std::getline(lines, line)) {
		std::istringstream in(line);
		std::string word;
		in >> word;
		if (word == "value") {
			ValueFact v;
			size_t n = 0;
			in >> v.where >> n >> v.value;
			v.n = n - 1;
			f.values.push_back(v);
		}
		else if (word == "macro") {
			MacroFact m;
			size_t n = 0;
			std::string tmp;
			in >> m.where >> n;
			m.n = n - 1;
			m.name = quotedAfter(line, "name");
			const size_t r = line.find(" renamed ");
			const size_t t = line.find(" type ");
			const size_t b = line.find(" bipolar ");
			REQUIRE((r != std::string::npos && t != std::string::npos && b != std::string::npos));
			m.renamed = std::atoi(line.c_str() + r + 9) != 0;
			m.type = std::atoi(line.c_str() + t + 6);
			m.bipolar = std::atoi(line.c_str() + b + 9) != 0;
			f.macros.push_back(m);
		}
		else if (word == "route") {
			RouteFact r;
			std::string source;
			std::string kind;
			size_t n = 0;
			std::string target;
			std::string amount;
			std::string transfer;
			std::string at;
			in >> r.where >> source >> kind >> n >> source >> target >> at >> r.position >> amount >> r.amount >> transfer >> r.transfer;
			REQUIRE(kind == "macro");
			r.macro = n - 1;
			const size_t dot = target.find('.');
			REQUIRE(dot != std::string::npos);
			r.tag = target.substr(0, dot);
			r.key = target.substr(dot + 1);
			f.routes.push_back(r);
		}
		else if (word == "host") {
			HostFact h;
			std::string v;
			in >> h.id >> v >> h.value;
			h.name = quotedAfter(line, "name");
			f.hosts.push_back(h);
		}
		else if (word == "render" || word == "renderlate") {
			std::vector<float>& into = word == "render" ? f.render : f.renderLate;
			float s = 0.0f;
			while (in >> s) {
				into.push_back(s);
			}
		}
	}
	return f;
}

/// THE SAMPLES AGREE within `bound` of the stored peak (the brief's 1e-5 x peak).
inline double peakOf(const std::vector<float>& v) {
	double peak = 0.0;
	for (const float x : v) {
		peak = std::max(peak, std::fabs(static_cast<double>(x)));
	}
	return peak;
}

} // namespace oldstate
