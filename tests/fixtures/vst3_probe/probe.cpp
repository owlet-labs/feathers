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
// three parameters (Gain 0..1 -> x0..x2, Mode with three steps: pass, invert, mute, and a read-only Meter that carries the block's peak out through the output parameter queue), a state in two parts, and exported hooks that
// make its controller do what a plugin's own editor does (begin, perform, end an edit; ask for a restart; rename a parameter) so the host side of those roads can be driven without a window. Mute leaves the output buffers untouched
// and says so by the silence flags, which a host must honour. The same source builds two plugins: the stereo processor with its own controller (the default) and one with a MONO main bus (PROBE_MONO).

#include "base/source/fstreamer.h"
#include "public.sdk/source/main/pluginfactory.h"
// THE SDK'S SINGLE-COMPONENT CLASS RENAMES EditController::setState/getState to setEditorState/getEditorState (a macro around its own include of vsteditcontroller.h): a translation unit that has
// included vsteditcontroller.h first sees another EditController than the one the library was built with, and its object's vtable is wrong. So the two kinds of plugin include different headers, never both.
#if defined(PROBE_SINGLE)
#include "public.sdk/source/vst/vstsinglecomponenteffect.h"
#else
#include "public.sdk/source/vst/vstaudioeffect.h"
#include "public.sdk/source/vst/vsteditcontroller.h"
#endif
#include "pluginterfaces/base/ustring.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "pluginterfaces/vst/ivstprocesscontext.h"
#include "pluginterfaces/gui/iplugview.h"
#include "pluginterfaces/gui/iplugviewcontentscalesupport.h"
#if defined(__linux__)
#include <dlfcn.h>
#include <unistd.h>
#endif

#include "guest/param_mod_display_vst3.h"
#include "native_view.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <atomic>
#include <memory>

#if defined(_WIN32)
#define PROBE_EXPORT extern "C" __declspec(dllexport)
#else
#define PROBE_EXPORT extern "C" __attribute__((visibility("default")))
#endif

// PROBE_NO_CATEGORY: the factory lists the class with no "Fx" and no "Instrument": a host has to decide it by its buses
#if defined(PROBE_NO_CATEGORY)
#define PROBE_SUBCATEGORIES ""
#else
#define PROBE_SUBCATEGORIES "Fx"
#endif
#if defined(PROBE_MONO)
#define PROBE_MAIN_ARRANGEMENT SpeakerArr::kMono
#else
#define PROBE_MAIN_ARRANGEMENT SpeakerArr::kStereo
#endif

using namespace Steinberg;
using namespace Steinberg::Vst;

// ---- THE OPT-IN TABLE, ASKED FOR THE WAY A NATIVE VST3 PLUGIN WOULD (DRAFT / ALPHA): through the guest header's own helper (optin_param_mod_display_from_vst3), on the host context given to initialize (the component's and the
// controller's) and on the editor's frame. What comes back is the host's v1 table; the id the helper asks is the guest header's one definition.
namespace optin_probe {
const uint8_t kIid[16] = OPTIN_VST3_PARAM_MOD_DISPLAY_IID_BYTES; // the guest header's one definition
struct Slot {
	optin_pmd_vst3_ref ref {}; // the reference the guest helper took, kept while the table is used
	std::atomic<const optin_host_param_mod_display*> table {nullptr};
	std::atomic<int> asked {0}, found {0}, wrongFound {0};
};
Slot gSlot[3]; // 0 the component's context, 1 the controller's context, 2 the editor's frame
void drop(int which) {
	Slot& s = gSlot[which];
	s.table.store(nullptr);
	optin_pmd_vst3_release(&s.ref);
}
void ask(int which, FUnknown* from) {
	Slot& s = gSlot[which];
	++s.asked;
	if (from == nullptr) {
		return;
	}
	// an id one bit off: nothing answers it (asked through the plain-C view of FUnknown, as the guest helper does)
	uint8_t wrong[16];
	std::copy(kIid, kIid + 16, wrong);
	wrong[15] = static_cast<uint8_t>(wrong[15] ^ 1);
	void* w = nullptr;
	auto* unknown = reinterpret_cast<optin_vst3_unknown*>(from);
	if (unknown->vtbl->query_interface(from, wrong, &w) == 0 && w != nullptr) {
		++s.wrongFound;
		static_cast<FUnknown*>(w)->release();
	}
	drop(which);
	if (const optin_host_param_mod_display* t = optin_param_mod_display_from_vst3(from, &s.ref)) {
		++s.found;
		s.table.store(t);
	}
}
const optin_host_param_mod_display* table(int which) { return which >= 0 && which < 3 ? gSlot[which].table.load() : nullptr; }
bool covers(const optin_host_param_mod_display* t, size_t offset) { return t != nullptr && offset + sizeof(void*) <= t->size; }
} // namespace optin_probe

// A VALUE THE PROCESSOR TELLS THE HOST ITS GAIN NOW IS (what a plugin whose controller learns its values only from the processor does): written to the output queue by the next block, once. Negative: none.
std::atomic<double> gAnnounceGain {-1.0};

