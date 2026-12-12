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

#include "hosting/vst3_guest.h"

#include "public.sdk/source/common/memorystream.h"
#include "public.sdk/source/vst/hosting/connectionproxy.h"
#include "public.sdk/source/vst/hosting/hostclasses.h"
#include "public.sdk/source/vst/hosting/module.h"
#include "public.sdk/source/vst/utility/stringconvert.h"
#include "pluginterfaces/base/funknownimpl.h"
#include "pluginterfaces/gui/iplugview.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/vst/ivstmessage.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "pluginterfaces/vst/ivstprocesscontext.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <map>
#include <mutex>

#if defined(__linux__)
#include <dlfcn.h>
#include <sys/utsname.h>
#endif

// NOT IN THIS STAGE (each is a stage of the full backend, see the plan): the editor (`IPlugView` needs a host-side `IPlugFrame` and, on Linux, an `Linux::IRunLoop`: the host
// lends its file descriptors and timers through `registerEventHandler` / `registerTimer`, which is the same multiplexing the CLAP guest's `posix-fd-support` and `timer-support` ride);
// events (notes) and buses other than one stereo in and one stereo out; Windows and macOS loading; the scan directory (this opens a path it is given); the `.moduleinfo.json` fast scan;
// `IUnitInfo` programs; `IParameterFunctionName` (the bypass parameter), `IContextMenu`; sample-accurate points inside a block (one point at offset 0 per value here).

