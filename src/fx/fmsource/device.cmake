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
	ORDER 610
	DESCRIPTOR fx::fmsource::kDescriptor
	CODEC_INCLUDE device_codecs/fmsource.h
	CODEC_REG feathers::codecs::kFmsourceCodec
	CARD_INCLUDE plugin/ui/cards/fmsource.h
	CARD_REG feathers::ui::cards::kFmSourceCard
	INCLUDES fx/fmsource/fm_source_types.h
	TARGET feathers-fx
	SOURCES src/fx/fmsource/fm_source_types.cpp
		src/fx/fmsource/fm_source.cpp
		src/fx/wavetable/wavetable_user.cpp)

# **FM SOURCE** — one FM slot's oscillator (Basic Shapes, Noise or Sub) as a device, added to what passes: the first device of an FM slot's chain.
# ITS CARD: the wave as a picture with four handles, four pitch value boxes, Level and Phase (plugin/ui/fm_source_card.*).