class ProbeEdits; // what the hooks reach: a controller (or the single component) that can call its handler
namespace {
/// WHAT THE LAST `setupProcessing` WAS TOLD, and how often it was called, process-wide (`vst3_probe_setup`): a case reads that a guest was set up at
/// the host's new rate and block, as the CLAP probe's report says of its `activate`.
std::atomic<double> gSetupRate { 0.0 };
std::atomic<int32_t> gSetupMaxFrames { 0 };
std::atomic<uint32_t> gSetupCount { 0 };
/// AND EACH INSTANCE'S OWN LAST SETUP (`vst3_probe_setups`), keyed by the processor, since the last `vst3_probe_setups_reset`: so a case tells "both
/// guests set up again" from "one guest set up twice". Main thread (setupProcessing is), a few instances at most.
struct InstanceSetup {
	const void* who = nullptr;
	double rate = 0.0;
	int32_t maxFrames = 0;
	uint32_t count = 0;
};
constexpr size_t kSetupInstances = 8;
InstanceSetup gSetups[kSetupInstances];
enum : ParamID { kGain = 10, kMode = 11, kMeter = 12, kBypass = 13, kProgram = 14, kBar = 15, kTempo = 16, kPoints = 17, kSecond = 18, kSecondAt = 19 };
#if defined(PROBE_MONO)
const FUID kProcessorUid(0x7A3F9B21, 0x2C4D4E55, 0x91A7B0C3, 0x5E6F7081);
const FUID kControllerUid(0x7A3F9B22, 0x2C4D4E55, 0x91A7B0C3, 0x5E6F7082);
#else
#if defined(PROBE_SINGLE)
const FUID kProcessorUid(0x7A3F9B31, 0x2C4D4E55, 0x91A7B0C3, 0x5E6F7081);
#else
const FUID kProcessorUid(0x7A3F9B11, 0x2C4D4E55, 0x91A7B0C3, 0x5E6F7081);
const FUID kControllerUid(0x7A3F9B12, 0x2C4D4E55, 0x91A7B0C3, 0x5E6F7082);
#endif
#endif

// what the plugin does with its audio and its parameters, the same in each of the three
struct Core {
	double gain = 0.5;
	int mode = 0;
	// how the Gain queue arrived in the last block: its points, and the second one (value and sample offset), handed back through output parameters
	int points = 0;
	double second = 0.0;
	int secondAt = 0;
	void readChanges(IParameterChanges* changes) {
		if (changes == nullptr) {
			return;
		}
		for (int32 i = 0; i < changes->getParameterCount(); ++i) {
			IParamValueQueue* q = changes->getParameterData(i);
			int32 off = 0;
			ParamValue v = 0.0;
			if (q != nullptr && q->getPointCount() > 0 && q->getPoint(q->getPointCount() - 1, off, v) == kResultTrue) {
				if (q->getParameterId() == kGain) {
					gain = v;
					points = q->getPointCount();
					second = 0.0;
					secondAt = 0;
					if (points > 1) {
						q->getPoint(1, secondAt, second);
					}
				} else if (q->getParameterId() == kMode) {
					mode = static_cast<int>(std::lround(v * 2.0));
				}
			}
		}
	}
	void process(ProcessData& data) {
		readChanges(data.inputParameterChanges);
		float peak = 0.0f;
		if (data.numSamples > 0 && data.numInputs > 0 && data.numOutputs > 0) {
			AudioBusBuffers& in = data.inputs[0];
			AudioBusBuffers& out = data.outputs[0];
			if (mode == 2) {
				out.silenceFlags = (1ull << out.numChannels) - 1; // muted: the buffers are NOT written, the flags say there is nothing in them
			} else {
				const float g = static_cast<float>(gain * 2.0) * (mode == 1 ? -1.0f : 1.0f);
				for (int32 c = 0; c < out.numChannels; ++c) {
					const float* src = in.channelBuffers32[std::min(c, in.numChannels - 1)];
					float* dst = out.channelBuffers32[c];
					for (int32 i = 0; i < data.numSamples; ++i) {
						dst[i] = src[i] * g;
						peak = std::max(peak, std::fabs(dst[i]));
					}
				}
				out.silenceFlags = 0;
			}
		}
		if (data.outputParameterChanges != nullptr && data.numSamples > 0) {
			int32 idx = 0;
			if (IParamValueQueue* q = data.outputParameterChanges->addParameterData(kMeter, idx)) {
				q->addPoint(0, std::min(1.0f, peak), idx);
			}
			// what the host said of its transport, handed back: the bar's start in quarter notes over 64, the tempo over 512 (0 when the host did not say)
			const ProcessContext* c = data.processContext;
			const bool bar = c != nullptr && (c->state & ProcessContext::kBarPositionValid) != 0;
			const bool tempo = c != nullptr && (c->state & ProcessContext::kTempoValid) != 0;
			if (IParamValueQueue* q = data.outputParameterChanges->addParameterData(kBar, idx)) {
				q->addPoint(0, bar ? std::clamp(c->barPositionMusic / 64.0, 0.0, 1.0) : 0.0, idx);
			}
			if (IParamValueQueue* q = data.outputParameterChanges->addParameterData(kTempo, idx)) {
				q->addPoint(0, tempo ? std::clamp(c->tempo / 512.0, 0.0, 1.0) : 0.0, idx);
			}
			if (IParamValueQueue* q = data.outputParameterChanges->addParameterData(kPoints, idx)) {
				q->addPoint(0, points / 16.0, idx);
			}
			if (IParamValueQueue* q = data.outputParameterChanges->addParameterData(kSecond, idx)) {
				q->addPoint(0, second, idx);
			}
			if (IParamValueQueue* q = data.outputParameterChanges->addParameterData(kSecondAt, idx)) {
				q->addPoint(0, secondAt / 1024.0, idx);
			}
			if (const double said = gAnnounceGain.exchange(-1.0); said >= 0.0) {
				if (IParamValueQueue* q = data.outputParameterChanges->addParameterData(kGain, idx)) {
					q->addPoint(0, said, idx);
				}
			}
			points = 0; // a block without a Gain change reports none
		}
	}
	bool setState(IBStream* s) {
		IBStreamer r(s, kLittleEndian);
		double g = 0.0;
		int32 m = 0;
		if (!r.readDouble(g) || !r.readInt32(m)) {
			return false;
		}
		gain = g;
		mode = m;
		return true;
	}
	void getState(IBStream* s) const {
		IBStreamer w(s, kLittleEndian);
		w.writeDouble(gain);
		w.writeInt32(mode);
	}
};

void addProbeParameters(ParameterContainer& parameters, bool renamed) {
	parameters.addParameter(renamed ? STR16("Output") : STR16("Gain"), STR16("x"), 0, 0.5, ParameterInfo::kCanAutomate, kGain);
	parameters.addParameter(STR16("Mode"), nullptr, 2, 0.0, ParameterInfo::kCanAutomate | ParameterInfo::kIsList, kMode);
	parameters.addParameter(STR16("Meter"), nullptr, 0, 0.0, ParameterInfo::kIsReadOnly, kMeter);
	// the host's own enable and a preset selector: a host must not offer them as controls
	parameters.addParameter(STR16("Bypass"), nullptr, 1, 0.0, ParameterInfo::kCanAutomate | ParameterInfo::kIsBypass, kBypass);
	parameters.addParameter(STR16("Program"), nullptr, 3, 0.0, ParameterInfo::kCanAutomate | ParameterInfo::kIsProgramChange, kProgram);
	parameters.addParameter(STR16("Bar"), nullptr, 0, 0.0, ParameterInfo::kIsReadOnly, kBar);
	parameters.addParameter(STR16("Tempo"), nullptr, 0, 0.0, ParameterInfo::kIsReadOnly, kTempo);
	parameters.addParameter(STR16("Points"), nullptr, 0, 0.0, ParameterInfo::kIsReadOnly, kPoints);
	parameters.addParameter(STR16("Second"), nullptr, 0, 0.0, ParameterInfo::kIsReadOnly, kSecond);
	parameters.addParameter(STR16("SecondAt"), nullptr, 0, 0.0, ParameterInfo::kIsReadOnly, kSecondAt);
}

tresult gainText(ParamID id, ParamValue v, String128 text) {
	if (id == kGain) {
		char buf[32];
		std::snprintf(buf, sizeof buf, "x%.2f", v * 2.0);
		UString(text, 128).fromAscii(buf);
		return kResultTrue;
	}
	return kResultFalse;
}

} // namespace

