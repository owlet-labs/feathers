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
	ORDER 611
	DESCRIPTOR fx::fmrack::kDescriptor
	CODEC_INCLUDE device_codecs/fmrack.h
	CODEC_REG feathers::codecs::kFmrackCodec
	INCLUDES fx/fmrack/fm_rack_types.h)

# **FM RACK** — the holder of an FM engine's four slot chains. Its sources are in the `feathers-fx-sklitter` target, where the holders of inner chains are built (it needs `feathers-rack`).
# NO CARD FACTORY ENTRY: the generic card draws its two controls.
