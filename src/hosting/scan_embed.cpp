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
#include "hosting/process_scanner.h"

// **THE HELPER'S EXECUTABLE AS DATA** in the plugin: the build hands the path of the built helper in FEATHERS_SCAN_HELPER_IMAGE (Linux, GNU assembler's .incbin) and makes this file depend on it. A build
// without it carries no helper and scans in-process.

#if defined(FEATHERS_SCAN_HELPER_IMAGE)
__asm__(
	".section .rodata\n"
	".balign 16\n"
	".global feathers_scan_helper_begin\n"
	".hidden feathers_scan_helper_begin\n"
	"feathers_scan_helper_begin:\n"
	".incbin \"" FEATHERS_SCAN_HELPER_IMAGE "\"\n"
	".global feathers_scan_helper_end\n"
	".hidden feathers_scan_helper_end\n"
	"feathers_scan_helper_end:\n"
	".byte 0\n"
	".previous\n");
extern "C" const unsigned char feathers_scan_helper_begin[];
extern "C" const unsigned char feathers_scan_helper_end[];
#endif

namespace feathers::hosting {

const unsigned char* embeddedScanHelper(size_t* size) {
#if defined(FEATHERS_SCAN_HELPER_IMAGE)
	*size = static_cast<size_t>(feathers_scan_helper_end - feathers_scan_helper_begin);
	return feathers_scan_helper_begin;
#else
	*size = 0;
	return nullptr;
#endif
}

} // namespace feathers::hosting
