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

#include "fx/dyn/meter_ramp.h"
#include "fx/murmuration/murmuration_types.h"
#include "fx/note_onsets.h"
#include "mod/trig.h"

#include <array>
#include <cstdint>
#include <vector>

namespace feathers::fx::murmuration {

/// ONE MURMURATION: the buffer, the flock and its grains or taps, and the predator. What the numbers MEAN is
/// `murmuration_types.h`, each piece a pure function; this is the render around them.
///
/// THE RENDER IS ONE SAMPLE AT A TIME and the flock moves on a fixed grid of kTickSamples counted from the last
/// reset, so a host that cuts a block anywhere gets the same bits. The buffer is the one allocation, made in
/// `prepare` from kBufferSeconds — never from a setting, which can move on the audio thread.
class Murmuration {
public:
	/// ALLOCATE. Activate-time only: the buffer, sized from kBufferSeconds. Then `reset`.
	void prepare(double sampleRate);

	/// AS IF JUST SWITCHED ON: the buffer silent, the random stream re-seeded from Seed, the birds back at their
	/// seeded starting places and still, the detector at rest, the tick grid at zero.
	void reset() noexcept;

	/// THE ROW ARRIVES. A new Seed re-seeds the flock at once (it is a different flock); a new Flock size or Mode lays
	/// the birds' grains or taps out again at the next sample. Everything else is read as it is played.
	void setTarget(const Settings& settings) noexcept;
	[[nodiscard]] const Settings& target() const noexcept { return target_; }

	void processStereo(float* left, float* right, int frames) noexcept;
	/// THE STEREO ROAD'S LEFT CHANNEL — the house contract (CLAUDE.md).
	void processMono(float* mono, int frames) noexcept;

	/// WHERE THE FLOCK IS PUBLISHED once a block (`Reading`), for the card's picture. A null `publish` publishes nothing.
	void setReadingsSink(const device::ReadingsSink& sink) noexcept { sink_ = sink; }
	/// THE NOTES' ROAD (`fx/note_onsets.h`), Marble Run's: the block's events, queued only while Notes is on, and where
	/// the next call starts in its tick.
	void queueNotes(const device::NoteEvent* in, size_t count) noexcept {
		if (target_.notes) {
			notes_.queue(in, count);
		}
	}
	void setTickPhase(int phase) noexcept { notes_.setTickPhase(phase); }
	/// THE PLAYED NOTE, for Twin Key: latched while a key is held, so the twins keep the last note after the release.
	void setNoteContext(const device::NoteContext& note) noexcept {
		if (note.gate && std::isfinite(note.pitchSemitones)) {
			noteSemitones_ = static_cast<double>(note.pitchSemitones);
		}
	}
	/// THE HOST'S TEMPO, for a synced loop step. Held, read per block.
	void setTransportClock(const device::TransportClock& clock) noexcept { secondsPerBeat_ = clock.secondsPerBeat; }

	/// **WHETHER SOUND IS STILL IN HERE THAT WILL COME OUT WITH NO NEW INPUT** (`AudioOps::holdsTail`): anything
	/// non-zero written into the buffer or the recirculation line within their length, so a bird may yet read it — or,
	/// under Roost, anything the frozen buffer holds. False again once it has all played out; no timeout.
	[[nodiscard]] bool holdsTail() const noexcept {
		return sinceSound_ < static_cast<uint64_t>(bufL_.size() + loopLineL_.size());
	}

	struct Bird {
		std::array<float, 3> pos {}; ///< across (pan), height (pitch), depth (delay), each -1..1
		std::array<float, 3> vel {};
	};

	//----------------------------------------------------------------------------------------------//
	// TEST SEAMS — a claim about a value cannot be inferred from a rendered buffer.                  //
	//----------------------------------------------------------------------------------------------//

