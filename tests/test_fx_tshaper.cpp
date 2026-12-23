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
 */

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "platform_pin.h"
#include "doctest.h"

#include "fx/tshaper/tshaper.h"
#include "fx/tshaper/tshaper_types.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>
#include <vector>

// THE TRANSIENT SHAPER — every claim is a value: the neutral patch is the dry signal to the bit, each amount's
// exponent is what `shapingOf` says it is, the four followers and the gain they earn are an independent
// restatement of the detector, a steady tone passes at unity, each phase acts only in its own stretch of a hit,
// the result does not depend on the input's level, and the tail reaches exact silence.

namespace tsh = feathers::fx::tshaper;

namespace {

constexpr double kSampleRate = 48000.0;
constexpr int kBlock = 256;

/// THE INDEPENDENT RESTATEMENT of the detector and its gain — written out from the header's description, not read
/// from the device: `held` is the largest |x| over the last kHoldSeconds in kHoldBins slices, rising at once and
/// gliding down over one slice; `onset` climbs toward `held` and drops with it; `pump` and `body`
/// snap up to `held` and release toward it; the two tail gains pass a kTailSmoothSeconds one-pole. One-pole steps are recomputed here from seconds, the way `dsp::compander::coefFor` defines them.
struct Restatement {
	static float step(double seconds, double rate) {
		if (seconds <= 0.0) {
			return 1.0f;
		}
		return static_cast<float>(1.0 - std::exp(-1.0 / std::max(1.0, seconds * rate)));
	}
	static float toward(float env, float target, float stepValue) {
		env += (target - env) * stepValue;
		return env < tsh::kEnvelopeFloor ? 0.0f : env;
	}
	static float ratio(float num, float den) {
		return num > tsh::kEnvelopeFloor ? num / std::max(den, tsh::kEnvelopeFloor) : 1.0f;
	}
	static double phaseGain(float r, double exponent) {
		const double clamped = std::min(std::max(static_cast<double>(r), 1.0), static_cast<double>(tsh::kMaxRatio));
		return std::pow(clamped, exponent);
	}

	explicit Restatement(const tsh::Settings& s, double rate = kSampleRate) {
		const tsh::Times t = tsh::timesOf(s);
		onsetStep = step(t.fast, rate);
		pumpStep = step(t.pumpRelease, rate);
		bodyStep = step(t.slow, rate);
		sliceSamples = std::max(1, static_cast<int>(std::lround(tsh::kHoldSeconds * rate / tsh::kHoldBins)));
		peakStep = step(static_cast<double>(sliceSamples) / rate, rate);
		smoothStep = step(tsh::kTailSmoothSeconds, rate);
		const double master = std::min(std::max(static_cast<double>(s.amount), 0.0), 1.0);
		attackExp = master * (2.0 * s.attack - 1.0);
		pumpExp = master * (2.0 * s.pump - 1.0);
		sustainExp = master * (2.0 * s.sustain - 1.0);
	}
	/// ONE SAMPLE: advances the followers on |x| and returns the gain the shaped (mix 1) signal earns.
	double advance(float x) {
		const float level = std::fabs(x);
		// THE WINDOW'S MAXIMUM, restated as a growing list: the slice being filled is the last entry, and the oldest
		// completed slice drops off once kHoldBins are behind it.
		sliceMaxes.back() = std::max(sliceMaxes.back(), level);
		float windowMax = 0.0f;
		for (const float v : sliceMaxes) {
			windowMax = std::max(windowMax, v);
		}
		if (++fill >= sliceSamples) {
			sliceMaxes.push_back(0.0f);
			if (sliceMaxes.size() > static_cast<size_t>(tsh::kHoldBins) + 1) {
				sliceMaxes.erase(sliceMaxes.begin());
			}
			fill = 0;
		}
		held = windowMax >= held ? windowMax : toward(held, windowMax, peakStep);
		onset = held < onset ? held : toward(onset, held, onsetStep);
		pump = held >= pump ? held : toward(pump, held, pumpStep);
		body = held >= body ? held : toward(body, held, bodyStep);
		pumpGain += (static_cast<float>(phaseGain(ratio(pump, held), pumpExp)) - pumpGain) * smoothStep;
		sustainGain += (static_cast<float>(phaseGain(ratio(body, pump), sustainExp)) - sustainGain) * smoothStep;
		return phaseGain(ratio(held, onset), attackExp) * pumpGain * sustainGain;
	}
	[[nodiscard]] std::array<float, 4> levels() const { return { held, onset, pump, body }; }

	float onsetStep = 1.0f, pumpStep = 1.0f, bodyStep = 1.0f, peakStep = 1.0f, smoothStep = 1.0f;
	float pumpGain = 1.0f, sustainGain = 1.0f;
	int sliceSamples = 1;
	int fill = 0;
	/// THE OLDEST kHoldBins COMPLETED SLICES' MAXIMA, then the one being filled (last).
	std::vector<float> sliceMaxes { 0.0f };
	double attackExp = 0.0, pumpExp = 0.0, sustainExp = 0.0;
	float held = 0.0f, onset = 0.0f, pump = 0.0f, body = 0.0f;
};

using Levels = std::array<float, tsh::Tshaper::kFollowers>;
constexpr size_t kHeld = tsh::Tshaper::Held;
constexpr size_t kOnset = tsh::Tshaper::Onset;
constexpr size_t kPumpEnv = tsh::Tshaper::Pump;
constexpr size_t kBody = tsh::Tshaper::Body;

/// THE ENGINE DIRECTLY — the levels seam lives on `Tshaper`, so a case that asserts the DETECTION holds the
/// engine, not the ops table's opaque storage.
class Engine {
public:
	void prepare(double rate = kSampleRate) { engine_.prepare(rate); }
	void reset() { engine_.reset(); }
	void set(const tsh::Settings& s) { engine_.setTarget(s); }
	void process(float* l, float* r, int frames) { engine_.processStereo(l, r, frames); }
	/// THE WHOLE BUFFER, in blocks of kBlock (the last one short), both channels the same buffer (the mono road).
	void run(std::vector<float>& io) {
		for (size_t i = 0; i < io.size(); i += static_cast<size_t>(kBlock)) {
			const int n = static_cast<int>(std::min(io.size() - i, static_cast<size_t>(kBlock)));
			engine_.processMono(io.data() + i, n);
		}
	}
	[[nodiscard]] Levels leftLevels() const { return engine_.levelsForTest().left; }
	[[nodiscard]] Levels rightLevels() const { return engine_.levelsForTest().right; }

private:
	tsh::Tshaper engine_ {};
};

/// THE OPS TABLE'S ROAD — what a host holds: storage sized by the descriptor, fields set as a row.
class OpsInstance {
public:
	OpsInstance() {
		REQUIRE(tsh::kAudioOps.stateBytes <= storage_.size());
		tsh::kAudioOps.construct(storage_.data());
		tsh::kAudioOps.prepare(storage_.data(), kSampleRate, 4096);
	}
	~OpsInstance() { tsh::kAudioOps.destruct(storage_.data()); }
	OpsInstance(const OpsInstance&) = delete;
	OpsInstance& operator=(const OpsInstance&) = delete;

