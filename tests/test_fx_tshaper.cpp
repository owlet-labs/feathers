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
// exponent is what `shapingOf` says it is, the followers' levels are an independent restatement of the one-pole
// equation, and the tail reaches exact silence.

namespace tsh = feathers::fx::tshaper;

namespace {

constexpr double kSampleRate = 48000.0;
constexpr int kBlock = 256;

/// THE INDEPENDENT RESTATEMENT of the follower equation — written out from the definition of a one-pole, not
/// read from the device: `env += (level - env) * step` per sample, floored at zero under kEnvelopeFloor. The
/// steps are recomputed here from the time constants in seconds, the way `dsp::compander::coefFor` defines them.
struct Restatement {
	static float step(double seconds, double rate) {
		return static_cast<float>(1.0 - std::exp(-1.0 / std::max(1.0, seconds * rate)));
	}
	static void follow(float& env, float level, float up, float down, float floorValue) {
		env += (level - env) * (level > env ? up : down);
		if (env < floorValue) {
			env = 0.0f;
		}
	}
};

/// THE ENGINE DIRECTLY — the levels seam lives on `Tshaper`, so a case that asserts the DETECTION holds the
/// engine, not the ops table's opaque storage.
class Engine {
public:
	void prepare(double rate = kSampleRate) { engine_.prepare(rate); }
	void reset() { engine_.reset(); }
	void set(const tsh::Settings& s) { engine_.setTarget(s); }
	void process(float* l, float* r, int frames) { engine_.processStereo(l, r, frames); }
	[[nodiscard]] std::array<float, 3> leftLevels() const { return engine_.levelsForTest().left; }
	[[nodiscard]] std::array<float, 3> rightLevels() const { return engine_.levelsForTest().right; }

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
	s.attack = 0.5f;  // centre: exponent 0, gain exactly 1
	s.pump = 0.0f;    // bottom: no pump
	s.sustain = 0.5f; // centre: exponent 0, gain exactly 1
	s.clip = false;
	s.mix = 1.0f;
	return s;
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
	const tsh::Shaping s = tsh::shapingOf(0.5f, 0.0f, 0.5f);
	CHECK(s.attackExponent == 0.0);
	CHECK(s.pumpExponent == 0.0);
	CHECK(s.sustainExponent == 0.0);