namespace feathers::hosting {

namespace {

using namespace Steinberg;
using namespace Steinberg::Vst;

constexpr size_t kQueueCapacity = 64; // values (and edits) one block can carry, per direction
constexpr size_t kPointsPerQueue = 8;
constexpr size_t kEditRing = 256;
constexpr size_t kMaxBuses = 8;

std::string utf8(const TChar* s) { return Steinberg::Vst::StringConvert::convert(s); }

// A FIXED-CAPACITY `IParameterChanges`: the SDK's own ParameterChanges grows a std::vector, which would allocate on the audio thread. Reference counting is nominal: the object lives in the guest.
class FixedQueue final : public IParamValueQueue {
public:
	ParamID id = 0;
	int32 count = 0;
	std::array<std::pair<int32, ParamValue>, kPointsPerQueue> points {};
	ParamID PLUGIN_API getParameterId() override { return id; }
	int32 PLUGIN_API getPointCount() override { return count; }
	tresult PLUGIN_API getPoint(int32 index, int32& sampleOffset, ParamValue& value) override {
		if (index < 0 || index >= count) {
			return kResultFalse;
		}
		sampleOffset = points[static_cast<size_t>(index)].first;
		value = points[static_cast<size_t>(index)].second;
		return kResultTrue;
	}
	tresult PLUGIN_API addPoint(int32 sampleOffset, ParamValue value, int32& index) override {
		if (count >= static_cast<int32>(kPointsPerQueue)) {
			return kResultFalse;
		}
		index = count;
		points[static_cast<size_t>(count++)] = {sampleOffset, value};
		return kResultTrue;
	}
	tresult PLUGIN_API queryInterface(const TUID iid, void** obj) override {
		QUERY_INTERFACE(iid, obj, FUnknown::iid, IParamValueQueue)
		QUERY_INTERFACE(iid, obj, IParamValueQueue::iid, IParamValueQueue)
		*obj = nullptr;
		return kNoInterface;
	}
	uint32 PLUGIN_API addRef() override { return 1; }
	uint32 PLUGIN_API release() override { return 1; }
};

class FixedChanges final : public IParameterChanges {
public:
	void clear() { used = 0; }
	/// One point at `offset` for `id`; a second value for the same id is a second point (or, past the points' room, dropped).
	bool add(ParamID id, ParamValue value, int32 offset) {
		for (size_t i = 0; i < used; ++i) {
			if (queues[i].id == id) {
				int32 idx = 0;
				return queues[i].addPoint(offset, value, idx) == kResultTrue;
			}
		}
		if (used >= kQueueCapacity) {
			return false;
		}
		queues[used].id = id;
		queues[used].count = 0;
		int32 idx = 0;
		queues[used].addPoint(offset, value, idx);
		++used;
		return true;
	}
	[[nodiscard]] size_t size() const { return used; }
	[[nodiscard]] const FixedQueue& at(size_t i) const { return queues[i]; }
	int32 PLUGIN_API getParameterCount() override { return static_cast<int32>(used); }
	IParamValueQueue* PLUGIN_API getParameterData(int32 index) override {
		return (index >= 0 && static_cast<size_t>(index) < used) ? &queues[static_cast<size_t>(index)] : nullptr;
	}
	IParamValueQueue* PLUGIN_API addParameterData(const ParamID& id, int32& index) override {
		for (size_t i = 0; i < used; ++i) {
			if (queues[i].id == id) {
				index = static_cast<int32>(i);
				return &queues[i];
			}
		}
		if (used >= kQueueCapacity) {
			return nullptr;
		}
		queues[used].id = id;
		queues[used].count = 0;
		index = static_cast<int32>(used);
		return &queues[used++];
	}
	tresult PLUGIN_API queryInterface(const TUID iid, void** obj) override {
		QUERY_INTERFACE(iid, obj, FUnknown::iid, IParameterChanges)
		QUERY_INTERFACE(iid, obj, IParameterChanges::iid, IParameterChanges)
		*obj = nullptr;
		return kNoInterface;
	}
	uint32 PLUGIN_API addRef() override { return 1; }
	uint32 PLUGIN_API release() override { return 1; }

private:
	std::array<FixedQueue, kQueueCapacity> queues {};
	size_t used = 0;
};

struct Edit {
	enum Kind : uint8_t { Begin, Perform, End } kind = Perform;
	uint32_t id = 0;
	double value = 0.0;
};

#if defined(__linux__)
/// A LOADED VST3 FILE: loaded once per path and never unmapped (as the CLAP loader does: a plugin's library can leave pointers into itself in process-wide state), its factory kept.
struct LoadedModule {
	void* handle = nullptr;
	IPtr<IPluginFactory> factory;
};

std::string soOf(const std::string& bundle) {
	// <bundle>/Contents/<machine>-linux/<stem>.so, the layout the SDK's own loader expects
	utsname u {};
	if (uname(&u) != 0) {
		return {};
	}
	std::string stem = bundle;
	while (!stem.empty() && stem.back() == '/') {
		stem.pop_back();
	}
	const auto slash = stem.find_last_of('/');
	std::string name = slash == std::string::npos ? stem : stem.substr(slash + 1);
	const auto dot = name.find_last_of('.');
	if (dot != std::string::npos) {
		name = name.substr(0, dot);
	}
	return stem + "/Contents/" + u.machine + "-linux/" + name + ".so";
}

std::shared_ptr<LoadedModule> loadModule(const std::string& bundle, std::string* error) {
	static std::mutex mutex;
	static std::map<std::string, std::shared_ptr<LoadedModule>> loaded;
	const std::lock_guard<std::mutex> lock(mutex);
	if (const auto it = loaded.find(bundle); it != loaded.end()) {
		return it->second;
	}
	const std::string so = soOf(bundle);
	void* h = so.empty() ? nullptr : dlopen(so.c_str(), RTLD_NOW | RTLD_LOCAL | RTLD_NODELETE);
	if (h == nullptr) {
		const char* why = dlerror();
		*error = "cannot load " + (so.empty() ? bundle : so) + ": " + (why != nullptr ? why : "no such bundle layout");
		return nullptr;
	}
	using EntryFn = bool (*)(void*);
	using FactoryFn = IPluginFactory* (*)();
	auto entry = reinterpret_cast<EntryFn>(dlsym(h, "ModuleEntry"));
	auto getFactory = reinterpret_cast<FactoryFn>(dlsym(h, "GetPluginFactory"));
	if (getFactory == nullptr) {
		*error = "the file exports no GetPluginFactory";
		return nullptr;
	}
	if (entry != nullptr && !entry(h)) {
		*error = "ModuleEntry refused";
		return nullptr;
	}
	auto m = std::make_shared<LoadedModule>();
	m->handle = h;
	m->factory = owned(getFactory());
	if (!m->factory) {
		*error = "GetPluginFactory returned nothing";
		return nullptr;
	}
	loaded[bundle] = m;
	return m;
}
#else
struct LoadedModule {
	IPtr<IPluginFactory> factory;
};
std::shared_ptr<LoadedModule> loadModule(const std::string&, std::string* error) {
	*error = "VST3 hosting is built for Linux only in this stage";
	return nullptr;
}
#endif

std::string hexOf(const TUID cid) {
	static const char* digits = "0123456789ABCDEF";
	std::string s;
	for (int i = 0; i < 16; ++i) {
		const auto b = static_cast<uint8_t>(cid[i]);
		s += digits[b >> 4];
		s += digits[b & 15];
	}
	return s;
}

bool uidOfHex(const std::string& hex, TUID out) {
	if (hex.size() != 32) {
		return false;
	}
	for (int i = 0; i < 16; ++i) {
		auto nib = [&](char c) -> int {
			if (c >= '0' && c <= '9') return c - '0';
			if (c >= 'A' && c <= 'F') return c - 'A' + 10;
			if (c >= 'a' && c <= 'f') return c - 'a' + 10;
			return -1;
		};
		const int a = nib(hex[static_cast<size_t>(i) * 2]);
		const int b = nib(hex[static_cast<size_t>(i) * 2 + 1]);
		if (a < 0 || b < 0) {
			return false;
		}
		out[i] = static_cast<char>((a << 4) | b);
	}
	return true;
}

std::vector<Vst3ClassInfo> classesOf(IPluginFactory* f, std::string* vendor) {
	std::vector<Vst3ClassInfo> r;
	PFactoryInfo fi {};
	if (f->getFactoryInfo(&fi) == kResultOk && vendor != nullptr) {
		*vendor = fi.vendor;
	}
	for (int32 i = 0, n = f->countClasses(); i < n; ++i) {
		Vst3ClassInfo c;
		PClassInfo ci {};
		if (f->getClassInfo(i, &ci) != kResultOk) {
			continue;
		}
		c.classId = hexOf(ci.cid);
		c.name = ci.name;
		c.category = ci.category;
		if (auto f2 = U::cast<IPluginFactory2>(f)) {
			PClassInfo2 c2 {};
			if (f2->getClassInfo2(i, &c2) == kResultOk) {
				c.subCategories = c2.subCategories;
				c.vendor = c2.vendor;
			}
		}
		r.push_back(std::move(c));
	}
	return r;
}

} // namespace

// THE HOST'S IComponentHandler: the plugin's controller tells the host what its own editor did (`beginEdit`, `performEdit`, `endEdit`) and asks for restarts.
// A ring carries edits to the audio thread (single producer: the message thread, where a controller makes these calls; a plugin whose editor runs another thread needs a lock-free multi-producer ring: a stage of the full backend).
class Handler final : public IComponentHandler {
public:
	explicit Handler(Vst3Guest::Impl* owner) : owner_(owner) { FUNKNOWN_CTOR }
	virtual ~Handler() { FUNKNOWN_DTOR }
	DECLARE_FUNKNOWN_METHODS
	tresult PLUGIN_API beginEdit(ParamID id) override;
	tresult PLUGIN_API performEdit(ParamID id, ParamValue value) override;
	tresult PLUGIN_API endEdit(ParamID id) override;
	tresult PLUGIN_API restartComponent(int32 flags) override;
	void detach() { owner_ = nullptr; }

private:
	Vst3Guest::Impl* owner_;
};

struct Vst3Guest::Impl {
	std::shared_ptr<LoadedModule> module;
	IPtr<HostApplication> host;
	IPtr<IComponent> component;
	IPtr<IAudioProcessor> processor;
	IPtr<IEditController> controller;
	IPtr<Steinberg::Vst::ConnectionProxy> componentProxy;
	IPtr<Steinberg::Vst::ConnectionProxy> controllerProxy;
	IPtr<Handler> handler;
	bool controllerIsComponent = false;
	HostRoads roads;
	std::string format = "vst3", id, path, name;

