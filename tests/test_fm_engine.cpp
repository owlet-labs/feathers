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

// THE FM ENGINE THROUGH THE SYNTH: the note's frequency, the routing reaching the oscillator, the engine switch's crossfade, the budget, the noise's derivation and the
// exact silence after a release. The voice's own DSP is asserted by value in test_fm_voice.cpp.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "mod/dahdsr/dahdsr_types.h"
#include "param_routes.h"
#include "plugin/device_registry.h"
#include "plugin/params.h"
#include "plugin/synth.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <numbers>
#include <vector>

namespace {

using feathers::OscType;
using feathers::ParamId;
using feathers::ParamSet;
using feathers::Synth;

constexpr double kRate = 48000.0;
constexpr double kPi = std::numbers::pi;

struct SynthRig {
	ParamSet params;
	Synth synth { params };
	explicit SynthRig(OscType engine) {
		synth.activate(kRate, 4096);
		set(ParamId::OscType, static_cast<double>(engine));
		set(ParamId::Level, 1.0);
		set(ParamId::VoiceLevel, 1.0); // a bare Synth has no bridge to route the strip envelope (test_synth's Rig)
	}
	void set(ParamId id, double value) { params.setBase(static_cast<clap_id>(id), value); }
	/// The left channel of `frames` frames.
	std::vector<float> play(uint32_t frames, int block = 256) {
		std::vector<float> l(static_cast<size_t>(block)), r(static_cast<size_t>(block)), out;
		for (uint32_t at = 0; at < frames; at += static_cast<uint32_t>(block)) {
			const int n = static_cast<int>(std::min<uint32_t>(static_cast<uint32_t>(block), frames - at));
			synth.render(l.data(), r.data(), n);
			out.insert(out.end(), l.begin(), l.begin() + n);
		}
		return out;
	}
};

double noteHz(int key) { return 440.0 * std::pow(2.0, (key - 69) / 12.0); }

double amplitudeAt(const std::vector<float>& x, int from, int count, double hz) {
	double c = 0.0, s = 0.0;
	for (int i = 0; i < count; ++i) {
		const double t = static_cast<double>(from + i) / kRate;
		c += static_cast<double>(x[static_cast<size_t>(from + i)]) * std::cos(2.0 * kPi * hz * t);
		s += static_cast<double>(x[static_cast<size_t>(from + i)]) * std::sin(2.0 * kPi * hz * t);
	}
	return 2.0 * std::sqrt(c * c + s * s) / count;
}

double besselJ(int n, double x) {
	double term = std::pow(x / 2.0, n) / std::tgamma(static_cast<double>(n) + 1.0);
	double sum = term;
	for (int m = 1; m < 60; ++m) {
		term *= -(x * x / 4.0) / (static_cast<double>(m) * static_cast<double>(m + n));
		sum += term;
	}
	return sum;
}

constexpr int kKey = 69;      // 440 Hz: 4800 samples hold 44 whole cycles
constexpr int kLead = 14400;  // past the attack
constexpr int kWindow = 4800;

} // namespace

TEST_CASE("fm engine: a note plays A as a sine at the note's frequency, and nothing else") {
	SynthRig rig(OscType::Fm);
	rig.synth.noteOn(0, kKey, 1, 1.0);
	const auto x = rig.play(kLead + kWindow);
	const double f = amplitudeAt(x, kLead, kWindow, noteHz(kKey));
	CAPTURE(f);
	REQUIRE(f > 0.05);
	// A SINE HAS NO HARMONICS: 2f and 3f are at the floor, against a fundamental the voice plays.
	CHECK(amplitudeAt(x, kLead, kWindow, 2.0 * noteHz(kKey)) < 0.002 * f);
	CHECK(amplitudeAt(x, kLead, kWindow, 3.0 * noteHz(kKey)) < 0.002 * f);
	// AND A HALF LEVEL IS HALF THE AMPLITUDE (the one scale the synth puts on it cancels).
	SynthRig half(OscType::Fm);
	half.set(ParamId::FmALevel, 0.5);
	half.synth.noteOn(0, kKey, 1, 1.0);
	const auto y = half.play(kLead + kWindow);
	CHECK(std::abs(amplitudeAt(y, kLead, kWindow, noteHz(kKey)) / f - 0.5) < 0.01);
}

