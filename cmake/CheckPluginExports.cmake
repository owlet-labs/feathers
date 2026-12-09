# Copyright © 2026 Owlet Records
#
# This file is part of Feathers.
#
# Asserts that a built plugin module exports NOTHING but its entry symbols, and no GNU_UNIQUE symbol at all.
#
# Not a test of behaviour but of the artefact, like CheckRuntimeDeps.cmake. A plugin links libstdc++ statically, and the
# static copy's definitions are exported unless something says otherwise; the dynamic linker binds a STB_GNU_UNIQUE symbol
# across the whole process whatever RTLD_LOCAL says, so an outside C++ plugin that uses the shared libstdc++ had its locale
# ids bound to ours and crashed on its first `ostream << long` (cmake/plugin-exports.map has the whole story). The cure is
# the version script; this is what goes red when a link line stops carrying it.
#
# Run as `cmake -DPLUGIN=<path> -DALLOWED=<name|name> -P CheckPluginExports.cmake`. Linux only (GNU ld, ELF).

cmake_policy(VERSION 3.20)

if(NOT DEFINED PLUGIN OR NOT DEFINED ALLOWED)
	message(FATAL_ERROR "PLUGIN and ALLOWED must be set")
endif()

# `|` separates the names: a semicolon does not survive a test command's arguments.
string(REPLACE "|" ";" ALLOWED "${ALLOWED}")

find_program(READELF_EXE NAMES readelf llvm-readelf)
if(NOT READELF_EXE)
	message(STATUS "readelf not found — skipping the export check")
	return()
endif()

execute_process(COMMAND ${READELF_EXE} -W --dyn-syms ${PLUGIN} OUTPUT_VARIABLE SYMS RESULT_VARIABLE STATUS)
if(NOT STATUS EQUAL 0)
	message(FATAL_ERROR "readelf failed on ${PLUGIN}")
endif()
string(REPLACE "\n" ";" LINES "${SYMS}")

set(DEFINED_COUNT 0)
set(UNEXPECTED "")
set(UNIQUE_NAMES "")
foreach(LINE IN LISTS LINES)
	# "   477: 00000000012d3c51     1 OBJECT  UNIQUE DEFAULT   16 name"; an undefined symbol has UND where 16 is.
	if(NOT LINE MATCHES "^ *[0-9]+: +[0-9a-f]+ +[0-9]+ +[A-Z]+ +([A-Z]+) +[A-Z]+ +([0-9]+|ABS|COM) +([^ ]+)")
		continue()
	endif()
	set(BINDING "${CMAKE_MATCH_1}")
	set(SECTION "${CMAKE_MATCH_2}")
	set(NAME "${CMAKE_MATCH_3}")
	if(SECTION STREQUAL "UND" OR NAME STREQUAL "")
		continue()
	endif()
	string(REGEX REPLACE "@.*$" "" NAME "${NAME}")
	math(EXPR DEFINED_COUNT "${DEFINED_COUNT} + 1")
	if(BINDING STREQUAL "UNIQUE")
		list(APPEND UNIQUE_NAMES "${NAME}")
	endif()
	if(NOT NAME IN_LIST ALLOWED)
		list(APPEND UNEXPECTED "${NAME}")
	endif()
endforeach()

# An empty parse would pass for the wrong reason: the entry symbol is always there.
foreach(NAME IN LISTS ALLOWED)
	execute_process(COMMAND ${READELF_EXE} -W --dyn-syms ${PLUGIN} OUTPUT_VARIABLE AGAIN)
	if(NOT AGAIN MATCHES " ${NAME}(@|\n)")
		message(FATAL_ERROR "${PLUGIN} does not export ${NAME}: a host cannot load it")
	endif()
endforeach()

list(LENGTH UNIQUE_NAMES UNIQUE_COUNT)
list(LENGTH UNEXPECTED UNEXPECTED_COUNT)
if(UNIQUE_COUNT GREATER 0 OR UNEXPECTED_COUNT GREATER 0)
	list(SUBLIST UNEXPECTED 0 12 SHOWN)
	message(FATAL_ERROR "${PLUGIN} exports ${UNEXPECTED_COUNT} symbols beyond ${ALLOWED} (${UNIQUE_COUNT} of them GNU_UNIQUE), e.g.:\n  ${SHOWN}\n"
		"A static libstdc++ whose definitions leave the plugin binds an outside C++ plugin's locale ids to ours (cmake/plugin-exports.map).")
endif()
message(STATUS "${PLUGIN}: ${DEFINED_COUNT} exported symbol(s), all of ${ALLOWED}, none GNU_UNIQUE")