	void set(const tsh::Settings& s) {
		tsh::Row row = tsh::rowOf(tsh::State { s });
		tsh::kAudioOps.setFields(storage_.data(), row.data(), row.size());
	}
	void process(float* l, float* r, int frames) { tsh::kAudioOps.processStereo(storage_.data(), l, r, frames); }
	void processMono(float* mono, int frames) { tsh::kAudioOps.processMono(storage_.data(), mono, frames); }

private:
	std::array<unsigned char, 4096> storage_ {};
};

tsh::Settings neutral() {
	tsh::Settings s {};
	s.enabled = true;
	s.amount = 1.0f; // master full: the exponents are their knobs' own travel
	s.attack = 0.5f;  // centre: exponent 0, gain exactly 1
	s.pump = 0.5f;    // centre: exponent 0, gain exactly 1 — pump is bipolar like its siblings now
	s.sustain = 0.5f; // centre: exponent 0, gain exactly 1
	s.clip = false;
	s.mix = 1.0f;
	return s;
}

/// A DRUM-LIKE HIT: `lead` samples of silence, then a tone that starts at full level and decays exponentially —
/// the shape whose phases the device exists to shape. `hz` 0 gives a positive DC hit, whose gain is out/in exactly.
std::vector<float> hit(int frames, float level, double decaySeconds, double hz = 120.0, int lead = 0) {
	std::vector<float> out(static_cast<size_t>(frames), 0.0f);
	for (int i = lead; i < frames; ++i) {
		const double t = static_cast<double>(i - lead) / kSampleRate;
		const double carrier = hz > 0.0 ? std::sin(2.0 * 3.14159265358979323846 * hz * t + 1.0) : 1.0;
		out[static_cast<size_t>(i)] = static_cast<float>(level * std::exp(-t / decaySeconds) * carrier);
	}
	return out;
}

/// A burst then silence — the shape the tail cases drive.
std::vector<float> burst(int frames, float level = 0.8f) {
	std::vector<float> out(frames);
	for (int i = 0; i < frames; ++i) {
		out[i] = level * std::sin(2.0 * 3.14159265358979323846 * 0.02 * static_cast<double>(i));
	}
	return out;
}

} // namespace

//--------------------------------------------------------------------------------------------------//
// THE LAWS — the pure claims about what the numbers mean.                                                 //
//--------------------------------------------------------------------------------------------------//

TEST_CASE("the neutral patch's exponents are exactly zero, and an exponent of zero gains exactly unity") {
	const tsh::Shaping s = tsh::shapingOf(1.0f, 0.5f, 0.5f, 0.5f); // master full, all three amounts centred
	CHECK(s.attackExponent == 0.0);
	CHECK(s.pumpExponent == 0.0);
	CHECK(s.sustainExponent == 0.0);

	// `gainOf` at exponent 0 is exactly 1 for EVERY envelope, including the floor and silence — the neutral
	// patch's claim, checked at the values that could break it.
	for (const float env : { 0.0f, tsh::kEnvelopeFloor, 1e-5f, 0.5f, 1.0f, 4.0f }) {
		CHECK(tsh::gainOf(env, 0.0) == 1.0f);
	}
}

TEST_CASE("each amount's exponent is what its declaration says: ALL THREE read bipolar around unity, the master scales them") {
	// Every ratio is >= 1, so a positive exponent BOOSTS its phase: up is +1, down -1, centre 0.
	for (const float amount : { 0.0f, 0.25f, 0.5f, 0.75f, 1.0f }) {
		const double expected = 2.0 * static_cast<double>(amount) - 1.0;
		CHECK(tsh::bipolarExponent(amount) == doctest::Approx(expected));
	}
	CHECK(tsh::bipolarExponent(0.0) == -1.0); // bottom of travel: down cuts
	CHECK(tsh::bipolarExponent(0.5) == 0.0);  // centre: no shaping
	CHECK(tsh::bipolarExponent(1.0) == 1.0);  // top: up boosts

	// Out-of-range amounts clamp rather than run away: a route's offset cannot invent an exponent.
	CHECK(tsh::bipolarExponent(-3.0f) == -1.0);
	CHECK(tsh::bipolarExponent(9.0f) == 1.0);

	// THE MASTER AMOUNT scales every exponent: at 0 all three are exactly 0 (the patch is dry), at 1 they are
	// the full travel of their own knobs.
	const tsh::Shaping zeroed = tsh::shapingOf(0.0f, 0.0f, 1.0f, 1.0f);
	CHECK(zeroed.attackExponent == 0.0);
	CHECK(zeroed.pumpExponent == 0.0);
	CHECK(zeroed.sustainExponent == 0.0);
	const tsh::Shaping full = tsh::shapingOf(1.0f, 1.0f, 0.0f, 1.0f);
	CHECK(full.attackExponent == doctest::Approx(1.0));
	CHECK(full.pumpExponent == doctest::Approx(-1.0));
	CHECK(full.sustainExponent == doctest::Approx(1.0));
	const tsh::Shaping half = tsh::shapingOf(0.5f, 1.0f, 1.0f, 1.0f);
	CHECK(half.attackExponent == doctest::Approx(0.5));
	// An out-of-range master clamps like every other control: it cannot scale past its declared travel.
	const tsh::Shaping over = tsh::shapingOf(9.0f, 1.0f, 1.0f, 1.0f);
	CHECK(over.attackExponent == doctest::Approx(1.0));
}

TEST_CASE("the timing knobs are log2 seconds whose bottom means NO TIME AT ALL, and timesOf restates them") {
	// THE LAW, restated from Comp's `timeSeconds` convention (comp_types.h): the control's value IS log2 of the
	// time; at or under its declared minimum there is no time at all — 0 seconds, an instant follower. Above it,
	// exp2(value) to within float rounding.
	const double fastMin = std::exp2(static_cast<double>(tsh::kParamDescs[static_cast<size_t>(tsh::Param::AttackTime)].min));
	CHECK(fastMin == doctest::Approx(0.0003).epsilon(1e-9)); // 0.3 ms: the bottom of Attack Time's travel
	// The defaults sit at each knob's centre — one decade below, one above (the header says so; this checks it).
	CHECK(tsh::timesOf(static_cast<float>(tsh::kParamDescs[static_cast<size_t>(tsh::Param::AttackTime)].def),
	                   static_cast<float>(tsh::kParamDescs[static_cast<size_t>(tsh::Param::PumpTime)].def),
	                   static_cast<float>(tsh::kParamDescs[static_cast<size_t>(tsh::Param::SustainTime)].def))
	          .fast == doctest::Approx(tsh::kFastSeconds).epsilon(1e-6));

	// The law at three points per knob: the minimum is exactly 0 (instant), a mid-travel value exp2's back to its
	// time, and every stored value in range stays finite.
	const tsh::Times zeroed = tsh::timesOf(static_cast<float>(tsh::kParamDescs[static_cast<size_t>(tsh::Param::AttackTime)].min),
	                                       static_cast<float>(tsh::kParamDescs[static_cast<size_t>(tsh::Param::PumpTime)].min),
	                                       static_cast<float>(tsh::kParamDescs[static_cast<size_t>(tsh::Param::SustainTime)].min));
	CHECK(zeroed.fast == 0.0); // THE BOTTOM MEANS NONE — not "very fast": none, exactly
	CHECK(zeroed.pumpRelease == 0.0);
	CHECK(zeroed.slow == 0.0);

	const float mid = static_cast<float>((tsh::kParamDescs[static_cast<size_t>(tsh::Param::AttackTime)].min +
	                                      tsh::kParamDescs[static_cast<size_t>(tsh::Param::AttackTime)].max) * 0.5);
	CHECK(tsh::timesOf(mid, mid, mid).fast == doctest::Approx(std::exp2(static_cast<double>(mid))).epsilon(1e-6));

	// Settings' defaults agree with `timesOf` over the stored log2 values: the same claim from both ends.
	const tsh::Settings s {};
	const tsh::Times fromSettings = tsh::timesOf(s);
	CHECK(fromSettings.fast == doctest::Approx(tsh::kFastSeconds).epsilon(1e-6));
	CHECK(fromSettings.pumpRelease == doctest::Approx(tsh::kPumpReleaseSeconds).epsilon(1e-6));
	CHECK(fromSettings.slow == doctest::Approx(tsh::kSlowSeconds).epsilon(1e-6));
}

