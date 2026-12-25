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


// THE CANDLE's RENDER: every sample the predator listens, the input's mid goes into the transform's ring, and every hop a
// frame is run — analysed, gathered into the layer taking the input in, every layer of wax moved down by the drip law and
// faded, blobs broken off and splatted, and every layer summed into each ear's spectrum and resynthesised into the
// overlap-add. The Stop wick runs beside it, sample by sample. See `candle_types.h`.

#include "fx/candle/candle.h"

#include "pffft/pffft.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <new>

namespace feathers::fx::candle {

namespace {

float stepFor(double seconds, double rate) {
	return static_cast<float>(1.0 - std::exp(-1.0 / std::max(1.0, seconds * rate)));
}

float floored(float x) {
	return x < 1.0e-12f ? 0.0f : x;
}

/// THE QUIET THE HP WET'S RING IS GIVEN to reach exact zero after the wax has, before the tail is let go.
constexpr double kQuietSeconds = 0.25;
/// A BIN WHOSE LAST POWER WAS UNDER THIS takes its phase from the analysis when wax arrives, so a frozen partial's
/// neighbouring bins start in the analysis' relation and stay in it.
constexpr double kFreshPower = 1.0e-20;

float* alignedAlloc(size_t count) {
	auto* p = static_cast<float*>(pffft_aligned_malloc(std::max<size_t>(count, 1) * sizeof(float)));
	std::fill(p, p + std::max<size_t>(count, 1), 0.0f);
	return p;
}

double princarg(double x) {
	return x - kTwoPi * std::floor((x + kPi) / kTwoPi);
}

/// ONE TRAPEZOIDAL TWO-POLE (the wet highpass's topology): low, band and high of `x`, Butterworth.
std::array<float, 3> svfRun(float& ic1, float& ic2, const std::array<float, 3>& c, float x) noexcept {
	constexpr float k = 1.41421356f;
	const float v3 = x - ic2;
	const float v1 = c[0] * ic1 + c[1] * v3;
	const float v2 = ic2 + c[1] * ic1 + c[2] * v3;
	ic1 = 2.0f * v1 - ic1;
	ic2 = 2.0f * v2 - ic2;
	if (std::fabs(ic1) < 1.0e-20f) {
		ic1 = 0.0f;
	}
	if (std::fabs(ic2) < 1.0e-20f) {
		ic2 = 0.0f;
	}
	return { v2, v1, x - k * v1 - v2 };
}

uint32_t hash32(uint64_t x) {
	x ^= x >> 33;
	x *= 0xff51afd7ed558ccdull;
	x ^= x >> 33;
	x *= 0xc4ceb9fe1a85ec53ull;
	x ^= x >> 33;
	return static_cast<uint32_t>(x);
}

} // namespace

Candle::~Candle() { release(); }

void Candle::release() noexcept {
	if (setup_ != nullptr) {
		pffft_destroy_setup(setup_);
		setup_ = nullptr;
	}
	for (float** p : { &frame_, &spec_, &work_, &specR_ }) {
		if (*p != nullptr) {
			pffft_aligned_free(*p);
			*p = nullptr;
		}
	}
}

void Candle::prepare(double sampleRate) {
	release();
	sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
	poisson_.setSampleRate(sampleRate_);
	// THE ONLY ALLOCATIONS: the transform, the layers, the Stop bands' tape.
	n_ = fftSizeFor(sampleRate_);
	hop_ = n_ / kOverlap;
	bins_ = n_ / 2 + 1;
	binHz_ = sampleRate_ / n_;
	setup_ = pffft_new_setup(n_, PFFFT_REAL);
	frame_ = alignedAlloc(static_cast<size_t>(n_));
	spec_ = alignedAlloc(static_cast<size_t>(n_));
	specR_ = alignedAlloc(static_cast<size_t>(n_));
	work_ = alignedAlloc(static_cast<size_t>(n_));
	window_.assign(static_cast<size_t>(n_), 0.0f);
	for (int i = 0; i < n_; ++i) {
		window_[static_cast<size_t>(i)] = static_cast<float>(0.5 - 0.5 * std::cos(kTwoPi * i / n_));
	}
	const auto bins = static_cast<size_t>(bins_);
	in_.assign(static_cast<size_t>(n_), 0.0f);
	olaL_.assign(static_cast<size_t>(n_), 0.0f);
	olaR_.assign(static_cast<size_t>(n_), 0.0f);
	mag_.assign(bins, 0.0f);
	inFreq_.assign(bins, 0.0f);
	inPhase_.assign(bins, 0.0f);
	prevPhase_.assign(bins, 0.0f);
	const size_t wax = static_cast<size_t>(kLayers) * bins;
	for (std::vector<float>* v : { &e_, &f_, &u_, &se_, &sf_, &su_ }) {
		v->assign(wax, 0.0f);
	}
	for (std::vector<double>* v : { &tmpP_, &tmpF_, &tmpU_, &accL_, &accR_, &accT_, &accF_, &accN_, &outPhase_ }) {
		v->assign(bins, 0.0);
	}
	lastPower_.assign(bins, 0.0f);
	wearGain_.assign(bins, 1.0f);
	binRing_.assign(bins, 0);
	for (int k = 0; k < bins_; ++k) {
		const double hz = std::max(k * binHz_, kRingLowHz);
		const double at = std::log2(hz / kRingLowHz) / std::log2(kRingHighHz / kRingLowHz) * kRings;
		binRing_[static_cast<size_t>(k)] = static_cast<uint8_t>(std::clamp(static_cast<int>(at), 0, kRings - 1));
	}
	speedLevel_.assign(bins, static_cast<uint8_t>(kSpeedLevels / 2));
	// THE FAR EAR's SHADOW at every |side| step and bin.
	shadow_.assign(static_cast<size_t>(kShadowSteps) * bins, 1.0f);
	for (int q = 0; q < kShadowSteps; ++q) {
		const double corner = shadowHzOf(static_cast<double>(q) / (kShadowSteps - 1));
		for (int k = 0; k < bins_; ++k) {
			shadow_[static_cast<size_t>(q) * bins + static_cast<size_t>(k)] =
			    q == 0 ? 1.0f : static_cast<float>(shadowGainOf(k * binHz_, corner));
		}
	}
	// THE TAPE: the longest stop's lag (T / (p + 1), T / 2 at the evenest curve), a backspin's (2 R, R at most
	// kBackMaxSeconds) and the longest spin's after it (R / 2 at most), and room for the read's interpolation.
	stopLen_ = static_cast<int>(std::ceil((kStopLongestSeconds / 2.0 + 2.0 * kBackMaxSeconds + std::exp2(kRestartLog2Max) / 2.0)
	                                      * sampleRate_)) + 16;
	stopBuf_.assign(static_cast<size_t>(kStopBands) * 2 * static_cast<size_t>(stopLen_), 0.0f);
	itdLen_ = static_cast<int>(std::ceil(kMaxItdSeconds * sampleRate_)) + 4;
	dryLine_.assign(2 * static_cast<size_t>(kDryLineSamples), 0.0f);
	itdL_.assign(static_cast<size_t>(kStopBands) * static_cast<size_t>(itdLen_), 0.0f);
	itdR_.assign(static_cast<size_t>(kStopBands) * static_cast<size_t>(itdLen_), 0.0f);
	for (size_t c = 0; c < kStopSplitHz.size(); ++c) {
		const double g = std::tan(kPi * std::min(kStopSplitHz[c], 0.45 * sampleRate_) / sampleRate_);
		const double k = 1.4142135623730951;
		const double a1 = 1.0 / (1.0 + g * (g + k));
		splitCoef_[c] = { static_cast<float>(a1), static_cast<float>(g * a1), static_cast<float>(g * g * a1) };
	}
	onsetHighPassStep_ = 1.0 - std::exp(-kTwoPi * kOnsetHighPassHz / sampleRate_);
	fastUp_ = stepFor(kOnsetFastSeconds, sampleRate_);
	fastDown_ = stepFor(kOnsetFastFallSeconds, sampleRate_);
	slowStep_ = stepFor(kOnsetSlowSeconds, sampleRate_);
	slowFall_ = stepFor(kOnsetSlowFallSeconds, sampleRate_);
	minHitSamples_ = static_cast<uint64_t>(std::max(1L, std::lround(kMinHitSeconds * sampleRate_)));
	impactStep_ = std::pow(10.0, -3.0 / (kImpactSeconds * sampleRate_));
	presenceUp_ = 1.0 - std::exp(-1.0 / (kNoiseFollowSmooth * sampleRate_));
	bandMixStep_ = 1.0 / std::max(1.0, kBandBlendSeconds * sampleRate_);
	refFall_ = std::exp(-1.0 / (kNoiseRefSeconds * sampleRate_));
	{
		const auto coef = [&](double hz) {
			const double g = std::tan(kPi * std::min(hz, 0.45 * sampleRate_) / sampleRate_);
			const double a1 = 1.0 / (1.0 + g * (g + 1.4142135623730951));
			return std::array<float, 3> { static_cast<float>(a1), static_cast<float>(g * a1), static_cast<float>(g * g * a1) };
		};
		dustCoef_ = coef(kDustBandHz);
		popCoef_ = coef(kPopHz);
		playCoef_ = coef(kPlaybackFreshHz);
		playHighStep_ = 1.0 - std::exp(-kTwoPi * kPlaybackLowHz / sampleRate_);
	}
	cutAttack_ = 1.0 - std::exp(-1.0 / (0.003 * sampleRate_));
	cutRelease_ = 1.0 - std::exp(-1.0 / (0.08 * sampleRate_));
	// THE HISS's AND THE RUMBLE's SCALES, measured once here on a stream of their own: each chain's raw level, so Noise 1
	// gives kHissLevel and kRumbleLevel whatever the rate.
	{
		noiseRng_ = 0x2545f491u;
		hissScale_ = rumbleScale_ = 1.0;
		pinkA_ = pinkB_ = pinkC_ = hissLow_ = hissLow2_ = hissLift_ = {};
		rumbleA_ = rumbleB_ = 0.0;
		const int count = static_cast<int>(sampleRate_);
		double hissSum = 0.0;
		double rumbleSum = 0.0;
		const double lowStep = 1.0 - std::exp(-kTwoPi * kRumbleHz / sampleRate_);
		for (int i = 0; i < count; ++i) {
			const double w = noiseGauss();
			pinkA_[0] = 0.99765 * pinkA_[0] + w * 0.0990460;
			pinkB_[0] = 0.96300 * pinkB_[0] + w * 0.2965164;
			pinkC_[0] = 0.57000 * pinkC_[0] + w * 1.0526913;
			const double pink = pinkA_[0] + pinkB_[0] + pinkC_[0] + w * 0.1848;
			if (i > count / 4) {
				hissSum += pink * pink;
			}
			rumbleA_ += (noiseGauss() - rumbleA_) * lowStep;
			rumbleB_ += (rumbleA_ - rumbleB_) * lowStep;
			if (i > count / 4) {
				rumbleSum += rumbleB_ * rumbleB_;
			}
		}
		const double measured = 0.75 * count;
		hissScale_ = kHissLevel / std::sqrt(hissSum / measured);
		rumbleScale_ = kRumbleLevel / std::sqrt(rumbleSum / measured);
	}
	quietLimit_ = static_cast<uint64_t>(std::lround(kQuietSeconds * sampleRate_));
	mix_.prepare(sampleRate_);
	tapeLevel_.prepare(sampleRate_);
	dryLevel_.prepare(sampleRate_);
	impactLevel_.prepare(sampleRate_);
	reset();
}

void Candle::seedFrom(int seed) noexcept {
	// THE SEED IS THE CONTROL'S, mixed so neighbouring seeds give unrelated streams; never zero (xorshift's fixed point).
	uint32_t s = static_cast<uint32_t>(seed) * 2654435761u + 0x9e3779b9u;
	s ^= s >> 16;
	rng_ = s == 0 ? 1u : s;
	seedLatched_ = seed;
	// THE DRIP FIELD's PHASES, the seed's own: the same seed runs the same heights fast.
	for (size_t i = 0; i < drip_.phase.size(); ++i) {
		drip_.phase[i] = kTwoPi * (hash32(static_cast<uint64_t>(static_cast<uint32_t>(seed)) * 7919u + i) / 4294967296.0);
	}
	dripLatched_ = -1.0f;
	// THE FLAME's AND THE RECORD's OWN STREAMS, so the flicker and the noise draw the same whatever the wax does, and
	// the wax draws the same whether they run or not. The scratches' places on the turn and their sizes.
	flickRng_ = hash32(static_cast<uint64_t>(static_cast<uint32_t>(seed)) ^ 0x666c616d65ull) | 1u;
	noiseRng_ = hash32(static_cast<uint64_t>(static_cast<uint32_t>(seed)) ^ 0x7265636f7264ull) | 1u;
	bedRng_ = hash32(static_cast<uint64_t>(static_cast<uint32_t>(seed)) ^ 0x626564ull) | 1u;
	poisson_.seed(static_cast<uint64_t>(static_cast<uint32_t>(seed)) ^ 0x63616e646c65ull);
	for (size_t i = 0; i < scratchAt_.size(); ++i) {
		scratchAt_[i] = hash32(static_cast<uint64_t>(static_cast<uint32_t>(seed)) * 31u + 101u + i) / 4294967296.0;
		scratchSize_[i] = 0.06 + 0.2 * (hash32(static_cast<uint64_t>(static_cast<uint32_t>(seed)) * 37u + 211u + i) / 4294967296.0);
	}
}

void Candle::reset() noexcept {
	layers_ = {};
	std::fill(e_.begin(), e_.end(), 0.0f);
	std::fill(se_.begin(), se_.end(), 0.0f);
	std::fill(in_.begin(), in_.end(), 0.0f);
	std::fill(olaL_.begin(), olaL_.end(), 0.0f);
	std::fill(olaR_.begin(), olaR_.end(), 0.0f);
	std::fill(outPhase_.begin(), outPhase_.end(), 0.0);
	std::fill(lastPower_.begin(), lastPower_.end(), 0.0f);
	std::fill(prevPhase_.begin(), prevPhase_.end(), 0.0f);
	std::fill(stopBuf_.begin(), stopBuf_.end(), 0.0f);
	std::fill(itdL_.begin(), itdL_.end(), 0.0f);
	std::fill(itdR_.begin(), itdR_.end(), 0.0f);
	inAt_ = hopCount_ = olaAt_ = olaLive_ = 0;
	analysed_ = false;
	gathering_ = -1;
	serial_ = 0;
	bands_ = {};
	stopBandCount_ = 1;
	bandMix_ = 0.0;
	stopAt_ = itdAt_ = 0;
	splitLow_ = {};
	splitHigh_ = {};
	splitAp_ = {};
	stopHeld_ = stopByTrig_ = false;
	stopHold_ = -1;
	impact_ = 0.0;
	onsetLowL_ = onsetLowR_ = 0.0;
	onsetFast_ = onsetSlow_ = 0.0f;
	armed_ = true;
	sinceHit_ = minHitSamples_;
	trigEdge_.reset();
	trigRose_ = lightPending_ = false;
	asks_ = lastAskAt_ = samplesSeen_ = 0;
	blobShare_ = blobLevelWas_ = 0.0;
	beats_ = 0.0;
	lastStep_ = 0;
	lineCrossed_ = false;
	clockRate_ = -1;
	resyncPending_ = true;
	notes_ = {};
	hits_ = lights_ = blobCount_ = blobDraws_ = splatCount_ = dropletCount_ = folds_ = framesRun_ = 0;
	ringPower_ = {};
	ringRunning_ = {};
	walk_ = walkTarget_ = {};
	gust_ = flame_ = flameFrom_ = flameStep_ = 0.0;
	turn_ = warp_ = warpTarget_ = flutter_ = wowCents_ = 0.0;
	presence_ = follow_ = 0.0;
	followRef_ = kNoiseFollowFloor;
	cluster_ = clusterTarget_ = 0.5;
	clickVoices_ = {};
	nextClick_ = 0;
	pinkA_ = pinkB_ = pinkC_ = hissLow_ = hissLow2_ = hissLift_ = {};
	rumbleA_ = rumbleB_ = humPhase_ = 0.0;
	burstLeft_ = 0;
	noiseL_ = 0.0;
	clicks_ = scratchHits_ = spits_ = pops_ = thumps_ = grains_ = 0;
	bedA_ = bedB_ = bedC_ = digiLow_ = {};
	roar_ = roar2_ = grain_ = thump_ = thumpPhase_ = 0.0;
	dustBand_ = popLow_ = playLow_ = {};
	toneNoise_ = toneWet_ = {};
	playHigh_ = {};
	popLeft_ = 0;
	popEnv_ = 0.0;
	cutHp_ = cutLp_ = {};
	cutEnv_ = 0.0;
	cutWasOn_ = false;
	wearLatched_ = -1.0f;
	seedFrom(target_.seed);
	tickPhase_ = 0;
	quietSamples_ = quietLimit_;
	hp_.reset();
	mix_.reset();
	tapeLevel_.reset();
	dryLevel_.reset();
	std::fill(dryLine_.begin(), dryLine_.end(), 0.0f);
	dryAt_ = 0;
	dryDelay_ = 0.0;
	impactLevel_.reset();
	fadeGain_ = 1.0;
}

double Candle::nextUnit() noexcept {
	rng_ ^= rng_ << 13;
	rng_ ^= rng_ >> 17;
	rng_ ^= rng_ << 5;
	return static_cast<double>(rng_) / 4294967296.0;
}

double Candle::sideAt(uint64_t serial, double octaves) const noexcept {
	// A SEEDED VALUE EVERY kSideOctaves along the candle, eased between, so a drip's neighbours fall near it.
	const double x = std::max(0.0, octaves) / kSideOctaves;
	const auto i = static_cast<uint64_t>(x);
	const double t = x - static_cast<double>(i);
	const uint64_t key = (serial * 1000003ull) ^ (static_cast<uint64_t>(static_cast<uint32_t>(seedLatched_)) << 40);
	const double a = hash32(key + i) / 2147483648.0 - 1.0;
	const double b = hash32(key + i + 1) / 2147483648.0 - 1.0;
	const double s = t * t * (3.0 - 2.0 * t);
	return a + (b - a) * s;
}

bool Candle::holdsTail() const noexcept {
	for (const Layer& l : layers_) {
		if (l.kind != Kind::Free && l.kind != Kind::Gather) {
			return true;
		}
	}
	// PLAY IS A RECORD THAT KEEPS TURNING: it sustains by design, so it stays awake while Noise is up.
	if (olaLive_ > 0 || impact_ > 0.0 || (presence_ > 0.0 && target_.noise > 0.0f) || popLeft_ > 0) {
		return true;
	}
	for (const Click& c : clickVoices_) {
		if (c.on) {
			return true;
		}
	}
	for (int b = 0; b < kStopBands; ++b) {
		if (bands_[static_cast<size_t>(b)].phase != StopPhase::Live) {
			return true;
		}
	}
	return quietSamples_ < quietLimit_;
}

int Candle::layersForTest(Kind kind) const noexcept {
	int n = 0;
	for (const Layer& l : layers_) {
		n += l.kind == kind ? 1 : 0;
	}
	return n;
}

double Candle::speedAtForTest(int k) const noexcept {
	const double s = static_cast<double>(speedLevel_[static_cast<size_t>(k)]) / (kSpeedLevels - 1);
	return std::exp2(kDripOctaves * (2.0 * s - 1.0));
}

int Candle::freeLayer() noexcept {
	for (int i = 0; i < kLayers; ++i) {
		if (layers_[static_cast<size_t>(i)].kind == Kind::Free) {
			return i;
		}
	}
	return -1;
}

void Candle::fold() noexcept {
	// NO LAYER FREE: the faintest wax is FOLDED into the wax nearest it in age — its power added bin by bin, its
	// frequency and place weighted by power — so nothing is cut off, only aged a little.
	int faint = -1;
	for (int i = 0; i < kLayers; ++i) {
		const Layer& l = layers_[static_cast<size_t>(i)];
		if (l.kind == Kind::Wax && (faint < 0 || l.power < layers_[static_cast<size_t>(faint)].power)) {
			faint = i;
		}
	}
	if (faint < 0) {
		return;
	}
	int into = -1;
	for (int i = 0; i < kLayers; ++i) {
		const Layer& l = layers_[static_cast<size_t>(i)];
		if (i != faint && l.kind == Kind::Wax
		    && (into < 0 || std::fabs(l.age - layers_[static_cast<size_t>(faint)].age)
		                        < std::fabs(layers_[static_cast<size_t>(into)].age - layers_[static_cast<size_t>(faint)].age))) {
			into = i;
		}
	}
	if (into >= 0) {
		const auto merge = [&](std::vector<float>& e, std::vector<float>& f, std::vector<float>& u) {
			for (int k = 0; k < bins_; ++k) {
				const size_t a = at(faint, k);
				const size_t b = at(into, k);
				const double pa = static_cast<double>(e[a]) * e[a];
				const double pb = static_cast<double>(e[b]) * e[b];
				const double p = pa + pb;
				if (p > 0.0) {
					f[b] = static_cast<float>((pa * f[a] + pb * f[b]) / p);
					u[b] = static_cast<float>((pa * u[a] + pb * u[b]) / p);
					e[b] = static_cast<float>(std::sqrt(p));
				}
			}
		};
		merge(e_, f_, u_);
		merge(se_, sf_, su_);
		layers_[static_cast<size_t>(into)].smoke = layers_[static_cast<size_t>(into)].smoke || layers_[static_cast<size_t>(faint)].smoke;
	}
	layers_[static_cast<size_t>(faint)] = Layer {};
	++folds_;
}

void Candle::analyse() noexcept {
	// THE NEWEST n_ SAMPLES OF THE MID, windowed, transformed. Each bin's amplitude in input units (a full-scale sine at a
	// bin's centre reads 1 there: Hann's coherent gain is a half, and a real sine's half its amplitude), and its
	// instantaneous frequency from the phase's advance over the hop.
	for (int i = 0; i < n_; ++i) {
		frame_[i] = in_[static_cast<size_t>((inAt_ + i) % n_)] * window_[static_cast<size_t>(i)];
	}
	pffft_transform_ordered(setup_, frame_, spec_, work_, PFFFT_FORWARD);
	const double toAmp = 4.0 / n_;
	const double expect = kTwoPi * hop_ / n_;
	for (int k = 1; k < bins_ - 1; ++k) {
		const double re = spec_[2 * k];
		const double im = spec_[2 * k + 1];
		const auto kk = static_cast<size_t>(k);
		mag_[kk] = static_cast<float>(std::sqrt(re * re + im * im) * toAmp);
		const double ph = std::atan2(im, re);
		const double dev = princarg(ph - prevPhase_[kk] - expect * k);
		inFreq_[kk] = static_cast<float>(k + dev / expect);
		inPhase_[kk] = static_cast<float>(ph);
		prevPhase_[kk] = static_cast<float>(ph);
	}
	mag_[0] = mag_[static_cast<size_t>(bins_ - 1)] = 0.0f;
	analysed_ = true;
}

void Candle::gatherFrame(Layer& l, int index) noexcept {
	// TAKING THE INPUT IN: power summed, frequency summed by power, over the frames of the gather.
	for (int k = 1; k < bins_ - 1; ++k) {
		const size_t a = at(index, k);
		const double p = static_cast<double>(mag_[static_cast<size_t>(k)]) * mag_[static_cast<size_t>(k)];
		const double before = static_cast<double>(e_[a]);
		e_[a] = static_cast<float>(before + p);
		f_[a] = static_cast<float>(f_[a] + p * inFreq_[static_cast<size_t>(k)]);
	}
	++l.frames;
}

void Candle::soakFrame(double dt) noexcept {
	// THE INPUT's SLOW LEVEL (the onset detector's slow follower) sets how fast it soaks in; silent, nothing moves.
	const double share = soakShareOf(target_.soak, static_cast<double>(onsetSlow_), dt);
	if (share <= 0.0) {
		return;
	}
	// THE NEWEST HELD LAYER, not one a light let go; with none, a new one, empty, for the sound to soak into.
	int idx = -1;
	for (int i = 0; i < kLayers; ++i) {
		const Layer& l = layers_[static_cast<size_t>(i)];
		if (l.kind == Kind::Wax && !l.letGo && (idx < 0 || l.serial > layers_[static_cast<size_t>(idx)].serial)) {
			idx = i;
		}
	}
	if (idx < 0) {
		idx = freeLayer();
		if (idx < 0) {
			fold();
			idx = freeLayer();
		}
		if (idx < 0) {
			return;
		}
		Layer& l = layers_[static_cast<size_t>(idx)];
		l = Layer {};
		l.kind = Kind::Wax;
		l.serial = ++serial_;
		l.swing = nextUnit() < 0.5 ? -1.0 : 1.0;
		for (int k = 0; k < bins_; ++k) {
			e_[at(idx, k)] = se_[at(idx, k)] = 0.0f;
			f_[at(idx, k)] = sf_[at(idx, k)] = static_cast<float>(k);
			u_[at(idx, k)] = su_[at(idx, k)] = 0.0f;
		}
	}
	Layer& l = layers_[static_cast<size_t>(idx)];
	double power = 0.0;
	for (int k = 1; k < bins_ - 1; ++k) {
		const size_t a = at(idx, k);
		const double held = static_cast<double>(e_[a]) * e_[a];
		const double in = static_cast<double>(mag_[static_cast<size_t>(k)]) * mag_[static_cast<size_t>(k)];
		const double p = (1.0 - share) * held + share * in;
		// ITS FREQUENCY the power's mean of what it held and what came in; a bin new to it takes its place round the head.
		const double freq = p > 0.0 ? ((1.0 - share) * held * f_[a] + share * in * inFreq_[static_cast<size_t>(k)]) / p
		                            : static_cast<double>(k);
		if (held <= 0.0 && in > 0.0) {
			u_[a] = static_cast<float>(sideAt(l.serial, std::log2(std::max(1.0e-3, freq * binHz_ / kRingLowHz))));
		}
		const double m = std::sqrt(p);
		e_[a] = static_cast<float>(m < kSnap ? 0.0 : m);
		f_[a] = static_cast<float>(freq);
		power += p;
	}
	l.power = power;
}

void Candle::release(int index) noexcept {
	// A GATHER RELEASED: its mean power at its norm, its frequency the power's mean, a place along the candle, and with
	// Smoke up a share of it rising instead.
	Layer& l = layers_[static_cast<size_t>(index)];
	const double frames = std::max(1, l.frames);
	const double smokeShare = kMaxSmokeShare * std::clamp(static_cast<double>(target_.smoke), 0.0, 1.0);
	const double keep = std::sqrt(1.0 - smokeShare);
	const double rise = std::sqrt(smokeShare);
	double peak = 0.0;
	double power = 0.0;
	for (int k = 0; k < bins_; ++k) {
		const size_t a = at(index, k);
		const double p = static_cast<double>(e_[a]);
		const double freq = p > 0.0 ? static_cast<double>(f_[a]) / p : static_cast<double>(k);
		const double m = std::sqrt(p / frames) * l.norm;
		const double oct = std::log2(std::max(1.0e-3, freq * binHz_ / kRingLowHz));
		const float side = static_cast<float>(sideAt(l.serial, oct));
		e_[a] = static_cast<float>(m * keep);
		f_[a] = static_cast<float>(freq);
		u_[a] = side;
		se_[a] = static_cast<float>(m * rise);
		sf_[a] = static_cast<float>(freq);
		su_[a] = side;
		peak = std::max(peak, m);
		power += m * m;
	}
	l.kind = Kind::Wax;
	l.age = 0.0;
	l.smoke = smokeShare > 0.0;
	l.power = power;
	l.startPeak = peak;
	l.swing = nextUnit() < 0.5 ? -1.0 : 1.0;
	if (peak < kLayerFloor) {
		l = Layer {};
	}
	if (gathering_ == index) {
		gathering_ = -1;
	}
}

void Candle::breakBlob(bool forced) noexcept {
	// A BLOB BREAKS OFF THE THICKEST WAX: the loudest bin of the loudest layer, Blob Size wide around it, moved out of
	// its layer into one of its own.
	int from = -1;
	for (int i = 0; i < kLayers; ++i) {
		const Layer& l = layers_[static_cast<size_t>(i)];
		if (l.kind == Kind::Wax && (from < 0 || l.power > layers_[static_cast<size_t>(from)].power)) {
			from = i;
		}
	}
	const int to = freeLayer();
	if (from < 0 || to < 0) {
		return;
	}
	int centre = -1;
	float best = 0.0f;
	for (int k = 1; k < bins_ - 1; ++k) {
		const float m = e_[at(from, k)];
		if (m > best) {
			best = m;
			centre = k;
		}
	}
	if (centre < 0 || best < kLayerFloor) {
		return;
	}
	const double half = 0.5 * blobOctavesOf(target_.blobSize);
	const double c = f_[at(from, centre)];
	const int lo = std::max(1, static_cast<int>(std::floor(c * std::exp2(-half))));
	const int hi = std::min(bins_ - 2, static_cast<int>(std::ceil(c * std::exp2(half))));
	Layer& b = layers_[static_cast<size_t>(to)];
	b = Layer {};
	b.kind = Kind::Blob;
	b.serial = ++serial_;
	b.age = 0.0;
	b.swing = layers_[static_cast<size_t>(from)].swing;
	for (int k = 0; k < bins_; ++k) {
		const size_t d = at(to, k);
		e_[d] = se_[d] = 0.0f;
		f_[d] = sf_[d] = static_cast<float>(k);
		u_[d] = su_[d] = 0.0f;
	}
	double power = 0.0;
	for (int k = lo; k <= hi; ++k) {
		const size_t s = at(from, k);
		const size_t d = at(to, k);
		e_[d] = e_[s];
		f_[d] = f_[s];
		u_[d] = u_[s];
		power += static_cast<double>(e_[s]) * e_[s];
		e_[s] = 0.0f;
	}
	b.power = power;
	lastBreakPower_ = power;
	++blobCount_;
	(void)forced;
}

void Candle::moveLayer(int index, double accel, double dt) noexcept {
	// THE DRIP LAW, one hop: every bin's wax moves from frequency F to F x 2^(-d), d the octaves its speed falls over
	// the hop — accel x speed x ((age + dt)^2 - age^2) / 2 — and its energy is split between the two bins it lands
	// between, so the power is kept. At Pool it stops. Smoke moves the same way up. Then the layer fades.
	Layer& l = layers_[static_cast<size_t>(index)];
	const bool blob = l.kind == Kind::Blob;
	const double a = blob ? blobAccelOf(accel) : accel;
	const double age = blob ? l.age + kBlobHeadSeconds : l.age;
	const double base = 0.5 * a * ((age + dt) * (age + dt) - age * age);
	const bool still = base <= 0.0 || l.kind == Kind::Droplet || l.kind == Kind::Impact;
	const bool pool = poolOn(target_.pool) && !blob;
	const double poolBin = std::exp2(poolLog2()) / binHz_;
	double wax = kTwoPi; // per layer kind: the decay's length
	switch (l.kind) {
	case Kind::Droplet: wax = kDropletSeconds; break;
	case Kind::Impact: wax = kImpactSeconds; break;
	default: {
		const Wick w = static_cast<Wick>(std::clamp(target_.wick, 0, static_cast<int>(kWicks) - 1));
		const Wick heard = w == Wick::Stop ? Wick::Freeze : w;
		const double step = clockStepSeconds();
		wax = waxClocked(target_.wax) && heard == Wick::Freeze ? 0.0 : waxSecondsOf(heard, target_.wax, step);
		if (l.kind == Kind::Blob) {
			wax = 0.0; // A CLUMP KEEPS ITS LEVEL as it falls: it gives it all to its splat
		}
		if (l.letGo) {
			wax = wax > 0.0 ? std::min(wax, step) : step; // LET GO: over a clock step
		}
		break;
	}
	}
	const double g = decayOver(dt, wax);
	const double gSmoke = decayOver(dt, wax > 0.0 ? wax * kSmokeDecayShare : 0.0);
	// THE SPEED LEVELS' RATIOS this hop: 2^(-base x speed) for each quantised speed.
	std::array<double, kSpeedLevels> ratio {};
	for (int j = 0; j < kSpeedLevels; ++j) {
		const double s = std::exp2(kDripOctaves * (2.0 * j / (kSpeedLevels - 1) - 1.0));
		ratio[static_cast<size_t>(j)] = std::exp2(-base * s);
	}
	const double swing = kSwingPerOctave * l.swing;
	const bool wearOn = target_.wear > 0.0f && l.kind != Kind::Droplet && l.kind != Kind::Impact;
	double power = 0.0;
	double running = 0.0;
	double peak = 0.0;
	double fallP = 0.0;
	double fallOct = 0.0;
	const auto move = [&](std::vector<float>& e, std::vector<float>& f, std::vector<float>& u, bool up, double fade) {
		if (still) {
			for (int k = 0; k < bins_; ++k) {
				const size_t i = at(index, k);
				if (e[i] == 0.0f) {
					continue;
				}
				const double m = e[i] * fade * (wearOn ? wearGain_[static_cast<size_t>(k)] : 1.0f);
				e[i] = m < kLayerFloor * 1.0e-3 ? 0.0f : static_cast<float>(m);
				ringTotal_[static_cast<size_t>(binRing_[static_cast<size_t>(k)])] += m * m;
				power += m * m;
				peak = std::max(peak, m);
			}
			return;
		}
		std::fill(tmpP_.begin(), tmpP_.end(), 0.0);
		std::fill(tmpF_.begin(), tmpF_.end(), 0.0);
		std::fill(tmpU_.begin(), tmpU_.end(), 0.0);
		for (int k = 1; k < bins_ - 1; ++k) {
			const size_t i = at(index, k);
			const double m = e[i];
			if (m == 0.0) {
				continue;
			}
			const double from = f[i];
			const double r = ratio[speedLevel_[static_cast<size_t>(k)]];
			double to = up ? from / r : from * r;
			bool moved = true;
			if (pool && !up) {
				if (from <= poolBin * (1.0 + 1.0e-9)) {
					to = from;
					moved = false;
				}
				else if (to < poolBin) {
					to = poolBin;
				}
			}
			if (to < 0.5 || to > bins_ - 1.5) {
				continue;
			}
			const double worn = wearOn ? wearGain_[static_cast<size_t>(k)] : 1.0f;
			const double p = m * m * fade * fade * worn * worn;
			const double octs = moved ? std::fabs(std::log2(from / to)) : 0.0;
			const double side = std::clamp(static_cast<double>(u[i]) + swing * octs, -1.0, 1.0);
			const auto j0 = static_cast<int>(std::floor(to));
			const double w1 = to - j0;
			const auto put = [&](int j, double w) {
				if (w <= 0.0 || j < 1 || j > bins_ - 2) {
					return;
				}
				const auto jj = static_cast<size_t>(j);
				tmpP_[jj] += w * p;
				tmpF_[jj] += w * p * to;
				tmpU_[jj] += w * p * side;
			};
			put(j0, 1.0 - w1);
			put(j0 + 1, w1);
			running += moved ? p : 0.0;
			if (!up) {
				fallP += p;
				fallOct += p * octs;
			}
			// THE PICTURE's RINGS: how much of each ring's wax is running, and how fast (octaves this hop).
			{
				const auto ring = static_cast<size_t>(binRing_[static_cast<size_t>(k)]);
				ringTotal_[ring] += p;
				if (moved) {
					ringMoving_[ring] += p;
					ringOctaves_[ring] += p * octs * (up ? -1.0 : 1.0);
				}
			}
		}
		for (int k = 0; k < bins_; ++k) {
			const size_t i = at(index, k);
			const auto kk = static_cast<size_t>(k);
			const double p = tmpP_[kk];
			if (p < kLayerFloor * kLayerFloor * 1.0e-6) {
				e[i] = 0.0f;
				continue;
			}
			e[i] = static_cast<float>(std::sqrt(p));
			f[i] = static_cast<float>(tmpF_[kk] / p);
			u[i] = static_cast<float>(tmpU_[kk] / p);
			power += p;
			peak = std::max(peak, std::sqrt(p));
		}
	};
	move(e_, f_, u_, false, g);
	if (l.smoke && target_.smokeOn) { // SMOKE OFF: it is not moved, nor heard — no work
		move(se_, sf_, su_, true, gSmoke);
	}
	l.power = power;
	l.running = running;
	l.age += dt;
	if (blob && fallP > 0.0) {
		l.fallen += fallOct / fallP;
	}
	if (l.kind != Kind::Blob && (peak < kLayerFloor || (l.kind == Kind::Wax && peak < kSpentShare * l.startPeak))) {
		l = Layer {};
	}
	else if (l.kind == Kind::Blob && peak < kLayerFloor) {
		l = Layer {};
	}
}

void Candle::splat(int index) noexcept {
	// A BLOB LANDS: at Splat 0 softly — into the pool as wax, or out of hearing; else dealt to droplets moved up by a
	// seeded share of Splat x kSplatOctaves each, every one its own place, and an impact of noise at its level.
	Layer& b = layers_[static_cast<size_t>(index)];
	++splatCount_;
	// SPLAT OFF (the mixer's switch): a blob lands as at Splat 0, no droplets made — no work.
	const double splatAmt = target_.splatOn ? std::clamp(static_cast<double>(target_.splat), 0.0, 1.0) : 0.0;
	if (splatAmt <= 0.0) {
		if (poolOn(target_.pool)) {
			b.kind = Kind::Wax;
			b.age = 0.0;
		}
		else {
			b = Layer {};
		}
		return;
	}
	const int count = dropletsOf(target_.splat);
	const double share = std::sqrt(1.0 / count);
	double level = 0.0;
	for (int k = 0; k < bins_; ++k) {
		level += static_cast<double>(e_[at(index, k)]) * e_[at(index, k)];
	}
	lastSplatPower_ = level;
	lastSplatFallen_ = b.fallen;
	lastLiftMin_ = 1.0e9;
	level = std::sqrt(level);
	for (int d = 0; d < count; ++d) {
		const int to = freeLayer();
		if (to < 0) {
			break;
		}
		Layer& l = layers_[static_cast<size_t>(to)];
		l = Layer {};
		l.kind = Kind::Droplet;
		l.serial = ++serial_;
		l.place = nextUnit();
		// BOUNCED BACK UP most of the way it fell, and on by Splat: a splat is bright, not the thud at the bottom.
		const double rebound = kRebound * b.fallen * (kReboundMin + (1.0 - kReboundMin) * nextUnit());
		const double lift = std::exp2(rebound + splatAmt * kSplatOctaves * (0.15 + 0.85 * nextUnit()));
		lastLiftMin_ = std::min(lastLiftMin_, lift);
		const float side = static_cast<float>(2.0 * nextUnit() - 1.0);
		for (int k = 0; k < bins_; ++k) {
			const size_t dd = at(to, k);
			e_[dd] = se_[dd] = 0.0f;
		}
		for (int k = 1; k < bins_ - 1; ++k) {
			const size_t s = at(index, k);
			if (e_[s] == 0.0f) {
				continue;
			}
			const double to2 = static_cast<double>(f_[s]) * lift;
			const auto j = static_cast<int>(std::lround(to2));
			if (j < 1 || j > bins_ - 2) {
				continue;
			}
			const size_t dd = at(to, j);
			const double p = static_cast<double>(e_[dd]) * e_[dd] + static_cast<double>(e_[s]) * e_[s] * share * share * kSplatBoost * kSplatBoost;
			e_[dd] = static_cast<float>(std::sqrt(p));
			f_[dd] = static_cast<float>(to2);
			u_[dd] = side;
		}
		++dropletCount_;
	}
	// THE IMPACT: noise flat to the candle's top third, at Splat x kImpactGain of the blob's level.
	const int to = freeLayer();
	if (to >= 0) {
		Layer& l = layers_[static_cast<size_t>(to)];
		l = Layer {};
		l.kind = Kind::Impact;
		l.serial = ++serial_;
		const int top = std::max(2, std::min(bins_ - 2, static_cast<int>(8000.0 / binHz_)));
		const double each = level * splatAmt * kImpactGain * kSplatBoost / std::sqrt(static_cast<double>(top));
		const float side = static_cast<float>(2.0 * nextUnit() - 1.0);
		for (int k = 0; k < bins_; ++k) {
			const size_t dd = at(to, k);
			e_[dd] = (k >= 1 && k <= top) ? static_cast<float>(each) : 0.0f;
			f_[dd] = static_cast<float>(k);
			u_[dd] = side;
			se_[dd] = 0.0f;
		}
	}
	b = Layer {};
}

void Candle::latch() noexcept {
	// THE CONTROL GRID: Mix, HP Wet, the seed, and the Drip field's speed per bin when Drip moves.
	if (target_.seed != seedLatched_) {
		seedFrom(target_.seed);
	}
	// THE NOISE's FOLLOWER: Attack up, Decay down.
	followUp_ = static_cast<double>(target_.noiseAttack) <= kNoiseAttackLog2Min + 1.0e-6
	                ? 1.0 // at the bottom, at once: a peak follower
	                : 1.0 - std::exp(-1.0 / (noiseEnvSecondsOf(target_.noiseAttack, kNoiseAttackLog2Min, kNoiseAttackLog2Max) * sampleRate_));
	presenceDown_ = 1.0 - std::exp(-1.0 / (noiseEnvSecondsOf(target_.noiseDecay, kNoiseDecayLog2Min, kNoiseDecayLog2Max) * sampleRate_));
	const float drip = std::clamp(target_.drip, 0.0f, 1.0f);
	if (drip != dripLatched_) {
		dripLatched_ = drip;
		for (int k = 0; k < bins_; ++k) {
			const double oct = std::log2(std::max(1.0, k * binHz_) / kRingLowHz);
			const double field = drip > 0.0f ? dripFieldAt(drip_, oct) : 0.0;
			const double e = std::clamp(static_cast<double>(drip) * field, -1.0, 1.0);
			speedLevel_[static_cast<size_t>(k)] =
			    static_cast<uint8_t>(std::lround((e + 1.0) * 0.5 * (kSpeedLevels - 1)));
		}
	}
	// WEAR: each bin's extra fade a hop.
	const float wear = std::clamp(target_.wear, 0.0f, 1.0f);
	if (wear != wearLatched_) {
		wearLatched_ = wear;
		const double dt = static_cast<double>(hop_) / sampleRate_;
		for (int k = 0; k < bins_; ++k) {
			const double t = wearSecondsOf(wear, k * binHz_);
			wearGain_[static_cast<size_t>(k)] = t > 0.0 ? static_cast<float>(decayOver(dt, t)) : 1.0f;
		}
	}
	// THE CUT's BAND, its corners on the grid.
	if (target_.cut > 0.0f) {
		const auto coef = [&](double hz) {
			const double g = std::tan(kPi * std::min(hz, 0.45 * sampleRate_) / sampleRate_);
			const double a1 = 1.0 / (1.0 + g * (g + 1.4142135623730951));
			return std::array<float, 3> { static_cast<float>(a1), static_cast<float>(g * a1), static_cast<float>(g * g * a1) };
		};
		cutHpCoef_ = coef(cutHighpassOf(target_.cut));
		cutLpCoef_ = coef(cutLowpassOf(target_.cut));
	}
	// THE NOISE's FILTER, its corners on the grid.
	{
		const auto kind = static_cast<NoiseFilterZone>(std::clamp(target_.noiseFilterKind, 0, static_cast<int>(kNoiseFilterZones) - 1));
		noiseFilter_ = noiseFilterOf(kind, sweepOf(target_.noiseFilterValues[static_cast<size_t>(kind)]));
		noiseFilterOn_ = noiseFilter_.lowpass > 0.0 || noiseFilter_.highpass > 0.0 || noiseFilter_.bandHz > 0.0;
		const auto coef = [&](double hz) {
			const double g = std::tan(kPi * std::min(std::max(hz, 1.0), 0.45 * sampleRate_) / sampleRate_);
			const double a1 = 1.0 / (1.0 + g * (g + 1.4142135623730951));
			return std::array<float, 3> { static_cast<float>(a1), static_cast<float>(g * a1), static_cast<float>(g * g * a1) };
		};
		nfLowCoef_ = coef(noiseFilter_.lowpass);
		nfHighCoef_ = coef(noiseFilter_.highpass);
		nfBandCoef_ = coef(noiseFilter_.bandHz);
	}
	// THE PLAYBACK's TOP, duller as the record ages (Crackle's value, or Record's).
	{
		const auto kind = static_cast<NoiseKind>(std::clamp(target_.noiseKind, 0, static_cast<int>(kNoiseKinds) - 1));
		const double age = std::clamp(static_cast<double>(target_.noiseValues[static_cast<size_t>(kind)]), 0.0, 1.0);
		const double g = std::tan(kPi * std::min(playbackHzOf(age), 0.45 * sampleRate_) / sampleRate_);
		const double a1 = 1.0 / (1.0 + g * (g + 1.4142135623730951));
		playCoef_ = { static_cast<float>(a1), static_cast<float>(g * a1), static_cast<float>(g * g * a1) };
	}
	flickerTick();
	mix_.set(std::clamp(target_.mix, 0.0f, 1.0f));
	tapeLevel_.set(static_cast<float>(levelOf(target_.waxLevel)));
	dryLevel_.set(static_cast<float>(levelOf(target_.dryLevel)));
	impactLevel_.set(static_cast<float>(levelOf(target_.splatLevel, kSplatLevelMax)));
	const bool hpOn = static_cast<double>(target_.hpWet) > fx::kWetHighpassLog2Min + 1.0e-6;
	hp_.set(fx::highpassAt(hpOn, std::exp2(static_cast<double>(target_.hpWet)), sampleRate_, kHpNyquistFraction));
	subThru_ = target_.subThru && hpOn;
}

void Candle::startMelt() noexcept {
	// A MELT SLICE: gathers for meltSliceSeconds, released at meltNormOf so the slices still fading sum to the input.
	int idx = freeLayer();
	if (idx < 0) {
		fold();
		idx = freeLayer();
	}
	if (idx < 0) {
		return;
	}
	const double dt = static_cast<double>(hop_) / sampleRate_;
	const double wax = waxSecondsOf(Wick::Melt, target_.wax, clockStepSeconds());
	const double slice = meltSliceSeconds(wax);
	Layer& l = layers_[static_cast<size_t>(idx)];
	l = Layer {};
	l.kind = Kind::Gather;
	l.serial = ++serial_;
	l.framesWanted = std::max(1, static_cast<int>(std::lround(slice / dt)));
	l.norm = meltNormOf(l.framesWanted * dt, wax);
	for (int k = 0; k < bins_; ++k) {
		e_[at(idx, k)] = f_[at(idx, k)] = 0.0f;
		se_[at(idx, k)] = 0.0f;
	}
	gathering_ = idx;
}

void Candle::frame(bool lit) noexcept {
	const Wick wick = static_cast<Wick>(std::clamp(target_.wick, 0, static_cast<int>(kWicks) - 1));
	const double dt = static_cast<double>(hop_) / sampleRate_;
	analysed_ = false;
	// THE WICK: Freeze lights a gather of Catch; Melt gathers slice after slice, and a light knocks a blob off.
	if (wick == Wick::Freeze && lit) {
		if (gathering_ >= 0) {
			release(gathering_);
		}
		// AT BURN's CLOCK, A LIGHT LETS THE HELD GO too: what it catches takes the held moment's place.
		if (waxClocked(target_.wax)) {
			for (Layer& l : layers_) {
				if (l.kind == Kind::Wax) {
					l.letGo = true;
				}
			}
		}
		int idx = freeLayer();
		if (idx < 0) {
			fold();
			idx = freeLayer();
		}
		if (idx >= 0) {
			Layer& l = layers_[static_cast<size_t>(idx)];
			l = Layer {};
			l.kind = Kind::Gather;
			l.serial = ++serial_;
			l.framesWanted = std::max(1, static_cast<int>(std::lround(std::exp2(static_cast<double>(target_.catchLog2)) / dt)));
			for (int k = 0; k < bins_; ++k) {
				e_[at(idx, k)] = f_[at(idx, k)] = 0.0f;
				se_[at(idx, k)] = 0.0f;
			}
			gathering_ = idx;
		}
	}
	// AT BURN's CLOCK, A GRID LINE LETS GO what was caught half a step ago and more.
	if (wick == Wick::Freeze && lineCrossed_ && waxClocked(target_.wax)) {
		const double half = 0.5 * clockStepSeconds();
		for (Layer& l : layers_) {
			if (l.kind == Kind::Wax && l.age >= half) {
				l.letGo = true;
			}
		}
	}
	lineCrossed_ = false;
	if (wick == Wick::Melt && gathering_ < 0) {
		startMelt();
	}
	// THE ANALYSIS RUNS EVERY HOP outside Stop, so a gather's first frame has a phase a hop old to measure its
	// frequency against.
	if (wick != Wick::Stop) {
		analyse();
	}
	if (wick == Wick::Freeze && target_.soak > 0.0f) {
		soakFrame(dt);
	}
	if (gathering_ >= 0) {
		Layer& g = layers_[static_cast<size_t>(gathering_)];
		if (wick == Wick::Stop) {
			release(gathering_);
		}
		else {
			gatherFrame(g, gathering_);
			if (g.frames >= g.framesWanted) {
				release(gathering_);
				// MELT's NEXT SLICE starts at once, so no frame of the input goes ungathered.
				if (wick == Wick::Melt) {
					startMelt();
				}
			}
		}
	}
	// BLOBS: a light in Melt knocks one off; Blobs breaks them off at its rate.
	if (wick != Wick::Stop) {
		if (wick == Wick::Melt && lit) {
			breakBlob(true);
		}
		// THE CHANCE FOLLOWS THE INPUT: its slow level, and that level's rise since the last hop.
		const double level = static_cast<double>(onsetSlow_);
		blobShare_ = blobShareOf(level, (level - blobLevelWas_) / dt);
		blobLevelWas_ = level;
		const double chance = std::clamp(static_cast<double>(target_.blobs), 0.0, 1.0) * kMaxBlobsPerSecond * blobShare_ * dt;
		if (chance > 0.0 && nextUnit() < chance) {
			// A DRAW: a blob breaks off if a layer is free for it — at the busiest, splats' droplets hold them all, and
			// the candle sheds no more until they fade.
			++blobDraws_;
			breakBlob(false);
		}
	}
	ringTotal_ = {};
	ringMoving_ = {};
	ringOctaves_ = {};
	// EVERY LAYER MOVES AND FADES; a blob that has reached the pool (or the base) splats.
	// FLICKER: the flame flaring runs the wax up to half again as fast.
	const double flare = std::max(0.0, 0.5 * (flame_ + std::clamp(static_cast<double>(target_.flicker), 0.0, 1.0)));
	const double accel = accelOf(target_.heat) * (1.0 + kFlickerHeat * flare);
	const double landBin = (poolOn(target_.pool) ? std::exp2(poolLog2()) : kBaseHz) / binHz_;
	for (int i = 0; i < kLayers; ++i) {
		Layer& l = layers_[static_cast<size_t>(i)];
		if (l.kind == Kind::Free || l.kind == Kind::Gather) {
			continue;
		}
		moveLayer(i, accel, dt);
		if (l.kind == Kind::Blob) {
			double p = 0.0;
			double fp = 0.0;
			for (int k = 1; k < bins_ - 1; ++k) {
				const double m = e_[at(i, k)];
				p += m * m;
				fp += m * m * f_[at(i, k)];
			}
			if (p <= 0.0 || fp / p <= landBin * 1.02) {
				splat(i);
			}
		}
	}
	synthesise();
	++framesRun_;
}

void Candle::synthesise() noexcept {
	// EVERY LAYER INTO EACH EAR's SPECTRUM, as powers (the layers are independent, so their powers add). Halo puts a
	// bin's wax at its place: the far ear through the shadow, and late by the head's time as a phase turn.
	const double halo = std::clamp(static_cast<double>(target_.halo), 0.0, 1.0);
	const double splatWidth = std::clamp(static_cast<double>(target_.splat), 0.0, 1.0);
	bool any = false;
	for (const Layer& l : layers_) {
		any = any || (l.kind != Kind::Free && l.kind != Kind::Gather);
	}
	if (!any) {
		ringPower_ = {};
		ringRunning_ = {};
		ringFall_ = {};
		std::fill(lastPower_.begin(), lastPower_.end(), 0.0f);
		return;
	}
	std::fill(accL_.begin(), accL_.end(), 0.0);
	std::fill(accR_.begin(), accR_.end(), 0.0);
	std::fill(accT_.begin(), accT_.end(), 0.0);
	std::fill(accF_.begin(), accF_.end(), 0.0);
	std::fill(accN_.begin(), accN_.end(), 0.0);
	std::fill(tmpP_.begin(), tmpP_.end(), 0.0);
	const auto bins = static_cast<size_t>(bins_);
	// THE MIXER: each generator's layers at its fader's level (`levelOf`, as a power its square); what it took is
	// counted, so the noise can follow the wax as it would be with every fader up.
	// A CHANNEL SWITCHED OFF is not summed at all (no work) and is no part of what the noise follows.
	const double waxGain = target_.waxOn ? levelOf(target_.waxLevel) : -1.0;
	const double blobGain = target_.blobsOn ? levelOf(target_.blobLevel) : -1.0;
	const double splatGain = target_.splatOn ? levelOf(target_.splatLevel, kSplatLevelMax) : -1.0;
	const double smokeGain = target_.smokeOn ? levelOf(target_.smokeLevel) : -1.0;
	double before = 0.0;
	double after = 0.0;
	const auto add = [&](int index, const std::vector<float>& e, const std::vector<float>& f, const std::vector<float>& u,
	                     double width, bool noise, double riding, double gain) {
		if (gain < 0.0) {
			return; // switched off
		}
		const double g2 = gain * gain;
		for (int k = 1; k < bins_ - 1; ++k) {
			const size_t i = at(index, k);
			const double m = e[i];
			if (m == 0.0) {
				continue;
			}
			const auto kk = static_cast<size_t>(k);
			before += m * m;
			const double p = m * m * g2;
			after += p;
			if (p == 0.0) {
				continue;
			}
			// A DROPLET RIDES THE TURNING POOL: its place is where the turn has carried it, the same for its every bin.
			const double side = width * (riding > -2.0 ? riding : static_cast<double>(u[i]));
			if (noise) {
				accN_[kk] += p;
				continue;
			}
			accF_[kk] += p * f[i];
			tmpP_[kk] += p;
			if (width <= 0.0) {
				accL_[kk] += p;
				accR_[kk] += p;
				continue;
			}
			const int q = std::min(kShadowSteps - 1, static_cast<int>(std::fabs(side) * (kShadowSteps - 1) + 0.5));
			const double sh = shadow_[static_cast<size_t>(q) * bins + kk];
			const double far = p * sh * sh;
			accL_[kk] += side > 0.0 ? far : p;
			accR_[kk] += side > 0.0 ? p : far;
			accT_[kk] += p * side;
		}
	};
	for (int i = 0; i < kLayers; ++i) {
		const Layer& l = layers_[static_cast<size_t>(i)];
		if (l.kind == Kind::Free || l.kind == Kind::Gather) {
			continue;
		}
		const double width = l.kind == Kind::Droplet || l.kind == Kind::Impact ? std::max(halo, 0.5 * splatWidth) : halo;
		const double riding = l.kind == Kind::Droplet ? std::sin(kTwoPi * (turn_ + l.place)) : -3.0;
		const bool splat = l.kind == Kind::Droplet || l.kind == Kind::Impact;
		add(i, e_, f_, u_, width, l.kind == Kind::Impact, riding, splat ? splatGain : l.kind == Kind::Blob ? blobGain : waxGain);
		if (l.smoke) {
			add(i, se_, sf_, su_, width, false, -3.0, smokeGain);
		}
	}
	fadeGain_ = before > 0.0 ? std::sqrt(after / before) : 1.0;
	// THE RESYNTHESIS, PHASE-LOCKED: each peak of the wax's spectrum advances its phase at the frequency its wax has
	// (the power's mean, Smear jittering it), and every bin of the peak's lobe takes the peak's phase turned by pi a bin
	// — a Hann-windowed partial's own relation — so a held or falling partial resynthesises whole, at any frequency,
	// however its bins came to hold it. A peak that was silent starts at the analysis' phase.
	const double smear = std::clamp(static_cast<double>(target_.smear), 0.0, 1.0);
	// WOW: the phase advance turned by the drift, so the pitch moves and the wax does not.
	const double wowRatio = wowCents_ != 0.0 ? std::exp2(wowCents_ / 1200.0) : 1.0;
	const bool stereo = halo > 0.0 || splatWidth > 0.0;
	const double scale = n_ / 4.0;
	ringPower_ = {};
	spec_[0] = spec_[1] = specR_[0] = specR_[1] = 0.0f;
	{
		const auto plain = [&](int k) { return tmpP_[static_cast<size_t>(k)]; };
		// THE PEAKS, and each bin's: the nearer peak between the two valleys around it.
		int k = 1;
		while (k < bins_ - 1) {
			// A REGION: from a valley up to its peak and down to the next valley.
			const int start = k;
			while (k + 1 < bins_ - 1 && plain(k + 1) >= plain(k)) {
				++k;
			}
			const int peak = k;
			while (k + 1 < bins_ - 1 && plain(k + 1) < plain(k)) {
				++k;
			}
			const int end = k;
			const auto pk = static_cast<size_t>(peak);
			if (plain(peak) > 0.0) {
				const double freq = std::clamp(accF_[pk] / plain(peak), peak - 3.0, peak + 3.0);
				double ph;
				if (lastPower_[pk] < kFreshPower && analysed_) {
					ph = inPhase_[pk];
				}
				else {
					ph = outPhase_[pk] + kTwoPi * freq * wowRatio * hop_ / n_;
				}
				if (smear > 0.0) {
					ph += smear * kPi * (2.0 * nextUnit() - 1.0);
				}
				ph = princarg(ph);
				for (int j = start; j <= end; ++j) {
					outPhase_[static_cast<size_t>(j)] = princarg(ph + kPi * (j - peak));
				}
			}
			k = end + 1;
		}
	}
	for (int k = 1; k < bins_ - 1; ++k) {
		const auto kk = static_cast<size_t>(k);
		const double pl = accL_[kk];
		const double pr = accR_[kk];
		const double pm = 0.5 * (pl + pr);
		const double pn = accN_[kk];
		double freq = static_cast<double>(k);
		if (tmpP_[kk] > 0.0) {
			freq = std::clamp(accF_[kk] / tmpP_[kk], k - 3.0, k + 3.0);
		}
		lastPower_[kk] = static_cast<float>(pm + pn);
		const double ph = outPhase_[kk];
		double tl = 0.0;
		double tr = 0.0;
		if (stereo && tmpP_[kk] > 0.0) {
			const double tau = kMaxItdSeconds * accT_[kk] / tmpP_[kk];
			const double turn = kTwoPi * freq * binHz_ * std::fabs(tau);
			(tau > 0.0 ? tl : tr) = turn;
		}
		const double ml = std::sqrt(pl) * scale;
		const double mr = std::sqrt(pr) * scale;
		spec_[2 * k] = static_cast<float>(ml * std::cos(ph - tl));
		spec_[2 * k + 1] = static_cast<float>(ml * std::sin(ph - tl));
		specR_[2 * k] = static_cast<float>(mr * std::cos(ph - tr));
		specR_[2 * k + 1] = static_cast<float>(mr * std::sin(ph - tr));
		if (pn > 0.0) {
			const double mn = std::sqrt(pn) * scale;
			const double a = kTwoPi * nextUnit();
			const double b = kTwoPi * nextUnit();
			spec_[2 * k] += static_cast<float>(mn * std::cos(a));
			spec_[2 * k + 1] += static_cast<float>(mn * std::sin(a));
			specR_[2 * k] += static_cast<float>(mn * std::cos(b));
			specR_[2 * k + 1] += static_cast<float>(mn * std::sin(b));
		}
		const double hz = freq * binHz_;
		const double ringAt = std::log2(std::max(hz, kRingLowHz) / kRingLowHz) / std::log2(kRingHighHz / kRingLowHz) * kRings;
		const auto ring = static_cast<size_t>(std::clamp(static_cast<int>(ringAt), 0, kRings - 1));
		ringPower_[ring] += pm + pn;
	}
	// THE RUNNING SHARE AND THE FALL per ring, from this hop's moves: the moved power against the ring's whole, and the
	// moved wax's mean octaves a second (downward positive; smoke rising counts against).
	const double dtHop = static_cast<double>(hop_) / sampleRate_;
	for (size_t r = 0; r < static_cast<size_t>(kRings); ++r) {
		ringRunning_[r] = ringTotal_[r] > 0.0 ? ringMoving_[r] / ringTotal_[r] : 0.0;
		ringFall_[r] = ringMoving_[r] > 0.0 ? ringOctaves_[r] / ringMoving_[r] / dtHop : 0.0;
	}
	const double out = 1.0 / (n_ * kOlaGain);
	const auto emit = [&](float* spec, std::vector<float>& ola) {
		pffft_transform_ordered(setup_, spec, frame_, work_, PFFFT_BACKWARD);
		for (int i = 0; i < n_; ++i) {
			const auto at = static_cast<size_t>((olaAt_ + i) % n_);
			ola[at] += static_cast<float>(frame_[i] * window_[static_cast<size_t>(i)] * out);
		}
	};
	emit(spec_, olaL_);
	if (stereo) {
		emit(specR_, olaR_);
	}
	else {
		for (int i = 0; i < n_; ++i) {
			const auto at = static_cast<size_t>((olaAt_ + i) % n_);
			olaR_[at] += static_cast<float>(frame_[i] * window_[static_cast<size_t>(i)] * out);
		}
	}
	olaLive_ = any ? n_ : olaLive_;
}

void Candle::beginBlock() noexcept {
	// THE TRIG, ONE COMPARE A BLOCK: a rise is a light; in Stop, the tape stays stopped while it is held.
	if (trigEdge_.step(target_.trig)) {
		trigRose_ = true;
	}
	// THE CLOCK TAKES THE SONG's BEAT while the host says one, so its lights sit on the song's grid; else it counts its own.
	const int rate = std::clamp(target_.rate, 0, static_cast<int>(device::kDivisionCount) - 1);
	const double div = device::kDivisionBeats[static_cast<size_t>(rate)];
	if (std::isfinite(clock_.songPositionBeats)) {
		beats_ = clock_.songPositionBeats;
	}
	if (resyncPending_ || rate != clockRate_) {
		// A BLOCK STARTING ON A GRID LINE lights on its first sample; one between lines waits for the next.
		lastStep_ = static_cast<int64_t>(std::ceil(beats_ / div)) - 1;
		clockRate_ = rate;
		resyncPending_ = false;
	}
}

void Candle::stopLight(bool fromHit) noexcept {
	// A LIGHT IN STOP: every band brakes, from wherever it is — each its own stop time with Drip up, a blob band early.
	const double drip = std::clamp(static_cast<double>(target_.drip), 0.0, 1.0);
	const double blobs = std::clamp(static_cast<double>(target_.blobs), 0.0, 1.0);
	const double halo = std::clamp(static_cast<double>(target_.halo), 0.0, 1.0);
	const double base = stopSecondsOf(target_.stopTime);
	if (stopHeld_ && fromHit && stopHold_ < 0) {
		// AT WAX's TOP A HIT HOLDS THE TAPE UNTIL THE NEXT: this one releases it.
		stopRelease();
		return;
	}
	for (int i = 0; i < stopBandCount_; ++i) {
		Band& b = bands_[static_cast<size_t>(i)];
		const double u = 2.0 * nextUnit() - 1.0;
		b.stop = base * (stopBandCount_ > 1 ? std::exp2(drip * kStopDripOctaves * u) : 1.0);
		b.blob = blobs > 0.0 && nextUnit() < blobs;
		if (b.blob) {
			b.stop *= kBlobStopShare;
		}
		b.side = halo * (2.0 * nextUnit() - 1.0);
		if (b.phase == StopPhase::Stopped) {
			continue;
		}
		// BRAKE FROM THE SPEED IT HAS: the brake's own clock set where it reads that speed.
		b.curve = stopCurveOf(target_.heat);
		b.t = b.stop * std::pow(std::max(0.0, 1.0 - b.v), 1.0 / b.curve);
		b.phase = StopPhase::Brake;
	}
	stopHeld_ = true;
	++lights_;
	if (fromHit) {
		// AT BURN's CLOCK, HELD TO THE NEXT GRID LINE (a whole step when the light is on one).
		if (waxClocked(target_.wax)) {
			const double div = device::kDivisionBeats[static_cast<size_t>(std::max(0, clockRate_))];
			const double next = (std::floor(beats_ / div + 1.0e-9) + 1.0) * div;
			stopHold_ = std::max<int64_t>(1, static_cast<int64_t>(std::lround((next - beats_) * secondsPerBeat() * sampleRate_)));
		}
		else {
			stopHold_ = static_cast<int64_t>(std::lround(std::exp2(static_cast<double>(target_.wax)) * sampleRate_));
		}
	}
	else {
		stopHold_ = 0;
	}
}

void Candle::stopRelease() noexcept {
	// THE TAPE COMES BACK: each band spins up from the speed it has, or at Restart's bottom fades straight to the input.
	const bool cut = restartCuts(target_.restart);
	const double r = std::exp2(static_cast<double>(target_.restart));
	for (int i = 0; i < kStopBands; ++i) {
		Band& b = bands_[static_cast<size_t>(i)];
		if (b.phase == StopPhase::Live || b.phase == StopPhase::Fade) {
			continue;
		}
		if (cut && !target_.back) {
			b.fadeFrom = b.phase == StopPhase::Stopped ? 0.0 : b.v;
			b.phase = StopPhase::Fade;
			b.fade = 0.0;
			b.fadeStep = 1.0 / std::max(1.0, kCutFadeSeconds * sampleRate_);
			continue;
		}
		if (target_.back) {
			// THE BACKSPIN: from where the tape is, backwards, slowing over Restart (held to kBackMin..kBackMax seconds).
			b.restart = std::clamp(cut ? kBackMinSeconds : r, kBackMinSeconds, kBackMaxSeconds);
			b.t = 0.0;
			b.backFrom = b.phase == StopPhase::Stopped ? 0.0 : b.v;
			b.level = b.phase == StopPhase::Stopped ? 0.0 : b.v;
			b.aa = {};
			b.phase = StopPhase::Back;
			continue;
		}
		b.restart = r;
		b.curve = stopCurveOf(target_.heat);
		b.t = r * (1.0 - std::pow(std::max(0.0, 1.0 - b.v), 1.0 / b.curve));
		b.phase = StopPhase::Spin;
	}
	stopHeld_ = false;
	stopByTrig_ = false;
	stopHold_ = -1;
}

void Candle::stopSample(float xl, float xr, bool mono, double& outL, double& outR) noexcept {
	// THE BANDS: the input itself (one band), or with Drip up split at kStopSplitHz by Linkwitz-Riley crossovers, each
	// lower band through the higher corners' allpasses so the bands sum flat.
	std::array<std::array<float, kStopBands>, 2> band {};
	const int channels = mono ? 1 : 2;
	const float x[2] = { xl, xr };
	const float k = splitK_;
	const auto run = [k](Svf& s, const std::array<float, 3>& c, float v) {
		const float v3 = v - s.ic2;
		const float v1 = c[0] * s.ic1 + c[1] * v3;
		const float v2 = s.ic2 + c[1] * s.ic1 + c[2] * v3;
		s.ic1 = 2.0f * v1 - s.ic1;
		s.ic2 = 2.0f * v2 - s.ic2;
		if (std::fabs(s.ic1) < 1.0e-20f) {
			s.ic1 = 0.0f;
		}
		if (std::fabs(s.ic2) < 1.0e-20f) {
			s.ic2 = 0.0f;
		}
		return std::array<float, 3> { v2, v1, v - k * v1 - v2 }; // low, band, high
	};
	const bool allLive = std::all_of(bands_.begin(), bands_.end(), [](const Band& b) { return b.phase == StopPhase::Live; });
	// THE BANDS' SUM IS AN ALLPASS OF THE INPUT: the tape blends to it as a stop starts (the bands then near live, so
	// the two nearly one) and back to the input itself once every band is live, so neither end jumps the waveform.
	bandMix_ = allLive ? std::max(0.0, bandMix_ - bandMixStep_) : std::min(1.0, bandMix_ + bandMixStep_);
	if (allLive) {
		if (stopBandCount_ == 1) {
			bandMix_ = 0.0; // one band: its sum is the input itself, nothing to blend from
		}
		stopBandCount_ = target_.drip > 0.0f || bandMix_ > 0.0 ? kStopBands : 1;
	}
	for (int c = 0; c < channels; ++c) {
		if (stopBandCount_ == 1) {
			band[static_cast<size_t>(c)][0] = x[c];
			continue;
		}
		float rest = x[c];
		int ap = 0;
		for (int s = 0; s < kStopBands - 1; ++s) {
			const auto& coef = splitCoef_[static_cast<size_t>(s)];
			auto& lowS = splitLow_[static_cast<size_t>(c)];
			auto& highS = splitHigh_[static_cast<size_t>(c)];
			const float low = run(lowS[static_cast<size_t>(2 * s + 1)], coef, run(lowS[static_cast<size_t>(2 * s)], coef, rest)[0])[0];
			const float high = run(highS[static_cast<size_t>(2 * s + 1)], coef, run(highS[static_cast<size_t>(2 * s)], coef, rest)[2])[2];
			float lowOut = low;
			for (int h = s + 1; h < kStopBands - 1; ++h) {
				const auto r = run(splitAp_[static_cast<size_t>(c)][static_cast<size_t>(ap++)], splitCoef_[static_cast<size_t>(h)], lowOut);
				lowOut = r[0] + r[2] - k * r[1];
			}
			band[static_cast<size_t>(c)][static_cast<size_t>(s)] = lowOut;
			rest = high;
		}
		band[static_cast<size_t>(c)][kStopBands - 1] = rest;
	}
	const double dt = 1.0 / sampleRate_;
	const double wow = wowCents_ != 0.0 ? std::exp2(wowCents_ / 1200.0) : 1.0;
	outL = outR = 0.0;
	if (allLive) {
		// EVERY BAND LIVE: the tape is the input itself, to the bit; the bands are written so a brake reads warm tape.
		for (int b = 0; b < stopBandCount_; ++b) {
			for (int c = 0; c < channels; ++c) {
				stopBuf_[(static_cast<size_t>(b) * 2 + static_cast<size_t>(c)) * static_cast<size_t>(stopLen_) + static_cast<size_t>(stopAt_)] =
				    band[static_cast<size_t>(c)][static_cast<size_t>(b)];
			}
			const double in = band[0][static_cast<size_t>(b)];
			bands_[static_cast<size_t>(b)].rms += (in * in - bands_[static_cast<size_t>(b)].rms) * 0.001;
			bands_[static_cast<size_t>(b)].haloIn = 0.0;
			if (!mono) {
				// THE HEAD's LINES KEEP THE RECENT PAST, so a stop's Halo has a past to delay into.
				itdL_[static_cast<size_t>(b) * static_cast<size_t>(itdLen_) + static_cast<size_t>(itdAt_)] = band[0][static_cast<size_t>(b)];
				itdR_[static_cast<size_t>(b) * static_cast<size_t>(itdLen_) + static_cast<size_t>(itdAt_)] = band[1][static_cast<size_t>(b)];
				bands_[static_cast<size_t>(b)].shadowL = band[0][static_cast<size_t>(b)];
				bands_[static_cast<size_t>(b)].shadowR = band[1][static_cast<size_t>(b)];
			}
		}
		outL = xl;
		outR = mono ? xl : xr;
		if (bandMix_ > 0.0 && stopBandCount_ > 1) {
			for (int c = 0; c < channels; ++c) {
				double sum = 0.0;
				for (int b = 0; b < kStopBands; ++b) {
					sum += band[static_cast<size_t>(c)][static_cast<size_t>(b)];
				}
				double& o = c == 0 ? outL : outR;
				o += bandMix_ * (sum - o);
			}
			if (mono) {
				outR = outL;
			}
		}
		stopAt_ = (stopAt_ + 1) % stopLen_;
		itdAt_ = (itdAt_ + 1) % itdLen_;
		return;
	}
	const auto tape = [&](int b, int c) -> float* {
		return stopBuf_.data() + (static_cast<size_t>(b) * 2 + static_cast<size_t>(c)) * static_cast<size_t>(stopLen_);
	};
	const auto read = [&](const float* t, double lag) {
		// 4-POINT HERMITE at `lag` samples behind the newest.
		const double pos = static_cast<double>(stopAt_) - lag;
		const double fl = std::floor(pos);
		const double fr = pos - fl;
		const auto i = static_cast<int>(fl);
		const auto s = [&](int o) { return static_cast<double>(t[((i + o) % stopLen_ + stopLen_) % stopLen_]); };
		const double ym = s(-1), y0 = s(0), y1 = s(1), y2 = s(2);
		const double c1 = 0.5 * (y1 - ym);
		const double c2 = ym - 2.5 * y0 + 2.0 * y1 - 0.5 * y2;
		const double c3 = 0.5 * (y2 - ym) + 1.5 * (y0 - y1);
		return ((c3 * fr + c2) * fr + c1) * fr + y0;
	};
	for (int b = 0; b < stopBandCount_; ++b) {
		Band& bd = bands_[static_cast<size_t>(b)];
		for (int c = 0; c < channels; ++c) {
			tape(b, c)[stopAt_] = band[static_cast<size_t>(c)][static_cast<size_t>(b)];
		}
		double gain = 0.0;
		bool live = false;
		switch (bd.phase) {
		case StopPhase::Live: live = true; break;
		case StopPhase::Brake:
			bd.t += dt;
			bd.v = brakeSpeed(bd.t, bd.stop, bd.curve);
			bd.lag = std::min(bd.lag + (1.0 - bd.v * wow), static_cast<double>(stopLen_ - 8));
			gain = bd.v;
			if (bd.t >= bd.stop) {
				bd.phase = StopPhase::Stopped;
				bd.v = 0.0;
				gain = 0.0;
				if (bd.blob && target_.splat > 0.0f && target_.splatOn) {
					impact_ = std::min(1.0, bd.rms * 2.0 * kImpactGain * std::clamp(static_cast<double>(target_.splat), 0.0, 1.0));
					impactSide_ = bd.side;
					++splatCount_;
				}
			}
			break;
		case StopPhase::Stopped: gain = 0.0; break;
		case StopPhase::Spin:
			bd.t += dt;
			bd.v = spinSpeed(bd.t, bd.restart, bd.curve);
			bd.lag = std::min(bd.lag + (1.0 - bd.v * wow), static_cast<double>(stopLen_ - 8));
			gain = bd.v;
			if (bd.t >= bd.restart) {
				bd.phase = StopPhase::Fade;
				bd.v = 1.0;
				bd.fade = 0.0;
				bd.fadeFrom = 1.0;
				bd.fadeStep = 1.0 / std::max(1.0, kRestartFadeSeconds * sampleRate_);
			}
			break;
		case StopPhase::Back:
			bd.t += dt;
			bd.v = backSpeed(bd.t, bd.restart, bd.backFrom);
			bd.lag = std::min(bd.lag + (1.0 - bd.v * wow), static_cast<double>(stopLen_ - 8));
			// ITS LEVEL FOLLOWS ITS SPEED, eased, so the whip neither clicks on nor off.
			bd.level += (std::min(1.0, std::fabs(bd.v)) - bd.level) * (1.0 - std::exp(-dt / kBackLevelSeconds));
			gain = bd.level;
			if (bd.t >= bd.restart) {
				// THE WHIP IS SPENT: the tape spins forward back up to speed over Restart, as a restart does, and blends into
				// the input (at Restart's bottom, a short crossfade straight in).
				if (restartCuts(target_.restart)) {
					bd.phase = StopPhase::Fade;
					bd.fade = 0.0;
					bd.fadeFrom = bd.level;
					bd.fadeStep = 1.0 / std::max(1.0, kBackDropSeconds * sampleRate_);
					bd.v = 1.0;
				}
				else {
					bd.phase = StopPhase::Spin;
					bd.restart = std::exp2(static_cast<double>(target_.restart));
					bd.t = 0.0;
					bd.v = 0.0;
				}
			}
			break;
		case StopPhase::Fade:
			bd.fade += bd.fadeStep;
			if (bd.fade >= 1.0) {
				bd.phase = StopPhase::Live;
				bd.lag = 0.0;
				bd.v = 1.0;
				live = true;
			}
			break;
		}
		for (int c = 0; c < channels; ++c) {
			const double in = band[static_cast<size_t>(c)][static_cast<size_t>(b)];
			if (c == 0) {
				bd.rms += (in * in - bd.rms) * 0.001;
			}
			double y;
			const bool fading = bd.phase == StopPhase::Fade;
			if (live) {
				y = in;
			}
			else if (fading) {
				// THE TAPE's SHARE, through Halo below; the input's joins after it, so the last step to live is no jump.
				y = fadeTapeOf(bd.fade) * bd.fadeFrom * read(tape(b, c), bd.lag);
			}
			else {
				y = gain == 0.0 ? 0.0 : gain * read(tape(b, c), bd.lag);
				if (bd.phase == StopPhase::Back) {
					// THE FAST READ's LOWPASS: its corner at 0.45 of the rate over the read's speed, so the whip does not alias.
					const double rate = std::max(1.0, std::fabs(bd.v));
					const double g = std::tan(kPi * std::min(0.45 / rate, 0.45));
					const double a1 = 1.0 / (1.0 + g * (g + 1.4142135623730951));
					const std::array<float, 3> coef { static_cast<float>(a1), static_cast<float>(g * a1), static_cast<float>(g * g * a1) };
					Svf& f = bd.aa[static_cast<size_t>(c)];
					y = static_cast<double>(svfRun(f.ic1, f.ic2, coef, static_cast<float>(y))[0]);
				}
			}
			// HALO: a braking band at its place — the far ear late by the head's time, through its shadow.
			if (!live && !mono && bd.side != 0.0) {
				const bool farLeft = bd.side > 0.0;
				if ((c == 0) == farLeft) {
					std::vector<float>& line = c == 0 ? itdL_ : itdR_;
					float* l = line.data() + static_cast<size_t>(b) * static_cast<size_t>(itdLen_);
					l[itdAt_] = static_cast<float>(y);
					const double ease = bd.haloIn * bd.haloIn * (3.0 - 2.0 * bd.haloIn);
					const double d = kMaxItdSeconds * std::fabs(bd.side) * sampleRate_ * ease;
					const auto di = static_cast<int>(d);
					const double fr = d - di;
					const float a0 = l[(itdAt_ - di + itdLen_) % itdLen_];
					const float a1 = l[(itdAt_ - di - 1 + 2 * itdLen_) % itdLen_];
					const double late = (1.0 - fr) * a0 + fr * a1;
					float& sh = c == 0 ? bd.shadowL : bd.shadowR;
					const double coef = 1.0 - std::exp(-kTwoPi * std::min(shadowHzOf(bd.side), 0.45 * sampleRate_) / sampleRate_);
					sh = static_cast<float>(sh + (late - sh) * coef);
					if (std::fabs(sh) < kSnap) {
						sh = 0.0f;
					}
					y = late + ease * (static_cast<double>(sh) - late);
				}
			}
			if (fading && !live) {
				y += fadeInputOf(bd.fade) * in;
			}
			(c == 0 ? outL : outR) += y;
		}
		bd.haloIn = live ? 0.0 : std::min(1.0, bd.haloIn + dt / kHaloInSeconds);
	}
	if (bandMix_ < 1.0 && stopBandCount_ > 1) {
		// A STOP's FIRST MOMENTS: the input itself still blending out for the bands' sum.
		for (int c = 0; c < channels; ++c) {
			double sum = 0.0;
			for (int b = 0; b < kStopBands; ++b) {
				sum += band[static_cast<size_t>(c)][static_cast<size_t>(b)];
			}
			(c == 0 ? outL : outR) += (1.0 - bandMix_) * (static_cast<double>(x[c]) - sum);
		}
	}
	const double impactGain = target_.splatOn ? static_cast<double>(impactLevel_.next()) : 0.0;
	if (impact_ > 0.0) {
		const double n = impactGain * impact_ * (2.0 * nextUnit() - 1.0);
		outL += impactSide_ > 0.0 ? n * (1.0 - impactSide_) : n;
		outR += impactSide_ < 0.0 ? n * (1.0 + impactSide_) : n;
		impact_ *= impactStep_;
		if (impact_ < 1.0e-7) {
			impact_ = 0.0;
		}
	}
	if (mono) {
		outR = outL;
	}
	stopAt_ = (stopAt_ + 1) % stopLen_;
	itdAt_ = (itdAt_ + 1) % itdLen_;
}

void Candle::processFrames(float* left, float* right, int frames, bool mono) noexcept {
	beginBlock();
	const Wick wick = static_cast<Wick>(std::clamp(target_.wick, 0, static_cast<int>(kWicks) - 1));
	const bool stop = wick == Wick::Stop;
	if (!stop) {
		// LEAVING STOP: the bands go back to the input.
		for (Band& b : bands_) {
			b = Band {};
		}
		stopHeld_ = false;
		stopHold_ = -1;
	}
	const bool trigHeld = target_.trig >= mod::kTrigFireLevel;
	const double spb = clock_.haveTempo() ? clock_.secondsPerBeat : kFallbackSecondsPerBeat;
	const double beatsPerSample = 1.0 / (spb * sampleRate_);
	const double div = device::kDivisionBeats[static_cast<size_t>(std::max(0, clockRate_))];
	notes_.begin();
	dsp::RandomEventSettings poissonSettings {};
	poissonSettings.timing = dsp::EventTiming::Poisson;
	poissonSettings.rateHz = 1.0 / std::max(1.0e-6, div * spb);
	for (int f = 0; f < frames; ++f) {
		if (tickPhase_ == 0) {
			latch();
		}
		tickPhase_ = (tickPhase_ + 1) % kTickSamples;

		// A NON-FINITE SAMPLE IS SILENCE.
		float xl = left[f];
		float xr = mono ? xl : right[f];
		if (!std::isfinite(xl)) {
			xl = 0.0f;
		}
		if (!std::isfinite(xr)) {
			xr = 0.0f;
		}
		const float mid = mono ? xl : 0.5f * (xl + xr);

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
		bool hit = false;
		if (armed_ && sinceHit_ >= minHitSamples_ && onsetFast_ > kOnsetFloor && onsetFast_ > kOnsetRatio * onsetSlow_) {
			armed_ = false;
			sinceHit_ = 0;
			++hits_;
			hit = target_.feedHits;
		}
		else if (!armed_ && onsetFast_ < kRearmRatio * onsetSlow_) {
			armed_ = true;
		}
		// MARBLE RUN's OTHER FEEDS, each a light as a hit is: the clock on every grid line it crosses (or under Poisson at
		// random, Rate's step their mean gap), while the input sounds; a played note on its own sample.
		const int64_t step = static_cast<int64_t>(std::floor(beats_ / div));
		const bool sounding = std::max(onsetFast_, std::fabs(mid)) > kClockFloor;
		if (step != lastStep_) {
			lastStep_ = step;
			lineCrossed_ = true;
			hit = hit || (target_.feedClock && !target_.poisson && sounding);
		}
		if (target_.feedClock && target_.poisson && poisson_.next(poissonSettings) != 0.0f && sounding) {
			hit = true;
		}
		beats_ += beatsPerSample;
		if (notes_.dueAt(f) > 0 && target_.feedNotes) {
			hit = true;
		}
		const bool trig = trigRose_;
		trigRose_ = false;
		if (trig || hit) {
			++asks_;
			lastAskAt_ = samplesSeen_ + static_cast<uint64_t>(f);
		}

		// THE STOP WICK's LIGHTS, on their sample: a hit brakes for Wax; the Trig brakes while it is held.
		if (stop) {
			if (trig) {
				stopLight(false);
				stopByTrig_ = true;
			}
			else if (hit) {
				stopLight(true);
			}
			if (stopHeld_) {
				if (stopByTrig_) {
					if (!trigHeld) {
						stopByTrig_ = false;
						if (stopHold_ <= 0) {
							stopRelease();
						}
					}
				}
				else if (stopHold_ > 0 && --stopHold_ == 0) {
					stopRelease();
				}
				else if (stopHold_ == 0) {
					stopRelease();
				}
			}
		}
		else if (trig || hit) {
			lightPending_ = true;
		}

		// THE TRANSFORM's RING, and a frame every hop.
		in_[static_cast<size_t>(inAt_)] = mid;
		inAt_ = (inAt_ + 1) % n_;
		if (++hopCount_ >= hop_) {
			hopCount_ = 0;
			const bool lit = lightPending_;
			lightPending_ = false;
			if (lit) {
				++lights_;
			}
			frame(lit);
		}
		double wetL = olaL_[static_cast<size_t>(olaAt_)];
		double wetR = olaR_[static_cast<size_t>(olaAt_)];
		olaL_[static_cast<size_t>(olaAt_)] = 0.0f;
		olaR_[static_cast<size_t>(olaAt_)] = 0.0f;
		olaAt_ = (olaAt_ + 1) % n_;
		if (olaLive_ > 0) {
			--olaLive_;
		}
		if (std::fabs(wetL) < kSnap) {
			wetL = 0.0;
		}
		if (std::fabs(wetR) < kSnap) {
			wetR = 0.0;
		}
		// THE FLAME's TREMOLO on the wax, eased across the tick.
		if (target_.flicker > 0.0f) {
			flameFrom_ += (flame_ - flameFrom_) * 0.01;
			const double swell = 1.0 + kFlickerLevel * flameFrom_;
			wetL *= swell;
			wetR *= swell;
		}
		// THE RECORD TURNS, and plays while the candle burns: the input or the wax heard (above kBurnFloor), or a tape
		// not live.
		const double speed = stop && bands_[0].phase != StopPhase::Live ? std::max(0.0, bands_[0].v) : 1.0;
		turn_ = std::fmod(turn_ + speed / (kTurnSeconds * sampleRate_), 1.0);
		// THE NOISE FOLLOWS THE WET, before the noise is in it (so it never holds itself up): the wax, or in Stop the
		// sound going onto the tape. While the tape is not live it plays back what it took, so the follower holds.
		// THE DRY SEND (the mixer's Dry): the input into the wet, through the Wow's drift, so the Tone, the Cut and the
		// noise's detector hear it.
		double sendL = 0.0;
		double sendR = 0.0;
		{
			const double dryGain = dryLevel_.next();
			const auto at = static_cast<size_t>(dryAt_);
			dryLine_[at] = xl;
			dryLine_[static_cast<size_t>(kDryLineSamples) + at] = xr;
			const double wow = std::clamp(static_cast<double>(target_.wow), 0.0, 1.0);
			const double centre = wow > 0.0 ? kDryWowDelaySeconds * sampleRate_ : 0.0;
			const double ratio = wowCents_ != 0.0 ? std::exp2(wowCents_ / 1200.0) : 1.0;
			dryDelay_ += (1.0 - ratio) + (centre - dryDelay_) / (kDryWowEaseSeconds * sampleRate_);
			dryDelay_ = std::clamp(dryDelay_, 0.0, static_cast<double>(kDryLineSamples - 4));
			if (centre == 0.0 && ratio == 1.0 && dryDelay_ < 1.0e-3) {
				dryDelay_ = 0.0; // WOW 0: the input itself
			}
			if (dryGain > 0.0 && target_.dryOn) {
				const double pos = static_cast<double>(dryAt_) - dryDelay_;
				const double fl = std::floor(pos);
				const double fr = pos - fl;
				const auto i0 = static_cast<size_t>((static_cast<int>(fl) % kDryLineSamples + kDryLineSamples) % kDryLineSamples);
				const size_t i1 = (i0 + 1) % static_cast<size_t>(kDryLineSamples);
				const auto readCh = [&](size_t c) {
					const float* line = dryLine_.data() + c * static_cast<size_t>(kDryLineSamples);
					return fr == 0.0 ? static_cast<double>(line[i0]) : (1.0 - fr) * line[i0] + fr * line[i1];
				};
				sendL = dryGain * readCh(0);
				sendR = mono ? sendL : dryGain * readCh(1);
			}
			dryAt_ = (dryAt_ + 1) % kDryLineSamples;
		}
		const bool taping = stop && bands_[0].phase != StopPhase::Live;
		double source = 0.0; // the followed sound this sample, as a share of the reference
		if (!taping) {
			// THE WAX AS IT WOULD BE WITH EVERY FADER UP (this hop's mixer undone), and the sound coming in: with the wax's
			// faders all down the noise follows the sound alone.
			const double inPeak = std::max(std::fabs(static_cast<double>(xl)), std::fabs(static_cast<double>(xr)));
			// THE WAX AS IT WOULD BE WITH EVERY FADER UP (in Stop the sound going onto the tape), and the dry send at its
			// fader: with the wax's faders all down and no dry sent, nothing to follow.
			const double waxPeak = stop ? inPeak * (tapeLevel_.value() > 0.0f ? 1.0 : 0.0)
			                            : fadeGain_ > 1.0e-3 ? std::max(std::fabs(wetL), std::fabs(wetR)) / fadeGain_ : 0.0;
			const double peak = std::max({ waxPeak, std::fabs(sendL), std::fabs(sendR) });
			followRef_ = std::max({ peak, followRef_ * refFall_, kNoiseFollowFloor });
			follow_ += (peak - follow_) * (peak > follow_ ? followUp_ : presenceDown_);
			source = peak / std::max(followRef_, kNoiseFollowFloor);
		}
		const double share = target_.play ? 1.0 : std::min(1.0, follow_ / std::max(followRef_, kNoiseFollowFloor));
		presence_ += (share - presence_) * presenceUp_;
		// OFF WHEN THE SOUND IT FOLLOWS IS, as well as the noise: a slow Attack leaves the follower under every peak, so
		// "not rising" never came and the noise murmured on for good.
		if (!target_.play && !taping && source < kNoiseOff && share < kNoiseOff && presence_ < kNoiseOff) {
			presence_ = follow_ = 0.0; // -60 dB of the noise: the record has stopped
			followRef_ = kNoiseFollowFloor;
		}
		double nl = 0.0;
		double nr = 0.0;
		if (target_.noiseOn && (target_.noise > 0.0f || presence_ > 0.0)) { // NOISE OFF: not made — no work
			// IN STOP THE NOISE IS ON THE TAPE: made at the platter's full speed and recorded with the sound, so it slows,
			// falls in pitch, stops, spins back up and backspins with it — every layer of it, its filter and grit too.
			noiseSample(1.0, nl, nr);
			if (mono) {
				nr = nl;
			}
		}
		if (stop) {
			double sl = 0.0;
			double sr = 0.0;
			// THE MIXER's WAX IN STOP is what goes onto the tape of the sound; the noise and the dry send go on beside it,
			// each at its own level — so a record (the dry, the noise) stops with the tape too.
			const double tapeGain = target_.waxOn ? static_cast<double>(tapeLevel_.next()) : 0.0;
			stopSample(static_cast<float>(xl * tapeGain + nl + sendL), static_cast<float>(xr * tapeGain + nr + sendR), mono,
			           sl, sr);
			wetL += sl;
			wetR += sr;
		}
		else {
			wetL += nl + sendL;
			wetR += nr + sendR;
		}
		// THE TONE ON ALL OF THE WET (`ToneOn::All`): the wax and the noise together, at the noise's scale.
		if (static_cast<ToneOn>(target_.toneOn) == ToneOn::All) {
			double tl = wetL / kNoiseGain;
			double tr = wetR / kNoiseGain;
			toneSample(toneWet_, tl, tr);
			wetL = tl * kNoiseGain;
			wetR = mono ? wetL : tr * kNoiseGain;
		}
		// THE CUT, on the whole wet.
		if (target_.cut > 0.0f) {
			cutSample(wetL, wetR);
		}
		else {
			cutWasOn_ = false;
		}

		const float m = mix_.next();
		// HP WET, AFTER THE WAX AND BEFORE MIX, and the crossover's split of the dry (`fx/wet_highpass.h`).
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
		// DUB: the dry whole, the wax beside it at Mix — a send, not a crossfade.
		const double dryShare = target_.dub ? 1.0 : 1.0 - m;
		const float outL = static_cast<float>(dryShare * dryL + m * wetL);
		left[f] = outL;
		bool sound = outL != 0.0f;
		if (!mono) {
			const float outR = static_cast<float>(dryShare * dryR + m * wetR);
			right[f] = outR;
			sound = sound || outR != 0.0f;
		}
		quietSamples_ = sound ? 0 : quietSamples_ + 1;
	}
	notes_.end(frames); // WHAT FIRED IS GONE; what is still to come waits for the next call
	samplesSeen_ += static_cast<uint64_t>(frames);
	publish();
}

double Candle::noiseUnit() noexcept {
	noiseRng_ ^= noiseRng_ << 13;
	noiseRng_ ^= noiseRng_ >> 17;
	noiseRng_ ^= noiseRng_ << 5;
	return (static_cast<double>(noiseRng_) + 0.5) / 4294967296.0;
}

double Candle::bedGauss() noexcept {
	// THE BEDS' OWN STREAM (Crackle's surface, Digicrack's floor, Sputter's roar), so a bed leaves the clicks' draws alone.
	const auto u = [this] {
		bedRng_ ^= bedRng_ << 13;
		bedRng_ ^= bedRng_ >> 17;
		bedRng_ ^= bedRng_ << 5;
		return (static_cast<double>(bedRng_) + 0.5) / 4294967296.0;
	};
	return (u() + u() + u() + u() - 2.0) * 1.7320508075688772;
}

double Candle::noiseGauss() noexcept {
	// NEAR-GAUSSIAN, unit variance: four uniforms summed.
	return (noiseUnit() + noiseUnit() + noiseUnit() + noiseUnit() - 2.0) * 1.7320508075688772;
}

void Candle::flickerTick() noexcept {
	// THE FLAME, a tick: three smoothed random walks (each wandering to a new target about as often as its rate) and
	// now and then a gust; the record's warp and the dust's bunching wander the same way. Its own stream, so the flame
	// changes nothing else; at Flicker 0 it is still drawn, and heard nowhere.
	const auto unit = [this] {
		flickRng_ ^= flickRng_ << 13;
		flickRng_ ^= flickRng_ >> 17;
		flickRng_ ^= flickRng_ << 5;
		return static_cast<double>(flickRng_) / 4294967296.0;
	};
	const double dt = static_cast<double>(kTickSamples) / sampleRate_;
	for (size_t i = 0; i < walk_.size(); ++i) {
		if (unit() < kFlickerHz[i] * dt) {
			walkTarget_[i] = 2.0 * unit() - 1.0;
		}
		walk_[i] += (walkTarget_[i] - walk_[i]) * (1.0 - std::exp(-kTwoPi * kFlickerHz[i] * dt));
	}
	if (unit() < kGustsPerSecond * dt) {
		gust_ = 1.0;
	}
	gust_ *= std::exp(-dt / kGustSeconds);
	const double raw = std::clamp(0.5 * walk_[0] + 0.3 * walk_[1] + 0.2 * walk_[2] + 0.8 * gust_ - 0.2, -1.0, 1.0);
	flame_ = std::clamp(static_cast<double>(target_.flicker), 0.0, 1.0) * raw;
	if (unit() < kWarpHz * dt) {
		warpTarget_ = 2.0 * unit() - 1.0;
	}
	warp_ += (warpTarget_ - warp_) * (1.0 - std::exp(-kTwoPi * kWarpHz * dt));
	if (unit() < 0.5 * dt) {
		clusterTarget_ = unit();
	}
	cluster_ += (clusterTarget_ - cluster_) * (1.0 - std::exp(-dt / 0.8));
	flutter_ = std::fmod(flutter_ + kFlutterHz * dt * (1.0 + 0.1 * walk_[2]), 1.0);
	const double wow = std::clamp(static_cast<double>(target_.wow), 0.0, 1.0);
	wowCents_ = wow > 0.0 ? wow * kWowCents * (0.6 * std::sin(kTwoPi * turn_) + 0.4 * warp_)
	                            + wow * wow * kFlutterCents * std::sin(kTwoPi * flutter_)
	                      : 0.0;
}

void Candle::startClick(double size, double hz, double seconds, double place, double phase) noexcept {
	size *= sizeOf(target_.noiseSize); // SIZE: every click as big as Noise Size says
	Click& c = clickVoices_[static_cast<size_t>(nextClick_)];
	nextClick_ = (nextClick_ + 1) % kClickVoices;
	const double r = std::exp(-1.0 / std::max(1.0, seconds * sampleRate_));
	const double w = std::min(kTwoPi * hz / sampleRate_, 0.9 * kPi);
	c.on = true;
	c.cr = r * std::cos(w);
	c.ci = r * std::sin(w);
	c.zr = size * std::cos(phase);
	c.zi = size * std::sin(phase);
	const double p = std::clamp(place, -1.0, 1.0);
	c.gl = std::sqrt(1.0 - p);
	c.gr = std::sqrt(1.0 + p);
	++clicks_;
}

void Candle::startPop(double size, double place) noexcept {
	// A POP: a burst of noise kPopMinSeconds to kPopMaxSeconds long, falling 60 dB over it, at its place.
	const double seconds = kPopMinSeconds + (kPopMaxSeconds - kPopMinSeconds) * noiseUnit();
	popLeft_ = std::max<int64_t>(1, static_cast<int64_t>(seconds * sampleRate_));
	popFall_ = std::pow(10.0, -3.0 / static_cast<double>(popLeft_));
	popEnv_ = size * sizeOf(target_.noiseSize); // SIZE: every pop as big as Noise Size says
	const double p = std::clamp(place, -1.0, 1.0);
	popL_ = std::sqrt(1.0 - p);
	popR_ = std::sqrt(1.0 + p);
	++pops_;
}

void Candle::noiseSample(double speed, double& outL, double& outR) noexcept {
	// THE RECORD's NOISE, one sample, at `speed` of the platter (1 but in Stop). Each kind as `CONCEPT.md` says.
	outL = outR = 0.0;
	const double amount = std::clamp(static_cast<double>(target_.noise), 0.0, 1.0) * presence_;
	const auto kind = static_cast<NoiseKind>(std::clamp(target_.noiseKind, 0, static_cast<int>(kNoiseKinds) - 1));
	const double v = std::clamp(static_cast<double>(target_.noiseValues[static_cast<size_t>(kind)]), 0.0, 1.0);
	double wc = 0.0, wd = 0.0, wh = 0.0, wr = 0.0, ws = 0.0;
	double age = v, tone = v, hum = v, wet = v;
	switch (kind) {
	case NoiseKind::Crackle: wc = 1.0; break;
	case NoiseKind::Digicrack: wd = 1.0; break;
	case NoiseKind::Hiss: wh = 1.0; break;
	case NoiseKind::Rumble: wr = 1.0; break;
	case NoiseKind::Sputter: ws = 1.0; break;
	default:
		wc = 1.0;
		wh = 0.5;
		wr = 0.5;
		ws = 0.35;
		tone = 0.35 + 0.3 * v;
		hum = 0.3 * v;
		wet = 0.3;
		break;
	}
	if (amount > 0.0 && speed > 0.0) {
		const double flare = std::max(0.0, flame_);
		const double density = (1.0 + kFlickerDensity * flare) * densityOf(target_.noiseDensity);
		const double before = turn_ - speed / (kTurnSeconds * sampleRate_);
		if (wd > 0.0) {
			// DIGICRACK: Poisson clicks of a heavy-tailed size, each a decaying sinusoid of its own — a crisp tick high up,
			// a big one a ringing pop low down — and the scratches, the same way.
			const double rate = (6.0 * std::pow(140.0 / 6.0, age)) * (0.4 + 1.2 * cluster_) * density * speed;
			if (noiseUnit() < rate / sampleRate_) {
				const double size = std::min(0.5, 0.004 * std::pow(std::max(noiseUnit(), 1.0e-12), -1.0 / crackleShapeOf(age)));
				if (size >= 0.06) {
					startClick(size * amount * wd, 120.0 + 480.0 * noiseUnit(), 0.003 + 0.006 * noiseUnit(),
					           2.0 * noiseUnit() - 1.0, kTwoPi * noiseUnit());
				}
				else {
					startClick(size * amount * wd, 2000.0 * std::exp2(2.2 * noiseUnit()), 0.0001 + 0.0005 * noiseUnit(),
					           2.0 * noiseUnit() - 1.0, kTwoPi * noiseUnit());
				}
			}
			const int scratches = scratchesOf(age);
			for (int j = 0; j < scratches; ++j) {
				const double at = scratchAt_[static_cast<size_t>(j)];
				const double b0 = before - std::floor(before);
				const double a0 = turn_ - std::floor(turn_);
				const bool crossed = b0 <= a0 ? (at > b0 && at <= a0) : (at > b0 || at <= a0);
				if (crossed) {
					startClick(scratchSize_[static_cast<size_t>(j)] * (0.85 + 0.3 * noiseUnit()) * amount * wd,
					           1500.0 + 1500.0 * noiseUnit(), 0.001, 0.6 * (2.0 * at - 1.0), kTwoPi * noiseUnit());
					++scratchHits_;
				}
			}
		}
		if (wd > 0.0) {
			// DIGICRACK's FLOOR: bright white noise, its lows cut, at Ambient.
			const double floor = kDigiFloorLevel * ambientOf(target_.noiseAmbient) * amount * wd;
			if (floor > 0.0) {
				const double lowStep = 1.0 - std::exp(-kTwoPi * 3000.0 / sampleRate_);
				for (size_t c = 0; c < 2; ++c) {
					const double w = bedGauss();
					digiLow_[c] += (w - digiLow_[c]) * lowStep;
					(c == 0 ? outL : outR) += floor * (w - digiLow_[c]);
				}
			}
		}
		if (wc > 0.0) {
			// THE DUST BED: a dense frying of near-impulses, bunched where the dust clusters, mostly in both sides at once.
			double dl = 0.0;
			double dr = 0.0;
			const double dust = dustRateOf(age) * (0.4 + 1.2 * cluster_) * density * speed;
			if (noiseUnit() < dust / sampleRate_) {
				const double a = kDustLevel * sizeOf(target_.noiseSize) * (0.3 + 0.7 * noiseUnit()) * (noiseUnit() < 0.5 ? -1.0 : 1.0);
				const double where = noiseUnit();
				dl = where < 0.95 ? a : 0.0;
				dr = where > 0.05 ? a * (0.75 + 0.25 * noiseUnit()) : 0.0;
			}
			// THE POPS: sparse, heavy-tailed in size, each a short fading burst of noise.
			const double pops = crackleRateOf(age) * (0.5 + cluster_) * density * speed;
			if (popLeft_ <= 0 && noiseUnit() < pops / sampleRate_) {
				startPop(clickSizeOf(noiseUnit(), crackleShapeOf(age)), 0.25 * (2.0 * noiseUnit() - 1.0));
			}
			// SCRATCHES: a pop every turn at the scratch's own place on the record, a little changed each time.
			const int scratches = scratchesOf(age);
			for (int j = 0; j < scratches; ++j) {
				const double at = scratchAt_[static_cast<size_t>(j)];
				const double b0 = before - std::floor(before);
				const double a0 = turn_ - std::floor(turn_);
				const bool crossed = b0 <= a0 ? (at > b0 && at <= a0) : (at > b0 || at <= a0);
				if (crossed) {
					startPop(scratchSize_[static_cast<size_t>(j)] * 2.0 * (0.85 + 0.3 * noiseUnit()), 0.6 * (2.0 * at - 1.0));
					++scratchHits_;
				}
			}
			double pl = 0.0;
			double pr = 0.0;
			if (popLeft_ > 0) {
				const double x = popEnv_ * noiseGauss();
				pl = x * popL_;
				pr = x * popR_;
				popEnv_ *= popFall_;
				--popLeft_;
			}
			// THROUGH THEIR BANDS, then the playback chain: highpass, then the cartridge's dull top.
			const double gain = amount * wc;
			const auto chain = [&](size_t c, double d, double p) {
				const float band = svfRun(dustBand_[c].ic1, dustBand_[c].ic2, dustCoef_, static_cast<float>(d))[1] * 1.41421356f;
				const float low = svfRun(popLow_[c].ic1, popLow_[c].ic2, popCoef_, static_cast<float>(p))[0];
				const double sum = static_cast<double>(band) + low;
				playHigh_[c] += (sum - playHigh_[c]) * playHighStep_;
				const double high = sum - playHigh_[c];
				return static_cast<double>(svfRun(playLow_[c].ic1, playLow_[c].ic2, playCoef_, static_cast<float>(high))[0]);
			};
			outL += gain * chain(0, dl, pl);
			outR += gain * chain(1, dr, pr);
			// CRACKLE's BED: a soft surface, pink through the dust's band, at Ambient.
			const double bed = kCrackleBedLevel * ambientOf(target_.noiseAmbient) * amount * wc;
			if (bed > 0.0) {
				for (size_t c = 0; c < 2; ++c) {
					const double w = bedGauss();
					bedA_[c] = 0.99765 * bedA_[c] + w * 0.0990460;
					bedB_[c] = 0.96300 * bedB_[c] + w * 0.2965164;
					bedC_[c] = 0.57000 * bedC_[c] + w * 1.0526913;
					const double pink = bedA_[c] + bedB_[c] + bedC_[c] + w * 0.1848;
					(c == 0 ? outL : outR) += bed * pink * 0.2;
				}
			}
		}
		const double breath = 1.0 + 0.15 * std::sin(kTwoPi * turn_);
		if (wh > 0.0) {
			// THE GROOVE's HISS: pink, its upper mids lifted, its top closed from bright to dark; the sides partly alike.
			std::array<double, 2> side {};
			const double lowStep = 1.0 - std::exp(-kTwoPi * 2000.0 / sampleRate_);
			const double corner = kHissDarkHz * std::pow(kHissBrightHz / kHissDarkHz, tone) * hissSizeOf(target_.noiseSize);
			const double topStep = 1.0 - std::exp(-kTwoPi * std::min(corner, 0.45 * sampleRate_) / sampleRate_);
			for (size_t c = 0; c < 2; ++c) {
				const double w = noiseGauss();
				pinkA_[c] = 0.99765 * pinkA_[c] + w * 0.0990460;
				pinkB_[c] = 0.96300 * pinkB_[c] + w * 0.2965164;
				pinkC_[c] = 0.57000 * pinkC_[c] + w * 1.0526913;
				const double pink = pinkA_[c] + pinkB_[c] + pinkC_[c] + w * 0.1848;
				hissLift_[c] += (pink - hissLift_[c]) * lowStep;
				const double lifted = pink + 0.7 * (pink - hissLift_[c]);
				hissLow_[c] += (lifted - hissLow_[c]) * topStep;
				hissLow2_[c] += (hissLow_[c] - hissLow2_[c]) * topStep;
				side[c] = hissLow2_[c];
			}
			// DENSITY: below a half the turn's breathing stills; past it, a sizzle of grains takes over the hiss.
			const double grain = hissGrainOf(target_.noiseDensity);
			const double breathing = 1.0 + (breath - 1.0) * hissBreathOf(target_.noiseDensity);
			double grained = 1.0;
			if (grain > 0.0) {
				if (noiseUnit() < grain * kHissGrainsMax / sampleRate_) {
					grain_ = 1.0;
					++grains_;
				}
				grain_ *= std::exp(-1.0 / (kHissGrainSeconds * sampleRate_));
				grained = (1.0 - grain) + grain * 3.0 * grain_;
			}
			const double level = hissScale_ * amount * wh * breathing * grained * speed * ambientOf(target_.noiseAmbient);
			outL += level * side[0];
			outR += level * (0.6 * side[0] + 0.8 * side[1]);
		}
		if (wr > 0.0) {
			// THE PLATTER: noise far down, breathing with the turn, and the motor's hum.
			const double depth = rumbleDepthOf(target_.noiseSize);
			const double lowStep = 1.0 - std::exp(-kTwoPi * kRumbleHz * depth / sampleRate_);
			rumbleA_ += (noiseGauss() - rumbleA_) * lowStep;
			rumbleB_ += (rumbleA_ - rumbleB_) * lowStep;
			humPhase_ = std::fmod(humPhase_ + kHumHz * speed / sampleRate_, 1.0);
			const double y = rumbleScale_ * rumbleB_ * (1.0 + 0.5 * std::sin(kTwoPi * turn_))
			                 + hum * kHumLevel * (0.6 * std::sin(kTwoPi * humPhase_) + 0.4 * std::sin(2.0 * kTwoPi * humPhase_));
			outL += amount * wr * speed * ambientOf(target_.noiseAmbient) * y;
			outR += amount * wr * speed * ambientOf(target_.noiseAmbient) * y;
			// THE PLATTER's THUMPS, at Density's rate, as deep and as big as Size says (not part of the bed: Ambient leaves them).
			if (noiseUnit() < kThumpsPerSecond * densityOf(target_.noiseDensity) * speed / sampleRate_) {
				thump_ = kThumpLevel * sizeOf(target_.noiseSize);
				thumpHz_ = kThumpHz * depth * (0.85 + 0.3 * noiseUnit());
				thumpPhase_ = 0.0;
				++thumps_;
			}
			if (thump_ > 0.0) {
				thumpPhase_ += thumpHz_ / sampleRate_;
				const double t = thump_ * std::sin(kTwoPi * thumpPhase_);
				outL += amount * wr * t;
				outR += amount * wr * t;
				thump_ *= std::exp(-1.0 / (kThumpSeconds * sampleRate_ / 3.0));
				if (thump_ < 1.0e-7) {
					thump_ = 0.0;
				}
			}
		}
		if (ws > 0.0) {
			// THE FLAME's ROAR under the spits: soft low noise, breathing with the flicker, at Ambient.
			const double roar = kRoarLevel * ambientOf(target_.noiseAmbient) * (1.0 + flare) * amount * ws;
			if (roar > 0.0) {
				const double step = 1.0 - std::exp(-kTwoPi * kRoarHz / sampleRate_);
				roar_ += (bedGauss() - roar_) * step;
				roar2_ += (roar_ - roar2_) * step;
				outL += roar * roar2_ * 3.0;
				outR += roar * roar2_ * 3.0;
			}
			// THE WICK SPITTING: bursts, more of them as the flame flares, each a run of crisp spits; a wet wick bubbles.
			if (burstLeft_ <= 0) {
				if (noiseUnit() < kSputterBursts * (1.0 + wet) * (1.0 + 2.0 * flare) * densityOf(target_.noiseDensity) * speed
				                      / sampleRate_) {
					burstLeft_ = static_cast<int64_t>(kSputterBurstSeconds * (0.5 + wet) * (0.5 + noiseUnit()) * sampleRate_);
				}
			}
			else {
				--burstLeft_;
				if (noiseUnit() < kSputterSpits * densityOf(target_.noiseDensity) * speed / sampleRate_) {
					++spits_;
					const double size = 0.01 * std::pow(8.0, noiseUnit());
					if (noiseUnit() < 0.3 * wet) {
						startClick(size * amount * ws, 700.0 * std::exp2(1.5 * noiseUnit()), 0.0015 + 0.0025 * noiseUnit(),
						           2.0 * noiseUnit() - 1.0, kTwoPi * noiseUnit());
					}
					else {
						startClick(size * amount * ws, 5000.0 * std::exp2(1.1 * noiseUnit()), 0.0001 + 0.0002 * noiseUnit(),
						           2.0 * noiseUnit() - 1.0, kTwoPi * noiseUnit());
					}
				}
			}
		}
	}
	for (Click& c : clickVoices_) {
		if (!c.on) {
			continue;
		}
		const double zr = c.zr * c.cr - c.zi * c.ci;
		const double zi = c.zr * c.ci + c.zi * c.cr;
		c.zr = zr;
		c.zi = zi;
		outL += zi * c.gl;
		outR += zi * c.gr;
		if (zr * zr + zi * zi < 1.0e-16) {
			c = Click {};
		}
	}
	// THE TONE (when it is the noise's alone), then the noise's level (`kNoiseGain`).
	if (static_cast<ToneOn>(target_.toneOn) == ToneOn::Noise) {
		toneSample(toneNoise_, outL, outR);
	}
	outL *= kNoiseGain;
	outR *= kNoiseGain;
	noiseL_ = outL;
}

void Candle::toneSample(ToneState& t, double& outL, double& outR) noexcept {
	// THE GRIT, then the FILTER.
	const auto gritKind = static_cast<GritZone>(std::clamp(target_.gritKind, 0, static_cast<int>(kGritZones) - 1));
	const double gritAt = sweepOf(target_.gritValues[static_cast<size_t>(gritKind)]);
	if (gritAt > 0.0) {
		const struct {
			int zone;
			double at;
		} g { static_cast<int>(gritKind), gritAt };
		const auto dirt = [&](double x) {
			switch (static_cast<GritZone>(g.zone)) {
			case GritZone::Warm: {
				const double d = warmDriveOf(g.at);
				return d > 0.0 ? std::tanh(d * x) / d : x;
			}
			case GritZone::Fuzz: {
				return fuzzOf(x, g.at, fuzzCeilingOf(g.at) / kNoiseGain);
			}
			case GritZone::Crush: {
				const double q = std::exp2(crushBitsOf(g.at) - 1.0) * kNoiseGain;
				return std::round(x * q) / q;
			}
			default: return x;
			}
		};
		if (static_cast<GritZone>(g.zone) == GritZone::Decimate) {
			if (--t.decimateLeft <= 0) {
				t.decimateLeft = decimateHoldOf(g.at);
				t.heldL = outL;
				t.heldR = outR;
			}
			outL = t.heldL;
			outR = t.heldR;
		}
		else {
			outL = dirt(outL);
			outR = dirt(outR);
		}
	}
	if (noiseFilterOn_) {
		const auto run = [&](size_t c, double x) {
			float y = static_cast<float>(x);
			if (noiseFilter_.drive > 1.0) {
				y = static_cast<float>(std::tanh(noiseFilter_.drive * y) / noiseFilter_.drive);
			}
			if (noiseFilter_.highpass > 0.0) {
				y = svfRun(t.high[c].ic1, t.high[c].ic2, nfHighCoef_, y)[2];
			}
			if (noiseFilter_.bandHz > 0.0) {
				y = svfRun(t.band[c].ic1, t.band[c].ic2, nfBandCoef_, y)[1] * 1.41421356f;
			}
			if (noiseFilter_.lowpass > 0.0) {
				y = svfRun(t.low[c].ic1, t.low[c].ic2, nfLowCoef_, y)[0];
			}
			return static_cast<double>(y);
		};
		outL = run(0, outL);
		outR = run(1, outR);
	}
}

void Candle::cutSample(double& l, double& r) noexcept {
	// THE LACQUER CUT: a soft compressor, then the band — highpass and lowpass, each a Butterworth two-pole.
	if (!cutWasOn_) {
		cutHp_ = cutLp_ = {};
		cutEnv_ = 0.0;
		cutWasOn_ = true;
	}
	const double env = std::max(std::fabs(l), std::fabs(r));
	cutEnv_ += (env - cutEnv_) * (env > cutEnv_ ? cutAttack_ : cutRelease_);
	if (cutEnv_ < 1.0e-12) {
		cutEnv_ = 0.0;
	}
	const double thr = cutThresholdOf(target_.cut);
	if (cutEnv_ > thr) {
		const double gain = std::pow(cutEnv_ / thr, 1.0 / cutRatioOf(target_.cut) - 1.0);
		l *= gain;
		r *= gain;
	}
	const auto band = [&](size_t c, double x) {
		const float hp = svfRun(cutHp_[c].ic1, cutHp_[c].ic2, cutHpCoef_, static_cast<float>(x))[2];
		return static_cast<double>(svfRun(cutLp_[c].ic1, cutLp_[c].ic2, cutLpCoef_, hp)[0]);
	};
	l = band(0, l);
	r = band(1, r);
}

void Candle::publish() noexcept {
	if (sink_.publish == nullptr) {
		return;
	}
	std::array<float, static_cast<size_t>(Reading::kCount)> v {};
	v[static_cast<size_t>(Reading::LightSeq)] = static_cast<float>(lights_ % 65536u);
	v[static_cast<size_t>(Reading::SplatSeq)] = static_cast<float>(splatCount_ % 65536u);
	v[static_cast<size_t>(Reading::BlobSeq)] = static_cast<float>(blobCount_ % 65536u);
	v[static_cast<size_t>(Reading::Flame)] = static_cast<float>(flame_);
	for (size_t r = 0; r < static_cast<size_t>(kRings); ++r) {
		const double p = ringPower_[r];
		const double db = p > 0.0 ? 10.0 * std::log10(p) : -200.0;
		v[static_cast<size_t>(Reading::Rings) + r] = static_cast<float>(std::clamp(1.0 + db / 96.0, 0.0, 1.0));
		v[static_cast<size_t>(Reading::Running) + r] = static_cast<float>(ringRunning_[r]);
		v[static_cast<size_t>(Reading::Fall) + r] = static_cast<float>(ringFall_[r]);
	}
	int shown = 0;
	for (int i = 0; i < kLayers && shown < kShownBlobs; ++i) {
		if (layers_[static_cast<size_t>(i)].kind != Kind::Blob) {
			continue;
		}
		double p = 0.0;
		double fp = 0.0;
		double up = 0.0;
		for (int k = 1; k < bins_ - 1; ++k) {
			const double m = e_[at(i, k)];
			p += m * m;
			fp += m * m * f_[at(i, k)];
			up += m * m * u_[at(i, k)];
		}
		const double hz = p > 0.0 ? fp / p * binHz_ : kRingLowHz;
		const size_t at2 = static_cast<size_t>(Reading::Blobs) + 2 * static_cast<size_t>(shown);
		v[at2] = static_cast<float>(std::clamp(std::log2(std::max(hz, kRingLowHz) / kRingLowHz) / std::log2(kRingHighHz / kRingLowHz), 0.0, 1.0));
		v[at2 + 1] = static_cast<float>(p > 0.0 ? up / p * target_.halo : 0.0);
		++shown;
	}
	for (int s = shown; s < kShownBlobs; ++s) {
		v[static_cast<size_t>(Reading::Blobs) + 2 * static_cast<size_t>(s)] = -1.0f;
	}
	v[static_cast<size_t>(Reading::Turn)] = static_cast<float>(turn_);
	{
		// THE SMOKE: its power against all the wax's, 0..1.
		double smoke = 0.0;
		double all = 0.0;
		for (int i = 0; i < kLayers; ++i) {
			const Layer& l = layers_[static_cast<size_t>(i)];
			if (l.kind == Kind::Free || l.kind == Kind::Gather) {
				continue;
			}
			all += l.power;
			if (l.smoke) {
				for (int k = 1; k < bins_ - 1; k += 4) {
					smoke += 4.0 * static_cast<double>(se_[at(i, k)]) * se_[at(i, k)];
				}
			}
		}
		v[static_cast<size_t>(Reading::Smoke)] = static_cast<float>(all + smoke > 0.0 ? smoke / (all + smoke) : 0.0);
	}
	int drops = 0;
	for (int i = 0; i < kLayers && drops < kShownDrops; ++i) {
		const Layer& l = layers_[static_cast<size_t>(i)];
		if (l.kind != Kind::Droplet) {
			continue;
		}
		const size_t at2 = static_cast<size_t>(Reading::Drops) + 2 * static_cast<size_t>(drops);
		v[at2] = static_cast<float>(l.place);
		v[at2 + 1] = static_cast<float>(std::clamp(decayOver(l.age, kDropletSeconds), 0.0, 1.0));
		++drops;
	}
	for (int d = drops; d < kShownDrops; ++d) {
		v[static_cast<size_t>(Reading::Drops) + 2 * static_cast<size_t>(d) + 1] = -1.0f;
	}
	for (size_t b = 0; b < static_cast<size_t>(kStopBands); ++b) {
		v[static_cast<size_t>(Reading::StopSpeeds) + b] = static_cast<float>(bands_[b].v);
	}
	{
		v[static_cast<size_t>(Reading::PoolShift)] = static_cast<float>(poolLog2() - static_cast<double>(target_.pool));
	}
	sink_.publish(sink_.context, v.data(), v.size());
}

void Candle::processStereo(float* left, float* right, int frames) noexcept {
	// ONE BUFFER HANDED AS BOTH CHANNELS is the mono road.
	if (left == right) {
		processMono(left, frames);
		return;
	}
	processFrames(left, right, frames, false);
}

void Candle::processMono(float* mono, int frames) noexcept {
	// THE MONO ROAD IS THE STEREO ROAD's LEFT, sample for sample: Halo's far ear, the record's two sides and the Cut's
	// shared squeeze all reach the left from the right, so the right is rendered too, a chunk at a time beside it.
	for (int at = 0; at < frames; at += kMonoChunk) {
		const int n = std::min(kMonoChunk, frames - at);
		std::copy(mono + at, mono + at + n, monoRight_.begin());
		processFrames(mono + at, monoRight_.data(), n, false);
	}
}

//--------------------------------------------------------------------------------------------------//
// THE OPS TABLE — what the registry holds.                                                              //
//--------------------------------------------------------------------------------------------------//

namespace {

struct OpsCandle {
	Candle engine {};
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

OpsCandle* asCandle(void* storage) noexcept {
	return static_cast<OpsCandle*>(storage);
}

bool formatText(size_t control, double value, const device::TextView&, char* out, size_t size) {
	// THE ENDS THAT MEAN SOMETHING ELSE: Wax's top is a hold, Restart's bottom a cut, Pool's bottom no pool.
	const auto say = [&](const char* text) {
		std::snprintf(out, size, "%s", text);
		return true;
	};
	switch (static_cast<Param>(control)) {
	case Param::Wax: return value >= kWaxLog2Max - 1.0e-6 ? say("Clock") : false;
	case Param::Restart: return value <= kRestartLog2Min + 1.0e-6 ? say("Cut") : false;
	case Param::Pool: return value <= kPoolLog2Min + 1.0e-6 ? say("Off") : false;
	default: return false;
	}
}

} // namespace

const device::AudioOps kAudioOps {
	.stateBytes = sizeof(OpsCandle),
	.stateAlign = alignof(OpsCandle),
	.construct = [](void* storage) { new (storage) OpsCandle {}; },
	.destruct = [](void* storage) { asCandle(storage)->~OpsCandle(); },
	.prepare = [](void* storage, double sampleRate, int) { asCandle(storage)->engine.prepare(sampleRate); },
	.reset = [](void* storage) { asCandle(storage)->engine.reset(); },
	.setFields = [](void* storage, const float* fields, size_t fieldsPresent) {
		asCandle(storage)->setFields(fields, fieldsPresent);
	},
	.processStereo = [](void* storage, float* left, float* right, int frames) {
		asCandle(storage)->engine.processStereo(left, right, frames);
	},
	.processMono = [](void* storage, float* mono, int frames) { asCandle(storage)->engine.processMono(mono, frames); },
	.setNoteContext = [](void* storage, const device::NoteContext& note) { asCandle(storage)->engine.setTickPhase(note.tickPhase); },
	.setTransportClock = [](void* storage, const device::TransportClock& clock) {
		asCandle(storage)->engine.setTransportClock(clock);
	},
	.setReadingsSink = [](void* storage, device::ReadingsSink sink) { asCandle(storage)->engine.setReadingsSink(sink); },
	.holdsTail = [](const void* storage) { return static_cast<const OpsCandle*>(storage)->engine.holdsTail(); },
};

const device::TextOps kTextOps { .format = &formatText };

const device::NoteOps kNoteOps {
	.stateBytes = sizeof(OpsCandle),
	.stateAlign = alignof(OpsCandle),
	.construct = [](void* storage) { new (storage) OpsCandle {}; },
	.destruct = [](void* storage) { asCandle(storage)->~OpsCandle(); },
	// THE NOTE TABLE CARRIES NO LONGEST BLOCK: a rack prepares this object once, through the audio table.
	.prepare = [](void* storage, double sampleRate) { asCandle(storage)->engine.prepare(sampleRate); },
	.setFields = [](void* storage, const float* fields, size_t fieldsPresent) {
		asCandle(storage)->setFields(fields, fieldsPresent);
	},
	// **A LISTENER, SO A PASS-THROUGH** (Marble Run's): every note goes on down the chain as it came, and with Notes on its
	// onsets are queued for the next process call, where each lights the candle on its sample.
	.processNotes =
	    [](void* storage, const device::NoteEvent* in, size_t inCount, device::NoteEvent* out, size_t outCapacity,
	       size_t* outCount) {
		    const size_t n = std::min(inCount, outCapacity);
		    std::copy(in, in + n, out);
		    *outCount = n;
		    asCandle(storage)->engine.queueNotes(in, n);
	    },
	.listensOnly = true,
	// NOTES OFF IS NO NOTE DEVICE: the host passes it over.
	.active = [](const void* storage) {
		const Settings& t = static_cast<const OpsCandle*>(storage)->engine.target();
		return t.feedNotes || t.poolTrack; // Track hears the notes too, though they light nothing
	},
};

} // namespace feathers::fx::candle
