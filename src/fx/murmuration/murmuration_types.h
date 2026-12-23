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
#include "fx/wet_highpass.h"
#include "mod/trig.h"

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
// Reaction, so a snare scatters the flock across stereo, pitch and time — and the spring brings the birds home over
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
	GrainVar, ///< 0..1: how far each grain's length strays from Grain Size, a log-Laplace spread; Grains only
	Envelope, ///< a grain's shape, 0..1 centred: swell, bell, pluck; Grains only
	Steps,    ///< how a bird's height becomes pitch: Free, Semitones, Fifths & Octaves; Grains only
	Reverse,  ///< the share of grains played backwards, 0..1; Grains only
	Harmonics, ///< 0..1: how hard each grain is driven into its own saturator — every grain a different heat; Grains only
	Swoop,    ///< 0..1: how far each grain's pitch bends over its life, up or down, every grain its own; Grains only
	Ratchet,  ///< 0..1: the share of grains that stutter their first slice before playing on; Grains only
	Cohesion, ///< 0 = a loose, wandering cloud; 1 = the flock gathers exactly at the centre
	Reaction,     ///< how hard a detected hit kicks the birds outward
	Regroup,  ///< log2(seconds): how long the spring takes to bring them home; the bottom is instant
	Altitude, ///< how far height maps to pitch, 0..1 of ±kMaxPitchSemitones
	Wingspan, ///< how far across maps to pan, 0..1 of hard left/right
	Depth,    ///< how far depth maps to delay, 0..1 of kMaxDepthSeconds
	Distance, ///< how much further back also sounds further away (quieter, darker), 0..1
	Linger,   ///< how much the cloud feeds itself while the flock is unsettled, 0..1
	ArpKind,  ///< the arp's family (a mode cell): Shimmer, Octaves, Fifths, Major, Minor (`ArpKind`)
	Shimmer,  ///< Shimmer's interval, -1..1 of ±12 semitones: down below 0, up above
	ArpOctaves, ///< each family's own value, -1..1: how many notes (2..6 by size), climbing above 0, falling below
	ArpFifths,
	ArpMajor,
	ArpMinor,
	Sync,     ///< the loop's step: Free, or a division of the host's beat (`kSyncNames`)
	Rate,     ///< log2(seconds): the loop's step in Free
	Regen,    ///< a constant feedback round the same loop, ungated by the flock, 0..1
	Tone,     ///< Regen's tilt, 0..1 centred: darker below, brighter above
	Startle,  ///< whether Regen's echoes reach the predator (Off/On): Off, they enter after it
	MotionKind, ///< the kind of each bird's own movement (a mode cell): Tremolo, Vibrato, Swirl, Flutter, Glint
	Tremolo,  ///< each kind's own coordinate, unbounded: the phi triangles behind it set how the birds move (`motionShape`)
	Vibrato,
	Swirl,
	Flutter,
	Glint,
	MotionRate, ///< log2(Hz): the Motion's base rate; each bird runs a little off it
	MotionDepth, ///< 0..1: how much of the Motion is heard — every bird's movement scaled, whatever the kind
	Twin,     ///< 0..1: each bird's twin, a moment behind it and singing back into itself — a comb on what it reads
	TwinPitch, ///< log2(Hz): the twins' note, the comb's fundamental (while Twin Key is off)
	TwinKey,  ///< Off/On: the twins ring at the played note, Twin Semis from it, instead of at Twin Pitch
	TwinSemis, ///< semitones from the played note while Twin Key is on, -24..+24
	TwinSpread, ///< 0..1: how far apart the birds' twins are tuned, up to ±kTwinSpreadOctaves (golden sequence)
	TwinVar,  ///< 0..1: how far each grain retunes its bird's twin, a log-Laplace spread; Grains only
	Roost,    ///< freeze the buffer (Off/On)
	Trig,     ///< the house Trig (`mod/trig.h`): a rise startles the flock, as a hit does
	Notes,    ///< Off/On: a played note startles the flock, on its own sample (`fx/note_onsets.h`)
	HpWet,    ///< log2(Hz): the flock's highpass, after the effect and inside the mix (`fx/wet_highpass.h`); bottom off
	SubThru,  ///< give back from the dry what HP Wet took (Off/On), so the low end stays whole at any Mix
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

/// THE GRAIN SIZE KNOB'S TRAVEL, in log2(seconds): 5 ms (a buzz) to 1 s (each grain a phrase), default 60 ms —
/// long enough that a pitched grain keeps its tone, short enough that a scatter reads as motion. THE BOTTOM IS A TIME,
/// NOT "OFF": `kTextOps` prints it so, because grains of 5 ms are still grains (the LogSeconds convention would read
/// "off", and there is no stage the device skips there — Taps is the Mode switch's, not this knob's).
inline constexpr double kGrainLog2Min = -7.643856189774724;  // log2(0.005)
inline constexpr double kGrainLog2Max = 0.0;                 // log2(1): was 250 ms until 2026-12-22 (the values keep their meaning)
inline constexpr double kGrainLog2Default = -4.058893689053568; // log2(0.06)
inline constexpr double kMaxGrainSeconds = 1.0;

/// IN TAPS, HOW FAST A BIRD'S READ HEAD AND PAN FOLLOW WHERE IT IS: a one-pole of this time per sample. The flock
/// moves every kTickSamples; the glide turns those steps into a continuous slide, which is the Doppler bend.
inline constexpr double kTapGlideSeconds = 0.020;

/// THE MAPPING'S EXTREMES: height ±1 is ±12 semitones at full Altitude; depth spans 0..250 ms at full Depth.
inline constexpr double kMaxPitchSemitones = 12.0;
inline constexpr double kMaxDepthSeconds = 0.250;

/// THE BUFFER: long enough for the longest grain read BACKWARDS an octave up — it starts at its bird's depth and travels
/// (1 + ratio) grain-lengths into the past, 250 + 3 x 1000 ms — the longest of every grain's journeys, rounded up. Swoop
/// and Ratchet keep inside it: a swooped grain's pitch stays within an octave of unity, a ratcheted one reads less far.
inline constexpr double kBufferSeconds = 3.3;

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
/// THE SLOW FOLLOWER READS THE FAST ONE'S ENVELOPE, rising over kOnsetSlowSeconds and FALLING over kOnsetSlowFallSeconds:
/// as a hit dies away it follows the tail down, so the next hit is measured against what is still ringing, not against
/// the last one's peak — and a sustained note, which does not die away, keeps it level with itself and never retriggers.
/// It was a symmetric 100 ms follower of |x|, and close hits that rang were missed (measured: hits ringing ~125 ms, 100 ms
/// apart, 2 of 19 heard; now all). A lower kOnsetRatio heard more of the most overlapped hits but fired on a held tone.
inline constexpr double kOnsetSlowFallSeconds = 0.025;
inline constexpr float kOnsetRatio = 2.0f;  // +6 dB over the slow level
inline constexpr float kRearmRatio = 1.25f;
/// A HIT MUST BE AUDIBLE: under -50 dBFS nothing counts, however sharp. The detector compares two followers of the same
/// signal, so it is level-free above this — and a faint tail's or echo's own wobble could otherwise startle the flock
/// from near-silence (heard: the detector going wild at very little output, at -80 dBFS this was).
inline constexpr float kOnsetFloor = 3.16e-3f;
inline constexpr double kMinHitSeconds = 0.030;