ProbeEdits* gEdits = nullptr;
class ProbeEdits {
public:
	virtual ~ProbeEdits() = default;
	virtual void edit(ParamID id, ParamValue v) = 0;
	virtual void restart(int32 flags) = 0;
	virtual void rename() = 0;
};


#if !defined(PROBE_SINGLE)

class ProbeProcessor : public AudioEffect {
public:
	ProbeProcessor() { setControllerClass(kControllerUid); }
	static FUnknown* createInstance(void*) { return static_cast<IAudioProcessor*>(new ProbeProcessor()); }
	tresult PLUGIN_API initialize(FUnknown* context) SMTG_OVERRIDE {
		const tresult r = AudioEffect::initialize(context);
		if (r == kResultOk) {
			optin_probe::ask(0, context);
			addAudioInput(STR16("In"), PROBE_MAIN_ARRANGEMENT);
			addAudioOutput(STR16("Out"), PROBE_MAIN_ARRANGEMENT);
		}
		return r;
	}
	tresult PLUGIN_API setBusArrangements(SpeakerArrangement* in, int32 nIn, SpeakerArrangement* out, int32 nOut) SMTG_OVERRIDE {
		if (nIn == 1 && nOut == 1 && in[0] == PROBE_MAIN_ARRANGEMENT && out[0] == PROBE_MAIN_ARRANGEMENT) {
			return AudioEffect::setBusArrangements(in, nIn, out, nOut);
		}
		return kResultFalse;
	}
	tresult PLUGIN_API setupProcessing(ProcessSetup& setup) SMTG_OVERRIDE {
		gSetupRate.store(setup.sampleRate);
		gSetupMaxFrames.store(setup.maxSamplesPerBlock);
		gSetupCount.fetch_add(1);
		for (InstanceSetup& slot : gSetups) {
			if (slot.who == this || slot.who == nullptr) {
				slot.who = this;
				slot.rate = setup.sampleRate;
				slot.maxFrames = setup.maxSamplesPerBlock;
				++slot.count;
				break;
			}
		}
		return AudioEffect::setupProcessing(setup);
	}
	tresult PLUGIN_API process(ProcessData& data) SMTG_OVERRIDE {
		core_.process(data);
		return kResultOk;
	}
	tresult PLUGIN_API setState(IBStream* s) SMTG_OVERRIDE { return core_.setState(s) ? kResultOk : kResultFalse; }
	tresult PLUGIN_API getState(IBStream* s) SMTG_OVERRIDE {
		core_.getState(s);
		return kResultOk;
	}
	uint32 PLUGIN_API getLatencySamples() SMTG_OVERRIDE { return 5; }
	uint32 PLUGIN_API getTailSamples() SMTG_OVERRIDE { return 0; }

private:
	Core core_;
};

