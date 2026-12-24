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

// THE RUN'S RENDER: every sample, the predator listens and the clock counts; a drop takes a slot; every marble on the
// track copies the input's mid into its slice until the slice is full, counts down to its next landing (or rumble),
// rolls, and sums its replays and its clack into the wet, panned where it is on the track. Every kTickSamples the pans,
// the collisions, the normalisation and the house's HP Wet and Mix are brought up to the settings. See
// `marble_types.h`.

#include "fx/marble/marble.h"

#include <algorithm>
#include <cmath>
#include <new>

namespace feathers::fx::marble {

namespace {

float stepFor(double seconds, double rate) {
	return static_cast<float>(1.0 - std::exp(-1.0 / std::max(1.0, seconds * rate)));
}

float floored(float x) {
	return x < 1.0e-12f ? 0.0f : x;
}

/// THE QUIET THE HP WET'S RING IS GIVEN to reach exact zero after the marbles have, before the tail is let go.
constexpr double kQuietSeconds = 0.25;
/// THE CLOCK DROPS A MARBLE only while the input is sounding: a marble of silence would clack on nothing.
constexpr float kClockFloor = 1.0e-4f;
/// A CLACK's LOUDNESS follows its marble's: full from a slice peaking at this.
constexpr double kClackPeakReference = 0.25;
constexpr double kSqrt2 = 1.4142135623730951;
constexpr double kLn1000 = 6.907755278982137;

bool onTrack(MarbleRun::Phase p) noexcept {
	return p == MarbleRun::Phase::Falling || p == MarbleRun::Phase::Bouncing || p == MarbleRun::Phase::Rolling;
}

} // namespace

void MarbleRun::prepare(double sampleRate) {
	sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
	// THE ONLY ALLOCATION: every slot's slice, for the longest Size at this rate.
	maxSlice_ = std::max(1, static_cast<int>(std::ceil(kMaxSizeSeconds * sampleRate_)) + 1);
	buffer_.assign(static_cast<size_t>(kSlots) * static_cast<size_t>(maxSlice_), 0.0f);
	onsetHighPassStep_ = 1.0 - std::exp(-kTwoPi * kOnsetHighPassHz / sampleRate_);
	fastUp_ = stepFor(kOnsetFastSeconds, sampleRate_);
	fastDown_ = stepFor(kOnsetFastFallSeconds, sampleRate_);
	slowStep_ = stepFor(kOnsetSlowSeconds, sampleRate_);
	slowFall_ = stepFor(kOnsetSlowFallSeconds, sampleRate_);
	minHitSamples_ = static_cast<uint64_t>(std::max(1L, std::lround(kMinHitSeconds * sampleRate_)));
	normStep_ = 1.0 - std::exp(-1.0 / std::max(1.0, kNormGlideSeconds * sampleRate_));
	powerStep_ = 1.0 - std::exp(-1.0 / std::max(1.0, kNormSeconds * sampleRate_));
	attackSamples_ = std::max(1, static_cast<int>(std::lround(kAttackSeconds * sampleRate_)));
	releaseSamples_ = std::max(1, static_cast<int>(std::lround(kReleaseSeconds * sampleRate_)));
	poisson_.setSampleRate(sampleRate_);
	// EACH SLOT's FAR-EAR LINE, for the widest head at this rate.
	binauralMax_ = std::max(2, static_cast<int>(std::ceil(kBinauralMaxSeconds * sampleRate_)) + 2);
	binauralBuffer_.assign(static_cast<size_t>(kSlots) * static_cast<size_t>(binauralMax_), 0.0f);
	echoMax_ = std::max(2, static_cast<int>(std::ceil(kEchoMaxComb * sampleRate_)) + 1);
	echoBuffer_.assign(static_cast<size_t>(2 * kEchoCombs) * static_cast<size_t>(echoMax_), 0.0f);
	clackHoldTicks_ = std::max(1, static_cast<int>(std::lround(kClackCooldownSeconds * sampleRate_ / kTickSamples)));
	quietLimit_ = static_cast<uint64_t>(std::lround(kQuietSeconds * sampleRate_));
	mix_.prepare(sampleRate_);
	reset();
}

void MarbleRun::seedFrom(int seed) noexcept {
	// THE SEED IS THE CONTROL'S, mixed so neighbouring seeds give unrelated streams; never zero (xorshift's fixed point).
	uint32_t s = static_cast<uint32_t>(seed) * 2654435761u + 0x9e3779b9u;
	s ^= s >> 16;
	rng_ = s == 0 ? 1u : s;
	seedLatched_ = seed;
	// THE POISSON CLOCK's OWN STREAM, so the wobble and the Vars draw the same whether it runs or not.
	poisson_.seed(static_cast<uint64_t>(static_cast<uint32_t>(seed)) ^ 0x6d61726231ull);
}

void MarbleRun::reset() noexcept {
	slots_ = {};
	serial_ = 0;
	eventCount_ = 0;
	onsetLowL_ = onsetLowR_ = 0.0;
	onsetFast_ = onsetSlow_ = 0.0f;
	armed_ = true;
	sinceHit_ = minHitSamples_;
	hits_ = 0;
	beats_ = 0.0;
	lastStep_ = 0;
	clockRate_ = -1;
	resyncPending_ = true;
	trigEdge_.reset();
	trigPending_ = false;
	trigFires_ = 0;
	drops_ = 0;
	lastDropAt_ = 0;
	clacks_ = 0;
	rampTicks_ = 0;
	seedFrom(target_.seed);
	norm_ = 1.0;
	powerOfSum_ = sumOfPowers_ = 0.0;
	sounding_ = 0;
	rollSamples_.fill(rollSecondsOf(target_.slope) * sampleRate_);
	std::fill(echoBuffer_.begin(), echoBuffer_.end(), 0.0f);
	std::fill(binauralBuffer_.begin(), binauralBuffer_.end(), 0.0f);
	echoAt_ = {};
	echoQuiet_ = echoMax_;
	fallThroughs_ = 0;
	lastFallFrom_ = 0.0;
	bumpsTotal_ = 0;
	latchSpace();
	sampleCount_ = 0;
	tickPhase_ = 0;
	alive_ = false;
	quietSamples_ = quietLimit_;
	hp_.reset();
	mix_.reset();
	notes_.reset();
}

void MarbleRun::setTransportClock(const device::TransportClock& clock) noexcept {
	// HELD, NOT ACTED ON — `automod`'s pattern: the clock re-derives its position from it at the next block.
	clock_ = clock;
}

double MarbleRun::nextUnit() noexcept {
	rng_ ^= rng_ << 13;
	rng_ ^= rng_ >> 17;
	rng_ ^= rng_ << 5;
	return static_cast<double>(rng_ >> 8) * (1.0 / 16777216.0);
}

double MarbleRun::wobbled(double scale) noexcept {
	// AT WOBBLE 0 NO DRAW IS TAKEN, so the seed changes nothing and every train is exact.
	if (target_.wobble <= 0.0f) {
		return 1.0;
	}
	return 1.0 + static_cast<double>(target_.wobble) * scale * (2.0 * nextUnit() - 1.0);
}

double MarbleRun::fallSeconds() const noexcept {
	return fallSecondsOf(target_.sync, target_.height, target_.heightBeats, clock_.secondsPerBeat);
}

double MarbleRun::rollPerSample(const Slot& s) const noexcept {
	return speedOf(s.share, s.rampT, rollOf(s));
}

void MarbleRun::setSpeed(Slot& s, double speed) noexcept {
	// A SPEED SET (a meeting, a knock): the scale that gives it at this moment of the ramp, never under kMinRollShare.
	const double unit = speedOf(1.0, s.rampT, rollOf(s));
	s.share = std::max(kMinRollShare, speed / std::max(1.0e-12, unit));
}

int MarbleRun::onTrackForTest() const noexcept {
	int n = 0;
	for (const Slot& s : slots_) {
		n += onTrack(s.phase) ? 1 : 0;
	}
	return n;
}

void MarbleRun::startFall(Slot& s) noexcept {
	s.fall = fallSeconds() * gravityTime_; // GRAVITY stretches or squeezes the fall, and so every bounce after it
	s.bumps = 0;
	s.e = restitutionOf(bounceOf(target_.bounce, target_.bounceVar, s.bounceU));
	s.train = landingsOf(s.fall, s.e, rampGain(s.level));
	s.k = 0;
	s.phase = Phase::Falling;
	s.flight = std::max<int64_t>(1, std::llround(s.fall * sampleRate_));
	s.countdown = s.flight;
}

void MarbleRun::startRoll(Slot& s) noexcept {
	s.phase = Phase::Rolling;
	// THE RUMBLE FOLLOWS ITS SPEED NOW: kRumblePerRamp restarts a ramp's length at this speed, so it quickens downhill.
	const double period = std::clamp(1.0 / (kRumblePerRamp * std::max(1.0e-12, rollPerSample(s))),
	                                 kMinRumbleSeconds * sampleRate_, kMaxRumbleSeconds * sampleRate_);
	s.flight = std::max<int64_t>(1, std::llround(period));
	s.countdown = s.flight;
}

void MarbleRun::drop() noexcept {
	// THE TRACK FULL: the oldest marble on it is taken over, fading out on its own slice while the new one fills another.
	if (onTrackForTest() >= kMarbles) {
		int oldest = -1;
		for (int i = 0; i < kSlots; ++i) {
			const Slot& s = slots_[static_cast<size_t>(i)];
			if (onTrack(s.phase) && (oldest < 0 || s.serial < slots_[static_cast<size_t>(oldest)].serial)) {
				oldest = i;
			}
		}
		Slot& o = slots_[static_cast<size_t>(oldest)];
		o.phase = Phase::Fading;
		for (Playhead* p : { &o.cur, &o.old }) {
			p->length = std::min(p->length, p->t + releaseSamples_);
		}
	}
	int at = -1;
	for (int i = 0; i < kSlots && at < 0; ++i) {
		if (slots_[static_cast<size_t>(i)].phase == Phase::Free) {
			at = i;
		}
	}
	if (at < 0) {
		// EVERY SLOT STILL SOUNDING (four take-overs inside one release): the oldest leaving one is cut.
		for (int i = 0; i < kSlots; ++i) {
			const Slot& s = slots_[static_cast<size_t>(i)];
			if (!onTrack(s.phase) && (at < 0 || s.serial < slots_[static_cast<size_t>(at)].serial)) {
				at = i;
			}
		}
	}
	Slot& s = slots_[static_cast<size_t>(at)];
	s = Slot {};
	// ITS FAR-EAR LINE FROM SILENCE: what the slot's last marble left there is not this one's.
	std::fill_n(binauralBuffer_.begin() + static_cast<std::ptrdiff_t>(binauralAt(at)), binauralMax_, 0.0f);
	s.serial = ++serial_;
	const double size = std::exp2(static_cast<double>(target_.size));
	s.sliceLen = std::clamp(static_cast<int>(std::lround(size * sampleRate_)), 1, maxSlice_);
	s.level = 0;
	s.x = kLandAt;
	s.share = wobbled(kWobbleRoll);
	s.pan = panOf(0, s.x, target_.width);
	const PanGains g = panGains(s.pan);
	s.gains = { g.left * kSqrt2, g.right * kSqrt2 };
	s.clackBase = clackHzOf(size);
	// ITS OWN PHYSICS (the Vars): drawn only while a Var is up, so at 0 nothing is drawn and the seed changes nothing.
	if (target_.bounceVar > 0.0f) {
		s.bounceU = 2.0 * nextUnit() - 1.0;
	}
	if (target_.clackVar > 0.0f) {
		s.pitchU = 2.0 * nextUnit() - 1.0;
		s.ringU = 2.0 * nextUnit() - 1.0;
	}
	startFall(s);
	++s.countdown; // THE DROP'S OWN SAMPLE is counted down below it, in this sample's pass: the fall starts on the next
	lastDropAt_ = sampleCount_;
	++drops_;
	alive_ = true;
}

void MarbleRun::trigger(int index, Cause cause, double gain, double rate) noexcept {
	Slot& s = slots_[static_cast<size_t>(index)];
	// THE REPLAY STILL SOUNDING FADES OUT behind the new one, so a fast train is a stutter and never a click.
	if (s.cur.on) {
		s.old = s.cur;
		s.old.length = std::min(s.old.length, s.old.t + releaseSamples_);
	}
	Playhead& p = s.cur;
	p.on = true;
	p.pos = 0.0;
	p.rate = rate;
	p.length = std::floor(playableSamples(s.sliceLen, s.filled, rate));
	p.t = 0.0;
	p.gain = gain;
	if (p.length < 1.0) {
		p.on = false;
	}
	Event& ev = events_[eventCount_ % kEventLog];
	ev = { sampleCount_, index, cause, s.level, s.k, gain, rate, p.length };
	++eventCount_;
}

void MarbleRun::dropToNext(Slot& s, int levels, double across) noexcept {
	if (s.level + 1 < levels) {
		++s.level;
		s.x = acrossOf(s.level, across); // the same place across, on the ramp running the other way
		startFall(s);
	}
	else {
		s.x = 1.0;
		s.phase = Phase::Cup;
	}
}

void MarbleRun::land(int index) noexcept {
	Slot& s = slots_[static_cast<size_t>(index)];
	// A LANDING OVER A GAP is no landing: the marble drops straight through to the ramp below.
	if (gapsOn_ && s.phase == Phase::Bouncing && inGap(gaps_[static_cast<size_t>(s.level)], s.x)) {
		lastFallFrom_ = s.x;
		++fallThroughs_;
		dropToNext(s, std::clamp(target_.levels, 1, kMaxLevels), acrossOf(s.level, s.x));
		return;
	}
	if (s.phase == Phase::Falling) {
		s.rampT = 0.0; // it starts moving along this ramp now, from kStartShare of its speed
	}
	s.k = s.phase == Phase::Falling ? 0 : s.k + 1;
	const double gain = rampGain(s.level) * landingGain(s.e, s.k) * wobbled(kWobbleGain);
	trigger(index, Cause::Landing, gain, spinRate(target_.spin, s.landings));
	// BINAURAL's SIDEWAYS BOUNCE: away on half the landings, home on the rest (`binauralHopOf`), and it gets there over
	// this landing's replay, easing out, from wherever it was — as if it bounced a bit sideways and its sound went with it.
	if (binauralOn_) {
		const auto binaural = static_cast<size_t>(SpaceKind::Binaural);
		s.hopFrom = s.hop;
		s.hopTo = binauralHopOf(s.serial, s.landings, target_.spaceValues[binaural], spaceAmounts_[binaural]);
		s.hopAge = 0.0;
		s.hopLength = std::max(1.0, s.cur.length);
	}
	// THE RAMP TICKS UNDER IT (Clack at 0 rings nothing): the landing's own gain, the value's ramp share, half an octave
	// down — the ramp is the bigger thing.
	if (target_.clack > 0.0f) {
		ringClack(s, kRampClackGain * landingGain(s.e, s.k) * rampShareOf(s), kRampClackOctaves);
		++rampTicks_;
	}
	++s.landings;
	if (s.k + 1 < s.train) {
		s.phase = Phase::Bouncing;
		const double flight = bounceSeconds(s.fall, s.e, s.k) * wobbled(kWobbleTime);
		s.flight = std::max<int64_t>(1, std::llround(flight * sampleRate_));
		s.countdown = s.flight;
	}
	else {
		startRoll(s);
	}
}

void MarbleRun::ringClack(Slot& s, double share, double octaves) noexcept {
	const double loud = std::min(1.0, static_cast<double>(s.peak) / kClackPeakReference);
	const double amp = kClackGain * static_cast<double>(target_.clack) * rampGain(s.level) * loud * share;
	// THE MATERIAL AND ITS VALUE AS THEY ARE NOW (both may be modulated), with this marble's own Var: each partial's
	// rotation is set, and struck into its real part. A partial still ringing from the last tick rings on at the new one's.
	// UNDER TWIST each marble rings its own material, at that material's own value.
	const ClackKind kind = materialOf(s);
	const float value = target_.clackValues[static_cast<size_t>(kind)];
	const double var = static_cast<double>(std::clamp(target_.clackVar, 0.0f, 1.0f));
	s.lastShare = share;
	s.lastOctaves = octaves;
	const ClackRecipe r = clackRecipe(kind, value, s.clackBase, var * kClackVarOctaves * s.pitchU + octaves,
	                                  var * kClackVarRing * s.ringU, sampleRate_);
	for (size_t i = 0; i < static_cast<size_t>(kClackPartials); ++i) {
		const ClackPartial& q = r[i];
		s.struck[i] = amp * q.amp;
		if (q.amp <= 0.0) {
			continue;
		}
		const double radius = std::exp(-kLn1000 / (q.t60 * sampleRate_));
		const double w = kTwoPi * q.hz / sampleRate_;
		s.clackCoef[2 * i] = static_cast<float>(radius * std::cos(w));
		s.clackCoef[2 * i + 1] = static_cast<float>(radius * std::sin(w));
		s.clack[2 * i] += static_cast<float>(amp * q.amp);
	}
}

void MarbleRun::collide() noexcept {
	for (int a = 0; a < kSlots; ++a) {
		Slot& sa = slots_[static_cast<size_t>(a)];
		if (sa.phase != Phase::Bouncing && sa.phase != Phase::Rolling) {
			continue;
		}
		for (int b = a + 1; b < kSlots; ++b) {
			Slot& sb = slots_[static_cast<size_t>(b)];
			if ((sb.phase != Phase::Bouncing && sb.phase != Phase::Rolling) || sb.level != sa.level
			    || sa.clackHold > 0 || sb.clackHold > 0) {
				continue;
			}
			const double dx = sb.x - sa.x;
			if (std::fabs(dx) >= kMarbleWidth) {
				continue;
			}
			const bool aRolls = sa.phase == Phase::Rolling;
			const bool bRolls = sb.phase == Phase::Rolling;
			const double va = rollPerSample(sa);
			const double vb = rollPerSample(sb);
			const Meeting met { va, vb, sa.x, sb.x, !aRolls, !bRolls };
			if (!aRolls && !bRolls) {
				// ONE LANDED ON THE OTHER: the one that was there first is knocked off along the ramp, at kKnockShare of the
				// ramp's mean speed.
				Slot& resident = sa.serial < sb.serial ? sa : sb;
				setSpeed(resident, kKnockShare / std::max(1.0, rollOf(resident)));
				startRoll(resident);
			}
			else {
				// EVERY MARBLE ON A RAMP MOVES, bouncing or not: they meet when the one behind is the faster.
				const bool closing = (dx > 0.0 && va > vb) || (dx < 0.0 && vb > va);
				if (!closing) {
					continue;
				}
				// THEY EXCHANGE SPEEDS (equal masses), and a bouncing one hit is knocked out of its train; none left slower
				// than kMinRollShare of its ramp's own, so every run still ends.
				setSpeed(sa, vb);
				setSpeed(sb, va);
				if (!aRolls) {
					startRoll(sa);
				}
				if (!bRolls) {
					startRoll(sb);
				}
			}
			ringClack(sa, 1.0, 0.0);
			ringClack(sb, 1.0, 0.0);
			sa.clackHold = clackHoldTicks_;
			sb.clackHold = clackHoldTicks_;
			meetings_[clacks_ % kMeetingLog] = met;
			++clacks_;
		}
	}
}

void MarbleRun::tick() noexcept {
	if (target_.seed != seedLatched_) {
		seedFrom(target_.seed);
	}
	latchSpace();

	// HP WET, LATCHED ON THE TICK. Off at the bottom; a filter going off holds no past, so it comes back in clean.
	const double log2Hz = std::clamp(static_cast<double>(target_.hpWet), fx::kWetHighpassLog2Min, fx::kWetHighpassLog2Max);
	const bool on = log2Hz > fx::kWetHighpassLog2Min;
	if (!on && hp_.on()) {
		hp_.reset();
	}
	hp_.set(fx::highpassAt(on, std::exp2(log2Hz), sampleRate_, kHpNyquistFraction));
	subThru_ = target_.subThru;
	mix_.set(target_.mix);

	// CLACK AT 0 IS NO COLLISION AT ALL: the marbles pass through each other, and the run is the same as without them.
	if (target_.clack > 0.0f) {
		collide();
	}

	int sounding = 0;
	bool any = false;
	for (Slot& s : slots_) {
		if (s.clackHold > 0) {
			--s.clackHold;
		}
		// THE SNAP: a clack rung down to nothing is set to exactly nothing, so a tail ends.
		bool ringing = false;
		if (std::fabs(s.depthState) < static_cast<double>(kSnap)) {
			s.depthState = 0.0;
		}
		else {
			ringing = true;
		}
		if (std::fabs(s.shadowState) < static_cast<double>(kSnap)) {
			s.shadowState = 0.0;
		}
		else {
			ringing = true;
		}
		ringing = ringing || s.binauralHeld > 0; // a far ear still to hear what the near one has
		for (float& c : s.clack) {
			if (std::fabs(c) < kSnap) {
				c = 0.0f;
			}
			else {
				ringing = true;
			}
		}
		if ((s.phase == Phase::Cup || s.phase == Phase::Fading) && !s.cur.on && !s.old.on && !ringing) {
			s.phase = Phase::Free;
		}
		if (s.phase == Phase::Free) {
			continue;
		}
		any = true;
		sounding += (s.cur.on || s.old.on) ? 1 : 0;
		s.pan = panOf(s.level, s.x, target_.width);
		if (spreadOn_) {
			const auto spread = static_cast<size_t>(SpaceKind::Spread);
			s.pan = std::clamp(s.pan + spreadOf(s.serial, target_.spaceValues[spread], spaceAmounts_[spread]), -1.0, 1.0);
		}
		if (binauralOn_) {
			s.hop = binauralGlideOf(s.hopFrom, s.hopTo, s.hopAge / s.hopLength);
			s.hopAge += static_cast<double>(kTickSamples);
			s.pan = std::clamp(s.pan + s.hop, -1.0, 1.0);
		}
		const PanGains g = panGains(s.pan);
		s.gains = { g.left * kSqrt2, g.right * kSqrt2 };
		// BINAURAL: the far ear (the side away from its pan) late by the head's time and through its shadow.
		const auto binaural = static_cast<size_t>(SpaceKind::Binaural);
		const Binaural b = binauralOf(s.pan, target_.spaceValues[binaural], binauralOn_ ? spaceAmounts_[binaural] : 0.0f);
		s.farLeft = s.pan > 0.0;
		s.binauralDelay = std::min(b.delaySeconds * sampleRate_, static_cast<double>(binauralMax_ - 2));
		s.shadowCoef = 1.0 - std::exp(-kTwoPi * std::min(b.shadowHz, 0.45 * sampleRate_) / sampleRate_);
	}
	alive_ = any || echoQuiet_ < echoMax_;
	sounding_ = sounding;
}

ClackKind MarbleRun::materialOf(const Slot& s) const noexcept {
	return marble::materialOf(target_.clackMaterial, s.serial, target_.clackValues[static_cast<size_t>(ClackKind::Twist)]);
}

double MarbleRun::rampShareOf(const Slot& s) const noexcept {
	return clackColour(target_.clackValues[static_cast<size_t>(materialOf(s))]).ramp;
}

void MarbleRun::latchSpace() noexcept {
	// THE OBSTACLES, AND THE SPACES, as they are this tick: how much of each kind (`kindAmountsOf`) — the chosen one at
	// Amount, or under Twist every one at Amount x its weight — and nothing of a kind at 0.
	const auto twist = [](const auto& values) { return values[values.size() - 1]; };
	obstacleAmounts_ = obstacleAmountsOf(target_.obstacleKind, target_.obstacleAmount, twist(target_.obstacleValues));
	spaceAmounts_ = spaceAmountsOf(target_.spaceKind, target_.spaceAmount, twist(target_.spaceValues));
	const auto amountOf = [&](ObstacleKind k) { return obstacleAmounts_[static_cast<size_t>(k)]; };
	const auto valueOf = [&](ObstacleKind k) { return target_.obstacleValues[static_cast<size_t>(k)]; };
	const float gravity = amountOf(ObstacleKind::Gravity);
	gravityTime_ = gravity > 0.0f ? gravityTimeOf(valueOf(ObstacleKind::Gravity), gravity) : 1.0;
	const float rampVar = amountOf(ObstacleKind::RampVar);
	for (int level = 0; level < kMaxLevels; ++level) {
		const float slope = rampVar > 0.0f ? rampSlopeOf(level, target_.slope, valueOf(ObstacleKind::RampVar), rampVar)
		                                   : target_.slope;
		rollSamples_[static_cast<size_t>(level)] = rollSecondsOf(slope) * sampleRate_ * gravityTime_;
	}
	const float gaps = amountOf(ObstacleKind::Gaps);
	gapsOn_ = gaps > 0.0f;
	for (int level = 0; level < kMaxLevels; ++level) {
		gaps_[static_cast<size_t>(level)] = gapsOn_ ? gapsOf(level, valueOf(ObstacleKind::Gaps), gaps) : Gaps {};
	}
	const float bumpers = amountOf(ObstacleKind::Bumpers);
	bumpersOn_ = bumpers > 0.0f;
	bumper_ = bumpersOn_ ? bumperOf(valueOf(ObstacleKind::Bumpers), bumpers) : Bumper {};

	const auto spaceOf = [&](SpaceKind k) { return target_.spaceValues[static_cast<size_t>(k)]; };
	const float depth = spaceAmounts_[static_cast<size_t>(SpaceKind::Depth)];
	depthOn_ = depth > 0.0f;
	for (int level = 0; level < kMaxLevels; ++level) {
		const Depth d = depthOf(level, spaceOf(SpaceKind::Depth), depthOn_ ? depth : 0.0f);
		depthGain_[static_cast<size_t>(level)] = d.gain;
		depthCoef_[static_cast<size_t>(level)] = 1.0 - std::exp(-kTwoPi * std::min(d.hz, 0.45 * sampleRate_) / sampleRate_);
	}
	spreadOn_ = spaceAmounts_[static_cast<size_t>(SpaceKind::Spread)] > 0.0f;
	binauralOn_ = spaceAmounts_[static_cast<size_t>(SpaceKind::Binaural)] > 0.0f;
	echoAmount_ = static_cast<double>(spaceAmounts_[static_cast<size_t>(SpaceKind::Echo)]);
	if (echoAmount_ > 0.0 || echoQuiet_ < echoMax_) {
		const Echo e = echoOf(spaceOf(SpaceKind::Echo));
		for (size_t i = 0; i < e.seconds.size(); ++i) {
			echoLength_[i] = std::clamp(static_cast<int>(std::lround(e.seconds[i] * sampleRate_)), 1, echoMax_);
		}
		echoFeedback_ = e.feedback;
	}
}

void MarbleRun::beginBlock() noexcept {
	// THE TRIG, ONE COMPARE A BLOCK (the house convention: the row is resolved once a block, so that is where its edge is):
	// a rise drops a marble on the block's first sample, whatever the feeds are and whatever the input is — a trigger asks.
	if (trigEdge_.step(target_.trig)) {
		trigPending_ = true;
		++trigFires_;
	}
	// THE CLOCK TAKES THE SONG'S BEAT while the host says one, so its drops sit on the song's grid; else it counts its own.
	const int rate = std::clamp(target_.rate, 0, static_cast<int>(device::kDivisionCount) - 1);
	const double div = device::kDivisionBeats[static_cast<size_t>(rate)];
	if (std::isfinite(clock_.songPositionBeats)) {
		beats_ = clock_.songPositionBeats;
	}
	if (resyncPending_ || rate != clockRate_) {
		// A BLOCK STARTING ON A GRID LINE drops on its first sample; one between lines waits for the next.
		lastStep_ = static_cast<int64_t>(std::ceil(beats_ / div)) - 1;
		clockRate_ = rate;
		resyncPending_ = false;
	}
}

void MarbleRun::processFrames(float* left, float* right, int frames, bool mono) noexcept {
	beginBlock();
	const double spb = clock_.haveTempo() ? clock_.secondsPerBeat : kFallbackSecondsPerBeat;
	const double beatsPerSample = 1.0 / (spb * sampleRate_);
	const double div = device::kDivisionBeats[static_cast<size_t>(clockRate_)];
	const bool hitsFeed = target_.feedHits;
	const bool clockFeed = target_.feedClock;
	const bool notesFeed = target_.feedNotes;
	notes_.begin();
	const bool poisson = target_.poisson;
	dsp::RandomEventSettings poissonSettings {};
	poissonSettings.timing = dsp::EventTiming::Poisson;
	poissonSettings.rateHz = 1.0 / std::max(1.0e-6, div * spb);
	const float rumble = std::clamp(target_.rumble, 0.0f, 1.0f);
	const int levels = std::clamp(target_.levels, 1, kMaxLevels);

	for (int f = 0; f < frames; ++f) {
		if (tickPhase_ == 0) {
			tick();
		}
		tickPhase_ = (tickPhase_ + 1) % kTickSamples;

		// A NON-FINITE SAMPLE IS SILENCE: it would sit in every slice that copied it.
		float xl = left[f];
		float xr = mono ? xl : right[f];
		if (!std::isfinite(xl)) {
			xl = 0.0f;
		}
		if (!std::isfinite(xr)) {
			xr = 0.0f;
		}
		const float mid = mono ? xl : 0.5f * (xl + xr);

		// THE PREDATOR: max(|L|, |R|) above 30 Hz, fast against slow, armed, not within kMinHitSeconds of the last.
		onsetLowL_ += (static_cast<double>(xl) - onsetLowL_) * onsetHighPassStep_;
		onsetLowR_ += (static_cast<double>(xr) - onsetLowR_) * onsetHighPassStep_;
		if (std::fabs(onsetLowL_) < 1.0e-12) {
			onsetLowL_ = 0.0;
		}
		if (std::fabs(onsetLowR_) < 1.0e-12) {
			onsetLowR_ = 0.0;
		}
		const float level = static_cast<float>(
		    std::max(std::fabs(static_cast<double>(xl) - onsetLowL_), std::fabs(static_cast<double>(xr) - onsetLowR_)));
		onsetFast_ = floored(onsetFast_ + (level - onsetFast_) * (level > onsetFast_ ? fastUp_ : fastDown_));
		onsetSlow_ = floored(onsetSlow_ + (onsetFast_ - onsetSlow_) * (onsetFast_ > onsetSlow_ ? slowStep_ : slowFall_));
		++sinceHit_;
		bool dropNow = false;
		if (armed_ && sinceHit_ >= minHitSamples_ && onsetFast_ > kOnsetFloor && onsetFast_ > kOnsetRatio * onsetSlow_) {
			armed_ = false;
			sinceHit_ = 0;
			++hits_;
			dropNow = hitsFeed;
		}
		else if (!armed_ && onsetFast_ < kRearmRatio * onsetSlow_) {
			armed_ = true;
		}
		// THE CLOCK: a drop on every grid line it crosses, while the input sounds.
		const int64_t step = static_cast<int64_t>(std::floor(beats_ / div));
		const bool sounding = std::max(onsetFast_, std::fabs(mid)) > kClockFloor;
		if (step != lastStep_) {
			lastStep_ = step;
			if (clockFeed && !poisson && sounding) {
				dropNow = true;
			}
		}
		// UNDER POISSON the clock's drops fall at random, exponential gaps averaging Rate's step (`dsp::RandomEvents`).
		if (clockFeed && poisson && poisson_.next(poissonSettings) != 0.0f && sounding) {
			dropNow = true;
		}
		beats_ += beatsPerSample;
		if (trigPending_) {
			trigPending_ = false;
			dropNow = true;
		}
		// A PLAYED NOTE, on its own sample (`fx/note_onsets.h`); several on one sample are one drop, as a chord is one hit.
		if (notes_.dueAt(f) > 0 && notesFeed) {
			dropNow = true;
		}
		if (dropNow) {
			drop();
		}

		// THE MARBLES.
		double wetL = 0.0;
		double wetR = 0.0;
		double sum = 0.0;
		double sumSq = 0.0;
		for (int i = 0; i < kSlots; ++i) {
			Slot& s = slots_[static_cast<size_t>(i)];
			if (s.phase == Phase::Free) {
				continue;
			}
			const size_t base = bufferAt(i);
			if (s.filled < s.sliceLen) {
				buffer_[base + static_cast<size_t>(s.filled)] = mid;
				s.peak = std::max(s.peak, std::fabs(mid));
				++s.filled;
			}
			// A MARBLE ON A RAMP MOVES ALONG IT FROM ITS FIRST LANDING, bouncing as it goes, as a ball does: a train that the
			// ramp runs out under is cut, and the marble bounces off the end onto the ramp below. In the air onto a ramp
			// (Falling) it does not move along it.
			bool moves = false;
			switch (s.phase) {
			case Phase::Falling:
				if (--s.countdown <= 0) {
					land(i);
				}
				break;
			case Phase::Bouncing:
				if (--s.countdown <= 0) {
					land(i);
				}
				moves = true;
				break;
			case Phase::Rolling:
				if (rumble > 0.0f && --s.countdown <= 0) {
					trigger(i, Cause::Rumble, static_cast<double>(rumble) * kRumbleGain * rampGain(s.level),
					        spinRate(target_.spin, s.landings));
					startRoll(s);
				}
				moves = true;
				break;
			default:
				break;
			}
			if (moves) {
				s.x += rollPerSample(s);
				s.rampT += 1.0;
				if (gapsOn_ && s.phase == Phase::Rolling && inGap(gaps_[static_cast<size_t>(s.level)], s.x)) {
					// A ROLLING MARBLE OVER A GAP drops straight through, onto the ramp below at the same place across.
					lastFallFrom_ = s.x;
					++fallThroughs_;
					dropToNext(s, levels, acrossOf(s.level, s.x));
				}
				else if (s.x >= 1.0) {
					if (bumpersOn_ && bumpThrows(bumper_, s.bumps, s.share, rollOf(s), sampleRate_)) {
						const double reach = bumpReach(bumper_, s.bumps);
						// A BUMPER THROWS IT BACK UP THE RAMP: a knock of its own (a replay and, with Clack up, a tick),
						// and from there it rolls down again from slow — each throw shorter, so each knock sooner: it settles.
						const double share = reach / std::max(1.0e-12, bumper_.reach);
						s.x = 1.0 - reach;
						s.rampT = 0.0;
						++s.bumps;
						++bumpsTotal_;
						trigger(i, Cause::Bump, rampGain(s.level) * share, spinRate(target_.spin, s.landings));
						if (target_.clack > 0.0f) {
							ringClack(s, kRampClackGain * share * rampShareOf(s), kRampClackOctaves);
						}
					}
					else {
						// OFF THE END AND ONTO THE RAMP BELOW, which runs the other way: at its top end, the same side.
						dropToNext(s, levels, acrossOf(s.level, 1.0));
						if (s.phase == Phase::Falling) {
							s.x = kLandAt;
						}
					}
				}
			}

			double v = 0.0;
			for (Playhead* p : { &s.cur, &s.old }) {
				if (!p->on) {
					continue;
				}
				const int i0 = static_cast<int>(p->pos);
				if (i0 >= s.filled || p->t >= p->length) {
					p->on = false;
					continue;
				}
				const int i1 = std::min(i0 + 1, s.filled - 1);
				const double fr = p->pos - i0;
				const double x0 = buffer_[base + static_cast<size_t>(i0)];
				const double x1 = buffer_[base + static_cast<size_t>(i1)];
				const double env = std::min(1.0, (p->t + 1.0) / attackSamples_)
				                   * std::clamp((p->length - 1.0 - p->t) / releaseSamples_, 0.0, 1.0);
				v += (x0 + (x1 - x0) * fr) * p->gain * env;
				p->pos += p->rate;
				p->t += 1.0;
				if (p->t >= p->length) {
					p->on = false;
				}
			}
			// THE CLACK'S PARTIALS, each a phasor struck into its real part and heard from its imaginary.
			for (size_t c = 0; c < s.clack.size(); c += 2) {
				const float a = s.clack[c];
				const float b = s.clack[c + 1];
				if (a == 0.0f && b == 0.0f) {
					continue;
				}
				const float cr = s.clackCoef[c];
				const float ci = s.clackCoef[c + 1];
				s.clack[c] = a * cr - b * ci;
				s.clack[c + 1] = a * ci + b * cr;
				v += static_cast<double>(s.clack[c + 1]);
			}
			if (depthOn_) {
				// DEPTH: a lower ramp further away — quieter, and through a lowpass that closes with the ramp.
				const auto level = static_cast<size_t>(std::clamp(s.level, 0, kMaxLevels - 1));
				s.depthState += (v * depthGain_[level] - s.depthState) * depthCoef_[level];
				v = s.depthState;
			}
			double far = v;
			if (binauralOn_ || s.binauralHeld > 0) {
				// THE FAR EAR: the marble's sound through its line, read the head's time back (between two samples, by a
				// line), and through the head's shadow.
				float* line = binauralBuffer_.data() + binauralAt(i);
				const int n = binauralMax_;
				line[s.binauralWrite] = static_cast<float>(v);
				const double back = s.binauralDelay;
				const int whole = static_cast<int>(back);
				const double fr = back - whole;
				const int i0 = (s.binauralWrite - whole + n) % n;
				const int i1 = (i0 - 1 + n) % n;
				const double late = static_cast<double>(line[i0]) * (1.0 - fr) + static_cast<double>(line[i1]) * fr;
				s.binauralWrite = (s.binauralWrite + 1) % n;
				s.shadowState += (late - s.shadowState) * s.shadowCoef;
				far = s.shadowState;
				// HELD while anything is in the line or the shadow, so switching Binaural off never strands a ringing far ear
				s.binauralHeld = (v != 0.0 || std::fabs(s.shadowState) >= static_cast<double>(kSnap)) ? n
				                                                                                       : std::max(0, s.binauralHeld - 1);
			}
			wetL += (s.farLeft ? far : v) * s.gains.left;
			wetR += (s.farLeft ? v : far) * s.gains.right;
			sum += v;
			sumSq += v * v;
		}
		// THE NORMALISATION (`kNormSeconds`): one marble's power, the sounding ones' average, whatever their phases.
		powerOfSum_ += (sum * sum - powerOfSum_) * powerStep_;
		sumOfPowers_ += (sumSq - sumOfPowers_) * powerStep_;
		if (powerOfSum_ < 1.0e-30 && sumOfPowers_ < 1.0e-30) {
			powerOfSum_ = sumOfPowers_ = 0.0;
		}
		double want = 1.0;
		if (sounding_ > 1) {
			const double n = static_cast<double>(sounding_);
			want = powerOfSum_ > 1.0e-24 ? std::min(1.0, std::sqrt(sumOfPowers_ / (n * powerOfSum_))) : 1.0 / std::sqrt(n);
		}
		norm_ += (want - norm_) * normStep_;
		wetL *= norm_;
		wetR *= norm_;
		if (mono) {
			wetL = 0.5 * (wetL + wetR);
		}
		// THE ECHO: the marbles fed into kEchoCombs feedback combs a side at Amount, the room's sum added to them. A comb
		// value this small is set to exactly nothing, so the room's tail ends.
		if (echoAmount_ > 0.0 || echoQuiet_ < echoMax_) {
			bool held = false;
			const auto side = [&](int ch, double in) {
				double out = 0.0;
				for (int k = 0; k < kEchoCombs; ++k) {
					const size_t comb = static_cast<size_t>(ch * kEchoCombs + k);
					float* buf = echoBuffer_.data() + comb * static_cast<size_t>(echoMax_);
					int& at = echoAt_[comb];
					if (at >= echoLength_[comb]) {
						at = 0;
					}
					const double y = buf[at];
					double w = in + echoFeedback_ * y;
					if (std::fabs(w) < 1.0e-9) {
						w = 0.0;
					}
					held = held || w != 0.0;
					buf[at] = static_cast<float>(w);
					++at;
					out += y;
				}
				return out / kEchoCombs;
			};
			const double inL = echoAmount_ * wetL;
			const double inR = echoAmount_ * (mono ? wetL : wetR);
			const double roomL = side(0, inL);
			wetL += roomL;
			if (!mono) {
				wetR += side(1, inR);
			}
			echoQuiet_ = held ? 0 : echoQuiet_ + 1;
			alive_ = alive_ || held;
		}

		const float m = mix_.next();
		// HP WET, AFTER THE MARBLES AND BEFORE MIX, and the crossover's split of the dry (`fx/wet_highpass.h`): while any
		// wet is in the mix the dry's whole takes the raw dry's place, so nothing cancels round the corner; Sub Thru adds
		// its low to the wet. At Mix 0 the raw dry, to the bit.
		double dryL = xl;
		double dryR = xr;
		if (hp_.on()) {
			wetL = static_cast<double>(hp_.wet(0, static_cast<float>(wetL)));
			const fx::WetHighpass::Split spL = hp_.split(0, xl);
			wetL += subThru_ ? static_cast<double>(spL.low) : 0.0;
			dryL = m > 0.0f ? static_cast<double>(spL.whole) : dryL;
			if (!mono) {
				wetR = static_cast<double>(hp_.wet(1, static_cast<float>(wetR)));
				const fx::WetHighpass::Split spR = hp_.split(1, xr);
				wetR += subThru_ ? static_cast<double>(spR.low) : 0.0;
				dryR = m > 0.0f ? static_cast<double>(spR.whole) : dryR;
			}
		}
		const float outL = static_cast<float>((1.0 - m) * dryL + m * wetL);
		left[f] = outL;
		bool sound = alive_ || outL != 0.0f;
		if (!mono) {
			const float outR = static_cast<float>((1.0 - m) * dryR + m * wetR);
			right[f] = outR;
			sound = sound || outR != 0.0f;
		}
		quietSamples_ = sound ? 0 : quietSamples_ + 1;
		++sampleCount_;
	}
	notes_.end(frames);
	publish();
}

void MarbleRun::publish() noexcept {
	if (sink_.publish == nullptr) {
		return;
	}
	std::array<float, static_cast<size_t>(Reading::kCount)> v {};
	v[static_cast<size_t>(Reading::DropSeq)] = static_cast<float>(drops_ % 65536u);
	v[static_cast<size_t>(Reading::ClackSeq)] = static_cast<float>(clacks_ % 65536u);
	v[static_cast<size_t>(Reading::TrigSeq)] = static_cast<float>(trigFires_ % 65536u);
	for (size_t i = 0; i < static_cast<size_t>(kSlots); ++i) {
		const Slot& s = slots_[i];
		const size_t at = static_cast<size_t>(Reading::Slots) + 3 * i;
		float level = -1.0f;
		float height = 0.0f;
		if (onTrack(s.phase)) {
			level = static_cast<float>(s.level);
			const double done = 1.0 - static_cast<double>(s.countdown) / static_cast<double>(std::max<int64_t>(1, s.flight));
			if (s.phase == Phase::Falling) {
				height = static_cast<float>(1.0 - done * done); // from rest at the top: h (1 - (t / tf)^2)
			}
			else if (s.phase == Phase::Bouncing) {
				height = static_cast<float>(4.0 * done * (1.0 - done) * std::pow(s.e, 2 * (s.k + 1)));
			}
		}
		else if (s.phase == Phase::Cup) {
			level = static_cast<float>(kMaxLevels);
		}
		v[at + kSlotLevel] = level;
		v[at + kSlotAlong] = static_cast<float>(s.x);
		v[at + kSlotHeight] = height;
	}
	sink_.publish(sink_.context, v.data(), v.size());
}

void MarbleRun::processStereo(float* left, float* right, int frames) noexcept {
	// ONE BUFFER HANDED AS BOTH CHANNELS is the mono road, and only its left is rendered.
	processFrames(left, right, frames, left == right);
}

void MarbleRun::processMono(float* mono, int frames) noexcept {
	processFrames(mono, mono, frames, true);
}

//--------------------------------------------------------------------------------------------------//
// THE OPS TABLE — what the registry holds.                                                              //
//--------------------------------------------------------------------------------------------------//

namespace {

struct OpsMarble {
	MarbleRun engine {};
	Settings state {};

