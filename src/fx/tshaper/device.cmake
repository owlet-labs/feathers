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
	ORDER 215
	DESCRIPTOR fx::tshaper::kDescriptor
	CODEC_INCLUDE device_codecs/tshaper.h
	CODEC_REG feathers::codecs::kTshaperCodec
	CARD_INCLUDE plugin/ui/cards/tshaper.h
	CARD_REG feathers::ui::cards::kTshaperCard
	INCLUDES fx/tshaper/tshaper_types.h
	TARGET feathers-fx
	SOURCES src/fx/tshaper/tshaper_types.cpp
		src/fx/tshaper/tshaper.cpp)

# --- THE TRANSIENT SHAPER — attack, pump and sustain shaped by three envelope followers, one set per channel. ---
# ORDER 215, between Clipper (210) and the Smooth Shaper's neighbourhood: a Dynamics device, filed with its
# family. The card is hand-written (`tshaper_card.h`): four amount knobs and the envelope graph that draws the
# very laws the DSP runs. NO EXPANDED VIEW exists for this device — the card carries every control — so no arm
# is registered in `expanded_views.cpp` and `hasExpanded` says false, which is the device's own statement about
# its presentation (`ui::hasExpandedView` reads both halves).