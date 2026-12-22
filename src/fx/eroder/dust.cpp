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

#include "fx/eroder/dust.h"

#include "fx/ring_lerp.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace feathers::fx::eroder {

namespace {

/// Below this the feedback tap is flushed, so a float comb reaches exact zero instead of circling in the denormals.
constexpr float kFeedbackFloor = 1.0e-9f;

/// ONE CHANNEL OUT OF THE RING BY A FOUR-POINT HERMITE. A head that never rests would, read linearly, lowpass the
/// signal by an amount that follows its fractional position — a hiss of its own on top of the one asked for.
/// `absolutePos` must sit at least two frames behind the newest write.
void readHermite(const sklitter::Ring& ring, double absolutePos, float* left, float* right) noexcept {
	const size_t len = ring.length();
	if (len < 4) {
		*left = 0.0f;
		*right = 0.0f;
		return;
	}
	const double whole = std::floor(absolutePos);
	const auto t = static_cast<float>(absolutePos - whole);
	const size_t i1 = ringIndex(whole, len);
	const size_t i0 = (i1 + len - 1u) % len;
	const size_t i2 = (i1 + 1u) % len;
	const size_t i3 = (i1 + 2u) % len;
	float l[4];
	float r[4];
	ring.readWrapped(i0, &l[0], &r[0]);
	ring.readWrapped(i1, &l[1], &r[1]);
	ring.readWrapped(i2, &l[2], &r[2]);
	ring.readWrapped(i3, &l[3], &r[3]);
	const auto at = [t](const float* y) {
		const float c1 = 0.5f * (y[2] - y[0]);
		const float c2 = y[0] - 2.5f * y[1] + 2.0f * y[2] - 0.5f * y[3];
		const float c3 = 0.5f * (y[3] - y[0]) + 1.5f * (y[1] - y[2]);
		return ((c3 * t + c2) * t + c1) * t + y[1];
	};
	*left = at(l);
	*right = at(r);
}

/// ONE POLE TOWARD A TARGET, LANDING ON IT: a glide toward zero would otherwise spend for ever in the denormals.
float glide(float value, float target, float coefficient) noexcept {
	const float gap = target - value;
	return std::abs(gap) < 1.0e-9f ? target : value + gap * coefficient;
}

/// **HOW MUCH OF A WHITE INPUT'S POWER THE BAND PASSES — EXACTLY, FOR THE FILTER AS IT RUNS.** The band is two
/// identical trapezoidal bandpasses in series; written as one four-state linear system `z' = A z + B x`,
/// `y = C z + D x`, its state covariance under unit white noise solves `P = A P A^T + B B^T`, and the output's
/// variance is `C P C^T + D^2`. That is sixteen linear equations, solved here by elimination. A closed form for the
/// analogue prototype would be right at low frequencies and decibels out near the top of the range, where the
/// trapezoidal warping narrows the band.
double bandPower(double g, double k) noexcept {
	const double a1 = 1.0 / (1.0 + g * (g + k));
	const double a2 = g * a1;
	const double a3 = g * a2;
	// ONE SECTION: the two integrator states, the input, and the bandpass output scaled to unit peak gain.
	const double sa[2][2] = { { 2.0 * a1 - 1.0, -2.0 * a2 }, { 2.0 * a2, 1.0 - 2.0 * a3 } };
	const double sb[2] = { 2.0 * a2, 2.0 * a3 };
	const double sc[2] = { k * a1, -k * a2 };
	const double sd = k * a2;

	double a[4][4] = {};
	double b[4] = {};
	double c[4] = {};
	for (int i = 0; i < 2; ++i) {
		for (int j = 0; j < 2; ++j) {
			a[i][j] = sa[i][j];
			a[i + 2][j + 2] = sa[i][j];
			a[i + 2][j] = sb[i] * sc[j];
		}
		b[i] = sb[i];
		b[i + 2] = sb[i] * sd;
		c[i] = sd * sc[i];
		c[i + 2] = sc[i];
	}
	const double d = sd * sd;

	// (I - A (x) A) vec(P) = vec(B B^T), augmented with its right-hand side.
	double m[16][17] = {};
	for (int i = 0; i < 4; ++i) {
		for (int j = 0; j < 4; ++j) {
			const int row = i * 4 + j;
			for (int p = 0; p < 4; ++p) {
				for (int q = 0; q < 4; ++q) {
					m[row][p * 4 + q] = (row == p * 4 + q ? 1.0 : 0.0) - a[i][p] * a[j][q];
				}
			}
			m[row][16] = b[i] * b[j];
		}
	}
	for (int col = 0; col < 16; ++col) {
		int pivot = col;
		for (int row = col + 1; row < 16; ++row) {
			if (std::abs(m[row][col]) > std::abs(m[pivot][col])) {
				pivot = row;
			}
		}
		if (std::abs(m[pivot][col]) < 1.0e-300) {
			return 1.0;
		}
		if (pivot != col) {
			for (int x = col; x < 17; ++x) {
				std::swap(m[pivot][x], m[col][x]);
			}
		}
		for (int row = col + 1; row < 16; ++row) {
			const double f = m[row][col] / m[col][col];
			for (int x = col; x < 17; ++x) {
				m[row][x] -= f * m[col][x];
			}
		}
	}
	double p[16] = {};
	for (int row = 15; row >= 0; --row) {
		double sum = m[row][16];
		for (int x = row + 1; x < 16; ++x) {
			sum -= m[row][x] * p[x];
		}
		p[row] = sum / m[row][row];
	}
	double power = d * d;
	for (int i = 0; i < 4; ++i) {
		for (int j = 0; j < 4; ++j) {
			power += c[i] * c[j] * p[i * 4 + j];
		}
	}
	return power > 0.0 && std::isfinite(power) ? power : 1.0;
}

} // namespace

namespace {
/// **THE KNEE** (Soft's and Tube's Hard): `tanh(x)` at 0, a hard clip at the same ceiling (`clamp(x, -1, 1)`) at 1, and between them
/// `tanh(x) + hard * (clamp(x, -1, 1) - tanh(x))`: both have a slope of one at zero and a ceiling of one, so the small-signal slope and the ceiling
/// stay where they were and only the corner moves. At 0 it is the tanh itself, to the bit.
float kneeOf(float x, float hard) noexcept {
	const float t = std::tanh(x);
	if (hard <= 0.0f) {
		return t;
	}
	return t + hard * (std::clamp(x, -1.0f, 1.0f) - t);
}
/// THE TRIANGLE FOLDER (Sharp's end, Jag's folder): the sine folder's fold points (peaks of one at the sine's own), a slope of one.
float triangleOf(float x) noexcept {
	constexpr float kHalfPi = static_cast<float>(std::numbers::pi * 0.5);
	return std::asin(std::sin(kHalfPi * x)) / kHalfPi;
}
} // namespace

