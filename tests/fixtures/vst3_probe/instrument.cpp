/*
 * Copyright © 2026 Owlet Records
 *
 * This file is part of Feathers.
 *
 * Feathers is free software: you can redistribute it and/or modify it under the terms of the GNU
 * General Public License as published by the Free Software Foundation,
 * either version 3 of the License, or (at your option) any later version.
 *
 * Feathers is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 * without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with Feathers. If not, see
 * <https://www.gnu.org/licenses/>.
 */

// A VST3 INSTRUMENT, built from the SDK's own classes, for the guest's note road (the cases in test_vst3_guest.cpp): ONE component that is also its controller (the SDK's single-component class, so
// only that header is included), NO audio input, one event input bus, one stereo output. It records what its event list held (counts, the last of each kind, the order, the largest offset) and plays
// what it was told, sample-accurately: while a note is held the output is 0.25 x the note's velocity x 2 x Level, per held note, summed; a note's start and end take effect at their sample offsets.
#include "base/source/fstreamer.h"
#include "public.sdk/source/main/pluginfactory.h"
#include "public.sdk/source/vst/vstsinglecomponenteffect.h"
#include "pluginterfaces/base/ustring.h"
#include "pluginterfaces/vst/ivstevents.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

#if defined(_WIN32)
#define PROBE_EXPORT extern "C" __declspec(dllexport)
#else
#define PROBE_EXPORT extern "C" __attribute__((visibility("default")))
#endif

using namespace Steinberg;
using namespace Steinberg::Vst;

// PROBE_NO_CATEGORY: only a style word ("Synth"), no "Instrument": a host has to decide it by its buses
#if defined(PROBE_NO_CATEGORY)
#define PROBE_SUBCATEGORIES "Synth"
#else
#define PROBE_SUBCATEGORIES "Instrument|Synth"
#endif

namespace {
enum : ParamID { kLevel = 1 };
const FUID kInstrumentUid(0x7A3F9B41, 0x2C4D4E55, 0x91A7B0C3, 0x5E6F7081);

struct NoteReport {
	uint32_t blocks, ons, offs, exprs, unsorted;
	int32_t numInputs, numSamples, held;
	int32_t lastOnPitch, lastOnChannel, lastOnNoteId, lastOnOffset;
	float lastOnVelocity;
	int32_t lastOffPitch, lastOffChannel, lastOffNoteId, lastOffOffset;
	int32_t lastExprType, lastExprNoteId;
	double lastExprValue;
	int32_t maxOffset;
	int32_t eventsInBlock;
};
NoteReport gReport {};
} // namespace

PROBE_EXPORT void vst3_probe_note_report(NoteReport* out) { *out = gReport; }
PROBE_EXPORT void vst3_probe_note_reset() { gReport = NoteReport {}; }

