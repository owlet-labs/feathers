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
	ORDER 620
	DESCRIPTOR fx::murmuration::kDescriptor
	CODEC_INCLUDE device_codecs/murmuration.h
	CODEC_REG feathers::codecs::kMurmurationCodec
	CARD_INCLUDE plugin/ui/cards/murmuration.h
	CARD_REG feathers::ui::cards::kMurmurationCard
	INCLUDES fx/murmuration/murmuration_types.h
	TARGET feathers-fx
	SOURCES src/fx/murmuration/murmuration_types.cpp
		src/fx/murmuration/murmuration.cpp)

# --- MURMURATION — a granular cloud whose grains flock, and which a hit startles. ---
# ORDER 620, APPENDED AT THE END: the browser lists in this order and test_device_browser pins the prefix, so a new
# device goes after every existing one. A Time & Space device beside Delay and Featherverb: underneath it is a
# granular delay, each bird reading the buffer at its own lag, pitch and pan. The card is hand-written
# (`murmuration_card.h`): the flock with Wingspan, Altitude and Reaction as handles, and the main story's controls. The window
# (`murmuration_expanded.h`, registered in `expanded_views.cpp`) offers every control.
