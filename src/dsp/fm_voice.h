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

#pragma once

#include "dsp/basic_shapes.h"
#include "dsp/fm_edge_warps.h"
#include "dsp/fm_phase_warps.h"
#include "dsp/fm_sample_view.h"
#include "dsp/halfband.h"
#include "dsp/wavetable.h"

#include <array>
#include <cstdint>
#include <utility>
#include <limits>
#include <vector>

// THE FM ENGINE'S VOICE: four general slots, A to D, each a kind (Off, Basic Shapes, Noise or Sub) with a place in the mix, and routing between them: a slot may be modulated by any
// LATER slot (A by B, C and D; B by C and D; C by D) in three ways, FM (a phase offset in cycles, the amount an index), AM and ring modulation.
//
// EACH SLOT IS RENDERED INTO ITS OWN BUFFER at 4x, a chunk at a time, and the buffers are then mixed and decimated by the voice's own Halfband4x. They render in a fixed order, D, C, B, A: no
// slot takes from an earlier one, so there are no cycles and no feedback. A Basic Shapes slot reads the band-limited ladders (the mip chosen once a call for the highest frequency FM can drive it
// to, the indices scaled so that stays under 70 kHz); a Sub is a sine; Noise is white from a seed and a count, one-poled down by Color. A slot that is Off, or out of the mix and reaching nothing,
// is not rendered; its phase, or its noise count, still moves by the same amount, exactly, so a slot switched on later is where it would have been (Off moves nothing and costs nothing).
//
// A CONTROL CHANGE IS RAMPED over as many host samples as passed since the change before it (between kRampHost and kRampMaxHost), so a value updated once a host block, or once a control tick, moves in one line from each update to
// the next with no flat and no step. Whatever the call sizes, so a result is a function of the samples rendered and not of how the host chopped them. THE EARS: Width
// turns the polarity of every FM modulator on the right; the slots that no FM reaches (and nothing downstream of one that differs) are rendered once and shared.

namespace feathers::fmx {

inline constexpr int kOversample = 4;
/// The most host samples one render call takes (Halfband4x's own chunk), and a multiple of its group of four.
inline constexpr int kMaxHost = Halfband4x::kMaxBlock;
inline constexpr int kMaxInner = kMaxHost * kOversample;
/// THE SHORTEST AND THE LONGEST A CONTROL CHANGE TAKES TO ARRIVE, in host samples (a change after a long rest takes the longest).
inline constexpr int kRampHost = 32;
inline constexpr int kRampMaxHost = 1024;
/// HOST SAMPLES OF SILENCE AFTER WHICH THE DECIMATORS' RING-OUT IS CUT TO EXACT ZERO (the allpass tails are far below audibility long before).
inline constexpr int kSilentTail = 256;
/// A READ THAT ADVANCES LESS THAN THIS A HOST SAMPLE AT THE RELEASE IS HELD STILL (1/256 frame: a second of it moves under 200 frames), so it does not hold past the key: it fades out.
/// The advance is the EFFECTIVE one, the pitch ratio included, so a note gliding at the release is judged at the pitch it has then. It is
/// latched once at the release, and only a read near speed 0 comes near the line, so a glide moving the ratio afterwards changes nothing.
inline constexpr double kHaltedAdvance = 1.0 / 256.0;
/// A SAMPLE SLOT'S TRAVEL UNIT: 2^-32 file frames (`Voice::sampleTravel_`).
inline constexpr double kSampleTravelUnit = 1.0 / 4294967296.0;
/// The highest instantaneous frequency FM may drive a slot to, Hz: the single-modulator rule's cap.
inline constexpr double kFmTopCapHz = 70000.0;

inline constexpr int kSlots = 4;
inline constexpr int kRoutes = 6;
/// THE MOST PARTS A SLOT PLAYS, and the golden-ratio step of their start phases.
inline constexpr int kMaxParts = 8;
inline constexpr double kPartPhaseStep = 0.6180339887498949;

/// Table is a wavetable read: the slot holds a `TableSet` it does not own (the owner outlives every render that can see it) and a Position, 0..1, along its frames.
/// SAMPLE plays a sample (`SampleView`, not owned) with ONE CYCLE OF THE SLOT'S PHASE = ONE PERIOD AT THE ROOT KEY: at the root, with the slot's pitch at the note, it plays at the file's own speed; a routed phase
/// modulation of c cycles moves the read by c periods, exactly as it moves a Basic slot by c cycles. Never given a lean loop; the warps and the parts do not apply to it (the controls hide them).
enum class Kind : uint8_t { Off, Basic, Noise, Sub, Table, Sample };

/// ONE PHASE WARP of a slot (`dsp/fm_phase_warps.h`): its type and the amount and variation it is ramped with.
struct PhaseWarpSpec {
	fmwarp::PhaseWarp type = fmwarp::PhaseWarp::None;
	float amount = 0.0f;
	float var = 0.0f;

