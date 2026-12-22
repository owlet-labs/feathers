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

#include "device/registry.h"
#include "fx/fx_tenant.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

//--------------------------------------------------------------------------------------------------//
// MURMURATION — a granular cloud whose grains flock, and which a hit startles.                      //
//--------------------------------------------------------------------------------------------------//
//
// WHAT IT IS: the input is written to a short buffer, and FLOCK birds each play it back as a stream of
// overlapping grains. Every bird has a position in a unit cube, and where it is decides how its NEXT grain
// plays: across is pan, height is pitch, distance in depth is delay. The birds move by the classic three rules — keep
// together (cohesion), match your neighbours (alignment), do not crowd (separation) — plus a spring home to the
// cube's centre and a little wandering. A tight flock at the centre plays the input back almost as it came in;
// a loose one smears it into a moving chorus cloud.
//
// THE PREDATOR: an onset detector on the input. Each hit it detects gives every bird a kick outward, scaled by
// Fear, so a snare scatters the flock across stereo, pitch and time — and the spring brings the birds home over
// Regroup. The motion has momentum, so the cloud answers the music instead of wobbling on its own clock.
//
// GRAINS OR TAPS (Mode): in Grains each bird plays overlapping grains of Grain Size, shaped by Envelope and pitched by
// its height. In Taps each bird is one continuous read head — no grains, so no pitch from height, which is why Grain
// Size, Envelope and Altitude are hidden there (the honesty rule) — and its delay GLIDES as the bird moves, so a bird
// flying in depth bends the pitch the way a tape does. The same flock drives both.
//
// THE CLOUD'S LEVEL DOES NOT DEPEND ON HOW MANY BIRDS THERE ARE. The reads are summed with their windows and then
// scaled to keep the sum's POWER at the level of what they read: by the windows' sum when the reads are alike (a
// gathered flock reads one sample N times — the sum is that sample, exactly), and toward the root of the windows'
// squares as they decorrelate (N unrelated reads averaged would lose 1/√N: -12 dB at sixteen birds, and the same
// again on every pass round Linger's loop). How alike the reads are is MEASURED from the signal (`coherenceFrom`), so
// a tone or a feedback comb that lines them up is seen; the boost that buys back is capped at 1/kMinCoherence.
//
// THE NUMBERS THAT DECIDE THE SOUND ARE PURE FUNCTIONS HERE (`panGains`, `pitchRatio`, `delaySeconds`,
// `readAheadSeconds`, `springFor`, `grainEnvelope`), so a test restates them without going through the render.
//
// THE CENTRE IS EXACT: a bird exactly at the centre plays with unity pan, unity pitch and no delay, and the reads
// are normalised to their windows' sum, so a flock that has gathered at the centre (Cohesion 1, nothing to scatter it)
// gives back the input itself — and any Mix of it is the dry signal, with no comb of its own. The tests pin it. A tight
// flock near the centre is therefore nearly dry, which is what makes the cloud bloom out of the sound and fold back in.
//
// SEEDED, AND THE SEED IS SAVED: the birds' starting places, their wandering and the direction of each kick come
// from an xorshift stream seeded from the Seed control at construction and at every reset, so a patch replays the
// same flock (CLAUDE.md: random state persists with the patch; a seed taken from anything incidental is a bug).
// The birds' positions are NOT saved: they are derived from the seed and the audio since the last reset, the same
// as any follower's state, and the audio buffer is not persisted (no audio unless specifically added).
//
// LINGER — THE CLOUD LIVES AS LONG AS THE FLOCK IS IN THE AIR: the cloud's own output is fed back into the buffer, so
// grains replay grains and the sound outlives the input, BUT THE FEEDBACK IS SCALED BY HOW UNSETTLED THE FLOCK IS
// (`agitationOf`: the birds' RMS distance from home). A scatter throws the birds wide and the cloud sustains; as they
// regroup the feedback fades and the cloud dies with the settling; a gathered flock feeds back exactly nothing, so it is
// still exactly the input — a fixed feedback at lag 0 would be an integrator, a bass boost, instead. A loose flock that
// never settles keeps a gentle, reverb-like sustain. The loop is damped (a one-pole low-pass) so repeated passes darken
// rather than ring. The cloud returns through its own kLoopSeconds delay with a per-pass gain set from a decay time, so
// it is always under one: the reads are a convex mix, so the loop can never grow.
//
// ROOST FREEZES THE BUFFER: while it is on, nothing new is written and the birds keep playing what was there, so a
// held texture can be played over; the flock still moves and still startles. The frozen audio is not saved.

