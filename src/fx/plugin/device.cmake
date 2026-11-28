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

# **A DIAGNOSTIC BUILD'S DEVICE.** Until a plugin scanner and a browser exist, the hosted Plugin is registered (in `kDevices`, so the
# plugin and the rack know the tag) only when FEATHERS_DIAGNOSTIC is ON. Its code is compiled into feathers-fx in EVERY build, so the
# tests host it directly through its own descriptor; a build that does not register it links none of it into a shipped binary.
if(FEATHERS_DIAGNOSTIC)
	feathers_register_device(
		ORDER 600
		DESCRIPTOR fx::plugin::kDescriptor
		CARD_INCLUDE plugin/ui/cards/plugin.h
		CARD_REG feathers::ui::cards::kPluginCard
		INCLUDES fx/plugin/plugin_types.h
		TARGET feathers-fx
		SOURCES src/fx/plugin/plugin.cpp)
else()
	feathers_device_unregistered_sources(TARGET feathers-fx SOURCES src/fx/plugin/plugin.cpp)
endif()

# **PLUGIN** — a third-party plugin hosted as a device (first milestone: the file named by FEATHERS_GUEST_PATH, no
# parameters). Not offered in any add menu (`device::unlistedInAddMenus`). `plugin_types.h` has the design.