	friend bool operator==(const PhaseWarpSpec&, const PhaseWarpSpec&) = default;
};

/// ONE SLOT'S CONTROLS: the superset every kind draws from (a kind uses its own and ignores the rest).
struct SlotControls {
	Kind kind = Kind::Off;
	ShapesMix shapes {};
	float coarseSemitones = 0.0f; ///< Basic Shapes: whole semitones either side of the note, as a real number
	float fineCents = 0.0f;
	float level = 0.0f;
	/// THE RIGHT EAR'S LEVEL, or negative (the default) for the same as `level`: a slot whose ears are given different levels is mixed into the left ear at `level` and into the right at this, on top of its parts' pans and
	/// the master. The signal a receiver reads is taken before either, so a receiver hears the same whatever the ears' levels. A call that is mono keeps the left level.
	float levelRight = -1.0f;
	float phaseTurns = 0.0f; ///< where the cycle starts at a note-on
	float color = 0.9f;      ///< Noise: 0..1, which sets the one-pole's corner from 100 Hz to 20 kHz
	int octave = -1;         ///< Sub: octaves from the note, 0, -1 or -2
	const TableSet* table = nullptr; ///< Table: the frames to read (null: the slot is silent, its phase still moves)
	float position = 0.0f;           ///< Table: 0..1 along the frames; with one frame it does nothing
	uint64_t tableSerial = 0;         ///< Table: the set's build serial, so a different set at a reused address is a different control
	/// SAMPLE: the audio, its build serial (a different sample at a reused address is a different control), the frames it plays (`sampleStart` .. `sampleEnd`, in file frames; an end at or before the
	/// start is the file's end), the loop below (with none it plays once and is silent past the end, its phase still moving), and the root key it plays at its own speed on (MIDI note number).
	SampleView sample {};
	uint64_t sampleSerial = 0;
	double sampleStart = 0.0;
	double sampleEnd = 0.0;
	float sampleRootKey = 60.0f;
	/// SAMPLE: Gated plays while the voice lives and ignores the key (every patch's sound so far); One-shot holds the voice past the key until the read has run off the region and its tail has rung out
	/// (`sampleHolding`). Read by the region (`sampleRegionRead`); the FM Source's Play control.
	SamplePlay samplePlay = SamplePlay::Gated;
	/// THE LOOP'S MODE AND POINTS (shares of the note's latched Start .. the live End: 0 and 1 are the whole region, the loop the Loop switch played), the seam
	/// crossfade (share of the loop, 0..0.5), the fades (file frames; a negative fade out is today's 2 ms end fade), the speed (signed: below 0 reads backwards; 0 holds the read still) and Reverse
	/// (the read's direction is the speed's sign turned round by it), and Key Follow (0..1: how far the slot's pitch follows the note for the read; 1 is today's). START is latched at the note-on;
	/// End, the loop points, the crossfade, the fades, the direction and the speed are LIVE (a geometry change is rebased: `sampleRebase`).
	SampleLoop sampleLoopMode = SampleLoop::Off;
	double sampleLoopStart = 0.0; ///< a SHARE (0..1) of the note's latched Start .. the live End, not file frames: 0 is the Start
	double sampleLoopEnd = 1.0;   ///< a SHARE of the same span: 1 is the region's end (End, or the file's end where End is at or before the Start)
	double sampleCrossfade = 0.0;
	double sampleFadeIn = 0.0;
	double sampleFadeOut = -1.0;
	double sampleSpeed = 1.0;
	bool sampleReverse = false;
	float sampleKeyFollow = 1.0f;
	int parts = 1;                    ///< THE PART COUNT: how many detuned copies of the slot play (read at a note's start). The kernel renders one whatever this says, until the parts are built; a count of 1 is the slot as it was
	float detuneCents = 0.0f;         ///< Parts: the whole fan's width in cents (the lowest part is half of it below the note, the highest half above)
	float spread = 0.0f;              ///< Parts: 0..1, how far the parts are panned apart (the synth's own stack law)
	bool frameNormalize = false;      ///< Table: multiply by the frames' levelling gain (`TableSet::frameGain`), crossfaded with Position as the frames are; after the fundamental is removed, before the warp gain
	bool removeFundamental = false;   ///< Table: take the first harmonic out of what the table plays, at every Position (read from the target controls at each call, not ramped)
	/// THE RIGHT EAR'S OWN VALUES of the controls that make a slot render twice, one pass for each ear; every one unset (the defaults) is the same as the left's. `shapes` is the shape mix of a Basic slot, `position` a
	/// Table's place along its frames, `warpAmount` the two warps' amounts (their types and variation are the slot's, shared). A slot with any of them different from the left's is ear-dependent: its ears differ, and so do
	/// the ears of whatever takes from it. A mono call keeps the left values.
	struct RightEar {
		bool shapesSet = false;
		ShapesMix shapes {};
		float position = -1.0f;
		std::array<float, 2> warpAmount { -1.0f, -1.0f };

