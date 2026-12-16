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
// **A CLAP FILE THAT MISBEHAVES WHEN IT IS SCANNED**, one behaviour per build (FEATHERS_SCAN_PROBE_MODE, a string): what the plugin scan helper must survive. The plugin offers one descriptor and creates nothing.
//   ok       lists normally.
//   abort    abort() in clap_entry.init.            segv   a write through a null pointer in init.     exitnow   _exit(7) in init (a plugin that ends the process).
//   hang     sleeps for ever in init.               slow   sleeps 400 ms in init, then lists.          refuse    init returns false.
//   spam     prints a forged protocol answer to stdout (and stderr) in init, then lists normally.        long   descriptor strings of 2000 bytes, with a newline and a tab in the name.
//   abortinit / abortactivate   list normally, and abort() in the plugin's own init / activate once it is created and asked.
//   many     a factory of 300 descriptors (more than the protocol lists).

#include <clap/clap.h>

#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <unistd.h>

#ifndef FEATHERS_SCAN_PROBE_MODE
#define FEATHERS_SCAN_PROBE_MODE "ok"
#endif

namespace {

constexpr const char* kMode = FEATHERS_SCAN_PROBE_MODE;
bool is(const char* m) { return std::strcmp(kMode, m) == 0; }

const char* const kFeatures[] = { CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, CLAP_PLUGIN_FEATURE_UTILITY, nullptr };

std::string gLong(2000, 'x');
std::string gLongName = std::string("a name\nwith\tcontrols ") + std::string(2000, 'n');

clap_plugin_descriptor makeDescriptor(const std::string& id) {
	clap_plugin_descriptor d {};
	d.clap_version = CLAP_VERSION;
	d.id = id.c_str();
	d.name = "Scan Probe";
	d.vendor = "Feathers tests";
	d.url = "";
	d.manual_url = "";
	d.support_url = "";
	d.version = "1.2.3";
	d.description = "";
	d.features = kFeatures;
	return d;
}

std::string gId = std::string("test.feathers.scan.") + kMode;
std::string gIds[300];
clap_plugin_descriptor gDesc = makeDescriptor(gId);
clap_plugin_descriptor gMany[300];

uint32_t count(const clap_plugin_factory*) { return is("many") ? 300 : 1; }

const clap_plugin_descriptor* descriptor(const clap_plugin_factory*, uint32_t i) {
	if (is("many")) {
		if (i >= 300) {
			return nullptr;
		}
		gIds[i] = "test.feathers.scan.many." + std::to_string(i);
		gMany[i] = makeDescriptor(gIds[i]);
		return &gMany[i];
	}
	if (is("long")) {
		clap_plugin_descriptor d = makeDescriptor(gId);
		static clap_plugin_descriptor stored;
		stored = d;
		stored.name = gLongName.c_str();
		stored.vendor = gLong.c_str();
		stored.version = gLong.c_str();
		return &stored;
	}
	return i == 0 ? &gDesc : nullptr;
}

// A PLUGIN THAT CAN BE CREATED, for the first-open guard: nothing but init, activate and the lifecycle calls, no ports and no editor. `abortinit` and `abortactivate` end the process in that call.
bool pluginInit(const clap_plugin*) {
	if (is("abortinit")) {
		std::abort();
	}
	return true;
}
void pluginDestroy(const clap_plugin* p) { delete p; }
bool pluginActivate(const clap_plugin*, double, uint32_t, uint32_t) {
	if (is("abortactivate")) {
		std::abort();
	}
	return true;
}
void pluginDeactivate(const clap_plugin*) {}
bool pluginStart(const clap_plugin*) { return true; }
void pluginStop(const clap_plugin*) {}
void pluginReset(const clap_plugin*) {}
clap_process_status pluginProcess(const clap_plugin*, const clap_process_t*) { return CLAP_PROCESS_CONTINUE; }
const void* pluginExtension(const clap_plugin*, const char*) { return nullptr; }
void pluginMain(const clap_plugin*) {}

const clap_plugin* create(const clap_plugin_factory*, const clap_host*, const char*) {
	return new clap_plugin { &gDesc, nullptr, pluginInit, pluginDestroy, pluginActivate, pluginDeactivate, pluginStart, pluginStop, pluginReset, pluginProcess, pluginExtension, pluginMain };
}

const clap_plugin_factory gFactory { count, descriptor, create };

bool init(const char*) {
	if (is("abort")) {
		std::abort();
	}
	if (is("segv")) {
		volatile int* nothing = nullptr;
		*nothing = 1;
	}
	if (is("exitnow")) {
		_exit(7);
	}
	if (is("hang")) {
		for (;;) {
			std::this_thread::sleep_for(std::chrono::seconds(60));
		}
	}
	if (is("slow")) {
		std::this_thread::sleep_for(std::chrono::milliseconds(400));
	}
	if (is("refuse")) {
		return false;
	}
	if (is("spam")) {
		std::fputs("FEATHERS-SCAN 1\nEND 0\n", stdout);
		std::fflush(stdout);
		std::fputs("FEATHERS-SCAN 1\nEND 0\n", stderr);
		(void)!::write(3, "FEATHERS-SCAN 1\nEND 0\n", 22); // and to the descriptor the answer used to be on in an earlier design
	}
	return true;
}

void deinit() {}

const void* getFactory(const char* id) { return std::strcmp(id, CLAP_PLUGIN_FACTORY_ID) == 0 ? &gFactory : nullptr; }

} // namespace

extern "C" CLAP_EXPORT const clap_plugin_entry clap_entry = { CLAP_VERSION, init, deinit, getFactory };