class ProbeInstrument : public SingleComponentEffect {
public:
	static FUnknown* createInstance(void*) { return static_cast<IAudioProcessor*>(new ProbeInstrument()); }
	tresult PLUGIN_API initialize(FUnknown* context) SMTG_OVERRIDE {
		const tresult r = SingleComponentEffect::initialize(context);
		if (r == kResultOk) {
			addEventInput(STR16("Notes"), 1);
			addAudioOutput(STR16("Out"), SpeakerArr::kStereo);
			parameters.addParameter(STR16("Level"), nullptr, 0, 0.5, ParameterInfo::kCanAutomate, kLevel);
		}
		return r;
	}
	tresult PLUGIN_API setBusArrangements(SpeakerArrangement* in, int32 nIn, SpeakerArrangement* out, int32 nOut) SMTG_OVERRIDE {
		if (nIn == 0 && nOut == 1 && out[0] == SpeakerArr::kStereo) {
			return SingleComponentEffect::setBusArrangements(in, nIn, out, nOut);
		}
		return kResultFalse;
	}
	tresult PLUGIN_API setParamNormalized(ParamID id, ParamValue v) SMTG_OVERRIDE {
		if (id == kLevel) {
			level_ = v;
		}
		return SingleComponentEffect::setParamNormalized(id, v);
	}
	tresult PLUGIN_API setState(IBStream* s) SMTG_OVERRIDE {
		IBStreamer r(s, kLittleEndian);
		double v = 0.0;
		if (!r.readDouble(v)) {
			return kResultFalse;
		}
		setParamNormalized(kLevel, v);
		return kResultOk;
	}
	tresult PLUGIN_API getState(IBStream* s) SMTG_OVERRIDE {
		IBStreamer w(s, kLittleEndian);
		w.writeDouble(level_);
		return kResultOk;
	}
	tresult PLUGIN_API process(ProcessData& data) SMTG_OVERRIDE {
		if (data.inputParameterChanges != nullptr) {
			for (int32 i = 0; i < data.inputParameterChanges->getParameterCount(); ++i) {
				IParamValueQueue* q = data.inputParameterChanges->getParameterData(i);
				int32 off = 0;
				ParamValue v = 0.0;
				if (q != nullptr && q->getParameterId() == kLevel && q->getPointCount() > 0 && q->getPoint(q->getPointCount() - 1, off, v) == kResultTrue) {
					setParamNormalized(kLevel, v);
				}
			}
		}
		++gReport.blocks;
		gReport.numInputs = data.numInputs;
		gReport.numSamples = data.numSamples;
		const int32 count = data.inputEvents != nullptr ? data.inputEvents->getEventCount() : 0;
		gReport.eventsInBlock = count;
		AudioBusBuffers* out = data.numOutputs > 0 ? &data.outputs[0] : nullptr;
		int32 cursor = 0;
		auto fill = [&](int32 to) {
			if (out == nullptr) {
				return;
			}
			double sum = 0.0;
			for (const Note& n : held_) {
				sum += n.on ? static_cast<double>(n.velocity) : 0.0;
			}
			const auto level = static_cast<float>(0.25 * sum * 2.0 * level_);
			for (int32 c = 0; c < out->numChannels; ++c) {
				for (int32 i = cursor; i < to; ++i) {
					out->channelBuffers32[c][i] = level;
				}
			}
			cursor = std::max(cursor, to);
		};
		int32 previous = 0;
		for (int32 i = 0; i < count; ++i) {
			Event e {};
			data.inputEvents->getEvent(i, e);
			if (e.sampleOffset < previous) {
				++gReport.unsorted;
			}
			previous = e.sampleOffset;
			gReport.maxOffset = std::max(gReport.maxOffset, e.sampleOffset);
			fill(std::min(e.sampleOffset, data.numSamples));
			if (e.type == Event::kNoteOnEvent) {
				++gReport.ons;
				gReport.lastOnPitch = e.noteOn.pitch;
				gReport.lastOnChannel = e.noteOn.channel;
				gReport.lastOnNoteId = e.noteOn.noteId;
				gReport.lastOnOffset = e.sampleOffset;
				gReport.lastOnVelocity = e.noteOn.velocity;
				for (Note& n : held_) {
					if (!n.on) {
						n = Note {true, e.noteOn.noteId, e.noteOn.pitch, e.noteOn.channel, e.noteOn.velocity};
						break;
					}
				}
			} else if (e.type == Event::kNoteOffEvent) {
				++gReport.offs;
				gReport.lastOffPitch = e.noteOff.pitch;
				gReport.lastOffChannel = e.noteOff.channel;
				gReport.lastOffNoteId = e.noteOff.noteId;
				gReport.lastOffOffset = e.sampleOffset;
				for (Note& n : held_) {
					if (n.on && (e.noteOff.noteId >= 0 ? n.id == e.noteOff.noteId : (n.pitch == e.noteOff.pitch && n.channel == e.noteOff.channel))) {
						n.on = false;
						break;
					}
				}
			} else if (e.type == Event::kNoteExpressionValueEvent) {
				++gReport.exprs;
				gReport.lastExprType = static_cast<int32_t>(e.noteExpressionValue.typeId);
				gReport.lastExprNoteId = e.noteExpressionValue.noteId;
				gReport.lastExprValue = e.noteExpressionValue.value;
			}
		}
		fill(data.numSamples);
		int32 heldNow = 0;
		for (const Note& n : held_) {
			heldNow += n.on ? 1 : 0;
		}
		gReport.held = heldNow;
		if (out != nullptr) {
			out->silenceFlags = 0;
		}
		return kResultOk;
	}

private:
	struct Note {
		bool on = false;
		int32 id = -1;
		int16 pitch = 0, channel = 0;
		float velocity = 0.0f;
	};
	Note held_[16] {};
	double level_ = 0.5;
};

BEGIN_FACTORY_DEF("Feathers Test", "https://example.invalid", "mailto:nobody@example.invalid")
DEF_CLASS2(INLINE_UID_FROM_FUID(kInstrumentUid), PClassInfo::kManyInstances, kVstAudioEffectClass, "Vst3 Probe Instrument", Vst::kDistributable, PROBE_SUBCATEGORIES, "1.0.0", kVstVersionString, ProbeInstrument::createInstance)
END_FACTORY
