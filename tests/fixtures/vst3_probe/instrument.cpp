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
#include "pluginterfaces/vst/ivstmidicontrollers.h"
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
enum : ParamID { kLevel = 1, kMod = 2, kSustain = 3, kBend = 4, kPressure = 5, kProgram = 6, kMod2 = 7 };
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

// WHAT THE PLUGIN'S PARAMETER QUEUES AND EVENTS CARRIED OF THE HOST'S CONTROLLERS (its IMidiMapping: channel 0 maps CC 1 to Mod, CC 64 to Sustain, pressure to Pressure and the bend to Bend; channel 1 maps CC 1 to Mod2; bus 1 maps
// nothing; the program parameter is flagged kIsProgramChange and mapped by nothing). Every point of every queue is logged in the order it arrived.
struct CtlPointRec {
	uint32_t id;
	int32_t offset;
	double value;
};
struct CtlReport {
	uint32_t blocks, points, polyPressures, legacyOutTried, legacyOutTaken, outputEventsNull, logged;
	int32_t polyNoteId, polyPitch, polyChannel, polyOffset;
	double polyValue;
	CtlPointRec log[48];
};
CtlReport gCtl {};
} // namespace

PROBE_EXPORT void vst3_probe_note_report(NoteReport* out) { *out = gReport; }
PROBE_EXPORT void vst3_probe_note_reset() { gReport = NoteReport {}; gCtl = CtlReport {}; }
PROBE_EXPORT void vst3_probe_ctl_report(CtlReport* out) { *out = gCtl; }

class ProbeInstrument : public SingleComponentEffect, public IMidiMapping {
public:
	static FUnknown* createInstance(void*) { return static_cast<IAudioProcessor*>(new ProbeInstrument()); }
	OBJ_METHODS(ProbeInstrument, SingleComponentEffect)
	DEFINE_INTERFACES
	DEF_INTERFACE(IMidiMapping)
	END_DEFINE_INTERFACES(SingleComponentEffect)
	REFCOUNT_METHODS(SingleComponentEffect)
	tresult PLUGIN_API getMidiControllerAssignment(int32 bus, int16 channel, CtrlNumber number, ParamID& id) SMTG_OVERRIDE {
		if (bus != 0) {
			return kResultFalse;
		}
		if (channel == 0) {
			switch (number) {
			case 1: id = kMod; return kResultTrue;
			case 64: id = kSustain; return kResultTrue;
			case kAfterTouch: id = kPressure; return kResultTrue;
			case kPitchBend: id = kBend; return kResultTrue;
			default: break;
			}
		}
		if (channel == 1 && number == 1) {
			id = kMod2;
			return kResultTrue;
		}
		return kResultFalse;
	}
	tresult PLUGIN_API initialize(FUnknown* context) SMTG_OVERRIDE {
		const tresult r = SingleComponentEffect::initialize(context);
		if (r == kResultOk) {
			addEventInput(STR16("Notes"), 1);
			addAudioOutput(STR16("Out"), SpeakerArr::kStereo);
			parameters.addParameter(STR16("Level"), nullptr, 0, 0.5, ParameterInfo::kCanAutomate, kLevel);
			parameters.addParameter(STR16("Mod"), nullptr, 0, 0.0, ParameterInfo::kCanAutomate, kMod);
			parameters.addParameter(STR16("Sustain"), nullptr, 1, 0.0, ParameterInfo::kCanAutomate, kSustain);
			parameters.addParameter(STR16("Bend"), nullptr, 0, 0.5, ParameterInfo::kCanAutomate, kBend);
			parameters.addParameter(STR16("Pressure"), nullptr, 0, 0.0, ParameterInfo::kCanAutomate, kPressure);
			parameters.addParameter(STR16("Program"), nullptr, 8, 0.0, ParameterInfo::kCanAutomate | ParameterInfo::kIsProgramChange, kProgram);
			parameters.addParameter(STR16("Mod2"), nullptr, 0, 0.0, ParameterInfo::kCanAutomate, kMod2);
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
		if (id == kSustain) {
			sustain_ = v >= 0.5;
			if (!sustain_) {
				for (Note& n : held_) {
					n.sustained = false;
				}
			}
		}
		if (id == kBend) {
			bend_ = v;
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
				if (q == nullptr) {
					continue;
				}
				for (int32 k = 0; k < q->getPointCount(); ++k) {
					if (q->getPoint(k, off, v) == kResultTrue && q->getParameterId() != kLevel) {
						++gCtl.points;
						if (gCtl.logged < 48) {
							gCtl.log[gCtl.logged++] = CtlPointRec {q->getParameterId(), off, v};
						}
					}
				}
				if (q->getPointCount() > 0 && q->getPoint(q->getPointCount() - 1, off, v) == kResultTrue) {
					setParamNormalized(q->getParameterId(), v); // the last point of a block is what holds (the fixture is not sample-accurate: the log is)
				}
			}
		}
		++gReport.blocks;
		++gCtl.blocks;
		if (data.outputEvents == nullptr) {
			++gCtl.outputEventsNull;
		} else {
			// a plugin that writes the legacy CC output: the host answers no, and must not act on it
			Event legacy {};
			legacy.type = Event::kLegacyMIDICCOutEvent;
			legacy.midiCCOut.controlNumber = 1;
			legacy.midiCCOut.channel = 0;
			legacy.midiCCOut.value = 99;
			++gCtl.legacyOutTried;
			if (data.outputEvents->addEvent(legacy) == kResultTrue) {
				++gCtl.legacyOutTaken;
			}
		}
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
				sum += n.on || n.sustained ? static_cast<double>(n.velocity) : 0.0;
			}
			const auto level = static_cast<float>(0.25 * sum * 2.0 * level_ * (0.5 + bend_));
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
						n = Note {true, false, e.noteOn.noteId, e.noteOn.pitch, e.noteOn.channel, e.noteOn.velocity};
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
						n.sustained = sustain_; // a note let go while the pedal is down rings on until it is let up
						break;
					}
				}
			} else if (e.type == Event::kPolyPressureEvent) {
				++gCtl.polyPressures;
				gCtl.polyNoteId = e.polyPressure.noteId;
				gCtl.polyPitch = e.polyPressure.pitch;
				gCtl.polyChannel = e.polyPressure.channel;
				gCtl.polyOffset = e.sampleOffset;
				gCtl.polyValue = e.polyPressure.pressure;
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
		bool sustained = false;
		int32 id = -1;
		int16 pitch = 0, channel = 0;
		float velocity = 0.0f;
	};
	Note held_[16] {};
	double level_ = 0.5;
	double bend_ = 0.5;
	bool sustain_ = false;
};

BEGIN_FACTORY_DEF("Feathers Test", "https://example.invalid", "mailto:nobody@example.invalid")
DEF_CLASS2(INLINE_UID_FROM_FUID(kInstrumentUid), PClassInfo::kManyInstances, kVstAudioEffectClass, "Vst3 Probe Instrument", Vst::kDistributable, PROBE_SUBCATEGORIES, "1.0.0", kVstVersionString, ProbeInstrument::createInstance)
END_FACTORY