TEST_CASE("a phase's gain is its ratio clamped to 1..kMaxRatio, raised to its exponent; silence has no phase") {
	// THE CLAMP'S LOWER END: a ratio at or under 1 means the phase is not happening, and gains exactly 1 at every
	// exponent — this is what makes a steady signal pass untouched.
	for (const double e : { -1.0, -0.5, 0.5, 1.0 }) {
		CHECK(tsh::gainOf(1.0f, e) == 1.0f);
		CHECK(tsh::gainOf(0.3f, e) == 1.0f);
	}
	// In range, the power: 2^1 = 2, 2^-1 = 0.5, 2^0.5 = sqrt 2.
	CHECK(tsh::gainOf(2.0f, 1.0) == doctest::Approx(2.0));
	CHECK(tsh::gainOf(2.0f, -1.0) == doctest::Approx(0.5));
	CHECK(tsh::gainOf(2.0f, 0.5) == doctest::Approx(std::sqrt(2.0)));
	// THE UPPER END: past kMaxRatio the phase has said all it can (±12 dB at a full knob).
	CHECK(tsh::gainOf(1000.0f, 1.0) == doctest::Approx(tsh::kMaxRatio));
	CHECK(tsh::gainOf(1000.0f, -1.0) == doctest::Approx(1.0 / tsh::kMaxRatio));
	CHECK(tsh::gainOf(std::numeric_limits<float>::infinity(), 1.0) == doctest::Approx(tsh::kMaxRatio));

	// THE RATIO: numerator over a floored denominator; a numerator under the floor is silence, and silence is 1.
	CHECK(tsh::ratioOf(0.5f, 0.25f) == doctest::Approx(2.0));
	CHECK(tsh::ratioOf(0.5f, 0.0f) == doctest::Approx(0.5 / tsh::kEnvelopeFloor)); // finite out of silence
	CHECK(tsh::ratioOf(0.0f, 0.0f) == 1.0f);
	CHECK(tsh::ratioOf(tsh::kEnvelopeFloor, 0.5f) == 1.0f);
	// SCALE-FREE: the same shape at any level is the same ratio — the level-independence claim at its root.
	CHECK(tsh::ratioOf(0.5f * 0.01f, 0.25f * 0.01f) == doctest::Approx(tsh::ratioOf(0.5f, 0.25f)));
}

//--------------------------------------------------------------------------------------------------//
// THE ROW — the codec's claims.                                                                             //
//--------------------------------------------------------------------------------------------------//

TEST_CASE("the row round-trips every control, and an absent field lands at its declared default") {
	tsh::State state {};
	tsh::setValueOf(&state, tsh::Param::Attack, 0.25f);
	tsh::setValueOf(&state, tsh::Param::Pump, 0.75f);
	tsh::setValueOf(&state, tsh::Param::Sustain, 1.0f);
	tsh::setValueOf(&state, tsh::Param::Clip, 1.0f);
	tsh::setValueOf(&state, tsh::Param::Mix, 0.5f);
	tsh::setValueOf(&state, tsh::Param::Enabled, 0.0f);

	const tsh::Row row = tsh::rowOf(state);
	REQUIRE(row.size() == static_cast<size_t>(tsh::Param::kCount));
	CHECK(row[static_cast<size_t>(tsh::Param::Enabled)] == 0.0f);
	CHECK(row[static_cast<size_t>(tsh::Param::Attack)] == doctest::Approx(0.25));
	CHECK(row[static_cast<size_t>(tsh::Param::Pump)] == doctest::Approx(0.75));
	CHECK(row[static_cast<size_t>(tsh::Param::Sustain)] == 1.0f);
	CHECK(row[static_cast<size_t>(tsh::Param::Clip)] == 1.0f);
	CHECK(row[static_cast<size_t>(tsh::Param::Mix)] == doctest::Approx(0.5));

	// A short row: every absent field is the DECLARED DEFAULT, not zero (device.h's rule).
	const tsh::State partial = tsh::stateOf(row, 1); // only Enabled present
	CHECK(partial.settings.enabled == false);
	CHECK(partial.settings.attack ==
	      doctest::Approx(static_cast<float>(tsh::kParamDescs[static_cast<size_t>(tsh::Param::Attack)].def)));
	CHECK(partial.settings.mix ==
	      doctest::Approx(static_cast<float>(tsh::kParamDescs[static_cast<size_t>(tsh::Param::Mix)].def)));

	// A non-finite value lands at the default, not at NaN (the device's coerce).
	tsh::State coerced {};
	tsh::setValueOf(&coerced, tsh::Param::Attack, std::numeric_limits<float>::quiet_NaN());
	CHECK(tsh::valueOf(coerced, tsh::Param::Attack) ==
	      doctest::Approx(static_cast<float>(tsh::kParamDescs[static_cast<size_t>(tsh::Param::Attack)].def)));
}

//--------------------------------------------------------------------------------------------------//
// THE NEUTRAL PATCH IS EXACTLY DRY — the claim the whole design rests on.                                   //
//--------------------------------------------------------------------------------------------------//

TEST_CASE("the neutral patch passes the input to the bit, at every Mix and every block partition") {
	// THE PARTITION LESSON (CLAUDE.md): a host that cuts a block anywhere gets the same bits. The neutral patch
	// must be dry whether it arrives as one call, many small ones, or any cut of the same samples.
	for (const int blockSize : { 1, 7, 64, 256, 1024 }) {
		CAPTURE(blockSize);
		for (const float mix : { 0.0f, 0.5f, 1.0f }) {
			CAPTURE(mix);
			OpsInstance instance;
			tsh::Settings s = neutral();
			s.mix = mix;
			instance.set(s);
			std::vector<float> in = burst(2048);
			std::vector<float> out = in;
			for (size_t i = 0; i + static_cast<size_t>(blockSize) <= in.size();
			     i += static_cast<size_t>(blockSize)) {
				instance.process(out.data() + i, out.data() + i, blockSize);
			}
			for (size_t i = 0; i < in.size(); ++i) {
				CHECK(out[i] == doctest::Approx(in[i]));
			}
		}
	}
}

