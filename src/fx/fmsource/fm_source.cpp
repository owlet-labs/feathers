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
#include "fx/sampler/sample_holder.h"
#include "fx/sampler/sample_reader.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <new>
#include <vector>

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
	/// THE SAMPLE KIND'S FILE (`sampler::SampleHolder`): posted on the message thread, adopted at the FM Rack's drain, read by the voice through `adoptedSample`. After the table's holder, which must stay first.
	sampler::SampleHolder sample;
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
	/// THE KEY AS THE LAST NOTE CONTEXT SAID IT: its fall is the release a One-shot sample follows (`GroupedVoice::release`).
	bool gateHeld = false;
	/// THE SERIAL OF THE SAMPLE THE VOICE WAS LAST HANDED (alone, outside an FM lane).
	uint64_t adoptedSerial = 0;
	/// PULLED FROM A BUS INSTANCE (`pullHandBlocks`): a voice instance of the slot (a lane runs one per note). It holds no sample of its own: it reads its bus instance's, as the Sampler's voices do.
	bool isVoice = false;
	/// A VOICE'S SAMPLE: the bus instance's running one, taken at the block's start (`pullHandBlocks`). LIFETIME: owned by the bus instance's holder, which parks a replaced sample for the message
	/// thread to free (`service`); a voice reads it only inside a block, after the pull of that block, and is pulled again before it renders again.
	const sampler::SampleData* borrowed = nullptr;
	/// THE ENGINE RUNS THIS BUS INSTANCE (`pullHandBlocks` named itself the source): a bench instance, which no engine pulls, plays as it always did.
	bool engineHosted = false;
	/// A KEY WENT DOWN since the bus instance last began a read, and a SAMPLE READ THE KEY BEGAN IS RUNNING (`sampleBus`).
	bool keyOwed = false;
	bool keyStarted = false;
	/// THE BUS INSTANCE OF A SAMPLE KIND IN AN ENGINE: it sounds the file only from a key. Anything else it is made to run for (switched on, the kind changed, a file loaded, the voices all gone and the bus the rest
	/// of the lane) starts nothing: a Basic oscillator is a drone there, and a file is not. A voice instance is a note's own and always began with it.
	[[nodiscard]] bool sampleBus() const noexcept { return engineHosted && !isVoice && state.kind == static_cast<int>(Kind::Sample); }
	/// THE BUS INSTANCE'S READ ENDS where nothing but a key may begin one: a reset, the device off, a kind change.
	void dropKey() noexcept {
		keyOwed = false;
		keyStarted = false;
	}
	/// THE BUS INSTANCE ADOPTED THIS BLOCK, for its voices (`beginSharedBlock`): its own `process` must not adopt again in the block they read the sample in.
	bool sharedThisBlock = false;

	[[nodiscard]] fmx::Controls controlsOf() const {
		fmx::Controls c;
		for (fmx::SlotControls& s : c.slot) {
			s = offSlot();
		}
		// ALONE (outside an FM lane) THE OSCILLATOR PLAYS ITS OWN SAMPLE, adopted at its block's start (`process`); an imported table is still silent here, as the Wavetable device's is (no
		// table is adopted outside a holder, so the adopted table is none).
		c.slot[0] = slotControlsOfOscillator(state, this);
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
		if (slaved) {
			return;
		}
		if (!state.enabled) {
			dropKey(); // switched off: a key held or struck meanwhile is not owed when it comes back
			return;
		}
		// THE BLOCK'S START IS THIS INSTANCE'S DRAIN: a sample posted on the message thread is taken here (the one it replaces parked for the message thread to free: `service`), and the voice is
		// handed its view when the serial moved. Audio thread; nothing allocated.
		if (!isVoice) {
			if (!sharedThisBlock) {
				sample.slot.adopt();
			}
			sharedThisBlock = false;
		}
		uint64_t serial = 0;
		(void)adoptedSample(this, &serial);
		if (serial != adoptedSerial) {
			adoptedSerial = serial;
			if (voice.started()) {
				voice.setControls(controlsOf());
			}
		}
		if (sampleBus()) {
			if (keyOwed) {
				begin();
				keyOwed = false;
				keyStarted = true;
			}
			else if (!keyStarted || !voice.started()) {
				return; // no key began a read: nothing sounds
			}
		}
		else if (startPending || !voice.started()) {
			begin();
		}
		voice.renderAdd(left, right, frames, false);
	}
};

OpsFmSource& asOps(void* storage) { return *static_cast<OpsFmSource*>(storage); }
const OpsFmSource& asOps(const void* storage) { return *static_cast<const OpsFmSource*>(storage); }

