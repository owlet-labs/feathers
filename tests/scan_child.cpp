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

#include "hosting/plugin_directory.h"

#include <cstdio>
#include <filesystem>

// THE CHILD PROCESS OF THE SENTINEL CASES: scans one search directory with the in-process scanner, keeping its cache, sentinel and blocklist in the directories it is told.
// A plugin file that takes the process down (the abort probe's entry) ends this process there, leaving the sentinel behind: which is the thing under test.
//
//   scan_child <search dir> <cache dir> <config dir>

int main(int argc, char** argv) {
	if (argc < 4) {
		std::fprintf(stderr, "usage: scan_child <search dir> <cache dir> <config dir>\n");
		return 2;
	}
	namespace fs = std::filesystem;
	feathers::hosting::DirectoryPaths paths;
	paths.searchPaths = { fs::path(argv[1]) };
	paths.cacheFile = fs::path(argv[2]) / "plugin-scan.cache";
	paths.sentinelFile = fs::path(argv[2]) / "plugin-scan.sentinel";
	paths.blocklistFile = fs::path(argv[3]) / "plugin-blocklist.txt";
	feathers::hosting::PluginDirectory directory(paths, feathers::hosting::makeInProcessScanner());
	directory.load();
	directory.scan();
	std::printf("scanned: %zu plugins\n", directory.everything().size());
	return 0;
}