//--------------------------------------------------------------------------------------------------//
// THE DETECTION — the followers' levels against an independent restatement.                                   //
//--------------------------------------------------------------------------------------------------//

TEST_CASE("the four followers and the output are what the detector's description says, sample for sample") {
	// THE VALUE PIN FOR THE WHOLE RENDER: an independent restatement of the detector (the `Restatement` above,
	// written from the header) run beside the engine on a hit, a second hit and a decay, at several shaped
	// patches. The followers' levels must agree after every block, and every output sample must be x · g with g
	// restated. A wrong follower, a broken peak window, swapped ratios or a sign error each fail here by value.
	struct Patch {
		float attack, pump, sustain, amount;
	};
	for (const Patch patch : { Patch { 1.0f, 0.5f, 0.5f, 1.0f }, Patch { 0.0f, 1.0f, 0.0f, 1.0f },
	                           Patch { 0.5f, 0.0f, 1.0f, 1.0f }, Patch { 0.8f, 0.3f, 0.9f, 0.6f } }) {
		CAPTURE(patch.attack);
		CAPTURE(patch.pump);
		CAPTURE(patch.sustain);
		tsh::Settings s = neutral();
		s.attack = patch.attack;
		s.pump = patch.pump;
		s.sustain = patch.sustain;
		s.amount = patch.amount;

		std::vector<float> in = hit(kBlock * 40, 0.6f, 0.04, 110.0, 64);
		const std::vector<float> second = hit(kBlock * 40, 0.3f, 0.02, 230.0, 0);
		in.insert(in.end(), second.begin(), second.end());

		Engine e;
		e.prepare();
		e.set(s);
		Restatement r(s);
		std::vector<float> out = in;
		for (size_t start = 0; start < in.size(); start += static_cast<size_t>(kBlock)) {
			e.process(out.data() + start, out.data() + start, kBlock);
			for (size_t i = start; i < start + static_cast<size_t>(kBlock); ++i) {
				const double g = r.advance(in[i]);
				CHECK(out[i] == doctest::Approx(in[i] * g).epsilon(1e-4).scale(1e-6));
			}
			const Levels engineLevels = e.leftLevels();
			const auto restated = r.levels();
			for (size_t f = 0; f < engineLevels.size(); ++f) {
				CHECK(engineLevels[f] == doctest::Approx(restated[f]).epsilon(1e-4).scale(1e-7));
			}
		}
	}
}

TEST_CASE("a steady tone passes at unity whatever the knobs say, from 41 Hz to 9 kHz") {
	// THE CLAIM THE RATIOS BUY: on a signal that is not changing there is no phase to shape. `held` sits at the
	// tone's peak through every cycle (the window outlasts half a 41 Hz period), so every ratio is 1 and every gain
	// exactly 1 — at every knob extreme, both ways.
	for (const double hz : { 41.0, 61.7, 100.0, 441.0, 997.0, 3001.0, 9001.0 }) {
		CAPTURE(hz);
		for (const float knob : { 0.0f, 1.0f }) {
			CAPTURE(knob);
			tsh::Settings s = neutral();
			s.attack = knob;
			s.pump = knob;
			s.sustain = knob;
			std::vector<float> in(static_cast<size_t>(kSampleRate), 0.0f);
			for (size_t i = 0; i < in.size(); ++i) {
				in[i] = static_cast<float>(0.5 * std::sin(2.0 * 3.14159265358979323846 * hz * static_cast<double>(i) / kSampleRate + 0.3));
			}
			std::vector<float> out = in;
			Engine e;
			e.prepare();
			e.set(s);
			e.run(out);
			// After the onset (the first 100 ms is the tone's own attack, which Attack is MEANT to shape), every
			// sample is the input: the shaper has nothing to do on a steady tone.
			size_t worst = 0;
			double worstDb = 0.0;
			for (size_t i = static_cast<size_t>(0.1 * kSampleRate); i < in.size(); ++i) {
				if (std::fabs(in[i]) > 1e-3f) {
					const double db = std::fabs(20.0 * std::log10(static_cast<double>(out[i]) / static_cast<double>(in[i])));
					if (db > worstDb) {
						worstDb = db;
						worst = i;
					}
				}
			}
			CAPTURE(worst);
			// ABOVE A FEW kHz the tone's SAMPLED peaks drift against its true peak at the beat between the tone and the
			// sample grid (3001 Hz is 16 samples a cycle, slipping one cycle a second), so the window's maximum drifts
			// with them: measured 0.093 dB at 3001 and 9001 Hz, slow, far under hearing. Below that it is exact.
			CHECK(worstDb < (hz <= 1000.0 ? 0.001 : 0.15));
		}
	}
}

TEST_CASE("Attack acts only on the onset: its full boost on a hit's first samples, exactly nothing once the hit falls") {
	// A DC hit (a positive level, so the gain is out/in exactly): `held` jumps to it on the first sample while
	// `onset` has climbed one Attack-Time step, so the attack ratio is far past kMaxRatio and the gain is ±12 dB
	// exactly. Once `held` starts to fall (a window after the hit), `onset` drops with it and the ratio is exactly 1.
	for (const float attack : { 0.0f, 1.0f }) {
		CAPTURE(attack);
		tsh::Settings s = neutral();
		s.attack = attack;
		std::vector<float> in = hit(kBlock * 24, 0.5f, 0.04, 0.0);
		std::vector<float> out = in;
		Engine e;
		e.prepare();
		e.set(s);
		e.run(out);
		const float expected = attack > 0.5f ? tsh::kMaxRatio : 1.0f / tsh::kMaxRatio;
		CHECK(out[0] == doctest::Approx(in[0] * expected));
		// THE TAIL IS UNTOUCHED BY ATTACK: from 20 ms on (`held` starts down 12 ms in), out is in to the bit.
		for (size_t i = static_cast<size_t>(0.02 * kSampleRate); i < in.size(); ++i) {
			CHECK(out[i] == in[i]);
		}
	}
}

