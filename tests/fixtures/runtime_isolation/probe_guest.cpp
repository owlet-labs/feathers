/*
 * Copyright © 2026 Owlet Records
 *
 * This file is part of Feathers.
 *
 * Feathers is free software: you can redistribute it and/or modify it under the terms of the GNU
 * General Public License as published by the Free Software Foundation,
 * either version 3 of the License, or (at your option) any later version.
 *
 * Feathers is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 * without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with Feathers. If not, see
 * <https://www.gnu.org/licenses/>.
 */
// AN OUTSIDE C++ PLUGIN, linked against the SHARED libstdc++ (the way most are), that formats numbers through an ostream with a locale:
// once in `clap_entry.init` and once in a value-to-text of the kind a parameter has. It is what a plugin we host (or a host that holds
// us) looks like to the process's C++ runtime; test_runtime_isolation loads it beside a Feathers plugin and asks what it said.
#include <clap/clap.h>
#include <iomanip>
#include <locale>
#include <sstream>
#include <string>
namespace {
struct Grouping : std::numpunct<char> {
	char do_thousands_sep() const override { return ','; }
	std::string do_grouping() const override { return "\3"; }
};
std::string format(double v) {
	std::ostringstream out;
	out.imbue(std::locale(std::locale::classic(), new Grouping));
	out << static_cast<long>(v) << ' ' << std::fixed << std::setprecision(2) << v;
	return out.str();
}
std::string gInit;
const char* text(double v) {
	static thread_local std::string s;
	s = format(v);
	return s.c_str();
}
struct Probe { const char* (*text)(double); };
Probe gProbe { &text };
bool init(const char*) { gInit = format(1234567.0); return !gInit.empty(); }
void deinit() {}
const void* factory(const char* id) { return std::string(id) == "com.owletrecords.test.format" ? &gProbe : nullptr; }
} // namespace
extern "C" CLAP_EXPORT const clap_plugin_entry_t clap_entry = { CLAP_VERSION_INIT, init, deinit, factory };
