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

// THE TRANSIENT SHAPER'S RENDER — one sample at a time, per channel: three one-pole followers shape the gain
// around unity, and the optional clip stage caps what leaves. See `tshaper.h` for the state's shape and
// `tshaper_types.h` for what each control MEANS.
//
// THE FOLLOWERS ARE `dsp::compander`'s discipline applied three times: a one-pole in the LINEAR domain with an
// asymmetric rise and fall, floored at kEnvelopeFloor so silence ends in EXACT zero and never parks in the
// denormals (the tail-reaches-silence rule, CLAUDE.md). The fast follower rides the signal's own envelope
// (rise = fall = its step); the slow follower likewise; the PUMP follower snaps open instantly on a rise and
// droops closed at its release step — that asymmetry IS the pump: gain is taken away from what follows a hit,
// which is why its exponent runs one way only.
//
// THE GAIN LAW IS APPLIED PER SAMPLE TO THE INPUT SAMPLE ITSELF (no lookahead, no delay): out = x · g(env(x)),
// where g is the product of the three laws mixed toward dry. A transient's first samples raise the envelope as
// they pass, so the shaping of a hit is immediate — the same immediacy the classic two-knob tools are bought
// for.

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

/// ONE FOLLOWER'S STEP: toward the level when it rises (the `up` step), away when it falls (the `down` step),
/// then floored — anything under kEnvelopeFloor is exactly 0, so a tail ends in exact silence. The asymmetry is
/// the whole difference between the three followers: fast and slow are symmetric (up == down), pump is not.
[[nodiscard]] inline float follow(float env, float level, float up, float down) noexcept {
	env += (level - env) * (level > env ? up : down);
	if (env < kEnvelopeFloor) {
		env = 0.0f;
	}
	return env;
}

} // namespace

void Tshaper::refreshSteps() noexcept {
	// THE THREE FOLLOWER TIMES FROM THE ROW — `timesOf` turns each log2 control into seconds, its minimum meaning
	// instant. A time of 0 gives a step of exactly 1: the follower rides the level sample for sample.
	const Times t = timesOf(target_);
	steps_[0] = stepFor(t.fast, sampleRate_);
	steps_[1] = stepFor(t.slow, sampleRate_);
	steps_[2] = stepFor(t.pumpRelease, sampleRate_);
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
	envL_.fill(0.0f);
	envR_.fill(0.0f);
	// THE RAMPS FORGET TOO — "as if just switched on": the first `set` after this SNAPS to its target
	// (`LinearRamp`'s contract), so a device reset mid-ramp starts at its settings, not partway through one.
	amountsL_.reset();
	amountsR_.reset();
}

Tshaper::Levels Tshaper::levelsForTest() const noexcept {
	return Levels { envL_, envR_ };
}

void Tshaper::processChannel(float* io, int frames, std::array<float, 3>& env, Amounts& amounts) noexcept {
	// THE AMOUNTS THAT SCALE AUDIO ARE AIMED AT THE START OF EACH BLOCK (Comp's `aimRamps` in `process`), so
	// the first block after a construct or a reset SNAPS to its settings whether or not fields arrived in
	// between, and a mid-flight change continues from the value reached. The exponents are pure functions of
	// these four numbers, so what ramps is the amount; the law reads the ramped value per sample — and every one
	// of the four is CONSUMED with `.next()` here, once per sample: a ramp that is aimed but never read never
	// moves (its `value` stays at whatever it last landed on), which froze attack/pump/sustain at their post-reset
	// snap and left mid-flight changes inaudible until the next reset.
	amounts.amount.set(target_.amount);
	amounts.attack.set(target_.attack);
	amounts.pump.set(target_.pump);
	amounts.sustain.set(target_.sustain);
	amounts.mix.set(target_.mix);
	const bool clipOn = target_.clip;
	for (int i = 0; i < frames; ++i) {
		const float x = io[i];
		if (!std::isfinite(x)) {
			io[i] = 0.0f; // the one treatment every guard in this tree uses: a non-finite sample becomes silence
			continue;
		}
		const float level = std::fabs(x);
		// THE THREE FOLLOWERS. Fast and slow are symmetric one-poles on the rectified level; pump snaps open on
		// a rise (up = 1) and droops at its release step.
		env[0] = follow(env[0], level, steps_[0], steps_[0]);
		env[1] = follow(env[1], level, steps_[1], steps_[1]);
		env[2] = follow(env[2], level, 1.0f, steps_[2]);
		const Shaping shaping = shapingOf(amounts.amount.next(), amounts.attack.next(), amounts.pump.next(),
		                                amounts.sustain.next());
		// THE GAIN LAW: each follower's envelope raised to its exponent — unity at the neutral patch, because an
		// exponent of 0 gives exactly 1 for every envelope (`gainOf`'s claim) — then mixed toward dry. The mix is
		// read in the two-ended form Comp uses (`(1-m)*x + m*wet`), exact at both ends: at m == 0 it is 1*x + 0*finite = x,
		// at m == 1 it is 0*x + wet = wet. Every amount is CONSUMED here per sample — `.next()`, not `.value()` —
		// because a ramp only moves when read.
		const float mix = amounts.mix.next();
		const float g = gainOf(env[0], shaping.attackExponent) * gainOf(env[2], shaping.pumpExponent) *
		                gainOf(env[1], shaping.sustainExponent);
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
	// back as the right's input — that would run it through the followers twice, and the mono road would cease to
	// BE the stereo road's left channel, sample for sample (the house contract `test_fx_devices.cpp` checks). So
	// when the pointers are equal only the LEFT road runs: its render is what survives in the buffer, which is
	// exactly the contract. The right road has no second buffer to live in — a host that wants true stereo passes
	// two pointers — and its followers deliberately do not advance on a mono call: they keep their state for a
	// later stereo call, where they will run on real samples. One channel shaped is the honest statement of what a
	// mono call can be.
	if (left == right) {
		processChannel(left, frames, envL_, amountsL_);
		return;
	}
	processChannel(left, frames, envL_, amountsL_);
	processChannel(right, frames, envR_, amountsR_);
}

void Tshaper::processMono(float* mono, int frames) noexcept {
	// THE STEREO ROAD'S LEFT CHANNEL — the house contract (CLAUDE.md): a device's mono road is its stereo road's
	// left, so a voice's timbre cannot change when the character bank's stereo window opens or shuts. The aliasing
	// guard in `processStereo` keeps exactly that: one buffer as both channels leaves the LEFT channel's render.
	processStereo(mono, mono, frames);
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