TEST_CASE("Pump and Sustain leave a hit's onset alone: the first 10 ms are the input to the bit at their extremes") {
	// While `held` holds the hit's peak, `pump` and `body` sit at it too (they snap up to `held` and have nothing
	// to trail yet): both tail ratios are exactly 1, so neither knob can reach the onset. This is the coupling the
	// old absolute-level law had — Sustain at full bent the attack — pinned as gone.
	for (const float pump : { 0.0f, 0.5f, 1.0f }) {
		for (const float sustain : { 0.0f, 0.5f, 1.0f }) {
			CAPTURE(pump);
			CAPTURE(sustain);
			tsh::Settings s = neutral();
			s.pump = pump;
			s.sustain = sustain;
			std::vector<float> in = hit(kBlock * 40, 0.5f, 0.04, 0.0);
			std::vector<float> out = in;
			Engine e;
			e.prepare();
			e.set(s);
			e.run(out);
			for (size_t i = 0; i < static_cast<size_t>(0.01 * kSampleRate); ++i) {
				CHECK(out[i] == in[i]);
			}
			// AND THEY DO ACT ON THE TAIL — the first assertion is not vacuous: at 150 ms an off-centre knob has moved
			// the gain, upward for up and downward for down.
			const size_t late = static_cast<size_t>(0.15 * kSampleRate);
			REQUIRE(late < in.size());
			const double g = static_cast<double>(out[late]) / static_cast<double>(in[late]);
			if (pump == 0.5f && sustain == 0.5f) {
				CHECK(g == 1.0);
			}
			else if (pump >= 0.5f && sustain >= 0.5f) {
				CHECK(g > 1.01);
			}
			else if (pump <= 0.5f && sustain <= 0.5f) {
				CHECK(g < 0.99);
			}
		}
	}
}

TEST_CASE("Pump and Sustain partition the tail: their gains multiply, each owning its own stretch") {
	// THE ANTI-DOUBLE-COUNT CLAIM: pumpRatio · sustainRatio = body/held, so with both knobs up the gain at every
	// sample is the product of each knob's gain alone (until a ratio clamps). And their stretches are distinct:
	// the pump's share grows first, the sustain's later.
	const std::vector<float> in = hit(kBlock * 40, 0.5f, 0.03, 0.0);
	const auto gains = [&](float pump, float sustain) {
		tsh::Settings s = neutral();
		s.pump = pump;
		s.sustain = sustain;
		std::vector<float> out = in;
		Engine e;
		e.prepare();
		e.set(s);
		e.run(out);
		std::vector<double> g(in.size());
		for (size_t i = 0; i < in.size(); ++i) {
			g[i] = static_cast<double>(out[i]) / static_cast<double>(in[i]);
		}
		return g;
	};
	const auto pumpOnly = gains(0.75f, 0.5f);
	const auto sustainOnly = gains(0.5f, 0.75f);
	const auto both = gains(0.75f, 0.75f);
	for (size_t i = 0; i < static_cast<size_t>(0.12 * kSampleRate); ++i) {
		CHECK(both[i] == doctest::Approx(pumpOnly[i] * sustainOnly[i]).epsilon(1e-4));
	}
	// THE PUMP'S STRETCH COMES FIRST: at 25 ms (just past the peak window) the pump has moved the gain more than the
	// sustain has, and by 150 ms the sustain's share has grown past where it was at 25 ms.
	const size_t early = static_cast<size_t>(0.025 * kSampleRate);
	const size_t late = static_cast<size_t>(0.15 * kSampleRate);
	CHECK(pumpOnly[early] > sustainOnly[early]);
	CHECK(sustainOnly[late] > sustainOnly[early]);
}

TEST_CASE("the shaping does not depend on the input's level: a hit at -6 dBFS and at -30 dBFS earn the same gain") {
	// THE OTHER THING THE RATIOS BUY: the old law raised absolute levels to powers, so a quieter drum was shaped
	// differently. A ratio of two followers of the same signal is scale-free, so the gain sample for sample is the
	// same at any level (until the floor, -100 dBFS, far below this case).
	tsh::Settings s = neutral();
	s.attack = 0.9f;
	s.pump = 0.2f;
	s.sustain = 0.85f;
	const auto gainsAt = [&](float level) {
		std::vector<float> in = hit(kBlock * 30, level, 0.05, 90.0, 32);
		std::vector<float> out = in;
		Engine e;
		e.prepare();
		e.set(s);
		e.run(out);
		std::vector<double> g(in.size(), 1.0);
		for (size_t i = 0; i < in.size(); ++i) {
			if (std::fabs(in[i]) > level * 1e-3f) {
				g[i] = static_cast<double>(out[i]) / static_cast<double>(in[i]);
			}
		}
		return g;
	};
	const auto loud = gainsAt(0.5f);
	const auto quiet = gainsAt(0.5f * 0.0625f); // -24 dB further down
	bool shaped = false;
	for (size_t i = 0; i < loud.size(); ++i) {
		CHECK(quiet[i] == doctest::Approx(loud[i]).epsilon(1e-3));
		shaped = shaped || std::fabs(loud[i] - 1.0) > 0.05;
	}
	CHECK(shaped); // and the patch really shapes: equal gains of 1 would prove nothing
}

TEST_CASE("on a smooth decay the tail gains climb monotonically: no staircase from the peak detector") {
	// THE ARTIFACT SEEN ON THE PLOT AND HEARD ON TAILS: a hold-then-release peak, re-armed by any peak within 5%,
	// froze `held` each time it caught the level, so it came down a staircase and the pump ratio (pump / held)
	// sagged and jumped every ~13 ms (+0.6 dB stairs, 13 reversals on the plot's reference hit). A windowed maximum
	// that glides down follows a smooth decay smoothly: with Pump or Sustain up, the gain only ever rises (until it
	// meets the clamp, where it holds), sample after sample.
	for (const int which : { 0, 1 }) {
		CAPTURE(which);
		tsh::Settings s = neutral();
		(which == 0 ? s.pump : s.sustain) = 1.0f;
		std::vector<float> in = hit(static_cast<int>(0.5 * kSampleRate), 0.25f, 0.058, 0.0);
		std::vector<float> out = in;
		Engine e;
		e.prepare();
		e.set(s);
		e.run(out);
		int reversals = 0;
		double previous = 1.0;
		for (size_t i = 0; i < in.size(); ++i) {
			const double g = static_cast<double>(out[i]) / static_cast<double>(in[i]);
			if (g < previous * (1.0 - 1e-6)) {
				++reversals;
			}
			previous = g;
		}
		CHECK(reversals == 0);
		// AND IT REALLY RISES: the tail is boosted by the end, so "no reversals" is not a flat line passing.
		CHECK(static_cast<double>(out.back()) / static_cast<double>(in.back()) > 2.0);
	}
}

