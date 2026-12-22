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
#include <cstddef>
#include <span>

namespace feathers::fx::tshaper {

/// ONE TRANSIENT SHAPER: the bus's instance, or a voice's if a per-voice road is ever implemented. What the
/// device IS — the ratios, the exponents and the gains they earn — is `tshaper_types.h`, each piece a pure function;
/// this is the render around them, with its state per instance.
///
/// THE RENDER IS ONE SAMPLE AT A TIME, per channel: four followers (held, onset, pump, body) advance per sample and
/// the gain law is applied per sample, so a host that cuts a block anywhere gets the same bits — CLIP's and COMP's
/// partition lesson, applied from the start. Every rate-derived constant is computed in `prepare` or `setTarget`,
/// and nothing is allocated after it (CLAUDE.md's engine rule).
/// THE GRAPH'S REFERENCE HIT — what the card draws the gain over. A hit out of silence that decays like a drum
/// (an exponential of kPlotHitDecaySeconds), a positive level so the gain is exactly out/in at every sample. The
/// time axis is LOGARITHMIC from kPlotStartSeconds to kPlotEndSeconds: the attack phase lives in the first few
/// milliseconds and the tails in the hundreds, and a linear axis long enough for the tails draws the attack four
/// pixels wide. A hit decaying faster than the pump and sustain releases is what gives those phases a tail to
/// shape — a slower one would show them doing nothing, which is what they do on it. THE WINDOW ENDS while the hit
/// is still far above kEnvelopeFloor (0.25·e^(-0.3/0.04) ≈ -77 dBFS): past the floor every ratio is 1 by
/// definition, and the curve would snap back to unity there for a reason that is the plot's, not the device's.
inline constexpr double kPlotHitDecaySeconds = 0.040;
inline constexpr float kPlotHitLevel = 0.25f;
inline constexpr double kPlotStartSeconds = 0.0002;
inline constexpr double kPlotEndSeconds = 0.3;
inline constexpr double kPlotSampleRate = 48000.0;

/// THE TIME OF PLOT POINT `i` OF `n`, in seconds after the hit's first sample — log-spaced over the axis.
[[nodiscard]] double plotTimeAt(size_t i, size_t n) noexcept;

/// THE GAIN THE DEVICE APPLIES AT EACH PLOT POINT OF THE REFERENCE HIT, written to `out` (one value per point,
/// `out.size()` points). It runs THE ENGINE ITSELF — a fresh `Tshaper` at kPlotSampleRate with these settings —
/// so the picture cannot drift from the render: there is no second copy of the law to keep in step. Clip is left
/// out (it is a ceiling on the output's level, not a shape over time, and the reference hit's level is arbitrary).
/// No allocation: the hit is rendered in blocks on the stack.
void gainOverReferenceHit(const Settings& settings, std::span<float> out) noexcept;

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

	/// THE FOLLOWERS' LEVELS AFTER THE LAST BLOCK, per channel, in `Follower` order — the levels the ratios were
	/// last taken of. A test asserts the DETECTION against an independent restatement of the follower equations,
	/// not the output's shape.
	enum Follower : size_t { Held, Onset, Pump, Body, kFollowers };
	struct Levels {
		std::array<float, kFollowers> left {};
		std::array<float, kFollowers> right {};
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

	/// ONE CHANNEL'S DETECTOR: the four followers, and how many samples `held` has left to hold its peak.
	struct Detector {
		std::array<float, kFollowers> env {};
		int holdLeft = 0;
	};

	void processChannel(float* io, int frames, Detector& det, Amounts& amounts) noexcept;

	/// THE FOLLOWERS' ONE-POLE STEPS FROM THE SETTINGS' TIMES — Comp's `refresh()`, recomputed whenever the row
	/// arrives (`setTarget`), not frozen at prepare: a timing knob is live. A time of 0 means instant, and its step
	/// is exactly 1 (the follower rides `held`); `stepFor` never goes under one sample whatever it is given. The
	/// hold length and the peak release are fixed, so they follow the rate alone.
	void refreshSteps() noexcept;

	Settings target_ {};
	double sampleRate_ = 48000.0;
	Detector detL_ {};
	Detector detR_ {};
	/// THE ONE-POLE STEPS, as `1 - e^(-1/(t·sr))` — `dsp::compander::coefFor`'s form: `held`'s release after its
	/// hold, `onset`'s rise (the Attack Time), `pump`'s release and `body`'s release.
	float peakStep_ = 1.0f;
	float onsetStep_ = 1.0f;
	float pumpStep_ = 1.0f;
	float bodyStep_ = 1.0f;
	int holdSamples_ = 0;
	Amounts amountsL_, amountsR_;
};

} // namespace feathers::fx::tshaper