/// THE VOICE'S READ OF A SAMPLE: the Sampler's own band-limited point read.
float readSampleAt(const void* data, int channel, double frame, double step) noexcept {
	return sampler::readPoint(*static_cast<const sampler::SampleBuffers*>(data), channel, frame, step);
}

/// THE BODY'S HEADER when a sample is held: a magic, then the table's bytes and the sample's pointer, each led by its length. Without a sample the body is the table's alone, as it always was.
constexpr uint8_t kBodyMagic[4] = { 'F', 'O', 'S', '1' };
void putLe32(std::vector<uint8_t>& out, uint32_t v) {
	for (int i = 0; i < 4; ++i) {
		out.push_back(static_cast<uint8_t>(v >> (8 * i)));
	}
}
uint32_t le32At(const uint8_t* p) {
	return static_cast<uint32_t>(p[0]) | static_cast<uint32_t>(p[1]) << 8 | static_cast<uint32_t>(p[2]) << 16 | static_cast<uint32_t>(p[3]) << 24;
}

} // namespace

SampleLoad loadSample(void* storage, const std::string& path) {
	const sampler::LoadResult r = sampler::holderLoadFile(asOps(storage).sample, path);
	return SampleLoad { r.ok, r.reason };
}

void clearSample(void* storage) { sampler::holderClear(asOps(storage).sample); }

std::string sampleName(const void* storage) {
	const sampler::SampleHolder& h = asOps(storage).sample;
	return h.hasPointer ? sampler::displayName(h.pointer.path) : std::string {};
}

bool hasSample(const void* storage) { return asOps(storage).sample.slot.current() != nullptr; }

std::string sampleUnavailableReason(const void* storage) {
	const sampler::SampleHolder& h = asOps(storage).sample;
	if (!h.hasPointer) {
		return "No sample loaded.";
	}
	return h.status == sampler::LoadError::Ok ? std::string {} : std::string(sampler::reasonText(h.status));
}

std::string sampleLoadFailure(const void* storage) { return asOps(storage).sample.failure; }

void noteSampleLoadFailure(void* storage, const std::string& line) { asOps(storage).sample.failure = line; }

std::string sampleSessionNote(const void* storage) {
	const sampler::SampleHolder& h = asOps(storage).sample;
	return h.hasPointer && h.sessionOnly ? std::string(sampler::kSessionOnlyNote) : std::string();
}

std::vector<float> samplePeaks(const void* storage) {
	const sampler::SampleData* d = asOps(storage).sample.slot.current();
	return d != nullptr ? d->buffers->peaks : std::vector<float> {};
}

double sampleSeconds(const void* storage) {
	const sampler::SampleData* d = asOps(storage).sample.slot.current();
	return d != nullptr && d->buffers != nullptr && d->buffers->rate > 0.0 ? static_cast<double>(d->buffers->frames) / d->buffers->rate : 0.0;
}

uint64_t sampleSerial(const void* storage) {
	const sampler::SampleData* d = asOps(storage).sample.slot.current();
	return d != nullptr ? d->serial : 0;
}

std::vector<float> samplePeaksSpan(const void* storage, double lo, double hi, int columns) {
	std::vector<float> out(static_cast<size_t>(std::max(columns, 0)), 0.0f);
	const sampler::SampleData* d = asOps(storage).sample.slot.current();
	if (d == nullptr || d->buffers == nullptr || d->buffers->levels.empty() || columns <= 0 || !(hi > lo)) {
		return out;
	}
	const sampler::SampleLevel& level = d->buffers->levels.front();
	const double frames = static_cast<double>(d->buffers->frames);
	for (int c = 0; c < columns; ++c) {
		const double a = (lo + (hi - lo) * static_cast<double>(c) / static_cast<double>(columns)) * frames;
		const double b = (lo + (hi - lo) * static_cast<double>(c + 1) / static_cast<double>(columns)) * frames;
		const size_t from = static_cast<size_t>(std::clamp(std::floor(a), 0.0, frames));
		const size_t to = std::max(from + 1, static_cast<size_t>(std::clamp(std::ceil(b), 0.0, frames)));
		float peak = 0.0f;
		for (size_t i = from; i < to && i < d->buffers->frames; ++i) {
			for (const std::vector<float>& ch : level.ch) {
				if (!ch.empty()) {
					peak = std::max(peak, std::fabs(ch[sampler::kPad + i]));
				}
			}
		}
		out[static_cast<size_t>(c)] = peak;
	}
	return out;
}

void adoptSample(void* storage) noexcept { asOps(storage).sample.slot.adopt(); }

