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

#include "dsp/random_events.h"
#include "fx/dyn/meter_ramp.h"
#include "fx/marble/marble_types.h"
#include "fx/note_onsets.h"

#include <array>
#include <cstdint>
#include <vector>

namespace feathers::fx::marble {

/// THE RUN'S ENGINE: kSlots marbles, each its own slice buffer (sized in `prepare`, the only allocation), its train and
/// its roll; the predator, the clock, the clacks, and the house's HP Wet and Mix.
class MarbleRun {
public:
	void prepare(double sampleRate);
	void reset() noexcept;

	void setTarget(const Settings& settings) noexcept { target_ = settings; }
	[[nodiscard]] const Settings& target() const noexcept { return target_; }
	void setTransportClock(const device::TransportClock& clock) noexcept;

	void processStereo(float* left, float* right, int frames) noexcept;
	void processMono(float* mono, int frames) noexcept;

	void setReadingsSink(const device::ReadingsSink& sink) noexcept { sink_ = sink; }
	/// THE NOTES' ROAD (`fx/note_onsets.h`): the block's events, and where the next call starts in its tick. Queued only
	/// while Notes is on.
	void queueNotes(const device::NoteEvent* in, size_t count) noexcept {
		if (target_.feedNotes) {
			notes_.queue(in, count);
		}
	}
	void setTickPhase(int phase) noexcept { notes_.setTickPhase(phase); }

	/// SOUND TO COME: a marble on the track or still sounding, a clack ringing, or the HP Wet's ring within kQuietSeconds
	/// of the last sound out.
	[[nodiscard]] bool holdsTail() const noexcept { return alive_ || quietSamples_ < quietLimit_; }

	enum class Phase : uint8_t {
		Free,     ///< no marble
		Falling,  ///< in the air onto its ramp
		Bouncing, ///< landed, between landings of its train
		Rolling,  ///< its train spent, rolling to the ramp's end
		Cup,      ///< past the last ramp: no more landings, its last replay finishing
		Fading,   ///< taken over by a new drop: its replay fading out
	};

