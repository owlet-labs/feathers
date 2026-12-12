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

// A VST3 FIXTURE FOR tests/test_vst3_guest.cpp, built from the SDK's own classes and nothing of Feathers. A stereo effect with
// three parameters (Gain 0..1 -> x0..x2, Mode with three steps: pass, invert, mute, and a read-only Meter that carries the block's peak out through the output parameter queue), a state in two parts, and an exported hook that
// makes its controller do what a plugin's own editor does (begin, perform, end an edit) so the host side of that road can be driven without a window.

#include "base/source/fstreamer.h"
#include "public.sdk/source/main/pluginfactory.h"
#include "public.sdk/source/vst/vstaudioeffect.h"
#include "public.sdk/source/vst/vsteditcontroller.h"
#include "pluginterfaces/base/ustring.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

using namespace Steinberg;
using namespace Steinberg::Vst;

class ProbeController;
namespace {
enum : ParamID { kGain = 10, kMode = 11, kMeter = 12 };
const FUID kProcessorUid(0x7A3F9B11, 0x2C4D4E55, 0x91A7B0C3, 0x5E6F7081);
const FUID kControllerUid(0x7A3F9B12, 0x2C4D4E55, 0x91A7B0C3, 0x5E6F7082);

ProbeController* gController = nullptr;
} // namespace

class ProbeProcessor : public AudioEffect {
public:
	ProbeProcessor() { setControllerClass(kControllerUid); }
	static FUnknown* createInstance(void*) { return static_cast<IAudioProcessor*>(new ProbeProcessor()); }
	tresult PLUGIN_API initialize(FUnknown* context) SMTG_OVERRIDE {
		const tresult r = AudioEffect::initialize(context);
		if (r == kResultOk) {
			addAudioInput(STR16("In"), SpeakerArr::kStereo);
			addAudioOutput(STR16("Out"), SpeakerArr::kStereo);
		}
		return r;
	}
	tresult PLUGIN_API setBusArrangements(SpeakerArrangement* in, int32 nIn, SpeakerArrangement* out, int32 nOut) SMTG_OVERRIDE {
		if (nIn == 1 && nOut == 1 && in[0] == SpeakerArr::kStereo && out[0] == SpeakerArr::kStereo) {
			return AudioEffect::setBusArrangements(in, nIn, out, nOut);
		}
		return kResultFalse;
	}
	tresult PLUGIN_API setupProcessing(ProcessSetup& s) SMTG_OVERRIDE {
		rate_ = s.sampleRate;
		return AudioEffect::setupProcessing(s);
	}
	tresult PLUGIN_API process(ProcessData& data) SMTG_OVERRIDE {
		if (data.inputParameterChanges != nullptr) {
			for (int32 i = 0; i < data.inputParameterChanges->getParameterCount(); ++i) {
				IParamValueQueue* q = data.inputParameterChanges->getParameterData(i);
				int32 off = 0;
				ParamValue v = 0.0;
				if (q != nullptr && q->getPointCount() > 0 && q->getPoint(q->getPointCount() - 1, off, v) == kResultTrue) {
					if (q->getParameterId() == kGain) {
						gain_ = v;
					} else if (q->getParameterId() == kMode) {
						mode_ = static_cast<int>(std::lround(v * 2.0));
					}
				}
			}
		}
		float peak = 0.0f;
		if (data.numSamples > 0 && data.numInputs > 0 && data.numOutputs > 0) {
			const float g = static_cast<float>(gain_ * 2.0) * (mode_ == 1 ? -1.0f : mode_ == 2 ? 0.0f : 1.0f);
			for (int32 c = 0; c < 2; ++c) {
				const float* in = data.inputs[0].channelBuffers32[c];
				float* out = data.outputs[0].channelBuffers32[c];
				for (int32 i = 0; i < data.numSamples; ++i) {
					out[i] = in[i] * g;
					peak = std::max(peak, std::fabs(out[i]));
				}
			}
		}
		if (data.outputParameterChanges != nullptr && data.numSamples > 0) {
			int32 idx = 0;
			if (IParamValueQueue* q = data.outputParameterChanges->addParameterData(kMeter, idx)) {
				q->addPoint(0, std::min(1.0f, peak), idx);
			}
		}
		return kResultOk;
	}
	tresult PLUGIN_API setState(IBStream* s) SMTG_OVERRIDE {
		IBStreamer r(s, kLittleEndian);
		double g = 0.0;
		int32 m = 0;
		if (!r.readDouble(g) || !r.readInt32(m)) {
			return kResultFalse;
		}
		gain_ = g;
		mode_ = m;
		return kResultOk;
	}
	tresult PLUGIN_API getState(IBStream* s) SMTG_OVERRIDE {
		IBStreamer w(s, kLittleEndian);
		w.writeDouble(gain_);
		w.writeInt32(mode_);
		return kResultOk;
	}
	uint32 PLUGIN_API getLatencySamples() SMTG_OVERRIDE { return 5; }
	uint32 PLUGIN_API getTailSamples() SMTG_OVERRIDE { return 0; }

private:
	double gain_ = 0.5;
	int mode_ = 0;
	double rate_ = 0.0;
};