fmx::SampleView adoptedSample(const void* storage, uint64_t* serial) noexcept {
	const OpsFmSource& ops = asOps(storage);
	const sampler::SampleData* d = ops.isVoice ? ops.borrowed : ops.sample.slot.running();
	if (serial != nullptr) {
		*serial = d != nullptr ? d->serial : 0;
	}
	fmx::SampleView v;
	if (d == nullptr) {
		return v;
	}
	v.data = d->buffers.get();
	v.read = &readSampleAt;
	v.frames = static_cast<double>(d->buffers->frames);
	v.peak = d->buffers->peak;
	v.rate = d->buffers->rate;
	v.channels = static_cast<int>(d->buffers->channels);
	return v;
}

const device::BodyOps kBodyOps {
    .saveState =
        [](const void* storage, const device::ByteSink& sink) {
	        std::vector<uint8_t> table;
	        device::ByteSink toTable { &table, [](void* ctx, const uint8_t* data, size_t bytes) {
		                                  auto* out = static_cast<std::vector<uint8_t>*>(ctx);
		                                  out->insert(out->end(), data, data + bytes);
	                                  } };
	        if (!wavetable::kBodyOps.saveState(storage, toTable)) {
		        return false;
	        }
	        const std::vector<uint8_t> pointer = sampler::holderBody(asOps(storage).sample);
	        if (pointer.empty()) {
		        sink(table.data(), table.size()); // no sample: the table's body alone, byte for byte as before
		        return true;
	        }
	        std::vector<uint8_t> out(kBodyMagic, kBodyMagic + 4);
	        putLe32(out, static_cast<uint32_t>(table.size()));
	        out.insert(out.end(), table.begin(), table.end());
	        putLe32(out, static_cast<uint32_t>(pointer.size()));
	        out.insert(out.end(), pointer.begin(), pointer.end());
	        sink(out.data(), out.size());
	        return true;
        },
    // A BODY WITHOUT THE HEADER IS A TABLE'S (every patch saved before the Sample kind): the sample is cleared. One with it is split, each half to its own reader.
    .loadState =
        [](void* storage, const uint8_t* data, size_t bytes) {
	        OpsFmSource& ops = asOps(storage);
	        if (bytes < 4 || data == nullptr || std::memcmp(data, kBodyMagic, 4) != 0) {
		        sampler::holderClear(ops.sample);
		        return wavetable::kBodyOps.loadState(storage, data, bytes);
	        }
	        if (bytes < 8) {
		        return false;
	        }
	        const size_t tableBytes = le32At(data + 4);
	        if (tableBytes > bytes - 8 || bytes - 8 - tableBytes < 4) {
		        return false;
	        }
	        const uint8_t* pointerAt = data + 8 + tableBytes + 4;
	        const size_t pointerBytes = le32At(data + 8 + tableBytes);
	        if (pointerBytes != bytes - 12 - tableBytes) {
		        return false;
	        }
	        if (!wavetable::kBodyOps.loadState(storage, data + 8, tableBytes)) {
		        return false;
	        }
	        return sampler::holderLoadBody(ops.sample, pointerAt, pointerBytes);
        },
    // THE LARGEST BODY: the table's own cap, the header, and the sample pointer's own cap (the Sampler's body bound).
    .maxBodyBytes = wavetable::kMaxBodyBytes + kSampleBodyHeaderBytes + sampler::kMaxBodyBytes,
};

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
	        sampler::warmSincBank(); // the sample read's kernels, likewise
	        ::feathers::wavetable::ensureBuiltins(); // the sixteen built-in tables: once per process, here, so the Wavetable kind finds them built
	        ops.sampleRate = std::max(sampleRate, 1.0);
	        ops.startPending = true;
        },
    // AS IF JUST SWITCHED ON: a per-voice instance is reset at every note, so the oscillator starts with it.
    .reset =
        [](void* storage) {
	        asOps(storage).startPending = true;
	        asOps(storage).dropKey();
        },
    .setFields =
        [](void* storage, const float* fields, size_t fieldsPresent) {
	        Row row {};
	        const size_t take = std::min(fieldsPresent, row.size());
	        for (size_t i = 0; i < take; ++i) {
		        row[i] = fields[i];
	        }
	        OpsFmSource& ops = asOps(storage);
	        const int kindBefore = ops.state.kind;
	        ops.state = stateOf(row, take);
	        if (ops.state.kind != kindBefore) {
		        ops.dropKey(); // a new kind starts nothing: a read the old one had is not the new one's
	        }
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
	        if (ops.sampleBus()) {
		        // A KEY BEGINS THE BUS INSTANCE'S READ, at its next block (`process`); here only the pitch follows and a fall releases.
		        // A RISE IS A KEY ONLY WHERE THE BUS INSTANCE IS THE PLAYER: told `beginSharedBlock` this block, the slot runs per voice (the voice stage or the fan), the voices play the notes, and the bus instance is the rest,
		        // which a fan fades out over the piece a note arrives in: a read begun on that rise would sound at the fade's weight, a burst at full level ahead of the voice's own attack.
		        if (note.gate && !ops.gateHeld && !ops.sharedThisBlock) {
			        ops.keyOwed = true;
		        }
		        if (ops.voice.started()) {
			        ops.voice.setFrequency(ops.noteHz);
			        if (ops.gateHeld && !note.gate) {
				        ops.voice.release();
			        }
		        }
	        }
	        else if (ops.startPending) {
		        ops.begin();
	        }
	        else {
		        ops.voice.setFrequency(ops.noteHz); // a legato note or a glide: the read goes on, nothing latched again
		        if (ops.gateHeld && !note.gate) {
			        ops.voice.release();
		        }
		        // A KEY STRUCK AFTER THE LAST ONE LET GO is a new note for a Sample, on a voice the host kept (Legato reuses it, a One-shot holds it): the read begins again at the play point. A key struck over a
		        // HELD one never sees the gate fall, so a legato move goes on as it did. (The Sampler's `setNoteContext` does the same; so does the FM Rack's gate edge.)
		        else if (note.gate && !ops.gateHeld && ops.state.kind == static_cast<int>(Kind::Sample) && ops.voice.started()) {
			        ops.begin();
		        }
	        }
	        ops.gateHeld = note.gate;
        },
    .processStereo = [](void* storage, float* left, float* right, int frames) { asOps(storage).process(left, right, frames); },
    .processMono = [](void* storage, float* mono, int frames) { asOps(storage).process(mono, nullptr, frames); },
    .windowedControls = {},
    .setFieldWindows = nullptr,
    // IT GENERATES, SO A BUS INSTANCE HOLDS SOUND WHILE IT CAN MAKE ANY (asked of a bus instance only: a per-voice one ends with its voice).
    .holdsTail =
        [](const void* storage) {
	        const OpsFmSource& ops = asOps(storage);
	        // A SAMPLE KIND THAT HAS RUN OFF, FADED OUT OR HAS NO SAMPLE, ITS TAIL RUNG OUT, holds nothing: done is decided by the output (`fmx::Voice::sampleQuiet`).
	        if (ops.sampleBus() && !ops.keyStarted && !ops.keyOwed) {
		        return false; // no key began a read here: nothing to hold
	        }
	        return ops.state.enabled && ops.state.level > 0.0f && !(ops.state.kind == static_cast<int>(Kind::Sample) && ops.voice.sampleQuiet());
        },
    .setSidechain = nullptr,
    // A VOICE READS ITS BUS INSTANCE'S SAMPLE, at the block's start, after the bus adopted (`beginSharedBlock`): a lane runs one instance per note, and the file is posted to the slot's own.
    .pullHandBlocks =
        [](void* storage, const void* source) {
	        OpsFmSource& ops = asOps(storage);
	        if (source == storage) {
		        ops.engineHosted = true; // the engine's own bus instance (every block it runs: `runDevice`)
	        }
	        else {
		        ops.isVoice = true; // PULLED FROM A BUS INSTANCE: a lane's voice (`setVoice` alone says nothing: a bench instance is told its voice and has no bus instance to read)
		        ops.borrowed = asOps(source).sample.slot.running();
	        }
        },
    .setVoice = [](void* storage, size_t voice) { asOps(storage).voiceSlot = voice; },
    // THE BUS INSTANCE, WHILE ITS VOICES RUN: the one place a new sample is adopted, before any voice reads it this block.
    .beginSharedBlock =
        [](void* storage, const float*, size_t, int) {
	        OpsFmSource& ops = asOps(storage);
	        ops.sample.slot.adopt();
	        ops.sharedThisBlock = true;
        },
    // THE MESSAGE THREAD'S BEAT: the samples the audio thread retired are freed here (and at the next post).
    .service = [](void* storage) { asOps(storage).sample.slot.collect(); },
    // **A ONE-SHOT SAMPLE HOLDS ITS VOICE PAST THE KEY** until the read has run off its region and its tail has rung out (`fmx::Voice::sampleHolding`), never at the read's end alone.
    // LIFETIME: this keeps a released voice alive; the host asks it on the AUDIO THREAD, after the block that rendered it. Inside an FM Rack the holder renders and the device holds nothing.
    .voicePlaying =
        [](const void* storage, size_t) {
	        const OpsFmSource& ops = asOps(storage);
	        return ops.state.enabled && !ops.slaved && ops.voice.sampleHolding();
        },
};

} // namespace feathers::fx::fmsource
