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
 *
 * --- Additional terms under GNU GPL version 3 section 7 ---
 * This file requires preservation of the above copyright notice and author attribution
 * in all copies or substantial portions of this file.
 */

#pragma once

#include "fx/sampler/sample_data.h"

#include <array>
#include <cstddef>
#include <cstdint>

// THE READ HEAD: where one voice is in the sample, and how it reads between samples.
//
// **A WINDOWED-SINC READ, BAND-LIMITED TO WHERE THE HEAD IS GOING.** Played at the file's rate or below, the head reads
// level 0 through a kernel whose stopband starts at the level's Nyquist. Played faster, content above the OUTPUT's Nyquist
// would fold back, so the head reads the octave level k = floor(log2 r) (r the step in file frames per output sample),
// where it steps r / 2^k in [1, 2), through a kernel from the bank whose stopband starts at 0.5 / (that step): what would
// fold is attenuated instead. The bank holds `kBands` kernels per octave, and a step takes the one for the top of its band,
// so the cut is never above the output's Nyquist. Past `kMaxLevels` octaves the top level is read and what lies over the
// Nyquist folds.
//
// THE COST, for the record of what this buys: `kTaps` multiply-adds per channel per output sample, and the same again to
// interpolate the kernel between its tabulated rows.

namespace feathers::fx::sampler {

class SincBank {
public:
	static constexpr int kTaps = 32;
	static constexpr int kHalf = kTaps / 2;
	static constexpr int kPhases = 128;
	/// Kernels per octave of step, above the one for a step of 1 or less.
	static constexpr int kBands = 8;
	static_assert(kHalf <= static_cast<int>(kPad));

	SincBank();
	/// THE TAPS for band `band` (0: a step of 1 or less; b: a step up to 2^(b / kBands)) at fraction `frac` in [0, 1):
	/// out[j] weights the sample at index floor(p) - kHalf + 1 + j.
	void kernel(int band, float frac, float* out) const noexcept;
	/// THE KERNEL IN CLOSED FORM at offset `t` (sample index minus read position), for band `band`: what the table samples.
	[[nodiscard]] static double tapAt(int band, double t) noexcept;
	/// THE BAND a step within an octave (`stepInOctave` in [1, 2], or less than 1) takes.
	[[nodiscard]] static int bandFor(double stepInOctave) noexcept;

private:
	using Row = std::array<float, kTaps>;
	std::array<std::array<Row, kPhases + 1>, kBands + 1> coeff_ {};
	std::array<std::array<Row, kPhases + 1>, kBands + 1> delta_ {};
};

/// THE ONE BANK: built on first use. CALL `warmSincBank()` ON THE MESSAGE THREAD (a device's `prepare`) so the audio thread
/// never builds it.
const SincBank& sincBank();
void warmSincBank();

/// WHAT PART OF THE FILE PLAYS, in level-0 frames. `loopStart` / `loopEnd` lie inside start .. end.
struct Region {
	double start = 0.0;
	double end = 0.0;
	bool loop = false;
	double loopStart = 0.0;
	double loopEnd = 0.0;
};

/// **ONE CHANNEL AT ONE FRACTIONAL FRAME** (level-0 frames), band-limited for a read that moves `step` file frames per
/// output sample: the level and the band `ReadHead::render` takes for that step, and the same kernel. 0 outside the file
/// and for a channel the file does not have (a mono file reads its one channel for both). AUDIO THREAD: allocates nothing.
/// The bank must have been warmed (`warmSincBank`).
[[nodiscard]] float readPoint(const SampleBuffers& data, int channel, double frame, double step) noexcept;

class ReadHead {
public:
	/// THE HEAD'S DE-CLICKS: a stop (a step near 0) fades over this long, and a play that ends at a boundary fades
	/// over this long before it.
	static constexpr double kFadeSeconds = 0.002;
	/// A STEP THIS SMALL (file frames per output sample) IS A STOPPED HEAD: it is silent and does not move.
	static constexpr double kStoppedStep = 1.0e-3;

	void prepare(double hostRate) noexcept;
	/// A NOTE STARTS: at the region's start (forward) or its end (reverse).
	void begin(const Region& region, bool reverse) noexcept;
	/// SILENT FROM NOW, and done.
	void stop() noexcept;
	/// **ADD `n` FRAMES** at `step` file frames per output sample (negative: reverse) times `gain`, into `left` (and
	/// `right`; null right sums a stereo file into `left` at half each). The region may differ from `begin`'s: it is
	/// clamped where the head stands. AUDIO THREAD, allocates nothing.
	void render(const SampleBuffers& data, const Region& region, double step, float gain, float* left, float* right, int n) noexcept;

	/// Whether the head has sound to make: begun, not past its end, and not faded out by a stop.
	[[nodiscard]] bool playing() const noexcept { return playing_ && !(stopped_ && fade_ <= 0.0f); }
	/// Whether it has been begun and not run off its region.
	[[nodiscard]] bool running() const noexcept { return playing_; }
	/// TEST SEAM: the position in level-0 frames, and the level and band of the last read.
	[[nodiscard]] double position() const noexcept { return pos_; }
	[[nodiscard]] int levelForTest() const noexcept { return level_; }
	[[nodiscard]] int bandForTest() const noexcept { return band_; }
	/// WHAT THE HEAD ADDED AT ITS LAST SAMPLE, each ear (0 before any): where a fade that cannot read the sample any more starts from.
	[[nodiscard]] float lastLeft() const noexcept { return lastLeft_; }
	[[nodiscard]] float lastRight() const noexcept { return lastRight_; }
	/// How many times the head wrapped in its loop.
	[[nodiscard]] uint64_t wrapsForTest() const noexcept { return wraps_; }

private:
	double hostRate_ = 48000.0;
	double pos_ = 0.0;
	bool playing_ = false;
	bool stopped_ = false;
	/// The stop's gain, 0..1.
	float fade_ = 1.0f;
	int level_ = 0;
	int band_ = 0;
	uint64_t wraps_ = 0;
	float lastLeft_ = 0.0f;
	float lastRight_ = 0.0f;
};

} // namespace feathers::fx::sampler
