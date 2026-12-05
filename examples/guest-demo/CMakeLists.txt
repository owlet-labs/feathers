# SPDX-License-Identifier: MIT
#
# The guest demo: one plugin built twice, with the opt-in (uptake.h) and without it. It sees the CLAP headers, the opt-in headers and its windowing
# system only: X11 on Linux, Win32 on Windows, Cocoa on macOS.
if(APPLE)
	enable_language(OBJCXX)
	set(GUEST_DEMO_EDITOR editor_cocoa.mm)
elseif(WIN32)
	set(GUEST_DEMO_EDITOR editor_win32.cpp)
else()
	find_package(X11 REQUIRED)
	set(GUEST_DEMO_EDITOR editor_x11.cpp)
endif()
find_package(Threads REQUIRED)
function(add_guest_demo target opt_in plugin_id)
	add_library(${target} MODULE plugin.cpp ${GUEST_DEMO_EDITOR})
	set_target_properties(${target} PROPERTIES PREFIX "" SUFFIX ".clap" CXX_VISIBILITY_PRESET hidden
		LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/examples RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/examples)
	if(APPLE)
		# A .clap bundle (Contents/MacOS/<name> and an Info.plist), as feathers.clap is; the architectures are the project's
		# (universal2 on CI). The bundle's name is the target's.
		set_target_properties(${target} PROPERTIES BUNDLE TRUE BUNDLE_EXTENSION clap
			MACOSX_BUNDLE_INFO_PLIST ${CMAKE_CURRENT_SOURCE_DIR}/Info.plist.in
			MACOSX_BUNDLE_GUI_IDENTIFIER "${plugin_id}" MACOSX_BUNDLE_BUNDLE_NAME "${target}")
	endif()
	configure_file(${CMAKE_CURRENT_SOURCE_DIR}/NOTICE.txt ${CMAKE_BINARY_DIR}/examples/guest-demo-NOTICE.txt COPYONLY)
	target_compile_features(${target} PRIVATE cxx_std_20)
	target_compile_definitions(${target} PRIVATE GUEST_DEMO_OPT_IN=${opt_in} GUEST_DEMO_ID="${plugin_id}")
	target_include_directories(${target} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
	target_include_directories(${target} SYSTEM PRIVATE ${CMAKE_SOURCE_DIR}/libs/clap/include)
	if(opt_in)
		target_include_directories(${target} PRIVATE ${CMAKE_SOURCE_DIR}/libs/feathers-device-sdk/include)
	endif()
	if(APPLE)
		set_source_files_properties(editor_cocoa.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
		target_link_libraries(${target} PRIVATE "-framework Cocoa" "-framework CoreText" "-framework CoreGraphics")
	elseif(WIN32)
		target_link_libraries(${target} PRIVATE gdi32 user32)
	else()
		target_include_directories(${target} PRIVATE ${X11_INCLUDE_DIR})
		target_link_libraries(${target} PRIVATE ${X11_LIBRARIES})
	endif()
	target_link_libraries(${target} PRIVATE Threads::Threads)
endfunction()
add_guest_demo(guest_demo 1 "com.example.guest-demo")
add_guest_demo(guest_demo_bare 0 "com.example.guest-demo.bare")
