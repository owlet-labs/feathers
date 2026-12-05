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
 */

// THE LEVEL 1 GUIDE'S CODE IS CODE: every fenced block in docs/sdk/opt-in-level-1.md is a verbatim copy of the lines between the [snippet:begin NAME] and
// [snippet:end NAME] markers of a file the repository builds (the C++ one is compiled into this binary and called below; the Rust one is built by `cargo test`
// in the crate), and these cases fail if the guide and a source drift apart, if a block has no source, or if a source has no block.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "guest/param_mod_display.h"
#include "guest/param_mod_display_draw.h"

#include <cmath>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

// What the snippet file defines (the same layout as its own Ring).
struct Ring {
	float from;
	float to;
};
struct clap_host;
const optin_host_param_mod_display* findHostDisplay(const clap_host* host);
bool readRing(const optin_host_param_mod_display* ext, uint32_t paramId, float baseNorm, float* glow, Ring* ring);
optin_param_mod_display_colors hostColours(const optin_host_param_mod_display* ext);
bool pressOnControl(const optin_host_param_mod_display* ext, uint32_t paramId);
bool dragOnControl(const optin_host_param_mod_display* ext, uint32_t paramId, uint32_t phase, double travel);
void controlDrawnFromBase(const optin_host_param_mod_display* ext, uint32_t paramId);

namespace {

std::string slurp(const std::string& path) {
	std::ifstream in(path, std::ios::binary);
	REQUIRE_MESSAGE(in.good(), path);
	std::stringstream s;
	s << in.rdbuf();
	return s.str();
}

std::vector<std::string> linesOf(const std::string& text) {
	std::vector<std::string> out;
	std::stringstream s(text);
	std::string line;
	while (std::getline(s, line)) {
		if (!line.empty() && line.back() == '\r') {
			line.pop_back();
		}
		out.push_back(line);
	}
	return out;
}

/// The text between [snippet:begin NAME] and [snippet:end NAME] lines, by name; two of one name, or an unclosed one, fail.
std::map<std::string, std::string> sourceSnippets(const std::string& path) {
	std::map<std::string, std::string> out;
	std::string open;
	std::string body;
	for (const std::string& line : linesOf(slurp(path))) {
		// A MARKER IS A LINE OF ITS OWN, `// [snippet:begin NAME]`; the same words inside a sentence of a file's header are not one.
		const bool marker = line.rfind("// [snippet:", 0) == 0 && line.back() == ']' && line.find("...") == std::string::npos;
		const size_t b = marker ? line.find("[snippet:begin ") : std::string::npos;
		const size_t e = marker ? line.find("[snippet:end ") : std::string::npos;
		if (b != std::string::npos) {
			REQUIRE_MESSAGE(open.empty(), path << ": a snippet opened inside " << open);
			open = line.substr(b + 15, line.find(']', b) - (b + 15));
			body.clear();
		}
		else if (e != std::string::npos) {
			const std::string name = line.substr(e + 13, line.find(']', e) - (e + 13));
			REQUIRE_MESSAGE(name == open, path << ": " << name << " closes " << open);
			REQUIRE_MESSAGE(out.count(name) == 0, path << ": two snippets named " << name);
			out[name] = body.empty() ? body : body.substr(0, body.size() - 1);
			open.clear();
		}
		else if (!open.empty()) {
			body += line + "\n";
		}
	}
	REQUIRE_MESSAGE(open.empty(), path << ": snippet " << open << " never closed");
	return out;
}

struct Fenced {
	std::string marker; // empty: no marker before the block
	std::string text;
};

/// Every fenced block of the guide, with the <!-- snippet: NAME --> line directly before it.
std::vector<Fenced> guideBlocks(const std::string& path) {
	std::vector<Fenced> out;
	std::string marker;
	bool inside = false;
	std::string body;
	std::string pending;
	for (const std::string& line : linesOf(slurp(path))) {
		if (!inside && line.rfind("<!-- snippet: ", 0) == 0) {
			pending = line.substr(14, line.find(' ', 14) - 14);
		}
		else if (line.rfind("```", 0) == 0) {
			if (!inside) {
				inside = true;
				body.clear();
				marker = pending;
				pending.clear();
			}
			else {
				inside = false;
				out.push_back({ marker, body.empty() ? body : body.substr(0, body.size() - 1) });
			}
		}
		else if (inside) {
			body += line + "\n";
		}
		else if (!line.empty()) {
			pending.clear(); // a marker belongs to the fence that follows it directly
		}
	}
	REQUIRE(!inside);
	return out;
}

const std::string kRoot = FEATHERS_REPO_ROOT;
const std::string kGuide = kRoot + "/docs/sdk/opt-in-level-1.md";
const std::string kCpp = kRoot + "/libs/feathers-device-sdk/example/optin_level1_uptake.cpp";
const std::string kRust = kRoot + "/libs/feathers-device-sdk/rust/optin-guest/examples/uptake.rs";

} // namespace

