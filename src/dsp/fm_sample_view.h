/*
 * Copyright © 2026 Owlet Records
 *
 * This file is part of Feathers.
 *
 * Feathers is free software: you can redistribute it and/or modify it under the
 * terms of the GNU General Public License as published by the Free Software Foundation,
 * either version 3 of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 * without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with this program.
 * If not, see <https://www.gnu.org/licenses/>.
 */

#pragma once

#include <cstdint>

// A SAMPLE AS THE FM VOICE SEES IT: audio it does not own, read at any fractional frame through a function the owner
// supplies. The voice is DSP and knows nothing of files, decoders or how the audio is stored; the owner (the FM Source's
// sample holder) keeps the audio alive for every render that can see the view, and stamps a build serial the voice keys on
// (an address is not an identity: a freed sample's place may hold the next one).

namespace feathers::fmx {

struct SampleView {
	/// The owner's audio, opaque here.
	const void* data = nullptr;
	/// CHANNEL `channel`'S VALUE AT FRAME `frame` (fractional, in the file's own frames), band-limited for a read that
	/// moves `step` file frames per call (the owner picks its mip and its kernel by it); 0 outside the file. AUDIO THREAD:
	/// allocates nothing.
	float (*read)(const void* data, int channel, double frame, double step) noexcept = nullptr;
	/// The file's length in frames, its rate, and its channels (1 or 2).
	double frames = 0.0;
	double rate = 48000.0;
	int channels = 1;

	[[nodiscard]] bool usable() const noexcept { return data != nullptr && read != nullptr && frames >= 1.0 && rate > 0.0; }
	friend bool operator==(const SampleView&, const SampleView&) = default;
};

} // namespace feathers::fmx