float shapeDrive(DriveMode mode, float driven, float shape, float gain, const CurveExtras& extras) noexcept {
	constexpr float kHalfPi = static_cast<float>(std::numbers::pi * 0.5);
	const float u = driven;
	// WRECK'S AND JAG'S BIAS: an offset into the tanh, in the tanh's own units (none at 0, so the input is not touched).
	const float biasIn = extras.bias > 0.0f ? kBiasSpan * extras.bias : 0.0f;
	switch (mode) {
	case DriveMode::Soft: {
		// STARVED: a dead zone round zero, a share of the reference level, then the tanh (or its hard-clip blend) of what is over it.
		const float zone = kSoftStarveSpan * shape * gain * static_cast<float>(kDriveReferencePeak);
		const float magnitude = std::abs(u);
		return kneeOf(std::copysign(magnitude > zone ? magnitude - zone : 0.0f, u), extras.hard);
	}
	case DriveMode::Tube: {
		// TWO HALVES, a knee each, the negative one steeper by `r` and brought back to a slope of one.
		if (u >= 0.0f) {
			return kneeOf(u, extras.hard);
		}
		const float ratio = kTubeRatioMin * std::pow(kTubeRatioMax / kTubeRatioMin, shape);
		return kneeOf(ratio * u, extras.hard) / ratio;
	}
	case DriveMode::Fold: {
		// A SINE READ FROM A BIAS, brought back through zero; Sharp blends it to the triangle folder read the same way.
		const float bias = kFoldBiasSpan * shape;
		const float sine = std::sin(kHalfPi * (u + bias)) - std::sin(kHalfPi * bias);
		if (extras.sharp <= 0.0f) {
			return sine;
		}
		const float tri = triangleOf(u + bias) - triangleOf(bias);
		return sine + extras.sharp * (tri - sine);
	}
	case DriveMode::Wreck: {
		const float fold = 1.0f + kWreckFoldSpan * shape;
		if (biasIn <= 0.0f) {
			return std::sin(kHalfPi * std::tanh(u) * fold);
		}
		// BIASED, BROUGHT BACK THROUGH ZERO (as Fold's is): a signal that is not there makes no offset, so a tail ends; what a signal's own asymmetry makes
		// is left to the DC block.
		return std::sin(kHalfPi * std::tanh(u + biasIn) * fold) - std::sin(kHalfPi * std::tanh(biasIn) * fold);
	}
	case DriveMode::Jag: {
		// A TRIANGLE OF PERIOD FOUR through the origin at a slope of one, after the tanh.
		const float fold = 1.0f + kWreckFoldSpan * shape;
		if (biasIn <= 0.0f) {
			const float x = std::tanh(u) * fold;
			return std::asin(std::sin(kHalfPi * x)) / kHalfPi;
		}
		return triangleOf(std::tanh(u + biasIn) * fold) - triangleOf(std::tanh(biasIn) * fold);
	}
	case DriveMode::Chonk:
		// THE PLAIN TANH: the stage's right channel does its own turning-over (`drive_stage.h`).
		return std::tanh(u);
	case DriveMode::Lean: {
		// TUBE'S OLD FORM FROM NO BIAS UP: at the bottom of Shape it is a tanh.
		const float rest = std::tanh(kLeanBiasSpan * shape);
		return (std::tanh(u + kLeanBiasSpan * shape) - rest) / (1.0f - rest * rest);
	}
	case DriveMode::PaunchS:
	case DriveMode::PaunchH:
	case DriveMode::PaunchOS:
	case DriveMode::PaunchOH:
	case DriveMode::Crush:
	case DriveMode::Decimate:
	case DriveMode::Slew:
	case DriveMode::Lopside:
	case DriveMode::kCount:
		break;
	}
	return u;
}

float shapeDriveRight(DriveMode mode, float driven, float shape, float gain, const CurveExtras& extras) noexcept {
	return mode == DriveMode::Lean ? -shapeDrive(mode, -driven, shape, gain, extras) : shapeDrive(mode, driven, shape, gain, extras);
}

double driveMakeUp(DriveMode mode, double gain, float shape, const CurveExtras& extras) noexcept {
	if (driveIsNotCurve(mode)) {
		return 1.0;
	}
	// THE REFERENCE SINE THROUGH THE CURVE, a whole cycle; its mean is taken out, as the DC blocker takes it.
	double sum = 0.0;
	double squares = 0.0;
	for (int i = 0; i < kDriveReferencePoints; ++i) {
		const double theta = 2.0 * std::numbers::pi * (static_cast<double>(i) + 0.5) / kDriveReferencePoints;
		const auto y = static_cast<double>(shapeDrive(
		    mode, static_cast<float>(gain * kDriveReferencePeak * std::sin(theta)), shape, static_cast<float>(gain), extras));
		sum += y;
		squares += y * y;
	}
	const double mean = sum / kDriveReferencePoints;
	const double power = squares / kDriveReferencePoints - mean * mean;
	const double reference = kDriveReferencePeak * kDriveReferencePeak * 0.5;
	return power > 1.0e-18 && std::isfinite(power) ? std::sqrt(reference / power) : 1.0;
}

double driveSlope(DriveMode mode, float shape, const CurveExtras& extras) noexcept {
	if (mode == DriveMode::Soft) {
		return shape > 0.0f ? 0.0 : 1.0;
	}
	if (mode == DriveMode::Fold) {
		const double half = std::numbers::pi * 0.5;
		const double sine = half * std::cos(half * static_cast<double>(kFoldBiasSpan * shape));
		if (extras.sharp <= 0.0f) {
			return sine;
		}
		// THE TRIANGLE'S SLOPE at the bias point: one, or minus one past the first peak (the bias reaches 0.75 of a quarter period at most).
		const double b = static_cast<double>(kFoldBiasSpan * shape);
		const double tri = std::fmod(b + 1.0, 4.0) < 2.0 ? 1.0 : -1.0;
		return sine + static_cast<double>(extras.sharp) * (tri - sine);
	}
	if (mode == DriveMode::Wreck || mode == DriveMode::Jag) {
		const double fold = 1.0 + static_cast<double>(kWreckFoldSpan * shape);
		// THE BIAS MOVES THE OPERATING POINT of the tanh: its slope there is sech^2, and the folder's is read at the tanh's value.
		const double b = extras.bias > 0.0f ? static_cast<double>(kBiasSpan * extras.bias) : 0.0;
		const double sech2 = b > 0.0 ? 1.0 / (std::cosh(b) * std::cosh(b)) : 1.0;
		const double at = std::tanh(b) * fold;
		if (mode == DriveMode::Wreck) {
			const double half = std::numbers::pi * 0.5;
			return b > 0.0 ? std::abs(std::cos(half * at)) * half * fold * sech2 : half * fold;
		}
		return b > 0.0 ? fold * sech2 : fold;
	}
	return 1.0;
}