// THE EDITOR: a view with no window of its own (the host's cases hand it any number as a parent): it records what the host did (attached with which parent and platform type, a frame set and cleared, sizes, the scale
// it was told) and, on Linux, what the host's run loop lends it (a pipe's descriptor and a timer): how many times each was called back. Hooks make it do what a plugin's own editor does (ask the frame for a size).
struct ViewReport {
	uint32_t created, attached, removed, frameSet, frameCleared, onSizeCalls, checkCalls, scaleCalls, timerTicks, fdEvents;
	uint64_t parent;
	int32_t typeX11, runLoopFound, w, h;
	double scale;
};
ViewReport gView {};

// THE NATIVE CHILD (Windows, macOS): made at attach only when a test asks (a mode; the host cases that hand the view any number as a parent must not get a window made under it). Modes: 0 none, 1 as a plugin does,
// and four wrong ones a test is shown to catch: 2 never takes its child down at removed(), 3 makes it under no parent, 4 ignores the size the host tells it, 5 refuses the platform's own type string.
probe_native::Report gNative {};
int gNativeMode = 0;
void* gNativeChild = nullptr;
void* gNativeParent = nullptr;
#if defined(PROBE_NATIVE)
#if defined(_WIN32)
#define PROBE_NATIVE_TYPE kPlatformTypeHWND
#else
#define PROBE_NATIVE_TYPE kPlatformTypeNSView
#endif
void nativeForget() {
	if (gNativeChild != nullptr) {
		probe_native::release(gNativeChild);
	}
	gNativeChild = nullptr;
	gNativeParent = nullptr;
	gNative = probe_native::Report {};
}
#endif