	std::vector<ParamInfo> declared;
	std::map<uint32_t, int32> indexOfId;

	// audio-thread state
	bool active = false;
	bool stereo = false;
	double sampleRate = 0.0;
	int maxFrames = 0;
	std::vector<float> inL, inR, outL, outR;
	std::array<std::pair<uint32_t, double>, kQueueCapacity> pending {};
	size_t pendingCount = 0;
	FixedChanges inChanges, outChanges;
	std::array<GuestEvent, kMaxGuestEvents> events {};
	size_t eventCount = 0;
	uint32_t lastBlockEvents = 0;
	HostTransport transport;
	int64_t elapsed = 0;
	ProcessContext context {};
	int32 inBuses = 0, outBuses = 0;

	// handler -> audio
	std::array<Edit, kEditRing> ring {};
	std::atomic<uint32_t> ringHead {0}, ringTail {0};
	std::atomic<uint32_t> begins {0}, performs {0}, ends {0}, restarts {0};
	std::atomic<int32> lastRestart {0};
	mutable std::atomic<bool> rescanDecls {false}, rescanValues {false};

	void pushEdit(const Edit& e) {
		const uint32_t h = ringHead.load(std::memory_order_relaxed);
		if (h - ringTail.load(std::memory_order_acquire) >= kEditRing) {
			return; // full: dropped, as a full queue is
		}
		ring[h % kEditRing] = e;
		ringHead.store(h + 1, std::memory_order_release);
		if (roads.requestProcess != nullptr) {
			roads.requestProcess(roads.ctx);
		}
	}