		friend bool operator==(const RightEar&, const RightEar&) = default;
	};
	RightEar right {};
	/// THE TWO PHASE WARPS (Basic, Table and Sub; Noise ignores them): the first bends the read phase, the second bends what the first made; the routed phase modulation is added after both.
	std::array<PhaseWarpSpec, 2> warp {};

	friend bool operator==(const SlotControls&, const SlotControls&) = default;
};

/// WHAT ONE LATER SLOT DOES TO AN EARLIER ONE: FM as an index in cycles (a phase offset of that many cycles at full modulator level), AM and ring as amounts 0..1.
struct Route {
	float fm = 0.0f;
	float am = 0.0f;
	float ring = 0.0f;

	friend bool operator==(const Route&, const Route&) = default;
};

/// THE ROUTING CELL of receiving slot `to` taking from the later slot `from`: A from B, C, D are 0..2, B from C, D are 3..4, C from D is 5.
constexpr int routeIndex(int to, int from) { return to == 0 ? from - 1 : to == 1 ? 3 + (from - 2) : 5; }

struct Controls {
	std::array<SlotControls, kSlots> slot {};
	std::array<Route, kRoutes> route {};
	float master = 1.0f;
	/// STEREO FM POLARITY, 0..1: the right ear's modulator polarity is 1 - 2 width (the left's is +1), so at 0 the ears agree and at 1 they are opposed.
	float width = 0.0f;
	/// Round each Basic Shapes slot's pitch to the nearest whole harmonic ratio.
	bool snap = false;

	/// AS THE ENGINE SOUNDED BEFORE SLOTS HAD KINDS: A and B Basic Shapes (A in the mix), C Noise, D a Sub, the last two silent.
	Controls() {
		slot[0].kind = Kind::Basic;
		slot[0].shapes = { 1.0f, 0.0f, 0.0f, 0.0f };
		slot[0].level = 1.0f;
		slot[1].kind = Kind::Basic;
		slot[1].shapes = { 1.0f, 0.0f, 0.0f, 0.0f };
		slot[2].kind = Kind::Noise;
		slot[3].kind = Kind::Sub;
	}

