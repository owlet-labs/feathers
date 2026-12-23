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
#include "fx/pond/pond_types.h"

#include <array>
#include <cstdint>

namespace feathers::fx::pond {

/// THE POND'S ENGINE: kModes phasors, the stone's and the floats' weights on them, the predator, the rain, and the
/// house's HP Wet and Mix. Everything is a fixed-size array: nothing allocates after construction (the disc's mode
/// table is built in `prepare`, on the first call).
class Pond {
public:
	void prepare(double sampleRate);
	void reset() noexcept;

	void setTarget(const Settings& settings) noexcept { target_ = settings; }
	[[nodiscard]] const Settings& target() const noexcept { return target_; }

	void processStereo(float* left, float* right, int frames) noexcept;
	void processMono(float* mono, int frames) noexcept;

	void setReadingsSink(const device::ReadingsSink& sink) noexcept { sink_ = sink; }
	void setNoteContext(const device::NoteContext& note) noexcept {
		if (note.gate && std::isfinite(note.pitchSemitones)) {
			noteSemitones_ = static_cast<double>(note.pitchSemitones);
		}
	}

	/// SOUND TO COME: any mode still moving, or the HP Wet's ring within kQuietSeconds of the last sound out.
	[[nodiscard]] bool holdsTail() const noexcept { return alive_ || quietSamples_ < quietLimit_; }

	// TEST SEAMS — the quantities the laws are stated on.
	[[nodiscard]] double rootHzForTest() const noexcept { return std::exp2(rootLog2_); }
	[[nodiscard]] double modeHzForTest(int m) const noexcept { return hz_[static_cast<size_t>(m)]; }
	[[nodiscard]] double modeRadiusForTest(int m) const noexcept { return radius_[static_cast<size_t>(m)]; }
	[[nodiscard]] float inputWeightForTest(int m) const noexcept { return cin_[static_cast<size_t>(m)]; }
	[[nodiscard]] float leftWeightForTest(int m) const noexcept { return pl_[static_cast<size_t>(m)]; }
	[[nodiscard]] float rightWeightForTest(int m) const noexcept { return pr_[static_cast<size_t>(m)]; }
	[[nodiscard]] Point landingForTest() const noexcept { return landing_; }
	[[nodiscard]] Point leftFloatForTest() const noexcept { return leftAt_; }
	[[nodiscard]] Point rightFloatForTest() const noexcept { return rightAt_; }
	[[nodiscard]] uint64_t hitsForTest() const noexcept { return hits_; }
	[[nodiscard]] uint64_t dropsForTest() const noexcept { return drops_; }
	[[nodiscard]] double lastSplashForTest() const noexcept { return lastSplash_; }
	[[nodiscard]] double stillForTest() const noexcept { return still_; }
	[[nodiscard]] bool hpWetOnForTest() const noexcept { return hp_.on(); }
	[[nodiscard]] float modeReForTest(int m) const noexcept { return re_[static_cast<size_t>(m)]; }
	/// THE SQUARED SIZE OF THE MODE'S ROTATION AS RUN (the float pair): what its energy is multiplied by each sample.
	[[nodiscard]] double rotationNormForTest(int m) const noexcept {
		const auto i = static_cast<size_t>(m);
		return static_cast<double>(cr_[i]) * cr_[i] + static_cast<double>(ci_[i]) * ci_[i];
	}
	[[nodiscard]] float modeImForTest(int m) const noexcept { return im_[static_cast<size_t>(m)]; }

private:
	void processFrames(float* left, float* right, int frames, bool mono) noexcept;
	void tick() noexcept;
	void updateModes() noexcept;
	void updateWeights() noexcept;
	void shapesAt(Point p, std::array<float, kModes>& out) const noexcept;
	void strike(Point p, double amplitude) noexcept;
	void onHit(float level) noexcept;
	void publish() noexcept;
	[[nodiscard]] double nextUnit() noexcept; ///< 0..1
	[[nodiscard]] double targetRootLog2() const noexcept;

	Settings target_ {};
	double sampleRate_ = 48000.0;
	device::ReadingsSink sink_ {};
	double noteSemitones_ = kNoteBeforeAny;

