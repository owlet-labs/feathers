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
#include "dsp/halfband.h"

#include <array>
#include <cstdint>

// THE FM ENGINE'S VOICE: four general slots, Osc A, Osc B, Noise and Sub, with routing between them (design: the FM engine's design doc, section 3).
//
// Osc A and Osc B read Basic Shapes' own band-limited mip ladders; Sub is a sine; Noise is white from a seeded xorshift, one-poled down by Color. B, Noise and Sub
// reach A by FM (a phase offset in cycles, the amount an index), B reaches it by AM and by ring modulation. Everything runs at 4x and is decimated by the voice's own
// Halfband4x, as OscVoice's engines are.
//
// EACH SLOT IS RENDERED INTO ITS OWN BUFFER, a chunk at a time, and the buffers are then combined: the shape any slot engine takes (a slot that is another engine renders
// into a buffer the same way), and measured cheaper than one fused loop. A renders after the sources it takes from, in a fixed order: Sub, Noise, B, A; no slot takes
// from a later one, so there are no cycles and no feedback.
//
// ALIAS CONTROL: A's mip is chosen once a call for the highest frequency FM can drive it to, f_A + 2 pi (index_B f_B + index_N f_N + index_S f_S), the whole index scaled
// down so that this stays under 70 kHz (the single-modulator rule's cap). Switching mips per sample was measured worse (the switches splatter); see the design doc.
//
// A CONTROL CHANGE IS RAMPED over the next kRampHost host samples, whatever the call sizes, so a result is a function of the samples rendered and not of how the host
// chopped them.

namespace feathers::fmx {

inline constexpr int kOversample = 4;
/// The most host samples one render call takes (Halfband4x's own chunk), and a multiple of its group of four.
inline constexpr int kMaxHost = Halfband4x::kMaxBlock;
inline constexpr int kMaxInner = kMaxHost * kOversample;
/// HOW LONG A CONTROL CHANGE TAKES TO ARRIVE, in host samples.
inline constexpr int kRampHost = 32;
/// The highest instantaneous frequency FM may drive A to, Hz: the single-modulator rule's cap.
inline constexpr double kFmTopCapHz = 70000.0;

/// ONE OSCILLATOR SLOT'S CONTROLS (Osc A and Osc B alike).
struct OscControls {
	ShapesMix shapes {};
	float coarseSemitones = 0.0f; ///< whole semitones either side of the note, as a real number
	float fineCents = 0.0f;
	float level = 1.0f;
	float phaseTurns = 0.0f; ///< where the cycle starts at a note-on

	friend bool operator==(const OscControls&, const OscControls&) = default;
};

struct Controls {
	OscControls a {};
	/// B IS OFF until asked for (level 0): as a modulator it still counts, its level being only what it adds to the mix.
	OscControls b { .level = 0.0f };
	/// NOISE: level, and Color, 0..1, which sets the one-pole's corner from 100 Hz to 20 kHz.
	float noiseLevel = 0.0f;
	float noiseColor = 0.9f;
	/// SUB: a sine, `subOctave` octaves from the note (0, -1 or -2), at `subLevel`.
	int subOctave = -1;
	float subLevel = 0.0f;
	/// THE ROUTING INTO A: FM indices in cycles (a phase offset of that many cycles at full modulator level), AM and ring amounts 0..1 from B.
	float fmFromB = 0.0f;
	float fmFromNoise = 0.0f;
	float fmFromSub = 0.0f;
	float amFromB = 0.0f;
	float ringFromB = 0.0f;
	float master = 1.0f;
	/// STEREO FM POLARITY, 0..1: the right ear's modulator polarity is 1 - 2 width (the left's is +1), so at 0 the ears agree and at 1 they are opposed.
	float width = 0.0f;

	friend bool operator==(const Controls&, const Controls&) = default;
};

class Voice {
public:
	void setSampleRate(double hostRate);
	/// Back to silence: phases to their start, the noise to its seed, the decimators cleared, the controls taken as they stand.
	void reset();
	/// A NOTE STARTS at `hz`: phases to each slot's own start (`phaseTurns`), the noise stream to a stream derived from `seed`, the controls taken whole (no ramp).
	void noteOn(double hz, uint32_t seed);
	void setFrequency(double hz) { noteHz_ = hz; }
	/// THE CONTROLS TO REACH, ramped in over the next kRampHost host samples.
	void setControls(const Controls& c);

	/// `n` host samples (a multiple of 4, at most kMaxHost) of the mono signal. THE RIGHT EAR IS NOT RENDERED here.
	void renderMono(float* out, int n);
	/// `n` host samples of both ears. With width 0 the ears are one signal and A is rendered once.
	void renderStereo(float* left, float* right, int n);

	/// TEST ONLY: A's mip as the last render chose it, and the scale applied to the FM indices by the 70 kHz cap (1 = none).
	[[nodiscard]] int mipForTest() const { return lastMip_; }
	[[nodiscard]] float fmScaleForTest() const { return lastFmScale_; }

private:
	struct Live {
		ShapesWeights wA {}, wB {};
		float levelA = 1.0f, levelB = 0.0f, levelN = 0.0f, levelS = 0.0f;
		float fmB = 0.0f, fmN = 0.0f, fmS = 0.0f, am = 0.0f, ring = 0.0f, master = 1.0f, width = 0.0f;
		float ratioA = 1.0f, ratioB = 1.0f; ///< the slots' own pitch against the note
		float subRatio = 0.5f;
		float noiseCoef = 1.0f; ///< the one-pole's coefficient at the inner rate
		float noiseGain = 1.0f;
	};
	[[nodiscard]] Live liveOf(const Controls& c) const;
	void render(float* left, float* right, int n, bool stereo);

	double hostRate_ = 48000.0;
	double innerRate_ = 192000.0;
	double noteHz_ = 440.0;
	Controls target_ {};
	Live from_ {};
	Live to_ {};
	std::array<Live, kMaxHost> live_ {}; // the controls at each host sample of a call while a ramp runs (built only then)
	int rampDone_ = kRampHost; ///< host samples of the ramp already rendered
	/// THE PHASES ARE FIXED POINT (2^64 per cycle): adding is exact and associative, so an idle slot can skip any number of samples in one add and be where it would have been however the calls were cut.
	uint64_t phA_ = 0, phB_ = 0, phS_ = 0;
	/// THE NOISE IS A FUNCTION OF THE SEED AND THE SAMPLE COUNT (not a running generator): an idle noise slot only counts.
	uint64_t noiseSeed_ = 1, noiseCount_ = 0;
	float noiseState_ = 0.0f;
	Halfband4x decL_ {};
	Halfband4x decR_ {};
	int lastMip_ = 0;
	float lastFmScale_ = 1.0f;
	/// The right ear's decimator has not run since the left's last mono call: it adopts the left's history, so a width turned up mid-note is click-free.
	bool rightStale_ = true;
};

} // namespace feathers::fmx
