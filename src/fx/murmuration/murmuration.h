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

#include "fx/dyn/meter_ramp.h"
#include "fx/murmuration/murmuration_types.h"

#include <array>
#include <cstdint>
#include <vector>

namespace feathers::fx::murmuration {

/// ONE MURMURATION: the buffer, the flock and its grains, and the predator. What the numbers MEAN is
/// `murmuration_types.h`, each piece a pure function; this is the render around them.
///
/// THE RENDER IS ONE SAMPLE AT A TIME and the flock moves on a fixed grid of kTickSamples counted from the last
/// reset, so a host that cuts a block anywhere gets the same bits. The buffer is the one allocation, made in
/// `prepare` from kBufferSeconds — never from a setting, which can move on the audio thread.
class Murmuration {
public:
	/// ALLOCATE. Activate-time only: the buffer, sized from kBufferSeconds. Then `reset`.
	void prepare(double sampleRate);

	/// AS IF JUST SWITCHED ON: the buffer silent, the random stream re-seeded from Seed, the birds back at their
	/// seeded starting places and still, the detector at rest, the tick grid at zero.
	void reset() noexcept;

	/// THE ROW ARRIVES. A new Seed re-seeds the flock at once (it is a different flock); a new Flock size re-spaces
	/// every bird's grains. Everything else is read as it is played.
	void setTarget(const Settings& settings) noexcept;
	[[nodiscard]] const Settings& target() const noexcept { return target_; }

	void processStereo(float* left, float* right, int frames) noexcept;
	/// THE STEREO ROAD'S LEFT CHANNEL — the house contract (CLAUDE.md).
	void processMono(float* mono, int frames) noexcept;

	struct Bird {
		std::array<float, 3> pos {}; ///< across (pan), height (pitch), depth (delay), each -1..1
		std::array<float, 3> vel {};
	};

	//----------------------------------------------------------------------------------------------//
	// TEST SEAMS — a claim about a value cannot be inferred from a rendered buffer.                  //
	//----------------------------------------------------------------------------------------------//

	[[nodiscard]] const std::array<Bird, kMaxBirds>& birdsForTest() const noexcept { return birds_; }
	[[nodiscard]] int birdCount() const noexcept { return birdCount_; }
	/// HOW MANY HITS THE PREDATOR HAS DETECTED since the last reset.
	[[nodiscard]] uint64_t hitsForTest() const noexcept { return hits_; }
	[[nodiscard]] int grainLengthForTest() const noexcept { return grainLength_; }

private:
	/// ONE BIRD'S CURRENT GRAIN: where its read head started (in samples behind the write head), how fast it reads,
	/// its pan, and how far through its window it is.
	struct Grain {
		double startLag = 0.0;
		double ratio = 1.0;
		float gainL = 1.0f;
		float gainR = 1.0f;
		int phase = 0;
	};

	void processFrames(float* left, float* right, int frames, bool mono) noexcept;
	void seedFlock() noexcept;
	void respace() noexcept;
	void startGrain(int bird) noexcept;
	void tick() noexcept;
	void scatter() noexcept;
	[[nodiscard]] float readAt(const std::vector<float>& buf, double lag) const noexcept;
	[[nodiscard]] float nextUniform() noexcept; ///< -1..1

	Settings target_ {};
	double sampleRate_ = 48000.0;

	std::vector<float> bufL_;
	std::vector<float> bufR_;
	size_t writeHead_ = 0; ///< where the next input sample goes; the newest one is just behind it

	std::array<Bird, kMaxBirds> birds_ {};
	std::array<Grain, kMaxBirds> grains_ {};
	int birdCount_ = 16;
	bool respacePending_ = true; ///< lay the grains out at the next processed sample (see processFrames)
	int grainLength_ = 1;
	uint64_t sampleCount_ = 0; ///< samples since reset: the grain schedule and the tick grid are read off it

	/// THE PREDATOR'S STATE: a fast and a slow follower of max(|L|,|R|), whether it is armed, and how long since
	/// its last hit.
	float onsetFast_ = 0.0f;
	float onsetSlow_ = 0.0f;
	bool armed_ = true;
	uint64_t sinceHit_ = 0;
	uint64_t hits_ = 0;
	float fastUp_ = 1.0f;
	float fastDown_ = 1.0f;
	float slowStep_ = 1.0f;
	uint64_t minHitSamples_ = 1;

	uint32_t rng_ = 1;
	dyn::LinearRamp mix_;
};

} // namespace feathers::fx::murmuration
