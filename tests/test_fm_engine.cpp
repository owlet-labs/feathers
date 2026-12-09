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
// THE FM ENGINE THROUGH THE SYNTH, AFTER S4: the oscillator's own road is silent (the sound is the FM Rack in the root chain, held by test_fm_rack and, through the plugin, by test_clap_render), the engine
// switch fades the old engine out without a click, and the budget. The voice's own DSP is asserted by value in test_fm_voice.cpp.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "plugin/device_registry.h"
#include "plugin/params.h"
#include "plugin/synth.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace {

using feathers::OscType;
using feathers::ParamId;
using feathers::ParamSet;
using feathers::Synth;

constexpr double kRate = 48000.0;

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

constexpr int kKey = 69;
constexpr int kLead = 14400;

float peakOf(const std::vector<float>& x, size_t from = 0) {
	float peak = 0.0f;
	for (size_t i = from; i < x.size(); ++i) {
		peak = std::max(peak, std::abs(x[i]));
	}
	return peak;
}

} // namespace

TEST_CASE("fm engine: the oscillator's own road is silent, with notes held, all four slots Off in its controls and the master at zero") {
	SynthRig rig(OscType::Fm);
	rig.synth.noteOn(0, kKey, 1, 1.0);
	rig.synth.noteOn(0, kKey + 7, 1, 1.0);
	const auto x = rig.play(kLead);
	CHECK(peakOf(x) == 0.0f);
	// THE CONTROLS THE VOICE HOLDS: every slot Off, nothing mixed, so the road also costs nothing (the voice renders no slot).
	const feathers::fmx::Controls& c = rig.synth.voiceStackOscForTest(0, 0).fmControlsForTest();
	for (const feathers::fmx::SlotControls& slot : c.slot) {
		CHECK(slot.kind == feathers::fmx::Kind::Off);
	}
	CHECK(c.master == 0.0f);
}

TEST_CASE("fm engine: an engine switch mid-note fades the old engine out with no click, and the FM road leaves exact silence") {
	SynthRig rig(OscType::BasicShapes);
	rig.synth.noteOn(0, kKey, 1, 1.0);
	auto x = rig.play(kLead);
	REQUIRE(peakOf(x) > 0.05f);
	rig.set(ParamId::OscType, static_cast<double>(OscType::Fm));
	const auto y = rig.play(9600);
	x.insert(x.end(), y.begin(), y.end());
	float biggestStep = 0.0f;
	float peak = 0.0f;
	for (size_t i = 1; i < x.size(); ++i) {
		biggestStep = std::max(biggestStep, std::abs(x[i] - x[i - 1]));
		peak = std::max(peak, std::abs(x[i]));
	}
	CAPTURE(biggestStep);
	CAPTURE(peak);
	// A SINE AT 440 Hz STEPS 2 pi f / rate = 0.0576 of its peak at most; a hard cut steps by a good part of the peak.
	CHECK(biggestStep < 0.3f * peak);
	// AND THE END IS EXACTLY SILENT: the fade has finished and the FM road adds nothing.
	CHECK(peakOf(x, x.size() - 2400) == 0.0f);
}

TEST_CASE("fm engine: the stack costs no notes (the limit is the Voice Count), against V5's twelve at a stack of four") {
	ParamSet params;
	params.setBase(static_cast<clap_id>(ParamId::StackCount), 4.0);
	params.setBase(static_cast<clap_id>(ParamId::VoiceCount), 16.0);
	params.setBase(static_cast<clap_id>(ParamId::OscType), static_cast<double>(OscType::V5));
	CHECK(params.voiceLimit() == 12);
	params.setBase(static_cast<clap_id>(ParamId::OscType), static_cast<double>(OscType::Fm));
	CHECK(params.voiceLimit() == 16); // the stack makes no sound under FM, so it costs no notes
	params.setBase(static_cast<clap_id>(ParamId::StackCount), 1.0);
	CHECK(params.voiceLimit() == 16);
	params.setBase(static_cast<clap_id>(ParamId::StackCount), 4.0);
	params.setBase(static_cast<clap_id>(ParamId::OscType), static_cast<double>(OscType::BasicShapes));
	CHECK(params.voiceLimit() == 12); // the default engine keeps its old limit
	params.setBase(static_cast<clap_id>(ParamId::StackCount), 1.0);
	CHECK(params.voiceLimit() == 16);
	CHECK(feathers::stackVoiceLimit(16, 1, feathers::kFmOscillatorBudget) == 16);
	CHECK(feathers::stackVoiceLimit(16, 8, feathers::kFmOscillatorBudget) == 4);
}