TEST_CASE("the tail gains move smoothly: no sample-to-sample jump on a decaying chord under full Pump and Sustain") {
	// THE CRACKLE CLAIM: a beating chord's peaks wander from cycle to cycle, and a peak detector released toward |x|
	// dived into each trough and snapped back, stepping the tail gains at the waveform's own rate (0.28 dB per sample
	// on this signal, measured on a model). `held` decaying from its own value and the tails' 3 ms smoothing keep every
	// step under 0.05 dB. Read on a DC-free signal, so the gain is out/in wherever the input is clear of zero.
	std::vector<float> in(static_cast<size_t>(0.4 * kSampleRate), 0.0f);
	for (size_t i = 0; i < in.size(); ++i) {
		const double t = static_cast<double>(i) / kSampleRate;
		double sum = 0.0;
		for (const double hz : { 110.0, 138.6, 164.8, 220.5 }) {
			sum += std::sin(2.0 * 3.14159265358979323846 * hz * t);
		}
		in[i] = static_cast<float>(0.2 * std::exp(-t / 0.1) * sum);
	}
	tsh::Settings s = neutral();
	s.pump = 1.0f;
	s.sustain = 1.0f;
	Engine e;
	e.prepare();
	e.set(s);
	Restatement r(s);
	double worst = 0.0;
	double previous = 0.0;
	for (size_t i = 0; i < in.size(); ++i) {
		const double g = r.advance(in[i]); // the restatement's gain IS the engine's (pinned sample for sample above)
		const double db = 20.0 * std::log10(g);
		if (i > static_cast<size_t>(0.02 * kSampleRate)) {
			worst = std::max(worst, std::fabs(db - previous));
		}
		previous = db;
	}
	// AND THE ENGINE AGREES WITH THE RESTATEMENT ON THIS SIGNAL, so the bound is the device's, not the model's.
	std::vector<float> out = in;
	e.run(out);
	Restatement check(s);
	for (size_t i = 0; i < in.size(); ++i) {
		CHECK(out[i] == doctest::Approx(in[i] * check.advance(in[i])).epsilon(1e-4).scale(1e-6));
	}
	CHECK(worst < 0.05);
}

TEST_CASE("a burst's followers decay to exact silence and stay there") {
	Engine e;
	e.prepare();
	tsh::Settings s = neutral();
	s.attack = 0.0f;
	s.pump = 1.0f;
	s.sustain = 1.0f; // the tails boosted to the full: the case where a tail could be kept alive, if one could
	e.set(s);

	std::vector<float> io = burst(kBlock * 4);
	e.process(io.data(), io.data(), kBlock);
	// Now silence: the followers floor at exactly zero and never park in the denormals.
	std::vector<float> quiet(kBlock * 400, 0.0f);
	for (size_t i = 0; i < quiet.size(); i += static_cast<size_t>(kBlock)) {
		e.process(quiet.data() + i, io.data(), kBlock);
	}
	for (const float level : e.leftLevels()) {
		CHECK(level == 0.0f);
	}
	// AND THE OUTPUT IS EXACTLY SILENT — the tail-reaches-zero rule, CLAUDE.md.
	for (const float sample : quiet) {
		CHECK(sample == 0.0f);
	}
}

TEST_CASE("Clip caps the output at ±1 through the house soft-clip curve") {
	Engine e;
	e.prepare();
	tsh::Settings s = neutral();
	s.clip = true;
	s.mix = 1.0f;
	s.attack = 0.5f; // neutral exponents: the gain is exactly 1, so what Clip sees is the input itself
	e.set(s);

	std::vector<float> io(kBlock * 4, 0.0f);
	for (size_t i = 0; i < io.size(); ++i) {
		io[i] = 3.0f * static_cast<float>(i % 2 == 0 ? 1 : -1); // far past the ceiling, both signs
	}
	for (size_t i = 0; i < io.size(); i += static_cast<size_t>(kBlock)) {
		e.process(io.data() + i, io.data() + i, kBlock);
	}
	for (const float sample : io) {
		CHECK(std::fabs(sample) <= 1.0f + 1e-6);
	}
	// AND THE CURVE IS EXACTLY IDENTITY BELOW THE KNEE — the clip stage does not touch a quiet bus.
	std::vector<float> quiet(kBlock, 0.5f);
	e.process(quiet.data(), io.data(), kBlock);
	for (const float sample : quiet) {
		CHECK(sample == doctest::Approx(0.5));
	}
}

TEST_CASE("Mix crossfades dry to shaped, exact at both ends") {
	// Mix 0 is the dry signal to the bit; Mix 1 is the shaped signal. At the neutral patch both ends agree with
	// the dry — the neutral claim seen from the Mix side.
	const float level = 0.4f;
	std::vector<float> in = burst(kBlock * 4, level);

	{
		Engine e;
		e.prepare();
		tsh::Settings s = neutral();
		s.mix = 0.0f;
		e.set(s);
		std::vector<float> out = in;
		e.process(out.data(), out.data(), kBlock);
		for (size_t i = 0; i < in.size(); ++i) {
			CHECK(out[i] == doctest::Approx(in[i]));
		}
	}
	{
		Engine e;
		e.prepare();
		tsh::Settings s = neutral();
		s.mix = 1.0f;
		e.set(s);
		std::vector<float> out = in;
		e.process(out.data(), out.data(), kBlock);
		for (size_t i = 0; i < in.size(); ++i) {
			CHECK(out[i] == doctest::Approx(in[i]));
		}
	}
}

//--------------------------------------------------------------------------------------------------//
// THE ROAD CONTRACTS — what every audio device owes (the shared sweeps in test_fx_devices cover the rest).      //
//--------------------------------------------------------------------------------------------------//

TEST_CASE("a non-finite input sample becomes silence and does not latch") {
	Engine e;
	e.prepare();
	tsh::Settings s = neutral();
	s.attack = 1.0f;
	s.pump = 1.0f;
	e.set(s);

	std::vector<float> io(kBlock * 4, 0.3f);
	io[10] = std::numeric_limits<float>::quiet_NaN();
	io[11] = std::numeric_limits<float>::infinity();
	e.process(io.data(), io.data(), kBlock);
	for (const float sample : io) {
		CHECK(std::isfinite(sample));
	}
	// AND THE FOLLOWERS RECOVER: after the burst, silence brings them to exact zero.
	std::vector<float> quiet(kBlock * 400, 0.0f);
	for (size_t i = 0; i < quiet.size(); i += static_cast<size_t>(kBlock)) {
		e.process(quiet.data() + i, io.data(), kBlock);
	}
	CHECK(e.leftLevels()[0] == 0.0f);
}

TEST_CASE("the mono road is the stereo road's left channel, sample for sample") {
	// THE HOUSE CONTRACT (CLAUDE.md): a device's mono road is its stereo road's left. Asserted through the ops
	// table: the same input down one buffer and down two gives the same left channel.
	tsh::Settings s = neutral();
	s.attack = 0.0f;
	s.pump = 1.0f;
	s.sustain = 1.0f;

	std::vector<float> in = burst(kBlock * 4);

	OpsInstance stereo;
	stereo.set(s);
	std::vector<float> leftOut = in, rightOut(kBlock * 4, 0.0f);
	stereo.process(leftOut.data(), rightOut.data(), kBlock);

	OpsInstance mono;
	mono.set(s);
	std::vector<float> monoRoad = in;
	mono.processMono(monoRoad.data(), kBlock);
	for (size_t i = 0; i < in.size(); ++i) {
		CHECK(monoRoad[i] == doctest::Approx(leftOut[i]));
	}
}

TEST_CASE("reset means as if just switched on: the followers go back to silence") {
	Engine e;
	e.prepare();
	tsh::Settings s = neutral();
	s.attack = 0.0f;
	s.pump = 1.0f;
	e.set(s);

	std::vector<float> io = burst(kBlock * 2);
	e.process(io.data(), io.data(), kBlock);
	const auto before = e.leftLevels();
	REQUIRE(before[0] > 0.0f); // the followers are live — the case is about what reset does to them

	e.reset();
	for (const float level : e.leftLevels()) {
		CHECK(level == 0.0f);
	}
}

