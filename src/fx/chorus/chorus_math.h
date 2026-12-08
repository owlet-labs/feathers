/*
 * Copyright © 2026 Owlet Records
 *
 * This file is part of Feathers.
 *
 * Feathers is free software: you can redistribute it and/or modify it under the terms of the GNU
 * General Public License as published by the Free Software Foundation,
 * either version 3 of the License, or (at your option) any later version.
 *
 * Feathers is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 * without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with Feathers. If not, see
 * <https://www.gnu.org/licenses/>.
 */

#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>

// THE CHORUS'S PURE ARITHMETIC: what a tap's phase, shape, pan and level are, with nothing of the engine in it, so the tests can restate each law
// on its own and the engine and the tests cannot share a mistake in it.

namespace feathers::fx::chorus {

/// THE ENGINE RUNS ON A 16-SAMPLE CONTROL TICK, counted from the instance's own samples (not from the host's blocks), so the result does not depend
/// on how the host cuts the audio.
inline constexpr int kControlTick = 16;
/// EACH EAR'S LINE, in samples. The longest read is 1.5 x the longest Delay (45 ms), which fits to 192 kHz less a few samples; above that the read
/// is clamped to the line (`kMaxReadSamples`), which trims only the very top of the sweep.
inline constexpr int kLineSize = 8192;
/// A sinc read needs six samples on the newer side of the delay (`dsp::SincDelayLine::kMinDelay`).
inline constexpr int kMinReadSamples = 6;
inline constexpr int kMaxReadSamples = kLineSize - 2 * kMinReadSamples;
inline constexpr int kMaxTaps = 6;
/// THE ENSEMBLE'S TAP SPACING: the golden ratio's reciprocal, in cycles. Chorus and Wide pair their two taps half a cycle apart.
inline constexpr double kGoldenCycle = 0.6180339887498949;
/// A LINE THAT HAS BEEN BELOW THIS FOR A WHOLE LINE LENGTH holds nothing audible, and is cleared once (the delay's rule), so the tail ends in exact zero.
inline constexpr float kSilenceFloor = 1.0e-7f;

enum class Mode : int { Chorus, Ensemble, Wide, kCount };
enum class Shape : int { Sine, Triangle, Drift, kCount };
/// WHAT RESTARTS THE SWEEP, the LFO device's mode list: Free runs on (locked to the song while it plays), Retrigger restarts it at a note, Once runs one cycle from a note and holds, Off holds it still.
enum class Retrig : int { Free, Retrigger, Once, Off, kCount };

[[nodiscard]] constexpr int tapCountFor(Mode mode, int voicesChoice) noexcept {
	return mode == Mode::Ensemble ? std::clamp(voicesChoice, 0, kMaxTaps - 2) + 2 : 2;
}

/// THE CYCLES BETWEEN ONE TAP'S LFO AND THE NEXT.
[[nodiscard]] constexpr double tapPhaseStep(Mode mode) noexcept {
	return mode == Mode::Ensemble ? kGoldenCycle : 0.5;
}

/// **THE HASH A DRIFT SHAPE AND A START PHASE ARE DERIVED FROM**: splitmix64's finaliser over (seed, salt, index). Nothing is stored, so a reload, a seek and a
/// second instance with the same seed all read the same numbers.
[[nodiscard]] constexpr uint64_t hashOf(uint64_t seed, uint64_t salt, int64_t n) noexcept {
	uint64_t x = seed * 0x9E3779B97F4A7C15ull + salt * 0xBF58476D1CE4E5B9ull + static_cast<uint64_t>(n) * 0x94D049BB133111EBull;
	x ^= x >> 30;
	x *= 0xBF58476D1CE4E5B9ull;
	x ^= x >> 27;
	x *= 0x94D049BB133111EBull;
	x ^= x >> 31;
	return x;
}
/// 0 <= u < 1.
[[nodiscard]] constexpr double unitOf(uint64_t h) noexcept {
	return static_cast<double>(h >> 11) * (1.0 / 9007199254740992.0);
}
inline constexpr uint64_t kStartSalt = 0x53544152ull;

/// WHERE THE LFO STANDS AT RESET, in cycles: the seed's, so the same patch starts the same way on every load.
[[nodiscard]] constexpr double startPhaseOf(uint32_t seed) noexcept {
	return unitOf(hashOf(seed, kStartSalt, 0));
}

/// **DRIFT**: smoothed noise, a random value at every whole cycle joined by a smoothstep. -1 <= v < 1.
[[nodiscard]] inline double driftValue(double phase, uint32_t seed, uint32_t salt) noexcept {
	const double whole = std::floor(phase);
	const double f = phase - whole;
	const auto n = static_cast<int64_t>(whole);
	const double a = unitOf(hashOf(seed, salt, n)) * 2.0 - 1.0;
	const double b = unitOf(hashOf(seed, salt, n + 1)) * 2.0 - 1.0;
	const double s = f * f * (3.0 - 2.0 * f);
	return a + (b - a) * s;
}

/// A TAP'S LFO AT `phase` CYCLES, -1..1, starting at 0 and rising (Drift is its own). `salt` tells one tap of one ear from another.
[[nodiscard]] inline double lfoValue(Shape shape, double phase, uint32_t seed, uint32_t salt) noexcept {
	switch (shape) {
	case Shape::Triangle: {
		const double x = phase - 0.25;
		return 4.0 * std::fabs(x - std::floor(x) - 0.5) - 1.0;
	}
	case Shape::Drift:
		return driftValue(phase, seed, salt);
	default:
		return std::sin(2.0 * std::numbers::pi * phase);
	}
}

/// WHAT ONE EAR'S TAP K OF N SENDS TO ITS OWN EAR AND TO THE OTHER. The taps lean across by Width: tap 0 stays on its own ear, the last goes `width` of
/// the way over (1: hard across), equal power on the way.
struct Pan {
	float same = 1.0f;
	float cross = 0.0f;
};
[[nodiscard]] inline Pan panOf(float width, int k, int n) noexcept {
	const float u = n > 1 ? static_cast<float>(k) / static_cast<float>(n - 1) : 0.0f;
	const float angle = std::clamp(width, 0.0f, 1.0f) * u * (std::numbers::pi_v<float> * 0.5f);
	return { std::cos(angle), std::sin(angle) };
}

/// THE TAPS' SUM IS SCALED BY 1/sqrt(N): N partly correlated taps add in power, not in amplitude.
[[nodiscard]] inline float tapNorm(int n) noexcept {
	return 1.0f / std::sqrt(static_cast<float>(std::max(n, 1)));
}

/// **THE MONO-SAFE LAW**: the wet's own mid is traded for the dry's, so the mono fold carries `(1 - a)` of the wet's mid and `a` of the dry's, and the
/// wet's side (what a stereo listener hears) is untouched. `a` = 0 is the identity.
[[nodiscard]] inline float monoSafeWet(float wet, float wetMid, float dryMid, float a) noexcept {
	return wet - a * (wetMid - dryMid);
}

/// **A TAP'S READ, in samples**: the centre delay swept by half of Depth either way, `lfo` in -1..1, held inside what a sinc read can take. The engine and the
/// picture both ask this, so the plot's trajectories are the engine's delays.
[[nodiscard]] inline float sweptDelay(double delaySamples, double depth, double lfo) noexcept {
	return std::clamp(static_cast<float>(delaySamples * (1.0 + depth * 0.5 * lfo)), static_cast<float>(kMinReadSamples),
	                  static_cast<float>(kMaxReadSamples));
}

/// **A NOTE'S OWN STEP UNDER POLY**: the key times the golden ratio's reciprocal, as a fraction of a cycle, so neighbouring notes are far apart and no two keys share one.
[[nodiscard]] inline double notePhaseOf(int key) noexcept {
	const double x = static_cast<double>(key) * kGoldenCycle;
	return x - std::floor(x);
}
/// And its salt for the Drift hash: a step of 16 clears the 12 per-tap, per-ear salts.
[[nodiscard]] constexpr uint32_t noteSaltOf(int key) noexcept {
	return 16u * (static_cast<uint32_t>(key) + 1u);
}

/// THE RIGHT EAR'S AND THE LEFT'S LFO OFFSET, in cycles: L -offset/2, R +offset/2, so a mono value puts them `offset` apart.
[[nodiscard]] constexpr double earPhaseOffset(int ear, double offsetDegrees) noexcept {
	return (ear == 0 ? -0.5 : 0.5) * offsetDegrees / 360.0;
}

} // namespace feathers::fx::chorus