class ProbeView final : public IPlugView, public IPlugViewContentScaleSupport {
public:
	ProbeView() {
		++gView.created;
		gViewObj() = this;
	}
	~ProbeView() { gViewObj() = nullptr; }
	static ProbeView*& gViewObj() {
		static ProbeView* v = nullptr;
		return v;
	}
	tresult PLUGIN_API isPlatformTypeSupported(FIDString type) SMTG_OVERRIDE {
#if defined(_WIN32)
		return FIDStringsEqual(type, kPlatformTypeHWND) ? kResultTrue : kResultFalse;
#elif defined(__APPLE__)
		return FIDStringsEqual(type, kPlatformTypeNSView) ? kResultTrue : kResultFalse;
#else
		return FIDStringsEqual(type, kPlatformTypeX11EmbedWindowID) ? kResultTrue : kResultFalse;
#endif
	}
	tresult PLUGIN_API attached(void* parent, FIDString type) SMTG_OVERRIDE {
		++gView.attached;
		gView.parent = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(parent));
		gView.typeX11 = FIDStringsEqual(type, kPlatformTypeX11EmbedWindowID) ? 1 : 0;
#if defined(PROBE_NATIVE)
		if (gNativeMode != 0) {
			gNative.typeOk = FIDStringsEqual(type, PROBE_NATIVE_TYPE) ? 1 : 0;
			if (gNativeMode == 5) {
				return kResultFalse;
			}
			gNativeParent = parent;
			gNativeChild = probe_native::attach(gNativeMode == 3 ? nullptr : parent, w_, h_);
			gNative.made = gNativeChild != nullptr ? 1 : 0;
		}
#endif
#if defined(__linux__)
		if (frame_ != nullptr) {
			Linux::IRunLoop* loop = nullptr;
			if (frame_->queryInterface(Linux::IRunLoop::iid, reinterpret_cast<void**>(&loop)) == kResultOk && loop != nullptr) {
				gView.runLoopFound = 1;
				if (pipe(pipe_) == 0) {
					loop->registerEventHandler(&fd_, pipe_[0]);
				}
				loop->registerTimer(&tick_, 10);
				loop_ = loop;
			}
		}
#endif
		return kResultOk;
	}
	tresult PLUGIN_API removed() SMTG_OVERRIDE {
		++gView.removed;
#if defined(PROBE_NATIVE)
		if (gNativeMode != 0) {
			gNative.removedCalled = 1;
			gNative.parentAliveAtRemoved = probe_native::parentAlive(gNativeParent) ? 1 : 0;
			if (gNativeMode != 2) {
				probe_native::detach(gNativeChild);
			}
		}
#endif
#if defined(__linux__)
		if (loop_ != nullptr) {
			loop_->unregisterEventHandler(&fd_);
			loop_->unregisterTimer(&tick_);
			loop_->release();
			loop_ = nullptr;
			close(pipe_[0]);
			close(pipe_[1]);
		}
#endif
		return kResultOk;
	}
	tresult PLUGIN_API onWheel(float) SMTG_OVERRIDE { return kResultFalse; }
	tresult PLUGIN_API onKeyDown(char16, int16, int16) SMTG_OVERRIDE { return kResultFalse; }
	tresult PLUGIN_API onKeyUp(char16, int16, int16) SMTG_OVERRIDE { return kResultFalse; }
	tresult PLUGIN_API getSize(ViewRect* size) SMTG_OVERRIDE {
		*size = ViewRect(0, 0, w_, h_);
		return kResultOk;
	}
	tresult PLUGIN_API onSize(ViewRect* size) SMTG_OVERRIDE {
		++gView.onSizeCalls;
		w_ = size->getWidth();
		h_ = size->getHeight();
		gView.w = w_;
		gView.h = h_;
#if defined(PROBE_NATIVE)
		if (gNativeChild != nullptr && gNativeMode != 4) {
			probe_native::resize(gNativeChild, w_, h_);
		}
#endif
		return kResultOk;
	}
	tresult PLUGIN_API onFocus(TBool) SMTG_OVERRIDE { return kResultOk; }
	tresult PLUGIN_API setFrame(IPlugFrame* frame) SMTG_OVERRIDE {
		frame_ = frame;
		if (frame != nullptr) {
			optin_probe::ask(2, frame);
			++gView.frameSet;
		} else {
			++gView.frameCleared;
		}
		return kResultOk;
	}
	tresult PLUGIN_API canResize() SMTG_OVERRIDE { return kResultTrue; }
	tresult PLUGIN_API checkSizeConstraint(ViewRect* rect) SMTG_OVERRIDE {
		++gView.checkCalls;
		const int32 w = std::clamp(rect->getWidth(), 100, 800);
		const int32 h = std::clamp(rect->getHeight(), 100, 600);
		*rect = ViewRect(rect->left, rect->top, rect->left + w, rect->top + h);
		return kResultTrue;
	}
	tresult PLUGIN_API setContentScaleFactor(ScaleFactor factor) SMTG_OVERRIDE {
		++gView.scaleCalls;
		gView.scale = factor;
		w_ = static_cast<int32>(std::lround(320.0 * factor));
		h_ = static_cast<int32>(std::lround(200.0 * factor));
#if defined(PROBE_NATIVE)
		if (gNativeChild != nullptr && gNativeMode != 4) {
			probe_native::resize(gNativeChild, w_, h_); // a view moved to a new scale sizes its own window
		}
#endif
		return kResultOk;
	}
	int requestResize(int w, int h) {
		if (frame_ == nullptr) {
			return -1;
		}
		ViewRect r(0, 0, w, h);
		return static_cast<int>(frame_->resizeView(this, &r));
	}
	int poke() {
#if defined(__linux__)
		const char c = 1;
		return loop_ != nullptr && write(pipe_[1], &c, 1) == 1 ? 1 : 0;
#else
		return 0;
#endif
	}
	tresult PLUGIN_API queryInterface(const TUID iid, void** obj) SMTG_OVERRIDE {
		QUERY_INTERFACE(iid, obj, FUnknown::iid, IPlugView)
		QUERY_INTERFACE(iid, obj, IPlugView::iid, IPlugView)
		QUERY_INTERFACE(iid, obj, IPlugViewContentScaleSupport::iid, IPlugViewContentScaleSupport)
		*obj = nullptr;
		return kNoInterface;
	}
	uint32 PLUGIN_API addRef() SMTG_OVERRIDE { return static_cast<uint32>(++refs_); }
	uint32 PLUGIN_API release() SMTG_OVERRIDE {
		const int left = --refs_;
		if (left == 0) {
			delete this;
		}
		return static_cast<uint32>(left);
	}

private:
#if defined(__linux__)
	class Fd : public Linux::IEventHandler {
	public:
		void PLUGIN_API onFDIsSet(Linux::FileDescriptor fd) SMTG_OVERRIDE {
			char c = 0;
			if (read(fd, &c, 1) == 1) {
				++gView.fdEvents;
			}
		}
		tresult PLUGIN_API queryInterface(const TUID iid, void** obj) SMTG_OVERRIDE {
			QUERY_INTERFACE(iid, obj, FUnknown::iid, Linux::IEventHandler)
			QUERY_INTERFACE(iid, obj, Linux::IEventHandler::iid, Linux::IEventHandler)
			*obj = nullptr;
			return kNoInterface;
		}
		uint32 PLUGIN_API addRef() SMTG_OVERRIDE { return 1; }
		uint32 PLUGIN_API release() SMTG_OVERRIDE { return 1; }
	};
	class Tick : public Linux::ITimerHandler {
	public:
		void PLUGIN_API onTimer() SMTG_OVERRIDE { ++gView.timerTicks; }
		tresult PLUGIN_API queryInterface(const TUID iid, void** obj) SMTG_OVERRIDE {
			QUERY_INTERFACE(iid, obj, FUnknown::iid, Linux::ITimerHandler)
			QUERY_INTERFACE(iid, obj, Linux::ITimerHandler::iid, Linux::ITimerHandler)
			*obj = nullptr;
			return kNoInterface;
		}
		uint32 PLUGIN_API addRef() SMTG_OVERRIDE { return 1; }
		uint32 PLUGIN_API release() SMTG_OVERRIDE { return 1; }
	};
	Fd fd_;
	Tick tick_;
	Linux::IRunLoop* loop_ = nullptr;
	int pipe_[2] = {-1, -1};
