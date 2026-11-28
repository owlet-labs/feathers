#[[
	This file is part of Feathers.

	Copyright © 2026 Owlet Records

	Feathers is free software: you can redistribute it and/or modify it under the terms of the GNU
	General Public License as published by the Free Software Foundation,
	either version 3 of the License, or (at your option) any later version.

	Feathers is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
	without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU
	General Public License for more details.

	You should have received a copy of the GNU General Public License along with Feathers. If not, see
	<https://www.gnu.org/licenses/>.
]]

# THE EXAMPLE GUEST, CONDUIT: a third-party CLAP bundle (eight plugins in one file) built from source so the hosting layer
# (src/hosting) is proved against plugins that are not ours. Conduit is the Surge Synth Team's example set (C++, JUCE and
# sst-jucegui); the two this repository's tests use are its Ring Modulator and its Polymetric Delay.
#
# OFF BY DEFAULT (FEATHERS_EXAMPLE_GUEST_CONDUIT), separate from Diopser's FEATHERS_EXAMPLE_GUEST.
#
# LICENCE: the pinned JUCE is AGPLv3-or-commercial and several sst libraries are GPL-3, so the built example is AGPLv3 as a
# combined work. It is a test fixture: this option never installs it anywhere (COPY_AFTER_BUILD is off) and it is not part of
# anything Feathers ships.
#
# WHAT IT DOES, with the option on:
#   - fetches Conduit at the pinned commit with its submodules at the shas that commit records, into the build tree (_deps);
#   - configures and builds it in the build tree (example-guest/conduit-build) as a separate CMake project, Release, ONLY the
#     `conduit_clap` target: no VST3 or AU is compiled and no standalone exists. The VST3 SDK (v3.7.6) IS DOWNLOADED, by
#     Conduit's own configure, and never compiled: Conduit declares its VST3 target unconditionally and fails to configure
#     without the SDK (also with CLAP_WRAPPER_DOWNLOAD_DEPENDENCIES=OFF, measured), so avoiding the download needs a change to
#     Conduit's CMakeLists, which this option does not make. The editor patch is a later task;
#   - exposes FEATHERS_EXAMPLE_GUEST_CONDUIT_PATH (Conduit.clap) and the target `example_guest_conduit`.
#
# SYSTEM PACKAGES (Debian/Ubuntu names): the ones the dev image already has for visage (libx11-dev libxrandr-dev libxcursor-dev
# libgl1-mesa-dev libfontconfig-dev libasound2-dev) plus libfreetype-dev and libxinerama-dev (the only one found missing: JUCE's
# juce_gui_basics.h includes X11/extensions/Xinerama.h). Needs git (submodules) and network at configure time.
#
# COMPILER FLAGS, because the pinned sources predate g++-14: sst-basic-blocks uses std::clamp without <algorithm>
# (`-include algorithm`), and the clap-wrapper warnings-as-errors reach JUCE's sheenbidi (maybe-uninitialized) and
# sst-waveshapers (strict-aliasing). The two warnings are demoted and the header is forced in; no source is edited.

set(FEATHERS_EXAMPLE_GUEST_CONDUIT_REV "8b9ce3003494e7a249087c4602aa64ba3a5adf0a" CACHE STRING
	"Conduit commit the example guest is built from (surge-synthesizer/conduit)")

set(FEATHERS_EXAMPLE_GUEST_CONDUIT_PATH "" CACHE INTERNAL "")

find_package(Git QUIET)
if(NOT Git_FOUND)
	message(STATUS "Example guest (Conduit): FEATHERS_EXAMPLE_GUEST_CONDUIT is ON but git was not found; Conduit is not built")
	return()
endif()

include(FetchContent)
# Conduit is a CMake project of its own; SOURCE_SUBDIR names a directory that does not exist so MakeAvailable only fetches.
FetchContent_Declare(conduit_src
	GIT_REPOSITORY https://github.com/surge-synthesizer/conduit.git
	GIT_TAG ${FEATHERS_EXAMPLE_GUEST_CONDUIT_REV}
	GIT_SHALLOW OFF
	GIT_PROGRESS OFF
	GIT_SUBMODULES_RECURSE ON
	SOURCE_SUBDIR feathers-fetch-only)
FetchContent_MakeAvailable(conduit_src)

set(_conduit_build "${CMAKE_BINARY_DIR}/example-guest/conduit-build")
set(_conduit_clap "${_conduit_build}/Conduit.clap")
set(_conduit_flags "-include algorithm -Wno-error=maybe-uninitialized -Wno-error=strict-aliasing")
find_program(_conduit_nice nice)
set(_conduit_prefix "")
if(_conduit_nice)
	set(_conduit_prefix ${_conduit_nice} -n 10)
endif()

add_custom_command(OUTPUT "${_conduit_clap}"
	COMMAND ${_conduit_prefix} "${CMAKE_COMMAND}" -S "${conduit_src_SOURCE_DIR}" -B "${_conduit_build}" -G Ninja
		-DCMAKE_BUILD_TYPE=Release
		-DCOPY_AFTER_BUILD=OFF
		"-DCMAKE_MAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}"
		"-DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}"
		"-DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
		"-DCMAKE_CXX_FLAGS=${_conduit_flags}"
		"-DCMAKE_C_FLAGS=-Wno-error=maybe-uninitialized"
	COMMAND ${_conduit_prefix} "${CMAKE_COMMAND}" --build "${_conduit_build}" --target conduit_clap -j 4
	COMMENT "Building the example guest (Conduit, CLAP only)"
	VERBATIM)
add_custom_target(example_guest_conduit DEPENDS "${_conduit_clap}")
set(FEATHERS_EXAMPLE_GUEST_CONDUIT_PATH "${_conduit_clap}" CACHE INTERNAL "")
message(STATUS "Example guest: Conduit (${FEATHERS_EXAMPLE_GUEST_CONDUIT_REV}) -> ${_conduit_clap}")