	// TEST SEAMS — the quantities the laws are stated on.
	/// ONE REPLAY STARTED: when (samples since reset), by which slot, why, at what gain and rate, for how long.
	enum class Cause : uint8_t { Landing, Rumble, Bump };
	struct Event {
		uint64_t at = 0;
		int slot = -1;
		Cause cause = Cause::Landing;
		int level = 0;
		int k = 0;            ///< the landing's index in its train
		double gain = 0.0;
		double rate = 1.0;
		double length = 0.0;  ///< output samples
	};
	static constexpr size_t kEventLog = 1024;
	[[nodiscard]] size_t eventsForTest() const noexcept { return eventCount_; }
	[[nodiscard]] const Event& eventForTest(size_t i) const noexcept { return events_[i % kEventLog]; }
	[[nodiscard]] uint64_t dropsForTest() const noexcept { return drops_; }
	/// THE SAMPLE (since reset) THE LAST MARBLE DROPPED ON.
	[[nodiscard]] uint64_t lastDropAtForTest() const noexcept { return lastDropAt_; }
	[[nodiscard]] uint64_t hitsForTest() const noexcept { return hits_; }
	[[nodiscard]] uint64_t clacksForTest() const noexcept { return clacks_; }
	[[nodiscard]] uint64_t rampTicksForTest() const noexcept { return rampTicks_; }
	[[nodiscard]] uint64_t fallThroughsForTest() const noexcept { return fallThroughs_; }
	/// WHERE ALONG ITS RAMP THE LAST MARBLE THAT DROPPED THROUGH A GAP WAS.
	[[nodiscard]] double lastFallFromForTest() const noexcept { return lastFallFrom_; }
	[[nodiscard]] uint64_t bumpsForTest() const noexcept { return bumpsTotal_; }
	[[nodiscard]] double rollSamplesForTest(int level) const noexcept { return rollSamples_[static_cast<size_t>(level)]; }
	[[nodiscard]] double fallForTest(int slot) const noexcept { return slots_[static_cast<size_t>(slot)].fall; }
	[[nodiscard]] const std::array<int, 2 * kEchoCombs>& echoLengthsForTest() const noexcept { return echoLength_; }
	/// ONE MEETING: the two marbles' speeds (ramp per sample) and places just before it, and whether each was bouncing.
	struct Meeting {
		double speedA = 0.0;
		double speedB = 0.0;
		double xA = 0.0;
		double xB = 0.0;
		bool bouncingA = false;
		bool bouncingB = false;
	};
	static constexpr size_t kMeetingLog = 64;
	[[nodiscard]] const Meeting& meetingForTest(size_t i) const noexcept { return meetings_[i % kMeetingLog]; }
	[[nodiscard]] uint32_t trigFiresForTest() const noexcept { return trigFires_; }
	[[nodiscard]] Phase phaseForTest(int slot) const noexcept { return slots_[static_cast<size_t>(slot)].phase; }
	[[nodiscard]] int levelForTest(int slot) const noexcept { return slots_[static_cast<size_t>(slot)].level; }
	[[nodiscard]] double alongForTest(int slot) const noexcept { return slots_[static_cast<size_t>(slot)].x; }
	[[nodiscard]] double panForTest(int slot) const noexcept { return slots_[static_cast<size_t>(slot)].pan; }
	/// THE DROP's ORDER, from 1 since reset: what Twist deals a marble's material, and Spread its line, from.
	[[nodiscard]] uint64_t serialForTest(int slot) const noexcept { return slots_[static_cast<size_t>(slot)].serial; }
	/// HOW DEEP DEPTH TAKES RAMP `level` this tick: its gain.
	[[nodiscard]] double depthGainForTest(int level) const noexcept { return depthGain_[static_cast<size_t>(level)]; }
	[[nodiscard]] double hopForTest(int slot) const noexcept { return slots_[static_cast<size_t>(slot)].hop; }
	/// A MARBLE's FAR-EAR LAG (samples) and shadow coefficient, as the tick set them, and which ear is far.
	[[nodiscard]] double binauralDelayForTest(int slot) const noexcept { return slots_[static_cast<size_t>(slot)].binauralDelay; }
	[[nodiscard]] double shadowCoefForTest(int slot) const noexcept { return slots_[static_cast<size_t>(slot)].shadowCoef; }
	[[nodiscard]] bool farLeftForTest(int slot) const noexcept { return slots_[static_cast<size_t>(slot)].farLeft; }
	/// RAMP `level`'s HOLES this tick.
	[[nodiscard]] const Gaps& gapsForTest(int level) const noexcept { return gaps_[static_cast<size_t>(level)]; }
	/// THE RESTITUTION THIS RAMP's TRAIN WAS TAKEN WITH.
	[[nodiscard]] double restitutionForTest(int slot) const noexcept { return slots_[static_cast<size_t>(slot)].e; }
	/// A CLACK PARTIAL's PITCH AND T60 as last rung, read back from its rotation.
	[[nodiscard]] double clackHzForTest(int slot, int partial) const noexcept {
		const Slot& s = slots_[static_cast<size_t>(slot)];
		const auto i = static_cast<size_t>(2 * partial);
		return std::atan2(static_cast<double>(s.clackCoef[i + 1]), static_cast<double>(s.clackCoef[i])) * sampleRate_ / kTwoPi;
	}
	[[nodiscard]] double clackT60ForTest(int slot, int partial) const noexcept {
		const Slot& s = slots_[static_cast<size_t>(slot)];
		const auto i = static_cast<size_t>(2 * partial);
		const double r = std::hypot(static_cast<double>(s.clackCoef[i]), static_cast<double>(s.clackCoef[i + 1]));
		return r > 0.0 && r < 1.0 ? -6.907755278982137 / (std::log(r) * sampleRate_) : 0.0;
	}
	/// THE LAST TICK's SHARE AND PITCH OFFSET: 1 and 0 for a meeting, kRampClackGain x ... and kRampClackOctaves for a landing.
	[[nodiscard]] double lastTickShareForTest(int slot) const noexcept { return slots_[static_cast<size_t>(slot)].lastShare; }
	[[nodiscard]] double lastTickOctavesForTest(int slot) const noexcept {
		return slots_[static_cast<size_t>(slot)].lastOctaves;
	}
	/// THE AMPLITUDE THE LAST TICK STRUCK EACH PARTIAL WITH.
	[[nodiscard]] double clackStruckForTest(int slot, int partial) const noexcept {
		return slots_[static_cast<size_t>(slot)].struck[static_cast<size_t>(partial)];
	}
	[[nodiscard]] int onTrackForTest() const noexcept;
	[[nodiscard]] double normForTest() const noexcept { return norm_; }
	[[nodiscard]] bool hpWetOnForTest() const noexcept { return hp_.on(); }
	/// THE SLICE A SLOT HOLDS, sample i: the mid of the input from its drop on.
	[[nodiscard]] float sliceForTest(int slot, int i) const noexcept {
		return buffer_[bufferAt(slot) + static_cast<size_t>(i)];
	}
	[[nodiscard]] int sliceLengthForTest(int slot) const noexcept { return slots_[static_cast<size_t>(slot)].sliceLen; }

private:
	struct Playhead {
		bool on = false;
		double pos = 0.0;    ///< in slice samples
		double rate = 1.0;
		double length = 0.0; ///< output samples it plays for
		double t = 0.0;      ///< output samples played
		double gain = 0.0;
	};
	struct Slot {
		Phase phase = Phase::Free;
		uint64_t serial = 0;    ///< the drop's order, so the oldest is the one taken over
		int sliceLen = 0;       ///< samples the slice holds when full
		int filled = 0;         ///< samples copied so far
		float peak = 0.0f;      ///< the slice's loudest sample so far, which scales its clacks
		int level = 0;
		double x = kLandAt;     ///< along the ramp, 0..1
		double share = 1.0;     ///< its speed scale (`speedOf`): 1 the ramp's own, Wobble and meetings move it
		double rampT = 0.0;     ///< samples it has moved on this ramp since its first landing (`speedOf`)
		int bumps = 0;          ///< bumpers' throws on this ramp
		double depthState = 0.0; ///< Depth's lowpass on its sound
		// BINAURAL: which ear is far, its lag (samples) and its shadow's coefficient, set on the tick; its line's write
		// place, the shadow's state, and how many samples the far ear has still to hear.
		bool farLeft = false;
		double hop = 0.0;        ///< Binaural's sideways offset across the field now (`binauralGlideOf`)
		double hopFrom = 0.0;    ///< where the glide set off from at the last landing
		double hopTo = 0.0;      ///< and where it is going (`binauralHopOf`)
		double hopAge = 0.0;     ///< samples since that landing
		double hopLength = 1.0;  ///< its replay's length: the glide's
		double binauralDelay = 0.0;
		double shadowCoef = 1.0;
		int binauralWrite = 0;
		double shadowState = 0.0;
		int binauralHeld = 0;
		double fall = 0.1;      ///< this ramp's fall, seconds, latched when it left the ramp above
		double e = 0.5;         ///< this ramp's restitution, latched with it
		int train = 1;          ///< landings in this ramp's train
		int k = 0;              ///< the landing it is between: k just played
		int landings = 0;       ///< since the drop, for Spin
		int64_t countdown = 0;  ///< samples to the next landing (Falling, Bouncing) or rumble (Rolling)
		int64_t flight = 1;     ///< the current flight's whole length, samples
		double pan = 0.0;
		PanGains gains {};
		int clackHold = 0;      ///< ticks before it may clack again
		std::array<float, 2 * kClackPartials> clack {};     ///< each partial's re and im
		std::array<float, 2 * kClackPartials> clackCoef {}; ///< each partial's r cos w, r sin w, set when it is rung
		double clackBase = kClackHz; ///< its tick's base pitch, from its Size
		// ITS OWN DRAWS, -1..1, taken at the drop only while their Var is up (so at 0 the seed changes nothing) and scaled
		// by the Var as it is when used.
		double bounceU = 0.0;
		double pitchU = 0.0;
		double ringU = 0.0;
		std::array<double, kClackPartials> struck {}; ///< the last tick's amplitudes, for the test
		double lastShare = 0.0;   ///< the last tick's share of a meeting's loudness (1: a meeting; less: a ramp tick)
		double lastOctaves = 0.0; ///< and its pitch off the material's
		Playhead cur {};
		Playhead old {};
	};

