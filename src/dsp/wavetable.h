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

#include "dsp/basic_shapes.h"

#include <cstdint>
#include <memory>
#include <vector>

namespace feathers {

namespace wavetable_detail {
constexpr int mipLength(int m) { return m <= 1 ? 4096 : (2048 >> (m - 2)) > 64 ? (2048 >> (m - 2)) : 64; }
constexpr int mipOffset(int m) {
	int at = 0;
	for (int i = 0; i < m; ++i) {
		at += mipLength(i) + 1;
	}
	return at;
}
} // namespace wavetable_detail

// A WAVETABLE, BUILT ONCE AND THEN ONLY READ.
//
// A TableSet holds N source frames (each one cycle, kSourceLength samples) as a band-limited mip ladder per frame: the same ladder as the Basic Shapes (mip m keeps the first
// 1024 >> m harmonics), so one `shapesMipFor` serves both. Each mip is the inverse transform of the frame's spectrum cut at that many harmonics, the DC dropped. The rows are the
// length the cut needs and no more (mips 0 and 1 at 4096 points, mip 2 at 2048, then halving to a floor of 64), each with a guard sample repeating its first, in ONE contiguous allocation.
//
// IT IS BUILT OFF THE AUDIO THREAD (`build` allocates and transforms) and is immutable after: a reader needs no lock. Whoever builds it owns it (`std::shared_ptr`); a voice is given
// a raw pointer and must not outlive the owner's reference. An address is not an identity (a freed set's address is reused), so a set carries a MONOTONIC `buildSerial`, stamped at
// its build, and anything that remembers a set remembers the serial.
class TableSet {
public:
	static constexpr int kSourceLength = 2048;
	static constexpr int kMaxFrames = 256;
	static constexpr int kMips = kShapesMipCount;
	static constexpr int kMipFloor = 64;

	/// The points in mip `m`'s row (not counting the guard).
	static constexpr int mipLength(int m) { return wavetable_detail::mipLength(m); }
	/// Where mip `m` starts inside a frame (each row carries its guard).
	static constexpr int mipOffset(int m) { return wavetable_detail::mipOffset(m); }
	/// Floats per frame, guards included.
	static constexpr int kFrameStride = wavetable_detail::mipOffset(kShapesMipCount);

	/// Builds from `frameCount` (1..kMaxFrames) frames of kSourceLength floats each, back to back. Null when the count is out of range or `frames` is null.
	/// A source whose peak (after the DC is dropped) exceeds 1 is scaled down as a whole, every frame and mip by the one factor, and `scaledDown()` says so.
	[[nodiscard]] static std::shared_ptr<const TableSet> build(const float* frames, int frameCount);

	[[nodiscard]] int frames() const noexcept { return frames_; }
	[[nodiscard]] uint64_t buildSerial() const noexcept { return serial_; }
	[[nodiscard]] bool scaledDown() const noexcept { return scale_ != 1.0f; }
	/// The factor every sample was multiplied by (1 unless the source peaked above 1).
	[[nodiscard]] float scale() const noexcept { return scale_; }
	/// Frame `frame`'s mip `mip`: mipLength(mip) + 1 floats, the last repeating the first. No range check on the audio thread; callers clamp.
	[[nodiscard]] const float* row(int frame, int mip) const noexcept { return data_.data() + static_cast<size_t>(frame) * kFrameStride + mipOffset(mip); }

	TableSet(const TableSet&) = delete;
	TableSet& operator=(const TableSet&) = delete;

private:
	TableSet() = default;
	std::vector<float> data_;
	int frames_ = 0;
	uint64_t serial_ = 0;
	float scale_ = 1.0f;
};

} // namespace feathers