	void addEvent(GuestEvent::Kind k, uint32_t pid, double v) {
		if (eventCount < events.size()) {
			GuestEvent& e = events[eventCount++];
			e.kind = k;
			e.id = pid;
			e.value = v;
		}
	}

	bool runBlock(float* left, float* right, int frames);
	void teardown();
};

tresult PLUGIN_API Handler::beginEdit(ParamID id) {
	if (owner_ != nullptr) {
		owner_->begins.fetch_add(1);
		owner_->pushEdit({Edit::Begin, id, 0.0});
	}
	return kResultOk;
}
tresult PLUGIN_API Handler::performEdit(ParamID id, ParamValue value) {
	if (owner_ != nullptr) {
		owner_->performs.fetch_add(1);
		owner_->pushEdit({Edit::Perform, id, value});
	}
	return kResultOk;
}
tresult PLUGIN_API Handler::endEdit(ParamID id) {
	if (owner_ != nullptr) {
		owner_->ends.fetch_add(1);
		owner_->pushEdit({Edit::End, id, 0.0});
	}
	return kResultOk;
}
tresult PLUGIN_API Handler::restartComponent(int32 flags) {
	if (owner_ == nullptr) {
		return kResultOk;
	}
	owner_->restarts.fetch_add(1);
	owner_->lastRestart.store(flags);
	if ((flags & (kParamTitlesChanged | kIoChanged | kReloadComponent)) != 0) {
		owner_->rescanDecls.store(true);
	}
	if ((flags & kParamValuesChanged) != 0) {
		owner_->rescanValues.store(true);
	}
	if ((flags & (kLatencyChanged | kReloadComponent)) != 0 && owner_->roads.requestRestart != nullptr) {
		owner_->roads.requestRestart(owner_->roads.ctx);
	}
	if (owner_->roads.requestMainThread != nullptr) {
		owner_->roads.requestMainThread(owner_->roads.ctx);
	}
	return kResultOk;
}
IMPLEMENT_FUNKNOWN_METHODS(Handler, IComponentHandler, IComponentHandler::iid)

bool scanVst3Bundle(const std::string& path, Vst3BundleInfo* out, std::string* error) {
	std::string err;
	const auto m = loadModule(path, &err);
	if (!m) {
		if (error != nullptr) {
			*error = err;
		}
		return false;
	}
	out->classes = classesOf(m->factory, &out->vendor);
	return true;
}

Vst3Guest::Vst3Guest() : d_(std::make_unique<Impl>()) {}

void Vst3Guest::Impl::teardown() {
	active = false;
	if (processor && component) {
		processor->setProcessing(false);
		component->setActive(false);
	}
	if (controller) {
		controller->setComponentHandler(nullptr);
	}
	if (handler) {
		handler->detach();
	}
	if (componentProxy && controllerProxy) {
		componentProxy->disconnect(U::cast<IConnectionPoint>(controller));
		controllerProxy->disconnect(U::cast<IConnectionPoint>(component));
	}
	if (component) {
		if (auto b = U::cast<IPluginBase>(component)) {
			b->terminate();
		}
	}
	if (controller && !controllerIsComponent) {
		if (auto b = U::cast<IPluginBase>(controller)) {
			b->terminate();
		}
	}
	controller.reset();
	processor.reset();
	component.reset();
	componentProxy.reset();
	controllerProxy.reset();
	handler.reset();
}

Vst3Guest::~Vst3Guest() { d_->teardown(); }

OpenResult openVst3Plugin(const std::string& path, const std::string& classId, const HostRoads& roads) {
	OpenResult r;
	std::string err;
	const auto module = loadModule(path, &err);
	if (!module) {
		r.error = err;
		return r;
	}
	std::string vendor;
	const auto classes = classesOf(module->factory, &vendor);
	const Vst3ClassInfo* pick = nullptr;
	for (const auto& c : classes) {
		if (!c.isAudioModule()) {
			continue;
		}
		if (!classId.empty() ? (c.classId == classId) : (pick == nullptr || (!pick->isEffect() && c.isEffect()))) {
			pick = &c;
			if (!classId.empty()) {
				break;
			}
		}
	}
	if (pick == nullptr) {
		r.error = classId.empty() ? "the file has no audio module class" : "the file does not hold class " + classId;
		return r;
	}
	std::unique_ptr<Vst3Guest> g(new Vst3Guest());
	Vst3Guest::Impl& d = *g->d_;
	d.module = module;
	d.roads = roads;
	d.id = pick->classId;
	d.path = path;
	d.name = pick->name;
	d.host = owned(new HostApplication());
	if (auto f3 = U::cast<IPluginFactory3>(module->factory)) {
		f3->setHostContext(d.host.get());
	}
	TUID cid {};
	uidOfHex(pick->classId, cid);
	void* obj = nullptr;
	if (module->factory->createInstance(cid, IComponent::iid, &obj) != kResultTrue || obj == nullptr) {
		r.error = "the factory could not create the component";
		return r;
	}
	d.component = owned(static_cast<IComponent*>(obj));
	if (d.component->initialize(d.host.get()) != kResultOk) {
		r.error = "the component refused to initialise";
		d.component.reset();
		return r;
	}
	d.processor = U::cast<IAudioProcessor>(d.component);
	if (!d.processor) {
		r.error = "the component is not an audio processor";
		return r;
	}
	// THE CONTROLLER: the component itself when it is both, else its own class, created and initialised the same way, and connected through a proxy each way.
	if (d.component->queryInterface(IEditController::iid, reinterpret_cast<void**>(&d.controller)) == kResultTrue && d.controller) {
		d.controllerIsComponent = true;
	} else {
		TUID ccid {};
		if (d.component->getControllerClassId(ccid) == kResultTrue) {
			void* c = nullptr;
			if (module->factory->createInstance(ccid, IEditController::iid, &c) == kResultTrue && c != nullptr) {
				d.controller = owned(static_cast<IEditController*>(c));
				if (auto b = U::cast<IPluginBase>(d.controller)) {
					b->initialize(d.host.get());
				}
			}
		}
		if (d.controller) {
			auto a = U::cast<IConnectionPoint>(d.component);
			auto b = U::cast<IConnectionPoint>(d.controller);
			if (a && b) {
				d.componentProxy = owned(new Steinberg::Vst::ConnectionProxy(a));
				d.controllerProxy = owned(new Steinberg::Vst::ConnectionProxy(b));
				d.componentProxy->connect(b);
				d.controllerProxy->connect(a);
			}
		}
	}
	if (!d.controller) {
		r.error = "the plugin has no edit controller";
		return r;
	}
	d.handler = owned(new Handler(&d));
	d.controller->setComponentHandler(d.handler.get());
	// the controller learns the processor's state (what a host does after creating the pair)
	{
		MemoryStream s;
		if (d.component->getState(&s) == kResultTrue) {
			int64 pos = 0;
			s.seek(0, IBStream::kIBSeekSet, &pos);
			d.controller->setComponentState(&s);
		}
	}
	const int32 n = d.controller->getParameterCount();
	for (int32 i = 0; i < n; ++i) {
		ParameterInfo pi {};
		if (d.controller->getParameterInfo(i, pi) != kResultTrue) {
			continue;
		}
		HostedPlugin::ParamInfo p;
		p.id = pi.id;
		p.name = utf8(pi.title);
		p.min = 0.0;
		p.max = 1.0;
		p.def = pi.defaultNormalizedValue;
		p.stepped = pi.stepCount > 0;
		p.modulatable = false;
		p.readOnly = (pi.flags & ParameterInfo::kIsReadOnly) != 0;
		p.hidden = (pi.flags & ParameterInfo::kIsHidden) != 0;
		p.automatable = (pi.flags & ParameterInfo::kCanAutomate) != 0 && !p.readOnly;
		d.indexOfId[p.id] = i;
		d.declared.push_back(std::move(p));
	}
	d.inBuses = d.component->getBusCount(kAudio, kInput);
	d.outBuses = d.component->getBusCount(kAudio, kOutput);
	r.plugin = std::move(g);
	return r;
}

bool Vst3Guest::activate(double sampleRate, int maxFrames) {
	Impl& d = *d_;
	deactivate();
	if (sampleRate <= 0.0 || maxFrames <= 0 || d.inBuses < 1 || d.outBuses < 1) {
		return false;
	}
	// ONE STEREO IN, ONE STEREO OUT: asked for, and checked as granted
	SpeakerArrangement arr = SpeakerArr::kStereo;
	d.processor->setBusArrangements(&arr, 1, &arr, 1);
	SpeakerArrangement gotIn = 0, gotOut = 0;
	d.processor->getBusArrangement(kInput, 0, gotIn);
	d.processor->getBusArrangement(kOutput, 0, gotOut);
	d.stereo = SpeakerArr::getChannelCount(gotIn) == 2 && SpeakerArr::getChannelCount(gotOut) == 2;
	if (!d.stereo || d.inBuses > static_cast<int32>(kMaxBuses) || d.outBuses > static_cast<int32>(kMaxBuses)) {
		return false;
	}
	ProcessSetup setup {};
	setup.processMode = kRealtime;
	setup.symbolicSampleSize = kSample32;
	setup.maxSamplesPerBlock = maxFrames;
	setup.sampleRate = sampleRate;
	if (d.processor->canProcessSampleSize(kSample32) != kResultTrue || d.processor->setupProcessing(setup) != kResultOk) {
		return false;
	}
	for (int32 i = 0; i < d.inBuses; ++i) {
		d.component->activateBus(kAudio, kInput, i, i == 0);
	}
	for (int32 i = 0; i < d.outBuses; ++i) {
		d.component->activateBus(kAudio, kOutput, i, i == 0);
	}
	if (d.component->setActive(true) != kResultOk) {
		return false;
	}
	d.processor->setProcessing(true);
	const auto n = static_cast<size_t>(maxFrames);
	d.inL.assign(n, 0.0f);
	d.inR.assign(n, 0.0f);
	d.outL.assign(n, 0.0f);
	d.outR.assign(n, 0.0f);
	d.sampleRate = sampleRate;
	d.maxFrames = maxFrames;
	d.pendingCount = 0;
	d.elapsed = 0;
	d.active = true;
	return true;
}

void Vst3Guest::deactivate() {
	Impl& d = *d_;
	if (!d.active) {
		return;
	}
	d.active = false;
	d.processor->setProcessing(false);
	d.component->setActive(false);
}

const std::string& Vst3Guest::format() const { return d_->format; }
const std::string& Vst3Guest::pluginId() const { return d_->id; }
const std::string& Vst3Guest::path() const { return d_->path; }
const std::string& Vst3Guest::displayName() const { return d_->name; }

// STATE: two parts, the processor's then the controller's, each length-prefixed (u32 little-endian) behind a four-byte tag. On load the processor's part also goes to the controller (`setComponentState`).
bool Vst3Guest::saveState(std::vector<uint8_t>& out) {
	Impl& d = *d_;
	MemoryStream comp, ctrl;
	if (d.component->getState(&comp) != kResultTrue) {
		return false;
	}
	d.controller->getState(&ctrl);
	out.clear();
	auto put32 = [&](uint32_t v) {
		for (int i = 0; i < 4; ++i) {
			out.push_back(static_cast<uint8_t>(v >> (8 * i)));
		}
	};
	const char tag[4] = {'V', '3', 'S', '1'};
	out.insert(out.end(), tag, tag + 4);
	put32(static_cast<uint32_t>(comp.getSize()));
	out.insert(out.end(), comp.getData(), comp.getData() + comp.getSize());
	put32(static_cast<uint32_t>(ctrl.getSize()));
	out.insert(out.end(), ctrl.getData(), ctrl.getData() + ctrl.getSize());
	return true;
}

bool Vst3Guest::loadState(const uint8_t* data, size_t bytes) {
	Impl& d = *d_;
	if (bytes < 12 || std::memcmp(data, "V3S1", 4) != 0) {
		return false;
	}
	auto get32 = [&](size_t at) {
		return static_cast<uint32_t>(data[at]) | static_cast<uint32_t>(data[at + 1]) << 8 | static_cast<uint32_t>(data[at + 2]) << 16 | static_cast<uint32_t>(data[at + 3]) << 24;
	};
	const size_t compLen = get32(4);
	if (8 + compLen + 4 > bytes) {
		return false;
	}
	const size_t ctrlLen = get32(8 + compLen);
	if (12 + compLen + ctrlLen > bytes) {
		return false;
	}
	std::vector<uint8_t> comp(data + 8, data + 8 + compLen), ctrl(data + 12 + compLen, data + 12 + compLen + ctrlLen);
	MemoryStream cs(comp.data(), static_cast<TSize>(comp.size()));
	if (d.component->setState(&cs) != kResultTrue) {
		return false;
	}
	int64 pos = 0;
	cs.seek(0, IBStream::kIBSeekSet, &pos);
	d.controller->setComponentState(&cs);
	if (!ctrl.empty()) {
		MemoryStream ts(ctrl.data(), static_cast<TSize>(ctrl.size()));
		d.controller->setState(&ts);
	}
	d.rescanValues.store(true);
	return true;
}

std::vector<HostedPlugin::ParamInfo> Vst3Guest::params() { return d_->declared; }

bool Vst3Guest::paramInfo(uint32_t id, ParamInfo* out) {
	const auto it = d_->indexOfId.find(id);
	if (it == d_->indexOfId.end()) {
		return false;
	}
	*out = d_->declared[static_cast<size_t>(
		std::find_if(d_->declared.begin(), d_->declared.end(), [&](const ParamInfo& p) { return p.id == id; }) - d_->declared.begin())];
	return true;
}

bool Vst3Guest::valueText(uint32_t id, double value, std::string* out) {
	String128 s {};
	if (d_->controller->getParamStringByValue(id, value, s) != kResultTrue) {
		return false;
	}
	*out = utf8(s);
	return true;
}

bool Vst3Guest::paramValue(uint32_t id, double* out) {
	if (d_->indexOfId.find(id) == d_->indexOfId.end()) {
		return false;
	}
	*out = d_->controller->getParamNormalized(id);
	return true;
}

bool Vst3Guest::setControllerValue(uint32_t id, double normalised) {
	return d_->controller->setParamNormalized(id, std::clamp(normalised, 0.0, 1.0)) == kResultOk;
}

Vst3Guest::HandlerCounts Vst3Guest::handlerCounts() const {
	HandlerCounts c;
	c.begins = d_->begins.load();
	c.performs = d_->performs.load();
	c.ends = d_->ends.load();
	c.restarts = d_->restarts.load();
	c.lastRestartFlags = d_->lastRestart.load();
	return c;
}

bool Vst3Guest::stereoAccepted() const { return d_->stereo; }

void Vst3Guest::queueParamValue(uint32_t id, double value) {
	Impl& d = *d_;
	for (size_t i = 0; i < d.pendingCount; ++i) {
		if (d.pending[i].first == id) {
			d.pending[i].second = value;
			return;
		}
	}
	if (d.pendingCount < d.pending.size()) {
		d.pending[d.pendingCount++] = {id, value};
	}
}

void Vst3Guest::queueParamMod(uint32_t, double) {} // never called: nonDestructiveMod() is false
void Vst3Guest::setParamIndication(uint32_t, bool, bool, const char*) {} // VST3 has no such call; level 1 over VST3 is a host-context offer, a later design

size_t Vst3Guest::takeEvents(GuestEvent* out, size_t capacity) {
	Impl& d = *d_;
	const size_t n = std::min(capacity, d.eventCount);
	for (size_t i = 0; i < n; ++i) {
		out[i] = d.events[i];
	}
	d.eventCount = 0;
	return n;
}

HostedPlugin::GuiKind Vst3Guest::guiKind() {
	IPtr<IPlugView> v = owned(d_->controller->createView(ViewType::kEditor));
	if (!v) {
		return GuiKind::None;
	}
	return v->isPlatformTypeSupported(kPlatformTypeX11EmbedWindowID) == kResultTrue ? GuiKind::Embedded : GuiKind::None;
}
bool Vst3Guest::guiOpen(uint64_t, double, uint32_t*, uint32_t*) { return false; } // not in this stage
bool Vst3Guest::guiOpenFloating(uint64_t, double) { return false; }
bool Vst3Guest::guiOpen() const { return false; }
bool Vst3Guest::guiCanResize() { return false; }
bool Vst3Guest::guiSetSize(uint32_t*, uint32_t*) { return false; }
bool Vst3Guest::guiRescale(double, uint32_t*, uint32_t*) { return false; }
void Vst3Guest::guiShow() {}
void Vst3Guest::guiHide() {}
void Vst3Guest::guiClose() {}
void Vst3Guest::onMainThread() {}
void Vst3Guest::onTimer(uint32_t) {}
void Vst3Guest::onFd(int, uint32_t) {}

void Vst3Guest::setTransport(const HostTransport& t) { d_->transport = t; }
uint32_t Vst3Guest::latencySamples() { return d_->processor->getLatencySamples(); }
bool Vst3Guest::tailSamples(uint32_t* out) {
	const uint32 t = d_->processor->getTailSamples();
	*out = t == kInfiniteTail ? kTailInfinite : t;
	return true;
}

bool Vst3Guest::paramsRescanPending(bool* values) const noexcept {
	if (values != nullptr) {
		*values = d_->rescanValues.load();
	}
	return d_->rescanDecls.load() || d_->rescanValues.load();
}
void Vst3Guest::paramsRescanHandled() {
	d_->rescanDecls.store(false);
	d_->rescanValues.store(false);
}

bool Vst3Guest::declaration(Declaration*, std::string* why, std::vector<uint32_t>*) {
	if (why != nullptr) {
		*why = "a VST3 plugin has no declaration";
	}
	return false;
}
bool Vst3Guest::queueControlValue(uint32_t, double) { return false; }
bool Vst3Guest::queueControlMod(uint32_t, double, double) { return false; }

uint32_t Vst3Guest::eventsInLastBlock() const noexcept { return d_->lastBlockEvents; }

// ONE BLOCK (<= maxFrames): the values the device queued and the edits the plugin's own controller made go in as one point each at offset 0 (a second value for an id is a second point); what the plugin wrote to
// its output queues, and the gestures, come out as GuestEvents. `frames == 0` is a flush: a process call with no samples, which VST3 allows for exchanging parameter changes.
bool Vst3Guest::Impl::runBlock(float* left, float* right, int frames) {
	inChanges.clear();
	outChanges.clear();
	uint32_t carried = 0;
	for (size_t i = 0; i < pendingCount; ++i) {
		carried += inChanges.add(pending[i].first, std::clamp(pending[i].second, 0.0, 1.0), 0) ? 1u : 0u;
	}
	pendingCount = 0;
	for (uint32_t t = ringTail.load(std::memory_order_relaxed); t != ringHead.load(std::memory_order_acquire); ++t) {
		const Edit& e = ring[t % kEditRing];
		if (e.kind == Edit::Perform) {
			carried += inChanges.add(e.id, e.value, 0) ? 1u : 0u;
			addEvent(GuestEvent::Kind::Value, e.id, e.value);
		} else {
			addEvent(e.kind == Edit::Begin ? GuestEvent::Kind::GestureBegin : GuestEvent::Kind::GestureEnd, e.id, 0.0);
		}
		ringTail.store(t + 1, std::memory_order_release);
	}
	lastBlockEvents = carried;
	if (!active) {
		return false;
	}
	const auto n = static_cast<size_t>(frames);
	if (frames > 0) {
		std::copy(left, left + n, inL.begin());
		std::copy(right, right + n, inR.begin());
	}
	float* ins[2] = {inL.data(), inR.data()};
	float* outs[2] = {outL.data(), outR.data()};
	std::array<AudioBusBuffers, kMaxBuses> inBus {}, outBus {};
	inBus[0].numChannels = 2;
	inBus[0].channelBuffers32 = ins;
	outBus[0].numChannels = 2;
	outBus[0].channelBuffers32 = outs;
	context = {};
	context.sampleRate = sampleRate;
	context.projectTimeSamples = elapsed;
	context.continousTimeSamples = elapsed;
	context.state = 0;
	if (transport.playing) {
		context.state |= ProcessContext::kPlaying;
	}
	if (transport.tempoBpm > 0.0) {
		context.state |= ProcessContext::kTempoValid;
		context.tempo = transport.tempoBpm;
	}
	if (transport.signatureDenominator > 0) {
		context.state |= ProcessContext::kTimeSigValid;
		context.timeSigNumerator = static_cast<int32>(transport.signatureNumerator);
		context.timeSigDenominator = static_cast<int32>(transport.signatureDenominator);
	}
	if (!std::isnan(transport.songBeats)) {
		context.state |= ProcessContext::kProjectTimeMusicValid;
		context.projectTimeMusic = transport.songBeats;
	}
	ProcessData data {};
	data.processMode = kRealtime;
	data.symbolicSampleSize = kSample32;
	data.numSamples = frames;
	data.numInputs = inBuses;
	data.numOutputs = outBuses;
	data.inputs = inBus.data();
	data.outputs = outBus.data();
	data.inputParameterChanges = &inChanges;
	data.outputParameterChanges = &outChanges;
	data.processContext = &context;
	const tresult res = processor->process(data);
	for (size_t q = 0; q < outChanges.size(); ++q) {
		const FixedQueue& qu = outChanges.at(q);
		if (qu.count > 0) {
			addEvent(GuestEvent::Kind::Value, qu.id, qu.points[static_cast<size_t>(qu.count - 1)].second);
		}
	}
	if (res != kResultOk && res != kResultTrue) {
		return false;
	}
	if (frames > 0) {
		std::copy(outL.begin(), outL.begin() + frames, left);
		std::copy(outR.begin(), outR.begin() + frames, right);
	}
	elapsed += frames;
	return true;
}

bool Vst3Guest::processStereo(float* left, float* right, int frames) {
	Impl& d = *d_;
	if (!d.active) {
		return false;
	}
	d.eventCount = 0;
	bool ok = true;
	for (int at = 0; at < frames; at += d.maxFrames) {
		ok = d.runBlock(left + at, right + at, std::min(d.maxFrames, frames - at)) && ok;
	}
	return ok;
}

void Vst3Guest::flushParams() {
	Impl& d = *d_;
	d.eventCount = 0;
	if (d.active) {
		(void)d.runBlock(nullptr, nullptr, 0);
	}
}

void Vst3Guest::resetPlugin() {
	Impl& d = *d_;
	if (d.active) {
		d.processor->setProcessing(false);
		d.processor->setProcessing(true);
	}
}

} // namespace feathers::hosting
