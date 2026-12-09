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

#include "fx/wavetable/wavetable_ops.h"

#include <algorithm>
#include <cmath>
#include <new>

// WAVETABLE'S RENDER PATH, as the Oscillator's: the device holds an `fmx::Voice` with its slot A a table slot and the others Off, so what it adds is what the FM Rack's slot adds, to the bit. INSIDE
// AN FM RACK THE HOLDER RENDERS and the device is its slot's row (`setSlaved`).
//
// THE TABLES ARE BUILT HERE, IN `prepare` (the message thread): all sixteen, once per process, immutable and never freed, so the audio thread only ever reads a pointer to a set that exists.

namespace feathers::fx::wavetable {

namespace {

OpsWavetable& asOps(void* storage) { return opsOf(storage); }
const OpsWavetable& asOps(const void* storage) { return opsOf(storage); }

void begin(OpsWavetable& ops) {
	ops.voice.begin(ops.controlsOf(), ops.sampleRate, ops.noteHz, fmsource::noiseSeedFor(ops.voiceSlot, ops.notePitch));
	ops.startPending = false;
}

void process(OpsWavetable& ops, float* left, float* right, int frames) {
	if (!ops.state.enabled || ops.slaved) {
		return;
	}
	if (ops.startPending || !ops.voice.started()) {
		begin(ops);
	}
	ops.voice.renderAdd(left, right, frames, false);
}

} // namespace

const Settings& settingsOf(const void* storage) noexcept { return asOps(storage).state; }

void setSlaved(void* storage, bool slaved) noexcept { asOps(storage).slaved = slaved; }

const device::AudioOps kAudioOps {
    .stateBytes = sizeof(OpsWavetable),
    .stateAlign = alignof(OpsWavetable),
    .construct = [](void* storage) { new (storage) OpsWavetable(); },
    .destruct = [](void* storage) { asOps(storage).~OpsWavetable(); },
    .prepare =
        [](void* storage, double sampleRate, int) {
	        OpsWavetable& ops = asOps(storage);
	        warmShapeTables();
	        ::feathers::wavetable::ensureBuiltins(); // the message thread's, once; the audio thread only reads
	        ops.sampleRate = std::max(sampleRate, 1.0);
	        ops.startPending = true;
        },
    .reset = [](void* storage) { asOps(storage).startPending = true; },
    .setFields =
        [](void* storage, const float* fields, size_t fieldsPresent) {
	        Row row {};
	        const size_t take = std::min(fieldsPresent, row.size());
	        for (size_t i = 0; i < take; ++i) {
		        row[i] = fields[i];
	        }
	        OpsWavetable& ops = asOps(storage);
	        ops.state = stateOf(row, take);
	        if (ops.voice.started()) {
		        ops.voice.setControls(ops.controlsOf());
	        }
        },
    .setNoteContext =
        [](void* storage, const device::NoteContext& note) {
	        OpsWavetable& ops = asOps(storage);
	        ops.notePitch = note.pitchSemitones;
	        ops.noteHz = 440.0 * std::exp2((static_cast<double>(note.pitchSemitones) - 69.0) / 12.0);
	        if (ops.slaved) {
		        return;
	        }
	        if (ops.startPending) {
		        begin(ops);
	        }
	        else {
		        ops.voice.setFrequency(ops.noteHz);
	        }
        },
    .processStereo = [](void* storage, float* left, float* right, int frames) { process(asOps(storage), left, right, frames); },
    .processMono = [](void* storage, float* mono, int frames) { process(asOps(storage), mono, nullptr, frames); },
    .windowedControls = {},
    .setFieldWindows = nullptr,
    .holdsTail =
        [](const void* storage) {
	        const OpsWavetable& ops = asOps(storage);
	        return ops.state.enabled && ops.state.level > 0.0f;
        },
    .setSidechain = nullptr,
    .setVoice = [](void* storage, size_t voice) { asOps(storage).voiceSlot = voice; },
};

} // namespace feathers::fx::wavetable
