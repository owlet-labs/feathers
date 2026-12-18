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

#include "hosting/mpsc_ring.h"
#include "hosting/vst3_module.h"
#include "hosting/vst3_optin.h"

#include "public.sdk/source/common/memorystream.h"
#include "public.sdk/source/vst/hosting/connectionproxy.h"
#include "public.sdk/source/vst/hosting/hostclasses.h"
#include "public.sdk/source/vst/hosting/module.h"
#include "public.sdk/source/vst/utility/stringconvert.h"
#include "pluginterfaces/base/funknownimpl.h"
#include "pluginterfaces/gui/iplugview.h"
#include "pluginterfaces/gui/iplugviewcontentscalesupport.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/vst/ivstevents.h"
#include "pluginterfaces/vst/ivstmessage.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "pluginterfaces/vst/ivstprocesscontext.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <map>
#include <thread>
#include <utility>

// NOT IN THIS STAGE (each is a stage of the full backend, see the plan): the editor (`IPlugView` needs a host-side `IPlugFrame` and, on Linux, an `Linux::IRunLoop`: the host
// lends its file descriptors and timers through `registerEventHandler` / `registerTimer`, which is the same multiplexing the CLAP guest's `posix-fd-support` and `timer-support` ride);
// buses other than one stereo (or mono) in, which an instrument may lack, and one stereo (or mono) out, and the event bus of an instrument for notes (a note event bus, not MIDI controllers or output events); Windows and macOS loading; the scan directory (this opens a path it is given); the `.moduleinfo.json` fast scan;
// `IUnitInfo` programs; `IParameterFunctionName` (the bypass parameter), `IContextMenu`; sample-accurate points inside a block (one point at offset 0 per value here).

namespace feathers::hosting {

namespace {

using namespace Steinberg;
using namespace Steinberg::Vst;

constexpr size_t kQueueCapacity = 64; // values (and edits) one block can carry, per direction
constexpr size_t kPointsPerQueue = 8;
constexpr size_t kEditRing = 256; // a power of two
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

// A FIXED-CAPACITY `IEventList` for the notes of one block (the SDK's list grows a vector). Reference counting is nominal: the object lives in the guest.
constexpr size_t kNoteCapacity = 256; // note events a block can carry
constexpr size_t kNoteReserve = 64;   // of them, kept for ends: a start stops being taken before the list is full, so the ends of notes already sounding always have room
constexpr size_t kHeldCapacity = 128; // notes tracked as started and not ended
class FixedEvents final : public IEventList {
public:
	void clear() { used = 0; }
	bool push(const Event& e) {
		if (used >= items.size()) {
			return false;
		}
		items[used++] = e;
		return true;
	}
	[[nodiscard]] size_t size() const { return used; }
	int32 PLUGIN_API getEventCount() override { return static_cast<int32>(used); }
	tresult PLUGIN_API getEvent(int32 index, Event& e) override {
		if (index < 0 || static_cast<size_t>(index) >= used) {
			return kResultFalse;
		}
		e = items[static_cast<size_t>(index)];
		return kResultTrue;
	}
	tresult PLUGIN_API addEvent(Event&) override { return kResultFalse; } // a plugin's output events: no output event bus is activated
	tresult PLUGIN_API queryInterface(const TUID iid, void** obj) override {
		QUERY_INTERFACE(iid, obj, FUnknown::iid, IEventList)
		QUERY_INTERFACE(iid, obj, IEventList::iid, IEventList)
		*obj = nullptr;
		return kNoInterface;
	}
	uint32 PLUGIN_API addRef() override { return 1; }
	uint32 PLUGIN_API release() override { return 1; }

private:
	std::array<Event, kNoteCapacity> items {};
	size_t used = 0;
};

bool hasToken(const std::string& subCategories, const char* token) {
	size_t from = 0;
	while (from <= subCategories.size()) {
		const size_t at = subCategories.find('|', from);
		const std::string part = subCategories.substr(from, at == std::string::npos ? std::string::npos : at - from);
		if (part == token) {
			return true;
		}
		if (at == std::string::npos) {
			break;
		}
		from = at + 1;
	}
	return false;
}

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
	enum Kind : uint8_t { Begin, Perform, End, Output } kind = Perform; // Output: a value the PROCESSOR wrote to its output queue (the controller is told it)
	uint32_t id = 0;
	double value = 0.0;
};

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

IPtr<IPluginFactory> factoryOf(const Vst3Library& lib) { return IPtr<IPluginFactory>(static_cast<IPluginFactory*>(lib.factory())); }

// A CLASS WHOSE SUB-CATEGORIES SAY NEITHER "Fx" NOR "Instrument" IS DECIDED BY ITS BUSES: audio in and out is an effect, an event in and an audio out with no audio in is an instrument. Plugins that
// leave the category empty (or list only a style, "Reverb") are common enough that refusing them for it would turn working plugins away. The word is put first, so `isEffect` and the scanner read it as
// they read a declared one; a plugin that declares neither bus shape stays as it was. The component is made, asked, and let go (a throwaway on the message thread, as a scan already is).
void classifyByBuses(IPluginFactory* f, Vst3ClassInfo& c) {
	if (!c.isAudioModule() || hasToken(c.subCategories, "Fx") || hasToken(c.subCategories, "Instrument")) {
		return;
	}
	TUID cid {};
	void* obj = nullptr;
	if (!uidOfHex(c.classId, cid) || f->createInstance(cid, IComponent::iid, &obj) != kResultTrue || obj == nullptr) {
		return;
	}
	IPtr<IComponent> comp = owned(static_cast<IComponent*>(obj));
	IPtr<HostApplication> host = owned(new HostApplication());
	if (comp->initialize(host.get()) != kResultOk) {
		return;
	}
	const int32 audioIn = comp->getBusCount(kAudio, kInput);
	const int32 audioOut = comp->getBusCount(kAudio, kOutput);
	const int32 eventIn = comp->getBusCount(kEvent, kInput);
	comp->terminate();
	const char* word = nullptr;
	if (audioIn > 0 && audioOut > 0) {
		word = "Fx";
	}
	else if (eventIn > 0 && audioOut > 0 && audioIn == 0) {
		word = "Instrument";
	}
	if (word != nullptr) {
		c.subCategories = c.subCategories.empty() ? std::string(word) : std::string(word) + "|" + c.subCategories;
	}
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
		classifyByBuses(f, c);
		r.push_back(std::move(c));
	}
	return r;
}

} // namespace

// THE HOST'S IComponentHandler: the plugin's controller tells the host what its own editor did (`beginEdit`, `performEdit`, `endEdit`) and asks for restarts.
// A multi-producer ring carries edits to the audio thread: a controller makes these calls from the thread its editor runs on, which is not always the message thread.
// WHAT THE HANDLER AND THE GUEST SHARE, OWNED BY BOTH: a plugin may keep its handler (and call it from a thread of its own) past the guest's destruction, so the handler never points at the guest itself.
// `close` ends it: calls that arrive after it do nothing, and it waits for the calls that are inside (none blocks: each pushes to the ring, sets a flag or asks a road).
struct Shared {
	MpscRing<Edit, kEditRing> ring; // any thread produces, the audio thread consumes
	std::atomic<uint32_t> begins {0}, performs {0}, ends {0}, restarts {0};
	std::atomic<int32> lastRestart {0};
	std::atomic<bool> rescanDecls {false}, rescanValues {false}, declsDirty {false};
	HostRoads roads;
	std::atomic<bool> alive {true};
	std::atomic<int> inside {0};