	[[nodiscard]] const std::array<Bird, kMaxBirds>& birdsForTest() const noexcept { return birds_; }
	[[nodiscard]] int birdCount() const noexcept { return birdCount_; }
	/// HOW MANY HITS THE PREDATOR HAS DETECTED since the last reset.
	[[nodiscard]] uint64_t hitsForTest() const noexcept { return hits_; }
	/// THE STRIKES THAT WERE NO HIT: the Trig's rises and the notes', and the sample (since reset) of the last.
	[[nodiscard]] uint64_t strikesForTest() const noexcept { return strikes_; }
	[[nodiscard]] uint64_t lastStrikeAtForTest() const noexcept { return lastStrikeAt_; }
	[[nodiscard]] uint32_t trigFiresForTest() const noexcept { return trigFires_; }
	/// THE LENGTH OF BIRD k's CURRENT GRAIN, in samples.
	[[nodiscard]] int grainLengthForTest(int bird) const noexcept { return grains_[static_cast<size_t>(bird)].length; }
	/// BIRD k's CURRENT GRAIN's pitch ratio.
	[[nodiscard]] double grainRatioForTest(int bird) const noexcept { return grains_[static_cast<size_t>(bird)].ratio; }
	/// BIRD k's TAP: where its read head is (samples behind the newest), and its pan.
	[[nodiscard]] double tapLagForTest(int bird) const noexcept { return taps_[static_cast<size_t>(bird)].lag; }
	/// THE FEEDBACK LINGER IS GIVING right now, and how unsettled the flock was at the last tick.
	[[nodiscard]] double feedbackForTest() const noexcept { return feedback_; }
	[[nodiscard]] float agitationForTest() const noexcept { return agitation_; }
	/// THE LOOP'S MAKE-UP right now (1: the loop keeps what it is asked to on its own).
	[[nodiscard]] double makeupForTest() const noexcept { return makeup_; }
	/// THE LOOP'S STEP IN SAMPLES, and how many passes it has made since the cloud began (the arp's note index).
	[[nodiscard]] size_t loopLengthForTest() const noexcept { return loopLength_; }
	[[nodiscard]] uint64_t passForTest() const noexcept { return pass_; }
	/// BIRD k's LEVEL UNDER MOTION right now (1 with no Tremolo or Flutter).
	[[nodiscard]] double motionLevelForTest(int bird) const noexcept { return motion_[static_cast<size_t>(bird)].to.amp; }
	/// WHETHER HP WET IS IN THE SIGNAL right now.
	[[nodiscard]] bool hpWetOnForTest() const noexcept { return hp_.on(); }
	/// BIRD k's CURRENT GRAIN's bend (octaves) and ratchet.
	[[nodiscard]] double grainBendForTest(int bird) const noexcept { return grains_[static_cast<size_t>(bird)].bend; }
	[[nodiscard]] GrainRatchet grainRatchetForTest(int bird) const noexcept { return grains_[static_cast<size_t>(bird)].ratchet; }
	/// THE LAG BIRD k's CURRENT GRAIN READS AT right now (samples behind the newest), Motion aside.
	[[nodiscard]] double grainLagForTest(int bird) const noexcept { return grainLag(grains_[static_cast<size_t>(bird)]); }
	/// BIRD k's CURRENT GRAIN's heat (drive 0: none).
	[[nodiscard]] const GrainHeat& grainHeatForTest(int bird) const noexcept { return grains_[static_cast<size_t>(bird)].heat; }
	/// BIRD k's TWIN NOTE right now, in Hz (sample rate over its comb's delay), and Twin's amount at the tick's end.
	[[nodiscard]] double twinHzForTest(int bird) const noexcept { return sampleRate_ / twins_[static_cast<size_t>(bird)].delayTo; }
	[[nodiscard]] double twinHzRightForTest(int bird) const noexcept { return sampleRate_ / twins_[static_cast<size_t>(bird)].delayToR; }
	[[nodiscard]] double twinForTest() const noexcept { return twinTo_; }
	/// THIS PASS'S PITCH RATIO round the loop (1: the shifter is out of it).
	[[nodiscard]] double passRatioForTest() const noexcept { return passRatio_; }
	/// HOW ALIKE THE CLOUD'S READS ARE, as measured (1: all the same read).
	[[nodiscard]] double coherenceForTest() const noexcept { return coherence_; }

private:
	/// ONE BIRD'S CURRENT GRAIN: where its read head started (in samples behind the newest sample), how fast it reads,
	/// its pan, its length, and how far through it is.
	struct Grain {
		double startLag = 0.0;
		double ratio = 1.0;
		float gainL = 1.0f;
		float gainR = 1.0f;
		int length = 1;
		int phase = 0;
		bool reversed = false;  ///< played backwards (Reverse): the read head runs into the past
		float x = 0.0f;         ///< its bird's across at the start, for Swirl's moving pan
		double distGain = 1.0; ///< Distance's gain for this grain (its bird's depth at the start)
		double distStep = 1.0; ///< Distance's one-pole step for this grain: 1 is no filter
		GrainHeat heat {};     ///< Harmonics: this grain's own saturator (drive 0: none)
		double bend = 0.0;     ///< Swoop: its pitch's bend over its life, in octaves (0: straight)
		GrainRatchet ratchet {}; ///< Ratchet: its first slice's repeats (1: none)
		/// NEITHER SWOOP NOR RATCHET: the render takes the old expression for its lag, so the device is what it was.
		[[nodiscard]] bool plain() const noexcept { return bend == 0.0 && ratchet.repeats <= 1; }
	};
	int ratchetFade_ = 1; ///< kRatchetFadeSeconds in samples
	/// EACH BIRD'S HEAT DC BLOCKER, per channel: the low end the heated read carries, followed and taken away.
	struct HeatDc {
		double l = 0.0;
		double r = 0.0;
	};
	std::array<HeatDc, kMaxBirds> heatDc_ {};
	std::array<uint32_t, kMaxBirds> grainCount_ {}; ///< grains each bird has started since reset: its heat's index
	std::array<double, kMaxBirds> twinGrainOctaves_ {}; ///< Twin Var: each bird's current grain's retuning of its twin
	double heatDcStep_ = 0.0;
	/// ONE BIRD'S TAP (Taps): a read head and a pan that glide toward where the bird is. IN DOUBLE: a float one-pole
	/// with a 20 ms step stalls ~6e-5 short of its target (the step falls under half an ulp), which left a gathered
	/// flock's taps at 0.99998 rather than unity.
	struct Tap {
		double lag = 0.0;
		double gainL = 1.0;
		double gainR = 1.0;
		double distGain = 1.0;
		double distStep = 1.0;
	};
	/// EACH BIRD'S DISTANCE FILTER, per channel: a one-pole on what the bird reads, running across its grains.
	struct DistanceState {
		double l = 0.0;
		double r = 0.0;
	};

