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
	ORDER 650
	DESCRIPTOR fx::candle::kDescriptor
	CODEC_INCLUDE device_codecs/candle.h
	CODEC_REG feathers::codecs::kCandleCodec
	CARD_INCLUDE plugin/ui/cards/candle.h
	CARD_REG feathers::ui::cards::kCandleCard
	INCLUDES fx/candle/candle_types.h
	TARGET feathers-fx
	SOURCES src/fx/candle/candle_types.cpp
		src/fx/candle/candle.cpp)

# --- CANDLE — the sound's spectrum is a candle's wax, and it melts. ---
# ORDER 650, APPENDED AT THE END (test_device_browser pins the prefix). A Pitch device: a spectral freeze whose wax runs
# down in pitch (Freeze, Melt), and a tape stop (Stop). The card is hand-written (`candle_card.h`): the candle with the
# flame (Heat) and the pool (Pool) as handles, and the main story's controls. The window (`candle_expanded.h`, registered in `expanded_views.cpp`) offers every control.
