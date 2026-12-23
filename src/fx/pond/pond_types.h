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

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>

//--------------------------------------------------------------------------------------------------//
// POND — the input is a stone dropped into a pond; two floats ride the ripples.                      //
//--------------------------------------------------------------------------------------------------//
//
// WHAT IT IS: a modal model of a vibrating surface. Every way the pond can slosh (a MODE) is a resonator at its own
// pitch; the input excites each mode by how much that mode moves where the stone lands, and each float (left, right)
// hears each mode by how much it moves under the float. `CONCEPT.md` has the control concept.
//
// WHY MODAL AND NOT A MESH: a finite-difference mesh fine enough to sound good costs thousands of cells a sample. The
// modes of a rectangle and a disc are known in closed form, so the engine runs kModes complex one-pole resonators
// (a rotating phasor each, stable under any modulation of its pitch) shared by both channels. The stone sets each
// mode's input weight, the floats its two output weights.
//
// THE SHORE: a Square pond (stretched by Length, from a square to a 4:1 canal, at constant area) has modes
// sin(m pi u) sin(n pi v) on a fixed 12 x 12 grid of (m, n) — fixed, so stretching changes pitches and never which
// modes run, and nothing switches in or out. A Round pond has the disc's Bessel modes J_m(j_mn r) cos/sin(m theta),
// the lowest kModes of them (`discModes`). Every mode shape is scaled to unit RMS over the pond.
//
// SURFACE IS THE DISPERSION LAW: a mode of wavenumber k rings at f = f0 (k / k_lowest)^p, so the lowest mode is
// always at Size (f0). p = 1 is a membrane (Skin: every ripple at one speed, a drum head), p = 1.5 capillary water
// (Water: small ripples outrun big ones, so a hit chirps), p = 2 a thin plate (Ice: bright and bell-like).
//
// DECAY AND MURK: the lowest mode's T60 is Decay; mode m decays faster by (k_m / k_lowest)^(2 Murk) — Murk 1 is
// viscosity's k^2, Murk 0 every mode alike.
//
// THE LEVEL IS NORMALISED (`modeEnergy`, `modeCrossEnergy`): each mode's input is scaled by 1/sqrt of its own
// white-noise energy, so every mode, short or long, gives back the energy it was fed, and each float's sum is scaled by
// 1/sqrt of the power it would hear: the sum of (stone x float)^2 over the modes, plus each pair of modes near in pitch
// counted by how correlated they are. White noise in is white-noise power out, whatever Size, Shore,
// Length, Surface, Murk or the handles say. Decay changes how that energy is spread in time, not how much there is.
//
// THE NUMBERS THAT DECIDE THE SOUND ARE PURE FUNCTIONS HERE, so a test restates them without the render, and the card
// draws the same modes the engine runs.

