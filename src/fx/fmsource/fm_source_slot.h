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
	// OCTAVES, SEMITONES AND COARSE ADD, once, here: the voice reads one offset (Fine is its own cents). A stack's detune and a unison spread are applied to the NOTE's frequency before this, so nothing here is applied twice.
	a.coarseSemitones = s.coarse + static_cast<float>(12 * s.pitchOct + s.pitchSemi);
	a.fineCents = s.fine;
	a.level = s.level;
	a.phaseTurns = s.phase;
	a.color = s.color;
	a.octave = -s.octave;
	return a;
}

/// **THE ROUTES OF THE FOUR OSCILLATORS FROM THEIR WARP SLOTS**: oscillator `lane`'s warps add their amounts (times the type's full scale) into the cell of the route from each warp's source. The one place warps become `fmx::Route`s, so the voice, its bit-exact tests and its cost are those of the routes the rack had as knobs.
inline void addWarpRoutes(fmx::Controls& c, size_t lane, const Settings& s) {
	for (const Warp& w : s.warp) {
		if (!warpActive(w, lane)) {
			continue;
		}
		fmx::Route& r = c.route[static_cast<size_t>(fmx::routeIndex(static_cast<int>(lane), warpSourceLane(w, lane)))];
		const WarpType& t = kWarpTypes[w.type];
		const float v = w.amount * t.fullScale;
		(t.route == WarpRoute::Pm ? r.fm : t.route == WarpRoute::Am ? r.am : r.ring) += v;
	}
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
		splitAheadLeft_ = 0;
		started_ = true;
	}
	[[nodiscard]] bool started() const noexcept { return started_; }
	void traceForTest(fmx::Probe what, int index, std::vector<float>* out) { voice_.traceForTest(what, index, out); }
	void setControls(const fmx::Controls& controls) { voice_.setControls(controls); }
	void setFrequency(double hz) { voice_.setFrequency(hz); }
	/// THE SLOTS IN `mask` KEPT APART (see `fmx::Voice::setSplit`).
	void setSplit(uint8_t mask) { voice_.setSplit(mask); }
	[[nodiscard]] float takeSlotPeak(int slot) noexcept { return voice_.takeSlotPeak(slot); }

	/// `frames` samples ADDED, with the slots in the split mask as signals of their own: the mix onto `mixLeft`/`mixRight`, slot i onto `slotLeft[i]`/`slotRight[i]` (a null buffer is skipped; the right ones get the left
	/// signal where the voice is not stereo). Rendered ahead by groups of four exactly as `renderAdd`.
	void renderSplitAdd(float* mixLeft, float* mixRight, float* const slotLeft[fmx::kSlots], float* const slotRight[fmx::kSlots], int frames, bool stereo) {
		std::array<float*, kChannels> dst {};
		dst[0] = mixLeft;
		dst[1] = mixRight;
		for (size_t i = 0; i < static_cast<size_t>(fmx::kSlots); ++i) {
			dst[2 + i] = slotLeft[i];
			dst[6 + i] = slotRight[i];
		}
		const auto put = [&](size_t ch, int at, const std::array<std::array<float, 4>, kChannels>* a, const std::array<std::array<float, fmx::kMaxHost>, kChannels>* s, int k) {
			if (dst[ch] == nullptr) {
				return;
			}
			// A RIGHT CHANNEL OF A MONO CALL IS THE LEFT'S SIGNAL.
			const size_t from = !stereo && (ch == 1 || ch >= 6) ? (ch == 1 ? 0 : ch - 4) : ch;
			dst[ch][at] += a != nullptr ? (*a)[from][static_cast<size_t>(k)] : (*s)[from][static_cast<size_t>(k)];
		};
		int i = 0;
		while (splitAheadLeft_ > 0 && i < frames) {
			const int k = 4 - splitAheadLeft_;
			for (size_t ch = 0; ch < kChannels; ++ch) {
				put(ch, i, &splitAhead_, nullptr, k);
			}
			++i;
			--splitAheadLeft_;
		}
		int whole = (frames - i) & ~3;
		while (whole > 0) {
			const int n = std::min(whole, fmx::kMaxHost);
			renderSplit(splitScratch_, n, stereo);
			for (int k = 0; k < n; ++k) {
				for (size_t ch = 0; ch < kChannels; ++ch) {
					put(ch, i + k, nullptr, &splitScratch_, k);
				}
			}
			i += n;
			whole -= n;
		}
		const int rest = frames - i;
		if (rest > 0) {
			std::array<std::array<float, fmx::kMaxHost>, kChannels> four {};
			renderSplit(four, 4, stereo);
			for (size_t ch = 0; ch < kChannels; ++ch) {
				for (size_t k = 0; k < 4; ++k) {
					splitAhead_[ch][k] = four[ch][k];
				}
			}
			for (int k = 0; k < rest; ++k) {
				for (size_t ch = 0; ch < kChannels; ++ch) {
					put(ch, i + k, &splitAhead_, nullptr, k);
				}
			}
			splitAheadLeft_ = 4 - rest;
		}
	}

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
	/// 0 = mix left, 1 = mix right, 2..5 = slot left, 6..9 = slot right.
	static constexpr size_t kChannels = 10;
	void renderSplit(std::array<std::array<float, fmx::kMaxHost>, kChannels>& out, int n, bool stereo) {
		std::array<float*, fmx::kSlots> sl {}, sr {};
		for (size_t i = 0; i < static_cast<size_t>(fmx::kSlots); ++i) {
			sl[i] = out[2 + i].data();
			sr[i] = out[6 + i].data();
		}
		if (stereo) {
			voice_.renderSplitStereo(out[0].data(), out[1].data(), sl.data(), sr.data(), n);
		}
		else {
			voice_.renderSplitMono(out[0].data(), sl.data(), n);
		}
	}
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
	std::array<std::array<float, fmx::kMaxHost>, kChannels> splitScratch_ {};
	std::array<std::array<float, 4>, kChannels> splitAhead_ {};
	int splitAheadLeft_ = 0;
};

} // namespace feathers::fx::fmsource