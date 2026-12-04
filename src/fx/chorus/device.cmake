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
	ORDER 423
	DESCRIPTOR fx::chorus::kDescriptor
	CODEC_INCLUDE device_codecs/chorus.h
	CODEC_REG feathers::codecs::kChorusCodec
	CARD_INCLUDE plugin/ui/cards/chorus.h
	CARD_REG feathers::ui::cards::kChorusCard
	INCLUDES fx/chorus/chorus_types.h
	TARGET feathers-fx
	SOURCES src/fx/chorus/chorus_types.cpp
		src/fx/chorus/chorus.cpp)

# CHORUS: Chorus, Ensemble and Wide in one device, with a per-ear sweep, feedback, a wet tone and a mono-safe trade of the wet's centre for the dry's.
# Its phase is derived from the song position or the seed, so nothing is stored but the controls. APPENDED.
