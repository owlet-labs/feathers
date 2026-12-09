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

feathers_register_device(
	ORDER 612
	DESCRIPTOR fx::wavetable::kDescriptor
	CODEC_INCLUDE device_codecs/wavetable.h
	CODEC_REG feathers::codecs::kWavetableCodec
	CARD_INCLUDE plugin/ui/cards/wavetable.h
	CARD_REG feathers::ui::cards::kWavetableCard
	INCLUDES fx/wavetable/wavetable_types.h
	TARGET feathers-fx
	SOURCES src/fx/wavetable/wavetable_types.cpp
		src/fx/wavetable/wavetable.cpp
		src/fx/wavetable/wavetable_user.cpp)

# **WAVETABLE** — one FM slot's sound-maker reading one of sixteen built-in tables (64 frames each), with a Position along the frames: the Oscillator's sibling, native to a lane in the same way.
# ITS CARD is the Oscillator's over its own controls: the table's frame as the picture (and Position's control), Level and Position, the pitch boxes, two warp slots.