namespace feathers::fx::murmuration {

//--------------------------------------------------------------------------------------------------//
// THE CONTROLS.                                                                                   //
//--------------------------------------------------------------------------------------------------//

enum class Param : int {
	Enabled,
	Flock,    ///< how many birds, kMinBirds..kMaxBirds
	Mode,     ///< Grains or Taps (`Mode`)
	GrainSize, ///< log2(seconds): each grain's length, Grains only
	Envelope, ///< a grain's shape, 0..1 centred: swell, bell, pluck; Grains only
	Steps,    ///< how a bird's height becomes pitch: Free, Semitones, Fifths & Octaves; Grains only
	Reverse,  ///< the share of grains played backwards, 0..1; Grains only
	Cohesion, ///< 0 = a loose, wandering cloud; 1 = the flock gathers exactly at the centre
	Fear,     ///< how hard a detected hit kicks the birds outward
	Regroup,  ///< log2(seconds): how long the spring takes to bring them home; the bottom is instant
	Altitude, ///< how far height maps to pitch, 0..1 of ±kMaxPitchSemitones
	Wingspan, ///< how far across maps to pan, 0..1 of hard left/right
	Depth,    ///< how far depth maps to delay, 0..1 of kMaxDepthSeconds
	Distance, ///< how much further back also sounds further away (quieter, darker), 0..1
	Linger,   ///< how much the cloud feeds itself while the flock is unsettled, 0..1
	Arp,      ///< a zoned coordinate: what each pass round Linger's loop does to the pitch (`decodeArp`)
	Sync,     ///< the loop's step: Free, or a division of the host's beat (`kSyncNames`)
	Rate,     ///< log2(seconds): the loop's step in Free
	Regen,    ///< a constant feedback round the same loop, ungated by the flock, 0..1
	Tone,     ///< Regen's tilt, 0..1 centred: darker below, brighter above
	Startle,  ///< whether Regen's echoes reach the predator (Off/On): Off, they enter after it
	Motion,   ///< a zoned coordinate: each bird's own modulation — Tremolo, Vibrato, Swirl, Flutter, Glint (`decodeMotion`)
	MotionRate, ///< log2(Hz): the Motion's base rate; each bird runs a little off it
	Roost,    ///< freeze the buffer (Off/On)
	Mix,      ///< dry to flock, 0..1
	Seed,     ///< the flock's random stream
	kCount,
};

inline constexpr const char* kOffOnNames[] = { "Off", "On" };

enum class Mode : int { Grains, Taps, kCount };
inline constexpr const char* kModeNames[] = { "Grains", "Taps" };
inline constexpr int16_t kModeControl = static_cast<int16_t>(Param::Mode);
inline constexpr uint32_t kGrainsOnly = 1u << static_cast<unsigned>(Mode::Grains);

/// THE FLOCK'S SIZE. Four is the fewest that still reads as a cloud; 32 keeps separation's all-pairs pass (32² per
/// control tick) far under a block's budget.
inline constexpr int kMinBirds = 4;
inline constexpr int kMaxBirds = 32;

/// THE GRAIN SIZE KNOB'S TRAVEL, in log2(seconds): 5 ms (a buzz) to 250 ms (each grain a phrase), default 60 ms —
/// long enough that a pitched grain keeps its tone, short enough that a scatter reads as motion. THE BOTTOM IS A TIME,
/// NOT "OFF": `kTextOps` prints it so, because grains of 5 ms are still grains (the LogSeconds convention would read
/// "off", and there is no stage the device skips there — Taps is the Mode switch's, not this knob's).
inline constexpr double kGrainLog2Min = -7.643856189774724;  // log2(0.005)
inline constexpr double kGrainLog2Max = -2.0;                // log2(0.25)
inline constexpr double kGrainLog2Default = -4.058893689053568; // log2(0.06)
inline constexpr double kMaxGrainSeconds = 0.25;

/// IN TAPS, HOW FAST A BIRD'S READ HEAD AND PAN FOLLOW WHERE IT IS: a one-pole of this time per sample. The flock
/// moves every kTickSamples; the glide turns those steps into a continuous slide, which is the Doppler bend.
inline constexpr double kTapGlideSeconds = 0.020;

/// THE MAPPING'S EXTREMES: height ±1 is ±12 semitones at full Altitude; depth spans 0..250 ms at full Depth.
inline constexpr double kMaxPitchSemitones = 12.0;
inline constexpr double kMaxDepthSeconds = 0.250;

/// THE BUFFER: long enough for the longest grain read BACKWARDS an octave up — it starts at its bird's depth and travels
/// (1 + ratio) grain-lengths into the past, 250 + 3 x 250 ms — the longest of every grain's journeys, rounded up.
inline constexpr double kBufferSeconds = 1.1;

/// THE FLOCK MOVES ON A FIXED GRID OF kTickSamples, counted from the last reset — never per host block — so the
/// same samples in any partition give the same flock (the partition lesson, CLAUDE.md).
inline constexpr int kTickSamples = 32;

/// THE REGROUP KNOB'S TRAVEL, in log2(seconds): 50 ms..4 s, default 600 ms. THE BOTTOM MEANS NO TIME AT ALL
/// (device.h's LogSeconds rule): at the minimum the birds are held at home, so a scatter has no length.
inline constexpr double kRegroupLog2Min = -4.321928094887363; // log2(0.05)
inline constexpr double kRegroupLog2Max = 2.0;                // log2(4)
inline constexpr double kRegroupLog2Default = -0.736965594166206; // log2(0.6)

/// THE PREDATOR — an onset detector on max(|L|, |R|): a fast and a slow one-pole, and a hit when the fast one
/// passes the slow one by kOnsetRatio while armed. It re-arms once the fast one falls back under kRearmRatio, and
/// never fires twice within kMinHitSeconds. max(|L|,|R|) rather than the sum so a mono call (both channels the same
/// buffer) and a stereo call with the right channel silent see the same detector — the mono road is the stereo
/// road's left (CLAUDE.md).
/// THE PREDATOR HEARS THROUGH A HIGH-PASS at kOnsetHighPassHz, so DC and rumble — and a loop's low end, with Startle
/// on — cannot keep it firing; a hit is a transient, and transients live above it.
inline constexpr double kOnsetHighPassHz = 30.0;
inline constexpr double kOnsetFastSeconds = 0.001;
inline constexpr double kOnsetSlowSeconds = 0.100;
inline constexpr float kOnsetRatio = 2.0f;  // +6 dB over the slow level
inline constexpr float kRearmRatio = 1.25f;
/// A HIT MUST BE AUDIBLE: under -50 dBFS nothing counts, however sharp. The detector compares two followers of the same
/// signal, so it is level-free above this — and a faint tail's or echo's own wobble could otherwise startle the flock
/// from near-silence (heard: the detector going wild at very little output, at -80 dBFS this was).
inline constexpr float kOnsetFloor = 3.16e-3f;
inline constexpr double kMinHitSeconds = 0.030;

/// HOW FAR A HIT THROWS THE BIRDS at full Fear, in cube-units: to the wall. The kick is a VELOCITY sized so that the
/// spring home stops the bird at Fear·kScatterReach whatever Regroup says — a critically damped spring of ω kicked at
/// v peaks at v/(ω·e) — so Fear is how far and Regroup is how long, two knobs that do not trade against each other.
inline constexpr float kScatterReach = 1.0f;
inline constexpr float kEuler = 2.718281828459045f;

/// THE BIRDS' OWN MOTION: wandering at zero Cohesion, and separation's reach and strength at zero Cohesion. There is
/// no speed limit: it would cut a short Regroup's kick short, and the cube's walls already bound every bird.
inline constexpr float kWander = 6.0f;
inline constexpr float kSeparationRadius = 0.35f;
inline constexpr float kSeparationGain = 4.0f;
inline constexpr float kCohesionGain = 3.0f;
inline constexpr float kAlignmentGain = 2.0f;

/// THE CLOUD'S COHERENCE IS MEASURED, NOT GUESSED: the power of the mixed reads over the windows' mean power of the
/// reads themselves, each followed over kCoherenceSeconds. Its root is how much the mix lost to the reads disagreeing:
/// 1 when every read is the same read, about 1/√N for N unrelated ones — and, because it is measured, it also sees a
/// tone or a feedback comb lining the reads up, where an estimate from the birds' positions under-counted and let
/// Linger's loop grow (measured: +20 dB over the input, held only by the limiter). Floored at kMinCoherence, so the
/// level the engine buys back is at most +12 dB. With nothing to measure (silence), the last value is held.
inline constexpr double kCoherenceSeconds = 0.030;
inline constexpr double kMinCoherence = 0.25;
[[nodiscard]] inline double coherenceFrom(double mixPower, double readPower) noexcept {
	if (!(readPower > 1.0e-20)) {
		return 1.0;
	}
	const double c = std::sqrt(std::max(mixPower, 0.0) / readPower);
	return c > 1.0 - 1.0e-6 ? 1.0 : std::max(c, kMinCoherence);
}

/// LINGER'S LOOP LIMITER: the fed-back cloud is held under kLoopCeiling (0 dBFS) by a peak follower releasing over
/// kLoopLimiterReleaseSeconds — the backstop for the moment before the coherence measurement has caught up with a
/// change, so the loop can never build.
inline constexpr double kLoopCeiling = 1.0;
inline constexpr double kLoopLimiterReleaseSeconds = 0.050;

//--------------------------------------------------------------------------------------------------//
// THE ARP — what each pass round Linger's loop does to the pitch.                                    //
//--------------------------------------------------------------------------------------------------//
//
// **ONE UNBOUNDED COORDINATE, the house zone cell** (Delay's Tap Pattern is the model): the fraction of a lap times the
// zone count is the ZONE, and where the coordinate sits inside it is the POSITION, 0..1.
//   - SHIMMER (zone 0): every pass is shifted by the same interval, -12..+12 semitones by position, 0 at the centre —
//     so the default, the centre of zone 0, is Linger exactly as it was (no shifter in the loop at all).
//   - OCTAVES, FIFTHS, MAJOR, MINOR: pass k is the pattern's note k (the loop climbs it), folding back to the root
//     after STEPS notes; the position sets the steps, 2..6. Each pass shifts by the step from the last note to this
//     one, so what has gone round k times sits on note k.
// A pass is one trip round the loop: Rate in Free, or a division of the beat (`kSyncNames`), so an arp lands on the
// grid.

enum class ArpZone : int { Shimmer, Octaves, Fifths, Major, Minor, kCount };
inline constexpr device::ZoneName kArpZoneNames[] = {
	{ "Shimmer", "Every pass round the loop shifted by the same interval, from an octave down to an octave up; none "
	             "at the centre" },
	{ "Octaves", "The lingering cloud climbs in octaves, a few steps, then folds back to where it started" },
	{ "Fifths", "Root, fifth, octave and on, then back to the root" },
	{ "Major", "A major arpeggio, climbing as the cloud lingers" },
	{ "Minor", "A minor arpeggio, climbing as the cloud lingers" },
};
inline constexpr uint32_t kArpZones = static_cast<uint32_t>(ArpZone::kCount);
static_assert(std::size(kArpZoneNames) == kArpZones);
inline constexpr double kArpOneZone = 1.0 / static_cast<double>(kArpZones);
/// The centre of zone 0 — Shimmer at no shift — the default.
inline constexpr float kArpCoordDefault = 0.5f / static_cast<float>(kArpZones);
inline constexpr double kArpCoordMax = 8388608.0;
/// SHIMMER'S DEAD CENTRE: a position within this of 0.5 is no shift at all, so a coordinate that took a float round
/// trip lands on "off" rather than on a shift of a hundredth of a semitone that would put the shifter in the loop.
inline constexpr float kShimmerDeadZone = 0.02f;

struct ArpZoneAt {
	ArpZone zone = ArpZone::Shimmer;
	float position = 0.5f;
};
[[nodiscard]] inline ArpZoneAt decodeArp(float coord) noexcept {
	if (!std::isfinite(coord)) {
		return {};
	}
	const double c = static_cast<double>(coord);
	const double lap = c - std::floor(c);
	const double scaled = lap * static_cast<double>(kArpZones);
	const int zone = std::clamp(static_cast<int>(std::floor(scaled)), 0, static_cast<int>(kArpZones) - 1);
	return { static_cast<ArpZone>(zone), static_cast<float>(scaled - static_cast<double>(zone)) };
}

/// THE NOTES OF EACH ARP FAMILY, in semitones over the root — the first `arpSteps` of them are played.
inline constexpr std::array<std::array<int, 6>, 4> kArpNotes { {
	{ 0, 12, 24, 36, 48, 60 }, // Octaves
	{ 0, 7, 12, 19, 24, 31 },  // Fifths
	{ 0, 4, 7, 12, 16, 19 },   // Major
	{ 0, 3, 7, 12, 15, 19 },   // Minor
} };
inline constexpr int kMinArpSteps = 2;
inline constexpr int kMaxArpSteps = 6;
[[nodiscard]] inline int arpSteps(float position) noexcept {
	return kMinArpSteps + static_cast<int>(std::lround(std::clamp(position, 0.0f, 1.0f) * (kMaxArpSteps - kMinArpSteps)));
}

/// THE SHIFT, IN SEMITONES, OF THE PASS NUMBERED `pass` (0 the first after the cloud enters the loop): Shimmer's fixed
/// interval, or the step from the last note to this one — negative at the fold back to the root.
[[nodiscard]] inline double arpShift(float coord, uint64_t pass) noexcept {
	const ArpZoneAt at = decodeArp(coord);
	if (at.zone == ArpZone::Shimmer) {
		const float off = at.position - 0.5f;
		return std::fabs(off) <= kShimmerDeadZone ? 0.0 : 24.0 * static_cast<double>(off);
	}
	const auto& notes = kArpNotes[static_cast<size_t>(at.zone) - 1];
	const auto n = static_cast<uint64_t>(arpSteps(at.position));
	const int now = notes[static_cast<size_t>(pass % n)];
	const int before = notes[static_cast<size_t>((pass + n - 1) % n)];
	return static_cast<double>(now - before);
}

//--------------------------------------------------------------------------------------------------//
// THE LOOP'S STEP — Sync and Rate.                                                                   //
//--------------------------------------------------------------------------------------------------//

/// FREE, OR A DIVISION OF THE BEAT. In Free the Rate knob is the step; otherwise it is hidden (the honesty rule).
enum class Sync : int { Free, D32, D16T, D16, D8T, D8, D4, kCount };
inline constexpr const char* kSyncNames[] = { "Free", "1/32", "1/16T", "1/16", "1/8T", "1/8", "1/4" };
static_assert(std::size(kSyncNames) == static_cast<size_t>(Sync::kCount));
/// EACH DIVISION IN BEATS (quarter notes).
inline constexpr std::array<double, 7> kSyncBeats { 0.0, 0.125, 1.0 / 6.0, 0.25, 1.0 / 3.0, 0.5, 1.0 };
inline constexpr int16_t kSyncControl = static_cast<int16_t>(Param::Sync);
inline constexpr uint32_t kFreeOnly = 1u << static_cast<unsigned>(Sync::Free);
/// THE TEMPO WHEN THE HOST HAS NONE TO GIVE: a synced step still has a length.
inline constexpr double kFallbackSecondsPerBeat = 0.5;

/// THE RATE KNOB'S TRAVEL, in log2(seconds): 20 ms..1 s, default 80 ms (Linger's step before it had a knob). THE
/// BOTTOM IS A TIME, NOT "OFF" — `kTextOps` prints it so; there is no stage the loop skips there.
inline constexpr double kRateLog2Min = -5.643856189774724; // log2(0.02)
inline constexpr double kRateLog2Max = 0.0;                // log2(1)
inline constexpr double kRateLog2Default = -3.643856189774725; // log2(0.08)
/// THE LONGEST STEP: 1 s free, or a quarter note at 30 bpm; the recirculation line is this long and the step clamped
/// to it.
inline constexpr double kMaxLoopSeconds = 2.0;

/// THE LOOP'S STEP IN SECONDS for a Sync choice, a Rate, and the host's seconds per beat (0: none).
[[nodiscard]] inline double loopSeconds(int sync, float rateLog2, double secondsPerBeat) noexcept {
	const int s = std::clamp(sync, 0, static_cast<int>(Sync::kCount) - 1);
	if (s == static_cast<int>(Sync::Free)) {
		return std::exp2(std::clamp(static_cast<double>(rateLog2), kRateLog2Min, kRateLog2Max));
	}
	const double beat = secondsPerBeat > 0.0 ? secondsPerBeat : kFallbackSecondsPerBeat;
	return std::min(kMaxLoopSeconds, kSyncBeats[static_cast<size_t>(s)] * beat);
}

/// THE LOOP'S PITCH SHIFTER'S WINDOW: two read heads half a window apart, each swept across it and crossfaded on a
/// sin² — the classic delay-line shifter. 40 ms keeps a tone's period inside it down to 25 Hz.
inline constexpr double kShifterWindowSeconds = 0.040;

//--------------------------------------------------------------------------------------------------//
// REGEN AND TONE — a constant feedback round Linger's loop.                                          //
//--------------------------------------------------------------------------------------------------//
//
// REGEN takes the same loop return Linger does (one step behind, through the arp's shift, damped and high-passed) and
// adds it to the input at a constant gain — not gated by the flock, so a gathered flock under Regen is a clean echo
// every step, and a scattered one an echoing cloud. It enters AFTER the predator unless STARTLE is on, when a loud
// enough echo startles the flock again and the cloud can keep re-scattering itself. TONE tilts what Regen feeds back
// — darker below the centre (toward a one-pole low-pass at kToneCornerHz), brighter above (toward what that low-pass
// leaves) — a convex mix of the signal and a filtered copy, so no setting gains; flat, exactly, at the centre.
//
// **THE TOP OF REGEN IS JUST PAST UNITY, AND THE LOOP SUSTAINS THERE** — Delay's feedback over 100%, which is a delay's
// oldest instrument: the loop's own losses (its damping, its high-pass) would otherwise end even a full Regen, and the
// loop limiter holds what grows at 0 dBFS. A device that sustains by design stays awake (CLAUDE.md). LINGER AND REGEN
// SHARE kMaxTotalFeedback: past it BOTH are scaled down together, so neither crowds the other out (measured, before:
// with the pair capped at 0.95 and Linger taking 0.93 at full agitation, a full Regen was left 0.02 — off).
inline constexpr double kMaxRegen = 1.02;
inline constexpr double kMaxTotalFeedback = 1.02;
inline constexpr double kToneCornerHz = 1200.0;

/// LINGER'S AND REGEN'S GAINS, held to the pair's cap together: each is what it asks while the pair fits, and both are
/// scaled by the same factor when it does not.
struct LoopGains {
	double linger = 0.0;
	double regen = 0.0;
};
[[nodiscard]] inline LoopGains loopGains(double lingerFeedback, float regen) noexcept {
	const double r = kMaxRegen * static_cast<double>(std::clamp(regen, 0.0f, 1.0f));
	const double l = std::max(lingerFeedback, 0.0);
	const double total = l + r;
	if (total <= kMaxTotalFeedback) {
		return { l, r };
	}
	const double scale = kMaxTotalFeedback / total;
	return { l * scale, r * scale };
}

/// TONE'S TILT, -1 (dark) .. +1 (bright), from the 0..1 knob; exactly 0 at the centre.
[[nodiscard]] inline double toneTilt(float tone) noexcept {
	return 2.0 * static_cast<double>(std::clamp(tone, 0.0f, 1.0f)) - 1.0;
}
/// THE TILTED SAMPLE from the signal and its low-passed copy: a convex mix toward the low-pass (dark) or toward what
/// it leaves (bright). At tilt 0 it is the signal, exactly.
[[nodiscard]] inline double tilted(double x, double low, double tilt) noexcept {
	if (tilt == 0.0) {
		return x;
	}
	return tilt < 0.0 ? (1.0 + tilt) * x - tilt * low : (1.0 - tilt) * x + tilt * (x - low);
}

//--------------------------------------------------------------------------------------------------//
// MOTION — each bird's own modulation, so no two sound alike.                                        //
//--------------------------------------------------------------------------------------------------//
//
// **ONE ZONED COORDINATE**: the zone is the kind of motion, the position 0..1 within it the ONE amount — and behind that
// one number, three golden-ratio triangles give every bird its own phase, depth and rate (`birdMotion`): bird k reads a
// triangle wave at k/φ, k/φ² and k/φ³, points that never line up and never repeat, so the flock never pulses together.
// The amount scales the depth AND the spread of rates, so turning it up makes the birds both move more and diverge more.
//   - TREMOLO: each bird's level pulses.      - VIBRATO: each bird's pitch wavers (its read head rocks back and forth).
//   - SWIRL: each bird drifts across the field. - FLUTTER: each bird is chopped by a soft gate.
//   - GLINT: each bird brightens and darkens (its Distance filter swept).
// ZONE 0 AT POSITION 0 — the default — IS NO MOTION AT ALL, exactly: nothing is computed into the render.

enum class MotionZone : int { Tremolo, Vibrato, Swirl, Flutter, Glint, kCount };
inline constexpr device::ZoneName kMotionZoneNames[] = {
	{ "Tremolo", "Each bird's level pulses, every bird at its own phase and rate" },
	{ "Vibrato", "Each bird's pitch wavers, its read head rocking back and forth" },
	{ "Swirl", "Each bird drifts back and forth across the stereo field" },
	{ "Flutter", "Each bird is chopped by its own soft gate — a shimmering stutter" },
	{ "Glint", "Each bird brightens and darkens, its Distance filter swept" },
};
inline constexpr uint32_t kMotionZones = static_cast<uint32_t>(MotionZone::kCount);
static_assert(std::size(kMotionZoneNames) == kMotionZones);
inline constexpr double kMotionOneZone = 1.0 / static_cast<double>(kMotionZones);
inline constexpr float kMotionCoordDefault = 0.0f; ///< Tremolo at amount 0: no motion
/// MOTION'S DEAD START: an amount under this is none at all, so a zone's start reached through a float round trip (2/5 is
/// not exact) is "off" rather than a motion of a ten-millionth that would put the motion in the render.
inline constexpr float kMotionDeadZone = 0.005f;
inline constexpr double kMotionCoordMax = 8388608.0;

struct MotionAt {
	MotionZone zone = MotionZone::Tremolo;
	float amount = 0.0f;
};
[[nodiscard]] inline MotionAt decodeMotion(float coord) noexcept {
	if (!std::isfinite(coord)) {
		return {};
	}
	const double c = static_cast<double>(coord);
	const double lap = c - std::floor(c);
	const double scaled = lap * static_cast<double>(kMotionZones);
	const int zone = std::clamp(static_cast<int>(std::floor(scaled)), 0, static_cast<int>(kMotionZones) - 1);
	const float amount = static_cast<float>(scaled - static_cast<double>(zone));
	return { static_cast<MotionZone>(zone), amount < kMotionDeadZone ? 0.0f : amount };
}

/// THE MOTION RATE KNOB, in log2(Hz): 0.05..16 Hz, default 1.5 Hz.
inline constexpr double kMotionRateLog2Min = -4.321928094887363; // log2(0.05)
inline constexpr double kMotionRateLog2Max = 4.0;                // log2(16)
inline constexpr double kMotionRateLog2Default = 0.584962500721156; // log2(1.5)

/// THE GOLDEN TRIANGLE: a triangle wave 0..1..0 over one cycle, read at a point. Bird k reads it at k/φ^j.
inline constexpr double kInvPhi = 0.6180339887498949;
[[nodiscard]] inline double phiTriangle(int bird, int power) noexcept {
	double x = static_cast<double>(bird + 1);
	for (int j = 0; j < power; ++j) {
		x *= kInvPhi;
	}
	const double f = x - std::floor(x);
	return 1.0 - std::fabs(2.0 * f - 1.0);
}

/// ONE BIRD'S PLACE IN THE MOTION: its phase offset (0..1), its depth (0.35..1 of the amount), and its rate factor (the
/// base rate times 1 ± a quarter at full amount) — all from the golden triangles, so they are fixed per bird and spread.
struct BirdMotion {
	double phase = 0.0;
	double depth = 1.0;
	double rate = 1.0;
};
[[nodiscard]] inline BirdMotion birdMotion(int bird, float amount) noexcept {
	const double a = static_cast<double>(std::clamp(amount, 0.0f, 1.0f));
	return { phiTriangle(bird, 1), 0.35 + 0.65 * phiTriangle(bird, 2), 1.0 + 0.5 * a * (phiTriangle(bird, 3) - 0.5) };
}

/// WHAT ONE BIRD'S MOTION DOES at an LFO value s (-1..1) and a depth d (0..1), as the render applies it.
struct MotionEffect {
	double amp = 1.0;      ///< its level
	double lagCycles = 0.0; ///< Vibrato: its read head, in cycles of a ±kVibratoSemitones swing (scaled by the render)
	double pan = 0.0;      ///< Swirl: added to its across
	double glint = 0.0;    ///< Glint: added to its distance amount
};
inline constexpr double kVibratoSemitones = 0.7;
[[nodiscard]] inline MotionEffect motionEffect(MotionZone zone, double s, double d) noexcept {
	MotionEffect e;
	switch (zone) {
	case MotionZone::Tremolo: e.amp = 1.0 - d * (0.5 + 0.5 * s); break;
	case MotionZone::Vibrato: e.lagCycles = d * (1.0 + s); break; // 0..2d: the head only ever reads further back
	case MotionZone::Swirl: e.pan = d * s; break;
	case MotionZone::Flutter: e.amp = 1.0 - d * (0.5 - 0.5 * std::tanh(6.0 * s)); break;
	case MotionZone::Glint: e.glint = d * (0.5 + 0.5 * s); break;
	default: break;
	}
	return e;
}

/// THE GRAINS' NORMALISATION FLOOR: the reads are divided by the windows' sum, but never by less than this, so a
/// moment where every window is near zero fades instead of dividing by nothing. With the starts spread it never bites.
inline constexpr double kMinWindowSum = 0.05;

/// LINGER'S LOOP: the cloud returns to the buffer through ITS OWN kLoopSeconds delay, so every pass is at least that
/// long. Fed straight back into the grains' buffer, a pass near home was a lag of a few samples — hundreds of passes a
/// second, a cloud gone in a blink and a loop that boosts the bass like an integrator. The feedback per pass is then
/// set from a DECAY TIME (`feedbackFor`): up to kMaxLingerSeconds for 60 dB, times Linger, times how unsettled the
/// flock is — under 1 by construction, so the loop can only decay. kScatteredSpread is the spread that counts as fully
/// scattered (a flock nearly home is still mostly "in the air"); the feedback glides after the flock; the loop is
/// damped by a one-pole of kLoopDampSeconds (~4.8 kHz) so repeated passes darken rather than ring.
inline constexpr double kLoopSeconds = 0.080; ///< the loop's step at Rate's default, in Free
inline constexpr double kMaxLingerSeconds = 8.0;
inline constexpr float kScatteredSpread = 0.15f;
inline constexpr double kFeedbackGlideSeconds = 0.020;
inline constexpr double kLoopDampSeconds = 0.000033;
/// LINGER'S LOOP IS ALSO HIGH-PASSED at kLoopHighPassHz: a pitch-shifting loop builds sub-bass — the shifter's head
/// crossfade modulates what it reads, each pass resamples that again, and the debris recirculates (measured with the
/// arp on: 20 ms windows of the tail whose mean swung ±0.15). A gentle one-pole under the music keeps it out.
inline constexpr double kLoopHighPassHz = 40.0;

/// THE LOOP KEEPS THE GAIN IT IS ASKED FOR: each tick, the energy coming back round the loop is compared with the
/// energy written exactly one pass before it — what a pass really keeps — and that ratio, smoothed in the log domain
/// over kLoopMakeupSeconds, is made up to what Linger and Regen ask, by at most kMaxLoopMakeup. A scattered flock's
/// spread of delays recirculated pass after pass is a repeated comb, and on balance it drains the loop: measured with
/// Regen past unity, a gathered flock held its tail at the limiter and a scattered one fell 15 dB a second. THE RATIO
/// IS SMOOTHED, NOT THE ENERGIES: smoothed energies lag a decaying loop, so the pass-ago one read high and the make-up
/// over-corrected (measured: a full Linger, meant to fall 15 dB over two seconds, held level). Make-up only (never
/// below 1), with the loop limiter behind it.
inline constexpr double kLoopMakeupSeconds = 0.3;
inline constexpr double kMaxLoopMakeup = 4.0;
/// THE MAKE-UP FOR A PASS THAT KEEPS `keptLog` (the natural log of returned over written energy): what restores the
/// loss, between 1 and kMaxLoopMakeup.
[[nodiscard]] inline double loopMakeup(double keptLog) noexcept {
	return std::clamp(std::exp(-0.5 * keptLog), 1.0, kMaxLoopMakeup);
}
/// A FED-BACK SAMPLE UNDER THIS (-120 dBFS) IS WRITTEN AS EXACT ZERO, so a lingering tail ends in exact silence
/// rather than decaying through the denormals forever (the tail-reaches-zero rule, CLAUDE.md). -120 dB is under any
/// listener's floor and ends a full-Linger tail 2× its decay time after the input, not 2.7× at -160.
inline constexpr float kFeedbackFloor = 1.0e-6f;

/// HOW UNSETTLED A FLOCK IS, 0..1: the birds' RMS distance from home over kScatteredSpread, clamped. Exactly 0 for a
/// flock gathered at the centre.
[[nodiscard]] inline float agitationOf(float rmsSpread) noexcept {
	return std::clamp(rmsSpread / kScatteredSpread, 0.0f, 1.0f);
}

/// HOW LONG THE CLOUD TAKES TO FALL 60 dB at this Linger and agitation: 0 (no sustain at all) for a settled flock.
[[nodiscard]] inline double lingerSeconds(float linger, float agitation) noexcept {
	return kMaxLingerSeconds * static_cast<double>(std::clamp(linger, 0.0f, 1.0f)) * static_cast<double>(std::clamp(agitation, 0.0f, 1.0f));
}

/// THE FEEDBACK PER PASS that makes a cloud recirculating every kLoopSeconds fall 60 dB in `lingerSeconds`: 10^(-3·D/T),
/// exactly 0 when there is no sustain, and always under 1.
[[nodiscard]] inline double feedbackFor(float linger, float agitation) noexcept {
	const double t = lingerSeconds(linger, agitation);
	return t > 0.0 ? std::pow(10.0, -3.0 * kLoopSeconds / t) : 0.0;
}

/// THE SNAP: a bird nearer the centre than this, and slower, is put exactly AT the centre and stopped, so a
/// gathered flock is exactly centred rather than asymptotically so (the exact-centre claim above).
inline constexpr float kSnap = 1.0e-5f;

//--------------------------------------------------------------------------------------------------//
// THE LAWS — pure, so a test can restate them.                                                     //
//--------------------------------------------------------------------------------------------------//

/// A BIRD'S PAN: a balance law, unity at the centre on both sides, hard left (x·span = -1) silences the right.
struct PanGains {
	float left = 1.0f;
	float right = 1.0f;
};
[[nodiscard]] constexpr PanGains panGains(float x, float wingspan) noexcept {
	const float p = std::clamp(x * std::clamp(wingspan, 0.0f, 1.0f), -1.0f, 1.0f);
	return { p > 0.0f ? 1.0f - p : 1.0f, p < 0.0f ? 1.0f + p : 1.0f };
}

/// HOW HEIGHT BECOMES PITCH (Steps): continuously, or snapped to the nearest semitone, or to the nearest fifth or
/// octave (-12, -5, 0, +7, +12) — a scatter then throws harmonised pitch spray rather than detune.
enum class Steps : int { Free, Semitones, FifthsOctaves, kCount };
inline constexpr const char* kStepsNames[] = { "Free", "Semitones", "5ths & 8ves" };
static_assert(std::size(kStepsNames) == static_cast<size_t>(Steps::kCount));
[[nodiscard]] inline double steppedSemitones(double semis, int steps) noexcept {
	switch (static_cast<Steps>(std::clamp(steps, 0, static_cast<int>(Steps::kCount) - 1))) {
	case Steps::Semitones: return std::round(semis);
	case Steps::FifthsOctaves: {
		constexpr double kSet[] = { -12.0, -5.0, 0.0, 7.0, 12.0 };
		double best = 0.0;
		for (const double v : kSet) {
			if (std::fabs(v - semis) < std::fabs(best - semis)) {
				best = v;
			}
		}
		return best;
	}
	case Steps::Free:
	default: return semis;
	}
}

/// A BIRD'S PITCH, as a playback ratio: height y in -1..1 times Altitude of ±kMaxPitchSemitones, through Steps.
[[nodiscard]] inline double pitchRatio(float y, float altitude, int steps = 0) noexcept {
	const double semis = static_cast<double>(std::clamp(y, -1.0f, 1.0f)) *
	                     static_cast<double>(std::clamp(altitude, 0.0f, 1.0f)) * kMaxPitchSemitones;
	return std::exp2(steppedSemitones(semis, steps) / 12.0);
}

/// THE READ-AHEAD A GRAIN NEEDS FOR ITS OWN PITCH: a grain read faster than the buffer fills gains (ratio - 1) samples
/// on the write head every sample, so it starts that many grain-lengths back and ends on the newest sample. A grain at
/// unity or below needs none. Per grain, not per flock: a bird at unity pitch reads the input as it arrives.
[[nodiscard]] inline double readAheadSeconds(double ratio, double grainSeconds) noexcept {
	return std::max(0.0, ratio - 1.0) * grainSeconds;
}

/// A BIRD'S DELAY: its own read-ahead, plus how far the bird is from the centre in depth — |z| in 0..1 — mapped onto
/// 0..Depth·kMaxDepthSeconds. Distance either way delays, so the centre is the nearest place; a scatter throws birds
/// back in time in both directions alike. A bird exactly at the centre has no delay at all.
[[nodiscard]] inline double delaySeconds(float y, float z, float depth, float altitude, double grainSeconds,
                                         int steps = 0) noexcept {
	const double d01 = std::fabs(static_cast<double>(std::clamp(z, -1.0f, 1.0f)));
	return readAheadSeconds(pitchRatio(y, altitude, steps), grainSeconds) +
	       d01 * static_cast<double>(std::clamp(depth, 0.0f, 1.0f)) * kMaxDepthSeconds;
}

/// DISTANCE: a bird further back in time also sounds further away — quieter and darker — by how far it is from home in
/// depth (|z|) times the Distance knob. At the far wall at full Distance it is kDistanceFloorDb down and low-passed at
/// kDistanceCornerHz; at home, or with the knob at 0, it is untouched exactly (gain 1, and the filter's step 1, so the
/// read passes as it is). The corner falls exponentially with the amount, so the darkening is even to the ear.
inline constexpr double kDistanceFloorDb = -9.0;
inline constexpr double kDistanceCornerHz = 1500.0;
inline constexpr double kDistanceOpenHz = 20000.0;
[[nodiscard]] inline double distanceAmount(float z, float distance) noexcept {
	return std::fabs(static_cast<double>(std::clamp(z, -1.0f, 1.0f))) * static_cast<double>(std::clamp(distance, 0.0f, 1.0f));
}
[[nodiscard]] inline double distanceGain(double amount) noexcept {
	return amount > 0.0 ? std::pow(10.0, kDistanceFloorDb * amount / 20.0) : 1.0;
}
/// THE ONE-POLE STEP for a distance amount at a sample rate: exactly 1 (no filter) at amount 0.
[[nodiscard]] inline double distanceStep(double amount, double sampleRate) noexcept {
	if (!(amount > 0.0)) {
		return 1.0;
	}
	const double hz = kDistanceOpenHz * std::pow(kDistanceCornerHz / kDistanceOpenHz, amount);
	return 1.0 - std::exp(-2.0 * 3.141592653589793 * hz / sampleRate);
}

/// A TAP'S DELAY (Taps): depth only — a tap is never pitched, so it needs no read-ahead.
[[nodiscard]] inline double tapDelaySeconds(float z, float depth) noexcept {
	return std::fabs(static_cast<double>(std::clamp(z, -1.0f, 1.0f))) * static_cast<double>(std::clamp(depth, 0.0f, 1.0f)) *
	       kMaxDepthSeconds;
}

/// THE GRAIN SIZE KNOB'S VALUE AS SECONDS.
[[nodiscard]] inline double grainSeconds(float log2Seconds) noexcept {
	return std::exp2(std::clamp(static_cast<double>(log2Seconds), kGrainLog2Min, kGrainLog2Max));
}

/// THE SPRING HOME FOR A REGROUP TIME: a critically damped spring of natural frequency ω = 4/T, which settles in
/// about T. A time of 0 (the knob's bottom) is "no spring at all — held home", returned as ω = 0 and handled by
/// the engine as a hard hold.
[[nodiscard]] inline double springFor(double regroupSeconds) noexcept {
	return regroupSeconds > 0.0 ? 4.0 / regroupSeconds : 0.0;
}

/// THE REGROUP KNOB'S VALUE AS A TIME, its minimum meaning none (`comp_types.h`'s `timeSeconds` rule).
[[nodiscard]] inline double regroupSeconds(float log2Seconds) noexcept {
	const double s = std::exp2(static_cast<double>(log2Seconds));
	return s <= std::exp2(kRegroupLog2Min) * (1.0 + 1e-6) ? 0.0 : s;
}

/// ONE GRAIN'S ENVELOPE at t in 0..1 of its length, for an Envelope knob in 0..1: a rise to a peak at p and a fall
/// after it, each a raised-cosine quarter, so it starts and ends at exactly zero and is smooth through the peak. The
/// knob moves the peak: at the centre p = 1/2 and this IS the periodic Hann (sin²(πt)); toward 0 the peak slides late
/// (p → 0.95), a slow swell cut off like a reversed grain; toward 1 it slides early (p → 0.05), a plucked grain that
/// rings out.
[[nodiscard]] inline double envelopePeak(float envelope) noexcept {
	const double skew = 2.0 * static_cast<double>(std::clamp(envelope, 0.0f, 1.0f)) - 1.0; // -1 swell .. +1 pluck
	return 0.5 - 0.45 * skew;
}
[[nodiscard]] inline float grainEnvelope(double t, float envelope) noexcept {
	constexpr double kHalfPi = 1.5707963267948966;
	if (!(t > 0.0) || t >= 1.0) {
		return 0.0f;
	}
	const double p = envelopePeak(envelope);
	const double s = t < p ? std::sin(kHalfPi * t / p) : std::cos(kHalfPi * (t - p) / (1.0 - p));
	return static_cast<float>(s * s);
}

inline constexpr const char* kTags[] = { "granular", "texture", "stereo", "fx" };

inline constexpr device::Traits kTraits {
	.tag = "murm",
	.name = "Murmuration",
	.hasCard = true,
	// The card is what the main usage story reaches for; the window (`murmuration_expanded.h`) offers every control.
	.hasExpanded = true,
	.perVoiceControl = -1, // no per-voice road is implemented, so none is claimed (device.h's rule)
	.enableControl = static_cast<int>(Param::Enabled),
	.amountControl = -1,
	.faceControls = 0, // all of them
	.tags = kTags,
	.retiredKeys = {},
};

/// EVERY ROW BY FIELD NAME. The keys are new with the device; a key is never reused.
inline constexpr fx::ParamDesc kParamDescs[] = {
	{.key = "murm_enabled", .name = "Murmuration Enabled",
	 .min = 0.0, .max = 1.0, .def = 1.0, .stepped = true, .unit = fx::ParamUnit::Choice, .names = kOffOnNames,
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Bypass — off removes Murmuration from the chain"},
	{.key = "murm_flock", .name = "Murmuration Flock",
	 .min = static_cast<double>(kMinBirds), .max = static_cast<double>(kMaxBirds), .def = 16.0, .stepped = true,
	 .unit = fx::ParamUnit::Number, .names = {},
	 .modulatable = false, // a new flock size re-spaces every bird's grains: a step, so not a modulation target
	 .offsetsMayLeaveRange = false,
	 .tooltip = "How many birds — each one plays the sound back as its own stream of grains"},
	{.key = "murm_mode", .name = "Murmuration Mode",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = true, .unit = fx::ParamUnit::Choice, .names = kModeNames,
	 .modulatable = false, // a switch between two different renders: a step, so not a modulation target
	 .offsetsMayLeaveRange = false,
	 .tooltip = "Grains: each bird plays overlapping grains, pitched by its height. Taps: each bird is one sliding read head, "
	            "and its movement bends the pitch like tape"},
	{.key = "murm_grain_size", .name = "Murmuration Grain Size",
	 .min = kGrainLog2Min, .max = kGrainLog2Max, .def = kGrainLog2Default, .stepped = false,
	 .unit = fx::ParamUnit::LogSeconds, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How long each grain is — short buzzes and smears, long ones replay whole phrases",
	 .gateControl = kModeControl, .gateMask = kGrainsOnly},
	{.key = "murm_envelope", .name = "Murmuration Envelope",
	 .min = 0.0, .max = 1.0, .def = 0.5, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Each grain's shape: down swells in like a reversed grain, centre is a smooth bell, up is a plucked grain",
	 .gateControl = kModeControl, .gateMask = kGrainsOnly, .centred = true},
	{.key = "murm_steps", .name = "Murmuration Steps",
	 .min = 0.0, .max = static_cast<double>(static_cast<int>(Steps::kCount) - 1), .def = 0.0, .stepped = true,
	 .unit = fx::ParamUnit::Choice, .names = kStepsNames,
	 .modulatable = false, .offsetsMayLeaveRange = false,
	 .tooltip = "How a bird's height becomes pitch: freely, snapped to semitones, or to fifths and octaves — "
	            "harmonised pitch spray instead of detune",
	 .gateControl = kModeControl, .gateMask = kGrainsOnly},
	{.key = "murm_reverse", .name = "Murmuration Reverse",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How many grains play backwards — each grain chooses as it starts, the same way every time for a seed",
	 .gateControl = kModeControl, .gateMask = kGrainsOnly},
	{.key = "murm_cohesion", .name = "Murmuration Cohesion",
	 .min = 0.0, .max = 1.0, .def = 0.6, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How tightly the birds keep together — low is a wide, wandering cloud, full gathers them at the centre"},
	{.key = "murm_fear", .name = "Murmuration Fear",
	 .min = 0.0, .max = 1.0, .def = 0.5, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How hard each hit scatters the flock across stereo, pitch and time"},
	{.key = "murm_regroup", .name = "Murmuration Regroup",
	 .min = kRegroupLog2Min, .max = kRegroupLog2Max, .def = kRegroupLog2Default, .stepped = false,
	 .unit = fx::ParamUnit::LogSeconds, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How long the birds take to find each other again after a scatter — off at the bottom holds them home"},
	{.key = "murm_altitude", .name = "Murmuration Altitude",
	 .min = 0.0, .max = 1.0, .def = 0.25, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How far a bird's height bends its pitch — full is an octave up or down at the top and bottom",
	 .gateControl = kModeControl, .gateMask = kGrainsOnly},
	{.key = "murm_wingspan", .name = "Murmuration Wingspan",
	 .min = 0.0, .max = 1.0, .def = 0.7, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How far the flock spreads across the stereo field"},
	{.key = "murm_depth", .name = "Murmuration Depth",
	 .min = 0.0, .max = 1.0, .def = 0.3, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How far a bird's depth delays its grains — full is up to a quarter second behind"},
	{.key = "murm_distance", .name = "Murmuration Distance",
	 .min = 0.0, .max = 1.0, .def = 0.4, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How much a bird further back in time also sounds further away — quieter and darker"},
	{.key = "murm_linger", .name = "Murmuration Linger",
	 .min = 0.0, .max = 1.0, .def = 0.35, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How long the cloud lives on while the flock is scattered — it feeds itself until the birds settle"},
	{.key = "murm_arp", .name = "Murmuration Arp",
	 .min = -kArpCoordMax, .max = kArpCoordMax, .def = static_cast<double>(kArpCoordDefault), .stepped = false,
	 .unit = fx::ParamUnit::Number, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "What each pass round Linger's loop does to the pitch. Its zone is the family — Shimmer, Octaves, Fifths, "
	            "Major, Minor — and turning within it shapes that family: Shimmer's interval, or how many notes the arp "
	            "climbs before it folds back",
	 .zones = kArpZones, .modSpan = kArpOneZone, .zoneNames = kArpZoneNames, .shortName = "Arp"},
	{.key = "murm_sync", .name = "Murmuration Sync",
	 .min = 0.0, .max = static_cast<double>(static_cast<int>(Sync::kCount) - 1), .def = 0.0, .stepped = true,
	 .unit = fx::ParamUnit::Choice, .names = kSyncNames,
	 .modulatable = false, .offsetsMayLeaveRange = false,
	 .tooltip = "The loop's step: Free, set by Rate, or a division of the song's beat so the arp lands on the grid"},
	{.key = "murm_rate", .name = "Murmuration Rate",
	 .min = kRateLog2Min, .max = kRateLog2Max, .def = kRateLog2Default, .stepped = false,
	 .unit = fx::ParamUnit::LogSeconds, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How long one pass round the loop takes, in Free — the arp's step",
	 .gateControl = kSyncControl, .gateMask = kFreeOnly},
	{.key = "murm_regen", .name = "Murmuration Regen",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "A constant echo round the loop, every step: clean when the flock is gathered, a cloud when it is "
	            "scattered — and loud echoes startle the flock again"},
	{.key = "murm_tone", .name = "Murmuration Tone",
	 .min = 0.0, .max = 1.0, .def = 0.5, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Regen's colour: each echo darker below the centre, brighter above it",
	 .centred = true},
	{.key = "murm_startle", .name = "Murmuration Startle",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = true, .unit = fx::ParamUnit::Choice, .names = kOffOnNames,
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Whether Regen's echoes startle the flock again — on, a loud echo scatters the birds like a new hit"},
	{.key = "murm_motion", .name = "Murmuration Motion",
	 .min = -kMotionCoordMax, .max = kMotionCoordMax, .def = static_cast<double>(kMotionCoordDefault), .stepped = false,
	 .unit = fx::ParamUnit::Number, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Each bird's own movement, so no two sound alike. Its zone is the kind — Tremolo, Vibrato, Swirl, Flutter, "
	            "Glint — and turning within it is how much, the birds diverging further as it rises",
	 .zones = kMotionZones, .modSpan = kMotionOneZone, .zoneNames = kMotionZoneNames, .shortName = "Motion"},
	{.key = "murm_motion_rate", .name = "Murmuration Motion Rate",
	 .min = kMotionRateLog2Min, .max = kMotionRateLog2Max, .def = kMotionRateLog2Default, .stepped = false,
	 .unit = fx::ParamUnit::LogHertz, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How fast the birds move — each one a little faster or slower than this, so they drift apart"},
	{.key = "murm_roost", .name = "Murmuration Roost",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = true, .unit = fx::ParamUnit::Choice, .names = kOffOnNames,
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Freeze what the flock is playing: the birds keep flying over a held texture"},
	{.key = "murm_mix", .name = "Murmuration Mix",
	 .min = 0.0, .max = 1.0, .def = 0.5, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Dry to flock"},
	{.key = "murm_seed", .name = "Murmuration Seed",
	 .min = 0.0, .max = 9999.0, .def = 1.0, .stepped = true, .unit = fx::ParamUnit::Number, .names = {},
	 .modulatable = false, .offsetsMayLeaveRange = false,
	 .tooltip = "Which flock — the same seed gives the same birds every time the patch plays"},
};

static_assert(std::size(kParamDescs) == static_cast<size_t>(Param::kCount));

//--------------------------------------------------------------------------------------------------//
// WHAT A PATCH STORES — the settings only.                                                            //
//--------------------------------------------------------------------------------------------------//

struct Settings {
	bool enabled = true;
	int flock = 16;
	int mode = static_cast<int>(Mode::Grains);
	float grainSize = static_cast<float>(kGrainLog2Default);
	float envelope = 0.5f;
	int steps = static_cast<int>(Steps::Free);
	float reverse = 0.0f;
	float cohesion = 0.6f;
	float fear = 0.5f;
	float regroup = static_cast<float>(kRegroupLog2Default);
	float altitude = 0.25f;
	float wingspan = 0.7f;
	float depth = 0.3f;
	float distance = 0.4f;
	float linger = 0.35f;
	float arp = kArpCoordDefault;
	int sync = static_cast<int>(Sync::Free);
	float rate = static_cast<float>(kRateLog2Default);
	float regen = 0.0f;
	float tone = 0.5f;
	bool startle = false;
	float motion = kMotionCoordDefault;
	float motionRate = static_cast<float>(kMotionRateLog2Default);
	bool roost = false;
	float mix = 0.5f;
	int seed = 1;

	friend bool operator==(const Settings&, const Settings&) = default;
};

struct State {
	Settings settings {};

	friend bool operator==(const State&, const State&) = default;
};

using Row = std::array<float, static_cast<size_t>(Param::kCount)>;

Row rowOf(const State& state);
State stateOf(const Row& row, size_t fieldsPresent);
float valueOf(const State& state, Param param);
void setValueOf(State* state, Param param, float value);

//--------------------------------------------------------------------------------------------------//
// WHAT THE ENGINE PUBLISHES — the flock, for the card's picture.                                     //
//--------------------------------------------------------------------------------------------------//

/// THE READINGS, published once a block: how many birds there are, how many hits the predator has heard (mod 65536, so
/// the card can flash on a new one), then every bird's position — across, height, depth — in -1..1.
enum class Reading : size_t { Birds, HitSeq, Positions, Levels = Positions + 3 * kMaxBirds, kCount = Levels + kMaxBirds };
static_assert(static_cast<size_t>(Reading::kCount) <= 224, "the readings store holds 224 values per device");
[[nodiscard]] constexpr size_t birdReading(size_t bird, size_t axis) noexcept {
	return static_cast<size_t>(Reading::Positions) + 3 * bird + axis;
}
/// EACH BIRD'S LEVEL UNDER MOTION (Tremolo, Flutter: its amp; 1 otherwise), so the picture can show it pulse.
[[nodiscard]] constexpr size_t levelReading(size_t bird) noexcept {
	return static_cast<size_t>(Reading::Levels) + bird;
}

extern const device::AudioOps kAudioOps;
extern const device::TextOps kTextOps;

inline constexpr device::Descriptor kDescriptor {
	.traits = kTraits,
	.params = kParamDescs,
	.outputs = {},
	.audio = &kAudioOps,
	.text = &kTextOps,
	.category = device::Category::TimeSpace,
};

} // namespace feathers::fx::murmuration
