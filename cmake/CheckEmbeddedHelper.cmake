# Copyright © 2026 Owlet Records
# This file is part of Feathers. Feathers is free software under the GNU General Public License, version 3 or (at your option) any later version.
#
# THE PLUGIN SCAN HELPER IS INSIDE THE PLUGIN: the built helper's bytes occur in the shipped module, once. A module that scans through a helper it does not carry would have no scan at all
# when it is copied alone (and a module that carries a different helper than the one tested is not what was tested).
#   cmake -DPLUGIN=<module> -DHELPER=<helper executable> -P CheckEmbeddedHelper.cmake
if(NOT PLUGIN OR NOT HELPER)
	message(FATAL_ERROR "usage: -DPLUGIN=<module> -DHELPER=<helper> -P CheckEmbeddedHelper.cmake")
endif()
file(READ "${HELPER}" _helper HEX)
file(READ "${PLUGIN}" _plugin HEX)
string(LENGTH "${_helper}" _helper_len)
if(_helper_len LESS 1000)
	message(FATAL_ERROR "the helper at ${HELPER} is implausibly small")
endif()
string(FIND "${_plugin}" "${_helper}" _at)
if(_at EQUAL -1)
	message(FATAL_ERROR "${PLUGIN} does not carry the built helper (${HELPER})")
endif()
math(EXPR _end "${_at} + ${_helper_len}")
string(SUBSTRING "${_plugin}" ${_end} -1 _rest)
string(FIND "${_rest}" "${_helper}" _again)
if(NOT _again EQUAL -1)
	message(FATAL_ERROR "${PLUGIN} carries the helper more than once")
endif()
message(STATUS "${PLUGIN} carries the helper exactly once")
