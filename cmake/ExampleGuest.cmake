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

# THE EXAMPLE GUEST: a third-party CLAP plugin built from source, so the hosting layer (src/hosting) is proved against
# a plugin that is not ours. It is Diopser, a phase-rotator (all-pass filter bank) from the nih-plug repository
# (plugins/diopser, GPL-3.0-or-later; nih-plug's own code is ISC), written in Rust.
#
# OFF BY DEFAULT (FEATHERS_EXAMPLE_GUEST). With the option off, or on without a Rust toolchain, the configure is
# unchanged apart from one STATUS line and no target exists; tests that need the plugin skip with a message.
#
# WHAT IT DOES, with the option on and cargo found:
#   - fetches nih-plug at the pinned commit into the build tree (_deps), read-only, over git;
#   - builds Diopser as a .clap with nih-plug's own bundler (`cargo xtask bundle diopser --release`), the cargo
#     target directory in the build tree, never in the source tree. Cargo's registry cache (crates.io and the git
#     dependencies nih-plug's Cargo.lock names) lives in CARGO_HOME, outside the tree;
#   - exposes FEATHERS_EXAMPLE_GUEST_DIOPSER_PATH (the .clap) and the target `example_guest_diopser`.
#
# THE TOOLCHAIN IS A NIGHTLY, pinned by date: Diopser uses std::simd (portable_simd), which stable does not offer, and
# its non-SIMD build was removed upstream. The pin is FEATHERS_EXAMPLE_GUEST_RUST_TOOLCHAIN; install it with
#   rustup toolchain install <that name> --profile minimal
# Where cargo is found: PATH, then $CARGO_HOME/bin, then ~/.local/cargo/bin, then ~/.cargo/bin. A toolchain installed
# with a non-default RUSTUP_HOME needs that variable set in the environment that runs cmake and the build.

set(FEATHERS_EXAMPLE_GUEST_NIH_PLUG_REV "de421011f41a6d10fc8c7a6084e4f4dee0143683" CACHE STRING
	"nih-plug commit the example guest is built from (robbert-vdh/nih-plug, master of 2026-09-03)")
set(FEATHERS_EXAMPLE_GUEST_RUST_TOOLCHAIN "nightly-2026-11-01" CACHE STRING
	"rustup toolchain the example guest is built with (a nightly: Diopser needs portable_simd)")

set(FEATHERS_EXAMPLE_GUEST_DIOPSER_PATH "" CACHE INTERNAL "")

find_program(FEATHERS_CARGO cargo
	HINTS "$ENV{CARGO_HOME}/bin" "$ENV{HOME}/.local/cargo/bin" "$ENV{HOME}/.cargo/bin")
if(NOT FEATHERS_CARGO)
	message(STATUS "Example guest: FEATHERS_EXAMPLE_GUEST is ON but cargo was not found; the Diopser example is not built")
	return()
endif()

include(FetchContent)
# nih-plug has no CMakeLists.txt; SOURCE_SUBDIR names a directory that does not exist so MakeAvailable only fetches.
FetchContent_Declare(nih_plug
	GIT_REPOSITORY https://github.com/robbert-vdh/nih-plug.git
	GIT_TAG ${FEATHERS_EXAMPLE_GUEST_NIH_PLUG_REV}
	GIT_SHALLOW OFF
	GIT_PROGRESS OFF
	SOURCE_SUBDIR feathers-fetch-only)
FetchContent_MakeAvailable(nih_plug)

set(_guest_target_dir "${CMAKE_BINARY_DIR}/example-guest/cargo-target")
# nih-plug's bundler names the bundle after the plugin's `name` in its bundler.toml (Diopser.clap).
set(_guest_clap "${_guest_target_dir}/bundled/Diopser.clap")
set(_guest_toolchain_env "RUSTUP_TOOLCHAIN=${FEATHERS_EXAMPLE_GUEST_RUST_TOOLCHAIN}" "CARGO_TARGET_DIR=${_guest_target_dir}")
# rustc links through `cc`. A host with only a versioned compiler (gcc-14) has none on PATH, so name the one cmake uses;
# rust's linker variable is per target triple, and only x86-64 Linux needs this here.
find_program(_guest_cc cc)
if(NOT _guest_cc AND CMAKE_C_COMPILER AND CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR STREQUAL "x86_64")
	list(APPEND _guest_toolchain_env "CARGO_TARGET_X86_64_UNKNOWN_LINUX_GNU_LINKER=${CMAKE_C_COMPILER}")
endif()
find_program(_guest_nice nice)
set(_guest_prefix "")
if(_guest_nice)
	set(_guest_prefix ${_guest_nice} -n 10)
endif()

add_custom_command(OUTPUT "${_guest_clap}"
	COMMAND ${CMAKE_COMMAND} -E env ${_guest_toolchain_env} ${_guest_prefix}
		"${FEATHERS_CARGO}" run --locked --release --package xtask --
		bundle diopser --release --locked --jobs 4
	WORKING_DIRECTORY "${nih_plug_SOURCE_DIR}"
	COMMENT "Building the example guest (Diopser, ${FEATHERS_EXAMPLE_GUEST_RUST_TOOLCHAIN})"
	VERBATIM)
add_custom_target(example_guest_diopser DEPENDS "${_guest_clap}")
set(FEATHERS_EXAMPLE_GUEST_DIOPSER_PATH "${_guest_clap}" CACHE INTERNAL "")
message(STATUS "Example guest: Diopser (nih-plug ${FEATHERS_EXAMPLE_GUEST_NIH_PLUG_REV}) -> ${_guest_clap}")
