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
/// THE GRAPH'S REFERENCE HIT — what the card draws the gain over: a hit out of silence that decays exponentially,
/// a positive level so the gain is exactly out/in at every sample.
///
/// **THE TIME AXIS IS LINEAR AND FITTED TO THE TIME KNOBS** (`plotWindowSeconds`): it runs from the hit's first
/// sample to the peak window (kHoldSeconds) plus kPlotWindowPerTime times the longest of the three times, so the stretch where the
/// shaping happens fills the width whatever the knobs say. THE HIT'S DECAY SCALES WITH THE WINDOW (an eighth of it):
/// faster than the pump and body releases, so they have a tail to shape, and still far above kEnvelopeFloor at
/// the window's end (0.25·e^-8 ≈ -82 dBFS) — past the floor every ratio is 1 by definition, and the curve would snap
/// back to unity for a reason that is the plot's, not the device's.
inline constexpr float kPlotHitLevel = 0.25f;
inline constexpr double kPlotWindowPerTime = 3.0;
inline constexpr double kPlotMinWindowSeconds = 0.030;
inline constexpr double kPlotDecaysPerWindow = 8.0;
/// THE PLOT'S RENDER RATE: half the usual, because the window can be seconds long and the render runs on the UI
/// thread whenever a knob moves. The shortest time any follower takes (0.3 ms) is still seven samples here.
inline constexpr double kPlotSampleRate = 24000.0;

/// THE TIME AXIS'S LENGTH FOR THESE SETTINGS, in seconds.
[[nodiscard]] double plotWindowSeconds(const Settings& settings) noexcept;

/// THE TIME AT THE CENTRE OF PLOT POINT `i` OF `n` over a window of `windowSeconds`.
[[nodiscard]] double plotTimeAt(size_t i, size_t n, double windowSeconds) noexcept;

/// THE GAIN THE DEVICE APPLIES OVER THE REFERENCE HIT, one value per plot point (`out.size()` points over
/// `plotWindowSeconds(settings)`). Each point is the gain FURTHEST FROM UNITY (in dB) among the samples of its slice
/// of the window, so a phase shorter than a point — a 3 ms attack on a second-long axis — still draws at its full
/// height. It runs THE ENGINE ITSELF, a fresh `Tshaper` with these settings, so the picture cannot drift from the
/// render. Clip is left out (a ceiling on level, not a shape over time; the reference hit's level is arbitrary).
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
		/// THE PEAK WINDOW: the maximum of each of the last kHoldBins completed slices, the slice being filled, and
		/// how many samples it holds so far.
		std::array<float, kHoldBins> slices {};
		size_t nextSlice = 0;
		float sliceMax = 0.0f;
		int sliceFill = 0;
		float pumpGain = 1.0f;    ///< Pump's gain after kTailSmoothSeconds of smoothing
		float sustainGain = 1.0f; ///< Sustain's, likewise
	};

	void processChannel(float* io, int frames, Detector& det, Amounts& amounts) noexcept;

	/// THE FOLLOWERS' ONE-POLE STEPS FROM THE SETTINGS' TIMES — Comp's `refresh()`, recomputed whenever the row
	/// arrives (`setTarget`), not frozen at prepare: a timing knob is live. A time of 0 means instant, and its step
	/// is exactly 1 (the follower rides `held`); `stepFor` never goes under one sample whatever it is given. The
	/// peak window is fixed, so its slice length and glide follow the rate alone.
	void refreshSteps() noexcept;

	Settings target_ {};
	double sampleRate_ = 48000.0;
	Detector detL_ {};
	Detector detR_ {};
	/// THE ONE-POLE STEPS, as `1 - e^(-1/(t·sr))` — `dsp::compander::coefFor`'s form: `held`'s glide down over one
	/// slice, `onset`'s rise (the Attack Time), `pump`'s release and `body`'s release.
	float peakStep_ = 1.0f;
	float onsetStep_ = 1.0f;
	float pumpStep_ = 1.0f;
	float bodyStep_ = 1.0f;
	float tailSmoothStep_ = 1.0f;
	int sliceSamples_ = 1;
	Amounts amountsL_, amountsR_;
};

} // namespace feathers::fx::tshaper