	struct Entry {
		explicit Entry(Shared& s) : s_(s) {
			s_.inside.fetch_add(1);
			ok = s_.alive.load();
		}
		~Entry() { s_.inside.fetch_sub(1); }
		Entry(const Entry&) = delete;
		Entry& operator=(const Entry&) = delete;
		bool ok = false;

	private:
		Shared& s_;
	};
	void close() {
		alive.store(false);
		while (inside.load() != 0) {
			std::this_thread::yield();
		}
	}
	void pushEdit(const Edit& e) {
		if (!ring.push(e)) {
			return; // full: dropped, as a full queue is
		}
		if (roads.requestProcess != nullptr) {
			roads.requestProcess(roads.ctx);
		}
	}
};

class Handler final : public IComponentHandler {
public:
	explicit Handler(std::shared_ptr<Shared> shared) : shared_(std::move(shared)) { FUNKNOWN_CTOR }
	~Handler() { FUNKNOWN_DTOR }
	DECLARE_FUNKNOWN_METHODS
	tresult PLUGIN_API beginEdit(ParamID id) override;
	tresult PLUGIN_API performEdit(ParamID id, ParamValue value) override;
	tresult PLUGIN_API endEdit(ParamID id) override;
	tresult PLUGIN_API restartComponent(int32 flags) override;

private:
	std::shared_ptr<Shared> shared_;
};

// **THE HOST'S SIDE OF AN EDITOR**: the IPlugFrame a plugin's view is given (it asks the host to resize through it) and, on Linux, the Linux::IRunLoop the same object offers (the plugin lends the host its file
// descriptors and timers: the host's own loop calls them back). The run loop is the multiplexing the CLAP guest's posix-fd-support and timer-support ride: each registration goes through HostRoads, and a call
// comes back through onFd / onTimer. All MESSAGE THREAD. The frame points at its guest and the guest's close forgets it, so a plugin that keeps the frame past its editor finds a frame that does nothing.
#if defined(__linux__) && !defined(FEATHERS_VST3_NO_RUN_LOOP) // (the second condition lets a Linux build compile the other platforms' road: -DFEATHERS_VST3_NO_RUN_LOOP)
// THE RUN LOOP IS LINUX'S: Linux::IRunLoop (and its handlers' interface ids) are defined by the SDK on Linux only, so this class offers it, and refers to it, only there.
#define FEATHERS_VST3_RUN_LOOP 1
#endif
class PlugFrame final : public IPlugFrame
#if defined(FEATHERS_VST3_RUN_LOOP)
    , public Linux::IRunLoop
#endif
{
public:
	explicit PlugFrame(Vst3Guest::Impl* owner) : impl_(owner) {}
	void detach() { impl_ = nullptr; }
	/// THE EDITOR'S FRAME ANSWERS THE OPT-IN TABLE TOO (some controllers never keep the host context).
	void offer(IPtr<OptInTable> table) { optin_ = std::move(table); }
	tresult PLUGIN_API resizeView(IPlugView* view, ViewRect* newSize) override;
#if defined(FEATHERS_VST3_RUN_LOOP)
	tresult PLUGIN_API registerEventHandler(Linux::IEventHandler* handler, Linux::FileDescriptor fd) override;
	tresult PLUGIN_API unregisterEventHandler(Linux::IEventHandler* handler) override;
	tresult PLUGIN_API registerTimer(Linux::ITimerHandler* handler, Linux::TimerInterval milliseconds) override;
	tresult PLUGIN_API unregisterTimer(Linux::ITimerHandler* handler) override;
#endif
	/// A descriptor the host watches is ready / a timer the host runs fired: the plugin's handlers are called.
	void fdReady(int fd);
	void timerFired(uint32_t id);
	/// WHAT THE PLUGIN LEFT REGISTERED, taken back from the host (a plugin should have done it in removed()).
	void unregisterAll();
	tresult PLUGIN_API queryInterface(const TUID iid, void** obj) override {
		QUERY_INTERFACE(iid, obj, FUnknown::iid, IPlugFrame)
		QUERY_INTERFACE(iid, obj, IPlugFrame::iid, IPlugFrame)
		if (optin_ != nullptr && obj != nullptr && std::memcmp(iid, kOptInTableIid, 16) == 0) {
			optin_->addRef();
			*obj = static_cast<IOptInTable*>(optin_.get());
			return kResultOk;
		}
#if defined(FEATHERS_VST3_RUN_LOOP)
		QUERY_INTERFACE(iid, obj, Linux::IRunLoop::iid, Linux::IRunLoop)
#endif
		*obj = nullptr;
		return kNoInterface;
	}
	uint32 PLUGIN_API addRef() override { return static_cast<uint32>(++refs_); }
	uint32 PLUGIN_API release() override {
		const int left = --refs_;
		if (left == 0) {
			delete this;
		}
		return static_cast<uint32>(left);
	}

private:
#if defined(FEATHERS_VST3_RUN_LOOP)
	struct FdEntry {
		IPtr<Linux::IEventHandler> handler;
		int fd = -1;
	};
	struct TimerEntry {
		IPtr<Linux::ITimerHandler> handler;
		uint32_t id = 0;
	};
	std::vector<FdEntry> fds_;
	std::vector<TimerEntry> timers_;
#endif
	Vst3Guest::Impl* impl_;
	std::atomic<int> refs_ {1};
	IPtr<OptInTable> optin_;
	bool resizing_ = false;
};

