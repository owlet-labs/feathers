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
#include "dsp/halfband.h"
#include "dsp/wavetable_builtin.h"
#include "fx/fmsource/fm_source_types.h"
#include "fx/wavetable/wavetable_user.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <type_traits>

// WHAT AN FM SOURCE'S ROW MEANS TO THE FM VOICE, and the voice rendered in groups of four host samples behind any call length — shared by the device (one slot of a voice) and the FM Rack's holder (all four
// slots of one, with the routes between them), so the two cannot drift apart.

namespace feathers::fx::fmsource {

[[nodiscard]] inline fmx::Kind voiceKindOf(int kind) {
	return kind == static_cast<int>(Kind::Noise)       ? fmx::Kind::Noise
	       : kind == static_cast<int>(Kind::Sub)       ? fmx::Kind::Sub
	       : kind == static_cast<int>(Kind::Wavetable) ? fmx::Kind::Table
	       : kind == static_cast<int>(Kind::Sample)    ? fmx::Kind::Sample
	                                                   : fmx::Kind::Basic;
}

/// ONE SLOT'S CONTROLS FROM A ROW. A Wavetable-kind row reads as a table slot: the chosen built-in, or `imported` for "Imported" (null reads as silence, as a table not built yet does).
[[nodiscard]] inline fmx::SlotControls slotControlsOf(const Settings& s, const TableSet* imported = nullptr) {
	fmx::SlotControls a;
	a.kind = voiceKindOf(s.kind);
	a.shapes = { s.sine, s.triangle, s.saw, s.square };
	// OCTAVES, SEMITONES AND COARSE ADD, once, here: the voice reads one offset (Fine is its own cents). A stack's detune and a unison spread are applied to the NOTE's frequency before this, so nothing here is applied twice.
	// THE HARMONIC RATIO is a pitch offset too: 12 log2(num / den) semitones, summed in double (1 over 1 adds exactly 0), so the kernel's mip choice, index scale and PM deviation all see the multiplied frequency.
	a.coarseSemitones = static_cast<float>(static_cast<double>(s.coarse) + static_cast<double>(12 * s.pitchOct + s.pitchSemi) + (s.ratioNum == s.ratioDen ? 0.0 : 12.0 * std::log2(static_cast<double>(s.ratioNum) / static_cast<double>(s.ratioDen))));
	a.fineCents = s.fine;
	// THE STACK: the kernel plays the parts (a count of 1 is the slot as it was), a Noise slot plays one.
	a.parts = s.stackCount;
	a.detuneCents = s.stackDetune;
	a.spread = s.stackSpread;
	a.level = s.level;
	a.phaseTurns = s.phase;
	a.color = s.color;
	a.octave = -s.octave;
	// THE PHASE WARPS the row asks for (a routed type is None here: `addWarpRoutes` carries it).
	for (size_t w = 0; w < kWarpSlots; ++w) {
		a.warp[w] = { phaseWarpOf(s.warp[w]), s.warp[w].amount, s.warp[w].var };
	}
	if (s.kind == static_cast<int>(Kind::Wavetable)) {
		// THE KIND'S OWN CONTROLS ONLY: the shapes, the start phase, the colour and the octave belong to other kinds and are hidden here, so they take no part (a hidden control changes no sound).
		const fmx::SlotControls own;
		a.shapes = own.shapes;
		a.phaseTurns = own.phaseTurns;
		a.color = own.color;
		a.octave = own.octave;
		a.table = s.table == kImportedTable ? imported : ::feathers::wavetable::builtinSet(s.table);
		a.tableSerial = a.table != nullptr ? a.table->buildSerial() : 0;
		a.position = s.position;
		a.removeFundamental = s.removeFund;
		a.frameNormalize = s.frameNorm;
	}
	if (s.kind == static_cast<int>(Kind::Sample)) {
		// THE KIND'S OWN CONTROLS ONLY, as for a table: the stack as every kind has it (each part reads the file from the play point at its own detuned speed), and NO PHASE WARP (a warp bends a cycle, and a sample's read is not one; a routed warp still
		// reaches it, as the route `addWarpRoutes` makes). The audio is the holder's (`slotControlsOfOscillator`); here it is none, which is silence, the phase going on.
		const fmx::SlotControls own;
		a.shapes = own.shapes;
		a.phaseTurns = own.phaseTurns;
		a.color = own.color;
		a.octave = own.octave;
		a.warp = own.warp;
		a.sampleRootKey = static_cast<float>(s.sampleRoot);
		a.sampleLoopMode = static_cast<fmx::SampleLoop>(std::clamp(s.sampleLoopMode, 0, 2));
		a.samplePlay = s.samplePlay == 1 ? fmx::SamplePlay::OneShot : fmx::SamplePlay::Gated;
		a.sampleLoopStart = static_cast<double>(s.sampleLoopStart);
		a.sampleLoopEnd = static_cast<double>(s.sampleLoopEnd);
		a.sampleCrossfade = static_cast<double>(s.sampleCrossfade);
		a.sampleSpeed = static_cast<double>(s.sampleSpeed);
		a.sampleReverse = s.sampleReverse;
		// THE PLAY STYLE: Keyed is the note's pitch scaled by Key Follow (as it has always played). FIXED IGNORES THE NOTE: Key Follow 0 reads every key at the root's speed (the read scale's
		// own law at 0), and the pitch cells (Ratio, Octave, Semitones, Coarse, Fine) still move it. RAW IS NO PITCH AT ALL: the same, with the pitch cells taken out of the read too, so the
		// file plays at its own speed (a speed below or above 1 and Reverse still apply: they are the read's, not the pitch's).
		const int style = std::clamp(s.samplePlayStyle, 0, 2);
		a.sampleKeyFollow = style == 0 ? s.sampleKeyFollow : 0.0f;
		if (style == 2) {
			a.coarseSemitones = 0.0f;
			a.fineCents = 0.0f;
			// RAW PLAYS ONE PART: identical copies would only add up louder (a coherent sum) and a spread of them only moves level, so the whole stack is taken out, whatever count is stored.
			a.parts = 1;
			a.detuneCents = 0.0f;
			a.spread = 0.0f;
		}
	}
	return a;
}

/// **ONE SLOT'S CONTROLS FROM A ROW AND THE OSCILLATOR'S OWN STORAGE** (an FM Rack's lane, at its drain or in its block): the table its holder adopted and, for the Sample kind, the sample it adopted, with the
/// frames Start and End name in it (`slotControlsOf` with a table alone is what a holder without storage asks). For any kind but Sample, and for a Sample with no sample, it is exactly that table-only call.
/// THE SAMPLE IS THE ADOPTED ONE (`adoptedSample`: the slot's running sample, taken at the holder's drain), never one still posted or already parked for the message thread to free: a voice can only
/// hold a sample that the drain made current, and the one it replaces stays alive in the retire list until the message thread collects it, after the drain that let go of it. AUDIO THREAD for a lane's render; nothing here allocates.
/// A FADE'S LENGTH IN FILE FRAMES from its control (log2 seconds; the range's bottom is none), at the file's rate. Fade Out at its default is -1: the voice's own end fade, 2 ms of the file, exactly
/// as it was before the fades were controls.
[[nodiscard]] inline double sampleFadeFrames(float log2Seconds, double rate, bool isFadeOut) {
	const device::ParamDesc& d = kParamDescs[static_cast<size_t>(isFadeOut ? Param::SampleFadeOut : Param::SampleFadeIn)];
	if (isFadeOut && log2Seconds == static_cast<float>(d.def)) {
		return -1.0;
	}
	if (!(log2Seconds > static_cast<float>(d.min))) {
		return 0.0;
	}
	return std::max(1.0, std::exp2(static_cast<double>(log2Seconds)) * rate);
}

[[nodiscard]] inline fmx::SlotControls slotControlsOfOscillator(const Settings& s, const void* oscStorage) {
	fmx::SlotControls a = slotControlsOf(s, oscStorage != nullptr ? ::feathers::fx::wavetable::adoptedTable(oscStorage) : nullptr);
	if (s.kind == static_cast<int>(Kind::Sample) && oscStorage != nullptr) {
		a.sample = adoptedSample(oscStorage, &a.sampleSerial);
		const double frames = a.sample.frames;
		// THE OFFSET SLIDES THE REGION: Start and End by the same shift, kept inside the file (an End at or before Start was the file's end, which the region now names).
		double start = static_cast<double>(s.sampleStart);
		double end = static_cast<double>(s.sampleEnd);
		const double shift = sampleOffsetShift(start, end, static_cast<double>(s.sampleOffset));
		if (shift != 0.0) {
			const double from = std::clamp(start, 0.0, 1.0);
			const double to = end > from ? std::min(end, 1.0) : 1.0;
			start = from + shift;
			end = to + shift;
		}
		a.sampleStart = start * frames;
		a.sampleEnd = end * frames; // at or before the start: the voice plays to the file's end
		a.sampleFadeIn = sampleFadeFrames(s.sampleFadeIn, a.sample.rate, false);
		a.sampleFadeOut = sampleFadeFrames(s.sampleFadeOut, a.sample.rate, true);
	}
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

/// **THE RECEIVER'S UPSAMPLER for a signal from outside the kernel**: host rate to the voice's 4x, as two halfband interpolators in tree (one steep, then two wide), per sample, any block length, no allocation.
/// It adds the delay a host-rate hand-off costs (about 25 inner samples); a sender that is a bare oscillator keeps the in-kernel 4x hand-off and never meets it.
class ExternalUpsampler {
public:
	void reset() {
		steep_.reset();
		wideA_.reset();
		wideB_.reset();
	}
	/// `n` host samples to `4 n`.
	void process(const float* in, float* out4, int n) {
		for (int i = 0; i < n; ++i) {
			float l2[2];
			steep_.process(in[i], l2[0], l2[1]);
			wideA_.process(l2[0], out4[4 * i + 0], out4[4 * i + 1]);
			wideB_.process(l2[1], out4[4 * i + 2], out4[4 * i + 3]);
		}
	}

private:
	HalfbandInterpolator2x<kHalfbandStage2Coefs> steep_ { kHalfbandStage2 };
	HalfbandInterpolator2x<kHalfbandStage1Coefs> wideA_ { kHalfbandStage1 };
	HalfbandInterpolator2x<kHalfbandStage1Coefs> wideB_ { kHalfbandStage1 };
};
static_assert(std::is_trivially_copyable_v<ExternalUpsampler>);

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
		for (ExternalUpsampler& u : up_) {
			u.reset();
		}
		started_ = true;
	}
	[[nodiscard]] bool started() const noexcept { return started_; }
	void traceForTest(fmx::Probe what, int index, std::vector<float>* out) { voice_.traceForTest(what, index, out); }
	void setControls(const fmx::Controls& controls) { voice_.setControls(controls); }
	void setFrequency(double hz) { voice_.setFrequency(hz); }
	/// THE KEY IS RELEASED (`fmx::Voice::release`), and whether a One-shot sample still holds the voice (`fmx::Voice::sampleHolding`). AUDIO THREAD.
	void release() { voice_.release(); }
	[[nodiscard]] bool sampleHolding() const noexcept { return started_ && voice_.sampleHolding(); }
	[[nodiscard]] bool sampleQuiet() const noexcept { return started_ && voice_.sampleQuiet(); }
	/// TEST ONLY: the voice, read (its Sample slots' release, travel and head).
	[[nodiscard]] const fmx::Voice& voiceForTest() const noexcept { return voice_; }
	/// THE SLOTS IN `mask` KEPT APART (see `fmx::Voice::setSplit`).
	void setSplit(uint8_t mask) { voice_.setSplit(mask); }
	[[nodiscard]] float takeSlotPeak(int slot) noexcept { return voice_.takeSlotPeak(slot); }