namespace feathers::fx::pond {

//--------------------------------------------------------------------------------------------------//
// THE CONTROLS.                                                                                   //
//--------------------------------------------------------------------------------------------------//

enum class Param : int {
	Enabled,
	Size,     ///< log2(Hz): the pond's lowest note, while Key is off
	Key,      ///< Off/On: the lowest note is the played note, Semis from it
	Semis,    ///< semitones from the played note while Key is on
	Shore,    ///< the pond's shape: Square or Round (`Shore`)
	Length,   ///< 0..1: how far a Square pond stretches, from a square to a 4:1 canal (Square only)
	Surface,  ///< 0..1: the dispersion, Skin (0) .. Water (0.5) .. Ice (1)
	Decay,    ///< log2(seconds): the lowest mode's T60
	Murk,     ///< 0..1: how much faster the small ripples die than the big ones
	StoneX,   ///< 0..1: where the stone lands, across
	StoneY,   ///< 0..1: where the stone lands, up
	Throw,    ///< 0..1: how far each hit moves the landing spot
	Splash,   ///< 0..1: each hit also drops a stone of its own, a plop
	Rain,     ///< 0..1: drops at random spots, as many and as hard as the input is loud
	LeftX,    ///< 0..1: the left float, across
	LeftY,    ///< 0..1: the left float, up
	RightX,   ///< 0..1: the right float, across
	RightY,   ///< 0..1: the right float, up
	Bob,      ///< 0..1: how far the floats drift
	BobRate,  ///< log2(Hz): how fast they drift
	Still,    ///< Off/On: the pond stops losing energy and holds what it has
	HpWet,    ///< log2(Hz): the ripples' highpass, after them and inside the mix (`fx/wet_highpass.h`); bottom off
	SubThru,  ///< Off/On: give back from the dry what HP Wet took
	Mix,      ///< dry to pond, 0..1
	Seed,     ///< the throws' and the rain's random stream
	kCount,
};

inline constexpr const char* kOffOnNames[] = { "Off", "On" };

enum class Shore : int { Square, Round, kCount };
inline constexpr const char* kShoreNames[] = { "Square", "Round" };
inline constexpr int16_t kShoreControl = static_cast<int16_t>(Param::Shore);
inline constexpr uint32_t kSquareOnly = 1u << static_cast<unsigned>(Shore::Square);
inline constexpr int16_t kKeyControl = static_cast<int16_t>(Param::Key);
inline constexpr uint32_t kKeyOff = 1u << 0;
inline constexpr uint32_t kKeyOn = 1u << 1;

//--------------------------------------------------------------------------------------------------//
// THE NUMBERS.                                                                                    //
//--------------------------------------------------------------------------------------------------//

inline constexpr double kPi = 3.141592653589793;
inline constexpr double kTwoPi = 6.283185307179586;

/// HOW MANY MODES RUN: a 12 x 12 grid for Square, the lowest 144 for Round. A multiple of the inner loop's eight lanes.
inline constexpr int kGridSide = 12;
inline constexpr int kModes = kGridSide * kGridSide;
inline constexpr int kLanes = 8;
static_assert(kModes % kLanes == 0);

inline constexpr double kSizeLog2Min = 4.906890595608519;  // log2(30)
inline constexpr double kSizeLog2Max = 10.965784284662087; // log2(2000)
inline constexpr double kSizeLog2Default = 6.78135971352466; // log2(110)
inline constexpr double kSemisMin = -24.0;
inline constexpr double kSemisMax = 24.0;
inline constexpr double kNoteBeforeAny = 60.0;
inline constexpr double kLowestHz = 20.0;
inline constexpr double kHighestRootHz = 4000.0;
/// HOW FAST SIZE (AND KEY) GLIDE: a one-pole on log2 f0, so a jump is a slide, not a step in every mode's pitch.
inline constexpr double kSizeGlideSeconds = 0.020;

inline constexpr double kMaxLength = 4.0; ///< Length 1: a 4:1 canal

inline constexpr double kDecayLog2Min = -4.321928094887363; // log2(0.05)
inline constexpr double kDecayLog2Max = 4.321928094887363;  // log2(20)
inline constexpr double kDecayLog2Default = 0.584962500721156; // log2(1.5)
/// THE SHORTEST T60 ANY MODE GETS, however small and murky: below it a mode is a click, not a ripple.
inline constexpr double kMinModeT60 = 0.004;
inline constexpr double kLn1000 = 6.907755278982137; ///< a T60's decay rate is ln(1000) / T60

/// STILL: the pond's modes stop losing energy — the pole radius rises to kStillRadius (a T60 of minutes) over
/// kStillSeconds, and since a mode's input is scaled by its own energy, almost nothing new gets in.
inline constexpr double kStillRadius = 1.0 - 2.0e-7;
inline constexpr double kStillSeconds = 0.050;

/// MODES NEAR NYQUIST FADE OUT, over [kCeilingFadeFrom, kCeiling] of the rate; above it they are silent and held there.
inline constexpr double kCeiling = 0.45;
inline constexpr double kCeilingFadeFrom = 0.38;

/// THE HANDLES' REACH: a stone or float is kept kEdgeMargin off the shore, where every mode is still.
inline constexpr double kEdgeMargin = 0.03;
/// THE FLOOR UNDER A FLOAT'S NORMALISATION: the sum of (stone x float)^2 a typical pair gives is about one per mode heard; a
/// pair on nodal lines gives less, and the floor keeps the gain from rising into what is left.
inline constexpr double kMinWeightSum = 4.0;

/// THROW: each hit moves the landing spot up to kThrowReach from the stone's handle, at full Throw.
inline constexpr double kThrowReach = 0.45;
/// SPLASH: each hit drops a stone of its own, an impulse at the landing spot of kSplashGain x Splash x the hit's level.
inline constexpr double kSplashGain = 24.0;
/// RAIN: at full Rain and an input at kRainReference, kMaxDropsPerSecond drops; the rate follows the level, held under
/// 4x that; each drop an impulse of kDropGain x Rain x the level, at a random spot.
inline constexpr double kMaxDropsPerSecond = 300.0;
inline constexpr double kRainReference = 0.25;
inline constexpr double kDropGain = 6.0;
inline constexpr double kRainAttackSeconds = 0.005;
inline constexpr double kRainReleaseSeconds = 0.080;

/// BOB: at full Bob each float drifts up to kBobReach from its handle, on two incommensurate sines.
inline constexpr double kBobReach = 0.15;
inline constexpr double kBobRateLog2Min = -3.321928094887362; // log2(0.1)
inline constexpr double kBobRateLog2Max = 2.0;               // log2(4)
inline constexpr double kBobRateLog2Default = -1.0;          // log2(0.5)

/// THE CONTROL GRID: coefficients, weights and the handles move every kTickSamples.
inline constexpr int kTickSamples = 32;

/// A MODE THIS SMALL IS SET TO ZERO, so a tail ends exactly (CLAUDE.md: tailed devices reach exact zero).
inline constexpr float kSnap = 1.0e-9f;

/// THE PREDATOR (Murmuration's onset detector, its own copy): fast against slow on max(|L|, |R|) above 30 Hz.
inline constexpr double kOnsetHighPassHz = 30.0;
inline constexpr double kOnsetFastSeconds = 0.001;
inline constexpr double kOnsetFastFallSeconds = 0.020;
inline constexpr double kOnsetSlowSeconds = 0.100;
inline constexpr double kOnsetSlowFallSeconds = 0.025;
inline constexpr float kOnsetRatio = 2.0f;
inline constexpr float kRearmRatio = 1.25f;
inline constexpr float kOnsetFloor = 3.16e-3f;
inline constexpr double kMinHitSeconds = 0.030;

inline constexpr double kHpNyquistFraction = 0.45;

//--------------------------------------------------------------------------------------------------//
// THE MODES — pure functions, shared by the engine and the card.                                   //
//--------------------------------------------------------------------------------------------------//

/// THE SQUARE POND'S ASPECT (width over height) at Length 0..1: 1 (a square) .. kMaxLength (a canal), geometric.
[[nodiscard]] inline double aspectOf(float length) noexcept {
	return std::pow(kMaxLength, static_cast<double>(std::clamp(length, 0.0f, 1.0f)));
}

/// THE GRID MODE `index`'s (m, n), both 1..kGridSide: m along the pond's width (the long side), n along its height.
[[nodiscard]] constexpr int gridM(int index) noexcept { return 1 + index / kGridSide; }
[[nodiscard]] constexpr int gridN(int index) noexcept { return 1 + index % kGridSide; }

/// A SQUARE POND'S MODE's WAVENUMBER, over the lowest mode's: the pond has area 1, width sqrt(aspect), height
/// 1/sqrt(aspect), so k_mn = pi sqrt(m^2 / aspect + n^2 aspect), and (1, 1) is the lowest.
[[nodiscard]] inline double squareKRatio(int index, double aspect) noexcept {
	const double m = gridM(index);
	const double n = gridN(index);
	return std::sqrt((m * m / aspect + n * n * aspect) / (1.0 / aspect + aspect));
}

/// A SQUARE POND'S MODE SHAPE at (u, v) in 0..1 of its width and height, unit RMS over the pond.
[[nodiscard]] inline double squareShape(int index, double u, double v) noexcept {
	return 2.0 * std::sin(kPi * gridM(index) * u) * std::sin(kPi * gridN(index) * v);
}

/// THE ROUND POND'S MODES, built once (on the first call, from `prepare` or the card — never the audio thread): each
/// the angular order m, the Bessel zero j (its wavenumber on the unit disc), which of cos/sin it is, and its radial
/// profile J_m(j r) sampled on kRadialPoints + 1 points over 0..1, scaled so the whole mode has unit RMS over the disc.
inline constexpr int kRadialPoints = 256;
struct DiscMode {
	int m = 0;
	double j = 1.0;
	bool sine = false;
	std::array<float, kRadialPoints + 1> radial {};
};
struct DiscModes {
	std::array<DiscMode, kModes> modes {};
};
[[nodiscard]] const DiscModes& discModes();

/// J_m(x), for the table above: the trapezoid on Bessel's integral over a full period, exact to double precision for
/// the orders and arguments the disc table needs.
[[nodiscard]] double besselJ(int m, double x) noexcept;

/// THE ROUND POND'S POINT FOR (u, v) in the unit square: the square mapped onto the disc (the elliptical grid map), so
/// every handle position is in the pond and the corners reach its rim.
struct Polar {
	double r = 0.0;
	double theta = 0.0;
};
[[nodiscard]] inline Polar discPoint(double u, double v) noexcept {
	const double x = 2.0 * u - 1.0;
	const double y = 2.0 * v - 1.0;
	const double dx = x * std::sqrt(std::max(0.0, 1.0 - 0.5 * y * y));
	const double dy = y * std::sqrt(std::max(0.0, 1.0 - 0.5 * x * x));
	return { std::min(1.0, std::hypot(dx, dy)), std::atan2(dy, dx) };
}

/// A ROUND POND'S MODE SHAPE at (u, v), unit RMS over the disc.
[[nodiscard]] inline double discShape(const DiscMode& mode, double u, double v) noexcept {
	const Polar p = discPoint(u, v);
	const double at = p.r * kRadialPoints;
	const int i = std::min(kRadialPoints - 1, static_cast<int>(at));
	const double f = at - i;
	const double radial = mode.radial[static_cast<size_t>(i)] * (1.0 - f) + mode.radial[static_cast<size_t>(i + 1)] * f;
	if (mode.m == 0) {
		return radial;
	}
	return radial * (mode.sine ? std::sin(mode.m * p.theta) : std::cos(mode.m * p.theta));
}

/// THE MODE'S WAVENUMBER RATIO TO THE LOWEST, for the shore and length given.
[[nodiscard]] inline double kRatioOf(Shore shore, int index, double aspect) noexcept {
	if (shore == Shore::Round) {
		const DiscModes& d = discModes();
		return d.modes[static_cast<size_t>(index)].j / d.modes[0].j;
	}
	return squareKRatio(index, aspect);
}

/// THE MODE'S SHAPE at (u, v) for the shore given.
[[nodiscard]] inline double shapeOf(Shore shore, int index, double u, double v) noexcept {
	if (shore == Shore::Round) {
		return discShape(discModes().modes[static_cast<size_t>(index)], u, v);
	}
	return squareShape(index, u, v);
}

/// SURFACE'S DISPERSION EXPONENT: Skin 1, Water 1.5, Ice 2.
[[nodiscard]] inline double dispersionOf(float surface) noexcept {
	return 1.0 + static_cast<double>(std::clamp(surface, 0.0f, 1.0f));
}

/// A MODE'S FREQUENCY: f0 (k / k_lowest)^p.
[[nodiscard]] inline double modeHz(double rootHz, double kRatio, double p) noexcept {
	return rootHz * std::pow(kRatio, p);
}

/// A MODE'S T60: Decay over (k / k_lowest)^(2 Murk), never under kMinModeT60.
[[nodiscard]] inline double modeT60(double decaySeconds, double kRatio, float murk) noexcept {
	const double t = decaySeconds / std::pow(kRatio, 2.0 * static_cast<double>(std::clamp(murk, 0.0f, 1.0f)));
	return std::max(kMinModeT60, t);
}

/// THE NYQUIST FADE: 1 under kCeilingFadeFrom of the rate, 0 from kCeiling, a raised cosine between.
[[nodiscard]] inline double ceilingFade(double hz, double sampleRate) noexcept {
	const double x = hz / sampleRate;
	if (x <= kCeilingFadeFrom) {
		return 1.0;
	}
	if (x >= kCeiling) {
		return 0.0;
	}
	const double t = (x - kCeilingFadeFrom) / (kCeiling - kCeilingFadeFrom);
	return 0.5 + 0.5 * std::cos(kPi * t);
}

/// **TWO MODES' WHITE-NOISE CROSS ENERGY**: the sum over n of r1^n sin(w1 n) r2^n sin(w2 n) — the outputs Im(z) of two
/// phasors z <- r e^{iw} z + x, both struck by the same unit impulse into Re(z), multiplied and summed. Closed form, with
/// rho = r1 r2: (1/2) Re(1 / (1 - rho e^{i(w1 - w2)}) - 1 / (1 - rho e^{i(w1 + w2)})). Two modes fed the same input are
/// correlated by this much, and at one pitch (the disc's cos and sin pair, a square's (m, n) and (n, m)) completely:
/// the level's normalisation has to count it (`kNeighbours`).
[[nodiscard]] inline double modeCrossEnergy(double r1, double w1, double r2, double w2) noexcept {
	const double rho = r1 * r2;
	const std::complex<double> a = 1.0 - rho * std::polar(1.0, w1 - w2);
	const std::complex<double> b = 1.0 - rho * std::polar(1.0, w1 + w2);
	return 0.5 * (std::real(1.0 / a) - std::real(1.0 / b));
}

/// **A MODE'S WHITE-NOISE ENERGY**: the cross energy with itself. Its root is what the mode's input is divided by.
[[nodiscard]] inline double modeEnergy(double radius, double omega) noexcept {
	return modeCrossEnergy(radius, omega, radius, omega);
}

/// HOW MANY NEIGHBOURS IN PITCH EACH MODE'S CORRELATION IS COUNTED WITH: modes further apart in pitch than this many
/// others are correlated by less than their decays can tell apart, and the sum is taken over the near ones only.
inline constexpr int kNeighbours = 8;

/// THE STONE OR A FLOAT'S PLACE, kept kEdgeMargin off the shore.
[[nodiscard]] inline double inPond(double x) noexcept {
	return std::clamp(x, kEdgeMargin, 1.0 - kEdgeMargin);
}

/// A FLOAT'S DRIFT under Bob: two sines at rate and rate x phi, each float its own phases, scaled by Bob x kBobReach.
/// `t` is seconds; `which` 0 left, 1 right.
struct Point {
	double u = 0.5;
	double v = 0.5;
};
[[nodiscard]] inline Point bobbed(Point home, float bob, double rateHz, double t, int which) noexcept {
	constexpr double kPhi = 1.618033988749895;
	const double reach = kBobReach * static_cast<double>(std::clamp(bob, 0.0f, 1.0f));
	const double a = which == 0 ? 0.0 : 2.1;
	const double b = which == 0 ? 1.3 : 4.4;
	return { inPond(home.u + reach * std::sin(kTwoPi * rateHz * t + a)),
		     inPond(home.v + reach * std::sin(kTwoPi * rateHz * kPhi * t + b)) };
}

//--------------------------------------------------------------------------------------------------//
// THE DESCRIPTOR.                                                                                  //
//--------------------------------------------------------------------------------------------------//

inline constexpr const char* kTags[] = { "resonator", "texture", "stereo", "fx" };

inline constexpr device::Traits kTraits {
	.tag = "pond",
	.name = "Pond",
	.hasCard = true,
	// The card is what the main usage story reaches for; the window (`pond_expanded.h`) offers every control.
	.hasExpanded = true,
	.perVoiceControl = -1,
	.enableControl = static_cast<int>(Param::Enabled),
	.amountControl = -1,
	.faceControls = 0,
	.tags = kTags,
	.retiredKeys = {},
};

/// EVERY ROW BY FIELD NAME. The keys are new with the device; a key is never reused.
inline constexpr fx::ParamDesc kParamDescs[] = {
	{.key = "pond_enabled", .name = "Pond Enabled",
	 .min = 0.0, .max = 1.0, .def = 1.0, .stepped = true, .unit = fx::ParamUnit::Choice, .names = kOffOnNames,
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Bypass — off removes Pond from the chain"},
	{.key = "pond_size", .name = "Pond Size",
	 .min = kSizeLog2Min, .max = kSizeLog2Max, .def = kSizeLog2Default, .stepped = false,
	 .unit = fx::ParamUnit::LogHertz, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How big the pond is — its lowest note. With Key on, the note you play sets it instead",
	 .gateControl = kKeyControl, .gateMask = kKeyOff},
	{.key = "pond_key", .name = "Pond Key",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = true, .unit = fx::ParamUnit::Choice, .names = kOffOnNames,
	 .modulatable = false, .offsetsMayLeaveRange = false,
	 .tooltip = "Tune the pond to the note you play, Semis from it; it keeps the last note when you let go",
	 .shortName = "Key"},
	{.key = "pond_semis", .name = "Pond Semitones",
	 .min = kSemisMin, .max = kSemisMax, .def = 0.0, .stepped = false,
	 .unit = fx::ParamUnit::Number, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How far the pond's lowest note is from the note you play",
	 .gateControl = kKeyControl, .gateMask = kKeyOn, .shortName = "Semis", .suffix = "st"},
	{.key = "pond_shore", .name = "Pond Shore",
	 .min = 0.0, .max = static_cast<double>(static_cast<int>(Shore::kCount) - 1), .def = 0.0, .stepped = true,
	 .unit = fx::ParamUnit::Choice, .names = kShoreNames,
	 .modulatable = false, // a different set of modes: a step, so not a modulation target
	 .offsetsMayLeaveRange = false,
	 .tooltip = "The pond's shape: Square (stretched by Length) rings in rows of notes, Round in rings of them"},
	{.key = "pond_length", .name = "Pond Length",
	 .min = 0.0, .max = 1.0, .def = 0.25, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Stretch the pond from a square into a long canal — its notes spread apart into a run",
	 .gateControl = kShoreControl, .gateMask = kSquareOnly},
	{.key = "pond_surface", .name = "Pond Surface",
	 .min = 0.0, .max = 1.0, .def = 0.5, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "What the ripples travel in: Skin rings like a drum head, Water chirps and bloops as small ripples outrun "
	            "big ones, Ice shimmers like a metal plate"},
	{.key = "pond_decay", .name = "Pond Decay",
	 .min = kDecayLog2Min, .max = kDecayLog2Max, .def = kDecayLog2Default, .stepped = false,
	 .unit = fx::ParamUnit::LogSeconds, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How long the pond rings"},
	{.key = "pond_murk", .name = "Pond Murk",
	 .min = 0.0, .max = 1.0, .def = 0.5, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How much faster the small ripples die than the big ones — up is a darker tail, 0 rings bright to the end"},
	{.key = "pond_stone_x", .name = "Pond Stone X",
	 .min = 0.0, .max = 1.0, .def = 0.37, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Where the stone lands, across — the middle rings deep and round, near the shore thin and busy",
	 .shortName = "Stone X"},
	{.key = "pond_stone_y", .name = "Pond Stone Y",
	 .min = 0.0, .max = 1.0, .def = 0.41, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Where the stone lands, up", .shortName = "Stone Y"},
	{.key = "pond_throw", .name = "Pond Throw",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How far each hit moves where the stone lands, so every hit rings differently. 0 lands every hit on the "
	            "stone"},
	{.key = "pond_splash", .name = "Pond Splash",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Each hit also drops a stone of its own — a plop that rings the pond even under soft or held sounds. 0 is "
	            "none"},
	{.key = "pond_rain", .name = "Pond Rain",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Rain on the pond: the louder you play, the harder it rains — tiny drops all over, a fizz of ripples. 0 is "
	            "dry weather"},
	{.key = "pond_left_x", .name = "Pond Left X",
	 .min = 0.0, .max = 1.0, .def = 0.22, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Where the left float sits, across", .shortName = "Left X"},
	{.key = "pond_left_y", .name = "Pond Left Y",
	 .min = 0.0, .max = 1.0, .def = 0.70, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Where the left float sits, up", .shortName = "Left Y"},
	{.key = "pond_right_x", .name = "Pond Right X",
	 .min = 0.0, .max = 1.0, .def = 0.78, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Where the right float sits, across", .shortName = "Right X"},
	{.key = "pond_right_y", .name = "Pond Right Y",
	 .min = 0.0, .max = 1.0, .def = 0.64, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Where the right float sits, up", .shortName = "Right Y"},
	{.key = "pond_bob", .name = "Pond Bob",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How far the floats drift on the water — they ride through the ripples, so the tail shimmers. 0 holds them"},
	{.key = "pond_bob_rate", .name = "Pond Bob Rate",
	 .min = kBobRateLog2Min, .max = kBobRateLog2Max, .def = kBobRateLog2Default, .stepped = false,
	 .unit = fx::ParamUnit::LogHertz, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "How fast the floats drift", .shortName = "Rate"},
	{.key = "pond_still", .name = "Pond Still",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = true, .unit = fx::ParamUnit::Choice, .names = kOffOnNames,
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Still the pond: it stops losing energy and holds the ripples it has, and lets almost nothing new in"},
	{.key = "pond_hp_wet", .name = "Pond HP Wet",
	 .min = fx::kWetHighpassLog2Min, .max = fx::kWetHighpassLog2Max, .def = fx::kWetHighpassLog2Min, .stepped = false,
	 .unit = fx::ParamUnit::LogHertz, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Highpass the ripples, after the pond and inside the mix — keeps them out of the low end. At the bottom, "
	            "off", .shortName = "HP Wet"},
	{.key = "pond_sub_thru", .name = "Pond Sub Thru",
	 .min = 0.0, .max = 1.0, .def = 0.0, .stepped = true, .unit = fx::ParamUnit::Choice, .names = kOffOnNames,
	 .modulatable = false, .offsetsMayLeaveRange = false,
	 .tooltip = "Gives back from the dry signal what HP Wet took away, so the low end stays whole at any Mix; inactive while HP "
	            "Wet is at its bottom, where there is no filter, and at Mix 0", .shortName = "Sub Thru"},
	{.key = "pond_mix", .name = "Pond Mix",
	 .min = 0.0, .max = 1.0, .def = 0.35, .stepped = false, .unit = fx::ParamUnit::Percent, .names = {},
	 .modulatable = true, .offsetsMayLeaveRange = false,
	 .tooltip = "Dry to pond"},
	{.key = "pond_seed", .name = "Pond Seed",
	 .min = 0.0, .max = 9999.0, .def = 1.0, .stepped = true, .unit = fx::ParamUnit::Number, .names = {},
	 .modulatable = false, .offsetsMayLeaveRange = false,
	 .tooltip = "Which throws and which rain — the same seed lands the same way every time the patch plays"},
};

static_assert(std::size(kParamDescs) == static_cast<size_t>(Param::kCount));

//--------------------------------------------------------------------------------------------------//
// WHAT A PATCH STORES — the settings only.                                                            //
//--------------------------------------------------------------------------------------------------//

struct Settings {
	bool enabled = true;
	float size = static_cast<float>(kSizeLog2Default);
	bool key = false;
	float semis = 0.0f;
	int shore = static_cast<int>(Shore::Square);
	float length = 0.25f;
	float surface = 0.5f;
	float decay = static_cast<float>(kDecayLog2Default);
	float murk = 0.5f;
	float stoneX = 0.37f;
	float stoneY = 0.41f;
	float throwAmount = 0.0f;
	float splash = 0.0f;
	float rain = 0.0f;
	float leftX = 0.22f;
	float leftY = 0.70f;
	float rightX = 0.78f;
	float rightY = 0.64f;
	float bob = 0.0f;
	float bobRate = static_cast<float>(kBobRateLog2Default);
	bool still = false;
	float hpWet = static_cast<float>(fx::kWetHighpassLog2Min);
	bool subThru = false;
	float mix = 0.35f;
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
// WHAT THE ENGINE PUBLISHES — the surface, for the card's picture.                                   //
//--------------------------------------------------------------------------------------------------//

/// THE READINGS, published once a block: the hits heard (mod 65536), where the stone last landed and where the floats
/// are (bob included), each 0..1, then every mode's amplitude as heard (its phasor's size times the floats' gain).
enum class Reading : size_t { HitSeq, StoneU, StoneV, LeftU, LeftV, RightU, RightV, Modes, kCount = Modes + kModes };
static_assert(static_cast<size_t>(Reading::kCount) <= 224, "the readings store holds 224 values per device");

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

} // namespace feathers::fx::pond