double driveSmallSignalGain(DriveMode mode, double gain, float shape, bool rotating, const CurveExtras& extras) noexcept {
	// THE ANGLE'S WORST CHANNEL: `|cos| + |sin|` of the angle (1 at Shape 0), and the square root of two at the most when the LFO turns it.
	const double phi = 2.0 * std::numbers::pi * static_cast<double>(shape);
	const double reach = rotating ? std::numbers::sqrt2 : std::abs(std::cos(phi)) + std::abs(std::sin(phi));
	if (mode == DriveMode::PaunchOH) {
		// A cube has no slope at zero, and the cancelling term shrinks with the tracked level too: the dry alone.
		return 1.0;
	}
	if (mode == DriveMode::PaunchOS) {
		// The law's term is bounded by `1.25 a |m|` (the follower's cap), so the worst channel is `1 + 1.25 a reach`.
		return 1.0 + 1.25 * gain * reach;
	}
	if (mode == DriveMode::PaunchS) {
		// The dry at unity plus the rectified mid's slope of either sign: the worst channel is 1 + a reach.
		return 1.0 + gain * reach;
	}
	if (driveIsNotCurve(mode)) {
		return 1.0;
	}
	return driveSlope(mode, shape, extras) * gain * driveMakeUp(mode, gain, shape, extras);
}

float followGain(float follow, float envelope) noexcept {
	const float f = std::clamp(follow, 0.0f, 1.0f);
	const float reach = std::clamp(envelope / kFollowFullAt, 0.0f, 1.0f);
	return (1.0f - f) + f * reach;
}

DriveSettings deriveDrive(float driveKnob, DriveMode mode, float shape, double sampleRate,
                          const DriveSettings* reuse, float mix, const DriveExtras& extras) noexcept {
	const double rate = sampleRate > 0.0 ? sampleRate : kReferenceRate;
	// At the bottom of Drive the stage is not run at all; just above, the signal is under the curve's knee.
	const double drive = std::clamp(static_cast<double>(driveKnob), 0.0, 1.0);
	DriveSettings d;
	d.driven = drive > 0.0;
	d.mode = mode;
	d.shape = std::clamp(shape, 0.0f, 1.0f);
	// THE PAUNCH LAWS' AMOUNT IS LINEAR, `a` = 0..4; the curve Types' is an exponential gain.
	d.gain = driveIsMidLaw(mode)
	             ? static_cast<float>(kPaunchAmountMax * drive)
	             : static_cast<float>(std::exp2(kDriveLog2Min + (kDriveLog2Max - kDriveLog2Min) * drive));
	// THE THIRD ROW'S CURVE VALUES count only for the Type that reads them, so another Type's value never moves the make-up.
	CurveExtras curve;
	if (mode == DriveMode::Soft || mode == DriveMode::Tube) {
		curve.hard = std::clamp(extras.curve.hard, 0.0f, 1.0f);
	}
	else if (mode == DriveMode::Fold) {
		curve.sharp = std::clamp(extras.curve.sharp, 0.0f, 1.0f);
	}
	else if (mode == DriveMode::Wreck || mode == DriveMode::Jag) {
		curve.bias = std::clamp(extras.curve.bias, 0.0f, 1.0f);
	}
	d.curve = curve;
	const bool same = reuse != nullptr && reuse->mode == d.mode && reuse->shape == d.shape && reuse->gain == d.gain && reuse->curve == d.curve;
	d.norm = same ? reuse->norm : static_cast<float>(driveMakeUp(d.mode, static_cast<double>(d.gain), d.shape, d.curve));
	// KEY: the rate is the note's frequency times the knob's multiple (`keyMultiple`) instead of the fixed frequency. SPREAD: the left runs `ratio` faster
	// and the right `ratio` slower (symmetric in log frequency); at 0 the two are one number, to the bit.
	const bool keyed = extras.key && driveHasKey(mode) && std::isfinite(extras.noteHz) && extras.noteHz > 0.0;
	const double spread = driveHasKey(mode) ? std::clamp(static_cast<double>(extras.spread), 0.0, 1.0) : 0.0;
	const double ratio = spread > 0.0 ? std::exp2(spread * kSpreadCents / 1200.0) : 1.0;
	d.keyed = keyed;
	const double keyHz = keyed ? extras.noteHz * keyMultiple(drive) : 0.0;
	d.crushHoldFrames = keyed ? std::max(1.0, rate / keyHz) : 1.0 + rate * (std::exp2(kCrushOctaves * drive) - 1.0) / kCrushTopHz;
	d.crushHoldFramesRight = d.crushHoldFrames;
	if (ratio != 1.0) {
		d.crushHoldFramesRight = std::max(1.0, d.crushHoldFrames * ratio);
		d.crushHoldFrames = std::max(1.0, d.crushHoldFrames / ratio);
	}
	d.crushStep = static_cast<float>(
	    std::exp2(1.0 - (kCrushBitsFine + (kCrushBitsCoarse - kCrushBitsFine) * static_cast<double>(d.shape))));
	// SLEW AND LOPSIDE: the rate runs down the knob, log, and is held under 0.45 of the sample rate.
	const double slewBase = keyed ? keyHz : kSlewTopHz * std::pow(kSlewBottomHz / kSlewTopHz, drive);
	d.slewHz = static_cast<float>(std::min(slewBase * ratio, kSlewMaxRateFraction * rate));
	d.slewHzRight = ratio != 1.0 ? static_cast<float>(std::min(slewBase / ratio, kSlewMaxRateFraction * rate)) : d.slewHz;
	const bool lopside = mode == DriveMode::Lopside;
	d.slewCurve = mode == DriveMode::Slew ? d.shape : 0.0f;
	d.slewBalance = lopside ? 2.0f * d.shape - 1.0f : 0.0f;
	d.mix = std::clamp(mix, 0.0f, 1.0f);
	return d;
}

namespace {
HighpassSettings highpassAt(bool on, double hz, double rate) noexcept {
	return fx::highpassAt(on, hz, rate, kDustFreqNyquistFraction);
}
} // namespace