/// HOW FAR A HIT THROWS THE BIRDS at full Reaction, in cube-units: to the wall. The kick is a VELOCITY sized so that the
/// spring home stops the bird at Reaction·kScatterReach whatever Regroup says — a critically damped spring of ω kicked at
/// v peaks at v/(ω·e) — so Reaction is how far and Regroup is how long, two knobs that do not trade against each other.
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
// **A FAMILY, AND EACH FAMILY ITS OWN VALUE** (a mode cell, as Shaper's Colour): the dropdown is the family, and each
// family keeps a value of its own, -1..1, so switching family neither moves nor partitions another's.
//   - SHIMMER: every pass is shifted by the same interval, the value times 12 semitones — down below 0, up above, and
//     at 0 (the default) Linger exactly as it was (no shifter in the loop at all).
//   - OCTAVES, FIFTHS, MAJOR, MINOR: pass k is the pattern's note k, folding back to the root after STEPS notes; the
//     value's size sets the steps, 2..6, and its sign the direction — climbing above 0, falling below. Each pass
//     shifts by the step from the last note to this one, so what has gone round k times sits on note k.
// A pass is one trip round the loop: Rate in Free, or a division of the beat (`kSyncNames`), so an arp lands on the
// grid.

enum class ArpKind : int { Shimmer, Octaves, Fifths, Major, Minor, kCount };
inline constexpr const char* kArpKindNames[] = { "Shimmer", "Octaves", "Fifths", "Major", "Minor" };
/// THE FACE'S SHORT NAMES (the Eroder's Type menu's idiom): the menu and the tooltip keep the full name.
inline constexpr const char* kArpKindFaceNames[] = { "Shim", "Oct", "5ths", "Maj", "Min" };
inline constexpr uint32_t kArpKinds = static_cast<uint32_t>(ArpKind::kCount);
static_assert(std::size(kArpKindNames) == kArpKinds);
static_assert(std::size(kArpKindFaceNames) == kArpKinds);
/// EACH FAMILY'S VALUE CONTROL, in kind order (each gated on its own kind).
inline constexpr std::array<Param, kArpKinds> kArpValueParams { Param::Shimmer, Param::ArpOctaves, Param::ArpFifths,
	                                                             Param::ArpMajor, Param::ArpMinor };
inline constexpr int16_t kArpKindControl = static_cast<int16_t>(Param::ArpKind);
/// THE DEFAULT ARP VALUE: four notes, climbing — the first pick of a family is an arp you can hear.
inline constexpr float kArpValueDefault = 0.5f;
/// SHIMMER'S DEAD CENTRE: a value within this of 0 is no shift at all, so a modulated value crossing 0 passes through
/// "off" rather than a shift of a thousandth of a semitone that would put the shifter in the loop.
inline constexpr float kShimmerDeadZone = 0.001f;

/// THE NOTES OF EACH ARP FAMILY, in semitones over the root — the first `arpSteps` of them are played.
inline constexpr std::array<std::array<int, 6>, 4> kArpNotes { {
	{ 0, 12, 24, 36, 48, 60 }, // Octaves
	{ 0, 7, 12, 19, 24, 31 },  // Fifths
	{ 0, 4, 7, 12, 16, 19 },   // Major
	{ 0, 3, 7, 12, 15, 19 },   // Minor
} };
inline constexpr int kMinArpSteps = 2;
inline constexpr int kMaxArpSteps = 6;
/// HOW MANY NOTES a family's value plays: its size, 0..1, as 2..6.
[[nodiscard]] inline int arpSteps(float value) noexcept {
	const float size = std::isfinite(value) ? std::min(std::fabs(value), 1.0f) : 0.0f;
	return kMinArpSteps + static_cast<int>(std::lround(size * (kMaxArpSteps - kMinArpSteps)));
}

