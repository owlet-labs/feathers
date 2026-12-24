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

#include "fx/sampler/sample_data.h"
#include "fx/sampler/sample_file.h"
#include "fx/sampler/sample_holder.h"
#include "fx/sampler/sample_reader.h"
#include "fx/sampler/sampler_types.h"

#include "device/utf8_path.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <new>
#include <string>
#include <system_error>

// SAMPLER'S INSTANCES — one bus instance that owns the sample and, under Poly, one voice instance per voice that holds only
// its read head. See sampler_types.h for the roads, sample_data.h for who frees what.

namespace feathers::fx::sampler {

namespace {

namespace fs = std::filesystem;

struct OpsSampler {
	Settings state {};

	// THE BUS INSTANCE'S, MESSAGE THREAD: the slot it publishes through, and the pointer the patch stores.
	SampleSlot slot;
	bool hasPointer = false;
	SamplePointer pointer;
	LoadError status = LoadError::Ok;
	bool outside = false;
	/// THE LAST HAND LOAD'S FAILURE, as its persistent line (`notLoadedLine`), until the next good load; and whether the pointer held is good for this session only.
	std::string failure;
	bool sessionOnly = false;

	// THE AUDIO THREAD'S: what this instance plays from (its own slot's, or its bus instance's), and where it is.
	const SampleData* data = nullptr;
	uint64_t serial = 0;
	ReadHead head;
	double hostRate = 48000.0;
	double lastStep = 0.0;
	float notePitch = 60.0f;
	bool gate = false;
	bool lastGate = false;
	/// A NOTE IS OWED (a reset, or a new gate on the bus): it starts at the next render, from where the region says.
	bool startPending = true;
	/// TOLD BY `setVoice`: a voice instance. The bus instance is never told.
	bool isVoice = false;
	/// A NEW SAMPLE UNDER A PLAYING HEAD: the samples of fade left, and the value each ear falls from.
	int swapFade = 0;
	float swapLeft = 0.0f;
	float swapRight = 0.0f;
	/// THE HOST RAN THE SHARED BLOCK (Poly, voices running): the bus instance adopted there, and its own `process` must not
	/// adopt again in the block its voices read the sample in.
	bool sharedThisBlock = false;

	/// TAKE `d` (this block's sample) AS WHAT THIS INSTANCE PLAYS. A new serial stops a head that was playing the old one.
	void take(const SampleData* d) noexcept {
		const uint64_t s = d != nullptr ? d->serial : 0;
		if (s != serial) {
			if (!startPending && head.playing()) {
				// THE OLD SAMPLE MAY NOT BE READ PAST THIS DRAIN (it is retired here), so the fade starts from what the head added
				// last and falls to zero over the head's own stop fade: no step, and nothing read from a sample that is going.
				swapLeft = head.lastLeft();
				swapRight = head.lastRight();
				swapFade = swapFadeSamples();
			}
			head.stop();
			serial = s;
		}
		data = d;
	}

	[[nodiscard]] int swapFadeSamples() const noexcept {
		return std::max(1, static_cast<int>(std::lround(ReadHead::kFadeSeconds * hostRate)));
	}

	/// THE SWAP'S FADE: the last value each ear had, falling linearly to zero.
	void renderSwapFade(float* left, float* right, int frames) noexcept {
		const int total = swapFadeSamples();
		for (int i = 0; i < frames && swapFade > 0; ++i) {
			--swapFade;
			const float g = static_cast<float>(swapFade) / static_cast<float>(total);
			if (right != nullptr) {
				left[i] += g * swapLeft;
				right[i] += g * swapRight;
			}
			else {
				left[i] += g * 0.5f * (swapLeft + swapRight);
			}
		}
	}

	[[nodiscard]] Region regionOf(const SampleBuffers& b) const noexcept {
		const auto f = static_cast<double>(b.frames);
		Region r;
		r.start = f * static_cast<double>(std::min(state.start, state.end));
		r.end = f * static_cast<double>(std::max(state.start, state.end));
		// THE LOOP: for as long as a gated note sounds; a one-shot's only while its key is held, after which it plays on to End.
		r.loop = state.loop && (state.mode == static_cast<int>(Mode::Gated) || gate);
		r.loopStart = f * static_cast<double>(std::min(state.loopStart, state.loopEnd));
		r.loopEnd = f * static_cast<double>(std::max(state.loopStart, state.loopEnd));
		return r;
	}