TEST_CASE("fm engine: the routing parameters reach the oscillator: FM from B puts the Bessel sidebands beside A") {
	SynthRig rig(OscType::Fm);
	rig.set(ParamId::FmBCoarse, 12.0 * std::log2(3.0));
	rig.set(ParamId::FmFromB, 0.3);
	rig.synth.noteOn(0, kKey, 1, 1.0);
	const auto x = rig.play(kLead + kWindow);
	const double beta = 2.0 * kPi * 0.3;
	const double f = noteHz(kKey);
	const double carrier = amplitudeAt(x, kLead, kWindow, f);
	// Ratios, so the synth's own scale cancels: the sideband at f + 3f against the line at f is J1 / J0.
	CHECK(std::abs(amplitudeAt(x, kLead, kWindow, 4.0 * f) / carrier - std::abs(besselJ(1, beta) / besselJ(0, beta))) < 0.02);
	CHECK(std::abs(amplitudeAt(x, kLead, kWindow, 2.0 * f) / carrier - std::abs(besselJ(1, beta) / besselJ(0, beta))) < 0.02);
}

TEST_CASE("fm engine: Sub and the master reach the output: Sub at half level is half of a unit Sub, an octave below") {
	const auto sub = [&](double level, double master) {
		SynthRig rig(OscType::Fm);
		rig.set(ParamId::FmALevel, 0.0);
		rig.set(ParamId::FmSubLevel, level);
		rig.set(ParamId::FmMaster, master);
		rig.synth.noteOn(0, kKey, 1, 1.0);
		const auto x = rig.play(kLead + kWindow);
		return amplitudeAt(x, kLead, kWindow, 0.5 * noteHz(kKey));
	};
	const double unit = sub(1.0, 1.0);
	REQUIRE(unit > 0.05);
	CHECK(std::abs(sub(0.5, 1.0) / unit - 0.5) < 0.01);
	CHECK(std::abs(sub(1.0, 0.25) / unit - 0.25) < 0.01);
}

TEST_CASE("fm engine: the same note plays the same noise on every pass, and another key another stream") {
	const auto noisy = [&](int key) {
		SynthRig rig(OscType::Fm);
		rig.set(ParamId::FmALevel, 0.0);
		rig.set(ParamId::FmNoiseLevel, 1.0);
		rig.synth.noteOn(0, key, 1, 1.0);
		return rig.play(9600);
	};
	const auto a = noisy(60);
	const auto b = noisy(60);
	const auto c = noisy(61);
	REQUIRE(a.size() == b.size());
	CHECK(std::equal(a.begin(), a.end(), b.begin()));
	CHECK(!std::equal(a.begin(), a.end(), c.begin()));
	float peak = 0.0f;
	for (const float s : a) {
		peak = std::max(peak, std::abs(s));
	}
	CHECK(peak > 0.05f);
}

