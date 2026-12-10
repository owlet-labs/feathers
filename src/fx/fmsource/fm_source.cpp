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

#include "dsp/basic_shapes.h"
#include "fx/fmsource/fm_source_slot.h"
#include "fx/fmsource/fm_source_types.h"
#include "fx/wavetable/wavetable_user.h"

#include <algorithm>
#include <cmath>
#include <new>

// FM SOURCE'S RENDER PATH — one slot of the FM voice, added to the buffer.
//
// **THE VOICE'S OWN KERNELS, ONE SLOT OF THEM.** The device holds an `fmx::Voice` with its slot A set from the row and the other three Off, so what it adds is what the
// engine's slot adds (the oversampled render and its decimation included), to the bit. See `GroupedVoice` for why the result never depends on how the host cut its blocks.
//
// **INSIDE AN FM RACK THE HOLDER RENDERS, AND THE DEVICE IS ITS SLOT'S ROW** (`setSlaved`): the four slots are one voice there, so the routes between them can reach each other, and the device
// adds nothing of its own.

namespace feathers::fx::fmsource {

namespace {

/// The state starts with the imported table's holder (`wavetable::UserHolder`), so the body and import roads of the Wavetable kind find it at the instance's start.
struct OpsFmSource : wavetable::UserHolder {
	Settings state {};
	GroupedVoice voice;
	double sampleRate = 48000.0;
	double noteHz = 261.6255653005986;
	float notePitch = 60.0f;
	size_t voiceSlot = 0;
	/// A NOTE IS OWED (a reset, or the first sound): it starts when its pitch arrives (`setNoteContext`), or at the first sample if none comes.
	bool startPending = true;
	/// THE HOLDER RENDERS THIS SLOT (an FM Rack's lane): the device is its row and adds nothing.
	bool slaved = false;

	[[nodiscard]] fmx::Controls controlsOf() const {
		fmx::Controls c;
		for (fmx::SlotControls& s : c.slot) {
			s = offSlot();
		}
		c.slot[0] = slotControlsOf(state, nullptr); // outside an FM lane an imported table is silent, as the Wavetable device's is
		c.master = 1.0f;
		c.width = 0.0f;
		c.snap = false;
		return c;
	}

	void begin() {
		voice.begin(controlsOf(), sampleRate, noteHz, noiseSeedFor(voiceSlot, notePitch));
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

OpsFmSource& asOps(void* storage) { return *static_cast<OpsFmSource*>(storage); }
const OpsFmSource& asOps(const void* storage) { return *static_cast<const OpsFmSource*>(storage); }

} // namespace

const Settings& settingsOf(const void* storage) noexcept { return asOps(storage).state; }

void setSlaved(void* storage, bool slaved) noexcept { asOps(storage).slaved = slaved; }

const device::AudioOps kAudioOps {
    .stateBytes = sizeof(OpsFmSource),
    .stateAlign = alignof(OpsFmSource),
    .construct = [](void* storage) { new (storage) OpsFmSource(); },
    .destruct = [](void* storage) { asOps(storage).~OpsFmSource(); },
    .prepare =
        [](void* storage, double sampleRate, int) {
	        OpsFmSource& ops = asOps(storage);
	        warmShapeTables(); // built once here on the message thread, never lazily on the audio thread
	        ::feathers::wavetable::ensureBuiltins(); // the sixteen built-in tables: once per process, here, so the Wavetable kind finds them built
	        ops.sampleRate = std::max(sampleRate, 1.0);
	        ops.startPending = true;
        },
    // AS IF JUST SWITCHED ON: a per-voice instance is reset at every note, so the oscillator starts with it.
    .reset = [](void* storage) { asOps(storage).startPending = true; },
    .setFields =
        [](void* storage, const float* fields, size_t fieldsPresent) {
	        Row row {};
	        const size_t take = std::min(fieldsPresent, row.size());
	        for (size_t i = 0; i < take; ++i) {
		        row[i] = fields[i];
	        }
	        OpsFmSource& ops = asOps(storage);
	        ops.state = stateOf(row, take);
	        if (ops.voice.started()) {
		        ops.voice.setControls(ops.controlsOf());
	        }
        },
    // THE NOTE'S PITCH: a new note starts here, a held one follows it (glide and bend are folded in).
    .setNoteContext =
        [](void* storage, const device::NoteContext& note) {
	        OpsFmSource& ops = asOps(storage);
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