TEST_CASE("opt-in guide: every fenced block is a verbatim excerpt of a built source, and every source snippet is in the guide") {
	std::map<std::string, std::string> sources = sourceSnippets(kCpp);
	for (const auto& [name, text] : sourceSnippets(kRust)) {
		REQUIRE_MESSAGE(sources.count(name) == 0, name << " is in both sources");
		sources[name] = text;
	}
	REQUIRE(sources.size() >= 6);
	std::map<std::string, int> used;
	for (const Fenced& block : guideBlocks(kGuide)) {
		CAPTURE(block.marker);
		REQUIRE_MESSAGE(!block.marker.empty(), "a fenced block with no <!-- snippet: NAME --> before it:\n" << block.text);
		REQUIRE_MESSAGE(sources.count(block.marker) == 1, "no source snippet named " << block.marker);
		CHECK(block.text == sources[block.marker]);
		++used[block.marker];
	}
	for (const auto& [name, text] : sources) {
		CAPTURE(name);
		CHECK(used[name] == 1);
	}
}

// ---- THE C++ BLOCKS, CALLED --------------------------------------------------------------------------------------------------------------------

namespace {

struct FakeHost {
	optin_host_param_mod_display table {};
	optin_param_mod_display record {};
	std::vector<std::string> calls;

	static FakeHost*& self() {
		static FakeHost* current = nullptr;
		return current;
	}
	FakeHost() {
		self() = this;
		table.size = sizeof(table);
		table.ctx = this;
		table.generation = [](void*) -> uint64_t { return 7; };
		table.get = [](void* ctx, uint32_t id, optin_param_mod_display* out) {
			auto* h = static_cast<FakeHost*>(ctx);
			h->calls.push_back("get " + std::to_string(id));
			*out = h->record;
			out->size = sizeof(*out);
			return true;
		};
		table.get_many = [](void*, const uint32_t*, uint32_t, optin_param_mod_display*) { return false; };
		table.get_colors = [](void*, optin_param_mod_display_colors* out) {
			out->mapped = { 1, 2, 3, 0 };
			out->modulated = { 4, 5, 6, 0 };
			out->armed = { 7, 8, 9, 0 };
			return true;
		};
		table.assign_click = [](void* ctx, uint32_t id) {
			static_cast<FakeHost*>(ctx)->calls.push_back("click " + std::to_string(id));
			return true;
		};
		table.assign_drag = [](void* ctx, uint32_t id, uint32_t phase, double travel) {
			static_cast<FakeHost*>(ctx)->calls.push_back("drag " + std::to_string(id) + " " + std::to_string(phase) + " " + std::to_string(travel));
			return phase == OPTIN_PMD_DRAG_BEGIN;
		};
		table.draws_from_base = [](void* ctx, uint32_t id) { static_cast<FakeHost*>(ctx)->calls.push_back("base " + std::to_string(id)); };
	}
};

/// A host as CLAP lays its first fields out, answering the v1 id with a table.
struct FakeClapHost {
	uint32_t clap_version[3] { 1, 2, 10 };
	void* host_data = nullptr;
	const char* name = "fake";
	const char* vendor = "fake";
	const char* url = "";
	const char* version = "1";
	const void* (*get_extension)(const clap_host*, const char*) = nullptr;
	const optin_host_param_mod_display* offers = nullptr;
};

} // namespace