/// THE SHIFT, IN SEMITONES, OF THE PASS NUMBERED `pass` (0 the first after the cloud enters the loop): Shimmer's fixed
/// interval, or the step from the last note to this one — negative at a climbing arp's fold back to the root, and
/// mirrored for a falling one.
[[nodiscard]] inline double arpShift(int kind, float value, uint64_t pass) noexcept {
	if (!std::isfinite(value)) {
		return 0.0;
	}
	const int k = std::clamp(kind, 0, static_cast<int>(kArpKinds) - 1);
	if (static_cast<ArpKind>(k) == ArpKind::Shimmer) {
		const float v = std::clamp(value, -1.0f, 1.0f);
		return std::fabs(v) <= kShimmerDeadZone ? 0.0 : 12.0 * static_cast<double>(v);
	}
	const auto& notes = kArpNotes[static_cast<size_t>(k) - 1];
	const auto n = static_cast<uint64_t>(arpSteps(value));
	const int now = notes[static_cast<size_t>(pass % n)];
	const int before = notes[static_cast<size_t>((pass + n - 1) % n)];
	const double step = static_cast<double>(now - before);
	return value < 0.0f ? -step : step;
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

/// THE RATE KNOB'S TRAVEL, in log2(Hz) — passes a second, so clockwise is FASTER, as Motion's Rate (heard: as a time it
/// read backwards, a higher value a longer step): 1..50 Hz, a step of 1 s down to 20 ms, default 12.5 Hz (80 ms,
/// Linger's step before it had a knob).
inline constexpr double kRateLog2Min = 0.0;                   // log2(1): a 1 s step
inline constexpr double kRateLog2Max = 5.643856189774724;     // log2(50): a 20 ms step
inline constexpr double kRateLog2Default = 3.643856189774725; // log2(12.5): an 80 ms step
/// THE LONGEST STEP: 1 s free, or a quarter note at 30 bpm; the recirculation line is this long and the step clamped
/// to it.
inline constexpr double kMaxLoopSeconds = 2.0;

/// THE LOOP'S STEP IN SECONDS for a Sync choice, a Rate, and the host's seconds per beat (0: none).
[[nodiscard]] inline double loopSeconds(int sync, float rateLog2, double secondsPerBeat) noexcept {
	const int s = std::clamp(sync, 0, static_cast<int>(Sync::kCount) - 1);
	if (s == static_cast<int>(Sync::Free)) {
		return std::exp2(-std::clamp(static_cast<double>(rateLog2), kRateLog2Min, kRateLog2Max)); // a period: 1 / Hz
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
// **A KIND, AND EACH KIND ITS OWN UNBOUNDED COORDINATE** (a mode cell): the dropdown is the kind of movement, and each
// kind keeps its own coordinate, never partitioned and never ending. Behind the ONE number, a bank of phi triangles
// (`motionShape`) — triangles at golden-ratio rates, so their peaks never line up and the walk never repeats — sets
// how much the birds move, how far apart their phases sit, how much their depths and rates differ, and the shape of
// their wave. Turning the coordinate is a walk through flocks that move differently; 0 is still.
//   - TREMOLO: each bird's level pulses.      - VIBRATO: each bird's pitch wavers (its read head rocks back and forth).
//   - SWIRL: each bird drifts across the field. - FLUTTER: each bird is chopped by a soft gate.
//   - GLINT: each bird brightens and darkens (its Distance filter swept).
// Every bird k then takes its own place in that from three golden sequences (k/φ, k/φ², k/φ³: `birdMotion`).
// AT 0 THERE IS NO MOTION AT ALL, exactly: nothing is computed into the render.

enum class MotionKind : int { Tremolo, Vibrato, Swirl, Flutter, Glint, kCount };
inline constexpr const char* kMotionKindNames[] = { "Tremolo", "Vibrato", "Swirl", "Flutter", "Glint" };
inline constexpr const char* kMotionKindFaceNames[] = { "Trem", "Vib", "Swrl", "Flut", "Glnt" };
inline constexpr uint32_t kMotionKinds = static_cast<uint32_t>(MotionKind::kCount);
static_assert(std::size(kMotionKindNames) == kMotionKinds);
static_assert(std::size(kMotionKindFaceNames) == kMotionKinds);
inline constexpr std::array<Param, kMotionKinds> kMotionValueParams { Param::Tremolo, Param::Vibrato, Param::Swirl,
	                                                                   Param::Flutter, Param::Glint };
inline constexpr int16_t kMotionKindControl = static_cast<int16_t>(Param::MotionKind);
inline constexpr double kMotionCoordMax = 8388608.0;
/// MOTION'S STILL POINT: a coordinate within this of 0 is no motion, so a modulated one crossing 0 passes through it.
inline constexpr double kMotionDeadZone = 1.0e-4;
/// HOW FAR FROM 0 THE MOVEMENT HAS FADED FULLY IN — 0 is still and the first half unit a fade, so the start of the
/// coordinate behaves as an amount; past it the triangles wander.
inline constexpr double kMotionFadeIn = 0.5;

/// THE MOTION RATE KNOB, in log2(Hz): 0.05..16 Hz, default 1.5 Hz.
inline constexpr double kMotionRateLog2Min = -4.321928094887363; // log2(0.05)
inline constexpr double kMotionRateLog2Max = 4.0;                // log2(16)
inline constexpr double kMotionRateLog2Default = 0.584962500721156; // log2(1.5)

/// A TRIANGLE, 0..1..0 over one unit — the phi bank's wave (`character/phi_triangle.hpp`'s, restated in double so an
/// unbounded coordinate keeps its fraction out to 2^23).
[[nodiscard]] inline double unitTriangle(double x) noexcept {
	const double f = x - std::floor(x);
	return 1.0 - std::fabs(2.0 * f - 1.0);
}

/// WHAT THE PHI TRIANGLES SAY AT A COORDINATE: five triangles at φ^-½, φ^½, φ, φ^1.5 and φ² of the coordinate, each
/// with its own offset, so turning it walks through every combination and never comes back to one.
struct MotionShape {
	double depth = 0.0;       ///< how much the birds move, 0..1 (0 at the coordinate's 0, faded in over kMotionFadeIn)
	double phaseSpread = 0.0; ///< how far apart their phases sit, 0.3..1 of a cycle
	double depthSpread = 0.0; ///< how much their depths differ, 0..1
	double rateSpread = 0.0;  ///< how much their rates differ, 0..1 (±30% at 1)
	double shape = 1.0;       ///< the wave's exponent, 0.35..2.8: under 1 squarer, over 1 peakier
};
inline constexpr double kPhiPowHalfDown = 0.7861513777574233; // φ^-0.5
inline constexpr double kPhiPowHalf = 1.272019649514069;      // φ^0.5
inline constexpr double kPhi = 1.618033988749895;
inline constexpr double kPhiPowThreeHalves = 2.058171027271492; // φ^1.5
inline constexpr double kPhiSquared = 2.618033988749895;
[[nodiscard]] inline MotionShape motionShape(double coord) noexcept {
	MotionShape m;
	if (!std::isfinite(coord) || std::fabs(coord) < kMotionDeadZone) {
		return m;
	}
	const double fade = std::min(1.0, std::fabs(coord) / kMotionFadeIn);
	m.depth = fade * (0.4 + 0.6 * unitTriangle(coord * kPhiPowHalfDown + 0.25));
	m.phaseSpread = 0.3 + 0.7 * unitTriangle(coord * kPhiPowHalf + 0.6);
	m.depthSpread = unitTriangle(coord * kPhi + 0.15);
	m.rateSpread = unitTriangle(coord * kPhiPowThreeHalves + 0.4);
	m.shape = std::exp2(1.5 * (2.0 * unitTriangle(coord * kPhiSquared + 0.8) - 1.0));
	return m;
}

/// THE GOLDEN SEQUENCE'S TRIANGLE: bird k's own point, at (k+1)/φ^power — never two birds alike.
inline constexpr double kInvPhi = 0.6180339887498949;
[[nodiscard]] inline double phiTriangle(int bird, int power) noexcept {
	double x = static_cast<double>(bird + 1);
	for (int j = 0; j < power; ++j) {
		x *= kInvPhi;
	}
	return unitTriangle(x);
}

/// ONE BIRD'S PLACE IN THE MOTION: its phase offset (cycles), its depth (of the shape's), and its rate factor.
struct BirdMotion {
	double phase = 0.0;
	double depth = 1.0;
	double rate = 1.0;
};
[[nodiscard]] inline BirdMotion birdMotion(int bird, const MotionShape& m) noexcept {
	return { m.phaseSpread * phiTriangle(bird, 1), 1.0 - 0.65 * m.depthSpread * (1.0 - phiTriangle(bird, 2)),
		     1.0 + 0.6 * m.rateSpread * (phiTriangle(bird, 3) - 0.5) };
}

/// THE WAVE AT A SINE VALUE s, shaped: sign(s)·|s|^shape — squarer under 1, peakier over.
[[nodiscard]] inline double shapedWave(double s, double shape) noexcept {
	return std::copysign(std::pow(std::fabs(s), shape), s);
}

/// WHAT ONE BIRD'S MOTION DOES at an LFO value s (-1..1) and a depth d (0..1), as the render applies it.
struct MotionEffect {
	double amp = 1.0;       ///< its level
	double lagCycles = 0.0; ///< Vibrato: its read head, in cycles of a ±kVibratoSemitones swing (scaled by the render)
	double pan = 0.0;       ///< Swirl: added to its across
	double glint = 0.0;     ///< Glint: added to its distance amount
};
inline constexpr double kVibratoSemitones = 0.7;
[[nodiscard]] inline MotionEffect motionEffect(MotionKind kind, double s, double d) noexcept {
	MotionEffect e;
	switch (kind) {
	case MotionKind::Tremolo: e.amp = 1.0 - d * (0.5 + 0.5 * s); break;
	case MotionKind::Vibrato: e.lagCycles = d * (1.0 + s); break; // 0..2d: the head only ever reads further back
	case MotionKind::Swirl: e.pan = d * s; break;
	case MotionKind::Flutter: e.amp = 1.0 - d * (0.5 - 0.5 * std::tanh(6.0 * s)); break;
	case MotionKind::Glint: e.glint = d * (0.5 + 0.5 * s); break;
	default: break;
	}
	return e;
}

//--------------------------------------------------------------------------------------------------//
// TWIN — every bird's twin, flying a moment behind it.                                              //
//--------------------------------------------------------------------------------------------------//
// Each bird's heard read goes through its OWN feedback comb: the twin is the read D samples ago, fed back into
// itself, so the bird rings at 1/D — a note of its own. The twins are tuned round Pitch, each bird k at its own place
// in ±Spread octaves from the golden sequence ((k+1)/φ², its fraction: `twinOffset`), so the flock rings as a cluster, never a unison.
// Twin sets the comb's feedback and how much of it is heard; the comb's power gain for broadband sound is made up
// (`twinNorm`), so turning Twin up colours the flock rather than swelling it. What is heard only: Linger's loop takes
// the plain reads, as it does under Motion. AT 0 THERE IS NO TWIN AT ALL, exactly: nothing is computed into the render.
inline constexpr double kTwinHzLog2Min = 5.321928094887363;  // log2(40)
inline constexpr double kTwinHzLog2Max = 11.0;               // log2(2048)
inline constexpr double kTwinHzLog2Default = 7.78135971352466; // log2(220)
inline constexpr double kTwinSpreadOctaves = 1.0;
inline constexpr double kTwinMaxFeedback = 0.85;
/// THE TOP OF TWIN RINGS HARDER: the feedback climbs a further kTwinTopFeedback over the last of the knob (as Twin⁴),
/// so the middle is what it was and full Twin rings at 0.95.
inline constexpr double kTwinTopFeedback = 0.10;
/// THE TWINS' STEREO AT THE EXTREMES: each bird's right twin is tuned off its left by up to kTwinStereoOctaves (3
/// semitones), either way by its own golden fraction, times Spread and Twin² — nothing at Spread 0, little in the middle
/// of Twin, a wide beating pair at full. The left is the bird's note, so the mono road is what it was.
inline constexpr double kTwinStereoOctaves = 0.25;
/// THE LOWEST NOTE A TWIN CAN TAKE, which sizes its line: Pitch's bottom, a full Spread below it, and a stereo detune.
inline constexpr double kTwinLowestHz = 18.0;
/// BIRD k's TWIN, in octaves from Pitch at full Spread: -1..1 over the golden sequence's fractions — never two birds
/// alike, and any first few birds already spread across the range (not folded, as a triangle of it would be).
[[nodiscard]] inline double twinOffset(int bird) noexcept {
	const double x = static_cast<double>(bird + 1) * (kInvPhi * kInvPhi);
	return 2.0 * (x - std::floor(x)) - 1.0;
}
/// TWIN KEY: the twins follow the played note — the note a held key latched, held after the release (the Phaser's
/// and OWLTT's rule), middle C before any — at Twin Semis from it, in Twin Pitch's place. Its range is Pitch's.
inline constexpr double kTwinSemisMin = -24.0;
inline constexpr double kTwinSemisMax = 24.0;
inline constexpr double kTwinNoteBeforeAny = 60.0;
/// THE TWINS' NOTE IN log2(Hz): Twin Pitch, or with Twin Key the played note at Twin Semis from it, held to Pitch's range.
[[nodiscard]] inline float twinNoteLog2(bool key, float pitchLog2, double noteSemitones, float semis) noexcept {
	if (!key) {
		return pitchLog2;
	}
	const double p = std::isfinite(noteSemitones) ? std::clamp(noteSemitones, -60.0, 200.0) : kTwinNoteBeforeAny;
	const double s = std::clamp(static_cast<double>(semis), kTwinSemisMin, kTwinSemisMax);
	const double log2Hz = std::log2(440.0) + (p - 69.0 + s) / 12.0;
	return static_cast<float>(std::clamp(log2Hz, kTwinHzLog2Min, kTwinHzLog2Max));
}
/// BIRD k's RIGHT TWIN, in octaves off its left, at a Spread and Twin: ±kTwinStereoOctaves·Spread·Twin², its sign and
/// size its own golden fraction (k/φ³).
[[nodiscard]] inline double twinStereoOctaves(int bird, float spread, double twin) noexcept {
	const double x = static_cast<double>(bird + 1) * (kInvPhi * kInvPhi * kInvPhi);
	const double t = std::clamp(twin, 0.0, 1.0);
	return kTwinStereoOctaves * static_cast<double>(std::clamp(spread, 0.0f, 1.0f)) * t * t * (2.0 * (x - std::floor(x)) - 1.0);
}
/// BIRD k's TWIN NOTE at a Pitch (log2 Hz) and Spread.
[[nodiscard]] inline double twinHz(int bird, float pitchLog2, float spread) noexcept {
	const double p = std::clamp(static_cast<double>(pitchLog2), kTwinHzLog2Min, kTwinHzLog2Max);
	const double s = static_cast<double>(std::clamp(spread, 0.0f, 1.0f));
	return std::exp2(p + kTwinSpreadOctaves * s * twinOffset(bird));
}
/// THE COMB'S FEEDBACK AT A TWIN AMOUNT.
[[nodiscard]] inline double twinFeedback(double twin) noexcept {
	const double t = std::clamp(twin, 0.0, 1.0);
	return kTwinMaxFeedback * t + kTwinTopFeedback * t * t * t * t;
}
/// THE MAKE-UP that holds a broadband read's power through a comb of feedback g: y = x + g·y[n-D] passes white power
/// 1/(1-g²), so √(1-g²) restores it. A note on the comb's own teeth still rings up — that is the point — by at most
/// √((1+g)/(1-g)) (6.2× at full Twin's 0.95).
[[nodiscard]] inline double twinNorm(double feedback) noexcept {
	return std::sqrt(1.0 - feedback * feedback);
}

//--------------------------------------------------------------------------------------------------//
// HARMONICS — every grain its own heat.                                                             //
//--------------------------------------------------------------------------------------------------//
// Each grain's read goes through a soft saturator of its own: a drive and a bias (the bias tilts it from odd harmonics
// toward even) drawn, as the grain starts, from a low-discrepancy sequence over that bird's grain count — so
// neighbouring grains are never alike, and the same flock heats the same way every time. The shape passes a small
// signal at exactly unity, and a make-up holds a kHeatReference sine at its level, so turning Harmonics up adds
// harmonics rather than level. Each bird's heated read is then DC-blocked (even harmonics carry a DC of their own,
// which a grain's window would turn into a thump at the grain rate). What is heard only; Linger's loop takes the plain
// reads. AT 0 THERE IS NO HEAT AT ALL, exactly: nothing is computed into the render.
inline constexpr double kHeatMaxDrive = 12.0;
inline constexpr double kHeatMaxBias = 0.6;
inline constexpr double kHeatReference = 0.25; ///< the sine peak (-12 dBFS) whose level the make-up holds
inline constexpr double kHeatDcHz = 20.0;
/// THE SEQUENCE: the plastic number's two-dimensional golden sequence (R2) — the generalised golden ratio's, so every
/// pair of grain draws covers the square evenly.
inline constexpr double kR2a = 0.7548776662466927;
inline constexpr double kR2b = 0.5698402909980532;
/// ONE GRAIN'S HEAT: its drive (0 is none), its bias, and the make-up for both.
struct GrainHeat {
	double drive = 0.0;
	double bias = 0.0;
	double makeup = 1.0;
	double offset = 0.0; ///< tanh(drive·bias): what the shape takes away so silence stays silence
	double slope = 1.0;  ///< drive·sech²(drive·bias): the shape's slope at 0, divided out
};
[[nodiscard]] inline double heatShape(const GrainHeat& h, double x) noexcept {
	return (std::tanh(h.drive * (x + h.bias)) - h.offset) / h.slope;
}
/// THE HEAT OF BIRD k's n-th GRAIN at a Harmonics amount: a drive from a quarter to all of h·kHeatMaxDrive, and a bias
/// from none (odd harmonics only) up to h·kHeatMaxBias — the grain's own point in R2.
[[nodiscard]] inline GrainHeat grainHeat(int bird, uint32_t grain, float harmonics) noexcept {
	GrainHeat g;
	const double h = static_cast<double>(std::clamp(harmonics, 0.0f, 1.0f));
	if (h <= 0.0) {
		return g;
	}
	const double m = static_cast<double>(grain) * 32.0 + static_cast<double>(bird) + 1.0;
	const double u1 = 0.5 + m * kR2a - std::floor(0.5 + m * kR2a);
	const double u2 = 0.5 + m * kR2b - std::floor(0.5 + m * kR2b);
	g.drive = h * kHeatMaxDrive * (0.25 + 0.75 * u1);
	// ONE-SIGNED: a bias's sign flips its even harmonics' polarity, so grains biased either way, overlapping on the same
	// read, cancelled them (measured: a gathered flock's second harmonic 39 dB under the fundamental). Its SIZE varies.
	g.bias = h * kHeatMaxBias * u2;
	g.offset = std::tanh(g.drive * g.bias);
	g.slope = g.drive * (1.0 - g.offset * g.offset);
	// THE MAKE-UP: the reference sine's peak-to-peak through the shape, back to its own.
	const double span = heatShape(g, kHeatReference) - heatShape(g, -kHeatReference);
	g.makeup = span > 1.0e-9 ? 2.0 * kHeatReference / span : 1.0;
	return g;
}

//--------------------------------------------------------------------------------------------------//
// HP WET AND SUB THRU — the house's (`fx/wet_highpass.h`: the Smooth Shaper's, the Eroder's).                //
//--------------------------------------------------------------------------------------------------//
// AFTER THE EFFECT, INSIDE THE MIX: the flock's heard cloud through the shared two-pole highpass, then crossfaded with
// the dry by Mix. Sub Thru adds back what the same filter takes from the dry, so the kick's sub stays whole at any Mix
// while the flock's own lows — its pitched-down rumble, Linger's low build-up — are cut. What is heard only: Linger's
// loop takes the cloud before it. At the bottom there is no filter at all, to the bit. Latched on the tick.
inline constexpr double kHpNyquistFraction = 0.45;

//--------------------------------------------------------------------------------------------------//
// SWOOP AND RATCHET — how a grain travels through what it reads.                                     //
//--------------------------------------------------------------------------------------------------//
// A grain's read head advances `ratio` samples a sample while the buffer moves on by one, so a grain at sample p of its
// life reads `startLag + p - A(q)` behind the newest sample (reversed: `+ A(q)`), A the head's advance and q how far
// into its material the grain is. Plain, q = p and A = ratio·q: the old law, and the render keeps the old expression
// for it, to the bit.
// SWOOP bends the pitch over the grain's life: ratio·2^(bend·q/L), bend in octaves, every grain its own from the
// golden sequence over its bird's grain count, and held so the pitch stays within an octave of unity (what the buffer
// is sized for). A is its integral, in closed form. A forward grain starts far enough back that it never overtakes the
// write head (`swoopReadAhead`).
// RATCHET: a share of grains repeat their first slice (half the grain shared among 2..4 repeats) before playing on —
// q runs the slice again and again, then carries on from its end without a seam. Each repeat's edges are faded over
// kRatchetFadeSeconds so the stutter does not click. AT 0 BOTH ARE NOTHING AT ALL, exactly.
inline constexpr double kSwoopOctaves = 1.0;
inline constexpr double kSwoopRatioMin = 0.5;
inline constexpr double kSwoopRatioMax = 2.0;
inline constexpr double kRatchetFadeSeconds = 0.0015;
inline constexpr double kRoot2Less1 = 0.41421356237309515; // √2 - 1
inline constexpr double kRoot5Less2 = 0.2360679774997898;  // √5 - 2
[[nodiscard]] inline double grainDraw(int bird, uint32_t grain, double step) noexcept {
	const double m = static_cast<double>(grain) * 32.0 + static_cast<double>(bird) + 1.0;
	const double x = 0.5 + m * step;
	return x - std::floor(x);
}
/// BIRD k's n-th GRAIN'S BEND, in octaves: up to ±Swoop·kSwoopOctaves, held so the pitch ends within an octave of unity.
[[nodiscard]] inline double grainSwoop(int bird, uint32_t grain, float swoop, double ratio) noexcept {
	const double s = static_cast<double>(std::clamp(swoop, 0.0f, 1.0f));
	if (s <= 0.0) {
		return 0.0;
	}
	const double bend = s * kSwoopOctaves * (2.0 * grainDraw(bird, grain, kInvPhi) - 1.0);
	return std::clamp(bend, std::log2(kSwoopRatioMin / ratio), std::log2(kSwoopRatioMax / ratio));
}
/// THE HEAD'S ADVANCE after q samples of material, for a grain of length L at `ratio` bending by `bend` octaves.
[[nodiscard]] inline double grainAdvance(double ratio, double bend, double length, double q) noexcept {
	if (bend == 0.0) {
		return ratio * q;
	}
	const double k = bend * 0.6931471805599453 / length; // ln 2 · bend / L
	return ratio * std::expm1(k * q) / k;
}
/// HOW FAR BACK A SWOOPED FORWARD GRAIN MUST START (samples beyond its depth): the most its head gains on the write head,
/// max over its life of A(p) - p — at its end, or where its pitch crosses unity on the way down.
[[nodiscard]] inline double swoopReadAhead(double ratio, double bend, double length) noexcept {
	double most = std::max(0.0, grainAdvance(ratio, bend, length, length) - length);
	if (bend != 0.0) {
		const double cross = length * std::log2(1.0 / ratio) / bend; // where ratio·2^(bend·p/L) = 1
		if (cross > 0.0 && cross < length) {
			most = std::max(most, grainAdvance(ratio, bend, length, cross) - cross);
		}
	}
	return most;
}
/// ONE GRAIN'S RATCHET: how many times its first slice plays (1: no ratchet), and the slice's length in samples.
struct GrainRatchet {
	int repeats = 1;
	int slice = 0;
};
[[nodiscard]] inline GrainRatchet grainRatchet(int bird, uint32_t grain, float ratchet, int length) noexcept {
	GrainRatchet r;
	if (!(ratchet > 0.0f) || grainDraw(bird, grain, kRoot2Less1) >= static_cast<double>(std::min(ratchet, 1.0f))) {
		return r;
	}
	r.repeats = 2 + std::min(2, static_cast<int>(grainDraw(bird, grain, kRoot5Less2) * 3.0));
	r.slice = std::max(8, length / (2 * r.repeats));
	return r;
}
/// HOW FAR INTO ITS MATERIAL a grain is at sample p of its life: the slice over and over, then on from its end.
[[nodiscard]] inline int ratchetPhase(const GrainRatchet& r, int p) noexcept {
	if (r.repeats <= 1) {
		return p;
	}
	const int stutter = r.repeats * r.slice;
	return p < stutter ? p % r.slice : p - (r.repeats - 1) * r.slice;
}
/// THE STUTTER'S SEAMS: 1 everywhere but the edges between repeats, where it fades over `fade` samples.
[[nodiscard]] inline double ratchetFade(const GrainRatchet& r, int p, int fade) noexcept {
	if (r.repeats <= 1 || fade <= 0 || p >= r.repeats * r.slice) {
		return 1.0;
	}
	const int k = p % r.slice;
	const int which = p / r.slice;
	double g = 1.0;
	if (which > 0) {
		g = std::min(g, static_cast<double>(k) / fade);
	}
	if (which < r.repeats - 1) {
		g = std::min(g, static_cast<double>(r.slice - 1 - k) / fade);
	}
	return std::clamp(g, 0.0, 1.0);
}

//--------------------------------------------------------------------------------------------------//
// VARIATION BY GRAIN — Size Var and Twin Var.                                                       //
//--------------------------------------------------------------------------------------------------//
// Each grain draws an offset IN OCTAVES from a Laplace distribution — the quantile of its own point in a low-discrepancy
// sequence over its bird's grain count — so on the frequency or the length it is a LOG-Laplace spread: most grains
// near the setting, a few far from it, as many above as below. The knob is the spread's scale (`kGrainVarOctaves`,
// `kTwinVarOctaves` at full; the median grain strays ln 2 of it), the tails held at kVarTail scales. AT 0 EVERY OFFSET
// IS EXACTLY 0 and nothing is drawn into the render: the device as it was, to the bit.
inline constexpr double kGrainVarOctaves = 1.0; ///< at full Size Var, the scale: a typical grain ×/÷2, the furthest ×/÷8
inline constexpr double kTwinVarOctaves = 0.5;  ///< at full Twin Var: a typical grain's twin ±½ octave, the furthest ±1.5
inline constexpr double kVarTail = 3.0;
inline constexpr double kRoot3Less1 = 0.7320508075688772; // √3 - 1
inline constexpr double kRoot7Less2 = 0.6457513110645907; // √7 - 2
/// THE LAPLACE QUANTILE at u in 0..1, in scales: sign(u - ½)·-ln(1 - 2|u - ½|), held at ±kVarTail.
[[nodiscard]] inline double laplaceQuantile(double u) noexcept {
	const double d = std::clamp(u, 0.0, 1.0) - 0.5;
	const double tail = 1.0 - 2.0 * std::fabs(d);
	const double q = tail > 0.0 ? -std::log(tail) : kVarTail;
	return std::copysign(std::min(q, kVarTail), d);
}
/// BIRD k's n-th GRAIN'S LENGTH OFFSET, in octaves, at a Size Var.
[[nodiscard]] inline double grainSizeOffset(int bird, uint32_t grain, float var) noexcept {
	const double v = static_cast<double>(std::clamp(var, 0.0f, 1.0f));
	return v > 0.0 ? v * kGrainVarOctaves * laplaceQuantile(grainDraw(bird, grain, kRoot7Less2)) : 0.0;
}
/// BIRD k's n-th GRAIN'S TWIN OFFSET, in octaves, at a Twin Var.
[[nodiscard]] inline double grainTwinOffset(int bird, uint32_t grain, float var) noexcept {
	const double v = static_cast<double>(std::clamp(var, 0.0f, 1.0f));
	return v > 0.0 ? v * kTwinVarOctaves * laplaceQuantile(grainDraw(bird, grain, kRoot3Less1)) : 0.0;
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

/// A BIRD'S PAN: a balance law on its reach (`panReach`) times Wingspan, unity at the centre on both sides, hard left
/// silences the right.
struct PanGains {
	float left = 1.0f;
	float right = 1.0f;
};
/// HOW FAR ACROSS A BIRD IS HEARD: its across through tanh(kPanReach·x)/tanh(kPanReach) — 0 at 0 and ±1 at ±1, but a
/// bird a third of the way out is heard three quarters of the way. A scattered flock sits at |x| ≈ 0.3 RMS, and heard
/// straight it was narrow: measured at full Wingspan, a hit-scattered cloud's side sat 11.6 dB under its mid; through
/// this, 4.7 dB. The picture draws birds through the same curve, so where a bird is drawn is where it is heard.
inline constexpr float kPanReach = 3.0f;
[[nodiscard]] inline float panReach(float x) noexcept {
	return std::tanh(kPanReach * std::clamp(x, -1.0f, 1.0f)) / std::tanh(kPanReach);
}
[[nodiscard]] inline PanGains panGains(float x, float wingspan) noexcept {
	const float p = std::clamp(panReach(x) * std::clamp(wingspan, 0.0f, 1.0f), -1.0f, 1.0f);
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

/// THE ZONED BOXES' KEYS (they never left this branch, but a build of it was installed and played): each became a
/// kind and a value of its own per kind, so the number no longer means what it did.
inline constexpr device::RetiredKey kRetiredKeys[] = {
	{ "murm_arp", "2026-12-22", "split into a family (murm_arp_kind) and a value of each family's own" },
	{ "murm_rate", "2026-12-22", "a time (log2 s) became a rate (log2 Hz, murm_rate_hz) so clockwise is faster" },
	{ "murm_motion", "2026-12-22", "split into a kind (murm_motion_kind) and an unbounded coordinate of each kind's own" },
};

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
	.retiredKeys = kRetiredKeys,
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
	{.key = "murm_grain_var", .name = "Murmuration Size Var",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How far each grain's length strays from Grain Size — most near it, a few far shorter or longer. 0 is every "
	            "grain the same length", .gateControl = kModeControl, .gateMask = kGrainsOnly, .shortName = "Size Var"},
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
	{.key = "murm_harmonics", .name = "Murmuration Harmonics",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Heat each grain into harmonics — every grain driven differently, some brighter, some buzzier, some "
	            "hollow. 0 is clean",
	 .gateControl = kModeControl, .gateMask = kGrainsOnly, .shortName = "Harmonics"},
	{.key = "murm_swoop", .name = "Murmuration Swoop",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Bend each grain's pitch over its life — some dive, some climb, some barely move, like a flock of bird calls. "
	            "0 is straight", .gateControl = kModeControl, .gateMask = kGrainsOnly, .shortName = "Swoop"},
	{.key = "murm_ratchet", .name = "Murmuration Ratchet",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How many grains stutter: a ratcheting grain repeats its first slice two to four times before it plays on. "
	            "0 is none", .gateControl = kModeControl, .gateMask = kGrainsOnly, .shortName = "Ratchet"},
	{.key = "murm_cohesion", .name = "Murmuration Cohesion",
	 .min = 0.0, .max = 1.0, .def = 0.6, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How tightly the birds keep together — low is a wide, wandering cloud, full gathers them at the centre"},
	// REACTION WAS NAMED FEAR UNTIL 2026-12-22 (hence the key): the key keeps its meaning, so it keeps its name.
	{.key = "murm_fear", .name = "Murmuration Reaction",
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
	{.key = "murm_arp_kind", .name = "Murmuration Arp",
	 .min = 0.0, .max = static_cast<double>(kArpKinds - 1), .def = 0.0, .stepped = true,
	 .unit = fx::ParamUnit::Choice, .names = kArpKindNames,
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "What each pass round Linger's loop does to the pitch: a Shimmer interval, or a little arpeggio. Each "
	            "keeps its own value",
	 .shortName = "Arp", .modeCell = true},
	{.key = "murm_arp_shimmer", .name = "Murmuration Shimmer",
	 .min = -1.0, .max = 1.0, .def = 0.0, .stepped = false,
	 .unit = fx::ParamUnit::Number, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Shimmer's interval: every pass round the loop shifted by it — 1 is an octave up, -1 an octave down, 0 none",
	 .gateControl = kArpKindControl, .gateMask = 1u << static_cast<unsigned>(ArpKind::Shimmer), .shortName = "Shimmer"},
	{.key = "murm_arp_octaves", .name = "Murmuration Octaves",
	 .min = -1.0, .max = 1.0, .def = static_cast<double>(kArpValueDefault), .stepped = false,
	 .unit = fx::ParamUnit::Number, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "The octaves arp: its size is how many notes it plays (2 to 6), its sign the way it goes — climbing "
	            "above 0, falling below",
	 .gateControl = kArpKindControl, .gateMask = 1u << static_cast<unsigned>(ArpKind::Octaves), .shortName = "Octaves"},
	{.key = "murm_arp_fifths", .name = "Murmuration Fifths",
	 .min = -1.0, .max = 1.0, .def = static_cast<double>(kArpValueDefault), .stepped = false,
	 .unit = fx::ParamUnit::Number, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "The fifths arp: its size is how many notes it plays (2 to 6), its sign the way it goes — climbing "
	            "above 0, falling below",
	 .gateControl = kArpKindControl, .gateMask = 1u << static_cast<unsigned>(ArpKind::Fifths), .shortName = "Fifths"},
	{.key = "murm_arp_major", .name = "Murmuration Major",
	 .min = -1.0, .max = 1.0, .def = static_cast<double>(kArpValueDefault), .stepped = false,
	 .unit = fx::ParamUnit::Number, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "The major arp: its size is how many notes it plays (2 to 6), its sign the way it goes — climbing "
	            "above 0, falling below",
	 .gateControl = kArpKindControl, .gateMask = 1u << static_cast<unsigned>(ArpKind::Major), .shortName = "Major"},
	{.key = "murm_arp_minor", .name = "Murmuration Minor",
	 .min = -1.0, .max = 1.0, .def = static_cast<double>(kArpValueDefault), .stepped = false,
	 .unit = fx::ParamUnit::Number, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "The minor arp: its size is how many notes it plays (2 to 6), its sign the way it goes — climbing "
	            "above 0, falling below",
	 .gateControl = kArpKindControl, .gateMask = 1u << static_cast<unsigned>(ArpKind::Minor), .shortName = "Minor"},
	{.key = "murm_sync", .name = "Murmuration Sync",
	 .min = 0.0, .max = static_cast<double>(static_cast<int>(Sync::kCount) - 1), .def = 0.0, .stepped = true,
	 .unit = fx::ParamUnit::Choice, .names = kSyncNames,
	 .modulatable = false, .offsetsMayLeaveRange = false,
	 .tooltip = "The loop's step: Free, set by Rate, or a division of the song's beat so the arp lands on the grid"},
	{.key = "murm_rate_hz", .name = "Murmuration Rate",
	 .min = kRateLog2Min, .max = kRateLog2Max, .def = kRateLog2Default, .stepped = false,
	 .unit = fx::ParamUnit::LogHertz, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How many passes round the loop a second, in Free — the arp's step: faster clockwise",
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
	{.key = "murm_motion_kind", .name = "Murmuration Motion",
	 .min = 0.0, .max = static_cast<double>(kMotionKinds - 1), .def = 0.0, .stepped = true,
	 .unit = fx::ParamUnit::Choice, .names = kMotionKindNames,
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Each bird's own movement, so no two sound alike: Tremolo, Vibrato, Swirl, Flutter or Glint. Each keeps "
	            "its own value",
	 .shortName = "Motion", .modeCell = true},
	{.key = "murm_motion_tremolo", .name = "Murmuration Tremolo",
	 .min = -kMotionCoordMax, .max = kMotionCoordMax, .def = 0.0, .stepped = false,
	 .unit = fx::ParamUnit::Number, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Tremolo: each bird's level pulses. 0 is still; turning it walks through flocks that move differently — how much, how far "
	            "out of step, how unlike each other — and never comes back to one",
	 // A ROUTE'S SPAN IS ONE UNIT, as Shaper Colour's (the range is a drag window, not a domain).
	 .zones = 0, .modSpan = 1.0, .gateControl = kMotionKindControl,
	 .gateMask = 1u << static_cast<unsigned>(MotionKind::Tremolo), .shortName = "Tremolo"},
	{.key = "murm_motion_vibrato", .name = "Murmuration Vibrato",
	 .min = -kMotionCoordMax, .max = kMotionCoordMax, .def = 0.0, .stepped = false,
	 .unit = fx::ParamUnit::Number, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Vibrato: each bird's pitch wavers. 0 is still; turning it walks through flocks that move differently — how much, how far "
	            "out of step, how unlike each other — and never comes back to one",
	 // A ROUTE'S SPAN IS ONE UNIT, as Shaper Colour's (the range is a drag window, not a domain).
	 .zones = 0, .modSpan = 1.0, .gateControl = kMotionKindControl,
	 .gateMask = 1u << static_cast<unsigned>(MotionKind::Vibrato), .shortName = "Vibrato"},
	{.key = "murm_motion_swirl", .name = "Murmuration Swirl",
	 .min = -kMotionCoordMax, .max = kMotionCoordMax, .def = 0.0, .stepped = false,
	 .unit = fx::ParamUnit::Number, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Swirl: each bird drifts across the field. 0 is still; turning it walks through flocks that move differently — how much, how far "
	            "out of step, how unlike each other — and never comes back to one",
	 // A ROUTE'S SPAN IS ONE UNIT, as Shaper Colour's (the range is a drag window, not a domain).
	 .zones = 0, .modSpan = 1.0, .gateControl = kMotionKindControl,
	 .gateMask = 1u << static_cast<unsigned>(MotionKind::Swirl), .shortName = "Swirl"},
	{.key = "murm_motion_flutter", .name = "Murmuration Flutter",
	 .min = -kMotionCoordMax, .max = kMotionCoordMax, .def = 0.0, .stepped = false,
	 .unit = fx::ParamUnit::Number, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Flutter: each bird is chopped by its own soft gate. 0 is still; turning it walks through flocks that move differently — how much, how far "
	            "out of step, how unlike each other — and never comes back to one",
	 // A ROUTE'S SPAN IS ONE UNIT, as Shaper Colour's (the range is a drag window, not a domain).
	 .zones = 0, .modSpan = 1.0, .gateControl = kMotionKindControl,
	 .gateMask = 1u << static_cast<unsigned>(MotionKind::Flutter), .shortName = "Flutter"},
	{.key = "murm_motion_glint", .name = "Murmuration Glint",
	 .min = -kMotionCoordMax, .max = kMotionCoordMax, .def = 0.0, .stepped = false,
	 .unit = fx::ParamUnit::Number, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Glint: each bird brightens and darkens. 0 is still; turning it walks through flocks that move differently — how much, how far "
	            "out of step, how unlike each other — and never comes back to one",
	 // A ROUTE'S SPAN IS ONE UNIT, as Shaper Colour's (the range is a drag window, not a domain).
	 .zones = 0, .modSpan = 1.0, .gateControl = kMotionKindControl,
	 .gateMask = 1u << static_cast<unsigned>(MotionKind::Glint), .shortName = "Glint"},
	{.key = "murm_motion_rate", .name = "Murmuration Motion Rate",
	 .min = kMotionRateLog2Min, .max = kMotionRateLog2Max, .def = kMotionRateLog2Default, .stepped = false,
	 .unit = fx::ParamUnit::LogHertz, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How fast the birds move — each one a little faster or slower than this, so they drift apart"},
	{.key = "murm_motion_depth", .name = "Murmuration Motion Depth",
	 .min = 0.0, .max = 1.0, .def = 1.0, .stepped = false,
	 .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How much the birds move: the Motion's value picks the flock, this how much of it you hear", .shortName = "Depth"},
	{.key = "murm_twin", .name = "Murmuration Twin",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false,
	 .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Give every bird a twin a moment behind it, singing back into itself: each bird rings at a note of its "
	            "own. 0 is no twin", .shortName = "Twin"},
	{.key = "murm_twin_pitch", .name = "Murmuration Twin Pitch",
	 .min = kTwinHzLog2Min, .max = kTwinHzLog2Max, .def = kTwinHzLog2Default, .stepped = false,
	 .unit = fx::ParamUnit::LogHertz, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "The note the twins ring at — each bird's a little off it, as far as Spread lets it. With Key on, the played "
	            "note sets it instead", .shortName = "Pitch",
	 .gateControl = static_cast<int16_t>(Param::TwinKey), .gateMask = 1u << 0},
	{.key = "murm_twin_key", .name = "Murmuration Twin Key",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = true, .unit = fx::ParamUnit::Choice, .names = kOffOnNames,
	 .modulatable = false, .offsetsMayLeaveRange = false,
	 .tooltip = "Tune the twins to the note you play: the last note held sets them, Semis from it, and they keep it after "
	            "you let go", .shortName = "Key"},
	{.key = "murm_twin_semis", .name = "Murmuration Twin Semitones",
	 .min = kTwinSemisMin, .max = kTwinSemisMax, .def = 0.0, .stepped = false,
	 .unit = fx::ParamUnit::Number, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "With Key on, how far from the played note the twins ring: 0 is the note itself, 12 an octave above, -12 below",
	 .gateControl = static_cast<int16_t>(Param::TwinKey), .gateMask = 1u << 1, .shortName = "Semis", .suffix = "st"},
	{.key = "murm_twin_spread", .name = "Murmuration Twin Spread",
	 .min = 0.0, .max = 1.0, .def = 0.5, .stepped = false,
	 .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How far apart the birds' twins are tuned: 0 all on one note, full up to an octave either side", .shortName = "Spread"},
	{.key = "murm_twin_var", .name = "Murmuration Twin Var",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How far each grain retunes its bird's twin — most near the bird's note, a few far above or below. 0 keeps "
	            "each bird's twin on its note", .gateControl = kModeControl, .gateMask = kGrainsOnly, .shortName = "Var"},
	{.key = "murm_roost", .name = "Murmuration Roost",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = true, .unit = fx::ParamUnit::Choice, .names = kOffOnNames,
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Freeze what the flock is playing: the birds keep flying over a held texture"},
	mod::trigParamDesc("murm_trig", "Murmuration Trig",
	                   mod::trigTooltip<"Startles the flock when it rises, as a hit does — from a route, or a press on the pad.">()),
	{.key = "murm_notes", .name = "Murmuration Notes",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = true, .unit = fx::ParamUnit::Choice, .names = kOffOnNames,
	 .modulatable = false, .offsetsMayLeaveRange = false,
	 .tooltip = "Startle the flock on every note played into this lane, on the note's own sample — a pattern's steps scatter "
	            "it", .shortName = "Notes"},
	{.key = "murm_hp_wet", .name = "Murmuration HP Wet",
	 .min = fx::kWetHighpassLog2Min, .max = fx::kWetHighpassLog2Max, .def = fx::kWetHighpassLog2Min, .stepped = false,
	 .unit = fx::ParamUnit::LogHertz, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Takes the low end out of the flock, before Mix. At the bottom there is no filter", .shortName = "HP Wet"},
	{.key = "murm_sub_thru", .name = "Murmuration Sub Thru",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = true, .unit = fx::ParamUnit::Choice, .names = kOffOnNames,
	 .modulatable = false, .offsetsMayLeaveRange = false,
	 .tooltip = "Gives back from the dry signal what HP Wet took away, so the low end stays whole at any Mix; inactive while HP "
	            "Wet is at its bottom, where there is no filter, and at Mix 0", .shortName = "Sub Thru"},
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
	float grainVar = 0.0f;
	float envelope = 0.5f;
	int steps = static_cast<int>(Steps::Free);
	float reverse = 0.0f;
	float harmonics = 0.0f;
	float swoop = 0.0f;
	float ratchet = 0.0f;
	float cohesion = 0.6f;
	float reaction = 0.5f;
	float regroup = static_cast<float>(kRegroupLog2Default);
	float altitude = 0.25f;
	float wingspan = 0.7f;
	float depth = 0.3f;
	float distance = 0.4f;
	float linger = 0.35f;
	int arpKind = static_cast<int>(ArpKind::Shimmer);
	std::array<float, kArpKinds> arpValue { 0.0f, kArpValueDefault, kArpValueDefault, kArpValueDefault, kArpValueDefault };
	int sync = static_cast<int>(Sync::Free);
	float rate = static_cast<float>(kRateLog2Default);
	float regen = 0.0f;
	float tone = 0.5f;
	bool startle = false;
	int motionKind = static_cast<int>(MotionKind::Tremolo);
	std::array<float, kMotionKinds> motionValue {};
	float motionRate = static_cast<float>(kMotionRateLog2Default);
	float motionDepth = 1.0f;
	float twin = 0.0f;
	float twinPitch = static_cast<float>(kTwinHzLog2Default);
	bool twinKey = false;
	float twinSemis = 0.0f;
	float twinSpread = 0.5f;
	float twinVar = 0.0f;
	bool roost = false;
	float trig = 0.0f;
	bool notes = false;
	float hpWet = static_cast<float>(fx::kWetHighpassLog2Min);
	bool subThru = false;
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
enum class Reading : size_t { Birds, HitSeq, TrigSeq, Positions, Levels = Positions + 3 * kMaxBirds, kCount = Levels + kMaxBirds };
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
extern const device::NoteOps kNoteOps;

inline constexpr device::Descriptor kDescriptor {
	.traits = kTraits,
	.params = kParamDescs,
	.outputs = {},
	.audio = &kAudioOps,
	// A LISTENER ON THE NOTE ROAD, for Notes: a played note startles the flock (`fx/note_onsets.h`).
	.notes = &kNoteOps,
	.text = &kTextOps,
	.category = device::Category::TimeSpace,
};

} // namespace feathers::fx::murmuration
