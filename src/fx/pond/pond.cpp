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

// THE POND'S RENDER: every sample, the input (the mid of L and R) is fed to every mode by the stone's weight, every
// mode's phasor turns once, and each float sums the modes by its own weights. Every kTickSamples the coefficients and
// weights are brought up to the settings, the floats bob, and the rain falls. See `pond_types.h`.

#include "fx/pond/pond.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <new>

namespace feathers::fx::pond {

namespace {

float stepFor(double seconds, double rate) {
	return static_cast<float>(1.0 - std::exp(-1.0 / std::max(1.0, seconds * rate)));
}

float floored(float x) {
	return x < 1.0e-12f ? 0.0f : x;
}

/// THE QUIET THE HP WET'S RING IS GIVEN to reach exact zero after the modes have, before the tail is let go.
constexpr double kQuietSeconds = 0.25;

} // namespace

void Pond::prepare(double sampleRate) {
	sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
	(void)discModes(); // BUILT HERE, never on the audio thread (CLAUDE.md: no lazily built statics after activate)
	onsetHighPassStep_ = 1.0 - std::exp(-kTwoPi * kOnsetHighPassHz / sampleRate_);
	fastUp_ = stepFor(kOnsetFastSeconds, sampleRate_);
	fastDown_ = stepFor(kOnsetFastFallSeconds, sampleRate_);
	slowStep_ = stepFor(kOnsetSlowSeconds, sampleRate_);
	slowFall_ = stepFor(kOnsetSlowFallSeconds, sampleRate_);
	minHitSamples_ = static_cast<uint64_t>(std::max(1L, std::lround(kMinHitSeconds * sampleRate_)));
	rainUp_ = stepFor(kRainAttackSeconds, sampleRate_);
	rainDown_ = stepFor(kRainReleaseSeconds, sampleRate_);
	rootGlide_ = 1.0 - std::exp(-static_cast<double>(kTickSamples) / std::max(1.0, kSizeGlideSeconds * sampleRate_));
	stillStep_ = std::min(1.0, static_cast<double>(kTickSamples) / std::max(1.0, kStillSeconds * sampleRate_));
	quietLimit_ = static_cast<uint64_t>(std::lround(kQuietSeconds * sampleRate_));
	mix_.prepare(sampleRate_);
	reset();
}

void Pond::reset() noexcept {
	re_ = {};
	im_ = {};
	alive_ = false;
	quietSamples_ = quietLimit_;
	onsetLowL_ = onsetLowR_ = 0.0;
	onsetFast_ = onsetSlow_ = 0.0f;
	armed_ = true;
	sinceHit_ = minHitSamples_;
	hits_ = 0;
	pendingSplash_ = 0.0;
	lastSplash_ = 0.0;
	rainEnv_ = 0.0;
	rainAcc_ = 0.0;
	drops_ = 0;
	// THE SEED IS THE CONTROL'S, mixed so neighbouring seeds give unrelated streams; never zero (xorshift's fixed point).
	uint32_t s = static_cast<uint32_t>(target_.seed) * 2654435761u + 0x9e3779b9u;
	s ^= s >> 16;
	rng_ = s == 0 ? 1u : s;
	seedLatched_ = target_.seed;
	rainThreshold_ = -std::log(std::max(1.0e-12, nextUnit()));
	sampleCount_ = 0;
	tickPhase_ = 0;
	rootPrimed_ = false;
	still_ = target_.still ? 1.0 : 0.0;
	modeKey_ = {};
	stoneHome_ = { -1.0, -1.0 };
	shapesShore_ = -1;
	thrown_ = false;
	weightsDirty_ = true;
	hp_.reset();
	mix_.reset();
}

double Pond::nextUnit() noexcept {
	rng_ ^= rng_ << 13;
	rng_ ^= rng_ >> 17;
	rng_ ^= rng_ << 5;
	return static_cast<double>(rng_ >> 8) * (1.0 / 16777216.0);
}

double Pond::targetRootLog2() const noexcept {
	double log2Hz = static_cast<double>(target_.size);
	if (target_.key) {
		log2Hz = std::log2(440.0) + (noteSemitones_ + static_cast<double>(target_.semis) - 69.0) / 12.0;
	}
	return std::clamp(log2Hz, std::log2(kLowestHz), std::log2(kHighestRootHz));
}

void Pond::updateModes() noexcept {
	const Shore shore = target_.shore == static_cast<int>(Shore::Round) ? Shore::Round : Shore::Square;
	const ModeKey key { rootLog2_, target_.shore, target_.length, target_.surface, target_.decay, target_.murk, still_ };
	if (key == modeKey_) {
		return;
	}
	modeKey_ = key;
	const double aspect = aspectOf(target_.length);
	const double p = dispersionOf(target_.surface);
	const double root = std::exp2(rootLog2_);
	const double decay = std::exp2(static_cast<double>(target_.decay));
	for (int m = 0; m < kModes; ++m) {
		const size_t i = static_cast<size_t>(m);
		const double k = kRatioOf(shore, m, aspect);
		const double hz = modeHz(root, k, p);
		hz_[i] = hz;
		fade_[i] = ceilingFade(hz, sampleRate_);
		const double omega = kTwoPi * std::min(hz, kCeiling * sampleRate_) / sampleRate_;
		const double t60 = modeT60(decay, k, target_.murk);
		double r = std::exp(-kLn1000 / (t60 * sampleRate_));
		r = (still_ >= 1.0 || r >= kStillRadius) ? kStillRadius : r + (kStillRadius - r) * still_;
		radius_[i] = r;
		omega_[i] = omega;
		invRootEnergy_[i] = 1.0 / std::sqrt(modeEnergy(r, omega));
		// THE ROTATION, IN FLOAT, NEVER LONGER THAN r: rounding could make |r e^{iw}| a hair over r, and at Still's
		// radius that hair is growth; the larger part is nudged down until the float pair is inside.
		float c = static_cast<float>(r * std::cos(omega));
		float s = static_cast<float>(r * std::sin(omega));
		for (int guard = 0; guard < 8; ++guard) {
			const double n2 = static_cast<double>(c) * c + static_cast<double>(s) * s;
			if (n2 <= r * r) {
				break;
			}
			if (std::fabs(c) > std::fabs(s)) {
				c = std::nextafter(c, 0.0f);
			}
			else {
				s = std::nextafter(s, 0.0f);
			}
		}
		cr_[i] = c;
		ci_[i] = s;
	}
	// THE NEAR NEIGHBOURS IN PITCH, and how correlated each pair is (`modeCrossEnergy`). An insertion sort: the order
	// barely changes from one call to the next, so it is nearly sorted already.
	for (int k = 0; k < kModes; ++k) {
		byPitch_[static_cast<size_t>(k)] = k;
	}
	for (int k = 1; k < kModes; ++k) {
		const int v = byPitch_[static_cast<size_t>(k)];
		int j = k - 1;
		while (j >= 0 && omega_[static_cast<size_t>(byPitch_[static_cast<size_t>(j)])] > omega_[static_cast<size_t>(v)]) {
			byPitch_[static_cast<size_t>(j + 1)] = byPitch_[static_cast<size_t>(j)];
			--j;
		}
		byPitch_[static_cast<size_t>(j + 1)] = v;
	}
	for (int k = 0; k < kModes; ++k) {
		const size_t a = static_cast<size_t>(byPitch_[static_cast<size_t>(k)]);
		for (int d = 0; d < kNeighbours; ++d) {
			double c = 0.0;
			if (k + d + 1 < kModes) {
				const size_t b = static_cast<size_t>(byPitch_[static_cast<size_t>(k + d + 1)]);
				c = modeCrossEnergy(radius_[a], omega_[a], radius_[b], omega_[b]) * invRootEnergy_[a] * invRootEnergy_[b];
			}
			correlation_[static_cast<size_t>(k)][static_cast<size_t>(d)] = c;
		}
	}
	weightsDirty_ = true;
}

void Pond::shapesAt(Point at, std::array<float, kModes>& out) const noexcept {
	if (target_.shore == static_cast<int>(Shore::Round)) {
		const DiscModes& d = discModes();
		const Polar pp = discPoint(at.u, at.v);
		const double pos = pp.r * kRadialPoints;
		const int ri = std::min(kRadialPoints - 1, static_cast<int>(pos));
		const double rf = pos - ri;
		for (int m = 0; m < kModes; ++m) {
			const DiscMode& mode = d.modes[static_cast<size_t>(m)];
			const double radial = mode.radial[static_cast<size_t>(ri)] * (1.0 - rf) + mode.radial[static_cast<size_t>(ri + 1)] * rf;
			const double ang = mode.m == 0 ? 1.0 : (mode.sine ? std::sin(mode.m * pp.theta) : std::cos(mode.m * pp.theta));
			out[static_cast<size_t>(m)] = static_cast<float>(radial * ang);
		}
		return;
	}
	std::array<double, kGridSide> su {};
	std::array<double, kGridSide> sv {};
	for (int j = 0; j < kGridSide; ++j) {
		su[static_cast<size_t>(j)] = std::sin(kPi * (j + 1) * at.u);
		sv[static_cast<size_t>(j)] = std::sin(kPi * (j + 1) * at.v);
	}
	for (int m = 0; m < kModes; ++m) {
		out[static_cast<size_t>(m)] =
		    static_cast<float>(2.0 * su[static_cast<size_t>(gridM(m) - 1)] * sv[static_cast<size_t>(gridN(m) - 1)]);
	}
}

void Pond::updateWeights() noexcept {
	// THE HANDLES: the stone's, unless a hit has thrown it since the handle last moved; the floats', bobbed.
	const Point home { inPond(target_.stoneX), inPond(target_.stoneY) };
	const bool reshaped = target_.shore != shapesShore_;
	shapesShore_ = target_.shore;
	if (thrown_ && target_.throwAmount <= 0.0f) {
		stoneHome_ = { -1.0, -1.0 }; // THROW BACK AT 0: the stone lands on its handle again
	}
	if (reshaped && thrown_) {
		shapesAt(landing_, stoneShape_);
		weightsDirty_ = true;
	}
	if (home.u != stoneHome_.u || home.v != stoneHome_.v || (reshaped && !thrown_)) {
		stoneHome_ = home;
		landing_ = home;
		thrown_ = false;
		weightsDirty_ = true;
		shapesAt(landing_, stoneShape_);
	}
	const double t = static_cast<double>(sampleCount_) / sampleRate_;
	const double rate = std::exp2(static_cast<double>(target_.bobRate));
	const Point l = bobbed({ inPond(target_.leftX), inPond(target_.leftY) }, target_.bob, rate, t, 0);
	const Point r = bobbed({ inPond(target_.rightX), inPond(target_.rightY) }, target_.bob, rate, t, 1);
	if (reshaped || l.u != leftAt_.u || l.v != leftAt_.v || r.u != rightAt_.u || r.v != rightAt_.v) {
		leftAt_ = l;
		rightAt_ = r;
		shapesAt(leftAt_, leftShape_);
		shapesAt(rightAt_, rightShape_);
		weightsDirty_ = true;
	}
	if (!weightsDirty_) {
		return;
	}
	weightsDirty_ = false;
	// THE NORMALISATION (`pond_types.h`): mode m's white-noise output on a float is (stone x float x fade^2)^2 of the
	// input's power, and a pair of modes near in pitch adds twice the product of theirs times their correlation; each
	// float's sum is divided by the root of the total.
	std::array<double, kModes> a {};
	std::array<double, kModes> b {};
	double sumL = 0.0;
	double sumR = 0.0;
	for (size_t i = 0; i < static_cast<size_t>(kModes); ++i) {
		const double f2 = fade_[i] * fade_[i];
		a[i] = static_cast<double>(stoneShape_[i]) * leftShape_[i] * f2;
		b[i] = static_cast<double>(stoneShape_[i]) * rightShape_[i] * f2;
		sumL += a[i] * a[i];
		sumR += b[i] * b[i];
	}
	for (int k = 0; k < kModes; ++k) {
		const size_t m = static_cast<size_t>(byPitch_[static_cast<size_t>(k)]);
		for (int d = 0; d < kNeighbours && k + d + 1 < kModes; ++d) {
			const size_t n = static_cast<size_t>(byPitch_[static_cast<size_t>(k + d + 1)]);
			const double c = correlation_[static_cast<size_t>(k)][static_cast<size_t>(d)];
			sumL += 2.0 * a[m] * a[n] * c;
			sumR += 2.0 * b[m] * b[n] * c;
		}
	}
	gainL_ = 1.0 / std::sqrt(std::max(kMinWeightSum, sumL));
	gainR_ = 1.0 / std::sqrt(std::max(kMinWeightSum, sumR));
	for (size_t i = 0; i < static_cast<size_t>(kModes); ++i) {
		cin_[i] = static_cast<float>(stoneShape_[i] * invRootEnergy_[i] * fade_[i]);
		pl_[i] = static_cast<float>(leftShape_[i] * fade_[i] * gainL_);
		pr_[i] = static_cast<float>(rightShape_[i] * fade_[i] * gainR_);
	}
}

void Pond::strike(Point at, double amplitude) noexcept {
	// A STONE OF ITS OWN (Splash, a raindrop): an impulse into every mode at `at`, weighted as the input is, so its energy
	// out is amplitude^2 whatever the pond — and nothing is struck at all for amplitude 0.
	if (!(amplitude > 0.0)) {
		return;
	}
	std::array<float, kModes> shape {};
	shapesAt(at, shape);
	for (size_t i = 0; i < static_cast<size_t>(kModes); ++i) {
		re_[i] += static_cast<float>(amplitude * shape[i] * invRootEnergy_[i] * fade_[i]);
	}
	alive_ = true;
}

void Pond::onHit(float level) noexcept {
	++hits_;
	// THROW: the landing spot moves to a random place within Throw's reach of the handle (uniform over the disc of that
	// radius). At Throw 0 nothing is drawn, so the rain's stream is the same as if there were no hits.
	if (target_.throwAmount > 0.0f) {
		const double reach = kThrowReach * static_cast<double>(target_.throwAmount);
		const double a = kTwoPi * nextUnit();
		const double d = reach * std::sqrt(nextUnit());
		landing_ = { inPond(stoneHome_.u + d * std::cos(a)), inPond(stoneHome_.v + d * std::sin(a)) };
		thrown_ = true;
		shapesAt(landing_, stoneShape_);
		weightsDirty_ = true;
	}
	if (target_.splash > 0.0f) {
		pendingSplash_ = kSplashGain * static_cast<double>(target_.splash) * static_cast<double>(level);
	}
}

void Pond::tick() noexcept {
	if (target_.seed != seedLatched_) {
		uint32_t s = static_cast<uint32_t>(target_.seed) * 2654435761u + 0x9e3779b9u;
		s ^= s >> 16;
		rng_ = s == 0 ? 1u : s;
		seedLatched_ = target_.seed;
	}
	// SIZE (OR KEY) GLIDES on log2; the first tick lands on it.
	const double want = targetRootLog2();
	if (!rootPrimed_) {
		rootLog2_ = want;
		rootPrimed_ = true;
	}
	else {
		rootLog2_ += (want - rootLog2_) * rootGlide_;
		if (std::fabs(want - rootLog2_) < 1.0e-9) {
			rootLog2_ = want;
		}
	}
	const double stillWant = target_.still ? 1.0 : 0.0;
	still_ = stillWant > still_ ? std::min(stillWant, still_ + stillStep_) : std::max(stillWant, still_ - stillStep_);
	updateModes();
	updateWeights();

	// THE RAIN: drops arrive as a Poisson stream at a rate that follows the input's level; each lands at a random spot.
	if (target_.rain > 0.0f) {
		const double rain = static_cast<double>(target_.rain);
		const double rate = rain * kMaxDropsPerSecond * std::min(4.0, rainEnv_ / kRainReference);
		rainAcc_ += rate * kTickSamples / sampleRate_;
		for (int n = 0; n < 4 && rainAcc_ >= rainThreshold_; ++n) {
			rainAcc_ -= rainThreshold_;
			rainThreshold_ = -std::log(std::max(1.0e-12, nextUnit()));
			const Point at { inPond(nextUnit()), inPond(nextUnit()) };
			strike(at, kDropGain * rain * rainEnv_ * (0.5 + nextUnit()));
			++drops_;
		}
	}

	// HP WET, LATCHED ON THE TICK. Off at the bottom; a filter going off holds no past, so it comes back in clean.
	const double log2Hz = std::clamp(static_cast<double>(target_.hpWet), fx::kWetHighpassLog2Min, fx::kWetHighpassLog2Max);
	const bool on = log2Hz > fx::kWetHighpassLog2Min;
	if (!on && hp_.on()) {
		hp_.reset();
	}
	hp_.set(fx::highpassAt(on, std::exp2(log2Hz), sampleRate_, kHpNyquistFraction));
	subThru_ = target_.subThru;
	mix_.set(target_.mix);

	// THE SNAP: a mode rung down to nothing is set to exactly nothing, so a tail ends.
	bool any = false;
	for (size_t i = 0; i < static_cast<size_t>(kModes); ++i) {
		if (std::fabs(re_[i]) < kSnap && std::fabs(im_[i]) < kSnap) {
			re_[i] = 0.0f;
			im_[i] = 0.0f;
		}
		else {
			any = true;
		}
	}
	alive_ = any;
}

void Pond::processFrames(float* left, float* right, int frames, bool mono) noexcept {
	for (int f = 0; f < frames; ++f) {
		if (tickPhase_ == 0) {
			tick();
		}
		tickPhase_ = (tickPhase_ + 1) % kTickSamples;

		// A NON-FINITE SAMPLE IS SILENCE: it would latch every mode (and the crossover's dry) for good.
		float xl = left[f];
		float xr = mono ? xl : right[f];
		if (!std::isfinite(xl)) {
			xl = 0.0f;
		}
		if (!std::isfinite(xr)) {
			xr = 0.0f;
		}
		const float x = mono ? xl : 0.5f * (xl + xr);

		// THE PREDATOR: max(|L|, |R|) above 30 Hz, fast against slow, armed, not within kMinHitSeconds of the last.
		onsetLowL_ += (static_cast<double>(xl) - onsetLowL_) * onsetHighPassStep_;
		onsetLowR_ += (static_cast<double>(xr) - onsetLowR_) * onsetHighPassStep_;
		if (std::fabs(onsetLowL_) < 1.0e-12) {
			onsetLowL_ = 0.0;
		}
		if (std::fabs(onsetLowR_) < 1.0e-12) {
			onsetLowR_ = 0.0;
		}
		const float level = static_cast<float>(
		    std::max(std::fabs(static_cast<double>(xl) - onsetLowL_), std::fabs(static_cast<double>(xr) - onsetLowR_)));
		onsetFast_ = floored(onsetFast_ + (level - onsetFast_) * (level > onsetFast_ ? fastUp_ : fastDown_));
		onsetSlow_ = floored(onsetSlow_ + (onsetFast_ - onsetSlow_) * (onsetFast_ > onsetSlow_ ? slowStep_ : slowFall_));
		++sinceHit_;
		if (armed_ && sinceHit_ >= minHitSamples_ && onsetFast_ > kOnsetFloor && onsetFast_ > kOnsetRatio * onsetSlow_) {
			armed_ = false;
			sinceHit_ = 0;
			onHit(onsetFast_);
		}
		else if (!armed_ && onsetFast_ < kRearmRatio * onsetSlow_) {
			armed_ = true;
		}
		if (pendingSplash_ > 0.0) {
			if (weightsDirty_) {
				updateWeights(); // a throw on this hit: the splash lands where the stone does
			}
			strike(landing_, pendingSplash_);
			lastSplash_ = pendingSplash_;
			pendingSplash_ = 0.0;
		}
		if (target_.rain > 0.0f) {
			const double ax = std::fabs(static_cast<double>(x));
			rainEnv_ += (ax - rainEnv_) * (ax > rainEnv_ ? rainUp_ : rainDown_);
			if (rainEnv_ < 1.0e-12) {
				rainEnv_ = 0.0;
			}
		}
		else {
			rainEnv_ = 0.0;
		}

		// THE MODES, in lanes: every phasor turns and takes its share of the input; each float sums what it hears.
		std::array<float, kLanes> accL {};
		std::array<float, kLanes> accR {};
		for (int base = 0; base < kModes; base += kLanes) {
			for (int j = 0; j < kLanes; ++j) {
				const size_t i = static_cast<size_t>(base + j);
				const float a = re_[i];
				const float b = im_[i];
				const float nr = a * cr_[i] - b * ci_[i] + cin_[i] * x;
				const float ni = a * ci_[i] + b * cr_[i];
				re_[i] = nr;
				im_[i] = ni;
				accL[static_cast<size_t>(j)] += pl_[i] * ni;
				accR[static_cast<size_t>(j)] += pr_[i] * ni;
			}
		}
		double wetL = 0.0;
		double wetR = 0.0;
		for (int j = 0; j < kLanes; ++j) {
			wetL += static_cast<double>(accL[static_cast<size_t>(j)]);
			wetR += static_cast<double>(accR[static_cast<size_t>(j)]);
		}
		if (x != 0.0f) {
			alive_ = true;
		}

		const float m = mix_.next();
		// HP WET, AFTER THE POND AND BEFORE MIX, and the crossover's split of the dry (`fx/wet_highpass.h`): while any wet
		// is in the mix the dry's whole takes the raw dry's place, so nothing cancels round the corner; Sub Thru adds its
		// low to the wet. At Mix 0 the raw dry, to the bit.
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
		const float outL = static_cast<float>((1.0 - m) * dryL + m * wetL);
		left[f] = outL;
		bool sound = alive_ || outL != 0.0f;
		if (!mono) {
			const float outR = static_cast<float>((1.0 - m) * dryR + m * wetR);
			right[f] = outR;
			sound = sound || outR != 0.0f;
		}
		quietSamples_ = sound ? 0 : quietSamples_ + 1;
		++sampleCount_;
	}
	publish();
}

void Pond::publish() noexcept {
	if (sink_.publish == nullptr) {
		return;
	}
	std::array<float, static_cast<size_t>(Reading::kCount)> v {};
	v[static_cast<size_t>(Reading::HitSeq)] = static_cast<float>(hits_ % 65536u);
	v[static_cast<size_t>(Reading::StoneU)] = static_cast<float>(landing_.u);
	v[static_cast<size_t>(Reading::StoneV)] = static_cast<float>(landing_.v);
	v[static_cast<size_t>(Reading::LeftU)] = static_cast<float>(leftAt_.u);
	v[static_cast<size_t>(Reading::LeftV)] = static_cast<float>(leftAt_.v);
	v[static_cast<size_t>(Reading::RightU)] = static_cast<float>(rightAt_.u);
	v[static_cast<size_t>(Reading::RightV)] = static_cast<float>(rightAt_.v);
	const double heard = 0.5 * (gainL_ + gainR_);
	for (size_t i = 0; i < static_cast<size_t>(kModes); ++i) {
		const double amp = std::hypot(static_cast<double>(re_[i]), static_cast<double>(im_[i])) * fade_[i] * heard;
		v[static_cast<size_t>(Reading::Modes) + i] = static_cast<float>(amp);
	}
	sink_.publish(sink_.context, v.data(), v.size());
}

void Pond::processStereo(float* left, float* right, int frames) noexcept {
	// ONE BUFFER HANDED AS BOTH CHANNELS is the mono road, and only its left is rendered.
	processFrames(left, right, frames, left == right);
}

void Pond::processMono(float* mono, int frames) noexcept {
	processFrames(mono, mono, frames, true);
}

//--------------------------------------------------------------------------------------------------//
// THE OPS TABLE — what the registry holds.                                                              //
//--------------------------------------------------------------------------------------------------//

namespace {

struct OpsPond {
	Pond engine {};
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

OpsPond* asPond(void* storage) noexcept {
	return static_cast<OpsPond*>(storage);
}

bool formatText(size_t, double, const device::TextView&, char*, size_t) {
	return false;
}

} // namespace

const device::AudioOps kAudioOps {
	.stateBytes = sizeof(OpsPond),
	.stateAlign = alignof(OpsPond),
	.construct = [](void* storage) { new (storage) OpsPond {}; },
	.destruct = [](void* storage) { asPond(storage)->~OpsPond(); },
	.prepare = [](void* storage, double sampleRate, int) { asPond(storage)->engine.prepare(sampleRate); },
	.reset = [](void* storage) { asPond(storage)->engine.reset(); },
	.setFields = [](void* storage, const float* fields, size_t fieldsPresent) { asPond(storage)->setFields(fields, fieldsPresent); },
	.setNoteContext = [](void* storage, const device::NoteContext& note) { asPond(storage)->engine.setNoteContext(note); },
	.processStereo = [](void* storage, float* left, float* right, int frames) {
		asPond(storage)->engine.processStereo(left, right, frames);
	},
	.processMono = [](void* storage, float* mono, int frames) { asPond(storage)->engine.processMono(mono, frames); },
	.setReadingsSink = [](void* storage, device::ReadingsSink sink) { asPond(storage)->engine.setReadingsSink(sink); },
	.holdsTail = [](const void* storage) { return static_cast<const OpsPond*>(storage)->engine.holdsTail(); },
};

const device::TextOps kTextOps { .format = &formatText };

} // namespace feathers::fx::pond