	/// `frames` samples ADDED, with the slots in the split mask as signals of their own: the mix onto `mixLeft`/`mixRight`, slot i onto `slotLeft[i]`/`slotRight[i]` (a null buffer is skipped; the right ones get the left
	/// signal where the voice is not stereo). Rendered ahead by groups of four exactly as `renderAdd`.
	void renderSplitAdd(float* mixLeft, float* mixRight, float* const slotLeft[fmx::kSlots], float* const slotRight[fmx::kSlots], int frames, bool stereo) {
		splitGrouped(mixLeft, mixRight, slotLeft, slotRight, frames, stereo, false, [&](auto& out, int n) { renderSplit(out, n, stereo); });
	}

	/// **THE SAME WITH SLOTS' DEVICES RUN BETWEEN THE SLOTS, and a slot's finished signal taken as a modulator.** The slots in `senders` (a subset of the split mask) are rendered kept apart, then
	/// `process(slot, n, left, right)` is called to run the caller's devices on that slot's own signal in place (`right` null where `wantRight` is false), `n` a multiple of four (the call is cut at the voice's windows),
	/// and returns the slot's modulator: `n` host samples (null: the LEFT channel it leaves), upsampled to the voice's 4x and read by every slot that takes from it. What `process` leaves in `left`/`right` is the slot's
	/// output, the same samples that go to the mix, so the caller adds nothing twice; the modulator may be an earlier point of the same chain (a source's own signal, ahead of the effects after it). The devices run ahead like the voice does (groups of four); `wantRight` says the caller has a right buffer, whose signal is the left's where the voice is mono.
	template <class Process>
	void renderSplitStagedAdd(float* mixLeft, float* mixRight, float* const slotLeft[fmx::kSlots], float* const slotRight[fmx::kSlots], int frames, bool stereo, bool wantRight, uint8_t senders, Process&& process) {
		voice_.setExternalSenders(senders);
		splitGrouped(mixLeft, mixRight, slotLeft, slotRight, frames, stereo, wantRight, [&](auto& out, int n) { renderSplitStaged(out, n, stereo, wantRight, senders, process); });
	}