HighpassSettings deriveHighpass(float hpWetLog2Hz, double sampleRate) noexcept {
	const double rate = sampleRate > 0.0 ? sampleRate : kReferenceRate;
	return highpassAt(static_cast<double>(hpWetLog2Hz) > kHpWetLog2Min, std::exp2(static_cast<double>(hpWetLog2Hz)), rate);
}

HighpassSettings deriveWetHighpass(const Settings& s, bool tracks, double pitchSemitones, double sampleRate) noexcept {
	if (!tracks) {
		return deriveHighpass(s.hpWet, sampleRate);
	}
	const double rate = sampleRate > 0.0 ? sampleRate : kReferenceRate;
	const bool on = wetHighpassOn(s, true);
	const double noteHz = trackedNoteHz(pitchSemitones);
	const double hz = std::clamp(noteHz * std::exp2(static_cast<double>(s.hpWetSemis) / 12.0), std::exp2(kHpWetLog2Min),
	                             std::exp2(kHpWetLog2Max));
	// OFF CARRIES THE SAME COEFFICIENTS HP WET'S OWN BOTTOM DOES (the filter is skipped; they are never read).
	return highpassAt(on, on ? hz : std::exp2(kHpWetLog2Min), rate);
}

bool wetHighpassOn(const Settings& s, bool tracks) noexcept {
	return tracks ? static_cast<double>(s.hpWetSemis) > kHpWetSemisMin + device::kOffEndSlack
	              : static_cast<double>(s.hpWet) > kHpWetLog2Min;
}

LoopDerived deriveLoops(const Settings& s, double centreHz, double innerFeedbackRaw) noexcept {
	LoopDerived l;
	l.emphOn = std::isfinite(s.emphAmount) && s.emphAmount != 0.0f;
	l.inLoop = s.emphInLoop && l.emphOn;
	l.tapDriven = s.tapDriven;
	l.limitInner = l.tapDriven || l.inLoop;
	// NOTHING IS DIVIDED OUT: the inner loop is Resonance as set, the outer is Loop times `kLoopMaxGain`, whatever the Drive, the
	// slots and an emphasis in the loop make of the level. The loops may total more than one and sit on their limiters, which
	// hold the level; and a silent input ends any tail (`SharedSection::inputFrame`).
	l.innerFeedback = innerFeedbackRaw;
	const double loop = std::clamp(static_cast<double>(s.loop), 0.0, 1.0);
	l.loopGain = loop * kLoopMaxGain;
	const double hz = std::max(centreHz, 1.0e-3);
	l.periodSeconds = 1.0 / hz;
	const double interval = std::clamp(static_cast<double>(s.loopInterval), -kLoopIntervalSemitones, kLoopIntervalSemitones);
	l.outerSeconds = l.periodSeconds * std::exp2(-interval / 12.0);
	return l;
}

HighpassSettings highpassOf(const DustDerived& d) noexcept {
	return { d.hpOn, d.hpHz, static_cast<float>(d.hpA1), static_cast<float>(d.hpA2), static_cast<float>(d.hpA3),
		     static_cast<float>(d.hpK) };
}

DriveSettings driveOf(const DustDerived& d) noexcept {
	DriveSettings out { d.driven, d.driveMode, d.driveShape, static_cast<float>(d.driveGain), static_cast<float>(d.driveNorm),
		                d.crushHoldFrames, static_cast<float>(d.crushStep), d.slewHz, d.slewCurve, d.slewBalance, d.driveMix };
	out.curve = d.driveCurve;
	out.crushHoldFramesRight = d.crushHoldFramesRight;
	out.slewHzRight = d.slewHzRight;
	out.keyed = d.driveKeyed;
	return out;
}

