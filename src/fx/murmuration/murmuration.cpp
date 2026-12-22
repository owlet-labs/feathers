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

#include "fx/murmuration/murmuration.h"

#include <algorithm>
#include <cmath>
#include <new>

// THE MURMURATION'S RENDER — per sample: the predator listens, the input goes into the buffer (unless Roost holds
// it), every bird's grain reads the buffer at its own lag, pitch and pan, and the windows' sum is mixed with the
// dry. Every kTickSamples the flock moves. See `murmuration_types.h` for what each control means.

namespace feathers::fx::murmuration {

namespace {

/// A ONE-POLE STEP FOR A TIME CONSTANT, `1 - e^(-1/(t·sr))`, never under one sample.
[[nodiscard]] float stepFor(double seconds, double sampleRate) noexcept {
	if (seconds <= 0.0) {
		return 1.0f;
	}
	return static_cast<float>(1.0 - std::exp(-1.0 / std::max(1.0, seconds * sampleRate)));
}

/// FOLLOWERS FLOOR TO EXACT ZERO so silence never parks in the denormals.
[[nodiscard]] float floored(float v) noexcept {
	return v < 1.0e-9f ? 0.0f : v;
}

} // namespace

void Murmuration::prepare(double sampleRate) {
	sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
	// **THE ONE ALLOCATION, SIZED FROM A CONSTANT.** The longest lag any grain can ask for is an octave-up grain's
	// read-ahead plus the full depth, or the full depth plus the half grain an octave-down one drifts back; kBufferSeconds
	// covers both.
	const auto frames = static_cast<size_t>(std::ceil(kBufferSeconds * sampleRate_)) + 4u;
	bufL_.assign(frames, 0.0f);
	bufR_.assign(frames, 0.0f);
	fastUp_ = stepFor(kOnsetFastSeconds, sampleRate_);
	fastDown_ = stepFor(0.020, sampleRate_);
	slowStep_ = stepFor(kOnsetSlowSeconds, sampleRate_);
	minHitSamples_ = static_cast<uint64_t>(std::max(1L, std::lround(kMinHitSeconds * sampleRate_)));
	mix_.prepare(sampleRate_);
	reset();
}

void Murmuration::reset() noexcept {
	std::fill(bufL_.begin(), bufL_.end(), 0.0f);
	std::fill(bufR_.begin(), bufR_.end(), 0.0f);
	writeHead_ = 0;
	sampleCount_ = 0;
	onsetFast_ = 0.0f;
	onsetSlow_ = 0.0f;
	armed_ = true;
	sinceHit_ = minHitSamples_; // a hit at the very first sample is allowed
	hits_ = 0;
	mix_.reset();
	seedFlock();
	respacePending_ = true;
}

void Murmuration::setTarget(const Settings& settings) noexcept {
	const bool newSeed = settings.seed != target_.seed;
	const bool newFlock = settings.flock != target_.flock;
	target_ = settings;
	if (newSeed) {
		seedFlock(); // a different seed IS a different flock: it starts again from its own places
	}
	if (newFlock || newSeed) {
		respacePending_ = true;
	}
}

float Murmuration::nextUniform() noexcept {
	// XORSHIFT32 (Delay's stream): deterministic from the seed, so the same patch replays the same flock.
	rng_ ^= rng_ << 13;
	rng_ ^= rng_ >> 17;
	rng_ ^= rng_ << 5;
	return static_cast<float>(static_cast<double>(rng_) / 2147483647.5 - 1.0);
}

void Murmuration::seedFlock() noexcept {
	// THE SEED IS THE CONTROL'S, mixed so neighbouring seeds give unrelated flocks; never zero (xorshift's fixed point).
	rng_ = 0x9e3779b9u ^ (static_cast<uint32_t>(target_.seed) * 2654435761u);
	if (rng_ == 0) {
		rng_ = 1;
	}
	for (Bird& b : birds_) {
		for (int a = 0; a < 3; ++a) {
			b.pos[static_cast<size_t>(a)] = 0.5f * nextUniform();
			b.vel[static_cast<size_t>(a)] = 0.0f;
		}
	}
}

void Murmuration::respace() noexcept {
	birdCount_ = std::clamp(target_.flock, kMinBirds, kMaxBirds);
	grainLength_ = grainSamples(sampleRate_, birdCount_);
	// THE GRAINS' PHASES ARE READ OFF THE SAMPLE COUNT, so bird k is always k·length/count into its grain: the starts
	// stay evenly spaced and the windows keep summing to a constant. Each bird's current grain is taken up mid-way at
	// the phase the schedule says, with the bird's present mapping.
	const int spacing = grainLength_ / birdCount_;
	for (int k = 0; k < birdCount_; ++k) {
		const auto offset = static_cast<uint64_t>(k) * static_cast<uint64_t>(spacing);
		const int phase = static_cast<int>((sampleCount_ + offset) % static_cast<uint64_t>(grainLength_));
		startGrain(k);
		grains_[static_cast<size_t>(k)].phase = phase;
		// The read head is where it would be had the grain started on time: the start lag less what the pitch has
		// already advanced it.
		Grain& g = grains_[static_cast<size_t>(k)];
		g.startLag += (g.ratio - 1.0) * static_cast<double>(phase);
	}
}

void Murmuration::startGrain(int bird) noexcept {
	const Bird& b = birds_[static_cast<size_t>(bird)];
	Grain& g = grains_[static_cast<size_t>(bird)];
	const PanGains pan = panGains(b.pos[0], target_.wingspan);
	g.gainL = pan.left;
	g.gainR = pan.right;
	g.ratio = pitchRatio(b.pos[1], target_.altitude);
	// THE LAG IS A WHOLE NUMBER OF SAMPLES: at the centre (ratio 1, lag 0) every read lands on the newest sample exactly,
	// which is what makes a gathered flock the input itself.
	g.startLag = std::round(delaySeconds(b.pos[1], b.pos[2], target_.depth, target_.altitude) * sampleRate_);
	g.phase = 0;
}

float Murmuration::readAt(const std::vector<float>& buf, double lag) const noexcept {
	// LAG 0 IS THE NEWEST SAMPLE, the one just behind the write head, so a lag of L samples is the input L samples
	// ago exactly. Fractional lags interpolate linearly.
	const double size = static_cast<double>(buf.size());
	double pos = static_cast<double>(writeHead_) - 1.0 - lag;
	pos -= std::floor(pos / size) * size;
	const auto i0 = static_cast<size_t>(pos);
	const double frac = pos - static_cast<double>(i0);
	const size_t i1 = i0 + 1 < buf.size() ? i0 + 1 : 0;
	const float a = buf[i0 < buf.size() ? i0 : 0];
	if (frac == 0.0) {
		return a;
	}
	return static_cast<float>(static_cast<double>(a) + (static_cast<double>(buf[i1]) - static_cast<double>(a)) * frac);
}

void Murmuration::scatter() noexcept {
	// THE PREDATOR STRIKES: every bird is thrown outward from the flock's centre (a bird AT the centre, in a direction
	// drawn from the stream), as far as Fear says. The kick is a velocity; the spring brings it home over Regroup.
	std::array<float, 3> centre {};
	for (int k = 0; k < birdCount_; ++k) {
		for (size_t a = 0; a < 3; ++a) {
			centre[a] += birds_[static_cast<size_t>(k)].pos[a];
		}
	}
	for (float& c : centre) {
		c /= static_cast<float>(birdCount_);
	}
	// THE KICK FOR A REACH (see kScatterReach): v = reach·ω·e stops at reach. No spring (Regroup off) is no kick.
	const auto omega = static_cast<float>(springFor(regroupSeconds(target_.regroup)));
	const float kick = std::clamp(target_.fear, 0.0f, 1.0f) * kScatterReach * omega * kEuler;
	for (int k = 0; k < birdCount_; ++k) {
		Bird& b = birds_[static_cast<size_t>(k)];
		std::array<float, 3> dir {};
		float len = 0.0f;
		for (size_t a = 0; a < 3; ++a) {
			// Outward, plus a share of the stream so a gathered flock (every bird at the centre) still bursts apart.
			dir[a] = (b.pos[a] - centre[a]) + 0.5f * nextUniform();
			len += dir[a] * dir[a];
		}
		len = std::sqrt(len);
		if (len > 1.0e-6f) {
			for (size_t a = 0; a < 3; ++a) {
				b.vel[a] += kick * dir[a] / len;
			}
		}
	}
}

void Murmuration::tick() noexcept {
	const float dt = static_cast<float>(kTickSamples / sampleRate_);
	const double omega = springFor(regroupSeconds(target_.regroup));
	if (omega <= 0.0) {
		// REGROUP AT ITS BOTTOM MEANS NO TIME: the birds are held at home, so a scatter has no length.
		for (Bird& b : birds_) {
			b.pos = {};
			b.vel = {};
		}
		return;
	}
	const float w = static_cast<float>(omega);
	const float cohesion = std::clamp(target_.cohesion, 0.0f, 1.0f);
	const float loose = 1.0f - cohesion;
	const float wander = kWander * loose * loose;
	const float radius = kSeparationRadius * loose;
	const int n = birdCount_;

	std::array<float, 3> centre {};
	std::array<float, 3> meanVel {};
	for (int k = 0; k < n; ++k) {
		for (size_t a = 0; a < 3; ++a) {
			centre[a] += birds_[static_cast<size_t>(k)].pos[a];
			meanVel[a] += birds_[static_cast<size_t>(k)].vel[a];
		}
	}
	for (size_t a = 0; a < 3; ++a) {
		centre[a] /= static_cast<float>(n);
		meanVel[a] /= static_cast<float>(n);
	}

	std::array<std::array<float, 3>, kMaxBirds> accel {};
	for (int k = 0; k < n; ++k) {
		const Bird& b = birds_[static_cast<size_t>(k)];
		auto& acc = accel[static_cast<size_t>(k)];
		for (size_t a = 0; a < 3; ++a) {
			// HOME: a critically damped spring to the centre of the cube — what Regroup times.
			acc[a] = -w * w * b.pos[a] - 2.0f * w * b.vel[a];
			// THE THREE RULES: toward the flock's centre, toward its heading.
			acc[a] += kCohesionGain * cohesion * (centre[a] - b.pos[a]);
			acc[a] += kAlignmentGain * (meanVel[a] - b.vel[a]);
		}
		// SEPARATION: away from any bird nearer than the radius, harder the nearer. None at full Cohesion.
		if (radius > 0.0f) {
			for (int j = 0; j < n; ++j) {
				if (j == k) {
					continue;
				}
				const Bird& o = birds_[static_cast<size_t>(j)];
				std::array<float, 3> d {};
				float dist2 = 0.0f;
				for (size_t a = 0; a < 3; ++a) {
					d[a] = b.pos[a] - o.pos[a];
					dist2 += d[a] * d[a];
				}
				const float dist = std::sqrt(dist2);
				if (dist < radius && dist > 1.0e-6f) {
					const float push = kSeparationGain * (radius - dist) / (radius * dist);
					for (size_t a = 0; a < 3; ++a) {
						acc[a] += push * d[a];
					}
				}
			}
		}
		// WANDERING: what keeps a loose flock alive. None at full Cohesion.
		if (wander > 0.0f) {
			for (size_t a = 0; a < 3; ++a) {
				acc[a] += wander * nextUniform();
			}
		}
	}
	for (int k = 0; k < n; ++k) {
		Bird& b = birds_[static_cast<size_t>(k)];
		for (size_t a = 0; a < 3; ++a) {
			b.vel[a] += accel[static_cast<size_t>(k)][a] * dt;
		}
		float far2 = 0.0f;
		float fast2 = 0.0f;
		for (size_t a = 0; a < 3; ++a) {
			b.pos[a] += b.vel[a] * dt;
			// THE CUBE'S WALLS: a bird that reaches one turns back.
			if (b.pos[a] > 1.0f) {
				b.pos[a] = 1.0f;
				b.vel[a] = -std::fabs(b.vel[a]);
			}
			else if (b.pos[a] < -1.0f) {
				b.pos[a] = -1.0f;
				b.vel[a] = std::fabs(b.vel[a]);
			}
			far2 += b.pos[a] * b.pos[a];
			fast2 += b.vel[a] * b.vel[a];
		}
		// THE SNAP: a bird all but home and all but still is put exactly home (the exact-centre claim).
		if (far2 < kSnap * kSnap && fast2 < kSnap * kSnap) {
			b.pos = {};
			b.vel = {};
		}
	}
}

void Murmuration::processFrames(float* left, float* right, int frames, bool mono) noexcept {
	// THE GRAINS ARE LAID OUT WHEN THE FIRST SAMPLE IS PLAYED, not when the reset or the row arrives: a fresh device
	// is prepared before its row is sent, and a reset device after, so laying them out at either moment would give the
	// two different first grains — "as if just switched on" means the same grains from the same settings either way.
	if (respacePending_) {
		respace();
		respacePending_ = false;
	}
	mix_.set(target_.mix);
	const bool roost = target_.roost;
	const double norm = 2.0 / static_cast<double>(birdCount_);
	const int spacing = grainLength_ / birdCount_;
	for (int i = 0; i < frames; ++i) {
		float xl = left[i];
		float xr = mono ? xl : right[i];
		if (!std::isfinite(xl)) {
			xl = 0.0f;
		}
		if (!std::isfinite(xr)) {
			xr = 0.0f;
		}

		// THE FLOCK MOVES ON THE FIXED GRID.
		if (sampleCount_ % static_cast<uint64_t>(kTickSamples) == 0) {
			tick();
		}

		// THE PREDATOR LISTENS to max(|L|, |R|): fast against slow, armed, not within kMinHitSeconds of the last.
		const float level = std::max(std::fabs(xl), std::fabs(xr));
		onsetFast_ = floored(onsetFast_ + (level - onsetFast_) * (level > onsetFast_ ? fastUp_ : fastDown_));
		onsetSlow_ = floored(onsetSlow_ + (level - onsetSlow_) * slowStep_);
		++sinceHit_;
		if (armed_ && sinceHit_ >= minHitSamples_ && onsetFast_ > kOnsetFloor && onsetFast_ > kOnsetRatio * onsetSlow_) {
			armed_ = false;
			sinceHit_ = 0;
			++hits_;
			scatter();
		}
		else if (!armed_ && onsetFast_ < kRearmRatio * onsetSlow_) {
			armed_ = true;
		}

		// THE BUFFER: written unless Roost holds it.
		if (!roost) {
			bufL_[writeHead_] = xl;
			bufR_[writeHead_] = xr;
			if (++writeHead_ >= bufL_.size()) {
				writeHead_ = 0;
			}
		}

		// THE GRAINS. Bird k's grain restarts when the schedule comes round to it; its read head moves back toward the
		// write head at (ratio - 1) samples per sample.
		double wetL = 0.0;
		double wetR = 0.0;
		for (int k = 0; k < birdCount_; ++k) {
			Grain& g = grains_[static_cast<size_t>(k)];
			const auto offset = static_cast<uint64_t>(k) * static_cast<uint64_t>(spacing);
			if ((sampleCount_ + offset) % static_cast<uint64_t>(grainLength_) == 0) {
				startGrain(k);
			}
			const double lag = g.startLag - (g.ratio - 1.0) * static_cast<double>(g.phase);
			const double w = grainWindow(g.phase, grainLength_);
			wetL += w * g.gainL * readAt(bufL_, lag);
			if (!mono) {
				wetR += w * g.gainR * readAt(bufR_, lag);
			}
			++g.phase;
		}
		const float m = mix_.next();
		left[i] = static_cast<float>((1.0 - m) * xl + m * wetL * norm);
		if (!mono) {
			right[i] = static_cast<float>((1.0 - m) * xr + m * wetR * norm);
		}
		++sampleCount_;
	}
}

void Murmuration::processStereo(float* left, float* right, int frames) noexcept {
	// THE ALIASING GUARD (SmoothShaper's discipline): one buffer handed as both channels is the mono road, and only its
	// left is rendered — reading back the left's output as the right's input would run the flock over it twice.
	processFrames(left, right, frames, left == right);
}

void Murmuration::processMono(float* mono, int frames) noexcept {
	processFrames(mono, mono, frames, true);
}

//--------------------------------------------------------------------------------------------------//
// THE OPS TABLE — what the registry holds.                                                              //
//--------------------------------------------------------------------------------------------------//

namespace {

struct OpsMurmuration {
	Murmuration engine {};
	Settings state {};