#endif
	IPlugFrame* frame_ = nullptr;
	int32 w_ = 320, h_ = 200;
	std::atomic<int> refs_ {1};
};

PROBE_EXPORT void vst3_probe_view_report(ViewReport* out) { *out = gView; }
PROBE_EXPORT void vst3_probe_view_reset() { gView = ViewReport {}; }
// THE NATIVE CHILD'S MODE (see gNativeMode) and what the operating system says of it now; a mode set forgets the last child.
PROBE_EXPORT void vst3_probe_native_mode(int mode) {
#if defined(PROBE_NATIVE)
	nativeForget();
	gNativeMode = mode;
	gNative.enabled = mode;
#else
	(void)mode;
#endif
}
PROBE_EXPORT void vst3_probe_native_report(probe_native::Report* out) {
#if defined(PROBE_NATIVE)
	probe_native::Report r = gNative;
	r.childOfParent = probe_native::childOf(gNativeChild, gNativeParent) ? 1 : 0;
	int w = 0, h = 0;
	if (probe_native::size(gNativeChild, &w, &h)) {
		r.childW = w;
		r.childH = h;
	}
	r.childAlive = probe_native::alive(gNativeChild) ? 1 : 0;
	*out = r;
#else
	*out = probe_native::Report {};
#endif
}
PROBE_EXPORT int vst3_probe_view_resize(int w, int h) {
	ProbeView* v = ProbeView::gViewObj();
	return v != nullptr ? v->requestResize(w, h) : -2;
}
// A TOOLKIT'S BAD REQUEST, on a connection of its own (opened here as an editor's toolkit opens its): a property change that names no atom. The server answers BadAtom, which Xlib hands to the process's ONE error
// handler, and its default exits the process. Returns 1 if the process is still here afterwards. Libraries are found by name at the moment of the call, so the bundle needs no X11 at load.
PROBE_EXPORT int vst3_probe_view_x_error() {
#if defined(__linux__)
	void* x11 = dlopen("libX11.so.6", RTLD_NOW | RTLD_LOCAL);
	if (x11 == nullptr) {
		return -1;
	}
	using OpenFn = void* (*)(const char*);
	using RootFn = unsigned long (*)(void*);
	using ChangeFn = int (*)(void*, unsigned long, unsigned long, unsigned long, int, int, const unsigned char*, int);
	using SyncFn = int (*)(void*, int);
	using CloseFn = int (*)(void*);
	const auto open = reinterpret_cast<OpenFn>(dlsym(x11, "XOpenDisplay"));
	const auto root = reinterpret_cast<RootFn>(dlsym(x11, "XDefaultRootWindow"));
	const auto change = reinterpret_cast<ChangeFn>(dlsym(x11, "XChangeProperty"));
	const auto sync = reinterpret_cast<SyncFn>(dlsym(x11, "XSync"));
	const auto close = reinterpret_cast<CloseFn>(dlsym(x11, "XCloseDisplay"));
	if (open == nullptr || root == nullptr || change == nullptr || sync == nullptr || close == nullptr) {
		return -1;
	}
	void* display = open(nullptr);
	if (display == nullptr) {
		return -1;
	}
	const unsigned char one = 'x';
	change(display, root(display), 0ul, 31ul, 8, 0, &one, 1); // atom None as the property; XA_STRING; PropModeReplace
	sync(display, 0);
	close(display);
	return 1;
#else
	return 0;
#endif
}
PROBE_EXPORT int vst3_probe_view_poke() {
	ProbeView* v = ProbeView::gViewObj();
	return v != nullptr ? v->poke() : -2;
}