struct Vst3Guest::Impl {
	std::shared_ptr<Vst3Library> module;
	IPtr<FeathersHostContext> host;
	IPtr<OptInTable> optin; // the param-mod-display offer (null when the roads do not make one)
	IPtr<IComponent> component;
	IPtr<IAudioProcessor> processor;
	IPtr<IEditController> controller;
	IPtr<Steinberg::Vst::ConnectionProxy> componentProxy;
	IPtr<Steinberg::Vst::ConnectionProxy> controllerProxy;
	IPtr<Handler> handler;
	bool controllerIsComponent = false;
	std::shared_ptr<Shared> shared = std::make_shared<Shared>();
	HostRoads& roads = shared->roads;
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
	// THE CONTROLLER IS KEPT IN STEP WITH WHAT THE PROCESSOR IS GIVEN (a VST3 host's duty: the plugin's editor, its value text and a read of its value all come from the controller). The audio thread only
	// notes each value it handed over; the message thread applies them to the controller (a controller's calls are not for the audio thread), when it is asked, and before any read of a value.
	MpscRing<Edit, kEditRing> mirror;
	std::atomic<bool> mirrorAsked {false};
	void drainMirror() {
		mirrorAsked.store(false);
		for (Edit e; mirror.pop(e);) {
			if (e.kind == Edit::Output) {
				// WHAT THE PROCESSOR TOLD THE HOST A PARAMETER NOW IS (its state at a load, its own automation) is the host's to hand to the controller, as the contract has it: a controller never given a value has no other way to know it.
				// A control's value that this moved asks for a rescan of the values (a read-only output, a meter, does not).
				const double was = controller->getParamNormalized(e.id);
				controller->setParamNormalized(e.id, e.value);
				if (std::abs(was - e.value) > 1e-9) {
					if (const auto at = indexOfId.find(e.id); at != indexOfId.end() && !declared[static_cast<size_t>(at->second)].readOnly) {
						rescanValues.store(true);
					}
				}
				continue;
			}
			controller->setParamNormalized(e.id, e.value);
		}
	}
	// RAMPS: with rampPoints > 1 a value queued for an id the processor already has arrives as that many points across the block (linear steps to the new value, the last one at 1 - 1/N of the block)
	int rampPoints = 1;
	std::array<std::pair<uint32_t, double>, kQueueCapacity> lastValue {};
	size_t lastCount = 0;
	FixedChanges inChanges, outChanges;
	std::array<GuestEvent, kMaxGuestEvents> events {};
	size_t eventCount = 0;
	// NOTES (an instrument's event input bus). Queued with their sample offsets from the start of the next processStereo; a long call is cut into blocks and each takes the ones that fall in it.
	struct HeldNote {
		int32_t id = -1;
		int16_t port = 0, channel = 0, key = 0;
	};
	bool instrumentClass = false;
	int32 eventInBuses = 0;
	bool takesNotes = false; // an event input bus was activated
	std::array<Event, kNoteCapacity> noteQueue {};
	size_t noteCount = 0;
	uint32_t noteLastOffset = 0;
	std::array<HeldNote, kHeldCapacity> held {};
	size_t heldCount = 0;
	std::atomic<uint32_t> heldShown {0};
	uint32_t notesDropped = 0;
	FixedEvents inEvents;
	FixedEvents outEvents; // handed as the output events: a plugin that writes to it (a legacy CC out, which a host answering no output bus never reads) is told no, and nothing is kept
	// CONTROLLERS (an instrument's CC, bend, pressure and program change): the plugin's IMidiMapping says which parameter each one is, read at activate (message thread); a controller then travels as one point
	// of that parameter's queue at its event's offset, as a parameter change does. What is not mapped is dropped. The audio thread reads the table and never asks the plugin.
	static constexpr int kCtlNumbers = 131; // 0..127 the CCs, 128 channel pressure (kAfterTouch), 129 pitch bend, 130 program change
	static constexpr size_t kCtlCapacity = 256;
	struct CtlSlot {
		ParamID id = 0;
		int32 steps = 0; // the parameter's step count, for a program change
		bool mapped = false;
	};
	struct CtlPoint {
		ParamID id = 0;
		uint32_t offset = 0;
		double value = 0.0;
	};
	std::array<CtlSlot, 16 * kCtlNumbers> ctlMap {};
	std::array<CtlPoint, kCtlCapacity> ctlQueue {};
	size_t ctlCount = 0;
	bool hasProgramParam = false; // a parameter flagged kIsProgramChange: where a program change goes when the mapping gives it none
	ParamID programParam = 0;
	int32 programSteps = 0;
	std::array<bool, 16> sustainDown {}; // a CC 64 at or above 64 was queued and not yet released, per channel: released when the notes are
	void readMidiMap();
	bool queueMidi(const HostedPlugin::HostNote& n, uint32_t time) noexcept;
	// THE EDITOR (message thread)
	IPtr<IPlugView> view;
	IPtr<PlugFrame> frame;
	int guiKindCache = -1; // -1: not asked yet
	void closeView();
	uint32_t lastBlockEvents = 0;
	HostTransport transport;
	int64_t elapsed = 0;
	ProcessContext context {};
	int32 inBuses = 0, outBuses = 0;
	int inChannels = 2, outChannels = 2; // the main buses: one channel or two

	// handler -> audio
	MpscRing<Edit, kEditRing>& ring = shared->ring;
	std::atomic<uint32_t>&begins = shared->begins, &performs = shared->performs, &ends = shared->ends, &restarts = shared->restarts;
	std::atomic<int32>& lastRestart = shared->lastRestart;
	std::atomic<bool>&rescanDecls = shared->rescanDecls, &rescanValues = shared->rescanValues;

	void addEvent(GuestEvent::Kind k, uint32_t pid, double v) {
		if (eventCount < events.size()) {
			GuestEvent& e = events[eventCount++];
			e.kind = k;
			e.id = pid;
			e.value = v;
		}
	}

	bool runBlock(float* left, float* right, int frames, int chunkStart = 0, bool lastChunk = true);
	void teardown();
	/// READ THE CONTROLLER'S PARAMETERS AGAIN into `declared` (message thread): at open, and when the plugin said its declarations changed.
	void readDeclared();
	void refreshIfAsked() {
		if (declsDirty.exchange(false)) {
			readDeclared();
		}
	}
	std::atomic<bool>& declsDirty = shared->declsDirty;
};

tresult PLUGIN_API Handler::beginEdit(ParamID id) {
	Shared::Entry in(*shared_);
	if (in.ok) {
		shared_->begins.fetch_add(1);
		shared_->pushEdit({Edit::Begin, id, 0.0});
	}
	return kResultOk;
}
tresult PLUGIN_API Handler::performEdit(ParamID id, ParamValue value) {
	Shared::Entry in(*shared_);
	if (in.ok) {
		shared_->performs.fetch_add(1);
		shared_->pushEdit({Edit::Perform, id, value});
	}
	return kResultOk;
}
tresult PLUGIN_API Handler::endEdit(ParamID id) {
	Shared::Entry in(*shared_);
	if (in.ok) {
		shared_->ends.fetch_add(1);
		shared_->pushEdit({Edit::End, id, 0.0});
	}
	return kResultOk;
}
tresult PLUGIN_API Handler::restartComponent(int32 flags) {
	Shared::Entry in(*shared_);
	if (!in.ok) {
		return kResultOk;
	}
	Shared& sh = *shared_;
	sh.restarts.fetch_add(1);
	sh.lastRestart.store(flags);
	if ((flags & (kParamTitlesChanged | kIoChanged | kReloadComponent)) != 0) {
		sh.rescanDecls.store(true);
		sh.declsDirty.store(true);
	}
	if ((flags & kParamValuesChanged) != 0) {
		sh.rescanValues.store(true);
	}
	if ((flags & (kLatencyChanged | kReloadComponent)) != 0 && sh.roads.requestRestart != nullptr) {
		sh.roads.requestRestart(sh.roads.ctx);
	}
	if (sh.roads.requestMainThread != nullptr) {
		sh.roads.requestMainThread(sh.roads.ctx);
	}
	return kResultOk;
}
IMPLEMENT_FUNKNOWN_METHODS(Handler, IComponentHandler, IComponentHandler::iid)

bool scanVst3Bundle(const std::string& path, Vst3BundleInfo* out, std::string* error) {
	std::string err;
	const auto m = Vst3Library::load(path, &err);
	if (!m) {
		if (error != nullptr) {
			*error = err;
		}
		return false;
	}
	out->classes = classesOf(factoryOf(*m), &out->vendor);
	return true;
}

// THE CONTROLLER'S MAPPING OF MIDI TO ITS PARAMETERS (message thread): input event bus 0, every channel, every controller number the host forwards.
void Vst3Guest::Impl::readMidiMap() {
	ctlMap.fill(CtlSlot {});
	hasProgramParam = false;
	programParam = 0;
	programSteps = 0;
	ctlCount = 0;
	sustainDown.fill(false);
	if (!controller) {
		return;
	}
	auto stepsOf = [&](ParamID id) -> int32 {
		const auto at = indexOfId.find(id);
		ParameterInfo pi {};
		return at != indexOfId.end() && controller->getParameterInfo(at->second, pi) == kResultTrue ? pi.stepCount : 0;
	};
	if (auto map = U::cast<IMidiMapping>(controller)) {
		for (int ch = 0; ch < 16; ++ch) {
			for (int num = 0; num < kCtlNumbers; ++num) {
				ParamID id = 0;
				if (map->getMidiControllerAssignment(0, static_cast<int16>(ch), static_cast<CtrlNumber>(num), id) == kResultTrue) {
					CtlSlot& slot = ctlMap[static_cast<size_t>(ch * kCtlNumbers + num)];
					slot.id = id;
					slot.mapped = true;
					slot.steps = stepsOf(id);
				}
			}
		}
	}
	for (int32 i = 0, n = controller->getParameterCount(); i < n && !hasProgramParam; ++i) {
		ParameterInfo pi {};
		if (controller->getParameterInfo(i, pi) == kResultTrue && (pi.flags & ParameterInfo::kIsProgramChange) != 0) {
			hasProgramParam = true;
			programParam = pi.id;
			programSteps = pi.stepCount;
		}
	}
}

