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

// LOADS A FEATHERS PLUGIN AND THE OUTSIDE C++ PROBE (probe_guest.cpp) INTO ONE PROCESS and asks the probe what it formats. Each order of the
// two loads runs in a child of its own, so a fault is a result of this test and not the end of it: the plugin first (what a host that
// scans us before another plugin does), and the probe first (what a host that already holds a C++ plugin does when it loads us).
//
// Linux only. Run as `test_runtime_isolation <plugin> <probe>`; exit 0 only if both orders print what a locale-aware ostream prints.
#include <clap/clap.h>
#include <dlfcn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <initializer_list>

namespace {

struct Probe {
	const char* (*text)(double);
};
using Entry = clap_plugin_entry_t;

// 1,234,567 with the probe's thousands separator, and the same grouping applied to the fraction's integer part by the locale's own rules.
constexpr const char* kExpected = "1,234,567 1,234,567.00";

int runChild(const char* first, const char* second, const char* probePath, const char* pluginPath) {
	for (const char* path : { first, second }) {
		if (dlopen(path, RTLD_NOW | RTLD_LOCAL | RTLD_NODELETE) == nullptr) {
			std::printf("cannot open %s: %s\n", path, dlerror());
			return 3;
		}
	}
	// OUR SIDE TOO: the plugin runs its own init and says what it offers, with the probe's runtime already in the process (the other direction:
	// a symbol of ours bound to theirs).
	void* plugin = dlopen(pluginPath, RTLD_NOW | RTLD_LOCAL | RTLD_NOLOAD);
	const auto* ours = plugin != nullptr ? static_cast<const Entry*>(dlsym(plugin, "clap_entry")) : nullptr;
	if (ours == nullptr || !ours->init(pluginPath)) {
		std::printf("the plugin's init did not run\n");
		return 6;
	}
	const auto* factory = static_cast<const clap_plugin_factory*>(ours->get_factory(CLAP_PLUGIN_FACTORY_ID));
	if (factory == nullptr || factory->get_plugin_count(factory) == 0) {
		std::printf("the plugin offers no plugin\n");
		return 7;
	}
	void* probe = dlopen(probePath, RTLD_NOW | RTLD_LOCAL | RTLD_NOLOAD);
	const auto* entry = probe != nullptr ? static_cast<const Entry*>(dlsym(probe, "clap_entry")) : nullptr;
	if (entry == nullptr || !entry->init("probe")) {
		std::printf("the probe's init did not run\n");
		return 4;
	}
	const auto* format = static_cast<const Probe*>(entry->get_factory("com.owletrecords.test.format"));
	const char* text = format != nullptr ? format->text(1234567.0) : nullptr;
	std::printf("the probe formats: %s\n", text != nullptr ? text : "(nothing)");
	return text != nullptr && std::strcmp(text, kExpected) == 0 ? 0 : 5;
	// (exit codes: 3 a file did not open, 4 the probe's init, 5 what it formatted, 6 and 7 the plugin's own init and factory)
}

} // namespace

int main(int argc, char** argv) {
	if (argc != 3) {
		std::fprintf(stderr, "usage: %s <plugin> <probe>\n", argv[0]);
		return 2;
	}
	int failures = 0;
	for (const bool probeFirst : { false, true }) {
		std::fflush(stdout);
		const pid_t pid = fork();
		if (pid == 0) {
			_exit(probeFirst ? runChild(argv[2], argv[1], argv[2], argv[1]) : runChild(argv[1], argv[2], argv[2], argv[1]));
		}
		int status = 0;
		waitpid(pid, &status, 0);
		const bool good = WIFEXITED(status) && WEXITSTATUS(status) == 0;
		if (WIFSIGNALED(status)) {
			std::printf("%s first: the process died with signal %d\n", probeFirst ? "the probe" : "the plugin", WTERMSIG(status));
		}
		else {
			std::printf("%s first: %s (exit %d)\n", probeFirst ? "the probe" : "the plugin", good ? "ok" : "WRONG", WEXITSTATUS(status));
		}
		failures += good ? 0 : 1;
	}
	return failures == 0 ? 0 : 1;
}