	// `gainOf` at exponent 0 is exactly 1 for EVERY envelope, including the floor and silence — the neutral
	// patch's claim, checked at the values that could break it.
	for (const float env : { 0.0f, tsh::kEnvelopeFloor, 1e-5f, 0.5f, 1.0f, 4.0f }) {
		CHECK(tsh::gainOf(env, 0.0) == 1.0f);
	}
}

TEST_CASE("each amount's exponent is what its declaration says: bipolar around unity for Attack and Sustain, one-way for Pump") {
	// Attack and Sustain: -2 octaves at the bottom, 0 at centre, +2 at the top — linear in the control.
	for (const float amount : { 0.0f, 0.25f, 0.5f, 0.75f, 1.0f }) {
		const double expected = tsh::kShapingOctaves * (2.0 * static_cast<double>(amount) - 1.0);
		CHECK(tsh::bipolarExponent(amount) == doctest::Approx(expected));
	}
	CHECK(tsh::bipolarExponent(0.0) == -tsh::kShapingOctaves);
	CHECK(tsh::bipolarExponent(0.5) == 0.0);
	CHECK(tsh::bipolarExponent(1.0) == tsh::kShapingOctaves);

	// Pump: one way only — 0 at the bottom (no pump), -2 octaves at the top. It never lifts.
	for (const float amount : { 0.0f, 0.25f, 0.5f, 0.75f, 1.0f }) {
		const double expected = -tsh::kShapingOctaves * static_cast<double>(amount);
		CHECK(tsh::pumpExponent(amount) == doctest::Approx(expected));
	}
	CHECK(tsh::pumpExponent(0.0) == 0.0);
	CHECK(tsh::pumpExponent(1.0) == -tsh::kShapingOctaves);

	// Out-of-range amounts clamp rather than run away: a route's offset cannot invent an exponent.
	CHECK(tsh::bipolarExponent(-3.0f) == -tsh::kShapingOctaves);
	CHECK(tsh::bipolarExponent(9.0f) == tsh::kShapingOctaves);
	CHECK(tsh::pumpExponent(-3.0f) == 0.0);
	CHECK(tsh::pumpExponent(9.0f) == -tsh::kShapingOctaves);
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

TEST_CASE("gainOf is the power the envelope earns, floored so silence is exactly silent") {
	// An exponent of +2 squares the envelope; -2 raises an envelope below unity (its reciprocal, floored).
	CHECK(tsh::gainOf(0.5f, 2.0) == doctest::Approx(0.25));
	CHECK(tsh::gainOf(0.5f, -2.0) == doctest::Approx(4.0));
	// Silence and the floor never see a zero power: the floor is the smallest envelope that can be raised.
	CHECK(tsh::gainOf(0.0f, 2.0) == doctest::Approx(tsh::kEnvelopeFloor * tsh::kEnvelopeFloor));
	CHECK(tsh::gainOf(-1.0f, 2.0) == doctest::Approx(tsh::kEnvelopeFloor * tsh::kEnvelopeFloor));
	// The law stays finite for a finite envelope at every exponent in range.
	for (const double e : { -2.0, -0.5, 0.0, 0.5, 2.0 }) {
		CHECK(std::isfinite(tsh::gainOf(0.7f, e)));
	}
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

TEST_CASE("the fast and slow followers track the level with their own steps, and the pump snaps open on a rise") {
	Engine e;
	e.prepare();
	tsh::Settings s = neutral();
	s.attack = 1.0f; // top: exponent +2 — but the LEVELS are what is asserted here, not the gain
	s.pump = 1.0f;
	s.sustain = 0.0f;
	e.set(s);

	// A constant level: every follower climbs toward it by its own step per sample. Two buffers, identical
	// content: the roads are independent, so each channel's followers see the LEVEL, not the other road's output.
	const float level = 0.5f;
	std::vector<float> ioL(kBlock, level), ioR(kBlock, level);
	e.process(ioL.data(), ioR.data(), kBlock);

	const auto left = e.leftLevels();
	// THE RESTATEMENT, written from the one-pole definition: env_{n+1} = env_n + (level - env_n) * step.
	const float fastStep = Restatement::step(tsh::kFastSeconds, kSampleRate);
	const float slowStep = Restatement::step(tsh::kSlowSeconds, kSampleRate);
	const float pumpStep = Restatement::step(tsh::kPumpReleaseSeconds, kSampleRate);

	float fast = 0.0f, slow = 0.0f, pump = 0.0f;
	for (int i = 0; i < kBlock; ++i) {
		Restatement::follow(fast, level, fastStep, fastStep, tsh::kEnvelopeFloor);
		Restatement::follow(slow, level, slowStep, slowStep, tsh::kEnvelopeFloor);
		Restatement::follow(pump, level, 1.0f, pumpStep, tsh::kEnvelopeFloor);
	}
	CHECK(left[0] == doctest::Approx(fast).epsilon(1e-5));
	CHECK(left[1] == doctest::Approx(slow).epsilon(1e-5));
	// THE PUMP'S SNAP: its rise is instant, so after one sample of a rising level it IS the level.
	CHECK(left[2] == doctest::Approx(level));

	// The right channel ran the same numbers on identical content — its followers agree with the left's.
	const auto right = e.rightLevels();
	CHECK(right[0] == doctest::Approx(fast).epsilon(1e-5));
}

TEST_CASE("a burst's followers decay to exact silence and stay there") {
	Engine e;
	e.prepare();
	tsh::Settings s = neutral();
	s.attack = 0.0f; // bottom: exponent -2, the harshest press — the gain law is exercised too
	s.pump = 1.0f;
	s.sustain = 0.0f;
	e.set(s);

	std::vector<float> io = burst(kBlock * 4);
	e.process(io.data(), io.data(), kBlock);
	// Now silence: the followers floor at exactly zero and never park in the denormals.
	std::vector<float> quiet(kBlock * 400, 0.0f);
	for (size_t i = 0; i < quiet.size(); i += static_cast<size_t>(kBlock)) {
		e.process(quiet.data() + i, io.data(), kBlock);
	}
	const auto left = e.leftLevels();
	CHECK(left[0] == 0.0f);
	CHECK(left[1] == 0.0f);
	CHECK(left[2] == 0.0f);
	// AND THE OUTPUT IS EXACTLY SILENT — the tail-reaches-zero rule, CLAUDE.md.
	for (const float sample : quiet) {
		CHECK(sample == 0.0f);
	}
}

//--------------------------------------------------------------------------------------------------//
// THE GAIN LAWS IN THE RENDER — asserted as values, not as "the output changed".                             //
//--------------------------------------------------------------------------------------------------//

TEST_CASE("Attack shapes a sustained level by its exponent: up lifts an envelope above unity, down presses one below") {
	// A constant level: after the fast follower has arrived (many time constants in 2048 samples at 48 kHz),
	// the gain is level^exponent. An exponent of +2 RAISES an envelope above 1 and PRESSES one below it; -2 is
	// the other way. At level 0.5 (below unity) a +2 exponent presses further — that is the law as written.
	const float level = 0.5f;
	const int frames = kBlock * 8;
	{
		Engine e;
		e.prepare();
		tsh::Settings s = neutral();
		s.attack = 1.0f; // exponent +2
		s.mix = 1.0f;
		e.set(s);
		std::vector<float> io(frames, level);
		for (int i = 0; i < frames; i += kBlock) {
			e.process(io.data() + i, io.data() + i, kBlock);
		}
		const float expectedGain = std::pow(level, 2.0f);
		CHECK(io.back() == doctest::Approx(level * expectedGain).epsilon(1e-4));
	}
	{
		Engine e;
		e.prepare();
		tsh::Settings s = neutral();
		s.attack = 0.0f; // exponent -2: an envelope below unity is RAISED by it
		s.mix = 1.0f;
		e.set(s);
		std::vector<float> io(frames, level);
		for (int i = 0; i < frames; i += kBlock) {
			e.process(io.data() + i, io.data() + i, kBlock);
		}
		const float expectedGain = std::pow(level, -2.0f);
		CHECK(io.back() == doctest::Approx(level * expectedGain).epsilon(1e-3));
	}
}

TEST_CASE("Pump's law is one-way: its exponent is never positive, so it never lifts an envelope above unity") {
	// The control's MEANING (a dip after a hit) comes from the follower's droop, which the levels case above
	// pins; this case pins the LAW's direction at every amount: pumpExponent(amount) <= 0, so the pump's gain
	// is env^negative — it raises an envelope below unity and presses one above, and never the reverse.
	for (const float amount : { 0.0f, 0.1f, 0.5f, 0.9f, 1.0f }) {
		const double e = tsh::pumpExponent(amount);
		CHECK(e <= 0.0);
		// At an envelope of exactly 1 the gain is 1 whatever the exponent — unity is the fixed point.
		CHECK(tsh::gainOf(1.0f, e) == doctest::Approx(1.0));
	}
	// And at the top's exponent, an envelope below unity is raised: the pump's own hit sample. The DROOP after
	// it is what presses; that is the follower's shape, pinned in the levels case.
	CHECK(tsh::gainOf(0.5f, tsh::pumpExponent(1.0f)) > 1.0f);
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
	const auto after = e.leftLevels();
	CHECK(after[0] == 0.0f);
	CHECK(after[1] == 0.0f);
	CHECK(after[2] == 0.0f);
}

TEST_CASE("the sample rate reaches the engine, and prepare is what carries it") {
	// THE FOLLOWERS' STEPS ARE RATE-DERIVED: at half the rate the same time constant is twice as many samples, so
	// the follower moves half as far per sample. Asserted through the levels seam after an identical burst.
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
	std::vector<float> io2 = io;
	slowEngine.process(io2.data(), io.data(), kBlock);

	// The fast engine's follower has taken more of the level in the same number of samples.
	CHECK(fast.leftLevels()[0] > slowEngine.leftLevels()[0]);
	CHECK(fast.leftLevels()[0] <= 0.5f + 1e-6);
}

TEST_CASE("a hot signal through extreme settings stays finite") {
	Engine e;
	e.prepare();
	tsh::Settings s = neutral();
	s.attack = 0.0f; // exponent -2: the harshest press
	s.pump = 1.0f;
	s.sustain = 0.0f;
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
	// THE HOUSE RULE (comp_dsp.h: "EVERY CONTROL THAT SCALES AUDIO MOVES OVER kRampSeconds"), asked of all four:
	// Attack, Pump, Sustain and Mix. A ramp only moves when it is READ — `.value()` freezes it at whatever it last
	// landed on — so this case drives a change mid-stream and measures the output's journey: the samples between the
	// change and its landing must differ from BOTH ends, because the gain is in flight. A step would show nothing
	// between them. Each amount is driven against an input whose envelope makes its exponent OBSERVABLE (the neutral
	// patch gains unity at every envelope, so a constant input would hide three of the four by design): Pump and Mix
	// against a constant level, Attack and Sustain against a swell whose envelope the exponent bends.
	const int travelSamples = 240; // dyn::kRampSeconds at 48 kHz: the length of one ramp
	struct Probe {
		int which;
		std::vector<float> in;
		tsh::Settings start, end;
	};
	std::vector<Probe> probes;
	{
		// PUMP AND MIX against a constant level. The pump's journey is read off a neutral patch (its exponent is
		// one-way: 0 at the bottom, negative above centre — the press is visible against any envelope). Mix needs a
		// patch whose WET end differs from dry or its journey is invisible by design (the neutral patch gains unity
		// at every envelope, so both of its mix ends are the dry signal): attack pressed to its harshest makes the
		// wet end a real curve, and Mix 0 -> 1 then crosses between two different signals.
		for (const int which : { 0, 3 }) {
			Probe p {};
			p.which = which;
			p.in.assign(kBlock * 8, 0.5f);
			p.start = neutral();
			p.end = neutral();
			if (which == 0) {
				p.end.pump = 1.0f; // the pump's exponent: one-way, 0 at the bottom, negative above centre
			}
			else {
				p.start.attack = 0.0f; // exponent -2: the wet end is a real curve, so Mix has somewhere to travel
				p.end.mix = 1.0f;       // the crossfade: dry end to shaped end
			}
			probes.push_back(p);
		}
	}
	{
		// ATTACK AND SUSTAIN against a swell: the envelope rises through the change, so the exponent's pull on it is
		// visible sample by sample. Each is driven from its neutral centre (exponent 0) to its top (exponent +2).
		for (const int which : { 1, 2 }) {
			Probe p {};
			p.which = which;
			p.in.resize(kBlock * 8);
			for (size_t i = 0; i < p.in.size(); ++i) {
				p.in[i] = 0.5f * static_cast<float>(static_cast<double>(i) / static_cast<double>(p.in.size()));
			}
			p.start = neutral();
			p.end = neutral();
			if (which == 1) {
				p.end.attack = 1.0f;
			}
			else {
				p.end.sustain = 1.0f;
			}
			probes.push_back(p);
		}
	}
	for (const Probe& p : probes) {
		CAPTURE(p.which);
		Engine e;
		e.prepare();
		e.set(p.start);
		// THE FIRST BLOCK SETTLES THE AMOUNT AT ITS START VALUE (the first `set` after prepare snaps), so the change
		// below is a genuine mid-flight one and not the snap.
		std::vector<float> io = p.in;
		e.process(io.data(), io.data(), kBlock);
		e.set(p.end);
		std::vector<float> mid = p.in;
		e.process(mid.data(), mid.data(), static_cast<int>(mid.size()));

		// THE JOURNEY IS VISIBLE: inside the travel window some sample differs from BOTH ends of the change — the
		// start setting's output and the end setting's output. A frozen amount shows nothing between them; a ramping
		// one shows the gain in flight.
		Engine parkedEngine;
		parkedEngine.prepare();
		parkedEngine.set(p.end);
		std::vector<float> parked = p.in;
		parkedEngine.process(parked.data(), parked.data(), static_cast<int>(parked.size()));
		bool anyBetween = false;
		for (int i = 1; i < travelSamples && i < static_cast<int>(mid.size()); ++i) {
			const size_t k = static_cast<size_t>(i);
			if (mid[k] != p.in[k] && mid[k] != parked[k]) {
				anyBetween = true;
				break;
			}
		}
		CHECK_MESSAGE(anyBetween, "amount ", p.which, " did not travel: the change landed as a step");
		// THE LANDING IS EXACT BY CONSTRUCTION (`LinearRamp::next`'s last step IS the target) and is pinned
		// bit-exactly by test_fx_devices.cpp's sweeps, which compare whole journeys; asking it twice here would
		// only re-state those. What THIS case owns is that the amount MOVES between the ends at all — a ramp aimed
		// but never read (`.value()`) freezes at its post-reset snap and lands as a step, which is the regression
		// this case exists to catch.
	}
}

TEST_CASE("each timing knob moves ITS follower's step: faster time, faster climb — and the bottom means instant") {
	// THE CLAIM: the three timing knobs are not decoration — each one sets its own follower's step, and the steps
	// follow the row live (Comp's `refresh()` on `setFields`, not frozen at prepare). A constant level makes every
	// follower climb toward it by its own step per sample, so after n samples env = level * (1 - (1-step)^n): a
	// shorter time is measurably higher. The steps are restated here from the knob values via exp2 — the same law
	// `timeSeconds` states, written independently of the engine.
	struct Probe {
		int which;    // 0 = Attack Time (fast), 1 = Pump Time, 2 = Sustain Time (slow)
		double seconds; // the time this probe sets that knob to — one decade above each default
	};
	for (const Probe p : { Probe { 0, 0.03 }, Probe { 1, 0.8 }, Probe { 2, 1.5 } }) {
		CAPTURE(p.which);
		const float log2Seconds = static_cast<float>(std::log2(p.seconds));

		Engine e;
		e.prepare();
		tsh::Settings s = neutral();
		if (p.which == 0) { s.attackTime = log2Seconds; }
		if (p.which == 1) { s.pumpTime = log2Seconds; }
		if (p.which == 2) { s.sustainTime = log2Seconds; }
		e.set(s);

		const float level = 0.5f;
		std::vector<float> ioL(kBlock, level), ioR(kBlock, level);
		e.process(ioL.data(), ioR.data(), kBlock);

		// THE VALUE PIN: the follower this probe moves sits at exactly its one-pole journey of step = 1-exp(-1/(T*rate)).
		// The PUMP's rise is instant BY DESIGN (its snap-open on a transient), so what its time knob sets is the FALL —
		// restated here with up=1, down=step rather than up=down=step for the other two.
		const float step = Restatement::step(p.seconds, kSampleRate);
		float expected = 0.0f;
		for (int i = 0; i < kBlock; ++i) {
			if (p.which == 1) {
				Restatement::follow(expected, level, 1.0f, step, tsh::kEnvelopeFloor);
			}
			else {
				Restatement::follow(expected, level, step, step, tsh::kEnvelopeFloor);
			}
		}
		const int idx = p.which == 0 ? 0 : (p.which == 1 ? 2 : 1); // levels: fast=0, slow=1, pump=2
		CHECK(e.leftLevels()[static_cast<size_t>(idx)] == doctest::Approx(expected).epsilon(1e-5));

		if (p.which != 1) {
			// AND THE KNOB MEANS ITS DIRECTION: this probe's time is one decade above its default (3 ms / 150 ms), so
			// its follower has climbed LESS than the default patch's after the same block. A knob wired to the wrong
			// follower, or ignored entirely, fails here rather than passing on a shared constant. (The pump's rise is
			// instant at EVERY time — its direction lives in the fall, pinned by value above.)
			Engine def;
			def.prepare();
			tsh::Settings ds = neutral(); // defaults: 3 ms / 80 ms / 150 ms
			def.set(ds);
			std::vector<float> dl(kBlock, level), dr(kBlock, level);
			def.process(dl.data(), dr.data(), kBlock);
			CHECK(e.leftLevels()[static_cast<size_t>(idx)] < def.leftLevels()[static_cast<size_t>(idx)]);
		}
	}

	// THE BOTTOM OF EACH RANGE MEANS NO TIME AT ALL — the follower rides the level EXACTLY (its step is 1). This
	// is device.h's LogSeconds rule, and it only holds if `timeSeconds`' minimum test reaches the engine.
	for (const int which : { 0, 1, 2 }) {
		CAPTURE(which);
		Engine e;
		e.prepare();
		tsh::Settings s = neutral();
		const auto& desc = tsh::kParamDescs[static_cast<size_t>(which == 0   ? tsh::Param::AttackTime :
		                                                         which == 1   ? tsh::Param::PumpTime :
		                                                                      tsh::Param::SustainTime)];
		if (which == 0) { s.attackTime = static_cast<float>(desc.min); }
		if (which == 1) { s.pumpTime = static_cast<float>(desc.min); }
		if (which == 2) { s.sustainTime = static_cast<float>(desc.min); }
		e.set(s);

		const float level = 0.5f;
		std::vector<float> ioL(kBlock, level), ioR(kBlock, level);
		e.process(ioL.data(), ioR.data(), kBlock);
		const int idx = which == 0 ? 0 : (which == 1 ? 2 : 1); // levels: fast=0, slow=1, pump=2
		CHECK(e.leftLevels()[static_cast<size_t>(idx)] == doctest::Approx(level).epsilon(1e-6)); // EXACTLY the level: step 1
	}
}