	// THE MODES, as structures of arrays so the inner loop runs in lanes.
	alignas(32) std::array<float, kModes> re_ {};
	alignas(32) std::array<float, kModes> im_ {};
	alignas(32) std::array<float, kModes> cr_ {};  ///< r cos w
	alignas(32) std::array<float, kModes> ci_ {};  ///< r sin w
	alignas(32) std::array<float, kModes> cin_ {}; ///< the stone's weight / sqrt(energy) x the ceiling fade
	alignas(32) std::array<float, kModes> pl_ {};  ///< the left float's weight x the fade x the left's normalisation
	alignas(32) std::array<float, kModes> pr_ {};
	std::array<double, kModes> hz_ {};
	std::array<double, kModes> radius_ {};
	std::array<double, kModes> fade_ {};
	std::array<double, kModes> invRootEnergy_ {};
	std::array<double, kModes> omega_ {};
	std::array<int, kModes> byPitch_ {}; ///< the modes in order of pitch
	/// THE CORRELATION of the mode at byPitch_[k] with the one d + 1 places above it: cross energy / sqrt(E E).
	std::array<std::array<double, kNeighbours>, kModes> correlation_ {};
	std::array<float, kModes> stoneShape_ {};
	std::array<float, kModes> leftShape_ {};
	std::array<float, kModes> rightShape_ {};
	double gainL_ = 0.0;
	double gainR_ = 0.0;

	// WHAT THE COEFFICIENTS WERE LAST COMPUTED FROM, so a tick with nothing changed does not recompute them.
	struct ModeKey {
		double rootLog2 = -1.0;
		int shore = -1;
		float length = -1.0f;
		float surface = -1.0f;
		float decay = -100.0f;
		float murk = -1.0f;
		double still = -1.0;
		friend bool operator==(const ModeKey&, const ModeKey&) = default;
	};
	ModeKey modeKey_ {};
	bool weightsDirty_ = true;

	double rootLog2_ = kSizeLog2Default;
	bool rootPrimed_ = false;
	double rootGlide_ = 1.0; ///< the glide's step per tick
	double still_ = 0.0;     ///< Still's ramp, 0..1
	double stillStep_ = 1.0; ///< per tick

	Point landing_ { 0.37, 0.41 }; ///< where the stone lands now (Throw moves it on each hit)
	bool thrown_ = false;          ///< a hit has moved it since the handle last did
	Point stoneHome_ { -1.0, -1.0 };
	int shapesShore_ = -1; ///< the shore the shapes were last taken on
	Point leftAt_ {};
	Point rightAt_ {};

	// THE PREDATOR.
	double onsetLowL_ = 0.0;
	double onsetLowR_ = 0.0;
	double onsetHighPassStep_ = 1.0;
	float onsetFast_ = 0.0f;
	float onsetSlow_ = 0.0f;
	bool armed_ = true;
	uint64_t sinceHit_ = 0;
	uint64_t minHitSamples_ = 1;
	uint64_t hits_ = 0;
	float fastUp_ = 1.0f;
	float fastDown_ = 1.0f;
	float slowStep_ = 1.0f;
	float slowFall_ = 1.0f;
	double pendingSplash_ = 0.0; ///< a hit's splash, struck at the next sample
	double lastSplash_ = 0.0;    ///< the last splash's amplitude, for the test

	// THE RAIN.
	double rainEnv_ = 0.0;
	double rainUp_ = 1.0;
	double rainDown_ = 1.0;
	double rainAcc_ = 0.0;
	double rainThreshold_ = 1.0;
	uint64_t drops_ = 0;

	uint32_t rng_ = 1;
	int seedLatched_ = -1;

	uint64_t sampleCount_ = 0;
	int tickPhase_ = 0;
	bool alive_ = false;
	uint64_t quietSamples_ = 0;
	uint64_t quietLimit_ = 1;

	fx::WetHighpass hp_ {};
	bool subThru_ = false;
	dyn::LinearRamp mix_;
};

} // namespace feathers::fx::pond