	void setFields(const float* fields, size_t fieldsPresent) {
		Row row {};
		const size_t take = std::min(fieldsPresent, row.size());
		for (size_t i = 0; i < take; ++i) {
			row[i] = fields[i];
		}
		state = stateOf(row, take).settings;
		engine.setTarget(state);
	}
};

OpsMurmuration* asMurmuration(void* storage) noexcept {
	return static_cast<OpsMurmuration*>(storage);
}

} // namespace

const device::AudioOps kAudioOps {
	.stateBytes = sizeof(OpsMurmuration),
	.stateAlign = alignof(OpsMurmuration),
	.construct = [](void* storage) { new (storage) OpsMurmuration {}; },
	.destruct = [](void* storage) { asMurmuration(storage)->~OpsMurmuration(); },
	.prepare = [](void* storage, double sampleRate, int) { asMurmuration(storage)->engine.prepare(sampleRate); },
	.reset = [](void* storage) { asMurmuration(storage)->engine.reset(); },
	.setFields =
	    [](void* storage, const float* fields, size_t fieldsPresent) {
		    asMurmuration(storage)->setFields(fields, fieldsPresent);
	    },
	.processStereo =
	    [](void* storage, float* left, float* right, int frames) {
		    asMurmuration(storage)->engine.processStereo(left, right, frames);
	    },
	.processMono = [](void* storage, float* mono, int frames) { asMurmuration(storage)->engine.processMono(mono, frames); },
};

} // namespace feathers::fx::murmuration
