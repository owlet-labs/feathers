# Copyright © 2026 Owlet Records
#
# This file is part of Feathers.
#
# Feathers is free software: you can redistribute it and/or modify it under the
# terms of the GNU General Public License as published by the Free Software Foundation,
# either version 3 of the License, or (at your option) any later version.
#
# This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
# without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
# See the GNU General Public License for more details.

# **PLUGIN** — a third-party plugin hosted as a device, in EVERY build. (It was registered by diagnostic builds only until a plugin scan and the add menus existed.) A
# scanned plugin is added through the add menus, which name it; the generic descriptor is never offered as a row of its own (`device::unlistedInAddMenus`).
# `FEATHERS_DIAGNOSTIC` now only lets a build name the plugin file by FEATHERS_GUEST_PATH (see `envOverrideAllowed` in plugin_types.h).
feathers_register_device(
	ORDER 600
	DESCRIPTOR fx::plugin::kDescriptor
	CARD_INCLUDE plugin/ui/cards/plugin.h
	CARD_REG feathers::ui::cards::kPluginCard
	INCLUDES fx/plugin/plugin_types.h
	TARGET feathers-fx
	SOURCES src/fx/plugin/plugin.cpp src/fx/plugin/declared_device.cpp)
if(FEATHERS_DIAGNOSTIC)
	set_source_files_properties(${CMAKE_CURRENT_SOURCE_DIR}/src/fx/plugin/plugin.cpp PROPERTIES COMPILE_DEFINITIONS FEATHERS_DIAGNOSTIC)
endif()
