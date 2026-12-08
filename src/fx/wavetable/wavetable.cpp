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

#include "fx/wavetable/wavetable_slot.h"

#include <algorithm>
#include <cmath>
#include <new>

// WAVETABLE'S RENDER PATH, as the Oscillator's: the device holds an `fmx::Voice` with its slot A a table slot and the others Off, so what it adds is what the FM Rack's slot adds, to the bit. INSIDE
// AN FM RACK THE HOLDER RENDERS and the device is its slot's row (`setSlaved`).
//
// THE TABLES ARE BUILT HERE, IN `prepare` (the message thread): all sixteen, once per process, immutable and never freed, so the audio thread only ever reads a pointer to a set that exists.

namespace feathers::fx::wavetable {

namespace {

struct OpsWavetable {
	Settings state {};
	fmsource::GroupedVoice voice;
	double sampleRate = 48000.0;
	double noteHz = 261.6255653005986;
	float notePitch = 60.0f;
	size_t voiceSlot = 0;
	bool startPending = true;
	bool slaved = false;

	[[nodiscard]] fmx::Controls controlsOf() const {
		fmx::Controls c;
		for (fmx::SlotControls& s : c.slot) {
			s = fmsource::offSlot();
		}
		c.slot[0] = slotControlsOf(state);
		c.master = 1.0f;
		c.width = 0.0f;
		c.snap = false;
		return c;
	}

	void begin() {
		voice.begin(controlsOf(), sampleRate, noteHz, fmsource::noiseSeedFor(voiceSlot, notePitch));
		startPending = false;
	}

	void process(float* left, float* right, int frames) {
		if (!state.enabled || slaved) {
			return;
		}
		if (startPending || !voice.started()) {
			begin();
		}
		voice.renderAdd(left, right, frames, false);
	}
};

OpsWavetable& asOps(void* storage) { return *static_cast<OpsWavetable*>(storage); }
const OpsWavetable& asOps(const void* storage) { return *static_cast<const OpsWavetable*>(storage); }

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
    .holdsTail =
        [](const void* storage) {
	        const OpsWavetable& ops = asOps(storage);
	        return ops.state.enabled && ops.state.level > 0.0f;
        },
    .setSidechain = nullptr,
    .setVoice = [](void* storage, size_t voice) { asOps(storage).voiceSlot = voice; },
};

} // namespace feathers::fx::wavetable