	friend bool operator==(const Controls&, const Controls&) = default;
};

/// THE NEAREST WHOLE HARMONIC RATIO, in semitones: 12 log2(k) for the whole numbers k, and the same below 0 (the ratios 1/k), nearest in semitones.
double snapSemitones(double semitones);

/// TEST ONLY: which applied value `Voice::traceForTest` records (`index` is a route cell for the three routes, a slot for the others).
enum class Probe : uint8_t { RouteFm, RouteAm, RouteRing, Master, Width, Level, Ratio, Saw, Position, WarpVar0, WarpVar1 };

class Voice {
public:
	/// TEST ONLY: from here on, the value of `what` AS APPLIED at each host sample rendered is appended to `out` (null stops).
	/// TEST ONLY: one read of a Sample slot (left ear): the travel, the routed modulation's move in frames, the frame read, and the region's start as the read made it sane.
	struct SampleReadTrace {
		double travel = 0.0;
		double moved = 0.0;
		double frame = 0.0;
		double start = 0.0;
		/// STEP (iii) API, for the continuity cases: the unmodulated head (`sampleHeadAt` of the travel: its frame and which way it moves), the seam's partner and both weights, and the fades' gain.
		SampleHead head {};
		double partner = 0.0;
		float weight = 1.0f;
		float partnerWeight = 0.0f;
		float gain = 1.0f;
	};
	/// TEST ONLY: from here on each read of slot `slot`'s sample is appended to `out` while it has room reserved (null stops); nothing is allocated on the road.
	void traceSampleReadsForTest(int slot, std::vector<SampleReadTrace>* out) {
		sampleTraceSlot_ = slot;
		sampleTrace_ = out;
	}
	void traceForTest(Probe what, int index, std::vector<float>* out) {
		probe_ = what;
		probeIndex_ = index;
		trace_ = out;
	}
	void setSampleRate(double hostRate);
	/// Back to silence: phases to their start, the noise to its seed, the decimators cleared, the controls taken as they stand.
	void reset();
	/// A NOTE STARTS at `hz`: phases to each slot's own start (`phaseTurns`), each noise slot's stream to one derived from `seed` and its place, the controls taken whole (no ramp).
	void noteOn(double hz, uint32_t seed);
	/// A HELD NOTE'S NEW PITCH (glide, bend, a legato note: this is the whole of legato): the phases and a Sample slot's read go on from where they are. THE LATCH IS TAKEN AT A NOTE-ON, NEVER AT
	/// A PITCH CHANGE.
	void setFrequency(double hz) { noteHz_ = hz; }
	/// TEST ONLY: the note frequency every ratio slot runs at now.
	[[nodiscard]] double noteHzForTest() const noexcept { return noteHz_; }
	/// THE KEY IS RELEASED: each Sample slot latches the travel it has reached (`SampleGate`), which a One-shot read follows from then on (Gated ignores it). Once per note; a second call changes nothing.
	void release();
	/// A RETRIGGER AND A STEAL are a `noteOn`: the Start is latched again and the read restarts from it. `noteOn` is the only latch.
	/// **THE SAMPLE GEOMETRY'S REBASE**, made inside `setControls` and at a re-latch: when a Sample slot's region geometry changes under a sounding note (`sampleGeometryDiffers`: End, a loop
	/// point, the loop mode, the direction), the slot's travel BIAS and its latched key are moved by `sampleRebase`, so the head does not jump. The bias is in the travel's
	/// fixed point (`kSampleTravelUnit`), added to the travel the steps make: the read is `sampleRegionRead(travel + bias, ...)`, and an idle skip still adds whole steps only.
	/// A sample swapped under the note keeps its travel, bias and latch (the region is clamped to the new file). AUDIO THREAD, no allocation.
	/// TEST ONLY: a slot's head as the read stands (`sampleHeadAt` of the biased travel), its bias, and the travel the steps alone have made (units of `kSampleTravelUnit`).
	/// **EACH PART OF A STACKED SAMPLE SLOT HAS ITS OWN TRAVEL, BIAS AND RELEASE LATCH** (the slot's region, latched Start and release flag are shared): the `part` argument names it, and the call without one means part 0.
	[[nodiscard]] SampleHead sampleHeadForTest(int slot) const { return samplePartHeadForTest(slot, 0); }
	[[nodiscard]] SampleHead samplePartHeadForTest(int slot, int part) const;
	[[nodiscard]] int64_t sampleBiasForTest(int slot, int part = 0) const { return sampleBias_[static_cast<size_t>(slot)][static_cast<size_t>(part)]; }
	[[nodiscard]] uint64_t sampleStepsForTest(int slot, int part = 0) const { return sampleTravel_[static_cast<size_t>(slot)][static_cast<size_t>(part)]; }
	/// **A ONE-SHOT SAMPLE STILL SOUNDS IN THIS VOICE**: some Sample slot in One-shot has not run off its region, or ran off it fewer than `kSilentTail` host samples ago (its tail is still in the
	/// decimators), whatever its frames are (a leading silence holds as the rest does). False with no One-shot slot, and for an all-zero file (`SampleView::peak`, stamped at the file's build). A Sample slot that has run off is out of the mix, so with no other slot sounding the voice's output is then exactly zero. AUDIO THREAD.
	[[nodiscard]] bool sampleHolding() const noexcept;
	/// **THE SAMPLE KIND HAS NOTHING MORE TO SAY**: every Sample slot has no sample, or has run off (or faded out) and its tail has rung out. False with no Sample slot. AUDIO THREAD.
	[[nodiscard]] bool sampleQuiet() const noexcept;
	/// TEST ONLY: switch the edge warps' band-limited residual off (the one-sample delay they run with stays), to measure what it buys.
	void setEdgeStepForTest(bool on) { edgeStep_ = on; }
	/// TEST ONLY: start every part of a slot at the same phase (the parts are normally spread), so a stack of equal parts can be told from one part.
	void setPartsAlignedForTest(bool on) { alignPartsForTest_ = on; }
	/// TEST ONLY: how many parts slot `slot` plays this note.
	[[nodiscard]] int partsForTest(int slot) const { return partCount_[static_cast<size_t>(slot)]; }
	/// THE CONTROLS TO REACH, ramped in (see above). The same controls again change nothing: a ramp under way goes on.
	void setControls(const Controls& c);

	/// `n` host samples (a multiple of 4, at most kMaxHost) of the mono signal. THE RIGHT EAR IS NOT RENDERED here.
	void renderMono(float* out, int n);
	/// `n` host samples of both ears.
	void renderStereo(float* left, float* right, int n);

	/// TEST ONLY: a slot's mip as the last render chose it, the scale the 70 kHz cap put on the FM indices into it (1 = none), its pitch ratio against the note as it now stands (snap included),
	/// and whether the last render rendered it at all.
	[[nodiscard]] int mipForTest(int slot) const { return lastMip_[static_cast<size_t>(slot)]; }
	[[nodiscard]] float fmScaleForTest(int slot) const { return lastFmScale_[static_cast<size_t>(slot)]; }
	[[nodiscard]] float ratioForTest(int slot) const { return to_.s[static_cast<size_t>(slot)].ratio; }
	[[nodiscard]] bool renderedForTest(int slot) const { return lastLive_[static_cast<size_t>(slot)]; }
	/// A SAMPLE SLOT'S READ, in file frames since its start (the phase in periods at the root, unwrapped).
	[[nodiscard]] double samplePosForTest(int slot, int part = 0) const { return static_cast<double>(sampleTravelOf(static_cast<size_t>(slot), static_cast<size_t>(part))) * kSampleTravelUnit; }
	/// TEST ONLY: the Start a Sample slot's note latched (file frames), and whether its read has run off its region.
	[[nodiscard]] double sampleStartForTest(int slot) const { return sampleStartAt_[static_cast<size_t>(slot)]; }
	[[nodiscard]] bool sampleDoneForTest(int slot) const { return sampleDoneHost_[static_cast<size_t>(slot)] >= 0; }
	/// TEST ONLY: whether a Sample slot's key has been released this note, and the travel it latched at the release (file frames).
	[[nodiscard]] bool sampleReleasedForTest(int slot) const { return sampleReleased_[static_cast<size_t>(slot)]; }
	[[nodiscard]] double sampleReleasedAtForTest(int slot, int part = 0) const { return static_cast<double>(sampleReleasedAt_[static_cast<size_t>(slot)][static_cast<size_t>(part)]) * kSampleTravelUnit; }