	void setFields(const float* fields, size_t fieldsPresent) {
		Row row {};
		const size_t take = std::min(fieldsPresent, row.size());
		for (size_t i = 0; i < take; ++i) {
			row[i] = fields[i];
		}
		state = stateOf(row, take).settings;
		engine.setTarget(state);
	}
};

OpsMarble* asMarble(void* storage) noexcept {
	return static_cast<OpsMarble*>(storage);
}

bool formatText(size_t, double, const device::TextView&, char*, size_t) {
	return false;
}

} // namespace

const device::AudioOps kAudioOps {
	.stateBytes = sizeof(OpsMarble),
	.stateAlign = alignof(OpsMarble),
	.construct = [](void* storage) { new (storage) OpsMarble {}; },
	.destruct = [](void* storage) { asMarble(storage)->~OpsMarble(); },
	.prepare = [](void* storage, double sampleRate, int) { asMarble(storage)->engine.prepare(sampleRate); },
	.reset = [](void* storage) { asMarble(storage)->engine.reset(); },
	.setFields = [](void* storage, const float* fields, size_t fieldsPresent) {
		asMarble(storage)->setFields(fields, fieldsPresent);
	},
	.setNoteContext = [](void* storage, const device::NoteContext& note) { asMarble(storage)->engine.setTickPhase(note.tickPhase); },
	.setTransportClock = [](void* storage, const device::TransportClock& clock) {
		asMarble(storage)->engine.setTransportClock(clock);
	},
	.processStereo = [](void* storage, float* left, float* right, int frames) {
		asMarble(storage)->engine.processStereo(left, right, frames);
	},
	.processMono = [](void* storage, float* mono, int frames) { asMarble(storage)->engine.processMono(mono, frames); },
	.setReadingsSink = [](void* storage, device::ReadingsSink sink) { asMarble(storage)->engine.setReadingsSink(sink); },
	.holdsTail = [](const void* storage) { return static_cast<const OpsMarble*>(storage)->engine.holdsTail(); },
};

const device::TextOps kTextOps { .format = &formatText };

const device::NoteOps kNoteOps {
	.stateBytes = sizeof(OpsMarble),
	.stateAlign = alignof(OpsMarble),
	.construct = [](void* storage) { new (storage) OpsMarble {}; },
	.destruct = [](void* storage) { asMarble(storage)->~OpsMarble(); },
	// THE NOTE TABLE CARRIES NO LONGEST BLOCK: a rack prepares this object once, through the audio table.
	.prepare = [](void* storage, double sampleRate) { asMarble(storage)->engine.prepare(sampleRate); },
	.setFields = [](void* storage, const float* fields, size_t fieldsPresent) {
		asMarble(storage)->setFields(fields, fieldsPresent);
	},
	// **A LISTENER, SO A PASS-THROUGH**: every note goes on down the chain as it came, and with Notes on its onsets are
	// queued for the next process call, where each drops a marble on its sample.
	.processNotes =
	    [](void* storage, const device::NoteEvent* in, size_t inCount, device::NoteEvent* out, size_t outCapacity,
	       size_t* outCount) {
		    const size_t n = std::min(inCount, outCapacity);
		    std::copy(in, in + n, out);
		    *outCount = n;
		    asMarble(storage)->engine.queueNotes(in, n);
	    },
	.listensOnly = true,
	// NOTES OFF IS NO NOTE DEVICE: the host passes it over, so a run that does not listen costs the note road nothing.
	.active = [](const void* storage) { return static_cast<const OpsMarble*>(storage)->engine.target().feedNotes; },
};

} // namespace feathers::fx::marble