class ProbeController : public EditController, public ProbeEdits {
public:
	static FUnknown* createInstance(void*) { return static_cast<IEditController*>(new ProbeController()); }
	tresult PLUGIN_API initialize(FUnknown* context) SMTG_OVERRIDE {
		const tresult r = EditController::initialize(context);
		if (r == kResultOk) {
			optin_probe::ask(1, context);
			addProbeParameters(parameters, false);
			gEdits = this;
		}
		return r;
	}
	tresult PLUGIN_API terminate() SMTG_OVERRIDE {
		gEdits = nullptr;
		return EditController::terminate();
	}
	IPlugView* PLUGIN_API createView(FIDString name) SMTG_OVERRIDE {
		return FIDStringsEqual(name, ViewType::kEditor) ? new ProbeView() : nullptr;
	}
	tresult PLUGIN_API setComponentState(IBStream* s) SMTG_OVERRIDE {
		Core c;
		if (!c.setState(s)) {
			return kResultFalse;
		}
		setParamNormalized(kGain, c.gain);
		setParamNormalized(kMode, c.mode / 2.0);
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
		return gainText(id, v, text) == kResultTrue ? kResultTrue : EditController::getParamStringByValue(id, v, text);
	}
	void edit(ParamID id, ParamValue v) override {
		++editorMark_;
		if (componentHandler != nullptr) {
			componentHandler->beginEdit(id);
			setParamNormalized(id, v);
			componentHandler->performEdit(id, v);
			componentHandler->endEdit(id);
		}
	}
	void restart(int32 flags) override {
		if (componentHandler != nullptr) {
			componentHandler->restartComponent(flags);
		}
	}
	void rename() override {
		// the declaration changes (a parameter's title) and the plugin says so
		if (Parameter* p = parameters.getParameter(kGain)) {
			ParameterInfo& info = p->getInfo();
			UString(info.title, 128).fromAscii("Output");
		}
		restart(kParamTitlesChanged);
	}

private:
	int32 editorMark_ = 41;
};

#else // PROBE_SINGLE

class ProbeSingle : public SingleComponentEffect {
public:
	static FUnknown* createInstance(void*) { return static_cast<IAudioProcessor*>(new ProbeSingle()); }
	tresult PLUGIN_API initialize(FUnknown* context) SMTG_OVERRIDE {
		const tresult r = SingleComponentEffect::initialize(context);
		if (r == kResultOk) {
			optin_probe::ask(0, context);
			optin_probe::ask(1, context);
			addAudioInput(STR16("In"), PROBE_MAIN_ARRANGEMENT);
			addAudioOutput(STR16("Out"), PROBE_MAIN_ARRANGEMENT);
			addProbeParameters(parameters, false);
		}
		return r;
	}
	tresult PLUGIN_API process(ProcessData& data) SMTG_OVERRIDE {
		core_.process(data);
		return kResultOk;
	}
	tresult PLUGIN_API setState(IBStream* s) SMTG_OVERRIDE {
		if (!core_.setState(s)) {
			return kResultFalse;
		}
		setParamNormalized(kGain, core_.gain);
		setParamNormalized(kMode, core_.mode / 2.0);
		return kResultOk;
	}
	tresult PLUGIN_API getState(IBStream* s) SMTG_OVERRIDE {
		core_.getState(s);
		return kResultOk;
	}
	tresult PLUGIN_API setParamNormalized(ParamID id, ParamValue v) SMTG_OVERRIDE {
		const tresult r = SingleComponentEffect::setParamNormalized(id, v);
		if (id == kGain) {
			core_.gain = v;
		} else if (id == kMode) {
			core_.mode = static_cast<int>(std::lround(v * 2.0));
		}
		return r;
	}

private:
	Core core_;
};

#endif

// THE OPT-IN HOOKS: what the plugin got from the host, and the calls it makes through the table (the test compares each answer with what the host published).
struct ProbeOptInReport {
	int32_t asked[3], found[3], wrongFound[3];
	uint32_t tableSize[3];
};
PROBE_EXPORT void vst3_probe_optin_report(ProbeOptInReport* out) {
	for (int i = 0; i < 3; ++i) {
		out->asked[i] = optin_probe::gSlot[i].asked.load();
		out->found[i] = optin_probe::gSlot[i].found.load();
		out->wrongFound[i] = optin_probe::gSlot[i].wrongFound.load();
		const optin_host_param_mod_display* t = optin_probe::table(i);
		out->tableSize[i] = t != nullptr ? t->size : 0;
	}
}
PROBE_EXPORT void vst3_probe_announce_gain(double v) { gAnnounceGain.store(v); }
PROBE_EXPORT void vst3_probe_optin_reset() {
	for (int i = 0; i < 3; ++i) {
		optin_probe::drop(i);
		optin_probe::gSlot[i].asked = 0;
		optin_probe::gSlot[i].found = 0;
		optin_probe::gSlot[i].wrongFound = 0;
	}
}
PROBE_EXPORT void vst3_probe_optin_drop(int which) { optin_probe::drop(which); } // the plugin lets go of its reference
// -1: no table, or the entry is outside what the host's `size` covers (a plugin calls an entry only within it)
PROBE_EXPORT int64_t vst3_probe_optin_generation(int which) {
	const auto* t = optin_probe::table(which);
	return optin_probe::covers(t, offsetof(optin_host_param_mod_display, generation)) && t->generation != nullptr ? static_cast<int64_t>(t->generation(t->ctx)) : -1;
}
PROBE_EXPORT int vst3_probe_optin_get(int which, uint32_t id, uint32_t askedSize, optin_param_mod_display* out) {
	const auto* t = optin_probe::table(which);
	if (!optin_probe::covers(t, offsetof(optin_host_param_mod_display, get)) || t->get == nullptr) {
		return -1;
	}
	out->size = askedSize;
	return t->get(t->ctx, id, out) ? 1 : 0;
}
PROBE_EXPORT int vst3_probe_optin_get_many(int which, const uint32_t* ids, uint32_t n, uint32_t askedSize, optin_param_mod_display* out) {
	const auto* t = optin_probe::table(which);
	if (!optin_probe::covers(t, offsetof(optin_host_param_mod_display, get_many)) || t->get_many == nullptr) {
		return -1;
	}
	for (uint32_t i = 0; i < n; ++i) {
		out[i].size = askedSize;
	}
	return t->get_many(t->ctx, ids, n, out) ? 1 : 0;
}
PROBE_EXPORT int vst3_probe_optin_colors(int which, uint32_t askedSize, optin_param_mod_display_colors* out) {
	const auto* t = optin_probe::table(which);
	if (!optin_probe::covers(t, offsetof(optin_host_param_mod_display, get_colors)) || t->get_colors == nullptr) {
		return -1;
	}
	out->size = askedSize;
	return t->get_colors(t->ctx, out) ? 1 : 0;
}
PROBE_EXPORT int vst3_probe_optin_click(int which, uint32_t id) {
	const auto* t = optin_probe::table(which);
	if (!optin_probe::covers(t, offsetof(optin_host_param_mod_display, assign_click)) || t->assign_click == nullptr) {
		return -1;
	}
	return t->assign_click(t->ctx, id) ? 1 : 0;
}
PROBE_EXPORT int vst3_probe_optin_drag(int which, uint32_t id, uint32_t phase, double travel) {
	const auto* t = optin_probe::table(which);
	if (!optin_probe::covers(t, offsetof(optin_host_param_mod_display, assign_drag)) || t->assign_drag == nullptr) {
		return -1;
	}
	return t->assign_drag(t->ctx, id, phase, travel) ? 1 : 0;
}
PROBE_EXPORT int vst3_probe_optin_draws_from_base(int which, uint32_t id) {
	const auto* t = optin_probe::table(which);
	if (!optin_probe::covers(t, offsetof(optin_host_param_mod_display, draws_from_base)) || t->draws_from_base == nullptr) {
		return -1;
	}
	t->draws_from_base(t->ctx, id);
	return 1;
}

