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
	ORDER 640
	DESCRIPTOR fx::marble::kDescriptor
	CODEC_INCLUDE device_codecs/marble.h
	CODEC_REG feathers::codecs::kMarbleCodec
	CARD_INCLUDE plugin/ui/cards/marble.h
	CARD_REG feathers::ui::cards::kMarbleCard
	INCLUDES fx/marble/marble_types.h
	TARGET feathers-fx
	SOURCES src/fx/marble/marble_types.cpp
		src/fx/marble/marble.cpp)

# --- MARBLE RUN — every hit drops a marble made of itself down a zigzag of ramps. ---
# ORDER 640, APPENDED AT THE END (test_device_browser pins the prefix). A Time & Space device: a bouncing-ball stutter,
# each landing a replay of the slice the marble carries, its echoes timed by a closed-form bounce train and panned by
# where the marble is on the track. The card is hand-written (`marble_card.h`): the track with the fall and the tilt as
# handles, Bounce a fader beside it, and the main story's controls. The window (`marble_expanded.h`, registered in
# `expanded_views.cpp`) offers every control.