TEST_CASE("fm engine: an engine switch mid-note crossfades, with no click") {
	// A steady Basic Shapes sine, then FM's default A (also a sine) takes over: the two agree in pitch, so what could click is the switch itself.
	SynthRig rig(OscType::BasicShapes);
	rig.synth.noteOn(0, kKey, 1, 1.0);
	auto x = rig.play(kLead);
	rig.set(ParamId::OscType, static_cast<double>(OscType::Fm));
	const auto y = rig.play(4800);
	x.insert(x.end(), y.begin(), y.end());
	float biggestStep = 0.0f;
	float peak = 0.0f;
	for (size_t i = 1; i < x.size(); ++i) {
		biggestStep = std::max(biggestStep, std::abs(x[i] - x[i - 1]));
		peak = std::max(peak, std::abs(x[i]));
	}
	CAPTURE(biggestStep);
	CAPTURE(peak);
	REQUIRE(peak > 0.05f);
	// THE FADE KEEPS THE LEVEL: the two sines agree in frequency and (the switch landing on a whole cycle) nearly in phase, so their weights t and 1 - t sum to a
	// sine of the same size. A road that left the incoming side out would fade the old one to nothing and snap the new one in, and the RMS in the middle would fall.
	const auto rmsOf = [&](size_t from, size_t count) {
		double e = 0.0;
		for (size_t i = from; i < from + count; ++i) {
			e += static_cast<double>(x[i]) * static_cast<double>(x[i]);
		}
		return std::sqrt(e / static_cast<double>(count));
	};
	const double steady = rmsOf(x.size() - 2400, 2400);
	double lowest = steady;
	for (size_t at = kLead - 109; at + 218 <= kLead + 2400; at += 109) {
		lowest = std::min(lowest, rmsOf(at, 218));
	}
	CAPTURE(lowest);
	CAPTURE(steady);
	CHECK(lowest > 0.8 * steady);
	// A SINE AT 440 Hz STEPS 2 pi f / rate = 0.0576 of its peak at most; a hard switch between two unaligned sines steps by a good part of the peak.
	CHECK(biggestStep < 0.3f * peak);
	// AND THE FM ENGINE IS WHAT PLAYS AT THE END: its line at the note's frequency is there, and the first engine's is the same line.
	CHECK(amplitudeAt(x, static_cast<int>(x.size()) - 2400, 2400, noteHz(kKey)) > 0.05 * peak);
}

TEST_CASE("fm engine: its oscillator budget is 32, so a stack of four sounds eight notes, against V5's twelve") {
	ParamSet params;
	params.setBase(static_cast<clap_id>(ParamId::StackCount), 4.0);
	params.setBase(static_cast<clap_id>(ParamId::VoiceCount), 16.0);
	params.setBase(static_cast<clap_id>(ParamId::OscType), static_cast<double>(OscType::V5));
	CHECK(params.voiceLimit() == 12);
	params.setBase(static_cast<clap_id>(ParamId::OscType), static_cast<double>(OscType::Fm));
	CHECK(params.voiceLimit() == 8);
	CHECK(feathers::stackVoiceLimit(16, 1, feathers::kFmOscillatorBudget) == 16);
	CHECK(feathers::stackVoiceLimit(16, 8, feathers::kFmOscillatorBudget) == 4);
}