	void processFrames(float* left, float* right, int frames, bool mono) noexcept;
	void beginBlock() noexcept;
	void tick() noexcept;
	void drop() noexcept;
	void startFall(Slot& s) noexcept;
	void land(int index) noexcept;
	void startRoll(Slot& s) noexcept;
	void trigger(int index, Cause cause, double gain, double rate) noexcept;
	void collide() noexcept;
	/// A TICK: `share` of a meeting's loudness, `octaves` off the material's pitch (a ramp tick is lower).
	void ringClack(Slot& s, double share, double octaves) noexcept;
	void publish() noexcept;
	[[nodiscard]] double nextUnit() noexcept; ///< 0..1
	[[nodiscard]] double wobbled(double scale) noexcept; ///< 1 +- Wobble x scale
	[[nodiscard]] double fallSeconds() const noexcept;
	[[nodiscard]] double rollPerSample(const Slot& s) const noexcept;
	void setSpeed(Slot& s, double speed) noexcept;
	[[nodiscard]] double rollOf(const Slot& s) const noexcept {
		return rollSamples_[static_cast<size_t>(std::clamp(s.level, 0, kMaxLevels - 1))];
	}
	/// OFF THIS RAMP AND ONTO THE NEXT (through a gap, or off its end): straight down, so the same place across.
	void dropToNext(Slot& s, int levels, double across) noexcept;
	void latchSpace() noexcept;
	/// THE MATERIAL THIS MARBLE RINGS (the chosen one, or under Twist its own) and its value's ramp share.
	[[nodiscard]] ClackKind materialOf(const Slot& s) const noexcept;
	[[nodiscard]] double rampShareOf(const Slot& s) const noexcept;
	[[nodiscard]] size_t binauralAt(int slot) const noexcept {
		return static_cast<size_t>(slot) * static_cast<size_t>(binauralMax_);
	}
	[[nodiscard]] size_t bufferAt(int slot) const noexcept {
		return static_cast<size_t>(slot) * static_cast<size_t>(maxSlice_);
	}
	void seedFrom(int seed) noexcept;

