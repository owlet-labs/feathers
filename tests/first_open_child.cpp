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
// A CHILD THAT OPENS ONE PLUGIN FILE THE WAY THE DEVICE DOES, behind a directory of its own, so a suite can watch what a plugin that ends the process on its first create, init or activate leaves behind.
//   first_open_child <state directory> <plugin file> <activate: 0|1>        exit 0 opened (and activated); 3 would not open; 4 would not activate

#include "hosting/clap_guest.h"
#include "hosting/hosting_prefs.h"
#include "hosting/plugin_directory.h"

#include <cstdlib>
#include <filesystem>
#include <string>

using namespace feathers::hosting;

int main(int argc, char** argv) {
	if (argc != 4) {
		return 2;
	}
	const std::filesystem::path dir = argv[1];
	setHostingEnabled(true);
	DirectoryPaths p;
	p.cacheFile = dir / "cache.txt";
	p.blocklistFile = dir / "blocklist.txt";
	p.sentinelFile = dir / "sentinel.txt";
	p.firstOpenFile = dir / "first-open.sentinel";
	p.openedFile = dir / "opened.txt";
	PluginDirectory directory(p, makeInProcessScanner());
	directory.load();
	setPluginDirectoryForTest(&directory);
	OpenResult r = openHostedPlugin(argv[2]);
	if (r.plugin == nullptr) {
		return 3;
	}
	if (std::string(argv[3]) == "1" && !r.plugin->activate(48000.0, 256)) {
		return 4;
	}
	r.plugin.reset();
	setPluginDirectoryForTest(nullptr);
	return 0;
}