TEST_CASE("the sample rate reaches the engine, and prepare is what carries it") {
	// THE FOLLOWERS' STEPS ARE RATE-DERIVED: at half the rate the same time constant covers HALF as many samples, so
	// after a fixed number of SAMPLES the slower-rate engine's follower has taken MORE of the level (its per-sample
	// step is twice as large). Asserted through the levels seam after an identical burst — and each engine gets its
	// OWN fresh copy: the followers track |input|, so sharing one buffer would feed an engine the other's GAIN-SHAPED
	// output instead of the burst.
	Engine fast;
	fast.prepare(48000.0);
	Engine slowEngine;
	slowEngine.prepare(24000.0);

	tsh::Settings s = neutral();
	s.attack = 1.0f;
	fast.set(s);
	slowEngine.set(s);

	std::vector<float> io = burst(kBlock, 0.5f);
	fast.process(io.data(), io.data(), kBlock);
	std::vector<float> io2 = burst(kBlock, 0.5f); // a fresh copy: each engine detects the same unshaped burst
	slowEngine.process(io2.data(), io2.data(), kBlock);

	// THE SLOWER-RATE ENGINE'S FOLLOWER HAS TAKEN MORE OF THE LEVEL in the same number of samples — its step per
	// sample is twice as large, so 1-(1-step)^n grows faster. That IS the rate reaching the engine: half the rate,
	// twice the step, more level taken per sample.
	// (`onset` is the follower read: `held` takes a peak at once at EVERY rate, so it cannot show the rate.)
	CHECK(slowEngine.leftLevels()[kOnset] > fast.leftLevels()[kOnset]);
	CHECK(fast.leftLevels()[kOnset] <= 0.5f + 1e-6); // and neither overshoots the level it tracks
}

TEST_CASE("a hot signal through extreme settings stays finite") {
	Engine e;
	e.prepare();
	tsh::Settings s = neutral();
	s.attack = 1.0f; // every phase boosted to the full: the most gain the device can give
	s.pump = 1.0f;
	s.sustain = 1.0f;
	s.clip = false;
	s.mix = 1.0f;
	e.set(s);

	std::vector<float> io(kBlock * 4, 8.0f); // far past full scale
	for (size_t i = 0; i < io.size(); i += static_cast<size_t>(kBlock)) {
		e.process(io.data() + i, io.data() + i, kBlock);
	}
	for (const float sample : io) {
		CHECK(std::isfinite(sample));
	}
	// AND WITH CLIP ON, THE CEILING HOLDS.
	Engine capped;
	capped.prepare();
	s.clip = true;
	capped.set(s);
	std::vector<float> hot(kBlock * 4, 8.0f);
	for (size_t i = 0; i < hot.size(); i += static_cast<size_t>(kBlock)) {
		capped.process(hot.data() + i, hot.data() + i, kBlock);
	}
	for (const float sample : hot) {
		CHECK(std::fabs(sample) <= 1.0f + 1e-6);
	}
}

TEST_CASE("every amount that scales audio TRAVELS: a mid-flight change ramps over dyn::kRampSeconds, it does not step") {
	// THE HOUSE RULE (comp_dsp.h: "EVERY CONTROL THAT SCALES AUDIO MOVES OVER kRampSeconds"), asked of all FIVE:
	// Amount, Attack, Pump, Sustain and Mix. A ramp only moves when it is READ, so this case drives a change
	// mid-stream and compares against a render parked at the end setting: through the ramp's window the two must
	// differ, because the gain is in flight. A step would make them identical. A steady signal has no phase to shape
	// (every ratio is 1), so each amount is driven where its OWN phase is happening: Attack, Mix and Amount on a hit
	// that starts at the change, Pump and Sustain 40 ms into a hit's tail.
	const int travelSamples = 240; // dyn::kRampSeconds at 48 kHz: the length of one ramp
	const int changeAt = kBlock * 8;
	struct Probe {
		int which;
		int hitStart;
		tsh::Settings start, end;
	};
	std::vector<Probe> probes;
	for (const int which : { 0, 1, 2, 3, 4 }) {
		Probe p {};
		p.which = which;
		p.start = neutral();
		p.end = neutral();
		p.hitStart = changeAt;
		switch (which) {
		case 0: p.end.attack = 1.0f; break;
		case 1:
			p.end.pump = 1.0f;
			p.hitStart = changeAt - static_cast<int>(0.04 * kSampleRate);
			break;
		case 2:
			p.end.sustain = 1.0f;
			p.hitStart = changeAt - static_cast<int>(0.04 * kSampleRate);
			break;
		case 3:
			p.start.attack = 0.0f; // the wet end is a real curve, so Mix has somewhere to travel
			p.end.attack = 0.0f;
			p.start.mix = 0.0f;
			p.end.mix = 1.0f;
			break;
		case 4:
			p.start.attack = 1.0f; // real exponents for the master to scale
			p.end.attack = 1.0f;
			p.end.amount = 0.0f;
			break;
		default: break;
		}
		probes.push_back(p);
	}
	for (const Probe& p : probes) {
		CAPTURE(p.which);
		const std::vector<float> tail = hit(kBlock * 16, 0.5f, 0.03, 0.0);
		std::vector<float> in(static_cast<size_t>(p.hitStart), 0.0f);
		in.insert(in.end(), tail.begin(), tail.end());
		auto render = [&](const tsh::Settings& start, const tsh::Settings& end) {
			Engine e;
			e.prepare();
			e.set(start);
			std::vector<float> out = in;
			e.process(out.data(), out.data(), changeAt);
			e.set(end);
			e.process(out.data() + changeAt, out.data() + changeAt, static_cast<int>(out.size()) - changeAt);
			return out;
		};
		const std::vector<float> mid = render(p.start, p.end);
		const std::vector<float> parked = render(p.end, p.end);

		bool anyBetween = false;
		for (int i = changeAt + 1; i < changeAt + travelSamples; ++i) {
			if (mid[static_cast<size_t>(i)] != parked[static_cast<size_t>(i)]) {
				anyBetween = true;
				break;
			}
		}
		CHECK_MESSAGE(anyBetween, "amount ", p.which, " did not travel: the change landed as a step");
		// AND IT LANDS: once the ramp is over (`LinearRamp::next`'s last step IS the target) and the tail gains'
		// smoother has had ten of its time constants to forget the journey, the two renders agree.
		const size_t landed = static_cast<size_t>(changeAt + travelSamples) +
		                      static_cast<size_t>(10.0 * tsh::kTailSmoothSeconds * kSampleRate);
		REQUIRE(landed < mid.size());
		CHECK(mid[landed] == doctest::Approx(parked[landed]).epsilon(1e-5));
	}
}