	/// **SLOTS DECIMATED APART**: those in `mask` (bit i = slot i) are kept out of the mix and come out as signals of their own (level and master applied), so a chain of devices can process one slot before it is summed.
	/// Their buffers are given per call (`n` host samples each; a slot not rendered, or silent, is written as zeros); the rest of the slots are the mix, as `renderMono`/`renderStereo` give it.
	void setSplit(uint8_t mask) noexcept { splitMask_ = mask; }
	/// **WHAT `slot` HAS ADDED AT ITS LOUDEST** since the last call (level and master applied, read once per host sample, before decimation), for a meter. 0 for a slot that adds nothing.
	[[nodiscard]] float takeSlotPeak(int slot) noexcept { return std::exchange(slotPeak_[static_cast<size_t>(slot)], 0.0f); }
	/// WHERE THE SLOTS KEPT APART GO, for a call in stages (`renderSplit*` set them themselves). `slotRight` may be null (mono).
	void setSplitOutputs(float* const slotLeft[kSlots], float* const slotRight[kSlots]);
	void renderSplitMono(float* mix, float* const slotOut[kSlots], int n);
	void renderSplitStereo(float* left, float* right, float* const slotLeft[kSlots], float* const slotRight[kSlots], int n);

	/// **ONE CALL IN STAGES.** `renderMono`/`renderStereo`/`renderSplit*` are `beginCall`, `renderSlots(kSlots - 1, 0)` and `endCall`. A caller that must do something between slots (run a lane's devices on a
	/// slot that a later slot takes from) renders the slots in stages: `beginCall` once (the ramp, the masks, the mips: what is per call), `renderSlots(hi, lo)` as often as it likes over ranges that
	/// together go from the highest slot down to 0, each slot once and in that order, then `endCall` once (the decimation and the silent tail). The result is the call's, to the bit, however the slots were staged.
	/// `beginCall` returns false for a call of fewer than four host samples (nothing then is rendered, and the other two do nothing). `n` is cut to a multiple of four, at most `kMaxHost`.
	bool beginCall(float* left, float* right, int n, bool stereo, bool split);
	void renderSlots(int hi, int lo);
	void endCall();

	/// **A MODULATOR FROM OUTSIDE.** Slots in `mask` take their signal from the caller, not from the kernel: the caller's finished output of that slot (a lane's devices after it), at the inner rate.
	/// Such a slot is used when a used slot takes from it, is never rendered here, and is read before any buffer of the kernel's own. Set it between calls, not during one.
	/// GIVE IT A KIND OTHER THAN Off (Basic at Level 0 will do): the routes from an Off slot are dropped when the controls are taken.
	void setExternalSenders(uint8_t mask) noexcept { extMask_ = mask; }
	/// Between `beginCall` and the `renderSlots` that reach a receiver of `slot`: its signal for this call, `4 n` samples (`n` as `beginCall` cut it), one channel for both ears. The pointer is read until `endCall`.
	/// THE SLOPE BOUND stands in for the sender's frequency in the receivers' mip and 70 kHz scale: deviation = FM index x the most the signal moves in one inner step x the inner rate.
	/// It must not depend on how the host cut its blocks, so it is measured over WINDOWS of `kExtWindow` host samples counted from the voice's own start (a call never straddles one: `beginCall`
	/// cuts it at the edge, and `hostRoomInWindow` says how many samples are left), and the bound in force for a window is the LARGEST STEP OF THE WINDOW BEFORE IT, whole. So it lags the signal by
	/// one window (32 host samples, 0.67 ms at 48 kHz) and is zero for the first window of a note; in return every call inside a window, however short, uses the same bound.
	void setExternal(int slot, const float* m4x);
	static constexpr int kExtWindow = 32;
	[[nodiscard]] int hostRoomInWindow() const noexcept { return kExtWindow - windowPos_; }
	/// TEST ONLY: the most the external signal of `slot` moved in one inner step this call, and the deviation (Hz) the last call took for the receiver `slot`'s mip and scale.
	[[nodiscard]] float externalSlopeForTest(int slot) const { return call_.extSlope[static_cast<size_t>(slot)]; }
	[[nodiscard]] double deviationForTest(int slot) const { return lastDeviation_[static_cast<size_t>(slot)]; }

