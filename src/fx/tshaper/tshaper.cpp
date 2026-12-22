/*
 * Copyright © 2026 Owlet Records
 *
 * This file is part of Feathers.
 *
 * Feathers is free software: you can redistribute it and/or modify it under the terms of the GNU General Public
 * License as published by the Free Software Foundation, either version 3 of the License, or (at your option) any
 * later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied
 * warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with Feathers. If not, see
 * <https://www.gnu.org/licenses/>.
 *
 * --- Additional terms under GNU GPL version 3 section 7 ---
 * This file requires preservation of the above copyright notice and author attribution in all copies or substantial
 * portions of this file.
 */

#include "fx/tshaper/tshaper.h"

#include "fx/dyn/clip_curve.h"
#include "fx/tshaper/tshaper_types.h"

#include <algorithm>
#include <cmath>
#include <new>

// THE TRANSIENT SHAPER'S RENDER — one sample at a time, per channel: four followers detect where a hit is (its
// onset, its early tail, its late tail), each phase's ratio earns its gain, and the optional clip stage caps what
// leaves. See `tshaper.h` for the state's shape and `tshaper_types.h` for what each control MEANS.
//
// THE FOLLOWERS ARE `dsp::compander`'s discipline: one-poles in the LINEAR domain, floored at kEnvelopeFloor so
// silence ends in EXACT zero and never parks in the denormals (the tail-reaches-silence rule, CLAUDE.md). Only
// `held` reads the input; the other three read `held`, so a steady tone — whose `held` sits still at its peak
// through every cycle — leaves all three ratios at exactly 1.
//
// THE GAIN IS APPLIED PER SAMPLE TO THE INPUT SAMPLE ITSELF (no lookahead, no delay): out = x · g, where g is the
// product of the three phase gains mixed toward dry. A hit's first sample raises `held` as it passes, so the
// shaping of a hit is immediate. Silence in is silence out, whatever g is: the device has no tail of its own.