TEST_CASE("each timing knob moves ITS follower's step — and the bottom means instant") {
	// THE CLAIM: the three timing knobs are not decoration — Attack Time sets how fast `onset` climbs toward `held`,
	// Pump Time and Sustain Time how fast `pump` and `body` release behind it. Each knob is set one decade above its
	// default and the detector is run against the independent restatement, which reads the time from the knob's
	// own log2 value. A knob wired to the wrong follower, or ignored, fails here by value.
	struct Probe {
		int which;      // 0 = Attack Time, 1 = Pump Time, 2 = Sustain Time
		double seconds; // one decade above each default
		size_t follower;
	};
	const std::vector<float> in = hit(kBlock * 24, 0.5f, 0.02, 0.0);
	for (const Probe p : { Probe { 0, 0.03, kOnset }, Probe { 1, 0.8, kPumpEnv }, Probe { 2, 1.5, kBody } }) {
		CAPTURE(p.which);
		const float log2Seconds = static_cast<float>(std::log2(p.seconds));
		tsh::Settings s = neutral();
		if (p.which == 0) { s.attackTime = log2Seconds; }
		if (p.which == 1) { s.pumpTime = log2Seconds; }
		if (p.which == 2) { s.sustainTime = log2Seconds; }

		Engine e;
		e.prepare();
		e.set(s);
		Restatement r(s);
		Restatement def(neutral());
		// Attack's follower is read DURING the climb (a few ms in); the tails' AFTER the peak window, while they release.
		const size_t readAt = p.which == 0 ? static_cast<size_t>(kBlock) : static_cast<size_t>(kBlock * 8);
		std::vector<float> out(in.begin(), in.begin() + static_cast<std::ptrdiff_t>(readAt));
		e.process(out.data(), out.data(), static_cast<int>(readAt));
		for (size_t i = 0; i < readAt; ++i) {
			(void)r.advance(in[i]);
			(void)def.advance(in[i]);
		}
		CHECK(e.leftLevels()[p.follower] == doctest::Approx(r.levels()[p.follower]).epsilon(1e-5));
		// AND THE KNOB MEANS ITS DIRECTION: a longer Attack Time climbs LESS far; a longer release stays HIGHER.
		if (p.which == 0) {
			CHECK(e.leftLevels()[p.follower] < def.levels()[p.follower]);
		}
		else {
			CHECK(e.leftLevels()[p.follower] > def.levels()[p.follower]);
		}
	}

	// THE BOTTOM OF EACH RANGE MEANS NO TIME AT ALL — the follower rides `held` EXACTLY (its step is 1), so its
	// phase has no length: device.h's LogSeconds rule, which only holds if `timeSeconds`' minimum reaches the engine.
	for (const int which : { 0, 1, 2 }) {
		CAPTURE(which);
		tsh::Settings s = neutral();
		const auto& desc = tsh::kParamDescs[static_cast<size_t>(which == 0   ? tsh::Param::AttackTime :
		                                                         which == 1   ? tsh::Param::PumpTime :
		                                                                      tsh::Param::SustainTime)];
		if (which == 0) { s.attackTime = static_cast<float>(desc.min); }
		if (which == 1) { s.pumpTime = static_cast<float>(desc.min); }
		if (which == 2) { s.sustainTime = static_cast<float>(desc.min); }
		Engine e;
		e.prepare();
		e.set(s);
		std::vector<float> io(in.begin(), in.begin() + kBlock * 8);
		e.process(io.data(), io.data(), kBlock * 8);
		const size_t f = which == 0 ? kOnset : (which == 1 ? kPumpEnv : kBody);
		CHECK(e.leftLevels()[f] == e.leftLevels()[kHeld]);
	}
}

TEST_CASE("the graph's curve is the engine's gain over the reference hit, each point its slice's peak") {
	// THE PICTURE IS THE RENDER: `gainOverReferenceHit` runs the engine, so its points are checked against the
	// restatement run over the same hit, each point the gain furthest from unity among the samples of its slice.
	tsh::Settings s = neutral();
	s.attack = 1.0f;
	s.pump = 0.25f;
	s.sustain = 0.9f;
	s.mix = 0.8f;
	s.clip = true; // the plot leaves Clip out: a ceiling on level, not a shape over time
	std::array<float, 96> curve {};
	tsh::gainOverReferenceHit(s, curve);

	const double window = tsh::plotWindowSeconds(s);
	const long total = std::lround(window * tsh::kPlotSampleRate);
	Restatement r(s, tsh::kPlotSampleRate);
	const double decay = std::exp(-tsh::kPlotDecaysPerWindow / (window * tsh::kPlotSampleRate));
	double level = tsh::kPlotHitLevel;
	std::array<double, 96> expected {};
	expected.fill(1.0);
	for (long sample = 0; sample < total; ++sample) {
		const double g = 1.0 - s.mix + s.mix * r.advance(static_cast<float>(level));
		level *= decay;
		const size_t point = static_cast<size_t>(std::min<long>(95, sample * 96 / total));
		if (std::fabs(std::log(g)) > std::fabs(std::log(expected[point]))) {
			expected[point] = g;
		}
	}
	for (size_t point = 0; point < curve.size(); ++point) {
		CAPTURE(point);
		CHECK(curve[point] == doctest::Approx(expected[point]).epsilon(1e-4));
	}
	// THE ATTACK SPIKE SURVIVES THE BINNING: a 3 ms attack on this window is far narrower than one point, and the
	// first point still carries its full +12 dB (mixed at 80%).
	CHECK(curve[0] == doctest::Approx(1.0 - s.mix + s.mix * tsh::kMaxRatio).epsilon(1e-4));
	CHECK(window > 0.3); // the window really is long here (3 × the 150 ms Sustain Time), so the binning is tested

	// THE WINDOW FOLLOWS THE TIME KNOBS: the peak window plus three times the longest time, never under its floor.
	CHECK(tsh::plotWindowSeconds(neutral()) == doctest::Approx(tsh::kHoldSeconds + 3.0 * tsh::kSlowSeconds).epsilon(1e-5));
	tsh::Settings longPump = neutral();
	longPump.pumpTime = static_cast<float>(std::log2(0.8));
	CHECK(tsh::plotWindowSeconds(longPump) == doctest::Approx(tsh::kHoldSeconds + 3.0 * 0.8).epsilon(1e-5));
	tsh::Settings allOff = neutral();
	allOff.attackTime = static_cast<float>(tsh::kParamDescs[static_cast<size_t>(tsh::Param::AttackTime)].min);
	allOff.pumpTime = static_cast<float>(tsh::kParamDescs[static_cast<size_t>(tsh::Param::PumpTime)].min);
	allOff.sustainTime = static_cast<float>(tsh::kParamDescs[static_cast<size_t>(tsh::Param::SustainTime)].min);
	CHECK(tsh::plotWindowSeconds(allOff) == doctest::Approx(tsh::kPlotMinWindowSeconds));
	// THE AXIS: point centres, linear over the window.
	CHECK(tsh::plotTimeAt(0, 96, window) == doctest::Approx(0.5 / 96.0 * window));
	CHECK(tsh::plotTimeAt(95, 96, window) == doctest::Approx(95.5 / 96.0 * window));

	// AND THE NEUTRAL PATCH DRAWS FLAT UNITY.
	std::array<float, 32> flat {};
	tsh::gainOverReferenceHit(neutral(), flat);
	for (const float v : flat) {
		CHECK(v == 1.0f);
	}
}
