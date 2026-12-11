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

/// WHICH PERCENTILE OF THE FRAMES' (RMS x 0.9 / peak) IS THE TABLE'S LEVELLING TARGET (`TableSet::frameGain`): the loudness a frame reaches when it is brought to the peak ceiling, taken over the table's frames. A low one
/// (10%) lets most frames reach it, so at most about a tenth of the frames meet the ceiling; the median left half of them capped and the levels far apart. One number, to be tuned by ear.
inline constexpr double kFrameNormPercentile = 0.10;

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
	/// With `playedPeak` above 0 the whole table is also scaled so the peak of its rows as PLAYED (mip 0, the widest) is that value, and not the peak of the source frames: the band-limited rows overshoot the source at a sharp
	/// edge, and the source's peak is not what the voice reads. The built-in tables use it (0.9); an imported table keeps the scale-down-only rule above.
	[[nodiscard]] static std::shared_ptr<const TableSet> build(const float* frames, int frameCount, float playedPeak = 0.0f);

	[[nodiscard]] int frames() const noexcept { return frames_; }
	[[nodiscard]] uint64_t buildSerial() const noexcept { return serial_; }
	[[nodiscard]] bool scaledDown() const noexcept { return scale_ != 1.0f; }
	/// The factor every sample was multiplied by (1 unless the source peaked above 1).
	[[nodiscard]] float scale() const noexcept { return scale_; }
	/// Frame `frame`'s mip `mip`: mipLength(mip) + 1 floats, the last repeating the first. No range check on the audio thread; callers clamp.
	[[nodiscard]] const float* row(int frame, int mip) const noexcept { return data_.data() + static_cast<size_t>(frame) * kFrameStride + mipOffset(mip); }

	/// THE FIRST HARMONIC OF A ROW, for removing the fundamental: (a, b) with the row's N points carrying a cos(2 pi i / N) + b sin(2 pi i / N) as their bin 1, measured from the row at build. Two floats a frame a mip.
	/// Subtracting `a` times the N-point COSINE ROW and `b` times the N-point SINE ROW (`fundamentalBasis`), each read linearly at the phase the table is read at, takes the harmonic out of the linear read exactly: the
	/// read is linear, so it is the read of the row less its first harmonic, the images the linear read makes of that harmonic (which alias back onto it at a high pitch) included.
	[[nodiscard]] const float* fundamental(int frame, int mip) const noexcept { return fund_.data() + (static_cast<size_t>(frame) * kMips + static_cast<size_t>(mip)) * 2; }
	/// The sampled cosine then the sampled sine of mip `mip`'s row length, each mipLength + 1 points with the guard: shared by every set, built once by the first `build` (a message-thread call), read-only after.
	[[nodiscard]] static const float* fundamentalBasis(int mip) noexcept;
	/// THE FRAME'S LEVELLING GAIN: what the frame's rows are multiplied by to bring its loudness to the table's typical one, within the peak ceiling. From the frame's mip 0 row as played: gain = min(target / rms, ceiling / peak) (the ceiling is the table's played peak where it has one, the built-ins' 1.0, else 0.9),
	/// the target being the `kFrameNormPercentile` over the table's frames of (rms x ceiling / peak); a frame more than 40 dB under the table's loudest holds its nearest louder neighbour's gain and is never boosted. Crossfaded with Position as the frames are.
	[[nodiscard]] float frameGain(int frame) const noexcept { return gain_[static_cast<size_t>(frame)]; }

	TableSet(const TableSet&) = delete;
	TableSet& operator=(const TableSet&) = delete;

private:
	TableSet() = default;
	std::vector<float> data_;
	std::vector<float> fund_; ///< (a, b) per frame per mip: see `fundamental`
	std::vector<float> gain_; ///< per frame: see `frameGain`
	int frames_ = 0;
	uint64_t serial_ = 0;
	float scale_ = 1.0f;
};

} // namespace feathers