DustDerived deriveDust(const Settings& s, double pitchSemitones, double sampleRate, const DustDerived* reuse) noexcept {
	const double rate = sampleRate > 0.0 ? sampleRate : kReferenceRate;
	DustDerived d;

	// THE BOTTOM OF A LogSeconds RANGE IS "NO TIME AT ALL".
	d.amountSeconds = static_cast<double>(s.amount) <= kDustAmountLog2Min
	                      ? 0.0
	                      : std::min(std::exp2(static_cast<double>(s.amount)), kDustAmountMaxSeconds);

	const double pitchRatio = s.track ? std::exp2((pitchSemitones - kReferenceNote) / 12.0) : 1.0;
	d.freqHz = std::clamp(std::exp2(static_cast<double>(s.freq)) * pitchRatio, kDustFreqFloorHz,
	                      std::min(kDustFreqCeilingHz, kDustFreqNyquistFraction * rate));

	// WIDTH IS THE BAND'S Q, even in octaves of Q: narrow at 0, wide at 1.
	const double width = std::clamp(static_cast<double>(s.width), 0.0, 1.0);
	d.q = kDustQNarrow * std::pow(kDustQWide / kDustQNarrow, width);

	d.g = std::tan(std::numbers::pi * d.freqHz / rate);
	d.k = 1.0 / d.q;
	d.a1 = 1.0 / (1.0 + d.g * (d.g + d.k));
	d.a2 = d.g * d.a1;
	d.a3 = d.g * d.a2;

	// SO THE SHAKE IS AS DEEP AT ANY FREQ, WIDTH AND RATE.
	d.noiseGain = kDustNoiseRms / std::sqrt(kDustWhiteVariance * bandPower(d.g, d.k));

	d.sineStep = 2.0 * std::numbers::pi * d.freqHz / rate;

	d.stereo = std::clamp(s.stereo, 0.0f, 1.0f);
	// THE RIGHT NOISE IS (1 - stereo) OF THE LEFT'S PLUS stereo OF ITS OWN, brought back to the left's power.
	const double own = static_cast<double>(d.stereo);
	d.stereoNorm = static_cast<float>(1.0 / std::sqrt((1.0 - own) * (1.0 - own) + own * own));
	d.sinePhaseOffset = own * std::numbers::pi * 0.5;

	d.source = std::clamp(s.source, 0.0f, 1.0f);
	d.grit = std::clamp(s.grit, 0.0f, 1.0f);

	// THE SHAPER (`deriveDrive`).
	DriveSettings before;
	if (reuse != nullptr) {
		before = driveOf(*reuse);
	}
	const DriveSettings shaper = deriveDrive(s.drive, s.driveMode, driveCoordinate(s.driveMode, s.driveShape, s.driveAngle), rate, reuse != nullptr ? &before : nullptr, 1.0f,
	                                         DriveExtras { { s.driveHard, s.driveSharp, s.driveBias }, s.driveKey, trackedNoteHz(pitchSemitones), s.driveSpread });
	d.driven = shaper.driven;
	d.driveMode = shaper.mode;
	d.driveShape = shaper.shape;
	d.driveGain = static_cast<double>(shaper.gain);
	d.driveNorm = static_cast<double>(shaper.norm);
	d.crushHoldFrames = shaper.crushHoldFrames;
	d.crushStep = static_cast<double>(shaper.crushStep);
	d.slewHz = shaper.slewHz;
	d.slewCurve = shaper.slewCurve;
	d.slewBalance = shaper.slewBalance;
	d.driveMix = shaper.mix;
	d.driveCurve = shaper.curve;
	d.crushHoldFramesRight = shaper.crushHoldFramesRight;
	d.slewHzRight = shaper.slewHzRight;
	d.driveKeyed = shaper.keyed;

	const HighpassSettings hp = deriveWetHighpass(s, s.track, pitchSemitones, rate);
	d.hpOn = hp.on;
	d.hpHz = hp.hz;
	d.hpA1 = static_cast<double>(hp.a1);
	d.hpA2 = static_cast<double>(hp.a2);
	d.hpA3 = static_cast<double>(hp.a3);
	d.hpK = static_cast<double>(hp.k);
	d.subThru = s.subThru;
	d.follow = std::clamp(s.follow, 0.0f, 1.0f);

	// THE SHAKE'S EXTRAS. A hold of one frame is every frame; the right sine's own step only when it is detuned.
	d.stepHoldFrames = static_cast<double>(s.step) <= kStepLog2Min
	                       ? 1.0
	                       : std::max(1.0, std::exp2(std::min(static_cast<double>(s.step), kStepLog2Max)) * rate);
	const double detune = std::clamp(static_cast<double>(s.detune), 0.0, 1.0);
	d.detuned = detune > 0.0;
	d.sineStepRight = std::min(d.sineStep * std::exp2(detune * kDetuneOctaves), std::numbers::pi * 0.9);
	d.modFold = std::clamp(s.modFold, 0.0f, 1.0f);
	d.ring = s.mode == Mode::Rust;
	// ETCH: two slots, each a stage of its own; the mix is the control's, and Follow scales it a frame at a time.
	d.etch = s.mode == Mode::Etch;
	if (d.etch) {
		const DriveSettings beforeA = reuse != nullptr ? reuse->slotA : DriveSettings {};
		const DriveSettings beforeB = reuse != nullptr ? reuse->slotB : DriveSettings {};
		d.slotA = deriveDrive(s.slotA.amount, s.slotA.type, driveCoordinate(s.slotA.type, s.slotA.shape, s.slotA.angle), rate, reuse != nullptr ? &beforeA : nullptr, s.slotA.mix,
		                    DriveExtras { { s.slotA.hard, s.slotA.sharp, s.slotA.bias }, s.slotA.key, trackedNoteHz(pitchSemitones), s.slotA.spread });
		d.slotB = deriveDrive(s.slotB.amount, s.slotB.type, driveCoordinate(s.slotB.type, s.slotB.shape, s.slotB.angle), rate, reuse != nullptr ? &beforeB : nullptr, s.slotB.mix,
		                    DriveExtras { { s.slotB.hard, s.slotB.sharp, s.slotB.bias }, s.slotB.key, trackedNoteHz(pitchSemitones), s.slotB.spread });
		d.slotA.rateHz = rotationRateHz(s.track, pitchSemitones, s.slotA.rate, s.slotA.rateMult, rate);
		d.slotB.rateHz = rotationRateHz(s.track, pitchSemitones, s.slotB.rate, s.slotB.rateMult, rate);
		d.slotA.balance = std::clamp(s.slotA.bal, 0.0f, 1.0f);
		d.slotB.balance = std::clamp(s.slotB.bal, 0.0f, 1.0f);
		d.slotParallel = s.slotParallel;
	}
	d.rustBias = std::clamp(s.rustBias, 0.0f, 1.0f);
	d.rustRectify = std::clamp(s.rustRectify, 0.0f, 1.0f);

	// RUST'S INNER LOOP IS A DELAY OF ITS OWN (`loops.h`), so it has Resonance too.
	d.feedback = std::clamp(static_cast<double>(s.resonance), -1.0, 1.0) * kDustFeedbackCeiling;
	// THE TAP DECIDES, FOR EVERY TYPE: Driven takes the feedback after the shaper, Clean before it. Nothing is divided out of
	// the loop either way (`deriveLoops`).
	d.loops = deriveLoops(s, d.freqHz, d.feedback);
	d.feedback = d.loops.innerFeedback;
	// BOTH LOOPS RUN THROUGH THEIR LIMITER WHENEVER THEIR OWN GAIN IS NOT ZERO (the outer one always does, when it is on): the
	// loops may now sit on it at high settings, and it is what holds them there. (The Comb's inner loop is the bank's own.)
	if (d.feedback != 0.0) {
		d.loops.limitInner = true;
	}
	// A SLOT ADDS GAIN, so Etch's inner loop is limited whenever any stage of it runs.
	if (d.etch && (d.driven || (d.slotA.driven && d.slotA.mix > 0.0f) || (d.slotB.driven && d.slotB.mix > 0.0f))) {
		d.loops.limitInner = true;
	}
	const double mix = std::clamp(static_cast<double>(s.mix), 0.0, 1.0);
	// A COMB'S BROADBAND POWER GAIN IS 1 / (1 - fb^2): taking it back out leaves the peaks louder and the whole no
	// quieter, which is what turning a resonance up should sound like.
	d.wetGain = mix * std::sqrt(1.0 - d.feedback * d.feedback);
	d.dryGain = 1.0 - mix;

	return d;
}

void Dust::prepare(double sampleRate) {
	sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
	// THE ONE ALLOCATION: twice the largest Amount, the margin, and a few frames for the interpolation's neighbours.
	line_.prepare(sampleRate_, 2.0 * kDustAmountMaxSeconds + (kDustMarginFrames + 8.0) / sampleRate_);
	smoothing_ = static_cast<float>(1.0 - std::exp(-1.0 / (kDustSmoothingSeconds * sampleRate_)));
	followSmoothing_ = static_cast<float>(1.0 - std::exp(-1.0 / (kFollowAttackSeconds * sampleRate_)));
	shaper_.prepare(sampleRate_);
	slotA_.prepare(sampleRate_);
	slotB_.prepare(sampleRate_);
	postBias_.prepare(sampleRate_);
	cleanBias_.prepare(sampleRate_);
	shared_.prepare(sampleRate_, true);
	shared_.setThreshold(1.0f);
	reset();
}