TEST_CASE("fm engine: after the release the output is exactly silent (done is decided by the output)") {
	SynthRig rig(OscType::Fm);
	rig.set(ParamId::FmNoiseLevel, 0.5);
	rig.set(ParamId::FmSubLevel, 0.5);
	rig.synth.noteOn(0, kKey, 1, 1.0);
	(void)rig.play(9600);
	rig.synth.noteOff(0, kKey, 1, 0.0);
	(void)rig.play(96000);
	const auto tail = rig.play(4800);
	float peak = 0.0f;
	for (const float s : tail) {
		peak = std::max(peak, std::abs(s));
	}
	CHECK(peak == 0.0f);
}
TEST_CASE("fm engine: a per-voice source reaches the routing for its own voice: an envelope on FM from B is full on a held note and low on a new one") {
	namespace dsr = feathers::mod::dahdsr;
	SynthRig rig(OscType::Fm);
	rig.set(ParamId::FmFromB, 0.0);
	feathers::ModRack rack = feathers::defaultModRack();
	rack.count = 1;
	const feathers::device::Descriptor* desc = feathers::deviceForTag(dsr::kTraits.tag);
	REQUIRE(desc != nullptr);
	rack.device[0] = feathers::defaultRowFor(*desc, { 1 });
	rack.device[0].field[static_cast<size_t>(dsr::Param::Attack)] = std::log2(0.5f); // half a second: a new note is still low after 64 samples
	rack.device[0].field[static_cast<size_t>(dsr::Param::Decay)] = std::log2(0.005f);
	rack.device[0].field[static_cast<size_t>(dsr::Param::Sustain)] = 1.0f;
	rack.device[0].field[static_cast<size_t>(dsr::Param::Release)] = 0.0f;
	rig.synth.provisionDevices(feathers::FxChain {}, rack);
	rig.synth.setModRack(rack);
	(void)rig.play(64, 64);
	const int fm = feathers::modDestinationIndexOf(ParamId::FmFromB);
	REQUIRE(fm >= 0);
	feathers::test::Routes routes;
	routes.set(feathers::backplane::Source::output(rack.instanceAt(0), 0), feathers::backplane::Destination::core(static_cast<size_t>(fm)), 1.0f);
	routes.publish(rig.params);
	(void)rig.play(64, 64);
	REQUIRE(rig.params.variesPerVoice(ParamId::FmFromB));

	rig.synth.noteOn(0, 60, 1, 1.0);
	(void)rig.play(48000, 64); // the envelope has long reached its sustain of 1
	rig.synth.noteOn(0, 64, 2, 1.0);
	(void)rig.play(128, 64); // the second note's envelope is just beginning its half-second attack
	const int heldSlot = rig.synth.slotOfKeyForTest(60);
	const int freshSlot = rig.synth.slotOfKeyForTest(64);
	REQUIRE(heldSlot >= 0);
	REQUIRE(freshSlot >= 0);
	const double held = rig.synth.voiceStackOscForTest(heldSlot, 0).fmControlsForTest().route[0].fm;
	const double fresh = rig.synth.voiceStackOscForTest(freshSlot, 0).fmControlsForTest().route[0].fm;
	CAPTURE(held);
	CAPTURE(fresh);
	// FULL TRAVEL: an envelope at 1 on an amount of 1 takes the control to the top of its range (4 cycles), where it is held.
	CHECK(held == 4.0);
	CHECK(fresh < 0.5 * held);
	// AND EACH VOICE HAS ITS OWN SEED, derived from its key.
	CHECK(rig.synth.voiceStackOscForTest(heldSlot, 0).fmSeedForTest() != rig.synth.voiceStackOscForTest(freshSlot, 0).fmSeedForTest());
}