class ProbeController : public EditController {
public:
	static FUnknown* createInstance(void*) { return static_cast<IEditController*>(new ProbeController()); }
	tresult PLUGIN_API initialize(FUnknown* context) SMTG_OVERRIDE {
		const tresult r = EditController::initialize(context);
		if (r == kResultOk) {
			parameters.addParameter(STR16("Gain"), STR16("x"), 0, 0.5, ParameterInfo::kCanAutomate, kGain);
			parameters.addParameter(STR16("Mode"), nullptr, 2, 0.0, ParameterInfo::kCanAutomate | ParameterInfo::kIsList, kMode);
			parameters.addParameter(STR16("Meter"), nullptr, 0, 0.0, ParameterInfo::kIsReadOnly, kMeter);
			gController = this;
		}
		return r;
	}
	tresult PLUGIN_API terminate() SMTG_OVERRIDE {
		gController = nullptr;
		return EditController::terminate();
	}
	tresult PLUGIN_API setComponentState(IBStream* s) SMTG_OVERRIDE {
		IBStreamer r(s, kLittleEndian);
		double g = 0.0;
		int32 m = 0;
		if (!r.readDouble(g) || !r.readInt32(m)) {
			return kResultFalse;
		}
		setParamNormalized(kGain, g);
		setParamNormalized(kMode, m / 2.0);
		return kResultOk;
	}
	// the controller's own state: what the editor remembers that the processor does not (here a counter)
	tresult PLUGIN_API setState(IBStream* s) SMTG_OVERRIDE {
		IBStreamer r(s, kLittleEndian);
		return r.readInt32(editorMark_) ? kResultOk : kResultFalse;
	}
	tresult PLUGIN_API getState(IBStream* s) SMTG_OVERRIDE {
		IBStreamer w(s, kLittleEndian);
		w.writeInt32(editorMark_);
		return kResultOk;
	}
	tresult PLUGIN_API getParamStringByValue(ParamID id, ParamValue v, String128 text) SMTG_OVERRIDE {
		if (id == kGain) {
			char buf[32];
			std::snprintf(buf, sizeof buf, "x%.2f", v * 2.0);
			UString(text, 128).fromAscii(buf);
			return kResultTrue;
		}
		return EditController::getParamStringByValue(id, v, text);
	}
	void edit(ParamID id, ParamValue v) {
		++editorMark_;
		if (componentHandler != nullptr) {
			componentHandler->beginEdit(id);
			setParamNormalized(id, v);
			componentHandler->performEdit(id, v);
			componentHandler->endEdit(id);
		}
	}
	void restart(int32 flags) {
		if (componentHandler != nullptr) {
			componentHandler->restartComponent(flags);
		}
	}

private:
	int32 editorMark_ = 41;
};

extern "C" {
// the hooks the test finds by name (dlsym): what the plugin's own editor does to its host
__attribute__((visibility("default"))) bool vst3_probe_edit(unsigned id, double v) {
	if (gController == nullptr) {
		return false;
	}
	gController->edit(id, v);
	return true;
}
__attribute__((visibility("default"))) bool vst3_probe_restart(int flags) {
	if (gController == nullptr) {
		return false;
	}
	gController->restart(flags);
	return true;
}
}

BEGIN_FACTORY_DEF("Feathers Test", "https://example.invalid", "mailto:nobody@example.invalid")
DEF_CLASS2(INLINE_UID_FROM_FUID(kProcessorUid), PClassInfo::kManyInstances, kVstAudioEffectClass, "Vst3 Probe", Vst::kDistributable, "Fx", "1.0.0", kVstVersionString, ProbeProcessor::createInstance)
DEF_CLASS2(INLINE_UID_FROM_FUID(kControllerUid), PClassInfo::kManyInstances, kVstComponentControllerClass, "Vst3 Probe Controller", 0, "", "1.0.0", kVstVersionString, ProbeController::createInstance)
END_FACTORY
