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

#include "dsp/wavetable.h"

#include <array>
#include <memory>
#include <vector>

namespace feathers::wavetable {

// THE SIXTEEN BUILT-IN TABLES, each 64 frames, every frame WRITTEN AS HARMONICS (sine and cosine amplitudes of partials 1..1023: band-limited and DC-free by construction). The ones that are easier
// in the time domain (a sync sweep, FM, a folder, a clipper) are computed at 8x the source rate and taken to harmonics by a transform. Everything is deterministic: no clock, no address, a fixed
// seed. THE WHOLE TABLE is scaled to one common peak (`kBuiltinPeak`), never frame by frame, so a Position sweep keeps the loudness the table's own spectra imply.

inline constexpr int kBuiltinCount = 16;
inline constexpr int kBuiltinFrames = 64;
inline constexpr int kBuiltinMaxHarmonic = 1023; // a 2048-point source frame cannot hold a sine at 1024
/// ONE SCALE PER TABLE: its loudest sample, as the voice reads it at its widest row (mip 0), is full scale. A quieter frame stays quieter; Frame Normalize is what evens the frames.
inline constexpr float kBuiltinPeak = 1.0f;

/// THE LABELS, stored by label in a patch: chosen once, never reworded (a reword needs a ChoiceAlias).
inline constexpr const char* kBuiltinNames[kBuiltinCount] = {
	"Shapes", "Harmonic Build-up", "Spectral Tilt", "Odd-Even", "Pulse Width", "Sync Sweep", "FM Index", "FM Ratio",
	"Formant Sweep", "Vowels", "Comb", "Fold", "Clip", "Partial Pairs", "Random Spectra", "Sub to Air",
};

/// One frame as amplitudes: x(theta) = sum over k of sine[k] sin(2 pi k theta) + cosine[k] cos(2 pi k theta). Index 0 is unused (no DC).
struct Harmonics {
	std::array<double, kBuiltinMaxHarmonic + 1> sine {};
	std::array<double, kBuiltinMaxHarmonic + 1> cosine {};
};

/// Frame `frame` (0..63) of table `table` (0..15), BEFORE the whole-table scale.
void builtinHarmonics(int table, int frame, Harmonics& out);

/// The table's 64 source frames of 2048 floats, back to back, scaled as a whole so the table's peak is `kBuiltinPeak`.
[[nodiscard]] std::vector<float> builtinSource(int table);
/// The table as a `TableSet`.
[[nodiscard]] std::shared_ptr<const TableSet> buildBuiltin(int table);

/// **THE PROCESS-WIDE SETS.** `ensureBuiltins` builds all sixteen once, on whichever thread first calls it: that must be the message thread (a device's `prepare`). `builtinSet` is the audio
/// thread's read: a pointer to an immutable set that lives until the process ends (null until built, which renders as silence). A set is never replaced, so a pointer a voice holds cannot dangle
/// and no address is ever reused.
void ensureBuiltins();
/// TEST ONLY: `fn(builtNow)` is called at the end of every `ensureBuiltins`, on the calling thread, `builtNow` true for the call that built the sets. Null stops.
void setBuildObserverForTest(void (*fn)(bool builtNow)) noexcept;
[[nodiscard]] const TableSet* builtinSet(int table) noexcept;

} // namespace feathers::wavetable
