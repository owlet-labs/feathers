# SPDX-License-Identifier: MIT
#
# The guest demo: one plugin built twice, with the opt-in (uptake.h) and without it. It sees the CLAP headers, the opt-in headers and X11 only.
find_package(X11 REQUIRED)
find_package(Threads REQUIRED)
function(add_guest_demo target opt_in plugin_id)
	add_library(${target} MODULE plugin.cpp editor_x11.cpp)
	set_target_properties(${target} PROPERTIES PREFIX "" SUFFIX ".clap" CXX_VISIBILITY_PRESET hidden)
	target_compile_features(${target} PRIVATE cxx_std_20)
	target_compile_definitions(${target} PRIVATE GUEST_DEMO_OPT_IN=${opt_in} GUEST_DEMO_ID="${plugin_id}")
	target_include_directories(${target} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${X11_INCLUDE_DIR})
	target_include_directories(${target} SYSTEM PRIVATE ${CMAKE_SOURCE_DIR}/libs/clap/include)
	if(opt_in)
		target_include_directories(${target} PRIVATE ${CMAKE_SOURCE_DIR}/libs/feathers-device-sdk/include)
	endif()
	target_link_libraries(${target} PRIVATE ${X11_LIBRARIES} Threads::Threads)
endfunction()
add_guest_demo(guest_demo 1 "com.example.guest-demo")
add_guest_demo(guest_demo_bare 0 "com.example.guest-demo.bare")
