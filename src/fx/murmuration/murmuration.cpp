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

#include "device/format_value.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <new>
#include <string>

// THE MURMURATION'S RENDER — per sample: the predator listens, the input goes into the buffer (unless Roost holds
// it), every bird reads the buffer — a grain at its own lag, pitch, pan and envelope, or a tap gliding after it — and
// the reads, normalised, are mixed with the dry. Every kTickSamples the flock moves. See `murmuration_types.h`.

namespace feathers::fx::murmuration {

namespace {

/// A 4-POINT HERMITE READ between b (at 0) and c (at 1), with a and d either side — cubic, through the samples, with
/// continuous slope. Linear interpolation dulled every pitched read and folded its top end back down (heard as lo-fi);
/// this keeps a pitched grain's top. At frac 0 it is b exactly, so an unpitched read is the sample.
[[nodiscard]] inline double hermite(double a, double b, double c, double d, double frac) noexcept {
	const double c1 = 0.5 * (c - a);
	const double c2 = a - 2.5 * b + 2.0 * c - 0.5 * d;
	const double c3 = 0.5 * (d - a) + 1.5 * (b - c);
	return ((c3 * frac + c2) * frac + c1) * frac + b;
}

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
	// **THE ONE ALLOCATION, SIZED FROM A CONSTANT.** The longest lag any grain can ask for is the longest octave-up
	// grain's read-ahead plus the full depth, or the full depth plus the half grain an octave-down one drifts back;
	// kBufferSeconds covers both.
	const auto frames = static_cast<size_t>(std::ceil(kBufferSeconds * sampleRate_)) + 4u;
	bufL_.assign(frames, 0.0f);
	bufR_.assign(frames, 0.0f);
	// THE RECIRCULATION LINE, sized from the longest step and a shifter window — never from a setting.
	const auto loopFrames = static_cast<size_t>(std::ceil((kMaxLoopSeconds + 2.0 * kShifterWindowSeconds) * sampleRate_)) + 4u;
	loopLineL_.assign(loopFrames, 0.0f);
	loopLineR_.assign(loopFrames, 0.0f);
	shifterWindow_ = std::max(2.0, kShifterWindowSeconds * sampleRate_);
	ratchetFade_ = std::max(1, static_cast<int>(std::lround(kRatchetFadeSeconds * sampleRate_)));
	heatDcStep_ = 1.0 - std::exp(-2.0 * 3.141592653589793 * kHeatDcHz / sampleRate_);
	// THE TWINS' LINES, sized from the lowest note any twin can take — never from a setting.
	twinLen_ = static_cast<size_t>(std::ceil(sampleRate_ / kTwinLowestHz)) + 4u;
	twinL_.assign(twinLen_ * static_cast<size_t>(kMaxBirds), 0.0f);
	twinR_.assign(twinLen_ * static_cast<size_t>(kMaxBirds), 0.0f);
	writtenHistory_.assign(loopFrames / static_cast<size_t>(kTickSamples) + 4u, 0.0);
	fastUp_ = stepFor(kOnsetFastSeconds, sampleRate_);
	onsetHighPassStep_ = 1.0 - std::exp(-2.0 * 3.141592653589793 * kOnsetHighPassHz / sampleRate_);
	fastDown_ = stepFor(0.020, sampleRate_);
	slowStep_ = stepFor(kOnsetSlowSeconds, sampleRate_);
	slowFall_ = stepFor(kOnsetSlowFallSeconds, sampleRate_);
	minHitSamples_ = static_cast<uint64_t>(std::max(1L, std::lround(kMinHitSeconds * sampleRate_)));
	tapGlide_ = 1.0 - std::exp(-1.0 / std::max(1.0, kTapGlideSeconds * sampleRate_));
	feedbackGlide_ = 1.0 - std::exp(-1.0 / std::max(1.0, kFeedbackGlideSeconds * sampleRate_));
	dampStep_ = 1.0 - std::exp(-1.0 / std::max(1.0, kLoopDampSeconds * sampleRate_));
	loopHighPassStep_ = 1.0 - std::exp(-2.0 * 3.141592653589793 * kLoopHighPassHz / sampleRate_);
	toneStep_ = 1.0 - std::exp(-2.0 * 3.141592653589793 * kToneCornerHz / sampleRate_);
	keptStep_ = 1.0 - std::exp(-static_cast<double>(kTickSamples) / std::max(1.0, kLoopMakeupSeconds * sampleRate_));
	coherenceStep_ = 1.0 - std::exp(-1.0 / std::max(1.0, kCoherenceSeconds * sampleRate_));
	loopRelease_ = std::exp(-1.0 / std::max(1.0, kLoopLimiterReleaseSeconds * sampleRate_));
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
	onsetLowL_ = onsetLowR_ = 0.0;
	armed_ = true;
	sinceHit_ = minHitSamples_; // a hit at the very first sample is allowed
	hits_ = 0;
	trigEdge_.reset();
	trigFires_ = 0;
	notes_.reset();
	strikes_ = 0;
	lastStrikeAt_ = 0;
	mix_.reset();
	distance_ = {};
	motion_ = {};
	motionOn_ = false;
	heatDc_ = {};
	grainCount_ = {};
	twinGrainOctaves_ = {};
	hp_.reset();
	latchHpWet();
	twins_ = {};
	twinFrom_ = twinTo_ = 0.0;
	std::fill(twinL_.begin(), twinL_.end(), 0.0f);
	std::fill(twinR_.begin(), twinR_.end(), 0.0f);
	twinHead_ = 0;
	twinClear_ = 0;
	agitation_ = 0.0f;
	feedback_ = 0.0;
	mixPower_ = 0.0;
	readPower_ = 0.0;
	coherence_ = 1.0;
	loopPeak_ = 0.0;
	loopL_ = loopR_ = 0.0;
	loopLowL_ = loopLowR_ = 0.0;
	toneLowL_ = toneLowR_ = 0.0;
	tickWritten_ = tickReturned_ = 0.0;
	keptLog_ = 0.0;
	makeup_ = 1.0;
	std::fill(writtenHistory_.begin(), writtenHistory_.end(), 0.0);
	historyHead_ = 0;
	std::fill(loopLineL_.begin(), loopLineL_.end(), 0.0f);
	std::fill(loopLineR_.begin(), loopLineR_.end(), 0.0f);
	loopHead_ = 0;
	loopSince_ = 0;
	pass_ = 0;
	passRatio_ = 1.0;
	shifterPhase_ = 0.0;
	sinceSound_ = UINT64_MAX / 2;
	seedFlock();
	respacePending_ = true;
}

void Murmuration::setTarget(const Settings& settings) noexcept {
	const bool newSeed = settings.seed != target_.seed;
	const bool newFlock = settings.flock != target_.flock;
	const bool newMode = settings.mode != target_.mode;
	target_ = settings;
	if (newSeed) {
		seedFlock(); // a different seed IS a different flock: it starts again from its own places
	}
	if (newFlock || newSeed || newMode) {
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
	grainRng_ = 0x85ebca6bu ^ (static_cast<uint32_t>(target_.seed) * 2246822519u);
	if (grainRng_ == 0) {
		grainRng_ = 1;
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
	tapsMode_ = target_.mode == static_cast<int>(Mode::Taps);
	// GRAINS: bird k is k/count of the way through its first grain, so the starts are evenly spread; each grain after
	// that begins when the bird's last one ends, at the Grain Size of that moment. The read head is where it would be
	// had the grain started on time: the start lag less what the pitch has already advanced it.
	for (int k = 0; k < birdCount_; ++k) {
		startGrain(k);
		Grain& g = grains_[static_cast<size_t>(k)];
		g.phase = static_cast<int>(static_cast<long>(g.length) * k / birdCount_);
		if (g.plain()) {
			g.startLag += (g.reversed ? -(1.0 + g.ratio) : (g.ratio - 1.0)) * static_cast<double>(g.phase);
		}
		else {
			// THE SAME RULE FOR A SWOOPED OR RATCHETED GRAIN: where it reads now is where a fresh one would start.
			const double advance = grainAdvance(g.ratio, g.bend, static_cast<double>(g.length),
			                                    static_cast<double>(ratchetPhase(g.ratchet, g.phase)));
			g.startLag += g.reversed ? -(advance + static_cast<double>(g.phase)) : advance - static_cast<double>(g.phase);
		}
		// TAPS start where their birds are: no glide in from somewhere else.
		Tap& t = taps_[static_cast<size_t>(k)];
		const Bird& b = birds_[static_cast<size_t>(k)];
		t.lag = tapDelaySeconds(b.pos[2], target_.depth) * sampleRate_;
		const PanGains pan = panGains(b.pos[0], target_.wingspan);
		t.gainL = pan.left;
		t.gainR = pan.right;
		const double far = distanceAmount(b.pos[2], target_.distance);
		t.distGain = distanceGain(far);
		t.distStep = distanceStep(far, sampleRate_);
	}
}

void Murmuration::startGrain(int bird) noexcept {
	const Bird& b = birds_[static_cast<size_t>(bird)];
	Grain& g = grains_[static_cast<size_t>(bird)];
	const PanGains pan = panGains(b.pos[0], target_.wingspan);
	g.gainL = pan.left;
	g.gainR = pan.right;
	g.x = b.pos[0];
	g.ratio = pitchRatio(b.pos[1], target_.altitude, target_.steps);
	// HARMONICS: this grain's own heat, from its bird's grain count (nothing at 0; the count moves on regardless, so
	// turning Harmonics up later heats the same grains the same way however long it sat at 0).
	const uint32_t n = grainCount_[static_cast<size_t>(bird)]++;
	g.heat = grainHeat(bird, n, target_.harmonics);
	// SIZE VAR: this grain's length strayed from Grain Size by its own draw, held to the knob's range (so the buffer
	// still covers it). At 0 the offset is exactly 0 and the length is Grain Size's, to the bit.
	const double sizeOffset = grainSizeOffset(bird, n, target_.grainVar);
	const double seconds = sizeOffset == 0.0 ? grainSeconds(target_.grainSize)
	                                         : grainSeconds(static_cast<float>(static_cast<double>(target_.grainSize) + sizeOffset));
	// TWIN VAR: this grain retunes its bird's twin, from the next tick (`advanceTwin` glides it there).
	twinGrainOctaves_[static_cast<size_t>(bird)] = grainTwinOffset(bird, n, target_.twinVar);
	g.length = std::max(2, static_cast<int>(std::lround(seconds * sampleRate_)));
	// THE LAG IS A WHOLE NUMBER OF SAMPLES: at the centre (ratio 1, lag 0) every read lands on the newest sample exactly,
	// which is what makes a gathered flock the input itself.
	// REVERSE: a share of grains, drawn from the grains' own stream (nothing is drawn at 0). A reversed grain starts at its
	// bird's depth and reads back into the past at its pitch while the buffer moves on: its lag grows by (1 + ratio) a
	// sample. A forward grain starts its read-ahead back and closes on the newest sample.
	g.reversed = false;
	if (target_.reverse > 0.0f) {
		grainRng_ ^= grainRng_ << 13;
		grainRng_ ^= grainRng_ >> 17;
		grainRng_ ^= grainRng_ << 5;
		g.reversed = static_cast<double>(grainRng_) / 4294967296.0 < static_cast<double>(target_.reverse);
	}
	// SWOOP AND RATCHET: the grain's own bend and stutter, from its draw (nothing at 0).
	g.bend = grainSwoop(bird, n, target_.swoop, g.ratio);
	g.ratchet = grainRatchet(bird, n, target_.ratchet, g.length);
	if (g.bend != 0.0 && !g.reversed) {
		// A SWOOPED FORWARD GRAIN starts as far back as its bend needs, so its head never overtakes the write head.
		// ROUNDED UP: to the nearest, a fractional read-ahead could leave it a fraction of a sample in the future.
		g.startLag = std::ceil(tapDelaySeconds(b.pos[2], target_.depth) * sampleRate_ +
		                       swoopReadAhead(g.ratio, g.bend, static_cast<double>(g.length)));
	}
	else {
		g.startLag = g.reversed ? std::round(tapDelaySeconds(b.pos[2], target_.depth) * sampleRate_)
		                        : std::round(delaySeconds(b.pos[1], b.pos[2], target_.depth, target_.altitude, seconds,
		                                                  target_.steps) * sampleRate_);
	}
	g.phase = 0;
	const double far = distanceAmount(b.pos[2], target_.distance);
	g.distGain = distanceGain(far);
	g.distStep = distanceStep(far, sampleRate_);
}

float Murmuration::readAt(const std::vector<float>& buf, double lag) const noexcept {
	// LAG 0 IS THE NEWEST SAMPLE, the one just behind the write head, so a lag of L samples is the input L samples
	// ago exactly. Fractional lags interpolate on a 4-point Hermite (`hermite`).
	const size_t n = buf.size();
	const double size = static_cast<double>(n);
	double pos = static_cast<double>(writeHead_) - 1.0 - lag;
	pos -= std::floor(pos / size) * size;
	size_t i0 = static_cast<size_t>(pos);
	if (i0 >= n) {
		i0 = 0;
	}
	const double frac = pos - static_cast<double>(i0);
	if (frac == 0.0) {
		return buf[i0];
	}
	const size_t im = i0 == 0 ? n - 1 : i0 - 1;
	const size_t i1 = i0 + 1 < n ? i0 + 1 : 0;
	const size_t i2 = i1 + 1 < n ? i1 + 1 : 0;
	return static_cast<float>(hermite(buf[im], buf[i0], buf[i1], buf[i2], frac));
}

double Murmuration::lineAt(const std::vector<float>& line, double lag) const noexcept {
	// LAG 0 IS THE NEWEST SAMPLE, as in the buffer; fractional lags interpolate on the same 4-point Hermite.
	const size_t n = line.size();
	const double size = static_cast<double>(n);
	double pos = static_cast<double>(loopHead_) - 1.0 - lag;
	pos -= std::floor(pos / size) * size;
	size_t i0 = static_cast<size_t>(pos);
	if (i0 >= n) {
		i0 = 0;
	}
	const double frac = pos - static_cast<double>(i0);
	if (frac == 0.0) {
		return line[i0];
	}
	const size_t im = i0 == 0 ? n - 1 : i0 - 1;
	const size_t i1 = i0 + 1 < n ? i0 + 1 : 0;
	const size_t i2 = i1 + 1 < n ? i1 + 1 : 0;
	return hermite(line[im], line[i0], line[i1], line[i2], frac);
}

double Murmuration::loopRead(const std::vector<float>& line) const noexcept {
	const double step = static_cast<double>(loopLength_) - 1.0; // the cloud of one step ago
	if (passRatio_ == 1.0) {
		return lineAt(line, step); // NO SHIFT: the plain read — Linger exactly as it was before the arp
	}
	// THE TWO-HEAD SHIFTER: heads half a window apart, swept by the phase, crossfaded on sin² (their weights sum to one).
	const double a = shifterPhase_;
	const double b = a + 0.5 - std::floor(a + 0.5);
	const double wa = std::sin(3.141592653589793 * a);
	const double wb = std::sin(3.141592653589793 * b);
	return wa * wa * lineAt(line, step + a * shifterWindow_) + wb * wb * lineAt(line, step + b * shifterWindow_);
}

void Murmuration::scatter() noexcept {
	// THE PREDATOR STRIKES: every bird is thrown outward from the flock's centre (a bird AT the centre, in a direction
	// drawn from the stream), as far as Reaction says. The kick is a velocity; the spring brings it home over Regroup.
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
	const float kick = std::clamp(target_.reaction, 0.0f, 1.0f) * kScatterReach * omega * kEuler;
	// THE ARP STARTS AGAIN AT ITS ROOT on every hit, so each hit's lingering cloud climbs from where it was played. The
	// passes' timing runs on (a synced step stays on its grid).
	pass_ = 0;
	passRatio_ = std::exp2(arpShift(target_.arpKind, arpValueNow(), 0) / 12.0);
	std::array<std::array<float, 3>, kMaxBirds> kicks {};
	std::array<float, 3> mean {};
	for (int k = 0; k < birdCount_; ++k) {
		const Bird& b = birds_[static_cast<size_t>(k)];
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
				kicks[static_cast<size_t>(k)][a] = kick * dir[a] / len;
				mean[a] += kicks[static_cast<size_t>(k)][a];
			}
		}
	}
	// THE FLOCK BURSTS, IT DOES NOT LURCH: the kicks' mean is taken out, so the birds fan out round where the flock is
	// and the flock as a whole is not thrown anywhere. The stream's share of each direction did not cancel — a gathered
	// flock's kicks are all stream — and every hit threw the whole cloud a little to one side (heard as a stereo lurch).
	for (float& m : mean) {
		m /= static_cast<float>(birdCount_);
	}
	for (int k = 0; k < birdCount_; ++k) {
		for (size_t a = 0; a < 3; ++a) {
			birds_[static_cast<size_t>(k)].vel[a] += kicks[static_cast<size_t>(k)][a] - mean[a];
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
		agitation_ = 0.0f;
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
	measureAgitation();
}

void Murmuration::advanceMotion() noexcept {
	// ONE TICK OF EVERY BIRD'S MOTION: each LFO moves on at its own rate, and what it does at the tick's end is worked out
	// once — the samples between glide to it. At amount 0 nothing is done at all.
	const int kind = std::clamp(target_.motionKind, 0, static_cast<int>(kMotionKinds) - 1);
	const MotionShape shape = motionShape(static_cast<double>(target_.motionValue[static_cast<size_t>(kind)]));
	// DEPTH SCALES EVERY BIRD'S MOVEMENT; at 0 nothing moves, exactly as at a still coordinate.
	const double depth = shape.depth * static_cast<double>(std::clamp(target_.motionDepth, 0.0f, 1.0f));
	motionOn_ = depth > 0.0;
	motionZone_ = static_cast<MotionKind>(kind);
	// VIBRATO KEEPS THE PLAIN SINE: a squared wave's steep crossing would be a pitch jump, not a waver.
	const double waveShape = motionZone_ == MotionKind::Vibrato ? 1.0 : shape.shape;
	if (!motionOn_) {
		return;
	}
	const double hz = std::exp2(std::clamp(static_cast<double>(target_.motionRate), kMotionRateLog2Min, kMotionRateLog2Max));
	const double tickSeconds = static_cast<double>(kTickSamples) / sampleRate_;
	for (int k = 0; k < birdCount_; ++k) {
		MotionState& m = motion_[static_cast<size_t>(k)];
		const BirdMotion bm = birdMotion(k, shape);
		const double f = hz * bm.rate;
		m.phase += f * tickSeconds;
		m.phase -= std::floor(m.phase);
		const double sv = shapedWave(std::sin(6.283185307179586 * (m.phase + bm.phase)), waveShape);
		m.from = m.to;
		m.to = motionEffect(motionZone_, sv, depth * bm.depth);
		// VIBRATO'S SWING: a head rocking by A samples at f Hz moves at up to 2πfA samples a second, a pitch of
		// 1 ± 2πfA/sr — so ±kVibratoSemitones asks A = (2^(V/12) - 1)·sr / (2πf).
		m.lagScale = (std::exp2(kVibratoSemitones / 12.0) - 1.0) * sampleRate_ / (6.283185307179586 * std::max(f, 0.01));
		// GLINT: the bird's distance amount pushed further, so its filter's step and gain at the tick's end.
		const double far = std::min(1.0, distanceAmount(birds_[static_cast<size_t>(k)].pos[2], target_.distance) + m.to.glint);
		m.distFrom = m.distTo;
		m.gainFrom = m.gainTo;
		m.distTo = distanceStep(far, sampleRate_);
		m.gainTo = distanceGain(far);
	}
}

void Murmuration::latchHpWet() noexcept {
	// HP WET, LATCHED ON THE TICK (the house's discipline: the device's own control grid). Off at the bottom; a filter
	// going off holds no past, so it comes back in clean.
	const double log2Hz = std::clamp(static_cast<double>(target_.hpWet), fx::kWetHighpassLog2Min, fx::kWetHighpassLog2Max);
	const bool on = log2Hz > fx::kWetHighpassLog2Min;
	if (!on && hp_.on()) {
		hp_.reset();
	}
	hp_.set(fx::highpassAt(on, std::exp2(log2Hz), sampleRate_, kHpNyquistFraction));
	subThru_ = target_.subThru;
}

void Murmuration::advanceTwin() noexcept {
	// ONE TICK OF THE TWINS: the amount and every bird's note at the tick's end. A twin coming in from 0 starts on its
	// note rather than gliding from wherever it last was.
	const bool wasOff = twinTo_ == 0.0;
	twinFrom_ = twinTo_;
	twinTo_ = static_cast<double>(std::clamp(target_.twin, 0.0f, 1.0f));
	if (twinTo_ == 0.0) {
		if (!wasOff) {
			twinClear_ = twinLen_; // it is going out: its lines are written silent behind it
		}
		return;
	}
	twinClear_ = 0;
	const double longest = static_cast<double>(twinLen_ - 3);
	// EVERY BIRD, NOT ONLY THE FLOCK'S: a bird the Flock knob adds comes in on its own note.
	for (int k = 0; k < kMaxBirds; ++k) {
		TwinState& t = twins_[static_cast<size_t>(k)];
		t.delayFrom = t.delayTo;
		t.delayFromR = t.delayToR;
		// TWIN VAR: the bird's current grain's retuning (Grains only — a tap has no grains — and exactly 0 at Twin Var 0).
		const double grainOct = tapsMode_ ? 0.0 : twinGrainOctaves_[static_cast<size_t>(k)];
		const float note = twinNoteLog2(target_.twinKey, target_.twinPitch, noteSemitones_, target_.twinSemis);
		const double hz = grainOct == 0.0 ? twinHz(k, note, target_.twinSpread)
		                                  : twinHz(k, note, target_.twinSpread) * std::exp2(grainOct);
		t.delayTo = std::clamp(sampleRate_ / hz, 2.0, longest);
		t.delayToR = std::clamp(sampleRate_ / (hz * std::exp2(twinStereoOctaves(k, target_.twinSpread, twinTo_))), 2.0, longest);
		if (wasOff) {
			t.delayFrom = t.delayTo;
			t.delayFromR = t.delayToR;
		}
	}
}

double Murmuration::twinned(std::vector<float>& line, int bird, double x, double t, double delay) noexcept {
	// THE COMB: what the twin sang `delay` samples ago (read between samples, so the note is any note), fed back with
	// the bird's read; heard as the read crossfaded into the comb's power-held output.
	const size_t base = static_cast<size_t>(bird) * twinLen_;
	const double back = static_cast<double>(twinHead_) - delay + static_cast<double>(twinLen_);
	const auto i0 = static_cast<size_t>(back);
	const double frac = back - static_cast<double>(i0);
	const size_t a = i0 % twinLen_;
	const size_t b = (a + 1) % twinLen_;
	const double past = static_cast<double>(line[base + a]) + (static_cast<double>(line[base + b]) - line[base + a]) * frac;
	const double g = twinFeedback(t);
	const double y = x + g * past;
	const float written = std::fabs(y) < static_cast<double>(kFeedbackFloor) ? 0.0f : static_cast<float>(y);
	line[base + twinHead_] = written;
	if (written != 0.0f) {
		sinceSound_ = 0; // the twin is still ringing: there is sound to come
	}
	return x + t * (twinNorm(g) * y - x);
}

double Murmuration::grainLag(const Grain& g) noexcept {
	const auto p = static_cast<double>(g.phase);
	if (g.plain()) {
		return g.reversed ? g.startLag + (1.0 + g.ratio) * p : g.startLag - (g.ratio - 1.0) * p;
	}
	const double advance = grainAdvance(g.ratio, g.bend, static_cast<double>(g.length),
	                                    static_cast<double>(ratchetPhase(g.ratchet, g.phase)));
	// NEVER THE FUTURE: a grain laid out mid-life (`respace`) is placed where a fresh one would read, and a bend that
	// climbs after that could gain a fraction more than the start allowed for — the newest sample is as near as it gets.
	return std::max(0.0, g.reversed ? g.startLag + p + advance : g.startLag + p - advance);
}

Murmuration::MotionNow Murmuration::motionNow(int bird) const noexcept {
	MotionNow now;
	if (!motionOn_) {
		return now;
	}
	const MotionState& m = motion_[static_cast<size_t>(bird)];
	// WHERE IN THE TICK THIS SAMPLE IS: the tick ran at its first sample, so the glide reaches `to` at its last.
	const double u = static_cast<double>(sampleCount_ % static_cast<uint64_t>(kTickSamples) + 1) / kTickSamples;
	const auto glide = [u](double a, double b) { return a + (b - a) * u; };
	now.amp = glide(m.from.amp, m.to.amp);
	now.lag = glide(m.from.lagCycles, m.to.lagCycles) * m.lagScale;
	now.pan = glide(m.from.pan, m.to.pan);
	if (motionZone_ == MotionKind::Glint) {
		now.glint = true;
		now.distStep = glide(m.distFrom, m.distTo);
		now.distGain = glide(m.gainFrom, m.gainTo);
	}
	return now;
}

void Murmuration::measureAgitation() noexcept {
	// HOW UNSETTLED THE FLOCK IS — the birds' RMS distance from home — which is what Linger's feedback follows.
	double sum = 0.0;
	for (int k = 0; k < birdCount_; ++k) {
		for (const float p : birds_[static_cast<size_t>(k)].pos) {
			sum += static_cast<double>(p) * static_cast<double>(p);
		}
	}
	agitation_ = agitationOf(static_cast<float>(std::sqrt(sum / static_cast<double>(birdCount_))));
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
	// THE TRIG, ONE COMPARE A BLOCK; ITS STRIKE on the block's first sample. The notes due in this call, each on its sample.
	bool trigStrike = trigEdge_.step(target_.trig);
	if (trigStrike) {
		++trigFires_;
	}
	notes_.begin();
	// THE LOOP'S STEP for this block: Rate, or the synced division of the host's beat; clamped to the line.
	const double stepSeconds = loopSeconds(target_.sync, target_.rate, secondsPerBeat_);
	loopLength_ = std::clamp(static_cast<size_t>(std::lround(stepSeconds * sampleRate_)), size_t { 2 },
	                         loopLineL_.size() - static_cast<size_t>(std::ceil(2.0 * shifterWindow_)) - 2u);
	if (pass_ == 0 && loopSince_ == 0) {
		passRatio_ = std::exp2(arpShift(target_.arpKind, arpValueNow(), 0) / 12.0);
	}
	for (int i = 0; i < frames; ++i) {
		float xl = left[i];
		float xr = mono ? xl : right[i];
		if (!std::isfinite(xl)) {
			xl = 0.0f;
		}
		if (!std::isfinite(xr)) {
			xr = 0.0f;
		}

		// THE FLOCK MOVES ON THE FIXED GRID — and the written power's history takes its entry for this tick.
		if (sampleCount_ % static_cast<uint64_t>(kTickSamples) == 0) {
			tick();
			advanceMotion();
			advanceTwin();
			latchHpWet();
			// THE MAKE-UP'S MEASURE: this tick's returned energy against the energy written one pass before it. A tick
			// with too little of either says nothing and leaves the estimate where it was.
			const size_t back = std::min(writtenHistory_.size() - 1, loopLength_ / static_cast<size_t>(kTickSamples));
			const double passAgo = writtenHistory_[(historyHead_ + writtenHistory_.size() - back + 1) % writtenHistory_.size()];
			if (passAgo > 1.0e-14 && tickReturned_ > 1.0e-14) {
				keptLog_ += (std::log(tickReturned_ / passAgo) - keptLog_) * keptStep_;
			}
			makeup_ = loopMakeup(keptLog_);
			historyHead_ = (historyHead_ + 1) % writtenHistory_.size();
			writtenHistory_[historyHead_] = tickWritten_;
			tickWritten_ = 0.0;
			tickReturned_ = 0.0;
		}

		// LINGER: the feedback glides after the flock's agitation (exactly 0 for a settled flock, where it is put out),
		// and the cloud of kLoopSeconds ago, damped, is written back with the input.
		const double fbTarget = feedbackFor(target_.linger, agitation_);
		feedback_ += (fbTarget - feedback_) * feedbackGlide_;
		if (fbTarget == 0.0 && feedback_ < 1.0e-9) {
			feedback_ = 0.0;
		}
		loopL_ += (loopRead(loopLineL_) - loopL_) * dampStep_;
		loopR_ += ((mono ? loopRead(loopLineL_) : loopRead(loopLineR_)) - loopR_) * dampStep_;
		// THE HIGH-PASS: the loop's low end followed and taken away, so nothing below kLoopHighPassHz recirculates.
		loopLowL_ += (loopL_ - loopLowL_) * loopHighPassStep_;
		loopLowR_ += (loopR_ - loopLowR_) * loopHighPassStep_;
		if (std::fabs(loopLowL_) < 1.0e-12) {
			loopLowL_ = 0.0;
		}
		if (std::fabs(loopLowR_) < 1.0e-12) {
			loopLowR_ = 0.0;
		}
		// THE MAKE-UP: the return brought back to the power that was written a pass before it (followed slowly, so the
		// ratio is the loop's own gain, not one moment's), only while something is fed back at all.
		tickReturned_ += (loopL_ - loopLowL_) * (loopL_ - loopLowL_);
		const double fedL = (loopL_ - loopLowL_) * makeup_;
		const double fedR = (loopR_ - loopLowR_) * makeup_;
		if (std::fabs(loopL_) < 1.0e-12) {
			loopL_ = 0.0; // a damped loop decaying toward silence lands ON it, not in the denormals
		}
		if (std::fabs(loopR_) < 1.0e-12) {
			loopR_ = 0.0;
		}
		const auto fedBack = [](double v) {
			return std::fabs(v) < static_cast<double>(kFeedbackFloor) ? 0.0f : static_cast<float>(v);
		};
		// THE LIMITER: the fed-back cloud held under kLoopCeiling, whatever the coherence estimate missed.
		loopPeak_ = std::max(std::max(std::fabs(fedL), std::fabs(fedR)), loopPeak_ * loopRelease_);
		const double limit = loopPeak_ > kLoopCeiling ? kLoopCeiling / loopPeak_ : 1.0;
		// REGEN: the same return at a constant gain, held with Linger's to the pair's cap together, through Tone's tilt.
		const LoopGains gains = loopGains(feedback_, target_.regen);
		const double regen = gains.regen;
		const double tilt = toneTilt(target_.tone);
		toneLowL_ += (fedL - toneLowL_) * toneStep_;
		toneLowR_ += (fedR - toneLowR_) * toneStep_;
		if (std::fabs(toneLowL_) < 1.0e-12) {
			toneLowL_ = 0.0;
		}
		if (std::fabs(toneLowR_) < 1.0e-12) {
			toneLowR_ = 0.0;
		}
		const double echoL = regen > 0.0 ? regen * limit * tilted(fedL, toneLowL_, tilt) : 0.0;
		const double echoR = regen > 0.0 ? regen * limit * tilted(fedR, toneLowR_, tilt) : 0.0;

		// THE PREDATOR LISTENS to max(|L|, |R|) of the input — and of Regen's echo too while Startle is on, so a loud echo
		// startles the flock again — fast against slow, armed, not within kMinHitSeconds of the last. (Linger's return
		// never reaches it: Linger keeps a cloud alive; only Regen is an echo of what was played.)
		const double heardL = target_.startle ? echoL : 0.0;
		const double heardR = target_.startle ? (mono ? echoL : echoR) : 0.0;
		const double hearL = static_cast<double>(xl) + heardL;
		const double hearR = static_cast<double>(xr) + heardR;
		onsetLowL_ += (hearL - onsetLowL_) * onsetHighPassStep_;
		onsetLowR_ += (hearR - onsetLowR_) * onsetHighPassStep_;
		if (std::fabs(onsetLowL_) < 1.0e-12) {
			onsetLowL_ = 0.0;
		}
		if (std::fabs(onsetLowR_) < 1.0e-12) {
			onsetLowR_ = 0.0;
		}
		const float level = static_cast<float>(std::max(std::fabs(hearL - onsetLowL_), std::fabs(hearR - onsetLowR_)));
		onsetFast_ = floored(onsetFast_ + (level - onsetFast_) * (level > onsetFast_ ? fastUp_ : fastDown_));
		onsetSlow_ = floored(onsetSlow_ + (onsetFast_ - onsetSlow_) * (onsetFast_ > onsetSlow_ ? slowStep_ : slowFall_));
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
		// A TRIG'S RISE OR A PLAYED NOTE STARTLES THE FLOCK AS A HIT DOES — a trigger asks, so it is no hit the predator heard:
		// the predator stays armed, and several on one sample are one strike, as a chord is one hit.
		const bool noteStrike = notes_.dueAt(i) > 0 && target_.notes;
		if (trigStrike || noteStrike) {
			trigStrike = false;
			++hits_;
			++strikes_;
			lastStrikeAt_ = sampleCount_;
			scatter();
		}

		const bool fed = gains.linger > 0.0 || regen > 0.0;
		// WHAT WAS WRITTEN, followed for the make-up: the buffer's whole input, the fed-back part included.
		{
			const double wl = static_cast<double>(xl) + (fed ? gains.linger * limit * fedL + echoL : 0.0);
			tickWritten_ += wl * wl;
		}
		const float writeL = fed ? fedBack(static_cast<double>(xl) + gains.linger * limit * fedL + echoL) : xl;
		const float writeR = mono ? writeL : (fed ? fedBack(static_cast<double>(xr) + gains.linger * limit * fedR + echoR) : xr);

		// THE BUFFER: written unless Roost holds it.
		if (!roost) {
			if (writeL != 0.0f || writeR != 0.0f) {
				sinceSound_ = 0;
			}
			else {
				++sinceSound_;
			}
			bufL_[writeHead_] = writeL;
			bufR_[writeHead_] = writeR;
			if (++writeHead_ >= bufL_.size()) {
				writeHead_ = 0;
			}
		}

		// THE TWINS AT THIS SAMPLE: the amount glided across the tick (as Motion is), or none at all.
		const double tickU = static_cast<double>(sampleCount_ % static_cast<uint64_t>(kTickSamples) + 1) / kTickSamples;
		const bool twinOn = twinFrom_ > 0.0 || twinTo_ > 0.0;
		const double twinAmt = twinFrom_ + (twinTo_ - twinFrom_) * tickU;
		const auto twinDelay = [&](int k) {
			const TwinState& t = twins_[static_cast<size_t>(k)];
			return t.delayFrom + (t.delayTo - t.delayFrom) * tickU;
		};
		const auto twinDelayR = [&](int k) {
			const TwinState& t = twins_[static_cast<size_t>(k)];
			return t.delayFromR + (t.delayToR - t.delayFromR) * tickU;
		};

		double wetL = 0.0;
		double wetR = 0.0;
		// THE COHERENCE IS MEASURED ON THE LEFT CHANNEL'S READS BEFORE PAN: pan does not change how alike two reads are,
		// and the left alone is what the mono road has — so the mono road is the stereo road's left, sample for sample
		// (measured: pooling both panned channels let the two roads' boosts differ).
		double readsPower = 0.0; ///< the windows' mean of the left reads' own power
		double plainMix = 0.0;   ///< the windows' mix of the left reads, unpanned
		// WHAT LINGER'S LOOP TAKES: the same reads before Distance AND BEFORE PAN — both colour what is heard, and fed
		// round the loop each would compound. Measured: Distance cost a full-Linger tail 7 dB in its first second; the
		// balance pan cost each channel ~1.2 dB a pass at the default Wingspan, so even a Regen past unity died at
		// -15 dB a second. Every bird pans what it reads on the next pass anyway.
		double loopWetL = 0.0;
		double loopWetR = 0.0;
		if (tapsMode_) {
			// THE TAPS: each read head and pan glide toward where its bird is — the glide is the Doppler bend — and the
			// reads are averaged. A tap that has arrived (within a billionth of a sample, of unity) is put exactly there,
			// so a gathered flock reads the newest sample exactly.
			for (int k = 0; k < birdCount_; ++k) {
				Tap& t = taps_[static_cast<size_t>(k)];
				const Bird& b = birds_[static_cast<size_t>(k)];
				const MotionNow mo = motionNow(k);
				const double lagTarget = tapDelaySeconds(b.pos[2], target_.depth) * sampleRate_;
				const PanGains pan = panGains(b.pos[0] + static_cast<float>(mo.pan), target_.wingspan);
				t.lag += (lagTarget - t.lag) * tapGlide_;
				t.gainL += (pan.left - t.gainL) * tapGlide_;
				t.gainR += (pan.right - t.gainR) * tapGlide_;
				if (std::fabs(t.lag - lagTarget) < 1.0e-9) {
					t.lag = lagTarget;
				}
				if (std::fabs(t.gainL - pan.left) < 1.0e-9) {
					t.gainL = pan.left;
				}
				if (std::fabs(t.gainR - pan.right) < 1.0e-9) {
					t.gainR = pan.right;
				}
				// DISTANCE glides with the tap: further back is quieter and darker.
				const double far = distanceAmount(b.pos[2], target_.distance);
				t.distGain += (distanceGain(far) - t.distGain) * tapGlide_;
				t.distStep += (distanceStep(far, sampleRate_) - t.distStep) * tapGlide_;
				if (std::fabs(t.distGain - distanceGain(far)) < 1.0e-9) {
					t.distGain = distanceGain(far);
				}
				if (std::fabs(t.distStep - distanceStep(far, sampleRate_)) < 1.0e-9) {
					t.distStep = distanceStep(far, sampleRate_);
				}
				// MOTION on the tap: its read head rocked (Vibrato), its filter swept (Glint), its level moved (Tremolo,
				// Flutter) — what is heard; the loop takes the plain read.
				const double readLag = t.lag + mo.lag;
				const double step = mo.glint ? mo.distStep : t.distStep;
				const double gain = (mo.glint ? mo.distGain : t.distGain) * mo.amp;
				DistanceState& d = distance_[static_cast<size_t>(k)];
				const double xlRead = readAt(bufL_, readLag);
				d.l = step >= 1.0 ? xlRead : d.l + (xlRead - d.l) * step; // step 1 IS the read, exactly
				// TWIN on the tap: what is heard rings through the bird's comb; the loop takes the plain read.
				const double delay = twinOn ? twinDelay(k) : 0.0;
				wetL += t.gainL * gain * (twinOn ? twinned(twinL_, k, d.l, twinAmt, delay) : d.l);
				loopWetL += xlRead;
				plainMix += xlRead;
				readsPower += xlRead * xlRead;
				if (!mono) {
					const double xr2 = readAt(bufR_, readLag);
					d.r = step >= 1.0 ? xr2 : d.r + (xr2 - d.r) * step;
					wetR += t.gainR * gain * (twinOn ? twinned(twinR_, k, d.r, twinAmt, twinDelayR(k)) : d.r);
					loopWetR += xr2;
				}
			}
			wetL /= static_cast<double>(birdCount_);
			wetR /= static_cast<double>(birdCount_);
			loopWetL /= static_cast<double>(birdCount_);
			loopWetR /= static_cast<double>(birdCount_);
			plainMix /= static_cast<double>(birdCount_);
			readsPower /= static_cast<double>(birdCount_);
		}
		else {
			// THE GRAINS. A bird's next grain starts when its last one ends; its read head moves toward the newest sample
			// at (ratio - 1) samples per sample. The sum is NORMALISED BY THE WINDOWS' OWN SUM, so any Envelope and any
			// Grain Size keep the cloud at the level of what it reads — and a moment where every window is near zero
			// (never, with the starts spread, but a guard costs nothing) fades rather than divides by nothing.
			double windows = 0.0;
			for (int k = 0; k < birdCount_; ++k) {
				Grain& g = grains_[static_cast<size_t>(k)];
				if (g.phase >= g.length) {
					startGrain(k);
				}
				const MotionNow mo = motionNow(k);
				const double lag = grainLag(g) + mo.lag;
				const double w = grainEnvelope(static_cast<double>(g.phase) / static_cast<double>(g.length), target_.envelope);
				windows += w;
				// DISTANCE: the bird's read through its own one-pole, at its own gain (both exactly 1 at home).
				// MOTION on the grain: Swirl moves its pan, Glint its filter, Tremolo and Flutter its level.
				const PanGains swirled = mo.pan != 0.0 ? panGains(g.x + static_cast<float>(mo.pan), target_.wingspan)
				                                       : PanGains { g.gainL, g.gainR };
				const double step = mo.glint ? mo.distStep : g.distStep;
				const double gain = (mo.glint ? mo.distGain : g.distGain) * mo.amp;
				DistanceState& d = distance_[static_cast<size_t>(k)];
				// RATCHET'S SEAMS: the read faded at each repeat's edges (1 everywhere for a plain grain).
				const double seam = g.plain() ? 1.0 : ratchetFade(g.ratchet, g.phase, ratchetFade_);
				const double xlRead = seam * readAt(bufL_, lag);
				// HARMONICS on the grain: what is heard is the read through the grain's saturator, DC-blocked; the
				// loop and the coherence take the plain read.
				const bool hot = g.heat.drive > 0.0;
				HeatDc& dc = heatDc_[static_cast<size_t>(k)];
				if (!hot) {
					dc = {};
				}
				const auto heated = [&](double x, double& low) {
					const double y = g.heat.makeup * heatShape(g.heat, x);
					low += (y - low) * heatDcStep_;
					return y - low;
				};
				const double heardL = hot ? heated(xlRead, dc.l) : xlRead;
				d.l = step >= 1.0 ? heardL : d.l + (heardL - d.l) * step; // step 1 IS the read, exactly
				// TWIN on the grain: the windowed read rings through the bird's comb, so the twin sings on across the
				// bird's grains rather than being cut with each one. The loop takes the plain read.
				const double delay = twinOn ? twinDelay(k) : 0.0;
				wetL += swirled.left * gain * (twinOn ? twinned(twinL_, k, w * d.l, twinAmt, delay) : w * d.l);
				loopWetL += w * xlRead;
				plainMix += w * xlRead;
				readsPower += w * xlRead * xlRead;
				if (!mono) {
					const double xr2 = seam * readAt(bufR_, lag);
					const double heardR = hot ? heated(xr2, dc.r) : xr2;
					d.r = step >= 1.0 ? heardR : d.r + (heardR - d.r) * step;
					wetR += swirled.right * gain * (twinOn ? twinned(twinR_, k, w * d.r, twinAmt, twinDelayR(k)) : w * d.r);
					loopWetR += w * xr2;
				}
				++g.phase;
			}
			const double norm = 1.0 / std::max(windows, kMinWindowSum);
			wetL *= norm;
			wetR *= norm;
			loopWetL *= norm;
			loopWetR *= norm;
			plainMix *= norm;
			readsPower *= norm;
		}
		// THE TWINS' HEAD moves on; a twin gone out writes its lines silent behind it, once round.
		if (twinOn || twinClear_ > 0) {
			if (!twinOn) {
				for (int k = 0; k < kMaxBirds; ++k) {
					twinL_[static_cast<size_t>(k) * twinLen_ + twinHead_] = 0.0f;
					twinR_[static_cast<size_t>(k) * twinLen_ + twinHead_] = 0.0f;
				}
				--twinClear_;
			}
			if (++twinHead_ >= twinLen_) {
				twinHead_ = 0;
			}
		}
		// THE COHERENCE, MEASURED: the mix's power against the reads' own, followed; its root is what the mix lost to the
		// reads disagreeing, and dividing by it keeps the cloud at the reads' level. Held through silence.
		mixPower_ += (plainMix * plainMix - mixPower_) * coherenceStep_;
		readPower_ += (readsPower - readPower_) * coherenceStep_;
		if (readPower_ < 1.0e-30) {
			mixPower_ = readPower_ = 0.0;
		}
		else {
			coherence_ = coherenceFrom(mixPower_, readPower_);
		}
		wetL /= coherence_;
		wetR /= coherence_;
		loopWetL /= coherence_;
		loopWetR /= coherence_;

		// THE RECIRCULATION LINE takes this sample's cloud, before Distance; it comes back one step from now.
		loopLineL_[loopHead_] = std::fabs(loopWetL) < static_cast<double>(kFeedbackFloor) ? 0.0f : static_cast<float>(loopWetL);
		loopLineR_[loopHead_] = mono ? loopLineL_[loopHead_]
		                             : (std::fabs(loopWetR) < static_cast<double>(kFeedbackFloor) ? 0.0f : static_cast<float>(loopWetR));
		if (loopLineL_[loopHead_] != 0.0f || loopLineR_[loopHead_] != 0.0f) {
			sinceSound_ = 0; // the line holds sound that will come back into the buffer
		}
		if (++loopHead_ >= loopLineL_.size()) {
			loopHead_ = 0;
		}
		// THE PASS: every step's worth of samples the arp moves to its next note, and the shifter's phase sweeps at the
		// rate this pass's ratio asks (a head reading faster than the line fills closes on it by ratio-1 per sample).
		if (passRatio_ != 1.0) {
			shifterPhase_ -= (passRatio_ - 1.0) / shifterWindow_;
			shifterPhase_ -= std::floor(shifterPhase_);
		}
		if (++loopSince_ >= loopLength_) {
			loopSince_ = 0;
			++pass_;
			passRatio_ = std::exp2(arpShift(target_.arpKind, arpValueNow(), pass_) / 12.0);
		}
		const float m = mix_.next();
		// HP WET, AFTER THE EFFECT AND BEFORE MIX, and the crossover's split of the dry (`fx/wet_highpass.h`): while any wet
		// is in the mix its whole takes the raw dry's place, so the two are in one phase and nothing cancels round the
		// corner (Sub Thru on or off); Sub Thru adds its low to the wet. At Mix 0 the raw dry, to the bit.
		double dryL = xl;
		double dryR = xr;
		if (hp_.on()) {
			wetL = static_cast<double>(hp_.wet(0, static_cast<float>(wetL)));
			const fx::WetHighpass::Split spL = hp_.split(0, xl);
			wetL += subThru_ ? static_cast<double>(spL.low) : 0.0;
			dryL = m > 0.0f ? static_cast<double>(spL.whole) : dryL;
			if (!mono) {
				wetR = static_cast<double>(hp_.wet(1, static_cast<float>(wetR)));
				const fx::WetHighpass::Split spR = hp_.split(1, xr);
				wetR += subThru_ ? static_cast<double>(spR.low) : 0.0;
				dryR = m > 0.0f ? static_cast<double>(spR.whole) : dryR;
			}
		}
		left[i] = static_cast<float>((1.0 - m) * dryL + m * wetL);
		if (!mono) {
			right[i] = static_cast<float>((1.0 - m) * dryR + m * wetR);
		}
		++sampleCount_;
	}
	notes_.end(frames);
	publish();
}

void Murmuration::publish() noexcept {
	if (sink_.publish == nullptr) {
		return;
	}
	std::array<float, static_cast<size_t>(Reading::kCount)> v {};
	v[static_cast<size_t>(Reading::Birds)] = static_cast<float>(birdCount_);
	v[static_cast<size_t>(Reading::HitSeq)] = static_cast<float>(hits_ % 65536u);
	v[static_cast<size_t>(Reading::TrigSeq)] = static_cast<float>(trigFires_ % 65536u);
	for (int k = 0; k < birdCount_; ++k) {
		for (size_t a = 0; a < 3; ++a) {
			v[birdReading(static_cast<size_t>(k), a)] = birds_[static_cast<size_t>(k)].pos[a];
		}
		v[levelReading(static_cast<size_t>(k))] = motionOn_ ? static_cast<float>(motion_[static_cast<size_t>(k)].to.amp) : 1.0f;
	}
	sink_.publish(sink_.context, v.data(), v.size());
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
	.setNoteContext =
	    [](void* storage, const device::NoteContext& note) {
		    asMurmuration(storage)->engine.setNoteContext(note);
		    asMurmuration(storage)->engine.setTickPhase(note.tickPhase);
	    },
	.setTransportClock = [](void* storage, const device::TransportClock& clock) {
		asMurmuration(storage)->engine.setTransportClock(clock);
	},
	.processStereo =
	    [](void* storage, float* left, float* right, int frames) {
		    asMurmuration(storage)->engine.processStereo(left, right, frames);
	    },
	.processMono = [](void* storage, float* mono, int frames) { asMurmuration(storage)->engine.processMono(mono, frames); },
	.setReadingsSink = [](void* storage, device::ReadingsSink sink) { asMurmuration(storage)->engine.setReadingsSink(sink); },
	.holdsTail = [](const void* storage) {
		return static_cast<const OpsMurmuration*>(storage)->engine.holdsTail();
	},
};

namespace {

bool formatText(size_t control, double value, const device::TextView&, char* out, size_t size) {
	if (out == nullptr || size == 0) {
		return false;
	}
	// EACH KIND'S OWN VALUE, TO THREE PLACES, its digits the value's own — so a drag on a digit moves that digit (the
	// box's digit road declines a readout that is a translation, and these are the boxes that asked for resolution).
	for (const Param p : kArpValueParams) {
		if (static_cast<Param>(control) == p) {
			std::snprintf(out, size, "%+.3f", value == 0.0 ? 0.0 : value);
			return true;
		}
	}
	for (const Param p : kMotionValueParams) {
		if (static_cast<Param>(control) == p) {
			std::snprintf(out, size, "%.3f", value == 0.0 ? 0.0 : value);
			return true;
		}
	}
	if (static_cast<Param>(control) == Param::GrainSize) {
		// A TIME ALL THE WAY DOWN: the LogSeconds convention would print the bottom "off", and a 5 ms grain is a grain.
		// NO HEAP: the longest reading ("250ms") sits inside the string's small buffer.
		const std::string text = device::printSeconds(std::exp2(value));
		std::snprintf(out, size, "%s", text.c_str());
		return true;
	}
	return false;
}

} // namespace

const device::TextOps kTextOps { .format = &formatText };

const device::NoteOps kNoteOps {
	.stateBytes = sizeof(OpsMurmuration),
	.stateAlign = alignof(OpsMurmuration),
	.construct = [](void* storage) { new (storage) OpsMurmuration {}; },
	.destruct = [](void* storage) { asMurmuration(storage)->~OpsMurmuration(); },
	// THE NOTE TABLE CARRIES NO LONGEST BLOCK: a rack prepares this object once, through the audio table.
	.prepare = [](void* storage, double sampleRate) { asMurmuration(storage)->engine.prepare(sampleRate); },
	.setFields = [](void* storage, const float* fields, size_t fieldsPresent) {
		asMurmuration(storage)->setFields(fields, fieldsPresent);
	},
	// **A LISTENER, SO A PASS-THROUGH**: every note goes on down the chain as it came, and with Notes on its onsets are
	// queued for the next process call, where each startles the flock on its sample.
	.processNotes =
	    [](void* storage, const device::NoteEvent* in, size_t inCount, device::NoteEvent* out, size_t outCapacity,
	       size_t* outCount) {
		    const size_t n = std::min(inCount, outCapacity);
		    std::copy(in, in + n, out);
		    *outCount = n;
		    asMurmuration(storage)->engine.queueNotes(in, n);
	    },
	.listensOnly = true,
	// NOTES OFF IS NO NOTE DEVICE: the host passes it over, so a flock that does not listen costs the note road nothing.
	.active = [](const void* storage) { return static_cast<const OpsMurmuration*>(storage)->state.notes; },
};

} // namespace feathers::fx::murmuration