// the hooks the test finds by name: what the plugin's own editor does to its host
PROBE_EXPORT bool vst3_probe_edit(unsigned id, double v) {
	if (gEdits == nullptr) {
		return false;
	}
	gEdits->edit(id, v);
	return true;
}
PROBE_EXPORT bool vst3_probe_restart(int flags) {
	if (gEdits == nullptr) {
		return false;
	}
	gEdits->restart(flags);
	return true;
}
PROBE_EXPORT bool vst3_probe_rename() {
	if (gEdits == nullptr) {
		return false;
	}
	gEdits->rename();
	return true;
}

BEGIN_FACTORY_DEF("Feathers Test", "https://example.invalid", "mailto:nobody@example.invalid")
#if defined(PROBE_SINGLE)
DEF_CLASS2(INLINE_UID_FROM_FUID(kProcessorUid), PClassInfo::kManyInstances, kVstAudioEffectClass, "Vst3 Probe Single", Vst::kDistributable, PROBE_SUBCATEGORIES, "1.0.0", kVstVersionString, ProbeSingle::createInstance)
#else
DEF_CLASS2(INLINE_UID_FROM_FUID(kProcessorUid), PClassInfo::kManyInstances, kVstAudioEffectClass, PROBE_MAIN_ARRANGEMENT == SpeakerArr::kMono ? "Vst3 Probe Mono" : "Vst3 Probe", Vst::kDistributable, PROBE_SUBCATEGORIES, "1.0.0", kVstVersionString, ProbeProcessor::createInstance)
DEF_CLASS2(INLINE_UID_FROM_FUID(kControllerUid), PClassInfo::kManyInstances, kVstComponentControllerClass, "Vst3 Probe Controller", 0, "", "1.0.0", kVstVersionString, ProbeController::createInstance)
#endif
END_FACTORY

// THE LAST SETUP (see `gSetupRate`): its sample rate, its largest block, and how many setups there were.
PROBE_EXPORT void vst3_probe_setup(double* rate, int32_t* maxFrames, uint32_t* count) {
	*rate = gSetupRate.load();
	*maxFrames = gSetupMaxFrames.load();
	*count = gSetupCount.load();
}
// EACH INSTANCE'S LAST SETUP SINCE THE RESET (see `gSetups`): up to `capacity` of them into `rate`/`maxFrames`/`count`; returns how many instances.
PROBE_EXPORT uint32_t vst3_probe_setups(double* rate, int32_t* maxFrames, uint32_t* count, uint32_t capacity) {
	uint32_t n = 0;
	for (const InstanceSetup& slot : gSetups) {
		if (slot.who == nullptr) {
			break;
		}
		if (n < capacity) {
			rate[n] = slot.rate;
			maxFrames[n] = slot.maxFrames;
			count[n] = slot.count;
		}
		++n;
	}
	return n;
}
PROBE_EXPORT void vst3_probe_setups_reset() {
	for (InstanceSetup& slot : gSetups) {
		slot = InstanceSetup {};
	}
}