	/// **A SLOT KEPT APART, TAKEN WHILE THE CALL RUNS**: after `renderSlots` has rendered `slot` (in the split mask), its decimated signal is written to its split output now, so a caller can run devices on it before the slots
	/// below are rendered (a slot from outside that is also kept apart: the caller's devices make its modulator). `endCall` does the same for every slot not taken. A slot in `setExternalSenders` is rendered
	/// by the kernel only if it is also kept apart.
	void finishSlot(int slot);

private:
	void decimateApart(size_t slot);
	void adoptLeftHistory();
	void refreshReceiver(int to);
	/// THE MOST A SLOT'S TWO PHASE WARPS CAN SPEED ITS READ (their `speedUp`s multiplied), over the controls it ramps between; 1 where it has none.
	[[nodiscard]] double warpSpeed(size_t slot, bool steady, bool right = false) const;
	void resetExternal();
	struct SlotLive {
		Kind kind = Kind::Off;
		ShapesWeights w {};
		float level = 0.0f;
		float ratio = 1.0f; ///< the slot's own pitch against the note
		float noiseCoef = 1.0f; ///< the one-pole's coefficient at the inner rate
		float noiseGain = 1.0f;
		float position = 0.0f; ///< Table: 0..1, ramped with the other controls
	};
	/// ONE SLOT'S TWO PHASE WARPS as ramped (kept beside `SlotLive`, not in it, so the slot loop's own record is the size it was): the type is the target's (a type is not blended), the amount and variation are.
	struct WarpLive {
		std::array<fmwarp::PhaseWarp, 2> type {};
		std::array<float, 2> amount {};
		std::array<float, 2> var {};
	};
	/// ONE SLOT'S PARTS' CONTROLS as ramped: the detune and the spread (the count is read at a note's start).
	struct PartLive {
		float detune = 0.0f;
		float spread = 0.0f;
	};
	struct EarLive {
		ShapesWeights w {};
		float position = 0.0f;
		std::array<float, 2> amount {};
	};
	struct Live {
		std::array<SlotLive, kSlots> s {};
		std::array<Route, kRoutes> route {};
		float master = 1.0f;
		float width = 0.0f;
		/// WHICH THINGS ARE NONZERO, as bit sets (bit r: route cell r has FM, or AM or ring; bit i: slot i is in the mix), so a call reads a few bytes and not the controls.
		uint8_t fmMask = 0, arMask = 0, levelMask = 0;
		bool wide = false;
		std::array<WarpLive, kSlots> warp {}; // last, so every other member keeps its place
		std::array<PartLive, kSlots> part {};
		/// THE RIGHT EAR'S OWN SHAPE WEIGHTS, POSITION AND WARP AMOUNTS as ramped (the left's where unset), and which slots have any that differ from the left's (bit i), so a call reads a byte and not the controls.
		std::array<EarLive, kSlots> earR {};
		uint8_t rrMask = 0;
		/// THE RIGHT EAR'S LEVEL of each slot, as ramped (`levelR[i] == s[i].level` for a slot whose ears agree), and which slots' ears have different levels (bit i), so a call reads a byte and not the controls.
		std::array<float, kSlots> levelR {};
		uint8_t earMask = 0;
	};
	[[nodiscard]] Live liveOf(const Controls& c) const;
	void render(float* left, float* right, int n, bool stereo, bool split = false);
	/// WHAT ONE CALL KEEPS BETWEEN ITS STAGES: its size and masks, what each slot is this call, and the buffers the slots render into (members, so a call in stages and the voice itself allocate nothing).
	struct CallState {
		bool active = false;
		bool stereo = false;
		bool wide = false;
		bool steady = true;
		int n = 0;
		int inner = 0;
		uint8_t splitMask = 0;
		uint8_t fmMask = 0;
		uint8_t arMask = 0;
		uint8_t earMask = 0; // the slots whose ears have different levels
		uint8_t rrMask = 0;  // the slots whose ears are rendered apart (their own shape weights, position or warp amounts)
		float* left = nullptr;
		float* right = nullptr;
		std::array<Kind, kSlots> kind {};
		std::array<bool, kSlots> used {};
		std::array<bool, kSlots> source {};
		std::array<bool, kSlots> dep {};
		std::array<float, kSlots> scale { 1.0f, 1.0f, 1.0f, 1.0f };
		std::array<int, kSlots> mip {};
		uint8_t extMask = 0;
		uint8_t apartDone = 0; // the slots kept apart whose signal `finishSlot` has already decimated
		/// THE RIGHT EAR'S OWN PLAN where a slot's ears are rendered apart: its senders' frequencies, the index scale and the mip it reads, so each ear is the render a slot of that ear's values would make.
		std::array<double, kSlots> freqHzR {};
		std::array<double, kSlots> devBaseR {};
		std::array<float, kSlots> scaleR { 1.0f, 1.0f, 1.0f, 1.0f };
		std::array<int, kSlots> mipR {};
		std::array<double, kSlots> freqHz {};
		std::array<double, kSlots> devBase {}; // the deviation from the slots rendered here, Hz
		std::array<const float*, kSlots> extPtr {};
		std::array<float, kSlots> extSlope {};
		alignas(16) std::array<std::array<std::array<float, kMaxInner>, 2>, kSlots> buf {}; // [slot][ear]
		alignas(16) std::array<float, kMaxInner> mixL {}, mixR {};
		alignas(16) std::array<std::array<float, kMaxInner>, kSlots> slotMixL {}, slotMixR {};
	};
	CallState call_;
	uint8_t splitMask_ = 0;
	uint8_t extMask_ = 0;
	/// THE EDGE WARPS' ONE CARRIED SAMPLE per slot and ear: they run one inner sample behind, so the residual of an edge that falls on a call's first sample can still reach the sample before it.
	std::array<std::array<float, 2>, kSlots> edgePend_ {};
	std::array<std::array<bool, 2>, kSlots> edgeValid_ {};
	/// THE SAME PER PART for a stacked slot: each part runs behind by one inner sample on its own (its edges are its own).
	std::array<std::array<std::array<float, kMaxParts>, 2>, kSlots> edgePendP_ {};
	std::array<std::array<std::array<bool, kMaxParts>, 2>, kSlots> edgeValidP_ {};
	/// **THE PLAYED-SAMPLE FUNDAMENTAL ESTIMATOR** (Remove Fundamental on a Table slot with a warp that acts): per slot, ear and part, the running sums of the played sample against the master phase's cosine and sine over
	/// the cycle in progress, the last few cycles' sums, and the estimate in force (what is subtracted). The estimate takes as many cycles back as about 1024 inner samples are (one below about 190 Hz, up to
	/// eight); the first cycles use a seed (one 64-point projection of the slot's own read). All doubles, plain memory, reset at a note's start.
	static constexpr int kRfRing = 8;
	struct RfEstimator {
		double sa = 0.0, sb = 0.0;             ///< sums over the cycle in progress
		double n = 0.0;                        ///< its samples
		double curA = 0.0, curB = 0.0;         ///< the estimate in force: subtracted as curA cos + curB sin at the master phase
		double lastP = 0.0;                    ///< the master phase of the last sample, to see the wrap
		double pendP = 0.0;                    ///< the master phase of the sample an edge slot holds back
		std::array<double, kRfRing> ringA {}, ringB {}, ringN {};
		int head = 0, count = 0;
		bool seeded = false, started = false, haveLast = false;
		uint64_t key = 0;                      ///< the table's build serial the seed was taken for
	};
	std::array<std::array<std::array<RfEstimator, kMaxParts>, 2>, kSlots> rf_ {};
	bool edgeStep_ = true;
	std::array<float, kSlots> extLast_ {}; // the last inner sample of each external signal, so the slope is measured across calls
	std::array<float, kSlots> extWindowMax_ {}; // the largest step so far in the window under way
	std::array<float, kSlots> extBound_ {};     // the largest step of the window before: the bound in force
	int windowPos_ = 0;                         // host samples into the window
	std::array<double, kSlots> lastDeviation_ {};
	std::array<float, kSlots> slotPeak_ {};
	std::array<float*, kSlots> splitOutL_ {};
	std::array<float*, kSlots> splitOutR_ {};
	std::array<Halfband4x, kSlots> decSlotL_ {};
	std::array<Halfband4x, kSlots> decSlotR_ {};
	std::array<int, kSlots> slotSilentHost_ {};