void Dust::reset() noexcept {
	line_.reset();
	writeCounter_ = 0;
	untilTick_ = 0;
	placed_ = false;
	amountFrames_ = 0.0f;
	feedback_ = 0.0f;
	wetGain_ = 0.0f;
	dryGain_ = 1.0f;
	inGain_ = inGainTarget_ = 1.0f;
	for (Band& band : bands_) {
		band = Band {};
	}
	sinePhase_ = 0.0;
	held_ = 0.0f;
	prevMid_ = 0.0f;
	feedbackL_ = feedbackR_ = 0.0f;
	rng_ = kRngSeed;
	shaper_.reset();
	slotA_.reset();
	slotB_.reset();
	postBias_.reset();
	cleanBias_.reset();
	postOn_ = cleanOn_ = driveBlocks_ = false;
	highpass_.reset();
	shared_.reset();
	sinePhaseRight_ = 0.0;
	stepPhase_ = 0.0;
	stepL_ = stepR_ = 0.0f;
	followGain_ = 1.0f;
	lastDelayFrames_[0] = lastDelayFrames_[1] = 0.0;
	lastMod_[0] = lastMod_[1] = 0.0f;
	lastNoise_[0] = lastNoise_[1] = 0.0f;
	holds_ = 0;
}

float Dust::nextNoise() noexcept {
	rng_ ^= rng_ << 13;
	rng_ ^= rng_ >> 17;
	rng_ ^= rng_ << 5;
	// THE TOP 24 BITS, signed — exact in a float, and in [-1, 1).
	return static_cast<float>(static_cast<int32_t>(rng_) >> 8) * (1.0f / 8388608.0f);
}

void Dust::process(const Settings& settings, float* left, float* right, int frames) noexcept {
	if (line_.length() < 8) {
		return;
	}
	int done = 0;
	while (done < frames) {
		if (untilTick_ <= 0) {
			tickOffset_ = done;
			tick(settings);
			untilTick_ = kControlFrames;
		}
		const int take = std::min(frames - done, untilTick_);
		renderChunk(left + done, right + done, take);
		untilTick_ -= take;
		done += take;
	}
}

void Dust::tick(const Settings& settings) noexcept {
	derived_ = deriveDust(settings, pitchSemitones_, sampleRate_, &derived_);
	inGainTarget_ = inputGainOf(settings.inputDb);
	// THE ONE DC STAGE (`dust.h`): no stage removes its own offset in a slot; the Drive's does, by the DC amount, and where the Drive does
	// not run a Type that makes one a post blocker does for what a slot made. Latched here, on the grid.
	const float dcAmount = std::clamp(settings.dc, 0.0f, 1.0f);
	DriveSettings drive = driveOf(derived_);
	drive.dcAmount = dcAmount;
	drive.balance = std::clamp(settings.driveBal, 0.0f, 1.0f);
	DriveSettings slotA = derived_.slotA;
	DriveSettings slotB = derived_.slotB;
	slotA.leaveDc = slotB.leaveDc = !blockInStages_; // (the seam makes the slots remove their own, as a stage used alone does)
	const bool slotOffset = derived_.etch && (makesOffset(slotA) || makesOffset(slotB));
	const bool driveOffset = makesOffset(drive);
	const bool postNow = slotOffset && !driveOffset;
	if (!postNow && postOn_) {
		postBias_.reset();
	}
	if (!slotOffset && cleanOn_) {
		cleanBias_.reset();
	}
	postBias_.setAmount(dcAmount, !postOn_);
	postOn_ = postNow;
	cleanOn_ = slotOffset;
	driveBlocks_ = driveOffset;
	drive.rateHz = rotationRateHz(settings.track, pitchSemitones_, settings.driveRate, settings.driveRateMult, sampleRate_);
	shaper_.set(drive);
	if (drive.rateHz > 0.0f && driveRotates(drive.mode)) {
		const double placed = rotationClock_.place(static_cast<double>(drive.rateHz), tickOffset_, sampleRate_);
		if (placed >= 0.0) {
			shaper_.placeRotation(placed);
		}
	}
	slotA_.set(slotA);
	slotB_.set(slotB);
	const auto placeSlot = [this](DriveStage& stage, RotationClock& clock, const DriveSettings& d) {
		if (d.rateHz > 0.0f && driveRotates(d.mode)) {
			const double placed = clock.place(static_cast<double>(d.rateHz), tickOffset_, sampleRate_);
			if (placed >= 0.0) {
				stage.placeRotation(placed);
			}
		}
	};
	placeSlot(slotA_, slotRotationA_, slotA);
	placeSlot(slotB_, slotRotationB_, slotB);
	highpass_.set(highpassOf(derived_));
	// THE SHARED SECTION IS LATCHED HERE, ON THE GRID, and nowhere a host's block length can reach.
	shared_.set(settings, derived_.loops, derived_.freqHz);
	if (!placed_) {
		followGain_ = followGain(derived_.follow, envelope_);
		amountFrames_ = static_cast<float>(derived_.amountSeconds * sampleRate_);
		feedback_ = static_cast<float>(derived_.feedback);
		wetGain_ = static_cast<float>(derived_.wetGain);
		dryGain_ = static_cast<float>(derived_.dryGain);
		inGain_ = inGainTarget_;
		placed_ = true;
	}
}

void Dust::runSlots(float& left, float& right) noexcept {
	const DustDerived& d = derived_;
	// FOLLOW SCALES BOTH SLOTS' MIX, by the gain latched on the grid (exactly one at no Follow, so the mix is the control's).
	slotA_.setMix(d.slotA.mix * followGain_);
	slotB_.setMix(d.slotB.mix * followGain_);
	const bool a = slotA_.active();
	const bool b = slotB_.active();
	if (!d.slotParallel) {
		// SERIES: A, then B on what A made. A slot that is not run leaves the signal as it is.
		if (a) {
			slotA_.process(left, right);
		}
		if (b) {
			slotB_.process(left, right);
		}
		return;
	}
	// PARALLEL: both read the same input and what each changed is added to it. One alone is exactly its own output.
	if (a && b) {
		float aL = left;
		float aR = right;
		float bL = left;
		float bR = right;
		slotA_.process(aL, aR);
		slotB_.process(bL, bR);
		left = left + (aL - left) + (bL - left);
		right = right + (aR - right) + (bR - right);
	}
	else if (a) {
		slotA_.process(left, right);
	}
	else if (b) {
		slotB_.process(left, right);
	}
}