void Vst3Guest::Impl::readDeclared() {
	declared.clear();
	indexOfId.clear();
	const int32 n = controller->getParameterCount();
	for (int32 i = 0; i < n; ++i) {
		ParameterInfo pi {};
		if (controller->getParameterInfo(i, pi) != kResultTrue) {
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
		// The bypass is the device's own enable, and a program change is a preset road, not a control: neither is offered.
		p.hidden = (pi.flags & (ParameterInfo::kIsHidden | ParameterInfo::kIsBypass | ParameterInfo::kIsProgramChange)) != 0;
		p.automatable = (pi.flags & ParameterInfo::kCanAutomate) != 0 && !p.readOnly;
		indexOfId[p.id] = i;
		declared.push_back(std::move(p));
	}
}

Vst3Guest::Vst3Guest() : d_(std::make_unique<Impl>()) {}

void Vst3Guest::Impl::closeView() {
	if (!view) {
		return;
	}
	view->removed();
	view->setFrame(nullptr);
	if (frame) {
		frame->unregisterAll(); // what the plugin forgot to hand back
		frame->detach();
	}
	view.reset();
	frame.reset();
}

void Vst3Guest::Impl::teardown() {
	closeView();
	active = false;
	if (processor && component) {
		processor->setProcessing(false);
		component->setActive(false);
	}
	if (controller) {
		controller->setComponentHandler(nullptr);
	}
	if (host != nullptr) {
		host->detach(); // the context may live on in the plugin: it hands out no table from here
	}
	if (optin != nullptr) {
		optin->kill(); // a table a plugin kept answers nothing from here, and none of its calls is inside
	}
	shared->close(); // the handler may live on in the plugin: from here its calls do nothing, and none is inside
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
	optin.reset();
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
	const auto module = Vst3Library::load(path, &err);
	if (!module) {
		r.error = err;
		return r;
	}
	const IPtr<IPluginFactory> factory = factoryOf(*module);
	std::string vendor;
	const auto classes = classesOf(factory, &vendor);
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
	d.instrumentClass = hasToken(pick->subCategories, "Instrument") && !hasToken(pick->subCategories, "Fx");
	d.optin = owned(OptInTable::make(roads)); // (owned(nullptr) is a null pointer)
	d.host = owned(new FeathersHostContext(d.optin));
	if (auto f3 = U::cast<IPluginFactory3>(factory)) {
		f3->setHostContext(d.host.get());
	}
	TUID cid {};
	uidOfHex(pick->classId, cid);
	void* obj = nullptr;
	if (factory->createInstance(cid, IComponent::iid, &obj) != kResultTrue || obj == nullptr) {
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
			if (factory->createInstance(ccid, IEditController::iid, &c) == kResultTrue && c != nullptr) {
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
	d.handler = owned(new Handler(d.shared));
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
	d.readDeclared();
	d.inBuses = d.component->getBusCount(kAudio, kInput);
	d.outBuses = d.component->getBusCount(kAudio, kOutput);
	r.plugin = std::move(g);
	return r;
}

bool Vst3Guest::activate(double sampleRate, int maxFrames) {
	Impl& d = *d_;
	deactivate();
	if (sampleRate <= 0.0 || maxFrames <= 0 || d.outBuses < 1) {
		return false;
	}
	// ONE STEREO IN (an instrument may have none), ONE STEREO OUT: asked for, and checked as granted
	const int32 nIn = d.inBuses > 0 ? 1 : 0;
	SpeakerArrangement arr = SpeakerArr::kStereo;
	d.processor->setBusArrangements(nIn != 0 ? &arr : nullptr, nIn, &arr, 1);
	SpeakerArrangement gotIn = 0, gotOut = 0;
	if (nIn != 0) {
		d.processor->getBusArrangement(kInput, 0, gotIn);
	}
	d.processor->getBusArrangement(kOutput, 0, gotOut);
	auto fits = [](SpeakerArrangement a) { const auto c = SpeakerArr::getChannelCount(a); return c == 1 || c == 2; };
	if ((nIn != 0 && !fits(gotIn)) || !fits(gotOut)) {
		// the plugin's own answer is neither mono nor stereo: ask for mono, the other one it may take
		SpeakerArrangement mono = SpeakerArr::kMono;
		d.processor->setBusArrangements(nIn != 0 ? &mono : nullptr, nIn, &mono, 1);
		if (nIn != 0) {
			d.processor->getBusArrangement(kInput, 0, gotIn);
		}
		d.processor->getBusArrangement(kOutput, 0, gotOut);
	}
	d.inChannels = nIn != 0 ? SpeakerArr::getChannelCount(gotIn) : 0;
	d.outChannels = SpeakerArr::getChannelCount(gotOut);
	d.stereo = d.inChannels == 2 && d.outChannels == 2;
	if ((nIn != 0 && !fits(gotIn)) || !fits(gotOut) || d.inBuses > static_cast<int32>(kMaxBuses) || d.outBuses > static_cast<int32>(kMaxBuses)) {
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
	d.eventInBuses = d.component->getBusCount(kEvent, kInput);
	d.takesNotes = d.eventInBuses > 0;
	if (d.takesNotes) {
		d.component->activateBus(kEvent, kInput, 0, true);
		d.readMidiMap();
	}
	if (d.component->setActive(true) != kResultOk) {
		d.takesNotes = false;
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
	d.noteCount = 0;
	d.noteLastOffset = 0;
	d.ctlCount = 0;
	d.heldCount = 0;
	d.heldShown.store(0, std::memory_order_relaxed);
	d.notesDropped = 0;
	d.active = true;
	return true;
}

void Vst3Guest::deactivate() {
	Impl& d = *d_;
	if (!d.active) {
		return;
	}
	d.active = false;
	d.takesNotes = false;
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
	d.drainMirror(); // the controller half of the state is what the processor was given
	MemoryStream comp, ctrl;
	if (d.component->getState(&comp) != kResultTrue) {
		return false;
	}
	if (!d.controllerIsComponent) { // a single component has one state, and its controller half has nothing of its own to add
		d.controller->getState(&ctrl);
	}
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
	if (!d.controllerIsComponent) {
		d.controller->setComponentState(&cs);
	}
	if (!ctrl.empty() && !d.controllerIsComponent) {
		MemoryStream ts(ctrl.data(), static_cast<TSize>(ctrl.size()));
		d.controller->setState(&ts);
	}
	d.rescanValues.store(true);
	return true;
}

std::vector<HostedPlugin::ParamInfo> Vst3Guest::params() {
	d_->refreshIfAsked();
	return d_->declared;
}

bool Vst3Guest::paramInfo(uint32_t id, ParamInfo* out) {
	d_->refreshIfAsked();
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
	d_->drainMirror();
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

void* Vst3Guest::handlerForTest() const {
	IComponentHandler* h = d_->handler.get();
	if (h != nullptr) {
		h->addRef();
	}
	return h;
}

void Vst3Guest::setRampPoints(int points) { d_->rampPoints = std::clamp(points, 1, 8); }

bool Vst3Guest::stereoAccepted() const { return d_->stereo; }
int Vst3Guest::channels(bool input) const { return input ? d_->inChannels : d_->outChannels; }
bool Vst3Guest::isSingleComponent() const { return d_->controllerIsComponent; }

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

namespace {
#if defined(_WIN32)
const FIDString kHostPlatformType = kPlatformTypeHWND;
#elif defined(__APPLE__)
const FIDString kHostPlatformType = kPlatformTypeNSView;
#else
const FIDString kHostPlatformType = kPlatformTypeX11EmbedWindowID;
#endif

// **THE SCALE IS TOLD WHERE THE PLATFORM GIVES A PLUG-IN NO WAY TO LEARN IT, AND NOT ON macOS.** The SDK's own words (pluginterfaces/gui/iplugviewcontentscalesupport.h): the interface "communicates the content scale factor from the host
// to the plug-in view on systems where plug-ins cannot get this information directly like Microsoft Windows", and a plug-in that handles it "needs to scale the width and height of its view by the scale factor". A Cocoa view is sized in
// points and the system scales it for the display (the frame is in points, plugin_frame_cocoa.mm), so a plug-in told the Retina factor there makes a view twice the size it draws, which is a window with a band the plug-in never paints
// (and CLAP's set_scale is skipped on macOS for the same reason, clap_guest.cpp).
#if defined(__APPLE__)
constexpr bool kTellsScale = false;
#else
constexpr bool kTellsScale = true;
#endif
} // namespace

// A VST3 EDITOR IS ONE KIND: a view that goes inside a window of ours (there is no floating one). Asked once and remembered: a plugin is asked to make a view only to say what it can do.
HostedPlugin::GuiKind Vst3Guest::guiKind() {
	Impl& d = *d_;
	if (d.view) {
		return GuiKind::Embedded;
	}
	if (d.guiKindCache < 0) {
		IPtr<IPlugView> v = owned(d.controller->createView(ViewType::kEditor));
		d.guiKindCache = (v && v->isPlatformTypeSupported(kHostPlatformType) == kResultTrue) ? 1 : 0;
	}
	return d.guiKindCache == 1 ? GuiKind::Embedded : GuiKind::None;
}

bool Vst3Guest::guiOpen(uint64_t parent, double scale, uint32_t* width, uint32_t* height) {
	Impl& d = *d_;
	if (d.view) {
		return false;
	}
	IPtr<IPlugView> v = owned(d.controller->createView(ViewType::kEditor));
	if (!v || v->isPlatformTypeSupported(kHostPlatformType) != kResultTrue) {
		return false;
	}
	IPtr<PlugFrame> frame = owned(new PlugFrame(&d));
	frame->offer(d.optin);
	if (kTellsScale) {
		if (auto s = U::cast<IPlugViewContentScaleSupport>(v)) {
			s->setContentScaleFactor(static_cast<float>(scale)); // before it is attached: it sizes itself once
		}
	}
	v->setFrame(frame.get());
	if (v->attached(reinterpret_cast<void*>(static_cast<uintptr_t>(parent)), kHostPlatformType) != kResultOk) {
		v->setFrame(nullptr);
		frame->unregisterAll();
		frame->detach();
		return false;
	}
	ViewRect r {};
	if (v->getSize(&r) != kResultOk) {
		v->removed();
		v->setFrame(nullptr);
		frame->unregisterAll();
		frame->detach();
		return false;
	}
	// **THE VIEW IS TOLD THE SIZE IT REPORTED, ONCE ATTACHED.** A view that has been given a scale factor reports its size at that scale, but a toolkit that makes its own window at attach (Surge XT's, VSTGUI) leaves
	// that window at the unscaled size until it is told a size: it sat in the corner of our frame's child window, the rest of the frame's content never painted (whatever the window showed there at its first draw). The frame
	// is made for exactly this size, so this is the host saying what it holds, as every VST3 host does on attach. A view that already agrees takes it as a no-op.
	{
		ViewRect told = r;
		(void)v->onSize(&told);
	}
	d.view = v;
	d.frame = frame;
	if (width != nullptr) {
		*width = static_cast<uint32_t>(std::max<int32>(0, r.getWidth()));
	}
	if (height != nullptr) {
		*height = static_cast<uint32_t>(std::max<int32>(0, r.getHeight()));
	}
	return true;
}

bool Vst3Guest::guiOpenFloating(uint64_t, double) { return false; } // VST3 has no floating editor
bool Vst3Guest::guiOpen() const { return static_cast<bool>(d_->view); }
bool Vst3Guest::guiCanResize() { return d_->view && d_->view->canResize() == kResultTrue; }

bool Vst3Guest::guiSetSize(uint32_t* width, uint32_t* height) {
	Impl& d = *d_;
	if (!d.view || width == nullptr || height == nullptr) {
		return false;
	}
	ViewRect r(0, 0, static_cast<int32>(*width), static_cast<int32>(*height));
	d.view->checkSizeConstraint(&r); // the nearest size it takes (it may leave the rectangle as it was)
	if (d.view->onSize(&r) != kResultOk) {
		return false;
	}
	*width = static_cast<uint32_t>(std::max<int32>(0, r.getWidth()));
	*height = static_cast<uint32_t>(std::max<int32>(0, r.getHeight()));
	return true;
}

bool Vst3Guest::guiRescale(double scale, uint32_t* width, uint32_t* height) {
	Impl& d = *d_;
	auto s = d.view && kTellsScale ? U::cast<IPlugViewContentScaleSupport>(d.view) : nullptr;
	if (!s) {
		return false;
	}
	if (s->setContentScaleFactor(static_cast<float>(scale)) != kResultOk) {
		return false;
	}
	ViewRect r {};
	if (d.view->getSize(&r) != kResultOk) {
		return false;
	}
	if (width != nullptr) {
		*width = static_cast<uint32_t>(std::max<int32>(0, r.getWidth()));
	}
	if (height != nullptr) {
		*height = static_cast<uint32_t>(std::max<int32>(0, r.getHeight()));
	}
	return true;
}

// THE FRAME HAS REACHED THE SIZE THE VIEW SAID: the view is told it, as a host tells it whenever its window is sized (IPlugView::onSize). It was told the same size at attach, when the frame was still at its placeholder size;
// a view that lays itself out from the window it lives in (a toolkit that sizes its child from its parent) needs the word again once the window is the size it asked for. A view that already agrees takes it as a no-op.
void Vst3Guest::guiFrameSized(uint32_t width, uint32_t height) {
	if (!d_->view) {
		return;
	}
	ViewRect r(0, 0, static_cast<int32>(width), static_cast<int32>(height));
	(void)d_->view->onSize(&r);
}
void Vst3Guest::guiShow() {}  // an attached VST3 view is shown: there is no call for it
void Vst3Guest::guiHide() {}
void Vst3Guest::guiClose() { d_->closeView(); }
void Vst3Guest::onMainThread() { d_->drainMirror(); }
void Vst3Guest::onTimer(uint32_t timerId) {
	if (d_->frame) {
		IPtr<PlugFrame> keep = d_->frame;
		keep->timerFired(timerId);
	}
}
void Vst3Guest::onFd(int fd, uint32_t) {
	if (d_->frame) {
		IPtr<PlugFrame> keep = d_->frame;
		keep->fdReady(fd);
	}
}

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
bool Vst3Guest::Impl::runBlock(float* left, float* right, int frames, int chunkStart, bool lastChunk) {
	inChanges.clear();
	outChanges.clear();
	uint32_t carried = 0;
	for (size_t i = 0; i < pendingCount; ++i) {
		const uint32_t pid = pending[i].first;
		const double to = std::clamp(pending[i].second, 0.0, 1.0);
		// A PARAMETER THE PLUGIN DRAWS FROM THE RECORD'S BASE is not written to its controller with the modulated value: its editor draws the base, and a hand's performEdit becomes the base.
		const bool drawnFromBase = optin != nullptr && optin->drawsFromBase(pid);
		if (!drawnFromBase && mirror.push(Edit {Edit::Perform, pid, to}) && !mirrorAsked.exchange(true) && roads.requestMainThread != nullptr) {
			roads.requestMainThread(roads.ctx);
		}
		// THE LAST VALUE THE PROCESSOR WAS GIVEN for this id, so a change can be a ramp of points across the block instead of one step at its start
		size_t at = 0;
		while (at < lastCount && lastValue[at].first != pid) {
			++at;
		}
		const bool known = at < lastCount;
		const double from = known ? lastValue[at].second : to;
		if (known) {
			lastValue[at].second = to;
		} else if (lastCount < lastValue.size()) {
			lastValue[lastCount++] = {pid, to};
		}
		if (rampPoints > 1 && known && frames >= rampPoints && from != to) {
			for (int k = 1; k <= rampPoints; ++k) {
				const int offset = (k - 1) * frames / rampPoints;
				const double v = k == rampPoints ? to : from + (to - from) * static_cast<double>(k) / rampPoints;
				carried += inChanges.add(pid, v, offset) ? 1u : 0u;
			}
		} else {
			carried += inChanges.add(pid, to, 0) ? 1u : 0u;
		}
	}
	pendingCount = 0;
	for (Edit e; ring.pop(e);) {
		if (e.kind == Edit::Perform) {
			carried += inChanges.add(e.id, e.value, 0) ? 1u : 0u;
			for (size_t at = 0; at < lastCount; ++at) {
				if (lastValue[at].first == e.id) {
					lastValue[at].second = e.value; // the plugin's own hand moved it: the next ramp starts there
				}
			}
			addEvent(GuestEvent::Kind::Value, e.id, e.value);
		} else {
			addEvent(e.kind == Edit::Begin ? GuestEvent::Kind::GestureBegin : GuestEvent::Kind::GestureEnd, e.id, 0.0);
		}
	}
	// THE NOTES THAT FALL IN THIS BLOCK, at their offsets from its start (the last block of a call also takes any that were queued past its end, at its last sample)
	inEvents.clear();
	if (takesNotes && frames > 0) {
		for (size_t i = 0; i < noteCount; ++i) {
			Event e = noteQueue[i];
			const int32 t = e.sampleOffset;
			if (t < chunkStart || (t >= chunkStart + frames && !lastChunk)) {
				continue;
			}
			e.sampleOffset = std::clamp(t - chunkStart, 0, frames - 1);
			carried += inEvents.push(e) ? 1u : 0u;
		}
	}
	// THE CONTROLLERS THAT FALL IN THIS BLOCK: one point each, at its offset, for the parameter the plugin mapped it to (in the order queued, which never goes back)
	if (takesNotes && frames > 0) {
		for (size_t i = 0; i < ctlCount; ++i) {
			const CtlPoint& c = ctlQueue[i];
			const auto t = static_cast<int32>(c.offset);
			if (t < chunkStart || (t >= chunkStart + frames && !lastChunk)) {
				continue;
			}
			carried += inChanges.add(c.id, c.value, std::clamp(t - chunkStart, 0, frames - 1)) ? 1u : 0u;
		}
	}
	lastBlockEvents = carried;
	if (!active) {
		return false;
	}
	const auto n = static_cast<size_t>(frames);
	if (frames > 0) {
		std::copy(left, left + n, inL.begin());
		std::copy(right, right + n, inR.begin());
		if (inChannels == 1) {
			for (size_t i = 0; i < n; ++i) {
				inL[i] = 0.5f * (left[i] + right[i]); // a mono input is the sum of the pair
			}
		}
	}
	float* ins[2] = {inL.data(), inR.data()};
	float* outs[2] = {outL.data(), outR.data()};
	std::array<AudioBusBuffers, kMaxBuses> inBus {}, outBus {};
	inBus[0].numChannels = inChannels;
	inBus[0].channelBuffers32 = ins;
	outBus[0].numChannels = outChannels;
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
		if (transport.signatureDenominator > 0 && transport.signatureNumerator > 0) {
			const double barBeats = 4.0 * static_cast<double>(transport.signatureNumerator) / static_cast<double>(transport.signatureDenominator);
			context.state |= ProcessContext::kBarPositionValid;
			context.barPositionMusic = std::floor(transport.songBeats / barBeats) * barBeats; // the start of the bar the position is in, in quarter notes
		}
	}
	ProcessData data {};
	data.processMode = kRealtime;
	data.symbolicSampleSize = kSample32;
	data.numSamples = frames;
	data.numInputs = inBuses;
	data.numOutputs = outBuses;
	data.inputs = inBus.data();
	data.outputs = outBus.data();
	data.inputEvents = takesNotes ? &inEvents : nullptr;
	outEvents.clear();
	data.outputEvents = &outEvents;
	data.inputParameterChanges = &inChanges;
	data.outputParameterChanges = &outChanges;
	data.processContext = &context;
	const tresult res = processor->process(data);
	for (size_t q = 0; q < outChanges.size(); ++q) {
		const FixedQueue& qu = outChanges.at(q);
		if (qu.count > 0) {
			const double last = qu.points[static_cast<size_t>(qu.count - 1)].second;
			if (mirror.push(Edit {Edit::Output, qu.id, last}) && !mirrorAsked.exchange(true) && roads.requestMainThread != nullptr) {
				roads.requestMainThread(roads.ctx);
			}
			addEvent(GuestEvent::Kind::Value, qu.id, last);
		}
	}
	if (res != kResultOk && res != kResultTrue) {
		return false;
	}
	if (frames > 0) {
		// A channel the plugin flags silent holds nothing the host may read: whatever its buffer has is not output.
		for (int c = 0; c < outChannels; ++c) {
			if ((outBus[0].silenceFlags >> c) & 1u) {
				std::fill(outs[c], outs[c] + frames, 0.0f);
			}
		}
		std::copy(outL.begin(), outL.begin() + frames, left);
		std::copy(outChannels == 1 ? outL.begin() : outR.begin(), (outChannels == 1 ? outL.begin() : outR.begin()) + frames, right); // a mono output goes to both sides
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
		ok = d.runBlock(left + at, right + at, std::min(d.maxFrames, frames - at), at, at + d.maxFrames >= frames) && ok;
	}
	d.noteCount = 0; // what was queued has been delivered
	d.ctlCount = 0;
	d.noteLastOffset = 0;
	return ok;
}

void Vst3Guest::flushParams() {
	Impl& d = *d_;
	d.eventCount = 0;
	if (d.active) {
		(void)d.runBlock(nullptr, nullptr, 0);
	}
}

// ---- THE FRAME'S CALLS
tresult PlugFrame::resizeView(IPlugView* view, ViewRect* newSize) {
	if (impl_ == nullptr || newSize == nullptr || impl_->roads.guiRequestResize == nullptr || resizing_) {
		return kResultFalse;
	}
	const auto w = static_cast<uint32_t>(std::max<int32>(0, newSize->getWidth()));
	const auto h = static_cast<uint32_t>(std::max<int32>(0, newSize->getHeight()));
	resizing_ = true; // the view's own onSize (which the host calls next) is not a reason to ask again
	const bool took = impl_->roads.guiRequestResize(impl_->roads.ctx, w, h);
	if (took && view != nullptr) {
		ViewRect told = *newSize;
		view->onSize(&told);
	}
	resizing_ = false;
	return took ? kResultTrue : kResultFalse;
}

#if defined(FEATHERS_VST3_RUN_LOOP)
tresult PlugFrame::registerEventHandler(Linux::IEventHandler* handler, Linux::FileDescriptor fd) {
	if (impl_ == nullptr || handler == nullptr || fd < 0 || impl_->roads.registerFd == nullptr) {
		return kResultFalse;
	}
	const bool watched = std::any_of(fds_.begin(), fds_.end(), [fd](const FdEntry& e) { return e.fd == fd; });
	if (!watched && !impl_->roads.registerFd(impl_->roads.ctx, fd, 1u)) { // readable
		return kResultFalse;
	}
	fds_.push_back(FdEntry {IPtr<Linux::IEventHandler>(handler, true), fd});
	return kResultTrue;
}

tresult PlugFrame::unregisterEventHandler(Linux::IEventHandler* handler) {
	bool any = false;
	for (size_t i = 0; i < fds_.size();) {
		if (fds_[i].handler.get() != handler) {
			++i;
			continue;
		}
		any = true;
		const int fd = fds_[i].fd;
		fds_.erase(fds_.begin() + static_cast<std::ptrdiff_t>(i));
		const bool still = std::any_of(fds_.begin(), fds_.end(), [fd](const FdEntry& e) { return e.fd == fd; });
		if (!still && impl_ != nullptr && impl_->roads.unregisterFd != nullptr) {
			impl_->roads.unregisterFd(impl_->roads.ctx, fd);
		}
	}
	return any ? kResultTrue : kResultFalse;
}

tresult PlugFrame::registerTimer(Linux::ITimerHandler* handler, Linux::TimerInterval milliseconds) {
	if (impl_ == nullptr || handler == nullptr || impl_->roads.registerTimer == nullptr) {
		return kResultFalse;
	}
	const uint32_t id = impl_->roads.registerTimer(impl_->roads.ctx, static_cast<uint32_t>(std::min<Linux::TimerInterval>(milliseconds, 0xFFFFFFFFu)));
	if (id == 0) {
		return kResultFalse;
	}
	timers_.push_back(TimerEntry {IPtr<Linux::ITimerHandler>(handler, true), id});
	return kResultTrue;
}

tresult PlugFrame::unregisterTimer(Linux::ITimerHandler* handler) {
	bool any = false;
	for (size_t i = 0; i < timers_.size();) {
		if (timers_[i].handler.get() != handler) {
			++i;
			continue;
		}
		any = true;
		const uint32_t id = timers_[i].id;
		timers_.erase(timers_.begin() + static_cast<std::ptrdiff_t>(i));
		if (impl_ != nullptr && impl_->roads.unregisterTimer != nullptr) {
			impl_->roads.unregisterTimer(impl_->roads.ctx, id);
		}
	}
	return any ? kResultTrue : kResultFalse;
}

void PlugFrame::fdReady(int fd) {
	std::vector<IPtr<Linux::IEventHandler>> due; // copied first: a handler may unregister itself from its call
	for (const FdEntry& e : fds_) {
		if (e.fd == fd) {
			due.push_back(e.handler);
		}
	}
	for (const auto& h : due) {
		h->onFDIsSet(fd);
	}
}

void PlugFrame::timerFired(uint32_t id) {
	IPtr<Linux::ITimerHandler> due;
	for (const TimerEntry& e : timers_) {
		if (e.id == id) {
			due = e.handler;
		}
	}
	if (due) {
		due->onTimer();
	}
}
#else
void PlugFrame::fdReady(int) {}
void PlugFrame::timerFired(uint32_t) {}
#endif

void PlugFrame::unregisterAll() {
#if defined(FEATHERS_VST3_RUN_LOOP)
	if (impl_ != nullptr) {
		for (const FdEntry& e : fds_) {
			if (impl_->roads.unregisterFd != nullptr) {
				impl_->roads.unregisterFd(impl_->roads.ctx, e.fd);
			}
		}
		for (const TimerEntry& e : timers_) {
			if (impl_->roads.unregisterTimer != nullptr) {
				impl_->roads.unregisterTimer(impl_->roads.ctx, e.id);
			}
		}
	}
	fds_.clear();
	timers_.clear();
#endif
}
// ---- NOTES
namespace {
int16_t channelOf(int16_t c) { return static_cast<int16_t>(std::clamp<int>(c, 0, 15)); }
int16_t pitchOf(int16_t k) { return static_cast<int16_t>(std::clamp<int>(k, 0, 127)); }

Event noteEvent(bool on, uint32_t time, int32_t noteId, int16_t channel, int16_t key, double velocity) {
	Event e {};
	e.busIndex = 0;
	e.sampleOffset = static_cast<int32>(time);
	e.flags = Event::kIsLive;
	if (on) {
		e.type = Event::kNoteOnEvent;
		e.noteOn.channel = channelOf(channel);
		e.noteOn.pitch = pitchOf(key);
		e.noteOn.tuning = 0.0f;
		e.noteOn.velocity = static_cast<float>(std::clamp(velocity, 0.0, 1.0));
		e.noteOn.length = 0;
		e.noteOn.noteId = noteId;
	} else {
		e.type = Event::kNoteOffEvent;
		e.noteOff.channel = channelOf(channel);
		e.noteOff.pitch = pitchOf(key);
		e.noteOff.velocity = 0.0f;
		e.noteOff.noteId = noteId;
		e.noteOff.tuning = 0.0f;
	}
	return e;
}
} // namespace

bool Vst3Guest::takesNotes() const noexcept { return d_->takesNotes; }
bool Vst3Guest::takesControllers() const noexcept { return d_->takesNotes; } // a plugin with an event input is handed what it mapped; the rest of a controller's road is its mapping
bool Vst3Guest::isInstrumentClass() const noexcept { return d_->instrumentClass; }
bool Vst3Guest::hasAudioInput() const noexcept { return d_->inBuses > 0; }
uint32_t Vst3Guest::heldNotes() const noexcept { return static_cast<uint32_t>(d_->heldCount); }
bool Vst3Guest::pedalsHeld() const noexcept {
	for (const bool down : d_->sustainDown) {
		if (down) {
			return true;
		}
	}
	return false;
}
uint32_t Vst3Guest::heldNotesShown() const noexcept { return d_->heldShown.load(std::memory_order_relaxed); }
uint32_t Vst3Guest::notesDropped() const noexcept { return d_->notesDropped; }

// VST3 HAS NO WILDCARD END AND NO CHOKE: an end that names less than a whole note is turned into one end for each held note it matches (a choke is an end), and a start with velocity 0 is an end. A note that
// could not be tracked is not started (it could never be ended). A note expression is VST3's per note id, so an expression for a note with no id is found by its key and channel among the held, or dropped.
bool Vst3Guest::queueNote(const HostNote& n) noexcept {
	Impl& d = *d_;
	if (!d.active || !d.takesNotes) {
		return false;
	}
	const bool end = n.kind == HostNote::Kind::Off || n.kind == HostNote::Kind::Choke || (n.kind == HostNote::Kind::On && n.velocity <= 0.0);
	if (d.noteCount >= (end ? kNoteCapacity : kNoteCapacity - kNoteReserve)) {
		++d.notesDropped;
		return false;
	}
	const uint32_t time = std::max(n.offset, d.noteLastOffset);
	const int16_t port = n.port;
	if (n.kind == HostNote::Kind::Midi) {
		if (!d.queueMidi(n, time)) {
			return false;
		}
		d.noteLastOffset = time;
		return true;
	}
	if (n.kind == HostNote::Kind::Expression) {
		NoteExpressionTypeID type = 0;
		double value = n.value;
		switch (n.expressionId) {
		case 0: type = kVolumeTypeID; break;
		case 1: type = kPanTypeID; break;
		case 2:
			type = kTuningTypeID;
			value = std::clamp(n.value / 240.0 + 0.5, 0.0, 1.0); // semitones, plus or minus 120, to VST3's 0..1
			break;
		case 3: type = kVibratoTypeID; break;
		case 4: type = kExpressionTypeID; break;
		case 5: type = kBrightnessTypeID; break;
		default: return false; // CLAP's pressure has no VST3 note expression
		}
		int32_t id = n.noteId;
		for (size_t i = 0; id < 0 && i < d.heldCount; ++i) {
			if (d.held[i].channel == n.channel && d.held[i].key == n.key) {
				id = d.held[i].id;
			}
		}
		if (id < 0) {
			return false;
		}
		Event e {};
		e.type = Event::kNoteExpressionValueEvent;
		e.sampleOffset = static_cast<int32>(time);
		e.flags = Event::kIsLive;
		e.noteExpressionValue.typeId = type;
		e.noteExpressionValue.noteId = id;
		e.noteExpressionValue.value = value;
		d.noteQueue[d.noteCount++] = e;
	} else if (!end) {
		bool known = false;
		for (size_t i = 0; i < d.heldCount && !known; ++i) {
			known = d.held[i].id == n.noteId && d.held[i].port == port && d.held[i].channel == n.channel && d.held[i].key == n.key;
		}
		if (!known) {
			if (d.heldCount >= kHeldCapacity) {
				++d.notesDropped;
				return false;
			}
			d.held[d.heldCount++] = Impl::HeldNote {n.noteId, port, n.channel, n.key};
		}
		d.noteQueue[d.noteCount++] = noteEvent(true, time, n.noteId, n.channel, n.key, n.velocity);
	} else {
		// AN END IS MATCHED AS CLAP MATCHES IT: -1 in the id, port, channel or key is any. Each held note it matches gets its own end (one that does not fit is counted and stays held).
		for (size_t i = 0; i < d.heldCount;) {
			const Impl::HeldNote& h = d.held[i];
			if ((n.noteId < 0 || h.id == n.noteId) && (port < 0 || h.port == port) && (n.channel < 0 || h.channel == n.channel) && (n.key < 0 || h.key == n.key)) {
				if (d.noteCount >= kNoteCapacity) {
					++d.notesDropped;
					++i;
					continue;
				}
				d.noteQueue[d.noteCount++] = noteEvent(false, time, h.id, h.channel, h.key, 0.0);
				d.held[i] = d.held[--d.heldCount];
			} else {
				++i;
			}
		}
	}
	d.noteLastOffset = time;
	d.heldShown.store(static_cast<uint32_t>(d.heldCount), std::memory_order_relaxed);
	return true;
}

// A RAW MIDI CHANNEL MESSAGE, AS THE PLUGIN'S OWN MAPPING HAS IT (audio thread, no allocation): a CC, channel pressure, a bend or a program change becomes a value of the mapped parameter at the event's offset; a polyphonic
// pressure is VST3's own event. A message the plugin did not map is not taken (false), as is one that finds the list full (counted).
bool Vst3Guest::Impl::queueMidi(const HostedPlugin::HostNote& n, uint32_t time) noexcept {
	const int type = n.midiStatus & 0xF0;
	const int ch = n.channel >= 0 && n.channel < 16 ? n.channel : (n.midiStatus & 0x0F);
	const int d1 = n.midiData1 & 0x7F;
	const int d2 = n.midiData2 & 0x7F;
	if (type == 0xA0) {
		if (noteCount >= kNoteCapacity - kNoteReserve) {
			++notesDropped;
			return false;
		}
		Event e {};
		e.type = Event::kPolyPressureEvent;
		e.sampleOffset = static_cast<int32>(time);
		e.flags = Event::kIsLive;
		e.polyPressure.channel = static_cast<int16>(ch);
		e.polyPressure.pitch = static_cast<int16>(d1);
		e.polyPressure.pressure = static_cast<float>(d2) / 127.0f;
		e.polyPressure.noteId = -1;
		for (size_t i = 0; i < heldCount; ++i) {
			if (held[i].channel == ch && held[i].key == d1) {
				e.polyPressure.noteId = held[i].id;
			}
		}
		noteQueue[noteCount++] = e;
		return true;
	}
	int number = 0;
	double value = 0.0;
	switch (type) {
	case 0xB0: number = d1; value = static_cast<double>(d2) / 127.0; break;
	case 0xD0: number = 128; value = static_cast<double>(d1) / 127.0; break;
	case 0xE0: number = 129; value = static_cast<double>((d2 << 7) | d1) / 16383.0; break;
	case 0xC0: number = 130; break;
	default: return false;
	}
	const CtlSlot& slot = ctlMap[static_cast<size_t>(ch * kCtlNumbers + number)];
	ParamID id = slot.id;
	int32 steps = slot.steps;
	if (!slot.mapped) {
		if (type != 0xC0 || !hasProgramParam) {
			return false;
		}
		id = programParam;
		steps = programSteps;
	}
	if (type == 0xC0) {
		value = steps > 0 ? static_cast<double>(std::min(d1, static_cast<int>(steps))) / static_cast<double>(steps) : static_cast<double>(d1) / 127.0;
	}
	if (ctlCount >= kCtlCapacity) {
		++notesDropped;
		return false;
	}
	ctlQueue[ctlCount++] = CtlPoint {id, time, value};
	if (type == 0xB0 && number == 64) {
		sustainDown[static_cast<size_t>(ch)] = d2 >= 64;
	}
	return true;
}

// WHAT WAITED IS FORGOTTEN (a start that never reached the plugin must not start now), AND AN END GOES FOR EVERY NOTE THE PLUGIN WAS TOLD OF. A note whose start is among what waited was never heard: it gets no end.
void Vst3Guest::releaseNotes() noexcept {
	Impl& d = *d_;
	std::array<bool, kHeldCapacity> skip {};
	for (size_t i = 0; i < d.heldCount; ++i) {
		for (size_t j = 0; j < d.noteCount; ++j) {
			const Event& e = d.noteQueue[j];
			if (e.type == Event::kNoteOnEvent && e.noteOn.noteId == d.held[i].id && e.noteOn.pitch == pitchOf(d.held[i].key) && e.noteOn.channel == channelOf(d.held[i].channel)) {
				skip[i] = true;
			}
		}
	}
	d.noteCount = 0;
	d.ctlCount = 0; // a controller that waited is forgotten with the notes that waited
	d.noteLastOffset = 0;
	if (d.active && d.takesNotes) {
		for (size_t i = 0; i < d.heldCount && d.noteCount < kNoteCapacity; ++i) {
			if (!skip[i]) {
				d.noteQueue[d.noteCount++] = noteEvent(false, 0, d.held[i].id, d.held[i].channel, d.held[i].key, 0.0);
			}
		}
		// A SUSTAIN THAT WAS DOWN IS LET UP (the notes it held would otherwise ring until a pedal that will never come)
		for (size_t ch = 0; ch < 16; ++ch) {
			const Impl::CtlSlot& pedal = d.ctlMap[ch * Impl::kCtlNumbers + 64];
			if (d.sustainDown[ch] && pedal.mapped && d.ctlCount < Impl::kCtlCapacity) {
				d.ctlQueue[d.ctlCount++] = Impl::CtlPoint {pedal.id, 0, 0.0};
			}
			d.sustainDown[ch] = false;
		}
	}
	d.heldCount = 0;
	d.heldShown.store(0, std::memory_order_relaxed);
}

void Vst3Guest::resetPlugin() {
	Impl& d = *d_;
	if (d.active) {
		d.processor->setProcessing(false);
		d.processor->setProcessing(true);
	}
}

} // namespace feathers::hosting
