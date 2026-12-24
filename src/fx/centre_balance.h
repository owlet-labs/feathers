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

#include <algorithm>
#include <cmath>
#include <cstdint>

// **A SELF-CORRECTING CENTRE.** A stereo signal that leans to one side is paid back by leaning to the other afterwards,
// so left and right even out over a few seconds, rather than the lean only being flattened at each instant.
//
// It keeps a running total of what has come OUT, left power minus right and left plus right, forgetting over
// `kForgetTimes` times the set time, and steers a constant-power pair of gains against it (left² + right² = 2). Because the
// total is of the output, what a lean has already given one side is still owed after the lean has gone. Gains per channel:
// nothing is mixed across, so what was side stays side.
//
// The total is HELD through silence for the set time and then fades to nothing. It is a measure of the audio just heard,
// like a compressor's envelope, so it is not saved with a patch.

namespace feathers::fx {

class CentreBalance {
public:
	/// The control period, in samples: the gains move on this grid whatever the host's block size.
	static constexpr int kPeriod = 64;
	/// The total forgets over this many times the set time,
	static constexpr double kForgetTimes = 3.0;
	/// and this much correction per unit of lean in it, which settles the loop in about a sixth of the set time.
	static constexpr double kStrength = 16.0;
	/// The most the power may be tilted: at 0.7 one side is 5.2 dB down and the other 2.3 dB up.
	static constexpr double kCap = 0.7;
	static constexpr double kGainSeconds = 0.02;
	/// Mean power under this (-80 dBFS) is silence.
	static constexpr double kSilence = 1.0e-8;

	void prepare(double sampleRate) noexcept {
		rate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
		gainCoeff_ = static_cast<float>(1.0 - std::exp(-1.0 / (kGainSeconds * rate_)));
		reset();
	}

	void reset() noexcept {
		count_ = 0;
		sumLeft_ = sumRight_ = 0.0;
		difference_ = total_ = power_ = quiet_ = 0.0;
		presence_ = 1.0;
		gainLeft_ = gainRight_ = targetLeft_ = targetRight_ = 1.0f;
	}

	/// `seconds` over which left and right even out; 0 or less is off. Turned off, the gains glide home and then
	/// `process` touches nothing.
	void set(double seconds) noexcept { seconds_ = seconds; }

	/// Off and arrived: `process` leaves the audio as it is, to the bit.
	[[nodiscard]] bool idle() const noexcept { return !(seconds_ > 0.0) && gainLeft_ == 1.0f && gainRight_ == 1.0f; }

	void process(float* left, float* right, int frames) noexcept {
		if (idle()) {
			return;
		}
		if (!(seconds_ > 0.0)) {
			targetLeft_ = targetRight_ = 1.0f;
		}
		for (int n = 0; n < frames; ++n) {
			glide(gainLeft_, targetLeft_);
			glide(gainRight_, targetRight_);
			left[n] *= gainLeft_;
			right[n] *= gainRight_;
			sumLeft_ += static_cast<double>(left[n]) * left[n];
			sumRight_ += static_cast<double>(right[n]) * right[n];
			if (++count_ == kPeriod) {
				step();
			}
		}
		if (idle()) {
			reset(); // home: the total is forgotten, and turning it on again starts afresh
		}
	}

private:
	void glide(float& gain, float target) const noexcept {
		const float next = gain + gainCoeff_ * (target - gain);
		gain = (next == gain || std::fabs(target - next) < 1.0e-5f) ? target : next;
	}

public:
	/// TEST SEAMS: the two gains as they stand, and how much the running total holds.
	[[nodiscard]] float gainLeft() const noexcept { return gainLeft_; }
	[[nodiscard]] float gainRight() const noexcept { return gainRight_; }
	[[nodiscard]] double heldForTest() const noexcept { return total_; }

private:
	/// ONE CONTROL PERIOD: take its power into the total, and aim the gains.
	void step() noexcept {
		const double dt = kPeriod / rate_;
		const double l = sumLeft_ / kPeriod;
		const double r = sumRight_ / kPeriod;
		sumLeft_ = sumRight_ = 0.0;
		count_ = 0;
		if (!(seconds_ > 0.0)) {
			return;
		}
		if (l + r > kSilence) {
			const double keep = std::exp(-dt / (kForgetTimes * seconds_));
			difference_ = keep * difference_ + (l - r) * dt;
			total_ = keep * total_ + (l + r) * dt;
			power_ += (1.0 - std::exp(-dt / 0.1)) * (l + r - power_);
			quiet_ = 0.0;
			presence_ = 1.0;
		}
		else {
			quiet_ += dt;
			if (quiet_ > seconds_) {
				presence_ *= std::exp(-dt / seconds_);
				if (presence_ < 1.0e-3) {
					difference_ = total_ = power_ = 0.0;
					presence_ = 0.0;
				}
			}
		}
		// THE LEAN THE TOTAL HOLDS, -1..1. The second term of the divisor stands for audio not yet heard, so that the
		// first moments of a sound, a total of next to nothing, do not throw the gains to their end.
		const double divisor = total_ + power_ * seconds_ / kForgetTimes;
		const double lean = divisor > 0.0 ? difference_ / divisor : 0.0;
		const double tilt = std::clamp(kStrength * lean * presence_, -kCap, kCap);
		targetLeft_ = static_cast<float>(std::sqrt(1.0 - tilt));
		targetRight_ = static_cast<float>(std::sqrt(1.0 + tilt));
	}

	double rate_ = 48000.0;
	double seconds_ = 0.0;
	int count_ = 0;
	double sumLeft_ = 0.0;
	double sumRight_ = 0.0;
	double difference_ = 0.0;
	double total_ = 0.0;
	double power_ = 0.0;
	double quiet_ = 0.0;
	double presence_ = 1.0;
	float gainCoeff_ = 0.0f;
	float gainLeft_ = 1.0f;
	float gainRight_ = 1.0f;
	float targetLeft_ = 1.0f;
	float targetRight_ = 1.0f;
};

} // namespace feathers::fx