void Dust::renderChunk(float* left, float* right, int frames) noexcept {
	const DustDerived& d = derived_;

	const auto amountTarget = static_cast<float>(d.amountSeconds * sampleRate_);
	const auto feedbackTarget = static_cast<float>(d.feedback);
	const auto wetTarget = static_cast<float>(d.wetGain);
	const auto dryTarget = static_cast<float>(d.dryGain);

	const auto a1 = static_cast<float>(d.a1);
	const auto a2 = static_cast<float>(d.a2);
	const auto a3 = static_cast<float>(d.a3);
	const auto k = static_cast<float>(d.k);
	const auto bandGain = static_cast<float>(d.noiseGain);
	// ONE BANDPASS, trapezoidal, of unit peak gain.
	const auto band = [a1, a2, a3, k](Band& state, float x) {
		const float v3 = x - state.ic2;
		const float v1 = a1 * state.ic1 + a2 * v3;
		const float v2 = state.ic2 + a2 * state.ic1 + a3 * v3;
		state.ic1 = 2.0f * v1 - state.ic1;
		state.ic2 = 2.0f * v2 - state.ic2;
		return v1 * k;
	};
	const float ownNoise = d.stereo * d.stereoNorm;
	const float sharedNoise = (1.0f - d.stereo) * d.stereoNorm;
	const float source = d.source;
	const float grit = d.grit;

	const bool tapDriven = d.loops.tapDriven;
	// RUST AND ETCH HAVE NO LINE: their inner loop is the shared section's own delay.
	const bool ownLoop = d.ring || d.etch;
	const bool emph = shared_.emphOn();
	const bool emphInLoop = shared_.emphInLoop();
	const bool smearOn = shared_.smearOn();
	const bool limitInner = shared_.limitInner();

	const bool stepping = d.stepHoldFrames > 1.0;
	const float foldDrive = 1.0f + kModFoldSpan * d.modFold;
	const float followTarget = followGain(d.follow, envelope_);
	const auto margin = static_cast<float>(kDustMarginFrames);

	for (int i = 0; i < frames; ++i) {
		// A NON-FINITE INPUT SAMPLE IS TREATED AS 0: the feedback would keep one for ever.
		const float inL = std::isfinite(left[i]) ? left[i] : 0.0f;
		const float inR = std::isfinite(right[i]) ? right[i] : 0.0f;
		shared_.inputFrame(inL == 0.0f && inR == 0.0f);
		const float loopScale = shared_.loopScale();

		amountFrames_ = glide(amountFrames_, amountTarget, smoothing_);
		feedback_ = glide(feedback_, feedbackTarget, smoothing_);
		wetGain_ = glide(wetGain_, wetTarget, smoothing_);
		dryGain_ = glide(dryGain_, dryTarget, smoothing_);
		inGain_ = glide(inGain_, inGainTarget_, smoothing_);
		followGain_ = glide(followGain_, followTarget, followSmoothing_);

		// THE SUM: the input (through the emphasis unless that is in the loop), the inner loop's return and the outer's.
		// THE INPUT DRIVE: a gain on what the wet chain hears. The dry, Sub Thru and Follow take the signal before it.
		float aL = inL * inGain_;
		float aR = inR * inGain_;
		if (emph && !emphInLoop) {
			shared_.emphIn(aL, aR);
		}
		// RUST'S INNER LOOP IS A DELAY OF ITS OWN; DUST'S IS ITS LINE, whose tap waited a frame in `feedbackL_`.
		const bool innerRuns = ownLoop && shared_.innerBegin(feedback_ != 0.0f || feedbackTarget != 0.0f);
		float fbL = feedbackL_;
		float fbR = feedbackR_;
		if (innerRuns) {
			shared_.innerRead(fbL, fbR);
		}
		else if (limitInner && !ownLoop) {
			shared_.limitInner(fbL, fbR);
		}
		lastFedBack_ = fbL;
		float vL = aL;
		float vR = aR;
		if (!ownLoop || innerRuns) {
			vL += fbL * (feedback_ * loopScale);
			vR += fbR * (feedback_ * loopScale);
		}
		const bool outer = shared_.outerBegin();
		if (outer) {
			shared_.outerReturn(vL, vR);
		}
		if (emph && emphInLoop) {
			shared_.emphIn(vL, vR);
		}
		if (smearOn) {
			shared_.smear(vL, vR);
		}
		if (!ownLoop) {
			line_.write(std::clamp(vL, -kDustCeiling, kDustCeiling), std::clamp(vR, -kDustCeiling, kDustCeiling));
			++writeCounter_;
		}
		else if (innerRuns || outer) {
			vL = std::clamp(vL, -kDustCeiling, kDustCeiling);
			vR = std::clamp(vR, -kDustCeiling, kDustCeiling);
		}
		const auto newest = static_cast<double>(writeCounter_ - 1u);

		// THE HOLD RE-DRAWS WHEN THE INPUT'S MID CHANGES SIGN, zero counting as positive.
		const float mid = inL + inR;
		if ((mid < 0.0f) != (prevMid_ < 0.0f)) {
			held_ = nextNoise();
			++holds_;
		}
		prevMid_ = mid;

		// TWO DRAWS A FRAME, ALWAYS, so the stream does not depend on any control.
		const float whiteL = nextNoise();
		const float whiteOwn = nextNoise();
		const float whiteR = whiteL * sharedNoise + whiteOwn * ownNoise;

		// THE BAND: TWO BANDPASSES IN SERIES. One alone falls only 6 dB an octave either side, and the head's SPEED
		// is what is heard — a displacement falling at 6 dB an octave is a speed that does not fall at all, so every
		// Freq would hiss alike.
		const float noiseL = band(bands_[1], band(bands_[0], whiteL)) * bandGain;
		const float noiseR = band(bands_[3], band(bands_[2], whiteR)) * bandGain;
		lastNoise_[0] = noiseL;
		lastNoise_[1] = noiseR;

		auto sineL = static_cast<float>(std::sin(sinePhase_));
		// DETUNED, the right side has a phase of its own; else it is the left's, led.
		auto sineR = static_cast<float>(std::sin((d.detuned ? sinePhaseRight_ : sinePhase_) + d.sinePhaseOffset));
		sinePhase_ += d.sineStep;
		if (sinePhase_ >= 2.0 * std::numbers::pi) {
			sinePhase_ -= 2.0 * std::numbers::pi;
		}
		sinePhaseRight_ += d.sineStepRight;
		if (sinePhaseRight_ >= 2.0 * std::numbers::pi) {
			sinePhaseRight_ -= 2.0 * std::numbers::pi;
		}
		// MOD FOLD: the sine pushed past its peaks and turned back, a triangle fold. Not run at none of it.
		if (d.modFold > 0.0f) {
			sineL = triFold(sineL, foldDrive);
			sineR = triFold(sineR, foldDrive);
		}

		// TWO PRODUCTS A BLEND, so each end of Source and of Grit is exactly the thing it names.
		float modL = sineL * (1.0f - source) + noiseL * source;
		float modR = sineR * (1.0f - source) + noiseR * source;
		modL = std::clamp(modL * (1.0f - grit) + held_ * grit, -1.0f, 1.0f);
		modR = std::clamp(modR * (1.0f - grit) + held_ * grit, -1.0f, 1.0f);
		// STEP: the shake held for a time, so it moves in stairs.
		if (stepping) {
			stepPhase_ += 1.0;
			if (stepPhase_ >= d.stepHoldFrames) {
				stepPhase_ -= d.stepHoldFrames;
				stepL_ = modL;
				stepR_ = modR;
			}
			modL = stepL_;
			modR = stepR_;
		}
		lastMod_[0] = modL;
		lastMod_[1] = modR;

		// THE READ HEADS: from the margin to the margin plus twice the Amount, never earlier.
		// FOLLOW SCALES THE SHAKE AND LEAVES THE CENTRE, so the level moving does not itself bend the pitch.
		const float delayL = margin + amountFrames_ * (1.0f + followGain_ * modL);
		const float delayR = margin + amountFrames_ * (1.0f + followGain_ * modR);
		lastDelayFrames_[0] = static_cast<double>(delayL);
		lastDelayFrames_[1] = static_cast<double>(delayR);

		float wetL = 0.0f;
		float wetR = 0.0f;
		if (d.ring) {
			// **RUST: THE SHAKE MULTIPLIES.** The carrier folded to one side by Rectify, then Bias of the signal let
			// through untouched; Follow scales how far the multiplier leaves one.
			const float carrierL = modL + d.rustRectify * (std::abs(modL) - modL);
			const float carrierR = modR + d.rustRectify * (std::abs(modR) - modR);
			const float gainL = d.rustBias + (1.0f - d.rustBias) * carrierL;
			const float gainR = d.rustBias + (1.0f - d.rustBias) * carrierR;
			lastRing_[0] = 1.0f + followGain_ * (gainL - 1.0f);
			lastRing_[1] = 1.0f + followGain_ * (gainR - 1.0f);
			wetL = vL * lastRing_[0];
			wetR = vR * lastRing_[1];
			lastDelayFrames_[0] = lastDelayFrames_[1] = 0.0;
		}
		else if (d.etch) {
			// ETCH: the sum itself, through no delay; its two slots stand where the engine does.
			wetL = vL;
			wetR = vR;
			lastDelayFrames_[0] = lastDelayFrames_[1] = 0.0;
			runSlots(wetL, wetR);
		}
		else {
			float unused = 0.0f;
			readHermite(line_, newest - static_cast<double>(delayL), &wetL, &unused);
			readHermite(line_, newest - static_cast<double>(delayR), &unused, &wetR);
		}

		float tapL = wetL;
		float tapR = wetR;
		lastRead_ = wetL;
		// THE CLEAN TAP (before the Drive, after the slots) TAKES THE SLOTS' BIAS OUT on its way back round the loop; the forward
		// signal into the Drive keeps it.
		if (cleanOn_) {
			cleanBias_.process(tapL, tapR);
		}
		shaper_.process(wetL, wetR);
		// THE DC STAGE: the Drive's own stage has taken its share out; where it makes no offset, the post blocker takes out a slot's. The
		// Driven tap and the outer loop take the FULLY blocked signal, at any amount.
		float driveTapL = wetL;
		float driveTapR = wetR;
		if (postOn_) {
			postBias_.process(wetL, wetR);
			driveTapL = postBias_.fullL();
			driveTapR = postBias_.fullR();
		}
		else if (driveBlocks_) {
			shaper_.fullyBlocked(driveTapL, driveTapR);
		}
		// TAP C IS BEFORE THE DRIVE, TAP D AFTER IT — for every Type.
		if (tapDriven) {
			tapL = driveTapL;
			tapR = driveTapR;
		}

		lastShaped_ = wetL;
		lastTap_ = tapL;
		// THE TAP GOES BACK IN ON THE NEXT FRAME'S SUM, so the loop is one frame longer than the head's delay.
		feedbackL_ = std::abs(tapL) < kFeedbackFloor ? 0.0f : tapL;
		feedbackR_ = std::abs(tapR) < kFeedbackFloor ? 0.0f : tapR;
		if (innerRuns) {
			shared_.innerWrite(feedbackL_, feedbackR_);
		}
		// THE OUTER LOOP IS ALWAYS TAKEN AFTER THE DRIVE.
		if (outer) {
			shared_.outerWrite(driveTapL, driveTapR);
			lastLimiterGain_ = shared_.outerLimiterGainForTest();
		}
		// EMPHASIS OUT: after both taps.
		if (emph) {
			shared_.emphOut(wetL, wetR);
		}

		// HP WET, AFTER THE SHAPER; and when asked, the crossover's split of the dry — its low joins the wet, its whole
		// takes the raw dry's place in the Mix below, so the two are in one phase (`fx/wet_highpass.h`).
		float mixDryL = inL;
		float mixDryR = inR;
		if (highpass_.on()) {
			wetL = highpass_.wet(0, wetL);
			wetR = highpass_.wet(1, wetR);
			if (d.subThru) {
				const fx::WetHighpass::Split spL = highpass_.split(0, inL);
				const fx::WetHighpass::Split spR = highpass_.split(1, inR);
				wetL += spL.low;
				wetR += spR.low;
				// WITH NO WET IN THE MIX there is nothing given back, and the raw dry stays (Sub Thru inert, as greyed).
				if (wetGain_ > 0.0f) {
					mixDryL = spL.whole;
					mixDryR = spR.whole;
				}
			}
		}

		// THE SAFETY CEILING ON THE WET, before Mix (`kWetCeiling`): for a self-oscillating loop, not a tone stage.
		wetL = std::clamp(wetL, -kWetCeiling, kWetCeiling);
		wetR = std::clamp(wetR, -kWetCeiling, kWetCeiling);

		// ETCH AT REST IS A TRUE BYPASS, at any Mix: nothing in the wet path runs, so the wet is the input and the input
		// goes through as it is, rather than as two equal signals cross-faded.
		if (d.etch && !slotA_.active() && !slotB_.active() && !shaper_.active() && !emph && !smearOn &&
		    !highpass_.on() && feedback_ == 0.0f && feedbackTarget == 0.0f && !outer && inGain_ == 1.0f && inGainTarget_ == 1.0f) {
			right[i] = inR;
			left[i] = inL;
			continue;
		}
		// RIGHT THEN LEFT: the mono road runs this over one buffer and the survivor must be the left.
		right[i] = mixDryR * dryGain_ + wetR * wetGain_;
		left[i] = mixDryL * dryGain_ + wetL * wetGain_;
	}
}

} // namespace feathers::fx::eroder
