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

#pragma once

#include "fx/dyn/meter_ramp.h"
#include "fx/tshaper/tshaper_types.h"

#include <array>
#include <cmath>

namespace feathers::fx::tshaper {

/// ONE TRANSIENT SHAPER: the bus's instance, or a voice's if a per-voice road is ever implemented. What the
/// device IS — the three amounts and their exponents — is `tshaper_types.h`, each piece a pure function; this
/// is the render around them, with its state per instance.
///
/// THE RENDER IS ONE SAMPLE AT A TIME, per channel: three one-pole followers (fast, slow, pump) advance per
/// sample and the gain law is applied per sample, so a host that cuts a block anywhere gets the same bits —
/// CLIP's and COMP's partition lesson, applied from the start. There is no block-level setup to grid: every
/// rate-derived constant is computed once in `prepare`, and nothing is allocated after it (CLAUDE.md's engine
/// rule).
class Tshaper {
public:
	/// NO ALLOCATION: the rate-derived follower steps, then `reset`.
	void prepare(double sampleRate) noexcept;

	/// AS IF JUST SWITCHED ON — every follower back to silence. The settings are NOT touched: a reset is not a
	/// bypass, and the host re-sends fields after it anyway (`AudioOps::reset`'s contract).
	void reset() noexcept;

	void setTarget(const Settings& settings) noexcept {
		target_ = settings;
		refreshSteps(); // THE TIMING KNOBS ARE LIVE: the steps follow the row, Comp's `refresh()` on `setFields`
	}
	[[nodiscard]] const Settings& target() const noexcept { return target_; }

	void processStereo(float* left, float* right, int frames) noexcept;
	/// THE STEREO ROAD'S LEFT CHANNEL — the house contract (CLAUDE.md): a device's mono road is its stereo
	/// road's left, so a voice's timbre cannot change when the character bank's stereo window opens or shuts.
	void processMono(float* mono, int frames) noexcept;

	//----------------------------------------------------------------------------------------------//
	// TEST SEAMS — a claim about a value cannot be inferred from a rendered buffer.                  //
	//----------------------------------------------------------------------------------------------//

	/// THE FOLLOWERS' LEVELS AFTER THE LAST BLOCK, per channel: fast, slow, pump — the levels the gain laws
	/// were last applied with. A test asserts the DETECTION against an independent restatement of the follower
	/// equation, not the output's shape.
	struct Levels {
		std::array<float, 3> left {};
		std::array<float, 3> right {};
	};
	[[nodiscard]] Levels levelsForTest() const noexcept;

private:
	/// **THE FOUR AMOUNTS THAT SCALE AUDIO MOVE OVER `dyn::kRampSeconds`, NOTHING STEPS** — Comp's rule
	/// (`comp_dsp.h`: "EVERY CONTROL THAT SCALES AUDIO MOVES OVER kRampSeconds"). The exponents are pure
	/// functions of these four numbers, so a row change that lands instantly is a zipper on the gain law: the
	/// sweeps in test_fx_devices.cpp ask for the device's JOURNEY between settings (reset's carried history,
	/// partition's travelling smoother, rate's moving window), and an instant target leaves none of them
	/// anything to see. The first `set` after a `prepare` or a `reset` SNAPS (`LinearRamp`'s own contract: a
	/// device switched on starts at its settings, not ramping up from zero); a mid-flight `set` continues from
	/// the value reached. Aimed at the start of each block, Comp's way — not in `setTarget`, so the first block
	/// after a reset snaps whether or not fields arrived in between.
	/// **THE RAMPS ARE PER CHANNEL, AND ALL FOUR ARE CONSUMED WITH `.next()` PER SAMPLE.** A ramp advances only
	/// when read; sharing one set between the two channel calls would let whichever road reads first run ahead by
	/// exactly one block per call — measured as partition dependence (the reference's single 256-call disagrees
	/// with eight 32-calls from sample 32, the second call boundary). Comp keeps its ramps clean in that sweep
	/// because its render is ONE loop over the sample index; a stereo device here must give each road its own
	/// copy so both roads see the same journey at the same samples.
	struct Amounts {
		dyn::LinearRamp amount, attack, pump, sustain, mix;
		void prepare(double sampleRate) noexcept {
			amount.prepare(sampleRate);
			attack.prepare(sampleRate);
			pump.prepare(sampleRate);
			sustain.prepare(sampleRate);
			mix.prepare(sampleRate);
		}
		void reset() noexcept {
			amount.reset();
			attack.reset();
			pump.reset();
			sustain.reset();
			mix.reset();
		}
	};

	void processChannel(float* io, int frames, std::array<float, 3>& env, Amounts& amounts) noexcept;

	/// THE FOLLOWERS' ONE-POLE STEPS FROM THE SETTINGS' TIMES — Comp's `refresh()`, recomputed whenever the row
	/// arrives (`setTarget`), not frozen at prepare: a timing knob is live. A time of 0 means instant, and its step
	/// is exactly 1 (the follower rides the level); `stepFor` never goes under one sample whatever it is given.
	void refreshSteps() noexcept;

	Settings target_ {};
	double sampleRate_ = 48000.0;
	/// THE FOLLOWERS' LEVELS, per channel: fast, slow, pump — `processChannel`'s state, one array per side.
	std::array<float, 3> envL_ {};
	std::array<float, 3> envR_ {};
	/// THE FOLLOWERS' ONE-POLE STEPS, as `1 - e^(-1/(t·sr))` — `dsp::compander::coefFor`'s form, computed once
	/// per rate: fast (the attack follower's rise AND fall), slow (the sustain follower's), pumpRelease (the
	/// pump follower's fall; its rise is instant, see processChannel).
	std::array<float, 3> steps_ {};
	Amounts amountsL_, amountsR_;
};

} // namespace feathers::fx::tshaper