namespace feathers::fx::tshaper {

namespace {

/// THE FOLLOWER'S ONE-POLE STEP FOR A TIME CONSTANT, `1 - e^(-1/(t·sr))`, never under one sample —
/// `dsp::compander::coefFor`'s form, so the three followers here and the companders elsewhere read alike.
[[nodiscard]] inline float stepFor(double seconds, double sampleRate) noexcept {
	if (seconds <= 0.0) {
		return 1.0f; // instant: the follower rides the level exactly (a LogSeconds minimum means no time at all)
	}
	return static_cast<float>(1.0 - std::exp(-1.0 / std::max(1.0, seconds * sampleRate)));
}

/// A ONE-POLE MOVE TOWARD `target`, floored: anything under kEnvelopeFloor is exactly 0.
[[nodiscard]] inline float approach(float env, float target, float step) noexcept {
	env += (target - env) * step;
	return env < kEnvelopeFloor ? 0.0f : env;
}

} // namespace

void Tshaper::refreshSteps() noexcept {
	// THE THREE KNOB TIMES FROM THE ROW — `timesOf` turns each log2 control into seconds, its minimum meaning
	// instant. A time of 0 gives a step of exactly 1: the follower rides `held` sample for sample, and its ratio
	// is 1 — the phase has no length, so there is nothing for its amount to shape.
	const Times t = timesOf(target_);
	onsetStep_ = stepFor(t.fast, sampleRate_);
	pumpStep_ = stepFor(t.pumpRelease, sampleRate_);
	bodyStep_ = stepFor(t.slow, sampleRate_);
	peakStep_ = stepFor(kPeakReleaseSeconds, sampleRate_);
	holdSamples_ = static_cast<int>(std::lround(kHoldSeconds * sampleRate_));
}

void Tshaper::prepare(double sampleRate) noexcept {
	sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
	refreshSteps(); // THE STEPS FOLLOW THE ROW'S TIMES, not the constants: a timing knob is live from the first block
	// THE AMOUNT RAMPS ARE SIZED HERE AND NOWHERE ELSE — Comp's `forEachRamp` in one line: a ramp prepared at
	// the old rate would carry its old length into the new one. ONE SET PER CHANNEL (see tshaper.h): sharing one
	// set between the two roads let whichever road read first run ahead by a block per call.
	amountsL_.prepare(sampleRate_);
	amountsR_.prepare(sampleRate_);
	reset();
}

void Tshaper::reset() noexcept {
	detL_ = {};
	detR_ = {};
	// THE RAMPS FORGET TOO — "as if just switched on": the first `set` after this SNAPS to its target
	// (`LinearRamp`'s contract), so a device reset mid-ramp starts at its settings, not partway through one.
	amountsL_.reset();
	amountsR_.reset();
}

Tshaper::Levels Tshaper::levelsForTest() const noexcept {
	return Levels { detL_.env, detR_.env };
}

void Tshaper::processChannel(float* io, int frames, Detector& det, Amounts& amounts) noexcept {
	// THE AMOUNTS THAT SCALE AUDIO ARE AIMED AT THE START OF EACH BLOCK (Comp's `aimRamps` in `process`), so the
	// first block after a construct or a reset SNAPS to its settings whether or not fields arrived in between, and
	// a mid-flight change continues from the value reached. Every one is CONSUMED with `.next()` once per sample:
	// a ramp that is aimed but never read never moves.
	amounts.amount.set(target_.amount);
	amounts.attack.set(target_.attack);
	amounts.pump.set(target_.pump);
	amounts.sustain.set(target_.sustain);
	amounts.mix.set(target_.mix);
	const bool clipOn = target_.clip;
	std::array<float, kFollowers>& env = det.env;
	for (int i = 0; i < frames; ++i) {
		const float x = io[i];
		if (!std::isfinite(x)) {
			io[i] = 0.0f; // the one treatment every guard in this tree uses: a non-finite sample becomes silence
			continue;
		}
		const float level = std::fabs(x);
		// HELD: a new peak is taken at once and held; a peak NEARLY as high re-arms the hold without lowering it
		// (a sampled sine's peaks wander below its true peak from cycle to cycle, and without the re-arm the hold
		// runs out between two such peaks and `held` droops on a steady tone); once the hold runs out it releases
		// toward the level.
		if (level >= env[Held]) {
			env[Held] = level;
			det.holdLeft = holdSamples_;
		}
		else if (level >= env[Held] * kRearmFraction) {
			det.holdLeft = holdSamples_;
		}
		else if (det.holdLeft > 0) {
			--det.holdLeft;
		}
		else {
			env[Held] = approach(env[Held], level, peakStep_);
		}
		const float held = env[Held];
		// ONSET lags `held` on the way up (the attack phase is the lag) and drops with it at once, so a falling
		// hit has no attack ratio at all.
		env[Onset] = held < env[Onset] ? held : approach(env[Onset], held, onsetStep_);
		// PUMP and BODY take every new peak at once and release behind `held` at their own speeds: how far each
		// trails is the tail it measures.
		env[Pump] = held >= env[Pump] ? held : approach(env[Pump], held, pumpStep_);
		env[Body] = held >= env[Body] ? held : approach(env[Body], held, bodyStep_);

		const Shaping shaping = shapingOf(amounts.amount.next(), amounts.attack.next(), amounts.pump.next(),
		                                amounts.sustain.next());
		const float mix = amounts.mix.next();
		// THE GAIN LAW: each phase's ratio raised to its exponent — exactly 1 at the neutral patch (exponent 0) and on
		// any steady signal (ratio 1) — then mixed toward dry in the two-ended form Comp uses, exact at both ends.
		const float g = gainOf(ratioOf(held, env[Onset]), shaping.attackExponent) *
		                gainOf(ratioOf(env[Pump], held), shaping.pumpExponent) *
		                gainOf(ratioOf(env[Body], env[Pump]), shaping.sustainExponent);
		float y = x * (1.0f - mix + mix * g);
		if (clipOn) {
			y = dyn::softClip(y, kClipKnee);
		}
		io[i] = y;
	}
}

void Tshaper::processStereo(float* left, float* right, int frames) noexcept {
	// THE ALIASING GUARD (SmoothShaper's `renderFrames` discipline): the mono road hands ONE buffer as both
	// channels (`processMono` calls this with left == right). With two distinct buffers each road reads its own
	// input and there is nothing to guard. With one buffer, a sample written as the left's output must NOT be read
	// back as the right's input — that would run it through the detector twice, and the mono road would cease to
	// BE the stereo road's left channel, sample for sample (the house contract `test_fx_devices.cpp` checks). So
	// when the pointers are equal only the LEFT road runs: its render is what survives in the buffer, which is
	// exactly the contract. The right road has no second buffer to live in — a host that wants true stereo passes
	// two pointers — and its followers deliberately do not advance on a mono call: they keep their state for a
	// later stereo call, where they will run on real samples. One channel shaped is the honest statement of what a
	// mono call can be.
	if (left == right) {
		processChannel(left, frames, detL_, amountsL_);
		return;
	}
	processChannel(left, frames, detL_, amountsL_);
	processChannel(right, frames, detR_, amountsR_);
}

void Tshaper::processMono(float* mono, int frames) noexcept {
	// THE STEREO ROAD'S LEFT CHANNEL — the house contract (CLAUDE.md): a device's mono road is its stereo road's
	// left, so a voice's timbre cannot change when the character bank's stereo window opens or shuts. The aliasing
	// guard in `processStereo` keeps exactly that: one buffer as both channels leaves the LEFT channel's render.
	processStereo(mono, mono, frames);
}

double plotTimeAt(size_t i, size_t n) noexcept {
	if (n < 2) {
		return kPlotStartSeconds;
	}
	const double t = static_cast<double>(i) / static_cast<double>(n - 1);
	return kPlotStartSeconds * std::pow(kPlotEndSeconds / kPlotStartSeconds, t);
}

void gainOverReferenceHit(const Settings& settings, std::span<float> out) noexcept {
	if (out.empty()) {
		return;
	}
	Settings s = settings;
	s.clip = false;
	s.enabled = true;
	Tshaper engine;
	engine.prepare(kPlotSampleRate);
	engine.setTarget(s);
	constexpr int kBlockFrames = 256;
	std::array<float, kBlockFrames> in {};
	std::array<float, kBlockFrames> io {};
	const double decayPerSample = std::exp(-1.0 / (kPlotHitDecaySeconds * kPlotSampleRate));
	const auto lastSample = static_cast<long>(std::lround(kPlotEndSeconds * kPlotSampleRate));
	size_t point = 0;
	long pointSample = std::lround(plotTimeAt(0, out.size()) * kPlotSampleRate);
	double level = kPlotHitLevel;
	for (long start = 0; start <= lastSample && point < out.size(); start += kBlockFrames) {
		for (int i = 0; i < kBlockFrames; ++i) {
			in[static_cast<size_t>(i)] = static_cast<float>(level);
			io[static_cast<size_t>(i)] = in[static_cast<size_t>(i)];
			level *= decayPerSample;
		}
		engine.processMono(io.data(), kBlockFrames);
		// EVERY PLOT POINT WHOSE SAMPLE FELL IN THIS BLOCK takes its gain; several points share a sample near the
		// start of the log axis, where the points are closer together than one sample.
		while (point < out.size() && pointSample < start + kBlockFrames) {
			const auto k = static_cast<size_t>(pointSample - start);
			out[point] = in[k] > 0.0f ? io[k] / in[k] : 1.0f;
			++point;
			if (point < out.size()) {
				pointSample = std::lround(plotTimeAt(point, out.size()) * kPlotSampleRate);
			}
		}
	}
	for (; point < out.size(); ++point) {
		out[point] = 1.0f; // past the rendered window (unreachable for a sane axis): unity, the honest default
	}
}

//--------------------------------------------------------------------------------------------------//
// THE OPS TABLE — what the registry holds.                                                              //
//--------------------------------------------------------------------------------------------------//

namespace {

struct OpsTshaper {
	Tshaper engine {};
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

OpsTshaper* asTshaper(void* storage) noexcept {
	return static_cast<OpsTshaper*>(storage);
}

} // namespace

const device::AudioOps kAudioOps {
	.stateBytes = sizeof(OpsTshaper),
	.stateAlign = alignof(OpsTshaper),
	.construct = [](void* storage) { new (storage) OpsTshaper {}; },
	.destruct = [](void* storage) { asTshaper(storage)->~OpsTshaper(); },
	.prepare = [](void* storage, double sampleRate, int) { asTshaper(storage)->engine.prepare(sampleRate); },
	.reset = [](void* storage) { asTshaper(storage)->engine.reset(); },
	.setFields =
	    [](void* storage, const float* fields, size_t fieldsPresent) {
		    asTshaper(storage)->setFields(fields, fieldsPresent);
	    },
	.processStereo =
	    [](void* storage, float* left, float* right, int frames) {
		    asTshaper(storage)->engine.processStereo(left, right, frames);
	    },
	// THE MONO ROAD IS THE STEREO ROAD'S LEFT — the house contract (see `Tshaper::processMono`).
	.processMono = [](void* storage, float* mono, int frames) { asTshaper(storage)->engine.processMono(mono, frames); },
};

} // namespace feathers::fx::tshaper