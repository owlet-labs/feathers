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
#pragma once

#include "hosting/plugin_directory.h"

#include <chrono>
#include <filesystem>
#include <memory>
#include <string>

// **THE SHIPPED SCANNER ON LINUX: A HELPER PROCESS, ONE FILE PER RUN.** The helper (`feathers-plugin-scan`, `scan_helper_main.cpp`) opens the one plugin file it is given, reads the factory's descriptors and answers in the
// strict format of `scan_protocol.h`; this side starts it (`process_run.h`: an argument array, no shell, a minimal environment, no inherited descriptors, a group of its own), waits no longer than a timeout and
// believes only a well-formed answer. ONE FILE PER RUN, so a crash, a hang or a flood is exactly one file's fault and the timeout is per file by construction.
//
// WHERE THE HELPER IS. The plugin CARRIES ITS OWN HELPER (`scan_embed.cpp`: the helper's executable linked into the plugin as data), so a plugin copied alone is still whole. It is run from an anonymous memory file
// (nothing written anywhere); if the system will not run that, it is written once to the user's cache directory under a name made from its contents (`scan-<hash>`) and run from there; if that fails too the helper is
// UNAVAILABLE. `FEATHERS_SCAN_HELPER` names a helper file instead (a build tree, a test), and `FEATHERS_SCAN_IN_PROCESS` chooses the in-process scanner outright (a developer).
//
// WHAT A FAILURE MEANS. A signal or an exit status the helper does not use: `Crash`. Not finished within the timeout, then again within the retry timeout (a cold disk or a loaded machine is not a verdict): `Hang`.
// Plugin refused to initialise, answer malformed or too long, answer and exit status disagreeing: `Refused`. Exit 3 (not a CLAP file): `NotAPlugin`, benign. THE HELPER BEING UNAVAILABLE IS NOT A FILE'S FAULT: it
// is `Unavailable`, and only that lets the directory read the file in its own process (inside the sentinel, with the road named). A helper that started and failed is never a reason to read in-process.

namespace feathers::hosting {

struct ProcessScannerOptions {
	std::string helperPath;                  ///< a helper FILE; empty runs the embedded image
	const unsigned char* image = nullptr;    ///< the embedded helper (when no `helperPath`)
	size_t imageSize = 0;
	bool avoidMemory = false;                ///< a test's way to be a system that will not run an anonymous file: the image is written to `extractDir` first
	std::filesystem::path extractDir;        ///< where the image is written when memory will not run it (the user's cache directory)
	/// THE LONGEST ONE FILE MAY TAKE (helper start and plugin init included), and the one automatic second attempt after a hang. 15 s: a plugin that needs more to describe itself is not one to open in a host.
	std::chrono::milliseconds timeout { 15000 };
	std::chrono::milliseconds retryTimeout { 30000 };
};

/// THE HELPER SCANNER, or null when this platform has none (it is Linux's).
[[nodiscard]] std::unique_ptr<FileScanner> makeProcessScanner(ProcessScannerOptions options);

/// THE HELPER THIS BUILD CARRIES (null, 0 when it carries none: only a Linux build with the helper embeds it).
[[nodiscard]] const unsigned char* embeddedScanHelper(size_t* size);

/// THE SCANNER A PROCESS USES: the helper when this build or `FEATHERS_SCAN_HELPER` has one, else the in-process scanner (and `FEATHERS_SCAN_IN_PROCESS` chooses that outright).
[[nodiscard]] std::unique_ptr<FileScanner> makeDefaultScanner();

} // namespace feathers::hosting