TEST_CASE("fm engine: every control of the four slots and the routing reaches the voice, each as the slot and the cell it names") {
	SynthRig rig(OscType::Fm);
	// A DISTINCT VALUE ON EVERY ONE (the values are real in each control's own range), then a note, and the controls the voice holds are read back.
	const std::array<std::pair<ParamId, double>, 22> kinds { { { ParamId::FmAKind, 3.0 }, { ParamId::FmBKind, 0.0 }, { ParamId::FmCKind, 1.0 }, { ParamId::FmDKind, 2.0 },
	                                                          { ParamId::FmCSine, 0.1 }, { ParamId::FmCTriangle, 0.2 }, { ParamId::FmCSaw, 0.3 }, { ParamId::FmCSquare, 0.4 },
	                                                          { ParamId::FmCCoarse, 5.0 }, { ParamId::FmCFine, 11.0 }, { ParamId::FmCPhase, 0.25 }, { ParamId::FmNoiseLevel, 0.61 },
	                                                          { ParamId::FmNoiseColor, 0.33 }, { ParamId::FmDColor, 0.44 }, { ParamId::FmDCoarse, -7.0 }, { ParamId::FmDFine, -9.0 },
	                                                          { ParamId::FmSubLevel, 0.52 }, { ParamId::FmAColor, 0.15 }, { ParamId::FmBColor, 0.25 }, { ParamId::FmAOctave, 2.0 },
	                                                          { ParamId::FmBOctave, 1.0 }, { ParamId::FmSubOctave, 1.0 } } };
	for (const auto& [id, v] : kinds) {
		rig.set(id, v);
	}
	const std::array<std::pair<ParamId, double>, 18> cells { { { ParamId::FmFromB, 0.11 }, { ParamId::FmAmFromB, 0.12 }, { ParamId::FmRingFromB, 0.13 }, { ParamId::FmFromNoise, 0.14 },
	                                                         { ParamId::FmAFromCAM, 0.15 }, { ParamId::FmAFromCRing, 0.16 }, { ParamId::FmFromSub, 0.17 }, { ParamId::FmAFromDAM, 0.18 },
	                                                         { ParamId::FmAFromDRing, 0.19 }, { ParamId::FmBFromCFM, 0.21 }, { ParamId::FmBFromCAM, 0.22 }, { ParamId::FmBFromCRing, 0.23 },
	                                                         { ParamId::FmBFromDFM, 0.24 }, { ParamId::FmBFromDAM, 0.25 }, { ParamId::FmBFromDRing, 0.26 }, { ParamId::FmCFromDFM, 0.27 },
	                                                         { ParamId::FmCFromDAM, 0.28 }, { ParamId::FmCFromDRing, 0.29 } } };
	for (const auto& [id, v] : cells) {
		rig.set(id, v);
	}
	rig.set(ParamId::FmSnapRatios, 1.0);
	rig.synth.noteOn(0, 60, 1, 1.0);
	(void)rig.play(256, 64);
	const int slot = rig.synth.slotOfKeyForTest(60);
	REQUIRE(slot >= 0);
	const feathers::fmx::Controls& c = rig.synth.voiceStackOscForTest(slot, 0).fmControlsForTest();
	using feathers::fmx::Kind;
	CHECK(c.slot[0].kind == Kind::Sub);
	CHECK(c.slot[1].kind == Kind::Off);
	CHECK(c.slot[2].kind == Kind::Basic);
	CHECK(c.slot[3].kind == Kind::Noise);
	CHECK(c.slot[2].shapes.sine == doctest::Approx(0.1).epsilon(1.0e-5));
	CHECK(c.slot[2].shapes.square == doctest::Approx(0.4).epsilon(1.0e-5));
	CHECK(c.slot[2].coarseSemitones == doctest::Approx(5.0).epsilon(1.0e-5));
	CHECK(c.slot[2].fineCents == doctest::Approx(11.0).epsilon(1.0e-5));
	CHECK(std::abs(c.slot[2].phaseTurns - 0.25f) < 1.0e-5f);
	CHECK(std::abs(c.slot[2].level - 0.61f) < 1.0e-5f);
	CHECK(std::abs(c.slot[2].color - 0.33f) < 1.0e-5f);
	CHECK(std::abs(c.slot[3].color - 0.44f) < 1.0e-5f);
	CHECK(c.slot[3].coarseSemitones == doctest::Approx(-7.0).epsilon(1.0e-5));
	CHECK(c.slot[3].fineCents == doctest::Approx(-9.0).epsilon(1.0e-5));
	CHECK(std::abs(c.slot[3].level - 0.52f) < 1.0e-5f);
	CHECK(std::abs(c.slot[0].color - 0.15f) < 1.0e-5f);
	CHECK(std::abs(c.slot[1].color - 0.25f) < 1.0e-5f);
	CHECK(c.slot[0].octave == -2);
	CHECK(c.slot[1].octave == -1);
	CHECK(c.slot[3].octave == -1);
	// THE CELLS, receiver first: A from B, C, D; B from C, D; C from D; each FM, AM, ring.
	const std::array<std::array<float, 3>, 6> want { { { 0.11f, 0.12f, 0.13f }, { 0.14f, 0.15f, 0.16f }, { 0.17f, 0.18f, 0.19f }, { 0.21f, 0.22f, 0.23f }, { 0.24f, 0.25f, 0.26f }, { 0.27f, 0.28f, 0.29f } } };
	for (size_t r = 0; r < 6; ++r) {
		CAPTURE(r);
		CHECK(std::abs(c.route[r].fm - want[r][0]) < 1.0e-5f);
		CHECK(std::abs(c.route[r].am - want[r][1]) < 1.0e-5f);
		CHECK(std::abs(c.route[r].ring - want[r][2]) < 1.0e-5f);
	}
	CHECK(c.snap);
}