	double hostRate_ = 48000.0;
	double innerRate_ = 192000.0;
	double noteHz_ = 440.0;
	Controls target_ {};
	std::vector<float>* trace_ = nullptr;
	std::vector<SampleReadTrace>* sampleTrace_ = nullptr; ///< test only (null in the plugin)
	int sampleTraceSlot_ = -1;
	Probe probe_ = Probe::RouteFm;
	int probeIndex_ = 0;
	Live from_ {};
	Live to_ {};
	std::array<Live, kMaxHost> live_ {}; // the controls at each host sample of a call while a ramp runs (built only then)
	int rampDone_ = kRampHost; ///< host samples of the ramp already rendered
	int rampLength_ = kRampHost;
	int sinceChange_ = 0; ///< host samples rendered since the last change was taken (held at kRampMaxHost)
	/// THE PHASES ARE FIXED POINT (2^64 per cycle): adding is exact and associative, so an idle slot can skip any number of samples in one add and be where it would have been however the calls were cut.
	std::array<uint64_t, kSlots> phase_ {};
	/// THE PARTS OF A SLOT: how many (taken at a note's start; 1 for a slot that has none or is Noise), and the phases of parts 1.. (part 0's is `phase_`).
	std::array<int, kSlots> partCount_ { 1, 1, 1, 1 };
	std::array<std::array<uint64_t, kMaxParts>, kSlots> partPhase_ {};
	bool alignPartsForTest_ = false;
	/// THE NOISE IS A FUNCTION OF A SEED AND THE SAMPLE COUNT (not a running generator): an idle noise slot only counts.
	std::array<uint64_t, kSlots> noiseSeed_ {};
	std::array<uint64_t, kSlots> noiseCount_ {};
	/// A SAMPLE SLOT'S TRAVEL, in file frames since its start (the slot's phase in periods at the root, unwrapped), FIXED POINT (`kSampleTravelUnit` a unit): set to 0 at a note's start, moved by the same
	/// steps as the phase, the idle ones included. Adding is exact and associative, so an idle skip of any length lands where a rendered run lands, however the calls were cut.
	/// ONE TRAVEL PER PART (a stacked slot's parts read the file at their own detuned speeds, each from the play point at a note-on).
	std::array<std::array<uint64_t, kMaxParts>, kSlots> sampleTravel_ {};
	/// THE NOTE'S LATCHED START (file frames): the slot's Start as it stood at the note's first rendered sample (`sampleLatchPending_`); a Start moved mid-note moves the next note.
	std::array<double, kSlots> sampleStartAt_ {};
	bool sampleLatchPending_ = true;
	/// THE BIAS THE REBASES HAVE ADDED to each Sample slot's travel (units of `kSampleTravelUnit`, signed): the read is at `sampleTravel_ + sampleBias_`.
	std::array<std::array<int64_t, kMaxParts>, kSlots> sampleBias_ {};
	/// THE KEY AS EACH SAMPLE SLOT LATCHED IT (`release`), its `releasedAt` in the travel's fixed point (rebased with the bias).
	std::array<bool, kSlots> sampleReleased_ {};
	std::array<std::array<uint64_t, kMaxParts>, kSlots> sampleReleasedAt_ {};
	/// THE REGION EACH SAMPLE SLOT LAST READ UNDER: a change of its geometry is rebased against it.
	std::array<SampleRegion, kSlots> sampleRegion_ {};
	std::array<bool, kSlots> sampleRegionValid_ {};
	std::array<uint64_t, kSlots> sampleRegionSerial_ {}; ///< the sample's serial the region was last read under: a swap is no geometry change
	/// A SAMPLE SLOT'S READ POSITION, the steps plus the bias (units of `kSampleTravelUnit`), and its key as `sampleRegionRead` takes it.
	[[nodiscard]] uint64_t sampleTravelOf(size_t slot, size_t part = 0) const noexcept { return sampleTravel_[slot][part] + static_cast<uint64_t>(sampleBias_[slot][part]); }
	[[nodiscard]] SampleGate sampleGateOf(size_t slot, size_t part = 0) const noexcept;
	/// THE SLOT'S REGION FOR THIS CALL from the controls and its latched Start; a geometry change under the sounding note is rebased (`sampleRebase`) into the bias and the key.
	void refreshSampleRegion(size_t slot);
	/// HOST SAMPLES SINCE A SAMPLE SLOT RAN OFF ITS REGION (-1: it has not; Gated or One-shot). IT STAYS RUN OFF UNTIL THE NEXT `noteOn`: a swap, the loop turned on, End moved past the head
	/// do not bring it back (a rebase that leaves a free read past the edge sets it too): from then it is out of the mix, and `sampleHolding` lets a One-shot's
	/// voice go once its tail has rung out.
	std::array<int, kSlots> sampleDoneHost_ { -1, -1, -1, -1 };
	/// A READ HELD STILL (Speed 0) AT THE RELEASE fades out in host time: host samples into the fade (-1: none) and its length; latched at the release.
	std::array<int, kSlots> sampleHaltHost_ { -1, -1, -1, -1 };
	std::array<int, kSlots> sampleHaltLength_ {};
	void advanceSampleHalt(size_t slot, int n);
	/// THE FRAMES SLOT `slot`'S READ ADVANCES A HOST SAMPLE NOW (signed by the speed), the test of a held-still read at the release.
	[[nodiscard]] double sampleAdvancePerHost(size_t slot) const;
	/// A SAMPLE SLOT WHOSE TRAVEL HAS RUN OFF ITS REGION is marked so (`sampleDoneHost_` from -1 to 0), rendered or idle.
	void noteSampleRunOff(size_t slot);
	std::array<float, kSlots> noiseState_ {};
	Halfband4x decL_ {};
	Halfband4x decR_ {};
	std::array<int, kSlots> lastMip_ {};
	std::array<float, kSlots> lastFmScale_ { 1.0f, 1.0f, 1.0f, 1.0f };
	std::array<bool, kSlots> lastLive_ {};
	/// The right ear's decimator has not run since the left's last mono call: it adopts the left's history, so a width turned up mid-note is click-free.
	bool rightStale_ = true;
	/// HOST SAMPLES SINCE A SLOT LAST WAS IN THE MIX (nothing used, so the mixes are zero): once the decimators' tail has rung out (`kSilentTail`) the output is exact zero and they are
	/// cleared, so a voice with nothing to say is exactly silent ("done" is decided by the output) and costs no decimation.
	int silentHost_ = 0;
	bool decimatorsCleared_ = false;
};

} // namespace feathers::fmx