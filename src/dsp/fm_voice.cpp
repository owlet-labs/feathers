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

#include "dsp/fm_voice.h"

#include "dsp/fm_carrier.h"

#include <algorithm>
#include <cmath>
#include <type_traits>

namespace feathers::fmx {

namespace {

constexpr double kTwoPi = 6.283185307179586;

constexpr double kTwoTo64 = 18446744073709551616.0;
/// A PHASE STEP, cycles per sample (any size: only the fraction of a cycle counts), as a fixed-point step.
inline uint64_t fixedStep(double cyclesPerSample) { return static_cast<uint64_t>((cyclesPerSample - std::floor(cyclesPerSample)) * kTwoTo64); }
/// A fixed-point phase as cycles, 0 up to 1.
inline double phaseOf(uint64_t p) { return static_cast<double>(p) * (1.0 / kTwoTo64); }

inline float mixf(float a, float b, float t) { return a + (b - a) * t; }

/// THE WHITE NOISE at sample `k` of the stream `seed` names: a mixing function of the pair (splitmix64's finaliser), uniform in -1..1.
inline float noiseAt(uint64_t seed, uint64_t k) {
	uint64_t x = seed + k * 0x9E3779B97F4A7C15ull;
	x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
	x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
	x ^= x >> 31;
	return static_cast<float>(static_cast<int32_t>(x >> 32)) * (1.0f / 2147483648.0f);
}

double cornerHz(float color) { return 100.0 * std::pow(200.0, static_cast<double>(std::clamp(color, 0.0f, 1.0f))); }

} // namespace

void Voice::setSampleRate(double hostRate) {
	hostRate_ = hostRate > 0.0 ? hostRate : 48000.0;
	innerRate_ = hostRate_ * kOversample;
	warmShapeTables();
	reset();
}

Voice::Live Voice::liveOf(const Controls& c) const {
	Live l;
	l.wA = normaliseShapes(c.a.shapes);
	l.wB = normaliseShapes(c.b.shapes);
	l.levelA = c.a.level;
	l.levelB = c.b.level;
	l.levelN = c.noiseLevel;
	l.levelS = c.subLevel;
	l.fmB = c.fmFromB;
	l.fmN = c.fmFromNoise;
	l.fmS = c.fmFromSub;
	l.am = c.amFromB;
	l.ring = c.ringFromB;
	l.master = c.master;
	l.width = c.width;
	l.ratioA = static_cast<float>(std::exp2((static_cast<double>(c.a.coarseSemitones) + static_cast<double>(c.a.fineCents) / 100.0) / 12.0));
	l.ratioB = static_cast<float>(std::exp2((static_cast<double>(c.b.coarseSemitones) + static_cast<double>(c.b.fineCents) / 100.0) / 12.0));
	l.subRatio = static_cast<float>(std::exp2(static_cast<double>(std::clamp(c.subOctave, -2, 0))));
	const double corner = std::min(cornerHz(c.noiseColor), 0.45 * innerRate_);
	l.noiseCoef = static_cast<float>(1.0 - std::exp(-kTwoPi * corner / innerRate_));
	// A one-pole of white noise has variance coef / (2 - coef) of the white's: restore it, then set the level every colour shares.
	l.noiseGain = static_cast<float>(std::sqrt((2.0 - static_cast<double>(l.noiseCoef)) / static_cast<double>(l.noiseCoef)) * 0.6);
	return l;
}

void Voice::reset() {
	phA_ = phB_ = phS_ = 0;
	noiseSeed_ = 1;
	noiseCount_ = 0;
	noiseState_ = 0.0f;
	decL_.reset();
	decR_.reset();
	rightStale_ = true;
	from_ = to_ = liveOf(target_);
	rampDone_ = kRampHost;
}

void Voice::noteOn(double hz, uint32_t seed) {
	noteHz_ = hz;
	phA_ = fixedStep(static_cast<double>(target_.a.phaseTurns));
	phB_ = fixedStep(static_cast<double>(target_.b.phaseTurns));
	phS_ = 0;
	uint32_t z = seed * 2654435761u + 0x9E3779B9u;
	z ^= z >> 15;
	z *= 2246822519u;
	z ^= z >> 13;
	noiseSeed_ = (static_cast<uint64_t>(z) << 32) | static_cast<uint64_t>(z * 2654435761u);
	noiseCount_ = 0;
	noiseState_ = 0.0f;
	decL_.reset();
	decR_.reset();
	rightStale_ = true;
	from_ = to_ = liveOf(target_);
	rampDone_ = kRampHost;
}

void Voice::setControls(const Controls& c) {
	// FROM WHERE THE RAMP NOW STANDS, so a second change in mid-ramp does not jump.
	const float t = static_cast<float>(rampDone_) / static_cast<float>(kRampHost);
	const Live next = liveOf(c);
	Live now = to_;
	if (rampDone_ < kRampHost) {
		now.wA = { mixf(from_.wA.sine, to_.wA.sine, t), mixf(from_.wA.triangle, to_.wA.triangle, t), mixf(from_.wA.saw, to_.wA.saw, t), mixf(from_.wA.square, to_.wA.square, t) };
		now.wB = { mixf(from_.wB.sine, to_.wB.sine, t), mixf(from_.wB.triangle, to_.wB.triangle, t), mixf(from_.wB.saw, to_.wB.saw, t), mixf(from_.wB.square, to_.wB.square, t) };
		now.levelA = mixf(from_.levelA, to_.levelA, t);
		now.levelB = mixf(from_.levelB, to_.levelB, t);
		now.levelN = mixf(from_.levelN, to_.levelN, t);
		now.levelS = mixf(from_.levelS, to_.levelS, t);
		now.fmB = mixf(from_.fmB, to_.fmB, t);
		now.fmN = mixf(from_.fmN, to_.fmN, t);
		now.fmS = mixf(from_.fmS, to_.fmS, t);
		now.am = mixf(from_.am, to_.am, t);
		now.ring = mixf(from_.ring, to_.ring, t);
		now.master = mixf(from_.master, to_.master, t);
		now.width = mixf(from_.width, to_.width, t);
		now.ratioA = mixf(from_.ratioA, to_.ratioA, t);
		now.ratioB = mixf(from_.ratioB, to_.ratioB, t);
		now.subRatio = mixf(from_.subRatio, to_.subRatio, t);
		now.noiseCoef = mixf(from_.noiseCoef, to_.noiseCoef, t);
		now.noiseGain = mixf(from_.noiseGain, to_.noiseGain, t);
	}
	from_ = now;
	to_ = next;
	target_ = c;
	rampDone_ = 0;
}

void Voice::renderMono(float* out, int n) {
	rightStale_ = true;
	render(out, nullptr, n, false);
}

void Voice::renderStereo(float* left, float* right, int n) {
	if (rightStale_) {
		static_assert(std::is_trivially_copyable_v<Halfband4x>, "the right ear adopts the left's decimator by copying its state");
		decR_ = decL_;
		rightStale_ = false;
	}
	render(left, right, n, true);
}

void Voice::render(float* left, float* right, int n, bool stereo) {
	n = std::clamp(n - n % 4, 0, kMaxHost);
	if (n == 0) {
		return;
	}
	const int inner = n * kOversample;
	// THE CONTROLS AT EACH HOST SAMPLE: a ramp is in host samples from the change, so the result does not depend on how calls were chopped. With no ramp running (the usual
	// call) every sample reads the one `to_`, and nothing is built.
	const bool steady = rampDone_ >= kRampHost;
	std::array<Live, kMaxHost>& live = live_; // a member: a stack array of them would be constructed on every call, steady or not
	if (!steady) {
		for (int i = 0; i < n; ++i) {
			const int step = rampDone_ + i + 1;
			if (step >= kRampHost) {
				live[static_cast<size_t>(i)] = to_;
				continue;
			}
			const float t = static_cast<float>(step) / static_cast<float>(kRampHost);
			Live& l = live[static_cast<size_t>(i)];
			l = to_;
			l.wA = { mixf(from_.wA.sine, to_.wA.sine, t), mixf(from_.wA.triangle, to_.wA.triangle, t), mixf(from_.wA.saw, to_.wA.saw, t), mixf(from_.wA.square, to_.wA.square, t) };
			l.wB = { mixf(from_.wB.sine, to_.wB.sine, t), mixf(from_.wB.triangle, to_.wB.triangle, t), mixf(from_.wB.saw, to_.wB.saw, t), mixf(from_.wB.square, to_.wB.square, t) };
			l.levelA = mixf(from_.levelA, to_.levelA, t);
			l.levelB = mixf(from_.levelB, to_.levelB, t);
			l.levelN = mixf(from_.levelN, to_.levelN, t);
			l.levelS = mixf(from_.levelS, to_.levelS, t);
			l.fmB = mixf(from_.fmB, to_.fmB, t);
			l.fmN = mixf(from_.fmN, to_.fmN, t);
			l.fmS = mixf(from_.fmS, to_.fmS, t);
			l.am = mixf(from_.am, to_.am, t);
			l.ring = mixf(from_.ring, to_.ring, t);
			l.master = mixf(from_.master, to_.master, t);
			l.width = mixf(from_.width, to_.width, t);
			l.ratioA = mixf(from_.ratioA, to_.ratioA, t);
			l.ratioB = mixf(from_.ratioB, to_.ratioB, t);
			l.subRatio = mixf(from_.subRatio, to_.subRatio, t);
			l.noiseCoef = mixf(from_.noiseCoef, to_.noiseCoef, t);
			l.noiseGain = mixf(from_.noiseGain, to_.noiseGain, t);
		}
	}
	const auto at = [&](int host) -> const Live& { return steady ? to_ : live[static_cast<size_t>(host)]; };
	rampDone_ = std::min(kRampHost, rampDone_ + n);

	// WHICH SLOTS DO ANYTHING THIS CALL: one that is out of the mix and reaches nothing is not rendered (its phase, or the noise stream, goes on by the same steps, so what a call
	// sounds like never depends on which slots stood idle before it). A slot counts as live if either end of a ramp makes it so.
	const auto live2 = [&](auto&& pick) { return pick(to_) || (!steady && pick(from_)); };
	const bool useB = live2([](const Live& l) { return l.levelB != 0.0f || l.fmB != 0.0f || l.am != 0.0f || l.ring != 0.0f; });
	const bool useN = live2([](const Live& l) { return l.levelN != 0.0f || l.fmN != 0.0f; });
	const bool useS = live2([](const Live& l) { return l.levelS != 0.0f || l.fmS != 0.0f; });
	const bool useMod = live2([](const Live& l) { return l.fmB != 0.0f || l.fmN != 0.0f || l.fmS != 0.0f; });
	const bool useAmRing = live2([](const Live& l) { return l.am != 0.0f || l.ring != 0.0f; });

	// A's MIP, ONCE FOR THE CALL, for the highest frequency FM can drive it to; the indices are scaled so that stays under the cap.
	const double fA = noteHz_ * static_cast<double>(std::max(from_.ratioA, to_.ratioA));
	const double fB = noteHz_ * static_cast<double>(std::max(from_.ratioB, to_.ratioB));
	const double fS = noteHz_ * static_cast<double>(std::max(from_.subRatio, to_.subRatio));
	const bool noiseFm = std::max(from_.fmN, to_.fmN) != 0.0f;
	const double fN = noiseFm ? std::min(cornerHz(target_.noiseColor), 0.45 * innerRate_) : 0.0; // a power per call, so only where noise reaches A
	const double deviation = kTwoPi * (static_cast<double>(std::max(from_.fmB, to_.fmB)) * fB + static_cast<double>(std::max(from_.fmN, to_.fmN)) * fN
	                                   + static_cast<double>(std::max(from_.fmS, to_.fmS)) * fS);
	float scale = 1.0f;
	if (deviation > 0.0) {
		scale = static_cast<float>(std::clamp((kFmTopCapHz - fA) / deviation, 0.0, 1.0));
	}
	const double topA = std::min(fA + deviation * static_cast<double>(scale), kFmTopCapHz);
	const int mipA = shapesMipFor(topA, hostRate_);
	const int mipB = useB ? shapesMipFor(fB, hostRate_) : 0;
	lastMip_ = mipA;
	lastFmScale_ = scale;

	alignas(16) std::array<float, kMaxInner> bBuf, nBuf, sBuf, mBuf, aBufL, aBufR, mixL, mixR;
	const double innerHz = 1.0 / innerRate_;
	// SUB, NOISE AND B, each into its own buffer (the order is fixed: no slot takes from a later one).
	if (useS) {
		for (int h = 0; h < n; ++h) {
			const uint64_t inc = fixedStep(noteHz_ * static_cast<double>(at(h).subRatio) * innerHz);
			for (int k = 0; k < kOversample; ++k) {
				phS_ += inc;
				sBuf[static_cast<size_t>(4 * h + k)] = fm::evalCarrier(phaseOf(phS_));
			}
		}
	}
	else {
		if (steady) {
			phS_ += static_cast<uint64_t>(4 * n) * fixedStep(noteHz_ * static_cast<double>(to_.subRatio) * innerHz); // one step for the whole call: the same sum, exactly
		}
		else {
			for (int h = 0; h < n; ++h) {
				phS_ += 4 * fixedStep(noteHz_ * static_cast<double>(at(h).subRatio) * innerHz);
			}
		}
	}
	if (useN) {
		for (int h = 0; h < n; ++h) {
			const Live& l = at(h);
			for (int k = 0; k < kOversample; ++k) {
				noiseState_ += l.noiseCoef * (noiseAt(noiseSeed_, noiseCount_++) - noiseState_);
				nBuf[static_cast<size_t>(4 * h + k)] = std::clamp(noiseState_ * l.noiseGain, -1.0f, 1.0f);
			}
		}
	}
	else {
		noiseCount_ += static_cast<uint64_t>(inner); // the count goes on, so a slot switched on later hears the same noise whichever calls came before
	}
	if (useB) {
		for (int h = 0; h < n; ++h) {
			const Live& l = at(h);
			const uint64_t inc = fixedStep(noteHz_ * static_cast<double>(l.ratioB) * innerHz);
			for (int k = 0; k < kOversample; ++k) {
				phB_ += inc;
				bBuf[static_cast<size_t>(4 * h + k)] = evalShapes(l.wB, mipB, phaseOf(phB_));
			}
		}
	}
	else {
		if (steady) {
			phB_ += static_cast<uint64_t>(4 * n) * fixedStep(noteHz_ * static_cast<double>(to_.ratioB) * innerHz);
		}
		else {
			for (int h = 0; h < n; ++h) {
				phB_ += 4 * fixedStep(noteHz_ * static_cast<double>(at(h).ratioB) * innerHz);
			}
		}
	}
	if (useMod) {
		for (int h = 0; h < n; ++h) {
			const Live& l = at(h);
			for (int k = 0; k < kOversample; ++k) {
				const size_t j = static_cast<size_t>(4 * h + k);
				mBuf[j] = scale * ((useB ? l.fmB * bBuf[j] : 0.0f) + (useN ? l.fmN * nBuf[j] : 0.0f) + (useS ? l.fmS * sBuf[j] : 0.0f));
			}
		}
	}
	// A, FOR THE LEFT EAR (or both when the ears agree), then the right with the modulator's polarity turned by Width. `polarity` is 1 for the left.
	const uint64_t phStart = phA_;
	const auto renderA = [&](float* aBuf, float* mix, bool rightEar) {
		uint64_t ph = phStart;
		for (int h = 0; h < n; ++h) {
			const Live& l = at(h);
			const uint64_t inc = fixedStep(noteHz_ * static_cast<double>(l.ratioA) * innerHz);
			const float polarity = rightEar ? 1.0f - 2.0f * l.width : 1.0f;
			for (int k = 0; k < kOversample; ++k) {
				const size_t j = static_cast<size_t>(4 * h + k);
				ph += inc;
				float a = useMod ? evalShapes(l.wA, mipA, phaseOf(ph) + static_cast<double>(polarity * mBuf[j])) : evalShapes(l.wA, mipA, phaseOf(ph));
				if (useAmRing) {
					a *= 1.0f + l.am * bBuf[j];
					a += l.ring * (a * bBuf[j] - a);
				}
				aBuf[j] = a;
				float m = l.levelA * a;
				if (useB) {
					m += l.levelB * bBuf[j];
				}
				if (useN) {
					m += l.levelN * nBuf[j];
				}
				if (useS) {
					m += l.levelS * sBuf[j];
				}
				mix[j] = l.master * m;
			}
		}
		return ph;
	};
	const uint64_t phEnd = renderA(aBufL.data(), mixL.data(), false);
	if (stereo) {
		(void)renderA(aBufR.data(), mixR.data(), true);
	}
	phA_ = phEnd;
	decL_.decimate(mixL.data(), left, n);
	if (stereo) {
		decR_.decimate(mixR.data(), right, n);
	}
}

} // namespace feathers::fmx