	void processFrames(float* left, float* right, int frames, bool mono) noexcept;
	void seedFlock() noexcept;
	void respace() noexcept;
	void startGrain(int bird) noexcept;
	/// WHERE A GRAIN READS at its present sample (`SWOOP AND RATCHET` in the types header), Motion aside.
	[[nodiscard]] static double grainLag(const Grain& g) noexcept;
	void tick() noexcept;
	void scatter() noexcept;
	void measureAgitation() noexcept;
	void publish() noexcept;
	[[nodiscard]] float readAt(const std::vector<float>& buf, double lag) const noexcept;
	/// THE LOOP LINE'S READ: plain at the step's delay when the pass is unshifted, through the two-head shifter else.
	[[nodiscard]] double loopRead(const std::vector<float>& line) const noexcept;
	[[nodiscard]] double lineAt(const std::vector<float>& line, double lag) const noexcept;
	[[nodiscard]] float nextUniform() noexcept; ///< -1..1

	Settings target_ {};
	double sampleRate_ = 48000.0;

	std::vector<float> bufL_;
	std::vector<float> bufR_;
	size_t writeHead_ = 0; ///< where the next input sample goes; the newest one is just behind it

	std::array<Bird, kMaxBirds> birds_ {};
	std::array<Grain, kMaxBirds> grains_ {};
	std::array<Tap, kMaxBirds> taps_ {};
	std::array<DistanceState, kMaxBirds> distance_ {};
	/// EACH BIRD'S MOTION: its LFO's phase (cycles), and what the motion does now and at the end of this tick — the render
	/// glides between the two, so a tick's step is never heard.
	struct MotionState {
		double phase = 0.0;
		MotionEffect from {};
		MotionEffect to {};
		double distFrom = 1.0; ///< Glint: the distance one-pole's step at the tick's two ends
		double distTo = 1.0;
		double gainFrom = 1.0;
		double gainTo = 1.0;
		double lagScale = 0.0; ///< Vibrato: samples per lag cycle at this bird's rate
	};
	std::array<MotionState, kMaxBirds> motion_ {};
	bool motionOn_ = false;
	MotionKind motionZone_ = MotionKind::Tremolo;
	/// ONE BIRD'S MOTION AT THIS SAMPLE, glided across the tick: its level, its read head's extra lag, its pan's offset,
	/// and (Glint) its distance filter's step and gain — or the bird's own when Glint is not the motion.
	struct MotionNow {
		double amp = 1.0;
		double lag = 0.0;
		double pan = 0.0;
		bool glint = false;
		double distStep = 1.0;
		double distGain = 1.0;
	};
	[[nodiscard]] MotionNow motionNow(int bird) const noexcept;
	void advanceMotion() noexcept;
	/// EACH BIRD'S TWIN: its comb's delay (samples) at the tick's two ends — the render glides between them, so a turn of
	/// Pitch bends the note rather than stepping it.
	struct TwinState {
		double delayFrom = 2.0;
		double delayTo = 2.0;
		double delayFromR = 2.0; ///< the right twin's, tuned off the left at the extremes (`twinStereoOctaves`)
		double delayToR = 2.0;
	};
	std::array<TwinState, kMaxBirds> twins_ {};
	double twinFrom_ = 0.0; ///< Twin's amount at the tick's two ends
	double twinTo_ = 0.0;
	/// THE TWINS' LINES: kMaxBirds lines of twinLen_ each, per channel, one write head for all. Allocated in `prepare`.
	std::vector<float> twinL_;
	std::vector<float> twinR_;
	size_t twinLen_ = 4;
	size_t twinHead_ = 0;
	size_t twinClear_ = 0; ///< samples still to write as silence after Twin went to 0, so no old ring waits in a line
	void advanceTwin() noexcept;
	/// BIRD k's READ x THROUGH ITS TWIN, at amount t and delay D: the comb's state written, what is heard returned.
	[[nodiscard]] double twinned(std::vector<float>& line, int bird, double x, double t, double delay) noexcept;
	/// HP WET: the house's highpass on the flock (`fx/wet_highpass.h`), latched on the tick.
	void latchHpWet() noexcept;
	fx::WetHighpass hp_ {};
	bool subThru_ = false;
	/// THE CHOSEN ARP FAMILY'S OWN VALUE.
	[[nodiscard]] float arpValueNow() const noexcept {
		return target_.arpValue[static_cast<size_t>(std::clamp(target_.arpKind, 0, static_cast<int>(kArpKinds) - 1))];
	}
	int birdCount_ = 16;
	bool tapsMode_ = false;
	bool respacePending_ = true; ///< lay the grains or taps out at the next processed sample (see processFrames)
	uint64_t sampleCount_ = 0;   ///< samples since reset: the tick grid is read off it
	double tapGlide_ = 1.0;

