# Copyright © 2026 Owlet Records
#
# This file is part of Feathers.
#
# Feathers is free software: you can redistribute it and/or modify it under the terms of the GNU General Public
# License as published by the Free Software Foundation, either version 3 of the License, or (at your option) any
# later version.
#
# This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied
# warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.

feathers_register_device(
	ORDER 630
	DESCRIPTOR fx::pond::kDescriptor
	CODEC_INCLUDE device_codecs/pond.h
	CODEC_REG feathers::codecs::kPondCodec
	CARD_INCLUDE plugin/ui/cards/pond.h
	CARD_REG feathers::ui::cards::kPondCard
	INCLUDES fx/pond/pond_types.h
	TARGET feathers-fx
	SOURCES src/fx/pond/pond_types.cpp
		src/fx/pond/pond.cpp)

# --- POND — the input is a stone dropped into a pond; two floats ride the ripples. ---
# ORDER 630, APPENDED AT THE END (test_device_browser pins the prefix). A Time & Space device: a modal surface, rung by
# the input and read at two points, a resonant space like a plate's. The card is hand-written (`pond_card.h`): the pond
# with the stone and the floats as handles, and the main story's controls. The window (`pond_expanded.h`, registered in
# `expanded_views.cpp`) offers every control.
