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

#include "dsp/fm_voice.h"
#include "fx/fmsource/fm_source_types.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <new>

// FM SOURCE'S RENDER PATH — one slot of the FM voice, added to the buffer.
//
// **THE VOICE'S OWN KERNELS, ONE SLOT OF THEM.** The device holds an `fmx::Voice` with its slot A set from the row and the other three Off, so what it adds is what the
// engine's slot adds (the oversampled render and its decimation included), to the bit. The voice renders in groups of four host samples: a call of any other length renders
// up to three samples ahead and keeps them for the next call, so the result is a function of the samples rendered and never of how the host cut its blocks.

namespace feathers::fx::fmsource {

namespace {

struct OpsFmSource {
	Settings state {};
	fmx::Voice voice;
	double sampleRate = 48000.0;
	double noteHz = 261.6255653005986;
	float notePitch = 60.0f;
	size_t voiceSlot = 0;
	/// A NOTE IS OWED (a reset, or the first sound): it starts when its pitch arrives (`setNoteContext`), or at the first sample if none comes.
	bool startPending = true;
	bool started = false;
	/// UP TO THREE SAMPLES RENDERED AHEAD, to complete a group of four.
	std::array<float, 4> ahead {};
	int aheadLeft = 0;
	std::array<float, fmx::kMaxHost> scratch {};

	[[nodiscard]] fmx::Controls controlsOf() const {
		fmx::Controls c;
		for (fmx::SlotControls& s : c.slot) {
			s.kind = fmx::Kind::Off;
			s.level = 0.0f;
		}
		fmx::SlotControls& a = c.slot[0];
		a.kind = state.kind == static_cast<int>(Kind::Noise) ? fmx::Kind::Noise : state.kind == static_cast<int>(Kind::Sub) ? fmx::Kind::Sub : fmx::Kind::Basic;
		a.shapes = { state.sine, state.triangle, state.saw, state.square };
		a.coarseSemitones = state.coarse;
		a.fineCents = state.fine;
		a.level = state.level;
		a.phaseTurns = state.phase;
		a.color = state.color;
		a.octave = -state.octave;
		c.master = 1.0f;
		c.width = 0.0f;
		c.snap = false;
		return c;
	}

	void applyControls() { voice.setControls(controlsOf()); }

	void begin() {
		voice.setSampleRate(sampleRate);
		voice.reset();
		applyControls();
		voice.noteOn(noteHz, noiseSeedFor(voiceSlot, notePitch));
		aheadLeft = 0;
		started = true;
		startPending = false;
	}

	void process(float* left, float* right, int frames) {
		if (!state.enabled) {
			return;
		}
		if (startPending || !started) {
			begin();
		}
		int i = 0;
		const auto put = [&](int at, float v) {
			left[at] += v;
			if (right != nullptr) {
				right[at] += v;
			}
		};
		// WHAT WAS RENDERED AHEAD GOES FIRST.
		while (aheadLeft > 0 && i < frames) {
			put(i++, ahead[static_cast<size_t>(4 - aheadLeft)]);
			--aheadLeft;
		}
		// WHOLE GROUPS, in chunks the voice takes.
		int whole = (frames - i) & ~3;
		while (whole > 0) {
			const int n = std::min(whole, fmx::kMaxHost);
			voice.renderMono(scratch.data(), n);
			for (int k = 0; k < n; ++k) {
				put(i + k, scratch[static_cast<size_t>(k)]);
			}
			i += n;
			whole -= n;
		}
		// AND THE REMAINDER from one more group, the rest kept.
		const int rest = frames - i;
		if (rest > 0) {
			voice.renderMono(ahead.data(), 4);
			for (int k = 0; k < rest; ++k) {
				put(i + k, ahead[static_cast<size_t>(k)]);
			}
			// the unspent tail moves to the front of the three it can hold
			aheadLeft = 4 - rest;
			for (int k = 0; k < aheadLeft; ++k) {
				ahead[static_cast<size_t>(4 - aheadLeft + k)] = ahead[static_cast<size_t>(rest + k)];
			}
		}
	}
};

OpsFmSource& asOps(void* storage) { return *static_cast<OpsFmSource*>(storage); }
const OpsFmSource& asOps(const void* storage) { return *static_cast<const OpsFmSource*>(storage); }

} // namespace

const device::AudioOps kAudioOps {
    .stateBytes = sizeof(OpsFmSource),
    .stateAlign = alignof(OpsFmSource),
    .construct = [](void* storage) { new (storage) OpsFmSource(); },
    .destruct = [](void* storage) { asOps(storage).~OpsFmSource(); },
    .prepare =
        [](void* storage, double sampleRate, int) {
	        OpsFmSource& ops = asOps(storage);
	        ops.sampleRate = std::max(sampleRate, 1.0);
	        ops.voice.setSampleRate(ops.sampleRate);
	        ops.startPending = true;
        },
    // AS IF JUST SWITCHED ON: a per-voice instance is reset at every note, so the oscillator starts with it.
    .reset =
        [](void* storage) {
	        OpsFmSource& ops = asOps(storage);
	        ops.startPending = true;
	        ops.aheadLeft = 0;
        },
    .setFields =
        [](void* storage, const float* fields, size_t fieldsPresent) {
	        Row row {};
	        const size_t take = std::min(fieldsPresent, row.size());
	        for (size_t i = 0; i < take; ++i) {
		        row[i] = fields[i];
	        }
	        OpsFmSource& ops = asOps(storage);
	        ops.state = stateOf(row, take);
	        ops.applyControls();
        },
    // THE NOTE'S PITCH: a new note starts here, a held one follows it (glide and bend are folded in).
    .setNoteContext =
        [](void* storage, const device::NoteContext& note) {
	        OpsFmSource& ops = asOps(storage);
	        ops.notePitch = note.pitchSemitones;
	        ops.noteHz = 440.0 * std::exp2((static_cast<double>(note.pitchSemitones) - 69.0) / 12.0);
	        if (ops.startPending) {
		        ops.begin();
	        }
	        else {
		        ops.voice.setFrequency(ops.noteHz);
	        }
        },
    .processStereo = [](void* storage, float* left, float* right, int frames) { asOps(storage).process(left, right, frames); },
    .processMono = [](void* storage, float* mono, int frames) { asOps(storage).process(mono, nullptr, frames); },
    .windowedControls = {},
    .setFieldWindows = nullptr,
    // IT GENERATES, SO A BUS INSTANCE HOLDS SOUND WHILE IT CAN MAKE ANY (asked of a bus instance only: a per-voice one ends with its voice).
    .holdsTail =
        [](const void* storage) {
	        const OpsFmSource& ops = asOps(storage);
	        return ops.state.enabled && ops.state.level > 0.0f;
        },
    .setSidechain = nullptr,
    .setVoice = [](void* storage, size_t voice) { asOps(storage).voiceSlot = voice; },
};

} // namespace feathers::fx::fmsource