	Settings target_ {};
	double sampleRate_ = 48000.0;
	device::ReadingsSink sink_ {};
	device::TransportClock clock_ {};

	std::array<Slot, kSlots> slots_ {};
	std::vector<float> buffer_; ///< kSlots x maxSlice_, the mid of the input, sized in `prepare`
	int maxSlice_ = 1;
	uint64_t serial_ = 0;

	std::array<Event, kEventLog> events_ {};
	size_t eventCount_ = 0;

	// THE PREDATOR.
	double onsetLowL_ = 0.0;
	double onsetLowR_ = 0.0;
	double onsetHighPassStep_ = 1.0;
	float onsetFast_ = 0.0f;
	float onsetSlow_ = 0.0f;
	bool armed_ = true;
	uint64_t sinceHit_ = 0;
	uint64_t minHitSamples_ = 1;
	uint64_t hits_ = 0;
	float fastUp_ = 1.0f;
	float fastDown_ = 1.0f;
	float slowStep_ = 1.0f;
	float slowFall_ = 1.0f;

	// THE CLOCK: beats since reset (or the song's, while the host says), and the step last dropped on.
	double beats_ = 0.0;
	int64_t lastStep_ = 0;
	int clockRate_ = -1;
	bool resyncPending_ = true;

	// THE TRIG: its edge, read once a block where the row is resolved (`mod/trig.h`), and a rise's drop waiting for the
	// block's first sample.
	mod::TrigEdge trigEdge_ {};
	bool trigPending_ = false;
	uint32_t trigFires_ = 0;

	std::array<Meeting, kMeetingLog> meetings_ {};

	uint64_t drops_ = 0;
	uint64_t lastDropAt_ = 0;
	uint64_t clacks_ = 0;
	uint64_t rampTicks_ = 0;
	uint32_t rng_ = 1;
	int seedLatched_ = -1;

	double norm_ = 1.0;
	double normStep_ = 1.0;
	double powerStep_ = 1.0;
	double powerOfSum_ = 0.0; ///< the marbles' sum, squared, followed
	double sumOfPowers_ = 0.0; ///< each marble's own square, summed, followed
	int sounding_ = 0;        ///< marbles with a replay playing, counted on the tick
	/// EACH RAMP's ROLL, samples (Slope, Ramp Var and Gravity, latched on the tick), and what the obstacles and the space
	/// are this tick.
	std::array<double, kMaxLevels> rollSamples_ {};
	double gravityTime_ = 1.0;
	std::array<float, kObstacles> obstacleAmounts_ {}; ///< how much of each obstacle, this tick (`kindAmountsOf`)
	std::array<float, kSpaces> spaceAmounts_ {};       ///< and of each space
	bool gapsOn_ = false;
	std::array<Gaps, kMaxLevels> gaps_ {};
	bool bumpersOn_ = false;
	Bumper bumper_ {};
	bool depthOn_ = false;
	std::array<double, kMaxLevels> depthGain_ {};
	std::array<double, kMaxLevels> depthCoef_ {};
	bool spreadOn_ = false;
	bool binauralOn_ = false;
	std::vector<float> binauralBuffer_; ///< kSlots x binauralMax_, each slot's far-ear line, sized in `prepare`
	int binauralMax_ = 2;
	// THE ECHO: kEchoCombs combs a side, sized in `prepare` for the longest; each its length and write place.
	std::vector<float> echoBuffer_;
	int echoMax_ = 1;
	std::array<int, 2 * kEchoCombs> echoLength_ {};
	std::array<int, 2 * kEchoCombs> echoAt_ {};
	double echoFeedback_ = kEchoMinFeedback;
	double echoAmount_ = 0.0;
	int64_t echoQuiet_ = 0; ///< samples since a comb last held anything but zero
	uint64_t fallThroughs_ = 0;
	double lastFallFrom_ = 0.0;
	uint64_t bumpsTotal_ = 0;
	int attackSamples_ = 1;
	int releaseSamples_ = 1;
	fx::NoteOnsets notes_ {};
	dsp::RandomEvents poisson_ {}; ///< the clock's drops under Poisson, its own stream from the seed
	int clackHoldTicks_ = 1;

	uint64_t sampleCount_ = 0;
	int tickPhase_ = 0;
	bool alive_ = false;
	uint64_t quietSamples_ = 0;
	uint64_t quietLimit_ = 1;

	fx::WetHighpass hp_ {};
	bool subThru_ = false;
	dyn::LinearRamp mix_;
};

} // namespace feathers::fx::marble