	void render(float* left, float* right, int frames) noexcept {
		if (swapFade > 0) {
			renderSwapFade(left, right, frames);
		}
		if (data == nullptr || data->empty()) {
			return;
		}
		const SampleBuffers& b = *data->buffers;
		const double step = stepFor(state, notePitch, b.rate, hostRate);
		lastStep = step;
		const Region region = regionOf(b);
		if (startPending) {
			head.begin(region, step < 0.0);
			startPending = false;
		}
		if (!state.enabled || !(state.level > 0.0f)) {
			return; // nothing is added; the head keeps its place (a gate, not a stop)
		}
		head.render(b, region, step, state.level, left, right, frames);
	}

	void process(float* left, float* right, int frames) noexcept {
		if (!isVoice) {
			// THE BUS ROAD (Poly off, or a host with no voices): this instance adopts at its own block's start.
			if (!sharedThisBlock) {
				slot.adopt();
				take(slot.running());
			}
			sharedThisBlock = false;
		}
		render(left, right, frames);
	}

	/// A ONE-SHOT STILL TO BE HEARD. Not while switched off or at Level 0: the head does not move then, so holding the voice
	/// for it would hold it for as long as the control stays there.
	[[nodiscard]] bool oneShotPlaying() const noexcept {
		return swapFade > 0 || (state.enabled && state.level > 0.0f && state.mode == static_cast<int>(Mode::OneShot) && head.playing());
	}
};

OpsSampler& asOps(void* storage) { return *static_cast<OpsSampler*>(storage); }
const OpsSampler& asOps(const void* storage) { return *static_cast<const OpsSampler*>(storage); }


/// A PATCH'S POINTER, FOLLOWED: the sample if it is the same file; else silence, the pointer kept as it was, and why.
void follow(OpsSampler& ops, const SamplePointer& p) {
	ops.hasPointer = true;
	ops.pointer = p;
	const std::string root = sampleRoot();
	const std::string where = resolvePointer(p, root);
	ops.sessionOnly = documentPortalId(where).has_value(); // a patch that stored a portal path: it reads now, and the note says for how long
	if (where.empty()) {
		ops.status = LoadError::BadPath;
		ops.outside = false;
		ops.slot.post(makeSampleData(nullptr, {}));
		return;
	}
	Taken t = readRecalled(where, p, &ops.failure); // the host's path, then the portal's for it, before the line says "Not loaded"
	ops.status = t.error;
	ops.outside = t.error == LoadError::Ok && !isUnderRoot(where, root);
	ops.slot.post(makeSampleData(t.error == LoadError::Ok ? std::move(t.buffers) : nullptr, displayName(where)));
}

} // namespace

LoadResult loadFile(void* storage, const std::string& path) {
	OpsSampler& ops = asOps(storage);
	Taken t = readSample(path, nullptr);
	if (t.error != LoadError::Ok) {
		ops.failure = notLoadedLine(reasonText(t.error), path); // the sample that was there stays, and the line says what was handed over
		return LoadResult { false, reasonText(t.error) };
	}
	const std::string root = sampleRoot();
	// A PORTAL DOCUMENT IS REMEMBERED BY THE HOST'S OWN PATH, when the portal says it; else by the portal path, said to be for this session only.
	const PointerPlace place = pointerPlaceFor(path, t.facts.resolved);
	ops.hasPointer = true;
	ops.pointer = pointerFor(place.path, t.facts.bytes, t.hash, root);
	ops.status = LoadError::Ok;
	ops.outside = !isUnderRoot(place.path, root);
	ops.sessionOnly = !place.survives;
	ops.failure.clear();
	forgetUnreachableRecalls(); // a file just picked may be one the portal now holds for a recalled pointer
	ops.slot.post(makeSampleData(std::move(t.buffers), displayName(t.facts.resolved)));
	return LoadResult { true, {} };
}

void clearSample(void* storage) {
	OpsSampler& ops = asOps(storage);
	ops.hasPointer = false;
	ops.pointer = {};
	ops.status = LoadError::Ok;
	ops.outside = false;
	ops.sessionOnly = false;
	ops.failure.clear();
	ops.slot.post(makeSampleData(nullptr, {}));
}

std::string loadFailure(const void* storage) { return asOps(storage).failure; }

void noteLoadFailure(void* storage, const std::string& line) { asOps(storage).failure = line; }

std::string sampleName(const void* storage) {
	const OpsSampler& ops = asOps(storage);
	if (!ops.hasPointer) {
		return {};
	}
	return displayName(ops.pointer.path);
}

bool hasPointer(const void* storage) { return asOps(storage).hasPointer; }

bool hasSample(const void* storage) { return asOps(storage).slot.current() != nullptr; }

std::string unavailableReason(const void* storage) {
	const OpsSampler& ops = asOps(storage);
	return ops.hasPointer ? std::string(reasonText(ops.status)) : std::string();
}

std::string locationNote(const void* storage) {
	const OpsSampler& ops = asOps(storage);
	std::string note = ops.outside ? std::string("outside the sample folder") : std::string();
	if (ops.hasPointer && ops.sessionOnly) {
		note += (note.empty() ? "" : "; ") + std::string(kSessionOnlyNote);
	}
	return note;
}

std::vector<float> samplePeaks(const void* storage) {
	const SampleData* d = asOps(storage).slot.current();
	return d != nullptr ? d->buffers->peaks : std::vector<float> {};
}

size_t sampleFrames(const void* storage) {
	const SampleData* d = asOps(storage).slot.current();
	return d != nullptr ? d->buffers->frames : 0;
}

double sampleRate(const void* storage) {
	const SampleData* d = asOps(storage).slot.current();
	return d != nullptr ? d->buffers->rate : 0.0;
}

uint64_t sampleSerial(const void* storage) {
	const SampleData* d = asOps(storage).slot.current();
	return d != nullptr ? d->serial : 0;
}

void collect(void* storage) noexcept { asOps(storage).slot.collect(); }

HeadReading headForTest(const void* storage) noexcept {
	const OpsSampler& ops = asOps(storage);
	return HeadReading { ops.head.playing(), ops.head.running(), ops.head.position(), ops.head.levelForTest(), ops.head.bandForTest(),
		                 ops.head.wrapsForTest(), ops.serial, ops.lastStep };
}

uint64_t adoptedSerialForTest(const void* storage) noexcept { return asOps(storage).serial; }

const device::AudioOps kAudioOps {
    .stateBytes = sizeof(OpsSampler),
    .stateAlign = alignof(OpsSampler),
    .construct = [](void* storage) { new (storage) OpsSampler(); },
    .destruct = [](void* storage) { asOps(storage).~OpsSampler(); },
    .prepare =
        [](void* storage, double sampleRate, int) {
	        OpsSampler& ops = asOps(storage);
	        warmSincBank(); // built here on the message thread, never lazily on the audio thread
	        ops.hostRate = std::max(sampleRate, 1.0);
	        ops.head.prepare(ops.hostRate);
	        ops.head.stop();
	        ops.startPending = true;
        },
    // AS IF JUST SWITCHED ON: a voice instance is reset at every note, so its head starts with it.
    .reset =
        [](void* storage) {
	        OpsSampler& ops = asOps(storage);
	        ops.head.stop();
	        ops.swapFade = 0;
	        ops.startPending = true;
	        ops.lastGate = false;
        },
    .setFields =
        [](void* storage, const float* fields, size_t fieldsPresent) {
	        Row row {};
	        const size_t take = std::min(fieldsPresent, row.size());
	        for (size_t i = 0; i < take; ++i) {
		        row[i] = fields[i];
	        }
	        asOps(storage).state = stateOf(row, take);
        },
    // THE NOTE'S PITCH (glide and bend folded in), read every render. A new gate restarts the head.
    .setNoteContext =
        [](void* storage, const device::NoteContext& note) {
	        OpsSampler& ops = asOps(storage);
	        ops.notePitch = note.pitchSemitones;
	        ops.gate = note.gate;
	        // A GATE RISING after a block that saw it fall is a new note: on the bus the one head restarts, and a VOICE instance that a voice manager's own road re-struck (a legato or mono move onto a voice whose key was up reaches no `reset`) restarts its read,
	        // which would otherwise run on, or stay run off, until the voice's envelope had ended and a fresh voice took the next note. A fresh voice meets it already pending (`reset`).
	        if (note.gate && !ops.lastGate) {
		        ops.startPending = true;
	        }
	        ops.lastGate = note.gate;
        },
    .processStereo = [](void* storage, float* left, float* right, int frames) { asOps(storage).process(left, right, frames); },
    // NO MONO ROAD: a stereo file's two ears are not one channel, and a host holding a mono buffer hands a device without one two channels instead.
    .processMono = nullptr,
    .windowedControls = {},
    .setFieldWindows = nullptr,
    // ON THE BUS (Poly off) IT HOLDS SOUND WHILE ITS HEAD PLAYS — a loop held, a one-shot running on. A voice instance ends
    // with its voice, so this is asked of the bus instance only.
    .holdsTail =
        [](const void* storage) {
	        const OpsSampler& ops = asOps(storage);
	        return ops.swapFade > 0 || (ops.state.enabled && ops.state.level > 0.0f && ops.head.playing());
        },
    .setSidechain = nullptr,
    // A VOICE READS ITS BUS INSTANCE'S SAMPLE, at the drain, after the bus adopted (`beginSharedBlock`).
    .pullHandBlocks =
        [](void* storage, const void* source) {
	        OpsSampler& ops = asOps(storage);
	        const OpsSampler& bus = *static_cast<const OpsSampler*>(source);
	        ops.take(bus.slot.running());
        },
    .setVoice = [](void* storage, size_t) { asOps(storage).isVoice = true; },
    // THE BUS INSTANCE, WHILE ITS VOICES RUN: the one place a new sample is adopted, before any voice reads it this block.
    .beginSharedBlock =
        [](void* storage, const float*, size_t, int) {
	        OpsSampler& ops = asOps(storage);
	        ops.slot.adopt();
	        ops.take(ops.slot.running());
	        ops.sharedThisBlock = true;
        },
    // THE MESSAGE THREAD'S BEAT: what the audio thread retired is freed here (and at the next post).
    .service = [](void* storage) { asOps(storage).slot.collect(); },
    // A ONE-SHOT STILL RUNNING HOLDS ITS VOICE PAST THE KEY; a gated head ends as the host's edge says.
    .voicePlaying = [](const void* storage, size_t) { return asOps(storage).isVoice && asOps(storage).oneShotPlaying(); },
};

const device::BodyOps kBodyOps {
    // THE POINTER, OR NOTHING: a device with no sample writes no body.
    .saveState =
        [](const void* storage, const device::ByteSink& sink) {
	        const OpsSampler& ops = asOps(storage);
	        if (!ops.hasPointer) {
		        return true;
	        }
	        const std::vector<uint8_t> body = encodePointer(true, ops.pointer);
	        sink(body.data(), body.size());
	        return true;
        },
    // A BODY THAT PARSES IS TAKEN, whatever the file turns out to be: a missing or different file leaves the device silent
    // with its pointer kept, so the next save writes the same pointer. Only bytes this build cannot read are refused.
    .loadState =
        [](void* storage, const uint8_t* data, size_t bytes) {
	        OpsSampler& ops = asOps(storage);
	        if (bytes == 0) {
		        clearSample(storage);
		        return true;
	        }
	        bool has = false;
	        SamplePointer p;
	        if (!decodePointer(data, bytes, has, p)) {
		        return false;
	        }
	        if (!has) {
		        clearSample(storage);
		        return true;
	        }
	        follow(ops, p);
	        return true;
        },
    .maxBodyBytes = kMaxBodyBytes,
};

} // namespace feathers::fx::sampler
