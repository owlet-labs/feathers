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
	ORDER 620
	DESCRIPTOR fx::sampler::kDescriptor
	CODEC_INCLUDE device_codecs/sampler.h
	CODEC_REG feathers::codecs::kSamplerCodec
	CARD_INCLUDE plugin/ui/cards/sampler.h
	CARD_REG feathers::ui::cards::kSamplerCard
	INCLUDES fx/sampler/sampler_types.h
	TARGET feathers-fx
	SOURCES src/fx/sampler/sampler_types.cpp
		src/fx/sampler/sampler.cpp
		src/fx/sampler/sample_file.cpp
		src/fx/sampler/sample_data.cpp
		src/fx/sampler/sample_reader.cpp
		src/fx/sampler/sample_holder.cpp)

# **SAMPLER** — one audio file played per voice at the note's pitch, added to what passes. The sample is held once by the
# bus instance and read by every voice (`AudioOps::beginSharedBlock` / `pullHandBlocks`); the patch stores a pointer to the
# file (sample_file.h). A one-shot holds its voice past the key (`AudioOps::voicePlaying`).

# **THE SAMPLER ENGINE** — the same device as the root chain's oscillator-type source, seated by the synth's Engine menu ("Sampler").
feathers_register_device(
	ORDER 621
	DESCRIPTOR fx::sampler::kEngineDescriptor
	CODEC_INCLUDE device_codecs/sampler.h
	CODEC_REG feathers::codecs::kSamplerEngineCodec
	INCLUDES fx/sampler/sampler_types.h)