TEST_CASE("opt-in guide: findHostDisplay finds the v1 table, and nothing when there is no host or no extension") {
	FakeHost fake;
	FakeClapHost host;
	host.offers = &fake.table;
	host.get_extension = [](const clap_host* h, const char* id) -> const void* {
		const auto* self = reinterpret_cast<const FakeClapHost*>(h);
		return std::strcmp(id, OPTIN_EXT_PARAM_MOD_DISPLAY) == 0 ? self->offers : nullptr;
	};
	CHECK(findHostDisplay(reinterpret_cast<const clap_host*>(&host)) == &fake.table);
	host.offers = nullptr;
	CHECK(findHostDisplay(reinterpret_cast<const clap_host*>(&host)) == nullptr);
	CHECK(findHostDisplay(nullptr) == nullptr);
}

TEST_CASE("opt-in guide: readRing gives the glow and the reach ring as the sweep's angles, and nothing without a reach") {
	FakeHost fake;
	fake.record.flags = OPTIN_PARAM_MOD_DISPLAY_MODULATED | OPTIN_PARAM_MOD_DISPLAY_ASSIGNING | OPTIN_PARAM_MOD_DISPLAY_ASSIGNABLE;
	fake.record.reach_lo_norm = -0.2;
	fake.record.reach_hi_norm = 0.3;
	float glow = -1.0f;
	Ring ring {};
	REQUIRE(readRing(&fake.table, 42, 0.5f, &glow, &ring));
	CHECK(glow == 1.0f);
	// THE SWEEP RESTATED: 270 degrees, normalised 0 at -5 pi / 4 and 1 at pi / 4, so v is at pi (1.5 v - 1.25).
	const double pi = 3.14159265358979323846;
	CHECK(std::abs(static_cast<double>(ring.from) - pi * (1.5 * 0.3 - 1.25)) < 1.0e-5);
	CHECK(std::abs(static_cast<double>(ring.to) - pi * (1.5 * 0.8 - 1.25)) < 1.0e-5);
	// A parameter the host does not modulate: no ring, and the glow follows the flags alone.
	fake.record = {};
	fake.record.flags = OPTIN_PARAM_MOD_DISPLAY_ASSIGNING | OPTIN_PARAM_MOD_DISPLAY_MAPPED;
	CHECK(!readRing(&fake.table, 42, 0.5f, &glow, &ring));
	CHECK(std::abs(glow - 0.34f) < 1.0e-6f);
	// And with no host at all: quiet.
	CHECK(!readRing(nullptr, 42, 0.5f, &glow, &ring));
	CHECK(glow == 0.0f);
}

TEST_CASE("opt-in guide: hostColours is the host's, or the SDK's own when there is no host") {
	FakeHost fake;
	const optin_param_mod_display_colors host = hostColours(&fake.table);
	CHECK(host.mapped.red == 1);
	CHECK(host.modulated.green == 5);
	CHECK(host.armed.blue == 9);
	const optin_param_mod_display_colors own = hostColours(nullptr);
	CHECK(own.mapped.red == ((OPTIN_PMD_FALLBACK_MAPPED_RGB >> 16) & 0xFFu));
	CHECK(own.armed.blue == (OPTIN_PMD_FALLBACK_ARMED_RGB & 0xFFu));
}

TEST_CASE("opt-in guide: the hand's calls reach the host in the order the guide gives") {
	FakeHost fake;
	CHECK(pressOnControl(&fake.table, 9));
	CHECK(dragOnControl(&fake.table, 9, OPTIN_PMD_DRAG_BEGIN, 0.0));
	CHECK(!dragOnControl(&fake.table, 9, OPTIN_PMD_DRAG_MOVE, 0.25));
	CHECK(!dragOnControl(&fake.table, 9, OPTIN_PMD_DRAG_END, 0.25));
	controlDrawnFromBase(&fake.table, 9);
	REQUIRE(fake.calls.size() == 5);
	CHECK(fake.calls[0] == "click 9");
	CHECK(fake.calls[1] == "drag 9 0 " + std::to_string(0.0));
	CHECK(fake.calls[2] == "drag 9 1 " + std::to_string(0.25));
	CHECK(fake.calls[3] == "drag 9 2 " + std::to_string(0.25));
	CHECK(fake.calls[4] == "base 9");
	// No extension: nothing happens, and a press is the plugin's own.
	CHECK(!pressOnControl(nullptr, 9));
	CHECK(!dragOnControl(nullptr, 9, OPTIN_PMD_DRAG_BEGIN, 0.0));
}
