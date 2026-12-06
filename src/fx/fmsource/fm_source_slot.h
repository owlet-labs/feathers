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
 *
 * --- Additional terms under GNU GPL version 3 section 7 ---
 * This file requires preservation of the above copyright notice and author attribution
 * in all copies or substantial portions of this file.
 */

#pragma once

#include "dsp/fm_voice.h"
#include "fx/fmsource/fm_source_types.h"

#include <algorithm>
#include <array>

// WHAT AN FM SOURCE'S ROW MEANS TO THE FM VOICE, and the voice rendered in groups of four host samples behind any call length — shared by the device (one slot of a voice) and the FM Rack's holder (all four
// slots of one, with the routes between them), so the two cannot drift apart.

namespace feathers::fx::fmsource {

[[nodiscard]] inline fmx::Kind voiceKindOf(int kind) {
	return kind == static_cast<int>(Kind::Noise) ? fmx::Kind::Noise : kind == static_cast<int>(Kind::Sub) ? fmx::Kind::Sub : fmx::Kind::Basic;
}

/// ONE SLOT'S CONTROLS FROM A ROW.
[[nodiscard]] inline fmx::SlotControls slotControlsOf(const Settings& s) {
	fmx::SlotControls a;
	a.kind = voiceKindOf(s.kind);
	a.shapes = { s.sine, s.triangle, s.saw, s.square };
	a.coarseSemitones = s.coarse;
	a.fineCents = s.fine;
	a.level = s.level;
	a.phaseTurns = s.phase;
	a.color = s.color;
	a.octave = -s.octave;
	return a;
}

/// A SLOT THAT IS NOT THERE: Off, at nothing.
[[nodiscard]] inline fmx::SlotControls offSlot() {
	fmx::SlotControls a;
	a.kind = fmx::Kind::Off;
	a.level = 0.0f;
	return a;
}

/// **AN `fmx::Voice` BEHIND ANY CALL LENGTH.** The voice renders in groups of four host samples (and at most `kMaxHost`): a call of another length renders up to three samples ahead and keeps them for the
/// next call, so what is heard is a function of the samples rendered and never of how the host cut its blocks.
class GroupedVoice {
public:
	/// A NOTE STARTS: the voice back to silence, the controls taken whole, its phases and streams at their starts.
	void begin(const fmx::Controls& controls, double hostRate, double hz, uint32_t seed) {
		voice_.setSampleRate(hostRate);
		voice_.reset();
		voice_.setControls(controls);
		voice_.noteOn(hz, seed);
		aheadLeft_ = 0;
		started_ = true;
	}
	[[nodiscard]] bool started() const noexcept { return started_; }
	void setControls(const fmx::Controls& controls) { voice_.setControls(controls); }
	void setFrequency(double hz) { voice_.setFrequency(hz); }

	/// `frames` samples ADDED onto `left` (and `right`: the same signal, or its own where `stereo`, the voice's two ears).
	void renderAdd(float* left, float* right, int frames, bool stereo) {
		int i = 0;
		while (aheadLeft_ > 0 && i < frames) {
			const size_t k = static_cast<size_t>(4 - aheadLeft_);
			left[i] += aheadL_[k];
			if (right != nullptr) {
				right[i] += stereo ? aheadR_[k] : aheadL_[k];
			}
			++i;
			--aheadLeft_;
		}
		int whole = (frames - i) & ~3;
		while (whole > 0) {
			const int n = std::min(whole, fmx::kMaxHost);
			renderInto(scratchL_.data(), scratchR_.data(), n, stereo);
			for (int k = 0; k < n; ++k) {
				left[i + k] += scratchL_[static_cast<size_t>(k)];
				if (right != nullptr) {
					right[i + k] += stereo ? scratchR_[static_cast<size_t>(k)] : scratchL_[static_cast<size_t>(k)];
				}
			}
			i += n;
			whole -= n;
		}
		const int rest = frames - i;
		if (rest > 0) {
			renderInto(aheadL_.data(), aheadR_.data(), 4, stereo);
			for (int k = 0; k < rest; ++k) {
				left[i + k] += aheadL_[static_cast<size_t>(k)];
				if (right != nullptr) {
					right[i + k] += stereo ? aheadR_[static_cast<size_t>(k)] : aheadL_[static_cast<size_t>(k)];
				}
			}
			aheadLeft_ = 4 - rest;
			for (int k = 0; k < aheadLeft_; ++k) {
				aheadL_[static_cast<size_t>(4 - aheadLeft_ + k)] = aheadL_[static_cast<size_t>(rest + k)];
				aheadR_[static_cast<size_t>(4 - aheadLeft_ + k)] = aheadR_[static_cast<size_t>(rest + k)];
			}
		}
	}

private:
	void renderInto(float* left, float* right, int n, bool stereo) {
		if (stereo) {
			voice_.renderStereo(left, right, n);
		}
		else {
			voice_.renderMono(left, n);
		}
	}

	fmx::Voice voice_;
	std::array<float, 4> aheadL_ {};
	std::array<float, 4> aheadR_ {};
	int aheadLeft_ = 0;
	bool started_ = false;
	std::array<float, fmx::kMaxHost> scratchL_ {};
	std::array<float, fmx::kMaxHost> scratchR_ {};
};

} // namespace feathers::fx::fmsource