	template <class Render>
	void splitGrouped(float* mixLeft, float* mixRight, float* const slotLeft[fmx::kSlots], float* const slotRight[fmx::kSlots], int frames, bool stereo, bool ownRight, Render&& renderSplitGroup) {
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
			const size_t from = !stereo && !ownRight && (ch == 1 || ch >= 6) ? (ch == 1 ? 0 : ch - 4) : ch;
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
			renderSplitGroup(splitScratch_, n);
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
			renderSplitGroup(four, 4);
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
		addGrouped(left, right, frames, stereo, [&](float* l, float* r, int n) { renderInto(l, r, n, stereo); });
	}

	/// **THE SAME, WITH SLOTS TAKEN FROM OUTSIDE.** The slots in `senders` (bit i = slot i) are not rendered here: each time the call reaches one, `produce(slot, n, host)` is asked for its next `n` host samples (`n` a multiple of
	/// four, at most `kMaxHost`; written into `host`), which are upsampled to the voice's 4x and read by the slots that take from it. `produce` is called once per slot per group, in order of falling slot, and the slots
	/// above are rendered before it runs. THE SENDER RUNS AHEAD like the voice does: up to three samples beyond what the host asked for are asked of `produce` (the voice keeps what it rendered from them).
	/// With no senders this is `renderAdd`, the same single pass.
	template <class Produce>
	void renderStagedAdd(float* left, float* right, int frames, bool stereo, uint8_t senders, Produce&& produce) {
		if (senders == 0) {
			voice_.setExternalSenders(0);
			renderAdd(left, right, frames, stereo);
			return;
		}
		voice_.setExternalSenders(senders);
		addGrouped(left, right, frames, stereo, [&](float* l, float* r, int n) { renderStaged(l, r, n, stereo, senders, produce); });
	}
	/// TEST ONLY: what the voice took as the largest step of the signal from `slot`, and the deviation it gave a receiver (see `fmx::Voice`).
	[[nodiscard]] float externalSlopeForTest(int slot) const { return voice_.externalSlopeForTest(slot); }
	[[nodiscard]] double deviationForTest(int slot) const { return voice_.deviationForTest(slot); }
	[[nodiscard]] float fmScaleForTest(int slot) const { return voice_.fmScaleForTest(slot); }
	[[nodiscard]] int mipForTest(int slot) const { return voice_.mipForTest(slot); }

private:
	/// THE GROUPING OF FOUR, shared by the plain and the staged call: `renderGroup(l, r, n)` renders `n` host samples (a multiple of four) into scratch.
	template <class RenderGroup>
	void addGrouped(float* left, float* right, int frames, bool stereo, RenderGroup&& renderGroup) {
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
			renderGroup(scratchL_.data(), scratchR_.data(), n);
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
			renderGroup(aheadL_.data(), aheadR_.data(), 4);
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

	/// ONE GROUP OF A STAGED, SPLIT CALL: the voice's windows cut it, each slot from the top down; a sender is finished (decimated) as soon as it is rendered, run through `process`, upsampled and handed on.
	template <class Process>
	void renderSplitStaged(std::array<std::array<float, fmx::kMaxHost>, kChannels>& out, int n, bool stereo, bool wantRight, uint8_t senders, Process& process) {
		for (int done = 0; done < n;) {
			const int m = std::min(n - done, voice_.hostRoomInWindow());
			std::array<float*, fmx::kSlots> sl {}, sr {};
			for (size_t i = 0; i < static_cast<size_t>(fmx::kSlots); ++i) {
				sl[i] = out[2 + i].data() + done;
				sr[i] = stereo ? out[6 + i].data() + done : nullptr;
			}
			voice_.setSplitOutputs(sl.data(), sr.data());
			if (!voice_.beginCall(out[0].data() + done, stereo ? out[1].data() + done : nullptr, m, stereo, true)) {
				return;
			}
			for (int slot = fmx::kSlots - 1; slot >= 0; --slot) {
				const size_t si = static_cast<size_t>(slot);
				voice_.renderSlots(slot, slot);
				if (((senders >> slot) & 1u) == 0) {
					continue;
				}
				voice_.finishSlot(slot);
				float* const l = out[2 + si].data() + done;
				float* const r = wantRight ? out[6 + si].data() + done : nullptr;
				if (wantRight && !stereo) {
					std::copy_n(l, m, r); // a mono voice's right is its left, until the devices make them differ
				}
				const float* const modulator = process(slot, m, l, r);
				up_[si].process(modulator != nullptr ? modulator : l, ext4_[si].data(), m);
				voice_.setExternal(slot, ext4_[si].data());
			}
			voice_.endCall();
			if (wantRight && !stereo) {
				// the mix's and the slots' right ears, where the voice rendered one ear: the left's signal
				std::copy_n(out[0].data() + done, m, out[1].data() + done);
				for (size_t i = 0; i < static_cast<size_t>(fmx::kSlots); ++i) {
					if (((senders >> i) & 1u) == 0) {
						std::copy_n(out[2 + i].data() + done, m, out[6 + i].data() + done);
					}
				}
			}
			done += m;
		}
	}

	/// ONE GROUP OF A STAGED CALL: the slots from the top down, a slot from outside asked of `produce` and upsampled when the call reaches it.
	template <class Produce>
	void renderStaged(float* left, float* right, int n, bool stereo, uint8_t senders, Produce& produce) {
		// CUT AT THE VOICE'S WINDOWS of the slope bound, so the bound in force never depends on how the calls came.
		for (int done = 0; done < n;) {
			const int m = std::min(n - done, voice_.hostRoomInWindow());
			if (!voice_.beginCall(left + done, right != nullptr ? right + done : nullptr, m, stereo, false)) {
				return;
			}
			for (int slot = fmx::kSlots - 1; slot >= 0; --slot) {
				const size_t si = static_cast<size_t>(slot);
				if (((senders >> slot) & 1u) != 0) {
					produce(slot, m, host_[si].data());
					up_[si].process(host_[si].data(), ext4_[si].data(), m);
					voice_.setExternal(slot, ext4_[si].data());
				}
				else {
					voice_.renderSlots(slot, slot);
				}
			}
			voice_.endCall();
			done += m;
		}
	}

	fmx::Voice voice_;
	std::array<ExternalUpsampler, fmx::kSlots> up_ {};
	std::array<std::array<float, fmx::kMaxHost>, fmx::kSlots> host_ {};
	alignas(16) std::array<std::array<float, fmx::kMaxInner>, fmx::kSlots> ext4_ {};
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