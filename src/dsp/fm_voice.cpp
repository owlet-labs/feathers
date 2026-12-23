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

#include "dsp/compiler_attrs.h"
#include "dsp/fm_voice.h"

#include "dsp/fm_carrier.h"
#include "dsp/fm_voice_reads.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <type_traits>

namespace feathers::fmx {

namespace {

constexpr double kTwoPi = 6.283185307179586;

constexpr double kTwoTo64 = 18446744073709551616.0;
/// A PHASE STEP, cycles per sample (any size: only the fraction of a cycle counts), as a fixed-point step.
inline uint64_t fixedStep(double cyclesPerSample) { return static_cast<uint64_t>((cyclesPerSample - std::floor(cyclesPerSample)) * kTwoTo64); }
/// A fixed-point phase as cycles, 0 up to 1.
inline double phaseOf(uint64_t p) { return static_cast<double>(p) * (1.0 / kTwoTo64); }

/// A SAMPLE SLOT'S FILE FRAMES PER CYCLE OF ITS PHASE: one period at its root key, so a cycle at the root's frequency plays the file at its own speed. 0 with no usable sample.
inline double framesPerCycle(const SlotControls& sc) {
	if (sc.kind != Kind::Sample || !sc.sample.usable()) {
		return 0.0;
	}
	const double rootHz = 440.0 * std::exp2((static_cast<double>(sc.sampleRootKey) - 69.0) / 12.0);
	return sc.sample.rate / rootHz;
}
/// THE FRAMES A PHASE STEP MOVES A SAMPLE SLOT'S READ: the step's cycles times the frames a cycle is.
inline double framesOf(uint64_t step, double perCycle) { return static_cast<double>(step) * (1.0 / kTwoTo64) * perCycle; }
/// THE SAME STEP IN THE TRAVEL'S FIXED POINT (`kSampleTravelUnit` a unit), rounded once per step: the travel is then a sum of integers, so an idle skip of k equal steps is k times the step, exactly.
inline uint64_t travelStep(uint64_t step, double perCycle) {
	const double units = framesOf(step, perCycle) * (1.0 / kSampleTravelUnit);
	return units > 0.0 ? static_cast<uint64_t>(units + 0.5) : 0;
}
inline double travelFrames(uint64_t travel) { return static_cast<double>(travel) * kSampleTravelUnit; }
/// **A SAMPLE SLOT'S REGION FROM ITS CONTROLS**, as the controls play today: from the note's latched Start to End (an End at or before it is the file's end); Loop on is a Forward loop over that
/// whole span with no crossfade; a fade out of `fadeOut` frames before the edge a one-shot runs off; no fade in; forward; the slot's play mode.
/// THE VALUES ARE TAKEN AS SET, not clamped to the file: `sampleRegionRead` makes them sane against the file it reads, so a sample swapped under a note changes no geometry (the travel and the
/// latch are kept; the region is clamped to the new file). The loop's end is End, or the file's end where End is at or before the start (an infinite `loopEnd`, which the read takes as the region's end).
inline SampleRegion regionOf(const SlotControls& sc, double startAt, double frames, double fadeOut) {
	SampleRegion r;
	const double s = std::isfinite(startAt) ? startAt : 0.0;
	r.start = s;
	r.end = sc.sampleEnd;
	r.loop = sc.sampleLoopMode;
	// THE LOOP'S POINTS AS SHARES OF THE LATCHED START .. THE LIVE END (an End at or before the Start is the file's end); at their defaults exactly the region's own ends, as the Loop switch played.
	const double s0 = std::clamp(s, 0.0, std::max(frames, 0.0));
	const double e0 = sc.sampleEnd > s0 ? std::min(sc.sampleEnd, frames) : frames;
	const double share = e0 - s0;
	r.loopStart = sc.sampleLoopStart <= 0.0 ? s : s0 + sc.sampleLoopStart * share;
	r.loopEnd = sc.sampleLoopEnd >= 1.0 ? (sc.sampleEnd > s ? sc.sampleEnd : std::numeric_limits<double>::infinity()) : s0 + sc.sampleLoopEnd * share;
	r.crossfade = sc.sampleCrossfade;
	r.fadeIn = sc.sampleFadeIn;
	r.fadeOut = fadeOut;
	// THE DIRECTION: the speed's sign, turned round by Reverse (so Reverse with a speed below 0 reads forward).
	r.reverse = (sc.sampleSpeed < 0.0) != sc.sampleReverse;
	r.play = sc.samplePlay;
	return r;
}
/// THE READ'S RATE AGAINST THE PHASE: the speed's size, and Key Follow below 1 taking back part of the note's distance from the root (1 at the defaults, exactly).
inline double sampleReadScale(const SlotControls& sc, double noteHz) {
	const double speed = std::fabs(sc.sampleSpeed);
	if (sc.sampleKeyFollow >= 1.0f) {
		return speed;
	}
	const double rootHz = 440.0 * std::exp2((static_cast<double>(sc.sampleRootKey) - 69.0) / 12.0);
	const double k = std::clamp(static_cast<double>(sc.sampleKeyFollow), 0.0, 1.0);
	return noteHz > 0.0 ? speed * std::pow(noteHz / rootHz, k - 1.0) : speed;
}
/// THE FRAMES A CYCLE OF THE PHASE MOVES THE READ: a period at the root, times the read's rate.
inline double travelPerCycleOf(const SlotControls& sc, double noteHz) {
	const double perCycle = framesPerCycle(sc);
	const double scale = sampleReadScale(sc, noteHz);
	return scale == 1.0 ? perCycle : perCycle * scale;
}
/// A travel in frames as the travel's fixed point (rounded; never below 0).
inline uint64_t travelUnits(double frames) { return frames > 0.0 && std::isfinite(frames) ? static_cast<uint64_t>(frames / kSampleTravelUnit + 0.5) : 0; }
/// A ONE-SHOT'S END FADE: 2 ms of the file (at least a frame).
inline double sampleFadeOf(const SlotControls& sc) { return std::max(1.0, 0.002 * sc.sample.rate); }


/// WHERE PART `part` OF `count` STANDS IN THE FAN, -1/2 .. +1/2 of the detune, evenly spaced, lowest first (the synth's own stack's fan, `fanPosition` in plugin/synth.cpp): the middle part of an odd stack is on the note.
inline double partFan(int part, int count) { return count <= 1 ? 0.0 : static_cast<double>(part) / static_cast<double>(count - 1) - 0.5; }
/// THE FREQUENCY RATIO OF A PART: 2 ^ (fan x detune / 1200), exactly 1 at no detune.
inline double partDetuneRatio(int part, int count, float detuneCents) { return detuneCents == 0.0f ? 1.0 : std::exp2(partFan(part, count) * static_cast<double>(detuneCents) / 1200.0); }

inline float mixf(float a, float b, float t) { return a + (b - a) * t; }

/// THE WHITE NOISE at sample `k` of the stream `seed` names: a mixing function of the pair (splitmix64's finaliser), uniform in -1..1.
inline float noiseAt(uint64_t seed, uint64_t k) {
	uint64_t x = seed + k * 0x9E3779B97F4A7C15ull;
	x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
	x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
	x ^= x >> 31;
	return static_cast<float>(static_cast<int32_t>(x >> 32)) * (1.0f / 2147483648.0f);
}

double cornerHz(float color) { return 100.0 * std::pow(200.0, static_cast<double>(std::clamp(color, 0.0f, 1.0f))); }

} // namespace

double snapSemitones(double semitones) {
	// The whole-number ratios k and 1/k: above the note the nearest k in semitones is one of the two integers around 2^(x/12); below it, around its reciprocal.
	const double mag = std::fabs(semitones);
	const double ratio = std::exp2(mag / 12.0);
	const double lo = std::max(1.0, std::floor(ratio));
	const double hi = lo + 1.0;
	const double sLo = 12.0 * std::log2(lo);
	const double sHi = 12.0 * std::log2(hi);
	const double best = (mag - sLo) <= (sHi - mag) ? sLo : sHi;
	return semitones < 0.0 ? -best : best;
}

void Voice::setSampleRate(double hostRate) {
	hostRate_ = hostRate > 0.0 ? hostRate : 48000.0;
	innerRate_ = hostRate_ * kOversample;
	warmShapeTables();
	reset();
}

double Voice::warpSpeed(size_t slot, bool steady, bool right) const {
	// THE MOST THE SLOT'S WARPS CAN SPEED THE READ, for the amounts of the ear asked (the right ear's own where it has them).
	WarpLive to = to_.warp[slot];
	WarpLive from = from_.warp[slot];
	if (right) {
		to.amount = to_.earR[slot].amount;
		from.amount = from_.earR[slot].amount;
	}
	double speed = 1.0;
	for (size_t w = 0; w < 2; ++w) {
		const fmwarp::PhaseWarp type = to.type[w] != fmwarp::PhaseWarp::None || steady ? to.type[w] : from.type[w];
		if (type == fmwarp::PhaseWarp::None) {
			continue;
		}
		const bool edge = fmedge::isEdge(type);
		double s = edge ? fmedge::speedUp(type, to.amount[w]) : fmwarp::speedUp(type, to.amount[w], to.var[w]);
		if (!steady) {
			s = std::max(s, edge ? fmedge::speedUp(type, from.amount[w]) : fmwarp::speedUp(type, from.amount[w], from.var[w]));
		}
		speed *= s;
	}
	return speed;
}

Voice::Live Voice::liveOf(const Controls& c) const {
	Live l;
	for (size_t i = 0; i < static_cast<size_t>(kSlots); ++i) {
		const SlotControls& sc = c.slot[i];
		SlotLive& s = l.s[i];
		s.kind = sc.kind;
		s.level = sc.kind == Kind::Off ? 0.0f : sc.level;
		s.w = normaliseShapes(sc.shapes);
		if (sc.kind == Kind::Basic || sc.kind == Kind::Table || sc.kind == Kind::Sample) { // a Sample slot's pitch is a Basic slot's, so a ratio, Coarse and Fine move it alike
			const double coarse = c.snap ? snapSemitones(static_cast<double>(sc.coarseSemitones)) : static_cast<double>(sc.coarseSemitones);
			s.ratio = static_cast<float>(std::exp2((coarse + static_cast<double>(sc.fineCents) / 100.0) / 12.0));
		}
		else if (sc.kind == Kind::Sub) {
			s.ratio = static_cast<float>(std::exp2(static_cast<double>(std::clamp(sc.octave, -2, 0))));
		}
		const double corner = std::min(cornerHz(sc.color), 0.45 * innerRate_);
		s.noiseCoef = static_cast<float>(1.0 - std::exp(-kTwoPi * corner / innerRate_));
		// A one-pole of white noise has variance coef / (2 - coef) of the white's: restore it, then set the level every colour shares.
		s.position = std::clamp(sc.position, 0.0f, 1.0f);
		for (size_t w = 0; w < 2; ++w) {
			l.warp[i].type[w] = sc.warp[w].type;
			l.warp[i].amount[w] = sc.warp[w].amount;
			l.warp[i].var[w] = sc.warp[w].var;
		}
		l.part[i] = { sc.detuneCents, sc.spread };
		{
			EarLive& er = l.earR[i];
			er.w = sc.right.shapesSet ? normaliseShapes(sc.right.shapes) : s.w;
			er.position = sc.right.position >= 0.0f ? std::clamp(sc.right.position, 0.0f, 1.0f) : s.position;
			bool warpDiffers = false;
			for (size_t w = 0; w < 2; ++w) {
				er.amount[w] = sc.right.warpAmount[w] >= 0.0f ? sc.right.warpAmount[w] : sc.warp[w].amount;
				warpDiffers = warpDiffers || er.amount[w] != sc.warp[w].amount;
			}
			// ONLY WHAT THE KIND READS COUNTS: a Basic slot its shape mix, a Table its position, either and a Sub their warp amounts; a Noise slot none.
			// A STEREO SAMPLE is ear-apart by its nature: the right ear reads the file's second channel.
			const bool stereoSample = sc.kind == Kind::Sample && sc.sample.usable() && sc.sample.channels == 2;
			const bool differs = (sc.kind == Kind::Basic && !(er.w == s.w)) || (sc.kind == Kind::Table && er.position != s.position) || (sc.kind != Kind::Noise && sc.kind != Kind::Off && sc.kind != Kind::Sample && warpDiffers) || stereoSample;
			l.rrMask = static_cast<uint8_t>(l.rrMask | (differs ? 1u << i : 0u));
		}
		l.levelR[i] = sc.kind == Kind::Off ? 0.0f : sc.levelRight >= 0.0f ? sc.levelRight : sc.level;
		l.earMask = static_cast<uint8_t>(l.earMask | (l.levelR[i] != s.level ? 1u << i : 0u));
		s.noiseGain = static_cast<float>(std::sqrt((2.0 - static_cast<double>(s.noiseCoef)) / static_cast<double>(s.noiseCoef)) * 0.6);
	}
	// A ROUTE FROM AN OFF SLOT IS NOTHING (it has no signal), and FM into a Noise slot is nothing (it has no phase): both are zero here, so the render and the idle test read the truth.
	for (int to = 0; to < kSlots - 1; ++to) {
		for (int from = to + 1; from < kSlots; ++from) {
			Route r = c.route[static_cast<size_t>(routeIndex(to, from))];
			if (c.slot[static_cast<size_t>(from)].kind == Kind::Off || c.slot[static_cast<size_t>(to)].kind == Kind::Off) {
				r = {};
			}
			else if (c.slot[static_cast<size_t>(to)].kind == Kind::Noise) {
				r.fm = 0.0f;
			}
			l.route[static_cast<size_t>(routeIndex(to, from))] = r;
		}
	}
	for (size_t r = 0; r < static_cast<size_t>(kRoutes); ++r) {
		l.fmMask = static_cast<uint8_t>(l.fmMask | (l.route[r].fm != 0.0f ? 1u << r : 0u));
		l.arMask = static_cast<uint8_t>(l.arMask | (l.route[r].am != 0.0f || l.route[r].ring != 0.0f ? 1u << r : 0u));
	}
	for (size_t i = 0; i < static_cast<size_t>(kSlots); ++i) {
		l.levelMask = static_cast<uint8_t>(l.levelMask | (l.s[i].level != 0.0f || l.levelR[i] != 0.0f ? 1u << i : 0u));
	}
	l.master = c.master;
	l.width = c.width;
	l.wide = c.width != 0.0f;
	return l;
}

namespace {

/// THE CONTROLS PART WAY FROM `a` TO `b` (t 0..1). A kind is not blended: the slot is the target's unless that is Off, when it is the source's for as long as the level fades out.
template <class Live>
Live blendLive(const Live& a, const Live& b, float t) {
	Live o = b;
	for (size_t i = 0; i < a.s.size(); ++i) {
		auto& s = o.s[i];
		const auto& x = a.s[i];
		const auto& y = b.s[i];
		s.kind = y.kind != Kind::Off ? y.kind : x.kind;
		s.w = { mixf(x.w.sine, y.w.sine, t), mixf(x.w.triangle, y.w.triangle, t), mixf(x.w.saw, y.w.saw, t), mixf(x.w.square, y.w.square, t) };
		s.level = mixf(x.level, y.level, t);
		s.ratio = mixf(x.ratio, y.ratio, t);
		s.noiseCoef = mixf(x.noiseCoef, y.noiseCoef, t);
		s.noiseGain = mixf(x.noiseGain, y.noiseGain, t);
		s.position = mixf(x.position, y.position, t);
		for (size_t w = 0; w < 2; ++w) {
			o.warp[i].type[w] = b.warp[i].type[w] != fmwarp::PhaseWarp::None ? b.warp[i].type[w] : a.warp[i].type[w]; // one going to None fades its amount out
			o.warp[i].amount[w] = mixf(a.warp[i].amount[w], b.warp[i].amount[w], t);
			o.warp[i].var[w] = mixf(a.warp[i].var[w], b.warp[i].var[w], t);
		}
		o.part[i] = { mixf(a.part[i].detune, b.part[i].detune, t), mixf(a.part[i].spread, b.part[i].spread, t) };
	}
	for (size_t r = 0; r < a.route.size(); ++r) {
		o.route[r] = { mixf(a.route[r].fm, b.route[r].fm, t), mixf(a.route[r].am, b.route[r].am, t), mixf(a.route[r].ring, b.route[r].ring, t) };
	}
	o.master = mixf(a.master, b.master, t);
	o.width = mixf(a.width, b.width, t);
	o.fmMask = static_cast<uint8_t>(a.fmMask | b.fmMask);
	o.arMask = static_cast<uint8_t>(a.arMask | b.arMask);
	o.levelMask = static_cast<uint8_t>(a.levelMask | b.levelMask);
	o.earMask = static_cast<uint8_t>(a.earMask | b.earMask);
	o.rrMask = static_cast<uint8_t>(a.rrMask | b.rrMask);
	for (size_t i = 0; i < a.earR.size(); ++i) {
		const auto& x = a.earR[i];
		const auto& y = b.earR[i];
		o.earR[i].w = { mixf(x.w.sine, y.w.sine, t), mixf(x.w.triangle, y.w.triangle, t), mixf(x.w.saw, y.w.saw, t), mixf(x.w.square, y.w.square, t) };
		o.earR[i].position = mixf(x.position, y.position, t);
		for (size_t w = 0; w < 2; ++w) {
			o.earR[i].amount[w] = mixf(x.amount[w], y.amount[w], t);
		}
	}
	for (size_t i = 0; i < a.levelR.size(); ++i) {
		o.levelR[i] = mixf(a.levelR[i], b.levelR[i], t);
	}
	o.wide = a.wide || b.wide;
	return o;
}

} // namespace

void Voice::reset() {
	phase_.fill(0);
	partPhase_ = {};
	partCount_.fill(1);
	noiseSeed_.fill(1);
	noiseCount_.fill(0);
	sampleTravel_ = {};
	sampleStartAt_.fill(0.0);
	sampleLatchPending_ = true;
	sampleBias_ = {};
	sampleReleased_.fill(false);
	sampleReleasedAt_ = {};
	sampleRegionValid_.fill(false);
	sampleDoneHost_.fill(-1);
	sampleHaltHost_.fill(-1);
	noiseState_.fill(0.0f);
	decL_.reset();
	decR_.reset();
	rightStale_ = true;
	silentHost_ = 0;
	decimatorsCleared_ = false;
	slotSilentHost_.fill(0);
	edgeValid_ = {};
	rf_ = {};
	edgeValidP_ = {};
	resetExternal();
	for (size_t i = 0; i < decSlotL_.size(); ++i) {
		decSlotL_[i].reset();
		decSlotR_[i].reset();
	}
	from_ = to_ = liveOf(target_);
	rampDone_ = rampLength_ = kRampHost;
	sinceChange_ = 0;
}

void Voice::noteOn(double hz, uint32_t seed) {
	noteHz_ = hz;
	for (size_t i = 0; i < static_cast<size_t>(kSlots); ++i) {
		phase_[i] = fixedStep(static_cast<double>(target_.slot[i].phaseTurns));
		// A SAMPLE SLOT STARTS AT ITS START at every note (its one part; a later parts mode must restart each part here too).
		sampleTravel_[i] = {}; // every part restarts at the play point
		sampleBias_[i] = {};
		sampleReleased_[i] = false;
		sampleReleasedAt_[i] = {};
		sampleRegionValid_[i] = false; // the first call's region is the note's own: nothing to rebase against
		sampleDoneHost_[i] = -1;
		sampleHaltHost_[i] = -1;
		// THE PARTS, taken from the controls as they stand: Noise and Off play one (uncorrelated copies of noise are one noise); part 0 starts where a lone slot does, the rest a golden-ratio step apart.
		const Kind kind = target_.slot[i].kind;
		partCount_[i] = kind == Kind::Noise || kind == Kind::Off ? 1 : std::clamp(target_.slot[i].parts, 1, kMaxParts);
		for (int p = 1; p < kMaxParts; ++p) {
			partPhase_[i][static_cast<size_t>(p)] = fixedStep(static_cast<double>(target_.slot[i].phaseTurns) + (alignPartsForTest_ ? 0.0 : static_cast<double>(p) * kPartPhaseStep));
		}
		uint32_t z = (seed + static_cast<uint32_t>(i) * 0x85EBCA6Bu) * 2654435761u + 0x9E3779B9u;
		z ^= z >> 15;
		z *= 2246822519u;
		z ^= z >> 13;
		noiseSeed_[i] = (static_cast<uint64_t>(z) << 32) | static_cast<uint64_t>(z * 2654435761u);
		noiseCount_[i] = 0;
		noiseState_[i] = 0.0f;
	}
	decL_.reset();
	decR_.reset();
	rightStale_ = true;
	silentHost_ = 0;
	decimatorsCleared_ = false;
	slotSilentHost_.fill(0);
	edgeValid_ = {};
	rf_ = {};
	edgeValidP_ = {};
	resetExternal();
	for (size_t i = 0; i < decSlotL_.size(); ++i) {
		decSlotL_[i].reset();
		decSlotR_[i].reset();
	}
	from_ = to_ = liveOf(target_);
	rampDone_ = rampLength_ = kRampHost;
	sinceChange_ = 0;
	sampleLatchPending_ = true; // the Start is latched at the note's first rendered sample, as it is then applied (a retrigger and a steal come through here too)
}

SampleGate Voice::sampleGateOf(size_t i, size_t part) const noexcept { return SampleGate { sampleReleased_[i], travelFrames(sampleReleasedAt_[i][part]) }; }

void Voice::refreshSampleRegion(size_t i) {
	const SlotControls& sc = target_.slot[i];
	if (sc.kind != Kind::Sample) {
		return;
	}
	const double frames = sc.sample.usable() ? sc.sample.frames : 0.0;
	const double fadeOut = sc.sampleFadeOut < 0.0 ? (sc.sample.usable() ? sampleFadeOf(sc) : 1.0) : sc.sampleFadeOut; // below 0: the end fade as it always was, 2 ms of the file
	const SampleRegion next = regionOf(sc, sampleStartAt_[i], frames, fadeOut);
	// A SAMPLE SWAPPED UNDER THE NOTE (a new serial) keeps the travel and the latch: nothing is rebased, the region is read against the new file.
	const bool swapped = sampleRegionSerial_[i] != sc.sampleSerial;
	sampleRegionSerial_[i] = sc.sampleSerial;
	if (sampleRegionValid_[i] && !swapped && frames >= 1.0 && sampleDoneHost_[i] < 0 && sampleGeometryDiffers(sampleRegion_[i], next)) {
		// THE HEAD STAYS WHERE IT IS: the travel the new geometry puts it at, kept as a bias over the steps (fixed point), and the key moved with it.
		// EACH PART IS REBASED against the same old and new region, from its own travel and latch.
		for (size_t p = 0; p < static_cast<size_t>(partCount_[i]); ++p) {
			const SampleRebase r = sampleRebase(travelFrames(sampleTravelOf(i, p)), sampleGateOf(i, p), sampleRegion_[i], next, frames);
			sampleBias_[i][p] = static_cast<int64_t>(travelUnits(r.travel)) - static_cast<int64_t>(sampleTravel_[i][p]);
			if (sampleReleased_[i]) {
				sampleReleasedAt_[i][p] = travelUnits(r.gate.releasedAt);
			}
		}
		sampleRegion_[i] = next;
		noteSampleRunOff(i); // a free read the new geometry leaves past its edge has run off, as the read would say
		return;
	}
	sampleRegion_[i] = next;
	sampleRegionValid_[i] = true;
}

SampleHead Voice::samplePartHeadForTest(int slot, int part) const {
	const size_t i = static_cast<size_t>(slot);
	const size_t p = static_cast<size_t>(part);
	const SlotControls& sc = target_.slot[i];
	return sampleHeadAt(travelFrames(sampleTravelOf(i, p)), sampleRegion_[i], sc.sample.usable() ? sc.sample.frames : 0.0, sampleGateOf(i, p));
}

void Voice::release() {
	for (size_t i = 0; i < static_cast<size_t>(kSlots); ++i) {
		if (!sampleReleased_[i]) {
			sampleReleased_[i] = true;
			for (size_t p = 0; p < static_cast<size_t>(kMaxParts); ++p) {
				sampleReleasedAt_[i][p] = sampleTravelOf(i, p);
			}
			// A READ HELD STILL AT THE RELEASE (it advances under `kHaltedAdvance` a host sample: Speed 0, or so slow it would never run off) NEVER RUNS OFF, so nothing would end it: it fades out instead, Gated or One-shot, over Fade Out (its 2 ms
			// default when none is set) in HOST time (a fade by travel would stall with the travel), then leaves the mix. LATCHED HERE: a speed moved off 0 afterwards changes neither.
			const SlotControls& sc = target_.slot[i];
			if (sc.kind == Kind::Sample && sc.sample.usable() && std::fabs(sampleAdvancePerHost(i)) < kHaltedAdvance && sampleHaltHost_[i] < 0) {
				const double fadeFrames = sc.sampleFadeOut > 0.0 ? sc.sampleFadeOut : sampleFadeOf(sc);
				sampleHaltHost_[i] = 0;
				sampleHaltLength_[i] = std::max(1, static_cast<int>(std::lround(fadeFrames / sc.sample.rate * hostRate_)));
			}
		}
	}
}

double Voice::sampleAdvancePerHost(size_t i) const {
	// THE EFFECTIVE ADVANCE: the frames the read moves a host sample now, as the controls stand (the speed as modulated, Key Follow, the slot's pitch against the note, the rates):
	// cycles a host sample times the frames a cycle moves the read.
	const SlotControls& sc = target_.slot[i];
	// A STACK'S PARTS move at the fan's detuned rates: the read is held still only when its fastest part is, so the top of the fan stands for it.
	const int parts = partCount_[i];
	const double top = parts > 1 ? std::max(partDetuneRatio(0, parts, to_.part[i].detune), partDetuneRatio(parts - 1, parts, to_.part[i].detune)) : 1.0;
	const double cyclesPerHost = noteHz_ * static_cast<double>(to_.s[i].ratio) * top / hostRate_;
	return cyclesPerHost * travelPerCycleOf(sc, noteHz_) * (sc.sampleSpeed < 0.0 ? -1.0 : 1.0);
}

void Voice::advanceSampleHalt(size_t i, int n) {
	if (sampleHaltHost_[i] < 0) {
		return;
	}
	sampleHaltHost_[i] = std::min(sampleHaltHost_[i] + n, sampleHaltLength_[i]);
	if (sampleHaltHost_[i] >= sampleHaltLength_[i] && sampleDoneHost_[i] < 0) {
		sampleDoneHost_[i] = 0; // faded out: out of the mix from the next call, its tail ringing out
	}
}

bool Voice::sampleQuiet() const noexcept {
	bool any = false;
	for (size_t i = 0; i < static_cast<size_t>(kSlots); ++i) {
		const SlotControls& sc = target_.slot[i];
		if (sc.kind != Kind::Sample) {
			continue;
		}
		any = true;
		if (sc.sample.usable() && sampleDoneHost_[i] <= kSilentTail) {
			return false;
		}
	}
	return any;
}

bool Voice::sampleHolding() const noexcept {
	for (size_t i = 0; i < static_cast<size_t>(kSlots); ++i) {
		const SlotControls& sc = target_.slot[i];
		// FROM THE OUTPUT: a read that has not rung out (run off, then its tail through the decimators), whatever its frames; an all-zero file (its stamped peak) holds nothing. This is the SAMPLE SLOT'S hold
		// only: it ends while other slots may still sound, which is correct (they end by the voice's own rules, as they did before there was a hold).
		if (sc.kind == Kind::Sample && sc.samplePlay == SamplePlay::OneShot && sc.sample.usable() && sc.sample.peak > 0.0f && sampleDoneHost_[i] <= kSilentTail) {
			return true;
		}
	}
	return false;
}

void Voice::noteSampleRunOff(size_t i) {
	const SlotControls& sc = target_.slot[i];
	if (sc.kind != Kind::Sample || !sc.sample.usable() || sampleDoneHost_[i] >= 0) {
		return;
	}
	if (!sampleRegionValid_[i]) {
		return;
	}
	for (size_t p = 0; p < static_cast<size_t>(partCount_[i]); ++p) {
		if (!sampleRegionRead(travelFrames(sampleTravelOf(i, p)), sampleRegion_[i], sc.sample.frames, sampleGateOf(i, p)).finished) {
			return; // a stack has run off only when every part has
		}
	}
	sampleDoneHost_[i] = 0; // monotone: a read nothing holds only travels further past the edge
}

void Voice::setControls(const Controls& c) {
	if (c == target_) {
		return;
	}
	// FROM WHERE THE RAMP NOW STANDS, so a second change in mid-ramp does not jump.
	const Live next = liveOf(c);
	Live now = to_;
	if (rampDone_ < rampLength_) {
		now = blendLive(from_, to_, static_cast<float>(rampDone_) / static_cast<float>(rampLength_));
	}
	from_ = now;
	to_ = next;
	target_ = c;
	rampDone_ = 0;
	rampLength_ = std::clamp(sinceChange_, kRampHost, kRampMaxHost);
	sinceChange_ = 0;
}

void Voice::renderMono(float* out, int n) {
	rightStale_ = true;
	render(out, nullptr, n, false);
}

void Voice::resetExternal() {
	extLast_.fill(0.0f);
	extWindowMax_.fill(0.0f);
	extBound_.fill(0.0f);
	windowPos_ = 0;
}

void Voice::setSplitOutputs(float* const slotLeft[kSlots], float* const slotRight[kSlots]) {
	for (size_t i = 0; i < static_cast<size_t>(kSlots); ++i) {
		splitOutL_[i] = slotLeft != nullptr ? slotLeft[i] : nullptr;
		splitOutR_[i] = slotRight != nullptr ? slotRight[i] : nullptr;
	}
}

void Voice::renderSplitMono(float* mix, float* const slotOut[kSlots], int n) {
	rightStale_ = true;
	setSplitOutputs(slotOut, nullptr);
	render(mix, nullptr, n, false, true);
}

/// THE RIGHT EAR'S HISTORY IS THE LEFT'S until a stereo call has run: every right decimator, the voice's and each kept-apart slot's, takes the left one's state, so a call that turns stereo mid-note starts the right ear where the left stands and steps nothing.
void Voice::adoptLeftHistory() {
	if (!rightStale_) {
		return;
	}
	static_assert(std::is_trivially_copyable_v<Halfband4x>, "the right ear adopts the left's decimator by copying its state");
	decR_ = decL_;
	decSlotR_ = decSlotL_;
	rightStale_ = false;
}

void Voice::renderSplitStereo(float* left, float* right, float* const slotLeft[kSlots], float* const slotRight[kSlots], int n) {
	adoptLeftHistory();
	setSplitOutputs(slotLeft, slotRight);
	render(left, right, n, true, true);
}

void Voice::renderStereo(float* left, float* right, int n) {
	adoptLeftHistory();
	render(left, right, n, true);
}

void Voice::render(float* left, float* right, int n, bool stereo, bool split) {
	if (!beginCall(left, right, n, stereo, split)) {
		return;
	}
	renderSlots(kSlots - 1, 0);
	endCall();
}

bool Voice::beginCall(float* left, float* right, int n, bool stereo, bool split) {
	call_.active = false;
	// The right ear's history is the left's until a stereo call has run (the same step the entry points above take; a second time it does nothing).
	if (stereo) {
		adoptLeftHistory();
	}
	else {
		rightStale_ = true;
	}
	const uint8_t splitMask = split ? splitMask_ : static_cast<uint8_t>(0);
	n = std::clamp(n - n % 4, 0, kMaxHost);
	if (extMask_ != 0) {
		n = std::min(n, kExtWindow - windowPos_); // a call never straddles a window of the slope bound (see `setExternal`)
	}
	if (n == 0) {
		return false;
	}
	const int inner = n * kOversample;
	// THE CONTROLS AT EACH HOST SAMPLE: a ramp is in host samples from the change, so the result does not depend on how calls were chopped. With no ramp running (the usual
	// call) every sample reads the one `to_`, and nothing is built.
	const bool steady = rampDone_ >= rampLength_;
	std::array<Live, kMaxHost>& live = live_; // a member: a stack array of them would be constructed on every call, steady or not
	if (!steady) {
		for (int i = 0; i < n; ++i) {
			const int step = rampDone_ + i + 1;
			live[static_cast<size_t>(i)] = step >= rampLength_ ? to_ : blendLive(from_, to_, static_cast<float>(step) / static_cast<float>(rampLength_));
		}
	}
	const auto at = [&](int host) -> const Live& { return steady ? to_ : live[static_cast<size_t>(host)]; };
	if (trace_ != nullptr) { // test only (null in the plugin): the applied value, sample by sample
		const auto i = static_cast<size_t>(probeIndex_);
		for (int host = 0; host < n; ++host) {
			const Live& l = at(host);
			trace_->push_back(probe_ == Probe::RouteFm ? l.route[i].fm : probe_ == Probe::RouteAm ? l.route[i].am : probe_ == Probe::RouteRing ? l.route[i].ring
			                  : probe_ == Probe::Master ? l.master : probe_ == Probe::Width ? l.width : probe_ == Probe::Level ? l.s[i].level : probe_ == Probe::Ratio ? l.s[i].ratio : probe_ == Probe::Position ? l.s[i].position
			                  : probe_ == Probe::WarpVar0 ? l.warp[i].var[0] : probe_ == Probe::WarpVar1 ? l.warp[i].var[1] : l.s[i].w.saw);
		}
	}
	rampDone_ = std::min(rampLength_, rampDone_ + n);
	sinceChange_ = std::min(kRampMaxHost, sinceChange_ + n);

	// THE NOTE'S FIRST RENDERED SAMPLE latches each Sample slot's Start as it is applied now.
	// Then each Sample slot's region for this call, any geometry change rebased.
	if (sampleLatchPending_) {
		for (size_t i = 0; i < static_cast<size_t>(kSlots); ++i) {
			sampleStartAt_[i] = target_.slot[i].sampleStart;
		}
		sampleLatchPending_ = false;
	}
	for (size_t i = 0; i < static_cast<size_t>(kSlots); ++i) {
		if (target_.slot[i].kind == Kind::Sample) {
			refreshSampleRegion(i);
		}
	}
	// WHAT EACH SLOT IS THIS CALL: the target's kind, or while it fades out to Off the kind it was.
	std::array<Kind, kSlots> kind {};
	for (size_t i = 0; i < static_cast<size_t>(kSlots); ++i) {
		kind[i] = to_.s[i].kind != Kind::Off ? to_.s[i].kind : (steady ? Kind::Off : from_.s[i].kind);
	}
	// EITHER END OF A RAMP counts: a thing is live if the controls it ramps from or to make it so (the masks of a mid-ramp `from_` already hold both of its ends).
	const uint8_t fmMask = static_cast<uint8_t>(to_.fmMask | (steady ? 0 : from_.fmMask));
	const uint8_t arMask = static_cast<uint8_t>(to_.arMask | (steady ? 0 : from_.arMask));
	const uint8_t levelMask = static_cast<uint8_t>(to_.levelMask | (steady ? 0 : from_.levelMask));
	const bool anyWidth = to_.wide || (!steady && from_.wide);
	const auto hasFm = [&](int to, int from) { return ((fmMask >> routeIndex(to, from)) & 1u) != 0; };
	const auto hasAmRing = [&](int to, int from) { return ((arMask >> routeIndex(to, from)) & 1u) != 0; };
	// WHICH SLOTS DO ANYTHING: one that is out of the mix and reaches nothing is not rendered (its phase, or its noise stream, goes on by the same steps, so what a call sounds like
	// never depends on which slots stood idle before it). Off moves nothing and costs nothing. A modulator is used when a used slot takes from it.
	std::array<bool, kSlots> used {};
	std::array<bool, kSlots> source {}; // some used slot takes from it: its signal is kept for them
	for (int i = 0; i < kSlots; ++i) {
		const size_t si = static_cast<size_t>(i);
		if (kind[si] == Kind::Off) {
			continue;
		}
		if (kind[si] == Kind::Sample && !target_.slot[si].sample.usable()) {
			// A SAMPLE SLOT WITH NO SAMPLE adds exact zero: out of the mix and reaching nothing, so a voice with nothing else reaches exact zero (its travel goes on, idle). NOTE: a sample
			// cleared (or swapped to none) WHILE IT SOUNDS steps the output, because the sample itself vanishes at the drain; this only takes the silent slot out of the mix. A crossfade
			// on a swap is an open item (it would need the outgoing buffers kept past the drain).
			continue;
		}
		if (kind[si] == Kind::Sample && sampleDoneHost_[si] >= 0) {
			// A READ THAT RAN OFF ITS REGION (Gated or One-shot; for the rest of the note) adds exact zero to the mix and to every slot it reaches: out of both (its travel goes on as an idle
			// slot's), its tail ringing out, so a voice with nothing else to say reaches exact zero and can be let go.
			sampleDoneHost_[si] = std::min(sampleDoneHost_[si] + n, 2 * kSilentTail);
			continue;
		}
		bool u = ((levelMask >> i) & 1u) != 0;
		for (int to = 0; to < i; ++to) {
			if (used[static_cast<size_t>(to)] && (hasFm(to, i) || hasAmRing(to, i))) {
				u = true;
				source[si] = true;
			}
		}
		used[si] = u;
	}
	// THE TWO EARS DIFFER only where Width is up and an FM reaches (directly, or through a slot that differs): those are rendered twice.
	// A SLOT WITH SPREAD pans its parts apart, so its mix has two different ears, whatever Width says.
	bool anySpread = false;
	for (size_t i = 0; i < static_cast<size_t>(kSlots); ++i) {
		anySpread = anySpread || (partCount_[i] > 1 && kind[i] != Kind::Noise && kind[i] != Kind::Off && (to_.part[i].spread != 0.0f || (!steady && from_.part[i].spread != 0.0f)));
	}
	// A SLOT WHOSE EARS ARE GIVEN DIFFERENT LEVELS has two different ears in the mix too (its signal is the same; only the gains differ), so the mix is two-eared; it makes no receiver dependent, the modulator being taken before the level.
	const uint8_t earMask = static_cast<uint8_t>(to_.earMask | (steady ? 0 : from_.earMask));
	bool anyEarLevel = false;
	for (size_t i = 0; i < static_cast<size_t>(kSlots); ++i) {
		anyEarLevel = anyEarLevel || (used[i] && ((earMask >> i) & 1u) != 0);
	}
	// A SLOT WITH ITS OWN SHAPE WEIGHTS, POSITION OR WARP AMOUNTS FOR THE RIGHT EAR is rendered once for each ear, as a slot Width reaches is; whatever takes from a slot whose ears differ (FM, AM or ring) differs in its ears too.
	const uint8_t rrMask = static_cast<uint8_t>(to_.rrMask | (steady ? 0 : from_.rrMask));
	std::array<bool, kSlots> rr {};
	bool anyRr = false;
	for (size_t i = 0; i < static_cast<size_t>(kSlots); ++i) {
		rr[i] = used[i] && ((rrMask >> i) & 1u) != 0;
		anyRr = anyRr || rr[i];
	}
	const bool wide = stereo && (anyWidth || anySpread || anyEarLevel || anyRr);
	std::array<bool, kSlots> dep {};
	if (stereo && (anyWidth || anySpread || anyRr)) {
		const bool widthRoad = anyWidth || anySpread; // where Width or Spread is up, any FM into a slot is two-eared (the right ear's polarity); otherwise only from a slot whose ears differ
		for (int i = kSlots - 1; i >= 0; --i) {
			const size_t si = static_cast<size_t>(i);
			dep[si] = rr[si];
			for (int from = i + 1; from < kSlots; ++from) {
				const size_t sf = static_cast<size_t>(from);
				if (used[si] && used[sf] && (dep[sf] ? (hasFm(i, from) || hasAmRing(i, from)) : (widthRoad && hasFm(i, from)))) {
					dep[si] = true;
				}
			}
		}
	}

	// EACH RECEIVING SLOT'S MIP, ONCE FOR THE CALL, for the highest frequency FM can drive it to; the indices are scaled so that stays under the cap. A slot whose ears are rendered apart has a plan for each ear (the right
	// ear's from its own values), so each ear is the render a slot of that ear's values would make; a call with no such slot has one plan, and the right ear's is a copy.
	std::array<double, kSlots> freqHz {}, freqHzR {}; // the most each slot's own frequency can be, Hz (a noise slot: its corner, a power, so only where FM takes from it)
	std::array<float, kSlots> scale { 1.0f, 1.0f, 1.0f, 1.0f }, scaleR { 1.0f, 1.0f, 1.0f, 1.0f };
	std::array<int, kSlots> mip {}, mipR {};
	const auto plan = [&](bool right, std::array<double, kSlots>& fz, std::array<float, kSlots>& sc, std::array<int, kSlots>& mp, std::array<double, kSlots>& devBase) {
		for (size_t i = 0; i < static_cast<size_t>(kSlots); ++i) {
			if (!used[i]) {
				continue;
			}
			if (kind[i] == Kind::Noise) {
				fz[i] = source[i] ? std::min(cornerHz(target_.slot[i].color), 0.45 * innerRate_) : 0.0;
			}
			else {
				fz[i] = noteHz_ * static_cast<double>(std::max(from_.s[i].ratio, to_.s[i].ratio));
				// A PHASE WARP SPEEDS THE READ: the frequency FM and the mip see is the slot's own times the most the warps can speed the phase map (both slots multiply); one that is not there changes nothing, not even a bit.
				const double speed = warpSpeed(i, steady, right && rr[i]);
				if (speed != 1.0) {
					fz[i] *= speed;
				}
				// A STACKED SLOT'S TOP is its highest part: the fan is half its width above the note, so the mip and the index scale are those of that frequency.
				if (partCount_[i] > 1) {
					const double width = std::max(std::fabs(static_cast<double>(from_.part[i].detune)), std::fabs(static_cast<double>(to_.part[i].detune)));
					if (width > 0.0) {
						fz[i] *= std::exp2(0.5 * width / 1200.0);
					}
				}
			}
		}
		for (int to = 0; to < kSlots; ++to) {
			const size_t st = static_cast<size_t>(to);
			if (!right) {
				lastLive_[st] = used[st];
			}
			if (!used[st]) {
				continue;
			}
			double deviation = 0.0;
			for (int from = to + 1; from < kSlots; ++from) {
				if (((extMask_ >> from) & 1u) != 0) {
					continue; // taken from outside: its share of the deviation is added once its signal is there
				}
				if (hasFm(to, from) && used[static_cast<size_t>(from)]) {
					const Route& a = from_.route[static_cast<size_t>(routeIndex(to, from))];
					const Route& b = to_.route[static_cast<size_t>(routeIndex(to, from))];
					deviation += kTwoPi * static_cast<double>(std::max(a.fm, b.fm)) * fz[static_cast<size_t>(from)];
				}
			}
			devBase[st] = deviation;
			double top = fz[st];
			if (deviation > 0.0) {
				sc[st] = static_cast<float>(std::clamp((kFmTopCapHz - fz[st]) / deviation, 0.0, 1.0));
				top = std::min(fz[st] + deviation * static_cast<double>(sc[st]), kFmTopCapHz);
			}
			mp[st] = kind[st] == Kind::Basic || kind[st] == Kind::Table ? shapesMipFor(top, hostRate_) : 0;
			if (!right) {
				lastDeviation_[st] = deviation;
				lastMip_[st] = mp[st];
				lastFmScale_[st] = sc[st];
			}
		}
	};
	plan(false, freqHz, scale, mip, call_.devBase);
	if (anyRr) {
		plan(true, freqHzR, scaleR, mipR, call_.devBaseR);
	}
	else {
		freqHzR = freqHz;
		scaleR = scale;
		mipR = mip;
		call_.devBaseR = call_.devBase;
	}

	std::array<float, kMaxInner>& mixL = call_.mixL;
	std::array<float, kMaxInner>& mixR = call_.mixR;
	std::fill_n(mixL.data(), inner, 0.0f);
	if (wide) {
		std::fill_n(mixR.data(), inner, 0.0f);
	}
	// THE SLOTS KEPT APART get a mix of their own each (zeroed here, filled by the slot's render, decimated below).
	std::array<std::array<float, kMaxInner>, kSlots>& slotMixL = call_.slotMixL;
	std::array<std::array<float, kMaxInner>, kSlots>& slotMixR = call_.slotMixR;
	for (size_t i = 0; i < static_cast<size_t>(kSlots); ++i) {
		if (((splitMask >> i) & 1u) != 0) {
			std::fill_n(slotMixL[i].data(), inner, 0.0f);
			std::fill_n(slotMixR[i].data(), inner, 0.0f);
		}
	}


	// WHAT THE SLOTS' RENDERS AND THE END OF THE CALL READ, kept for them (`renderSlots`, `endCall`).
	call_.left = left;
	call_.right = right;
	call_.n = n;
	call_.inner = inner;
	call_.stereo = stereo;
	call_.wide = wide;
	call_.steady = steady;
	call_.splitMask = splitMask;
	call_.kind = kind;
	call_.fmMask = fmMask;
	call_.arMask = arMask;
	call_.earMask = earMask;
	call_.rrMask = rrMask;
	call_.used = used;
	call_.source = source;
	call_.dep = dep;
	call_.scale = scale;
	call_.mip = mip;
	call_.freqHz = freqHz;
	call_.scaleR = scaleR;
	call_.mipR = mipR;
	call_.freqHzR = freqHzR;
	call_.extMask = extMask_;
	call_.extPtr.fill(nullptr);
	call_.apartDone = 0;
	call_.extSlope.fill(0.0f);
	call_.active = true;
	return true;
}

void Voice::setExternal(int slot, const float* m4x) {
	if (!call_.active || slot < 0 || slot >= kSlots) {
		return;
	}
	const size_t s = static_cast<size_t>(slot);
	call_.extPtr[s] = m4x;
	// THE SLOPE BOUND, once over the call's whole 4x buffer (the sample before it is the last of the call before): the most the signal moves in one inner step.
	float prev = extLast_[s];
	float worst = extWindowMax_[s];
	for (int j = 0; j < call_.inner; ++j) {
		worst = std::max(worst, std::fabs(m4x[j] - prev));
		prev = m4x[j];
	}
	extLast_[s] = prev;
	extWindowMax_[s] = worst;
	call_.extSlope[s] = extBound_[s]; // the bound in force is the last window's, whole: the same for every call inside this window
}

void Voice::refreshReceiver(int to) {
	const size_t st = static_cast<size_t>(to);
	double external = 0.0;
	for (int from = to + 1; from < kSlots; ++from) {
		if (((call_.extMask >> from) & 1u) != 0 && ((call_.fmMask >> routeIndex(to, from)) & 1u) != 0) {
			const Route& a = from_.route[static_cast<size_t>(routeIndex(to, from))];
			const Route& b = to_.route[static_cast<size_t>(routeIndex(to, from))];
			// index (cycles per unit) x the most the signal moves per inner step x the inner rate: the most Hz the signal can push the receiver's frequency by.
			external += static_cast<double>(std::max(a.fm, b.fm)) * static_cast<double>(call_.extSlope[static_cast<size_t>(from)]) * innerRate_;
		}
	}
	// THE LEFT EAR'S PLAN, then the right's (the same where no slot's ears are rendered apart).
	const auto replan = [&](double base, double f, float& sc, int& mp) {
		const double deviation = base + external;
		double top = f;
		float s2 = 1.0f;
		if (deviation > 0.0) {
			s2 = static_cast<float>(std::clamp((kFmTopCapHz - f) / deviation, 0.0, 1.0));
			top = std::min(f + deviation * static_cast<double>(s2), kFmTopCapHz);
		}
		sc = s2;
		mp = call_.kind[st] == Kind::Basic || call_.kind[st] == Kind::Table ? shapesMipFor(top, hostRate_) : 0;
		return deviation;
	};
	lastDeviation_[st] = replan(call_.devBase[st], call_.freqHz[st], call_.scale[st], call_.mip[st]);
	(void)replan(call_.devBaseR[st], call_.freqHzR[st], call_.scaleR[st], call_.mipR[st]);
	lastMip_[st] = call_.mip[st];
	lastFmScale_[st] = call_.scale[st];
}

void Voice::renderSlots(int hi, int lo) {
	if (!call_.active) {
		return;
	}
	const int n = call_.n;
	const int inner = call_.inner;
	const bool steady = call_.steady;
	const bool wide = call_.wide;
	const uint8_t splitMask = call_.splitMask;
	const std::array<Kind, kSlots>& kind = call_.kind;
	const std::array<bool, kSlots>& used = call_.used;
	const std::array<bool, kSlots>& source = call_.source;
	const std::array<bool, kSlots>& dep = call_.dep;
	const uint8_t extMask = call_.extMask;
	static constexpr std::array<float, kMaxInner> kSilence {}; // what a signal from outside reads as before it has arrived
	const uint8_t fmMask = call_.fmMask;
	const uint8_t arMask = call_.arMask;
	const uint8_t earMask = call_.earMask;
	const uint8_t rrMask = call_.rrMask;
	const auto hasFm = [&](int to, int from) { return ((fmMask >> routeIndex(to, from)) & 1u) != 0; };
	const auto hasAmRing = [&](int to, int from) { return ((arMask >> routeIndex(to, from)) & 1u) != 0; };
	std::array<Live, kMaxHost>& live = live_;
	const auto at = [&](int host) -> const Live& { return steady ? to_ : live[static_cast<size_t>(host)]; };
	auto& buf = call_.buf;
	auto& mixL = call_.mixL;
	auto& mixR = call_.mixR;
	auto& slotMixL = call_.slotMixL;
	auto& slotMixR = call_.slotMixR;
	const double innerHz = 1.0 / innerRate_;
	// THE SLOTS, D BACK TO A: a slot takes only from later ones, so what it takes is already rendered.
	for (int i = hi; i >= lo; --i) {
		const size_t si = static_cast<size_t>(i);
		if (kind[si] == Kind::Off) {
			continue;
		}
		if (((extMask >> i) & 1u) != 0 && ((splitMask >> i) & 1u) == 0) {
			continue; // its signal is the caller's: nothing of it is rendered here (it is used all the same when a used slot takes from it)
		}
		// A RECEIVER OF A SIGNAL FROM OUTSIDE takes its mip and its index scale from that signal's measured slope, now that it is there.
		if (used[si] && extMask != 0) {
			for (int from = i + 1; from < kSlots; ++from) {
				if (((extMask >> from) & 1u) != 0 && hasFm(i, from)) {
					refreshReceiver(i);
					break;
				}
			}
		}
		if (!used[si]) {
			// Idle: the same amount of time passes, in one step where the controls are steady.
			if (kind[si] == Kind::Noise) {
				noiseCount_[si] += static_cast<uint64_t>(inner);
			}
			else if (partCount_[si] > 1) {
				// A STACKED SLOT: every part by its own step (part 0 is on `phase_`), host sample by host sample, as a lone slot's is when its ratio moves.
				const double perCycleIdle = kind[si] == Kind::Sample ? travelPerCycleOf(target_.slot[si], noteHz_) : 0.0;
				for (int p = 0; p < partCount_[si]; ++p) {
					uint64_t& pp = p == 0 ? phase_[si] : partPhase_[si][static_cast<size_t>(p)];
					for (int h = 0; h < n; ++h) {
						const Live& lh = at(h);
						const uint64_t step = fixedStep(noteHz_ * static_cast<double>(lh.s[si].ratio) * partDetuneRatio(p, partCount_[si], lh.part[si].detune) * innerHz);
						pp += 4 * step;
						if (perCycleIdle != 0.0) {
							sampleTravel_[si][static_cast<size_t>(p)] += 4 * travelStep(step, perCycleIdle); // EACH PART'S READ MOVES WITH ITS PHASE, idle or not
						}
					}
				}
			}
			else if (steady) {
				phase_[si] += static_cast<uint64_t>(4 * n) * fixedStep(noteHz_ * static_cast<double>(to_.s[si].ratio) * innerHz); // the same sum, exactly
				if (kind[si] == Kind::Sample) {
					sampleTravel_[si][0] += static_cast<uint64_t>(4 * n) * travelStep(fixedStep(noteHz_ * static_cast<double>(to_.s[si].ratio) * innerHz), travelPerCycleOf(target_.slot[si], noteHz_)); // the same sum, exactly
				}
			}
			else {
				const double perCycle = kind[si] == Kind::Sample ? travelPerCycleOf(target_.slot[si], noteHz_) : 0.0;
				for (int h = 0; h < n; ++h) {
					const uint64_t step = fixedStep(noteHz_ * static_cast<double>(at(h).s[si].ratio) * innerHz);
					phase_[si] += 4 * step;
					if (perCycle != 0.0) {
						sampleTravel_[si][0] += 4 * travelStep(step, perCycle); // A SAMPLE SLOT'S READ MOVES WITH ITS PHASE, idle or not
					}
				}
			}
			if (kind[si] == Kind::Sample) {
				noteSampleRunOff(si); // a One-shot can run off while it stands idle
				advanceSampleHalt(si, n);
			}
			continue;
		}
		std::array<bool, kSlots> fmFrom {}, arFrom {};
		bool anyFm = false, anyAr = false;
		for (int from = i + 1; from < kSlots; ++from) {
			const size_t sf = static_cast<size_t>(from);
			fmFrom[sf] = hasFm(i, from) && used[sf];
			arFrom[sf] = hasAmRing(i, from) && used[sf];
			anyFm = anyFm || fmFrom[sf];
			anyAr = anyAr || arFrom[sf];
		}
		const int ears = dep[si] ? 2 : 1;
		const uint64_t phStart = phase_[si];
		// A SAMPLE SLOT'S READ, every ear from where the call found it (the left ear's end is kept, as its phase's is), and what it plays: the frames, the loop, and a short fade at a one-shot's end.
		const bool isSampleSlot = kind[si] == Kind::Sample;
		const SlotControls& sampleSc = target_.slot[si];
		const double perCycle = isSampleSlot ? framesPerCycle(sampleSc) : 0.0; // a cycle of phase modulation moves the read a period at the root
		const double travelPerCycle = isSampleSlot ? travelPerCycleOf(sampleSc, noteHz_) : 0.0; // the read's own travel: that, times its rate (speed, key follow)
		const std::array<uint64_t, kMaxParts> travelStart = sampleTravel_[si]; // each part's, from where the call found it
		std::array<uint64_t, kMaxParts> travelEnd = travelStart;
		const double sampleFrames = perCycle != 0.0 ? sampleSc.sample.frames : 0.0;
		// THE REGION (the note's latched Start, End, the loop, the end fade, the play mode) and the key as the slot latched it: `sampleRegionRead` turns the travel into the frame to read.
		const SampleRegion& sampleRegion = sampleRegion_[si]; // made for this call by `refreshSampleRegion`
		std::array<SampleGate, kMaxParts> sampleGates {};
		if (isSampleSlot) {
			for (size_t p = 0; p < static_cast<size_t>(partCount_[si]); ++p) {
				sampleGates[p] = sampleGateOf(si, p);
			}
		}
		const int haltStart = sampleHaltHost_[si];                                        // host samples into a frozen read's release fade (-1: none)
		const double haltInner = 4.0 * static_cast<double>(std::max(1, sampleHaltLength_[si])); // its length in inner samples
		std::array<uint64_t, kMaxParts> sampleBiases {}; // two's complement: steps + bias is the read's travel
		for (size_t p = 0; p < static_cast<size_t>(kMaxParts); ++p) {
			sampleBiases[p] = static_cast<uint64_t>(sampleBias_[si][p]);
		}
		// A MODULATED READ IN A LOOP is wrapped into the loop's frames, as the unmodulated one is.
		const detail::SampleGeom sampleGeom = detail::sampleGeomOf(sampleRegion, sampleFrames);
		const double loopFrom = sampleGeom.rev ? sampleGeom.e - sampleGeom.uEnd : sampleGeom.s + sampleGeom.uStart;
		const double loopLen = sampleGeom.len;
		const bool sampleLoops = sampleGeom.ok && sampleGeom.looped;
		const std::array<uint64_t, kMaxParts> partStart = partPhase_[si]; // every ear starts its parts from here
		uint64_t phEnd = phStart;
		for (int ear = 0; ear < ears; ++ear) {
			float* out = buf[si][static_cast<size_t>(ear)].data();
			// THE EAR'S OWN PLAN: the index scale and the mip of the ear being rendered.
			const std::array<float, kSlots>& scale = ear == 1 ? call_.scaleR : call_.scale;
			const std::array<int, kSlots>& mip = ear == 1 ? call_.mipR : call_.mip;
			// A SIGNAL FROM OUTSIDE IS READ BEFORE THE SLOT'S OWN BUFFER: one channel for both ears (the receiver's Width polarity does the rest), silence while it has not arrived.
			const auto src = [&](int from) -> const float* {
				if (((extMask >> from) & 1u) != 0) {
					return call_.extPtr[static_cast<size_t>(from)] != nullptr ? call_.extPtr[static_cast<size_t>(from)] : kSilence.data();
				}
				return buf[static_cast<size_t>(from)][ear == 1 && dep[static_cast<size_t>(from)] ? 1 : 0].data();
			};
			uint64_t ph = phStart;
			const bool apart = ((splitMask >> i) & 1u) != 0;
			float* const mixTo = apart ? (ear == 0 ? slotMixL[si].data() : slotMixR[si].data()) : (ear == 0 ? mixL.data() : mixR.data());
			float* const mixAlso = apart ? slotMixR[si].data() : mixR.data();
			const bool alsoRight = ear == 0 && wide && !dep[si]; // a slot the ears agree on goes into both
			const bool earApart = ((earMask >> i) & 1u) != 0; // this slot's ears have different levels
			const bool slotRr = used[si] && ((rrMask >> i) & 1u) != 0; // this slot's ears have shape weights, a position or warp amounts of their own
			const bool rrEar = ear == 1 && slotRr; // and this is the right ear's pass
			const bool store = source[si];
			// A TABLE SLOT'S FRAMES, once a call: the set the controls hold (null reads as silence), the mip the call chose, and the row length that mip has.
			// THE PHASE WARPS, once a call: whether this slot has any (either end of a ramp), and the prepared pair, made again per host sample only while a ramp moves the amount.
			const auto warpsOf = [](const WarpLive& s) { return (s.type[0] != fmwarp::PhaseWarp::None && !fmedge::isEdge(s.type[0])) || (s.type[1] != fmwarp::PhaseWarp::None && !fmedge::isEdge(s.type[1])); };
			// AN EDGE WARP (sync, flip) with an amount above 0 at either end of a ramp takes the third instantiation; at 0 it is no warp at all, and the slot is the plain one to the bit.
			const auto edgesOf = [](const WarpLive& s) { return (fmedge::isEdge(s.type[0]) && s.amount[0] > 0.0f) || (fmedge::isEdge(s.type[1]) && s.amount[1] > 0.0f); };
			// THE EDGE INSTANTIATION IS CHOSEN FOR THE EAR BEING RENDERED: the right ear's own amounts decide it on the right pass.
			const auto warpOfEar = [&](const Live& L) {
				WarpLive w = L.warp[si];
				if (rrEar) {
					w.amount = L.earR[si].amount;
				}
				return w;
			};
			const bool edgeOn = kind[si] != Kind::Noise && kind[si] != Kind::Sample && (edgesOf(warpOfEar(to_)) || (!steady && edgesOf(warpOfEar(from_))));
			// HARD SYNC'S RESET PHASE (its Variation above 0, at either end of a ramp) takes a fourth instantiation of the edge loop; at 0 the slot runs the edge loop it always ran.
			const auto phiOf = [](const WarpLive& s) {
				for (size_t w = 0; w < 2; ++w) {
					if (s.type[w] == fmedge::kSync && s.amount[w] > 0.0f && s.var[w] > 0.0f) {
						return true;
					}
				}
				return false;
			};
			const bool phiOn = edgeOn && (phiOf(warpOfEar(to_)) || (!steady && phiOf(warpOfEar(from_))));
			const bool warpOn = kind[si] != Kind::Noise && kind[si] != Kind::Sample && (warpsOf(to_.warp[si]) || (!steady && warpsOf(from_.warp[si])));
			fmwarp::Prepared wp0, wp1;
			const bool isTable = kind[si] == Kind::Table;
			const TableSet* const tab = isTable ? target_.slot[si].table : nullptr;
			const int tabFrames = tab != nullptr ? tab->frames() : 0;
			const int tabLen = TableSet::mipLength(mip[si]);
			// REMOVING THE FUNDAMENTAL AND LEVELLING THE FRAMES (Table only): the slot's two switches, taken from the target controls once a call. A slot with either runs its own instantiation of the loop (the first
			// harmonic out, then the frame gain, both at the table read); a slot with neither runs the loop it always ran.
			const bool removeFund = isTable && tab != nullptr && target_.slot[si].removeFundamental;
			const bool normOn = isTable && tab != nullptr && target_.slot[si].frameNormalize;
			// THE FUNDAMENTAL OF WHAT IS PLAYED: with a warp that acts (a phase warp with an amount, a Mirror, or an edge warp with an amount, at either end of a ramp) the first harmonic comes out of the slot's own
			// output, estimated from its played samples (`RfEstimator`); with none it is the per-mip coefficient of the row, exactly as it was.
			const auto warpActs = [](const WarpLive& wl) {
				for (size_t w = 0; w < 2; ++w) {
					const fmwarp::PhaseWarp t = wl.type[w];
					if (t == fmwarp::PhaseWarp::None) {
						continue;
					}
					if (wl.amount[w] > 0.0f || t == fmwarp::PhaseWarp::Mirror) {
						return true;
					}
				}
				return false;
			};
			const bool rfPlayed = removeFund && (warpActs(warpOfEar(to_)) || (!steady && warpActs(warpOfEar(from_)))); // the amounts of the ear being rendered
			const bool extra = removeFund || normOn;
			if (!rfPlayed && isTable) {
				for (RfEstimator& e : rf_[si][static_cast<size_t>(ear)]) {
					e.seeded = false; // not in use: seeded again when it is
				}
			}
			float fundAA = 0.0f, fundAB = 0.0f, fundBA = 0.0f, fundBB = 0.0f, weightA = 1.0f, weightB = 0.0f;
			const float* const basisC = removeFund ? TableSet::fundamentalBasis(mip[si]) : nullptr;
			const float* const basisS = removeFund ? basisC + (tabLen + 1) : nullptr;
			const uint64_t incSteady = kind[si] == Kind::Noise || !steady ? 0 : fixedStep(noteHz_ * static_cast<double>(to_.s[si].ratio) * innerHz);
			// THE PARTS OF THIS SLOT: how many, the part now being rendered, the buffer a part renders into, and each part's step while the controls are steady.
			const int partsN = partCount_[si];
			[[maybe_unused]] int curPart = 0;
			[[maybe_unused]] std::array<float, kMaxInner> partOut;
			[[maybe_unused]] std::array<uint64_t, kMaxParts> partIncSteady {};
			if (partsN > 1 && steady) {
				for (int p = 0; p < partsN; ++p) {
					partIncSteady[static_cast<size_t>(p)] = fixedStep(noteHz_ * static_cast<double>(to_.s[si].ratio) * partDetuneRatio(p, partsN, to_.part[si].detune) * innerHz);
				}
			}
			[[maybe_unused]] const auto partInc = [&](const SlotLive& sl, const Live& l) -> uint64_t {
				return steady ? partIncSteady[static_cast<size_t>(curPart)] : fixedStep(noteHz_ * static_cast<double>(sl.ratio) * partDetuneRatio(curPart, partsN, l.part[si].detune) * innerHz);
			};
			const auto runSlot = [&](auto modeTag, auto extraTag, auto partTag, auto leanTag, uint64_t ph) FEATHERS_LAMBDA_ALWAYS_INLINE -> uint64_t { // the slot's phase goes in and comes out by value, so it can live in a register for the whole loop
			constexpr bool kPart = decltype(partTag)::value; // one part of a stacked slot: its output goes to `partOut`, not to the mix
			constexpr int kMode = decltype(modeTag)::value; // 0: no phase warp, 1: phase warps, 2: phase warps and an edge warp, 3: as 2 with hard sync's reset phase (its Variation) above 0
			constexpr bool kWarp = kMode >= 1;
			constexpr bool kExtra = decltype(extraTag)::value;
			// THE LEAN LOOPS (0: any slot, 1: a Basic slot, 2: a Table slot, the last two with no routed modulation in or out and no warp): what they cannot meet is not in their code, so the loop almost every slot runs is small enough to keep its state in registers.
			constexpr int kLean = decltype(leanTag)::value;
			constexpr bool kEarCapable = kLean == 0; // the loops that can mix a slot's two ears at different levels
			const bool isNoise = kLean == 0 && kind[si] == Kind::Noise;
			const bool isSub = kLean == 0 && kind[si] == Kind::Sub;
			const bool isSample = kLean == 0 && isSampleSlot; // never lean: the lean loops have no code for it
			const size_t sp = static_cast<size_t>(curPart); // THIS PASS'S PART: its own travel, bias and latch
			const uint64_t sampleBias = sampleBiases[sp];
			const SampleGate& sampleGate = sampleGates[sp];
			[[maybe_unused]] uint64_t stravel = travelStart[sp];
			[[maybe_unused]] double spos = travelFrames(travelStart[sp] + sampleBias);
			const bool tableK = kLean == 0 ? isTable : kLean == 2;
			const bool anyFmK = kLean == 0 && anyFm;
			const bool anyArK = kLean == 0 && anyAr;
			const int tabFramesK = kLean == 1 ? 0 : tabFrames;
			[[maybe_unused]] constexpr bool kEdge = kMode >= 2;
			[[maybe_unused]] constexpr bool kPhi = kMode == 3; // the reset phase is live: the plain edge loop (mode 2) has no code for it, so a slot at Variation 0 runs the loop it always ran
			// THE EDGE WARP'S STATE: the sample carried from the call before (see `edgePend_`), and the parameters of the edge this host sample.
			[[maybe_unused]] float edgePend = 0.0f;
			[[maybe_unused]] bool edgePendValid = false;
			// THE ESTIMATOR'S STATE for this pass (a part's own, or the lone slot's): copied in, and back at the end.
			[[maybe_unused]] RfEstimator rf;
			[[maybe_unused]] double rfThisP = 0.0, rfEmitP = 0.0;
			if constexpr (kExtra && kWarp) {
				if (rfPlayed) {
					rf = rf_[si][static_cast<size_t>(ear)][static_cast<size_t>(kPart ? curPart : 0)];
				}
			}
			if constexpr (kEdge) {
				edgePendValid = kPart ? edgeValidP_[si][static_cast<size_t>(ear)][static_cast<size_t>(curPart)] : edgeValid_[si][static_cast<size_t>(ear)];
				edgePend = !edgePendValid ? 0.0f : kPart ? edgePendP_[si][static_cast<size_t>(ear)][static_cast<size_t>(curPart)] : edgePend_[si][static_cast<size_t>(ear)];
			}
			[[maybe_unused]] fmwarp::PhaseWarp edgeKind = fmwarp::PhaseWarp::None;
			[[maybe_unused]] double edgeParam = 1.0;
			[[maybe_unused]] double edgePhi = 0.0; // hard sync's reset phase (its Variation), read only by the mode 3 loops
			// THE TWO FRAMES' ROWS AND THEIR WEIGHT are locals of this function, not captured from outside it (a captured variable is read from memory every sample).
			const float* rowA = nullptr;
			const float* rowB = nullptr;
			float tabW = 0.0f;
			for (int h = 0; h < n; ++h) {
				const Live& l = at(h);
				// THE RIGHT EAR'S PASS OF A SLOT WITH ITS OWN SHAPE WEIGHTS, POSITION OR WARP AMOUNTS reads them in place of the left's (the general loop alone can meet that: such a slot is given no lean loop).
				[[maybe_unused]] SlotLive slRight;
				[[maybe_unused]] WarpLive warpRight;
				if constexpr (kEarCapable) {
					if (rrEar) {
						slRight = l.s[si];
						slRight.w = l.earR[si].w;
						slRight.position = l.earR[si].position;
						warpRight = l.warp[si];
						warpRight.amount = l.earR[si].amount;
					}
				}
				const SlotLive& sl = kEarCapable && rrEar ? slRight : l.s[si];
				[[maybe_unused]] const WarpLive& wl = kEarCapable && rrEar ? warpRight : l.warp[si];
				const float polarity = ear == 1 ? 1.0f - 2.0f * l.width : 1.0f;
				const uint64_t inc = kPart ? partInc(sl, l) : isNoise ? 0 : steady ? incSteady : fixedStep(noteHz_ * static_cast<double>(sl.ratio) * innerHz);
				// THE EARS' GAINS: the right ear's is the left's unless this slot's ears were given different levels. Only the general loop (`kLean == 0`) can meet that: a slot with ear levels of its own is not given a lean
				// loop (`runMode`), so the lean loops have one gain and no code for the other.
				const float gainL = sl.level * l.master;
				const float gainR = kEarCapable && earApart ? l.levelR[si] * l.master : gainL;
				[[maybe_unused]] const float gain = kEarCapable && ear == 1 ? gainR : gainL;
				[[maybe_unused]] float heard = 0.0f;
				if constexpr (kWarp) {
					if (h == 0 || !steady) {
						wp0 = fmwarp::prepare(wl.type[0], wl.amount[0], wl.var[0]);
						wp1 = fmwarp::prepare(wl.type[1], wl.amount[1], wl.var[1]);
						if constexpr (kEdge) {
							edgeKind = fmwarp::PhaseWarp::None;
							for (size_t w = 0; w < 2; ++w) {
								if (fmedge::isEdge(wl.type[w]) && edgeKind == fmwarp::PhaseWarp::None) {
									edgeKind = wl.type[w];
									edgeParam = edgeKind == fmedge::kSync ? fmedge::syncRatio(wl.amount[w]) : fmedge::flipPoint(wl.amount[w]);
									if constexpr (kPhi) {
										edgePhi = edgeKind == fmedge::kSync ? fmedge::syncResetPhase(wl.var[w]) : 0.0;
									}
								}
							}
						}
					}
				}
				// THE FRAME PAIR is chosen once a call while the controls are steady (Position does not move), and at each host sample while they ramp.
				if (tabFramesK > 0 && (h == 0 || !steady)) {
					// THE FRAME PAIR AND ITS WEIGHT at this host sample's Position; one frame has no pair and ignores Position.
					int fa = 0;
					tabW = 0.0f;
					if (tabFramesK > 1) {
						const double at01 = static_cast<double>(sl.position) * static_cast<double>(tabFramesK - 1);
						fa = std::min(static_cast<int>(at01), tabFramesK - 2);
						tabW = static_cast<float>(at01 - static_cast<double>(fa));
					}
					rowA = tab->row(fa, mip[si]);
					rowB = tabW != 0.0f ? tab->row(fa + 1, mip[si]) : rowA;
					if constexpr (kExtra) {
						// EACH FRAME'S OWN FIRST HARMONIC AND GAIN, and the weights the two frames are crossfaded with: the gain scales a frame BEFORE the crossfade, so the result is the crossfade of the scaled frames.
						weightA = 1.0f - tabW;
						weightB = tabW;
						if (removeFund && !rfPlayed) {
							const float* const ca = tab->fundamental(fa, mip[si]);
							const float* const cb = tabW != 0.0f ? tab->fundamental(fa + 1, mip[si]) : ca;
							fundAA = ca[0];
							fundAB = ca[1];
							fundBA = cb[0];
							fundBB = cb[1];
						}
						if (normOn) {
							weightA *= tab->frameGain(fa);
							weightB *= tabW != 0.0f ? tab->frameGain(fa + 1) : 0.0f;
						}
						if constexpr (kWarp) {
							if (rfPlayed && (!rf.seeded || rf.key != tab->buildSerial())) {
								// THE SEED: the first cycles after a note's start, a switch-on or a table change use one 64-point projection of the slot's own read (the warps, the two frames and their weights), until a played cycle can
								// be summed.
								const std::array<fmwarp::Prepared, 2> wps { wp0, wp1 };
								double sa = 0.0, sb = 0.0;
								for (int q = 0; q < 64; ++q) {
									const double pq = static_cast<double>(q) / 64.0;
									const fmwarp::Warped w = fmedge::applyAll(wps, pq);
									const float xa = lerpInl(rowA, tabLen, w.phase);
									const float xb = tabW != 0.0f ? lerpInl(rowB, tabLen, w.phase) : 0.0f;
									const double v = static_cast<double>(xa * weightA + xb * weightB) * static_cast<double>(w.gain);
									const double qq = pq + 0.25 - std::floor(pq + 0.25);
									sa += v * static_cast<double>(lerpInl(shapes_detail::gSine, kShapesTableSize, qq));
									sb += v * static_cast<double>(lerpInl(shapes_detail::gSine, kShapesTableSize, pq));
								}
								rf = RfEstimator {};
								rf.curA = sa / 32.0;
								rf.curB = sb / 32.0;
								rf.seeded = true;
								rf.key = tab->buildSerial();
							}
						}
					}
				}
				for (int k = 0; k < kOversample; ++k) {
					const size_t j = static_cast<size_t>(4 * h + k);
					float a;
					[[maybe_unused]] float corrPrev = 0.0f, corrNow = 0.0f;
					if (isNoise) {
						// The noise is one stream for both ears (it is a function of the seed and the count).
						noiseState_[si] += sl.noiseCoef * (noiseAt(noiseSeed_[si], noiseCount_[si] + j) - noiseState_[si]);
						a = std::clamp(noiseState_[si] * sl.noiseGain, -1.0f, 1.0f);
					}
					else {
						ph += inc;
						if (isSample) {
							stravel += travelStep(inc, travelPerCycle); // THE READ MOVES WITH THE PHASE, a period at the root per cycle, times its rate
							spos = travelFrames(stravel + sampleBias);
						}
						if constexpr (kEdge) {
							// THE EDGE WARP'S SAMPLE. The master phase is the slot's own, un-warped and un-modulated; the edge map reads from it, the phase warps bend what it made, the routed modulation is added after them.
							const double d = static_cast<double>(inc) * (1.0 / kTwoTo64);
							const bool wrapped = inc != 0 && ph < inc;
							const double m = phaseOf(ph);
							rfThisP = m;
							double fmOff = 0.0;
							if (anyFmK) {
								float fm = 0.0f;
								for (int from = i + 1; from < kSlots; ++from) {
									if (fmFrom[static_cast<size_t>(from)]) {
										fm += l.route[static_cast<size_t>(routeIndex(i, from))].fm * src(from)[j];
									}
								}
								fmOff = static_cast<double>(polarity * scale[si] * fm);
							}
							// WHAT THE SLOT READS AT READ PHASE q (the phase warps, the modulation, the table or shape, the warps' gain): the sample, and the values either side of an edge.
							const auto readAt = [&](double q) -> float {
								const fmwarp::Warped w1 = fmwarp::apply(wp0, q);
								const fmwarp::Warped w2 = fmwarp::apply(wp1, w1.phase);
								double pp = w2.phase;
								if (anyFmK) {
									pp += fmOff;
								}
								float v;
								if (tableK) {
									if (tabFramesK > 0) {
										const double wrapped01 = anyFmK ? pp - std::floor(pp) : pp;
										const float x = lerpInl(rowA, tabLen, wrapped01);
										v = tabW != 0.0f ? x * (1.0f - tabW) + lerpInl(rowB, tabLen, wrapped01) * tabW : x;
									}
									else {
										v = 0.0f;
									}
								}
								else {
									v = isSub ? fm::evalCarrier(pp) : anyFmK ? readInl(sl.w, mip[si], pp) : readUnitInl(sl.w, mip[si], pp);
								}
								return v * (w1.gain * w2.gain);
							};
							const bool sync = edgeKind == fmedge::kSync;
							// FLIP does not move the read: the output's polarity turns over from the flip point to the end of the cycle.
							const bool flipped = !sync && m >= edgeParam;
							if constexpr (kPhi) {
								a = readAt(sync ? fmedge::syncReadPhi(m, edgeParam, edgePhi) : m);
							}
							else {
								a = readAt(sync ? fmedge::syncRead(m, edgeParam) : m);
							}
							if (flipped) {
								a = -a;
							}
							if (edgeStep_ && inc != 0) {
								// EACH EDGE IS A STEP AND A CORNER: the value jumps, and the slope (value per inner sample, by a central difference over one inner step of the read) changes. The residuals of both go on the two samples round it.
								const double eps = d * (sync ? edgeParam : 1.0);
								const auto slopeAt = [&](double q) { return 0.5f * (readAt(fmedge::frac(q + eps)) - readAt(fmedge::frac(q - eps))); };
								float jump = 0.0f, bend = 0.0f, u = 0.0f;
								bool edge = false;
								if (wrapped) {
									// THE MASTER WRAPPED: u is how far into this sample after the wrap. The jump is what the slot reads: the table is band-limited and continuous, so it is the table at the read's new phase less the table at the phase the read was leaving (a sync restarts the read at 0; a flip's inverted tail meets the plain start).
									edge = sync || edgeParam > 0.0;
									u = static_cast<float>(static_cast<double>(ph) / static_cast<double>(inc));
									if (sync) {
										if constexpr (kPhi) {
											jump = readAt(edgePhi) - readAt(fmedge::frac(edgeParam + edgePhi));
											bend = slopeAt(edgePhi) - slopeAt(fmedge::frac(edgeParam + edgePhi));
										}
										else {
											jump = readAt(0.0) - readAt(fmedge::frac(edgeParam));
											bend = slopeAt(0.0) - slopeAt(fmedge::frac(edgeParam));
										}
									}
									else {
										jump = 2.0f * readAt(0.0);
										bend = 2.0f * slopeAt(0.0);
									}
								}
								else if (!sync && edgeParam > 0.0 && m >= edgeParam && m - d < edgeParam) {
									// THE FLIP POINT WAS CROSSED: the polarity turns over, y to -y at the read's value y there, and the slope turns over with it.
									edge = true;
									u = static_cast<float>((m - edgeParam) / d);
									jump = -2.0f * readAt(edgeParam);
									bend = -2.0f * slopeAt(edgeParam);
								}
								if (edge) {
									corrPrev += jump * fmedge::stepBefore(u) + bend * fmedge::rampBefore(u);
									corrNow += jump * fmedge::stepAfter(u) + bend * fmedge::rampAfter(u);
								}
							}
						}
						else {
						double p = phaseOf(ph);
						rfThisP = p;
						[[maybe_unused]] float warpGain = 1.0f;
						if constexpr (kWarp) {
							// THE WARPS BEND THE READ PHASE, the first then the second; the routed phase modulation is added to what they made.
							const fmwarp::Warped w1 = fmwarp::apply(wp0, p);
							const fmwarp::Warped w2 = fmwarp::apply(wp1, w1.phase);
							p = w2.phase;
							warpGain = w1.gain * w2.gain;
						}
						[[maybe_unused]] double fmCycles = 0.0;
						if (anyFmK) {
							float m = 0.0f;
							for (int from = i + 1; from < kSlots; ++from) {
								if (fmFrom[static_cast<size_t>(from)]) {
									m += l.route[static_cast<size_t>(routeIndex(i, from))].fm * src(from)[j];
								}
							}
							fmCycles = static_cast<double>(polarity * scale[si] * m);
							p += fmCycles;
						}
						if (isSample) {
							// THE SAMPLE AT ITS READ (`sampleRegionRead` of the unmodulated travel: the frame, a seam's partner, the fades, and whether it has run off), moved by the routed modulation:
							// c cycles of phase are c periods at the root, wherever in the file that lands (before Start too: the file is the signal, Start is where a note begins); inside a loop the
							// moved read is wrapped into the loop. A read that has run off is silent, the phase going on. Silent with no sample.
							a = 0.0f;
							if (perCycle != 0.0) {
								const SampleRead r = sampleRegionRead(spos, sampleRegion, sampleFrames, sampleGate);
								if (!r.finished) {
									const double moved = fmCycles * perCycle;
									const auto wrap = [&](double at) {
										if (sampleLoops && moved != 0.0 && (at < loopFrom || at >= loopFrom + loopLen)) {
											double v = std::fmod(at - loopFrom, loopLen);
											v = v < 0.0 ? v + loopLen : v;
											return loopFrom + v;
										}
										return at;
									};
									const int channel = ear == 1 && sampleSc.sample.channels == 2 ? 1 : 0;
									const double step = framesOf(inc, travelPerCycle);
									const double readAt = wrap(r.frame + moved);
									if (sampleTrace_ != nullptr && sampleTraceSlot_ == i && ear == 0 && sp == 0 && sampleTrace_->size() < sampleTrace_->capacity()) { // test only
										sampleTrace_->push_back(SampleReadTrace { spos, moved, readAt, sampleGeom.s, sampleHeadAt(spos, sampleRegion, sampleFrames, sampleGate), wrap(r.partner + moved), r.weight, r.partnerWeight, r.gain });
									}
									float v = sampleSc.sample.read(sampleSc.sample.data, channel, readAt, step);
									if (r.partnerWeight > 0.0f) {
										v = v * r.weight + sampleSc.sample.read(sampleSc.sample.data, channel, wrap(r.partner + moved), step) * r.partnerWeight;
									}
									if (r.gain != 1.0f) {
										v *= r.gain; // the fades: a one-shot's end over 2 ms of the file
									}
									if (haltStart >= 0) {
										v *= static_cast<float>(std::clamp(1.0 - (4.0 * static_cast<double>(haltStart) + static_cast<double>(j)) / haltInner, 0.0, 1.0)); // a frozen read's release fade, in host time
									}
									a = v;
								}
							}
						}
						else if (tableK) {
							if (tabFramesK > 0) {
								const double wrapped = anyFmK ? p - std::floor(p) : p;
								const float x = lerpInl(rowA, tabLen, wrapped);
								if constexpr (kExtra) {
									// EACH FRAME'S READ, its first harmonic out at the phase the table was read at (the cosine and sine rows of the row's own length, read as the row is), THEN ITS GAIN as the weight it
									// is crossfaded with; the first harmonic is the whole frame's, which the gain was measured on. All before the warp gain and the level.
									float xa = x;
									float xb = tabW != 0.0f ? lerpInl(rowB, tabLen, wrapped) : 0.0f;
									if (removeFund && !rfPlayed) {
										const float c = lerpInl(basisC, tabLen, wrapped);
										const float sn = lerpInl(basisS, tabLen, wrapped);
										xa -= fundAA * c + fundAB * sn;
										if (tabW != 0.0f) {
											xb -= fundBA * c + fundBB * sn;
										}
									}
									a = xa * weightA + xb * weightB;
								}
								else {
									a = tabW != 0.0f ? x * (1.0f - tabW) + lerpInl(rowB, tabLen, wrapped) * tabW : x;
								}
							}
							else {
								a = 0.0f;
							}
						}
						else {
							a = isSub ? fm::evalCarrier(p) : anyFmK ? readInl(sl.w, mip[si], p) : readUnitInl(sl.w, mip[si], p);
						}
						if constexpr (kWarp) {
							a *= warpGain;
						}
						}
					}
					if (anyArK) {
						for (int from = i + 1; from < kSlots; ++from) {
							if (arFrom[static_cast<size_t>(from)]) {
								const Route& r = l.route[static_cast<size_t>(routeIndex(i, from))];
								const float s = src(from)[j];
								a *= 1.0f + r.am * s;
								a += r.ring * (a * s - a);
							}
						}
					}
					if constexpr (kEdge) {
						// THE SLOT RUNS ONE INNER SAMPLE BEHIND: this sample is held, the one before it (with the residual of an edge between them) goes out. The first sample after a start goes out as it is.
						const float emit = edgePendValid ? edgePend + corrPrev : a + corrNow;
						rfEmitP = edgePendValid ? rf.pendP : rfThisP; // the master phase of the sample that goes out
						rf.pendP = rfThisP;
						edgePend = a + corrNow;
						edgePendValid = true;
						a = emit;
					}
					if constexpr (kExtra && kWarp) {
						if (rfPlayed && inc != 0) {
							// THE FUNDAMENTAL OF WHAT IS PLAYED, at this sample's master phase: the cycle's sums (before the subtraction), the cycle closed at the wrap, and the estimate in force taken off.
							const double pe = kEdge ? rfEmitP : rfThisP;
							if (rf.haveLast && pe < rf.lastP) {
								if (rf.started && rf.n > 0.0) {
									const size_t at = static_cast<size_t>(rf.head);
									rf.ringA[at] = rf.sa;
									rf.ringB[at] = rf.sb;
									rf.ringN[at] = rf.n;
									rf.head = (rf.head + 1) % kRfRing;
									rf.count = std::min(rf.count + 1, kRfRing);
									// HOW MANY CYCLES THE ESTIMATE TAKES: enough for about 1024 inner samples, one below about 190 Hz, two at 280 Hz and up to eight from about 1.5 kHz up (a longer average is steadier under routed modulation and
									// where a cycle is a few dozen samples; it follows a moving amount later).
									const int lag = std::clamp(static_cast<int>(std::ceil(1024.0 / rf.n)), 1, std::min(kRfRing, rf.count));
									double ta = 0.0, tb = 0.0, tn = 0.0;
									for (int c = 1; c <= lag; ++c) {
										const size_t k = static_cast<size_t>((rf.head - c + kRfRing) % kRfRing);
										ta += rf.ringA[k];
										tb += rf.ringB[k];
										tn += rf.ringN[k];
									}
									rf.curA = 2.0 * ta / tn;
									rf.curB = 2.0 * tb / tn;
								}
								rf.started = true; // the first cycle after a start is a partial one and is not summed
								rf.sa = 0.0;
								rf.sb = 0.0;
								rf.n = 0.0;
							}
							rf.lastP = pe;
							rf.haveLast = true;
							const double qe = pe + 0.25 - std::floor(pe + 0.25);
							const float sn = lerpInl(shapes_detail::gSine, kShapesTableSize, pe);
							const float cs = lerpInl(shapes_detail::gSine, kShapesTableSize, qe);
							if (rf.started) {
								rf.sa += static_cast<double>(a * cs);
								rf.sb += static_cast<double>(a * sn);
								rf.n += 1.0;
							}
							a -= static_cast<float>(rf.curA) * cs + static_cast<float>(rf.curB) * sn;
						}
					}
					if constexpr (kPart) {
						partOut[j] = a; // a part is summed by the caller, which does the sending, the mix and the peak
					}
					else {
						if (store) {
							out[j] = a;
						}
						mixTo[j] += gain * a;
						if (alsoRight) {
							mixAlso[j] += gainR * a;
						}
						heard = a;
					}
				}
				if constexpr (!kPart) {
					slotPeak_[si] = std::max(slotPeak_[si], std::fabs((kEarCapable ? std::max(gainL, gainR) : gainL) * heard));
				}
			}
			if constexpr (kExtra && kWarp) {
				if (rfPlayed) {
					rf_[si][static_cast<size_t>(ear)][static_cast<size_t>(kPart ? curPart : 0)] = rf;
				}
			}
			if constexpr (kEdge) {
				if constexpr (kPart) {
					edgePendP_[si][static_cast<size_t>(ear)][static_cast<size_t>(curPart)] = edgePend;
					edgeValidP_[si][static_cast<size_t>(ear)][static_cast<size_t>(curPart)] = edgePendValid;
				}
				else {
					edgePend_[si][static_cast<size_t>(ear)] = edgePend;
					edgeValid_[si][static_cast<size_t>(ear)] = edgePendValid;
				}
			}
			if (isSample && ear == 0) {
				travelEnd[sp] = stravel; // the left ear's read is the slot's, as its phase is
			}
			return ph;
			};
			// A STACKED SLOT (count above 1, any kind but Noise, with any warp or table extra) plays each part through the slot loop itself, in its own pass (`runSlot` with the part tag: the part's own phase, its own detuned
			// step, its own edge state, its output into `partOut`), and sums the passes here: so everything a lone slot does, a part does, and a count of 1 never comes through this lambda.
			const bool stacked = partsN > 1 && kind[si] != Kind::Noise;
			const auto runParts = [&](auto modeTag, auto extraTag, auto leanTag) FEATHERS_LAMBDA_ALWAYS_INLINE {
				constexpr bool kEarCapableP = decltype(leanTag)::value == 0;
				std::array<uint64_t, kMaxParts> pph {};
				pph[0] = ph;
				for (int p = 1; p < partsN; ++p) {
					pph[static_cast<size_t>(p)] = partStart[static_cast<size_t>(p)];
				}
				std::array<float, kMaxInner> sumFold {}, sumL {}, sumR {}, sumPlain {};
				bool anyPanned = false;
				for (int p = 0; p < partsN; ++p) {
					curPart = p;
					pph[static_cast<size_t>(p)] = runSlot(modeTag, extraTag, std::true_type {}, leanTag, pph[static_cast<size_t>(p)]);
					// THIS PART'S PASS INTO THE SUMS: the plain sum (the modulator's mean), the mix's two ears at the part's pan (the synth's own stack law, `aimStackPans` and `stackPanGains` in plugin/synth.cpp: the pan is sign x 2 x fan x Spread with the sign alternating by distance from the fan's edge, a balance law, unity at the centre and never above it) and the MONO FOLD (the mean of the two).
					const int fromEdge = std::min(p, partsN - 1 - p);
					const double sign = (fromEdge & 1) != 0 ? -1.0 : 1.0;
					for (int h = 0; h < n; ++h) {
						const float spread = at(h).part[si].spread;
						float gl = 1.0f, gr = 1.0f, gf = 1.0f;
						if (spread != 0.0f) {
							const float pan = static_cast<float>(sign * 2.0 * partFan(p, partsN) * static_cast<double>(spread));
							gl = std::min(1.0f, 1.0f - pan);
							gr = std::min(1.0f, 1.0f + pan);
							gf = 0.5f * (gl + gr);
						}
						const bool panned = wide && spread != 0.0f;
						anyPanned = anyPanned || panned;
						for (int k = 0; k < kOversample; ++k) {
							const size_t j = static_cast<size_t>(4 * h + k);
							const float v = partOut[j];
							sumFold[j] += v * gf;
							sumPlain[j] += v;
							if (panned) {
								sumL[j] += v * gl;
								sumR[j] += v * gr;
							}
						}
					}
				}
				(void)anyPanned;
				const float partGain = static_cast<float>(1.0 / std::sqrt(static_cast<double>(partsN)));
				for (int h = 0; h < n; ++h) {
					const Live& l = at(h);
					const SlotLive& sl = l.s[si];
					const float gainL = sl.level * l.master;
					const float gainR = kEarCapableP && earApart ? l.levelR[si] * l.master : gainL;
					const float gain = kEarCapableP && ear == 1 ? gainR : gainL;
					const bool panned = wide && l.part[si].spread != 0.0f; // two different ears
					float heard = 0.0f;
					for (int k = 0; k < kOversample; ++k) {
						const size_t j = static_cast<size_t>(4 * h + k);
						const float a = sumFold[j] * partGain;
						// THE MODULATOR is the MEAN of the parts (before level, pan and the mix's 1/sqrt(N)): the sender's whole cluster as one composite signal, the index the same whatever the count.
						const float mean = sumPlain[j] * (1.0f / static_cast<float>(partsN));
						if (store) {
							out[j] = mean;
						}
						if (panned) {
							// two ears: a slot whose ears agree writes both (left here, right to `mixAlso`); a dependent slot's ear 0 is the left, its ear 1 the right
							mixTo[j] += gain * (dep[si] && ear == 1 ? sumR[j] * partGain : sumL[j] * partGain);
							if (alsoRight) {
								mixAlso[j] += gainR * (sumR[j] * partGain);
							}
						}
						else {
							mixTo[j] += gain * a;
							if (alsoRight) {
								mixAlso[j] += gainR * a;
							}
						}
						heard = a;
					}
					slotPeak_[si] = std::max(slotPeak_[si], std::fabs((kEarCapableP ? std::max(gainL, gainR) : gainL) * heard));
				}
				if (ear == 0) {
					for (int p = 1; p < partsN; ++p) {
						partPhase_[si][static_cast<size_t>(p)] = pph[static_cast<size_t>(p)];
					}
				}
				ph = pph[0];
			};
			// ONE INSTANTIATION OF THE SLOT LOOP PER CASE: the one with no phase warp has none of its code, so it is the loop the voice had before the warps (a slot with warps takes the other).
			// Removing the fundamental or levelling the frames is a second axis of the same choice: the slot's own instantiation, so a slot with neither runs the loop it always ran.
			// EACH INSTANTIATION IN ITS OWN FUNCTION: the plain loop (the one almost every slot runs) is a small function of its own, so its per-sample reads stay inlined and its state in registers; the warped, edge,
			// table-extra and stacked loops are functions of their own beside it. The per-ear, split and staged roads all reach them from here: there is one copy of each loop.
			const auto callSlot = [&](auto modeTag, auto extraTag, auto leanTag, uint64_t ph0) FEATHERS_LAMBDA_NOINLINE -> uint64_t {
				return runSlot(modeTag, extraTag, std::false_type {}, leanTag, ph0);
			};
			const auto callParts = [&](auto modeTag, auto extraTag, auto leanTag) FEATHERS_LAMBDA_NOINLINE {
				runParts(modeTag, extraTag, leanTag);
			};
			const auto runMode = [&](auto modeTag) {
				constexpr bool kPlainMode = decltype(modeTag)::value == 0;
				// the lean loops (a Basic or a Table slot with no modulation routed in or out, no phase warp) serve a stacked slot's parts as they serve a lone slot; the Table switches are Table's own
				const int lean = kPlainMode && !anyFm && !anyAr && !earApart && !slotRr ? (kind[si] == Kind::Basic ? 1 : kind[si] == Kind::Table ? 2 : 0) : 0;
				const auto go = [&](auto extraTag, auto leanTag) {
					if (stacked) {
						callParts(modeTag, extraTag, leanTag);
					}
					else {
						ph = callSlot(modeTag, extraTag, leanTag, ph);
					}
				};
				if (extra) {
					if (lean == 2) {
						go(std::true_type {}, std::integral_constant<int, 2> {});
					}
					else {
						go(std::true_type {}, std::integral_constant<int, 0> {});
					}
				}
				else if (lean == 1) {
					go(std::false_type {}, std::integral_constant<int, 1> {});
				}
				else if (lean == 2) {
					go(std::false_type {}, std::integral_constant<int, 2> {});
				}
				else {
					go(std::false_type {}, std::integral_constant<int, 0> {});
				}
			};
			if (edgeOn) {
				if (phiOn) {
					runMode(std::integral_constant<int, 3> {});
				}
				else {
					runMode(std::integral_constant<int, 2> {});
				}
			}
			else {
				edgeValid_[si][static_cast<size_t>(ear)] = false; // a slot that stops being an edge slot carries nothing
				edgeValidP_[si][static_cast<size_t>(ear)].fill(false);
				if (warpOn) {
					runMode(std::integral_constant<int, 1> {});
				}
				else {
					runMode(std::integral_constant<int, 0> {});
				}
			}
			if (ear == 0) {
				phEnd = ph;
			}
		}
		if (kind[si] == Kind::Noise) {
			noiseCount_[si] += static_cast<uint64_t>(inner); // the noise state ran on for the left ear alone: one stream
		}
		else {
			phase_[si] = phEnd;
		}
		if (isSampleSlot) {
			sampleTravel_[si] = travelEnd;
			noteSampleRunOff(si);
			advanceSampleHalt(si, n);
		}
	}
}

void Voice::decimateApart(size_t i) {
	const uint8_t splitMask = call_.splitMask;
	if (((splitMask >> i) & 1u) == 0 || ((call_.apartDone >> i) & 1u) != 0) {
		return;
	}
	call_.apartDone = static_cast<uint8_t>(call_.apartDone | (1u << i));
	const int n = call_.n;
	const bool stereo = call_.stereo;
	const bool wide = call_.wide;
	const bool used = call_.used[i];
	auto& slotMixL = call_.slotMixL;
	auto& slotMixR = call_.slotMixR;
	slotSilentHost_[i] = used ? 0 : std::min(slotSilentHost_[i] + n, 2 * kSilentTail);
	const bool cut = slotSilentHost_[i] > kSilentTail;
	if (cut) {
		decSlotL_[i].reset();
		decSlotR_[i].reset();
	}
	if (splitOutL_[i] != nullptr) {
		if (cut) {
			std::fill_n(splitOutL_[i], n, 0.0f);
		}
		else {
			decSlotL_[i].decimate(slotMixL[i].data(), splitOutL_[i], n);
		}
	}
	if (stereo && splitOutR_[i] != nullptr) {
		if (cut) {
			std::fill_n(splitOutR_[i], n, 0.0f);
		}
		else {
			decSlotR_[i].decimate(wide ? slotMixR[i].data() : slotMixL[i].data(), splitOutR_[i], n);
		}
	}
}

void Voice::finishSlot(int slot) {
	if (call_.active && slot >= 0 && slot < kSlots) {
		decimateApart(static_cast<size_t>(slot));
	}
}

void Voice::endCall() {
	if (!call_.active) {
		return;
	}
	call_.active = false;
	const int n = call_.n;
	// THE WINDOW OF THE SLOPE BOUND moves with the voice's own sample count: when one is complete its largest step becomes the bound for the next.
	windowPos_ += n;
	if (windowPos_ >= kExtWindow) {
		windowPos_ = 0;
		extBound_ = extWindowMax_;
		extWindowMax_.fill(0.0f);
	}
	const bool stereo = call_.stereo;
	const bool wide = call_.wide;
	const uint8_t splitMask = call_.splitMask;
	const std::array<bool, kSlots>& used = call_.used;
	float* const left = call_.left;
	float* const right = call_.right;
	auto& mixL = call_.mixL;
	auto& mixR = call_.mixR;
	// THE SLOTS KEPT APART, each through a decimator of its own (a slot out of the mix rings out its tail, then is exactly zero); one already taken by `finishSlot` is done.
	for (size_t i = 0; i < static_cast<size_t>(kSlots); ++i) {
		decimateApart(i);
	}
	bool anyUsed = false;
	for (size_t i = 0; i < static_cast<size_t>(kSlots); ++i) {
		anyUsed = anyUsed || (used[i] && ((splitMask >> i) & 1u) == 0 && ((call_.extMask >> i) & 1u) == 0);
	}
	silentHost_ = anyUsed ? 0 : std::min(silentHost_ + n, 2 * kSilentTail);
	if (silentHost_ > kSilentTail) {
		if (!decimatorsCleared_) {
			decL_.reset();
			decR_.reset();
			decimatorsCleared_ = true;
		}
		std::fill_n(left, n, 0.0f);
		if (stereo) {
			std::fill_n(right, n, 0.0f);
		}
		return;
	}
	decimatorsCleared_ = false;
	decL_.decimate(mixL.data(), left, n);
	if (stereo) {
		decR_.decimate(wide ? mixR.data() : mixL.data(), right, n);
	}
}

} // namespace feathers::fmx