	/// THE PREDATOR'S STATE: a fast and a slow follower of max(|L|,|R|), whether it is armed, and how long since
	/// its last hit.
	double onsetLowL_ = 0.0; ///< the predator's high-pass: the low end it follows and takes away, per channel
	double onsetLowR_ = 0.0;
	double onsetHighPassStep_ = 1.0;
	float onsetFast_ = 0.0f;
	float onsetSlow_ = 0.0f;
	bool armed_ = true;
	uint64_t sinceHit_ = 0;
	uint64_t hits_ = 0;
	// THE TRIG AND THE NOTES — Marble Run's two roads: the Trig's edge read once a block (the row is resolved once a
	// block, so that is where its edge is), striking on the block's first sample; a note on its own.
	mod::TrigEdge trigEdge_ {};
	uint32_t trigFires_ = 0;
	fx::NoteOnsets notes_ {};
	uint64_t strikes_ = 0;
	uint64_t lastStrikeAt_ = 0;
	float fastUp_ = 1.0f;
	float fastDown_ = 1.0f;
	float slowStep_ = 1.0f;
	float slowFall_ = 1.0f; ///< the slow follower's step DOWN: it follows a decaying hit's tail, not its old peak
	uint64_t minHitSamples_ = 1;

	/// LINGER'S LOOP: how unsettled the flock was at the last tick, the feedback gliding after it, the loop's damping
	/// state per channel, and the last sample's cloud (fed back into the next sample's write).
	/// THE CLOUD'S COHERENCE: the mixed reads' power and the reads' own mean power, followed, and their root ratio.
	double mixPower_ = 0.0;
	double readPower_ = 0.0;
	double coherence_ = 1.0;
	double coherenceStep_ = 1.0;
	/// LINGER'S LIMITER: the fed-back cloud's peak, and its release.
	double loopPeak_ = 0.0;
	double loopRelease_ = 0.0;
	float agitation_ = 0.0f;
	double feedback_ = 0.0;
	double feedbackGlide_ = 1.0;
	double dampStep_ = 1.0;
	double loopL_ = 0.0;
	double loopR_ = 0.0;
	double loopLowL_ = 0.0; ///< the loop's high-pass: what it takes away, followed
	double loopLowR_ = 0.0;
	double loopHighPassStep_ = 0.0;
	/// THE LOOP'S MAKE-UP: this tick's written and returned energy, the written energy's history (one entry a tick, long
	/// enough for the longest pass), the smoothed log of what a pass keeps, and the gain that restores it.
	double tickWritten_ = 0.0;
	double tickReturned_ = 0.0;
	std::vector<double> writtenHistory_;
	size_t historyHead_ = 0;
	double keptLog_ = 0.0;
	double keptStep_ = 1.0;
	double makeup_ = 1.0;
	/// THE RECIRCULATION LINE: the cloud's last kLoopSeconds, per channel, read back kLoopSeconds later into the
	/// buffer's write. Allocated in `prepare`, as the buffer is.
	std::vector<float> loopLineL_;
	std::vector<float> loopLineR_;
	size_t loopHead_ = 0;
	size_t loopLength_ = 1;  ///< the step, in samples: Rate or the synced division, clamped to the line
	size_t loopSince_ = 0;   ///< samples into the current pass
	uint64_t pass_ = 0;      ///< passes made: the arp's note
	double passRatio_ = 1.0; ///< this pass's pitch ratio (1: the shifter is out of the loop)
	double shifterPhase_ = 0.0;
	double shifterWindow_ = 1.0; ///< kShifterWindowSeconds in samples
	double secondsPerBeat_ = 0.0;
	double noteSemitones_ = kTwinNoteBeforeAny; ///< Twin Key's note: the last one held (middle C before any)
	/// SAMPLES SINCE ANYTHING NON-ZERO WAS WRITTEN into the buffer or the line — held still under Roost, where the buffer
	/// is not written and what it holds stays readable. Starts "long ago": a fresh device holds nothing.
	uint64_t sinceSound_ = UINT64_MAX / 2;

	uint32_t rng_ = 1;
	/// THE GRAINS' OWN STREAM (Reverse's draws), seeded with the flock's: drawing from the flock's would move every bird
	/// whenever Reverse changed, and Reverse at 0 draws nothing, so it is the device it was, to the bit.
	uint32_t grainRng_ = 1;
	/// REGEN: its tone filter's low-pass per channel.
	double toneLowL_ = 0.0;
	double toneLowR_ = 0.0;
	double toneStep_ = 1.0;
	dyn::LinearRamp mix_;
	device::ReadingsSink sink_ {};
};

} // namespace feathers::fx::murmuration
