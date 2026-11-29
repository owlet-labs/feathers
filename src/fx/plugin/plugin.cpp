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

#include "fx/plugin/plugin_types.h"

#include "fx/plugin/plugin_body.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <limits>
#include <memory>
#include <new>
#include <string>
#include <utility>
#include <vector>

namespace feathers::fx::plugin {

namespace {

constexpr uint32_t kNoParam = 0xFFFFFFFFu;
constexpr float kNaN = std::numeric_limits<float>::quiet_NaN();

/// A CONTROL'S 0..1 AGAINST A PARAMETER'S OWN RANGE, and back. ONE FUNCTION FOR BOTH THREADS: the audio thread notes the normalised value it
/// has seen the plugin move a parameter to, and the message thread writes the same number into the control, so the two agree to the bit and
/// the control's arrival is not mistaken for a hand's edit.
float normalOf(double value, double lo, double hi) {
	if (!(hi > lo) || !std::isfinite(value)) {
		return 0.0f;
	}
	return static_cast<float>(std::clamp((value - lo) / (hi - lo), 0.0, 1.0));
}

double valueOf(float normal, double lo, double hi, bool stepped) {
	const double v = lo + static_cast<double>(std::clamp(normal, 0.0f, 1.0f)) * (hi - lo);
	return stepped ? std::round(v) : v;
}

/// HOW A ROUTE REACHES A PARAMETER: as an offset beside its value (`param_mod`), as the value itself (base plus offset, for one the plugin lets a host
/// automate and not modulate), or not at all (hidden, written by the plugin alone, or neither).
enum class Road : uint8_t { None, Offset, Value };
Road roadOf(const hosting::HostedPlugin::ParamInfo& p, bool offsets) {
	if (p.hidden || p.readOnly) {
		return Road::None;
	}
	if (p.modulatable && offsets) {
		return Road::Offset;
	}
	return p.automatable ? Road::Value : Road::None;
}

/// THE AUDIO THREAD'S BOOKKEEPING FOR A CONTROL ON THE VALUE ROAD.
struct ValueState {
	static constexpr size_t kRecent = 4;
	/// What the plugin holds as far as we know (NaN: nothing said yet), the base in the same units, and the last few values we sent: what an echo repeats.
	double sent = std::numeric_limits<double>::quiet_NaN();
	double baseValue = 0.0;
	std::array<double, kRecent> recent { sent, sent, sent, sent };
	size_t at = 0;
	bool offset = false;
	/// A hand is on the parameter in the plugin: nothing is sent over it.
	bool gesture = false;
	/// The base the row is about to show (the plugin moved, or its declaration did), the one it showed then, and how long we have waited.
	float awaiting = std::numeric_limits<float>::quiet_NaN();
	float awaitingFrom = std::numeric_limits<float>::quiet_NaN();
	uint32_t held = 0;

	void remember(double value) {
		sent = value;
		recent[at++ % kRecent] = value;
	}
};

/// WHAT THE AUDIO THREAD KNOWS OF A BINDING, published by the message thread under a sequence number (a seqlock: odd while it writes, and
/// the audio thread keeps its last whole copy when it cannot read a settled one). `epoch` moves whenever the control is bound afresh, even to the
/// same parameter, so the audio thread starts that control's bookkeeping again.
struct SharedSlot {
	std::atomic<uint32_t> id { kNoParam };
	std::atomic<double> min { 0.0 };
	std::atomic<double> max { 1.0 };
	std::atomic<bool> stepped { false };
	std::atomic<Road> road { Road::None };
	/// The normalised value the plugin already holds for a binding made by a touch (not to be sent back), or NaN for a binding the row
	/// is to impose (a loaded body: our row wins).
	std::atomic<float> adopt { kNaN };
	std::atomic<uint32_t> epoch { 0 };
};

struct SlotCopy {
	uint32_t id = kNoParam;
	double min = 0.0;
	double max = 1.0;
	bool stepped = false;
	Road road = Road::None;
	float adopt = kNaN;
	uint32_t epoch = 0;
};

/// WHY A ROUTE ONTO A BANK CONTROL IS REFUSED, from the device's stored row alone (`AudioOps::routeRefusal`): the row mirrors how many controls are
/// bound (`bound`) and which of those the plugin lets a host modulate (`modmask`), so a control bound to nothing, or to a parameter the plugin
/// does not mark modulatable, takes no route and says which.
const char* routeRefusal(const float* fields, size_t present, size_t control) {
	if (control < kFirstBank || control >= kFirstBank + kBankSize) {
		return nullptr;
	}
	const size_t k = control - kFirstBank;
	const auto whole = [&](size_t at) -> long {
		return at < present && fields != nullptr && std::isfinite(fields[at]) ? std::lround(fields[at]) : 0L;
	};
	if (static_cast<long>(k) >= whole(kBoundControl)) {
		return "this control is bound to no parameter of the plugin: start an assign and touch one in the plugin's window";
	}
	if (((whole(kModMaskControl) >> k) & 1L) == 0L) {
		return "the plugin does not allow this parameter to be modulated";
	}
	return nullptr;
}

/// WHY A HOST SLOT IS NOT GIVEN TO A BANK CONTROL (`AudioOps::slotRefusal`): a control bound to no parameter would be a DAW parameter nothing hears, so it takes none (the same
/// mirrored `bound` count the route refusal reads).
const char* slotRefusal(const float* fields, size_t present, size_t control) {
	if (control < kFirstBank || control >= kFirstBank + kBankSize) {
		return nullptr;
	}
	const long bound = kBoundControl < present && fields != nullptr && std::isfinite(fields[kBoundControl]) ? std::lround(fields[kBoundControl]) : 0L;
	return static_cast<long>(control - kFirstBank) >= bound ? "this control is bound to no parameter of the plugin: a host parameter on it would move nothing" : nullptr;
}

/// WHAT THE PLUGIN DID, FOR THE MESSAGE THREAD: a single-producer single-consumer ring of fixed size, written by the audio thread after a block.
struct TouchRing {
	static constexpr size_t kSize = 64;
	std::array<hosting::HostedPlugin::GuestEvent, kSize> slot {};
	std::atomic<size_t> head { 0 };
	std::atomic<size_t> tail { 0 };

	bool push(const hosting::HostedPlugin::GuestEvent& e) {
		const size_t h = head.load(std::memory_order_relaxed);
		if (h - tail.load(std::memory_order_acquire) >= kSize) {
			return false;
		}
		slot[h % kSize] = e;
		head.store(h + 1, std::memory_order_release);
		return true;
	}
	bool pop(hosting::HostedPlugin::GuestEvent* e) {
		const size_t t = tail.load(std::memory_order_relaxed);
		if (t == head.load(std::memory_order_acquire)) {
			return false;
		}
		*e = slot[t % kSize];
		tail.store(t + 1, std::memory_order_release);
		return true;
	}
};

struct OpsPlugin {
	std::unique_ptr<hosting::HostedPlugin> hosted;
	/// What `prepare` was last told, so a plugin opened later (by a body that arrives after it) is activated the same way.
	double rate = 0.0;
	int maxFrames = 0;
	bool prepared = false;
	bool active = false;

	/// THE SAVED BODY, once one has loaded: parsed, and kept as the exact bytes it came as. The bytes are what a save writes
	/// while the plugin it names is not running (missing, or its state refused), so a device that cannot host its plugin still
	/// returns the user's work unchanged.
	bool hasBody = false;
	Body body;
	std::vector<uint8_t> held;
	/// The plugin is loaded but refused the state the body carries: the body stays the truth until it is replaced.
	bool stateRefused = false;
	/// The body names a plugin this build cannot load. The device is a placeholder: dry, with the body kept.
	bool missing = false;
	/// Set when the reason is the blocklist: what the card shows under its status.
	std::string blockedNotice;
	std::string error = "not prepared";

	// --- THE BANK. Message-thread truth: which parameter each control drives. ---
	std::vector<Binding> table;
	size_t boundCount = 0;
	std::array<bool, kBankSize> dead {};
	/// The value of `bound` this device last asked the host to store (-1: not yet).
	int mirroredBound = -1;
	/// **A PLUGIN NOBODY IS PROCESSING IS STILL HEARD.** `wakeAsked`: the plugin asked to be processed and no block has run since; the DAW was asked once. When none comes
	/// within `kFlushAfter` (the device is switched off, the DAW's engine is stopped), the main thread exchanges the events itself (`HostedPlugin::flushParams`).
	/// `guestBusy` keeps that exchange and a block apart: whichever holds it is the plugin's one audio thread.
	static constexpr std::chrono::milliseconds kFlushAfter { 100 };
	std::atomic<bool> wakeAsked { false };
	std::atomic<int64_t> wakeAskedAt { 0 };
	std::atomic<bool> guestBusy { false };
	/// The host timer that brings the main thread back for the exchange (0: none).
	uint32_t wakeTimer = 0;
	/// A bypass ended: the plugin is reset by the next block, before it processes.
	std::atomic<bool> resetOwed { false };
	/// Whether this plugin has ever begun a gesture: one that never does says "touched" with a value alone.
	bool gestures = false;
	/// THE LIST THE CARD SHOWS (`ParamRow`), and what the face reports of the touches and of a full bank.
	std::vector<ParamRow> listed;
	uint32_t listGeneration = 0;
	int64_t lastTouched = -1;
	uint32_t touches = 0;
	uint32_t refusals = 0;
	uint32_t escapes = 0;
	bool full = false;
	/// The assigns editors hold (`holdAssign`), whether Escape put the glow out, and what a hold finds this device by while it stands.
	int assignHolds = 0;
	bool glowEscaped = false;
	std::shared_ptr<OpsPlugin*> alive = std::make_shared<OpsPlugin*>(this);
	/// **A PARAMETER SET DIRECTLY** goes to the audio thread through a ring: the main thread writes `writes`, whoever holds the guest takes them up to it. Until then the
	/// value as written is what `paramValueOf` answers.
	struct Write {
		uint32_t id = 0;
		double value = 0.0;
	};
	static constexpr size_t kWrites = 64;
	std::array<Write, kWrites> writeRing {};
	std::atomic<uint64_t> writes { 0 };
	std::atomic<uint64_t> written { 0 };
	std::vector<Write> unapplied;
	device::LeafServices services {};

	// --- The audio thread's view and its own bookkeeping. ---
	std::array<SharedSlot, kBankSize> shared {};
	std::atomic<uint32_t> seq { 0 };
	std::array<SlotCopy, kBankSize> snap {};
	uint32_t snapSeq = 0xFFFFFFFFu;
	/// Per control: the base last seen, and the normalised value last sent to (or taken from) the plugin. NaN is "not yet".
	std::array<float, kBankSize> seenBase {};
	std::array<float, kBankSize> sentNormal {};
	std::array<float, kBankSize + 3> base {};
	size_t baseCount = 0;
	/// THE RESOLVED ROW (base plus what routes add), handed by `setFields` just after `setBase` in each piece.
	std::array<float, kBankSize + 3> resolved {};
	size_t resolvedCount = 0;
	/// Per control: the `param_mod` offset last handed to the plugin, in its own units (0: none), and how many pieces it has been 0 for.
	std::array<double, kBankSize> lastMod {};
	std::array<uint32_t, kBankSize> quietPieces {};
	/// A BIT PER CONTROL whose offset is moving (set at once, cleared after `kQuietPieces` pieces of none): what the plugin's indication is told.
	std::atomic<uint32_t> modulatedBits { 0 };
	static constexpr uint32_t kQuietPieces = 2048;
	/// The value road (audio thread), what the plugin holds of each control as far as we know (read by the message thread), and which road each takes
	/// (message thread); the quiet controls the list was last made with.
	std::array<ValueState, kBankSize> byValue {};
	std::array<std::atomic<double>, kBankSize> shadow {};
	std::array<Road, kBankSize> takesBy {};
	uint32_t quietListed = 0;
	/// How long a base the row is expected to show is waited for, in pieces.
	static constexpr uint32_t kAwaitPieces = 256;
	/// Message thread: what the plugin was last told about each control (id, mapped, modulated) and the `modmask` last written to the row.
	std::array<uint32_t, kBankSize> indicatedId {};
	std::array<int8_t, kBankSize> indicated {};
	int mirroredMask = -1;
	TouchRing ring;
	/// THE HOST'S CLOCK for the block (`setTransportClock`, audio thread), handed to the plugin on every block; and the plugin's own latency, read after each activate.
	device::TransportClock clock {};
	std::atomic<uint32_t> latency { 0 };
	/// WHAT THE HOST WAS LAST TOLD ITS SLOTS ARE CALLED (`reportSlotCaptions`).
	std::vector<device::HostSlotCaption> sentCaptions;
	/// SAMPLES SINCE THE INPUT LAST CARRIED SOUND (saturating), kept by the audio thread for `holdsTail`. Starts "long ago": a device that has heard nothing holds nothing.
	uint64_t samplesSinceInput = kNeverHeard;
	static constexpr uint64_t kNeverHeard = 1ull << 40;
	// --- THE PLUGIN'S OWN EDITOR (message thread only). ---
	/// The window the editor sits in, ours; null while no editor is open.
	std::unique_ptr<hosting::PluginFrame> frame;
	/// What the plugin offers (read when it was opened), and why there is no editor when there is none.
	hosting::HostedPlugin::GuiKind guiKind = hosting::HostedPlugin::GuiKind::None;
	std::string editorNote;
	bool editorFloating = false;
	/// The descriptor of the frame's connection as the host's loop was asked to watch it (-1: none), and a close the user or the plugin asked for.
	int frameFd = -1;
	bool closeWanted = false;
	/// THE ASSIGN GLOW'S COLOUR (0xRRGGBB), the card's: the host's own mapping colour.
	uint32_t glowRgb = 0x7C86E8;

	OpsPlugin() {
		resolved.fill(kNaN);
		indicatedId.fill(kNoParam);
		seenBase.fill(kNaN);
		sentNormal.fill(kNaN);
		base.fill(kNaN);
	}

	// ---------------------------------------------------------------------------------------------
	// THE PLUGIN'S EDITOR, MESSAGE THREAD
	// ---------------------------------------------------------------------------------------------

	/// WHAT THE EDITOR DOES FOR THE ASSIGN GESTURE: the frame's margin glows while a touch is wanted, and goes quiet when it is not.
	void syncGlow() {
		if (frame != nullptr) {
			frame->setGlow(assignHolds > 0 && !glowEscaped, glowRgb);
		}
	}

	/// **OPEN THE PLUGIN'S EDITOR IN OUR FRAME**, above the host's window `transientFor` (0: none), at `scale`. An embeddable editor goes inside the frame (created
	/// first at a placeholder size, resized to what the plugin reports); one that can only float is opened as the plugin's own window, and the note says so.
	bool openEditor(uint64_t transientFor, double scale, const hosting::PluginFrameMaker& maker) {
		if (hosted == nullptr) {
			editorNote = missing ? "plugin missing" : "no plugin loaded";
			return false;
		}
		if (frame != nullptr || hosted->guiOpen()) {
			return true;
		}
		guiKind = hosted->guiKind();
		editorFloating = false;
		closeWanted = false;
		if (guiKind == hosting::HostedPlugin::GuiKind::None) {
			editorNote = "this plugin has no editor";
			return false;
		}
		if (guiKind == hosting::HostedPlugin::GuiKind::FloatingOnly) {
			editorNote = "this plugin's editor floats in a window of its own";
			if (!hosted->guiOpenFloating(transientFor, scale)) {
				return false;
			}
			editorFloating = true;
			hosted->guiShow();
			return true;
		}
		std::unique_ptr<hosting::PluginFrame> made = maker ? maker(transientFor, "Plugin", 64, 64, scale) : nullptr;
		if (made == nullptr) {
			made = hosting::PluginFrame::create(transientFor, "Plugin", 64, 64, scale);
		}
		if (made == nullptr) {
			editorNote = "no window could be made for the editor";
			return false;
		}
		uint32_t width = 0;
		uint32_t height = 0;
		if (!hosted->guiOpen(made->contentWindow(), scale, &width, &height)) {
			editorNote = "the plugin would not open its editor";
			return false;
		}
		made->setContentSize(width, height);
		hosting::PluginFrame::Callbacks cb;
		cb.ctx = this;
		cb.closeRequested = [](void* c) { static_cast<OpsPlugin*>(c)->closeWanted = true; };
		cb.escape = [](void* c) { static_cast<OpsPlugin*>(c)->escapePressed(); };
		made->setCallbacks(cb);
		frame = std::move(made);
		if (const std::string title = hosted->displayName().empty() ? hosted->pluginId() : hosted->displayName(); !title.empty()) {
			frame->setTitle(title);
		}
		syncGlow();
		frame->show();
		hosted->guiShow();
		// A FRAME WITH A DESCRIPTOR (X11's connection) IS POLLED THROUGH THE HOST'S FD ROAD; one without (Cocoa, Win32: the host's own loop delivers its messages) registers nothing.
		if (frame->fd() >= 0 && services.offers(&device::LeafServices::registerFd)) {
			frameFd = services.registerFd(services.host, services.self, frame->fd(), 1u) ? frame->fd() : -1;
		}
		editorNote.clear();
		return true;
	}

	/// THE HOST'S SCALE CHANGED: the frame's furniture first, then the plugin, whose new size the frame follows.
	void setEditorScale(double scale) {
		if (frame == nullptr || hosted == nullptr) {
			return;
		}
		frame->setScale(scale);
		uint32_t width = static_cast<uint32_t>(frame->contentRect().width);
		uint32_t height = static_cast<uint32_t>(frame->contentRect().height);
		(void)hosted->guiRescale(scale, &width, &height);
		frame->setContentSize(width, height);
	}

	/// **CLOSE IT: the plugin's editor first, then our frame, then the descriptor given back** — never the other way, and the plugin's window is not touched after.
	void closeEditor() {
		if (hosted != nullptr) {
			hosted->guiClose();
		}
		if (frameFd >= 0 && services.offers(&device::LeafServices::unregisterFd)) {
			services.unregisterFd(services.host, services.self, frameFd);
		}
		frameFd = -1;
		frame.reset();
		editorFloating = false;
		closeWanted = false;
	}

	/// THE FRAME'S EVENTS, then a close it asked for.
	void pumpEditor() {
		if (frame != nullptr) {
			frame->pump();
		}
		if (closeWanted) {
			closeEditor();
		}
	}

	/// **WHETHER THE PLUGIN STILL HOLDS SOUND THAT WILL COME OUT WITH NO NEW INPUT** (`AudioOps::holdsTail`), read from what the plugin says about its tail (CLAP's tail
	/// extension, asked each time: it may change). A FINITE TAIL holds for that many samples after the input last sounded, and the lane may sleep only once the output is also
	/// exactly silent (the host's own rule, which this does not replace). AN INFINITE TAIL (0xFFFFFFFF) holds for as long as the plugin is running, with no timeout: it
	/// never finishes by design. NO TAIL EXTENSION holds nothing: the plugin is judged by its output alone, as every device without this op is. AUDIO THREAD.
	[[nodiscard]] bool holdsTail() const {
		if (!active || hosted == nullptr) {
			return false;
		}
		uint32_t tail = 0;
		if (!hosted->tailSamples(&tail)) {
			return false;
		}
		if (tail == hosting::HostedPlugin::kTailInfinite) {
			return true;
		}
		return samplesSinceInput < static_cast<uint64_t>(tail);
	}

	/// OFF THE AUDIO THREAD. Let go of the plugin: deactivate and destroy it.
	void drop() {
		// THE EDITOR BEFORE ANYTHING ELSE: its window is destroyed while the plugin is still whole, and nothing of it is touched afterwards.
		closeEditor();
		stopWakeTimer();
		wakeAsked.store(false, std::memory_order_release);
		resetOwed.store(false, std::memory_order_release);
		gestures = false;
		written.store(writes.load(std::memory_order_relaxed), std::memory_order_release); // values for the plugin going away are nobody's
		unapplied.clear();
		if (hosted != nullptr) {
			hosted->deactivate();
			hosted.reset();
		}
		guiKind = hosting::HostedPlugin::GuiKind::None;
		latency.store(0, std::memory_order_release);
		active = false;
	}

	void activateIfPrepared() {
		active = false;
		if (hosted == nullptr || !prepared) {
			return;
		}
		if (!hosted->activate(rate, maxFrames)) {
			error = "the plugin refused to activate";
			return;
		}
		active = true;
		// THE PLUGIN'S OWN LATENCY, asked now that it is active (the only moment it may change), for the chain to compensate.
		latency.store(hosted->latencySamples(), std::memory_order_release);
		error.clear();
	}

	/// PUT THE BODY'S SAVED STATE INTO THE LOADED PLUGIN. A plugin that refuses it keeps the body as the truth (`stateRefused`).
	void restoreBlob() {
		stateRefused = false;
		if (hasBody && !body.blob.empty() && !hosted->loadState(body.blob.data(), body.blob.size())) {
			stateRefused = true;
		}
	}

	// ---------------------------------------------------------------------------------------------
	// THE BANK, MESSAGE THREAD
	// ---------------------------------------------------------------------------------------------

	[[nodiscard]] int slotOfId(uint32_t id) const {
		for (size_t k = 0; k < boundCount && k < table.size(); ++k) {
			if (!dead[k] && table[k].id == id) {
				return static_cast<int>(k);
			}
		}
		return -1;
	}

	/// PUBLISH CONTROL `k`'s BINDING TO THE AUDIO THREAD (or its absence), under the sequence.
	void publishSlot(size_t k, bool bound, float adopt) {
		seq.fetch_add(1, std::memory_order_acq_rel); // odd: writing
		SharedSlot& s = shared[k];
		if (bound) {
			s.id.store(table[k].id, std::memory_order_relaxed);
			s.min.store(table[k].min, std::memory_order_relaxed);
			s.max.store(table[k].max, std::memory_order_relaxed);
			s.stepped.store(table[k].stepped, std::memory_order_relaxed);
			s.road.store(takesBy[k], std::memory_order_relaxed);
		}
		else {
			s.id.store(kNoParam, std::memory_order_relaxed);
			s.road.store(Road::None, std::memory_order_relaxed);
		}
		s.adopt.store(adopt, std::memory_order_relaxed);
		s.epoch.fetch_add(1, std::memory_order_relaxed);
		seq.fetch_add(1, std::memory_order_release); // even: settled
	}

	/// THE TABLE AS THE BODY HAS IT, against the plugin as it is now: each binding's declaration refreshed from the plugin (its truth), a parameter
	/// the plugin no longer has marked dead (kept for the save, driving nothing), every binding published for the row to impose.
	void applyBindings() {
		table = hasBody ? body.bindings : std::vector<Binding> {};
		if (table.size() > kBankSize) {
			table.resize(kBankSize);
		}
		boundCount = table.size();
		dead.fill(false);
		full = false;
		lastTouched = -1;
		takesBy.fill(Road::None);
		for (size_t k = 0; k < kBankSize; ++k) {
			if (k < boundCount && hosted != nullptr) {
				hosting::HostedPlugin::ParamInfo info;
				if (hosted->paramInfo(table[k].id, &info)) {
					table[k].name = info.name;
					table[k].min = info.min;
					table[k].max = info.max;
					table[k].stepped = info.stepped;
					table[k].modulatable = info.modulatable;
					takesBy[k] = roadOf(info, hosted->nonDestructiveMod());
				}
				else {
					dead[k] = true;
				}
			}
			shadow[k].store(std::numeric_limits<double>::quiet_NaN(), std::memory_order_relaxed);
			publishSlot(k, k < boundCount && hosted != nullptr && !dead[k], kNaN);
		}
		readList();
		mirroredBound = -1;
		mirroredMask = -1;
		indicated.fill(0);
		indicatedId.fill(kNoParam);
	}

/// BIND CONTROL `k` TO PARAMETER `id`, now (the plugin's value becomes the control's, so nothing jumps). False when the plugin does not offer it.
	bool bind(size_t k, uint32_t id) {
		hosting::HostedPlugin::ParamInfo info;
		if (hosted == nullptr || !hosted->paramInfo(id, &info)) {
			return false;
		}
		const double current = paramValue(id);
		Binding b;
		b.id = id;
		b.name = info.name;
		b.min = info.min;
		b.max = info.max;
		b.stepped = info.stepped;
		b.modulatable = info.modulatable;
		if (k >= table.size()) {
			table.resize(k + 1);
		}
		table[k] = std::move(b);
		takesBy[k] = roadOf(info, hosted->nonDestructiveMod());
		dead[k] = false;
		if (k + 1 > boundCount) {
			boundCount = k + 1;
		}
		const float adopt = normalOf(current, table[k].min, table[k].max);
		publishSlot(k, true, adopt);
		if (services.offers(&device::LeafServices::setOwnField)) {
			services.setOwnField(services.host, services.self, kFirstBank + k, adopt);
		}
		// THE ROW SAYS SO AT ONCE: a route or a host pin may be made on this control before the next beat, and is judged from the row.
		mirrorBank();
		if (services.offers(&device::LeafServices::markDirty)) {
			services.markDirty(services.host, services.self);
		}
		return true;
	}

	/// WHAT STANDS ON CONTROL `k` OUTSIDE THE ROW. A host that cannot say is taken to have a route on it, so no control is ever taken back under it.
	[[nodiscard]] uint32_t useOf(size_t k) const {
		if (!services.offers(&device::LeafServices::controlUse)) {
			return device::kControlRouted;
		}
		return services.controlUse(services.host, services.self, kFirstBank + k);
	}

	[[nodiscard]] bool inUse(size_t k) const { return k < boundCount && k < table.size() && useOf(k) != 0u; }

	/// THE CONTROL FOR A PARAMETER SOMETHING IS ABOUT TO STAND ON: its own when it has one; else the next never bound; else one that nothing stands on, which takes
	/// the new parameter (until then it keeps its old one, so an undone route removal finds it as it was). -1 when all sixteen are in use.
	int acquire(uint32_t id) {
		if (const int have = slotOfId(id); have >= 0) {
			full = false;
			return have;
		}
		size_t k = std::min(boundCount, kBankSize);
		for (size_t i = 0; k == kBankSize && i < kBankSize; ++i) {
			if (!inUse(i)) {
				k = i;
			}
		}
		if (k < kBankSize && bind(k, id)) {
			full = false;
			return static_cast<int>(k);
		}
		hosting::HostedPlugin::ParamInfo info;
		if (k == kBankSize && hosted != nullptr && hosted->paramInfo(id, &info)) { // a full bank, not a parameter the plugin does not offer
			full = true;
			++refusals;
		}
		return -1;
	}

	/// READ THE LIST AGAIN from the plugin (it opened, or said its parameters changed): the automatable parameters it does not hide, in its order.
	void readList() {
		listed.clear();
		if (hosted != nullptr) {
			for (const hosting::HostedPlugin::ParamInfo& p : hosted->params()) {
				if (p.automatable && !p.hidden && !p.readOnly) {
					listed.push_back(ParamRow { p.id, p.name, p.min, p.max, p.stepped, roadOf(p, hosted->nonDestructiveMod()) != Road::None, false });
				}
			}
		}
		// AND THOSE A ROUTE STILL STANDS ON THOUGH THEY TAKE NONE, said as unavailable.
		quietListed = quietMask();
		for (size_t k = 0; k < kBankSize && k < table.size(); ++k) {
			if (((quietListed >> k) & 1u) != 0u) {
				const uint32_t id = table[k].id;
				std::erase_if(listed, [id](const ParamRow& p) { return p.id == id; });
				listed.push_back(ParamRow { id, table[k].name, table[k].min, table[k].max, table[k].stepped, false, true });
			}
		}
		++listGeneration;
	}

	/// WHETHER A ROUTE STANDS ON CONTROL `k`, as far as the host can say.
	[[nodiscard]] bool routed(size_t k) const {
		return services.offers(&device::LeafServices::controlUse) && (useOf(k) & device::kControlRouted) != 0u;
	}
	/// The bound controls a route stands on whose parameter takes none now.
	[[nodiscard]] uint32_t quietMask() const {
		uint32_t mask = 0;
		for (size_t k = 0; hosted != nullptr && k < boundCount && k < table.size(); ++k) {
			if (takesBy[k] == Road::None && routed(k)) {
				mask |= 1u << k;
			}
		}
		return mask;
	}

	/// THE VALUE AS THE HAND LAST LEFT IT while a write is on its way, else the plugin's.
	[[nodiscard]] double paramValue(uint32_t id) {
		if (written.load(std::memory_order_acquire) == writes.load(std::memory_order_relaxed)) {
			unapplied.clear();
		}
		for (const Write& w : unapplied) {
			if (w.id == id) {
				return w.value;
			}
		}
		hosting::HostedPlugin::ParamInfo info;
		double value = 0.0;
		if (hosted == nullptr) {
			return 0.0;
		}
		if (!hosted->paramValue(id, &value) && hosted->paramInfo(id, &info)) {
			value = info.def;
		}
		return value;
	}

	void writeParam(uint32_t id, double value) {
		const uint64_t at = writes.load(std::memory_order_relaxed);
		if (hosted == nullptr || at - written.load(std::memory_order_acquire) >= kWrites) {
			return; // a full ring (a plugin nothing runs, dragged for longer than the main thread's own exchange takes): the next value of the drag follows
		}
		writeRing[at % kWrites] = Write { id, value };
		writes.store(at + 1, std::memory_order_release);
		std::erase_if(unapplied, [id](const Write& w) { return w.id == id; });
		unapplied.push_back(Write { id, value });
		askForProcessing();
		if (services.offers(&device::LeafServices::markDirty)) {
			services.markDirty(services.host, services.self);
		}
	}

	/// WHOEVER HOLDS THE GUEST hands it the values set directly.
	void takeWrites() {
		const uint64_t end = writes.load(std::memory_order_acquire);
		for (uint64_t at = written.load(std::memory_order_relaxed); at != end; ++at) {
			hosted->queueParamValue(writeRing[at % kWrites].id, writeRing[at % kWrites].value);
		}
		written.store(end, std::memory_order_release);
	}

	void touch(uint32_t id) {
		if (std::any_of(listed.begin(), listed.end(), [id](const ParamRow& p) { return p.id == id; })) {
			lastTouched = static_cast<int64_t>(id);
			++touches;
		}
	}

	/// ESCAPE IN THE PLUGIN'S FRAME: the card ends a running assign, which is the editor's own state.
	void escapePressed() {
		++escapes;
		glowEscaped = true;
		syncGlow();
	}

	/// WHAT THE PLUGIN DID, FROM THE RING: a bound parameter's value is the control's base; a gesture (or, from a plugin that never begins one, a value) is a touch.
	void takeTouches() {
		using Kind = hosting::HostedPlugin::GuestEvent::Kind;
		hosting::HostedPlugin::GuestEvent e;
		while (ring.pop(&e)) {
			const int k = slotOfId(e.id);
			if (k >= 0 && e.kind == Kind::Value && services.offers(&device::LeafServices::setOwnField)) {
				const Binding& b = table[static_cast<size_t>(k)];
				services.setOwnField(services.host, services.self, kFirstBank + static_cast<size_t>(k), normalOf(e.value, b.min, b.max));
			}
			gestures = gestures || e.kind != Kind::Value;
			if (e.kind == Kind::GestureBegin || (e.kind == Kind::Value && !gestures)) {
				touch(e.id);
			}
		}
	}





	/// THE MESSAGE THREAD'S BEAT: what the plugin did, into the controls and the bindings; and the `bound` mirror.
	void service() {
		// WHAT THE PLUGIN ASKED FOR FROM ANY THREAD runs here, on the message thread: its `on_main_thread`, once per request, and its state change passed on.
		if (hosted != nullptr) {
			hosted->onMainThread();
		}
		pumpEditor();
		serveWake();
		takeTouches();

		// A PARAMETER THE PLUGIN RENAMED OR RESCALED (`params.rescan`): the bound controls take its new declaration, and the DAW's slot names follow.
		if (bool valuesMoved = false; hosted != nullptr && hosted->paramsRescanPending(&valuesMoved)) {
			refreshBindingInfo(valuesMoved);
			hosted->paramsRescanHandled(); // after the bindings are published: the audio thread sends nothing in between
		}
		else if (quietMask() != quietListed) {
			readList();
		}
		mirrorBank();
		announce();
		reportSlotCaptions();
	}

	/// Whether two values of a parameter of this span are the same one, as far as a plugin that keeps floats can tell them apart.
	[[nodiscard]] static bool sameValue(double a, double b, double span) { return std::abs(a - b) <= 1e-5 * std::max(std::abs(span), 1e-9); }

	/// THE BOUND CONTROLS' DECLARATIONS READ AGAIN from the plugin (a `params.rescan`): name, range, stepped, what a route may do. One that is gone is kept
	/// (a route on it stands and sends nothing) and taken up again if it returns. **WHERE THE PLUGIN NOW HOLDS A PARAMETER OTHER THAN AS WE LEFT IT** (its
	/// meaning changed, or the plugin said values moved), that value is the base from now on, read from the plugin: never the old base carried over. Where it
	/// holds what we sent, our base stands and is sent again in the new range, with whatever a route adds to it.
	void refreshBindingInfo(bool valuesMoved) {
		for (size_t k = 0; k < boundCount && k < table.size(); ++k) {
			hosting::HostedPlugin::ParamInfo info;
			if (!hosted->paramInfo(table[k].id, &info)) {
				if (!dead[k]) {
					dead[k] = true;
					takesBy[k] = Road::None;
					publishSlot(k, false, kNaN);
				}
				continue;
			}
			const Road road = roadOf(info, hosted->nonDestructiveMod());
			const bool back = dead[k];
			const bool meaning = back || table[k].name != info.name || table[k].min != info.min || table[k].max != info.max || table[k].stepped != info.stepped;
			const bool moved = meaning || table[k].modulatable != info.modulatable || takesBy[k] != road;
			const double held = paramValue(info.id);
			const double ours = shadow[k].load(std::memory_order_relaxed);
			table[k].name = info.name;
			table[k].min = info.min;
			table[k].max = info.max;
			table[k].stepped = info.stepped;
			table[k].modulatable = info.modulatable;
			takesBy[k] = road;
			dead[k] = false;
			// NOTHING SAID YET (a load): the row wins, whatever the plugin's state holds.
			const bool rebase = (meaning || valuesMoved) && std::isfinite(held) && (back || (std::isfinite(ours) && !sameValue(held, ours, info.max - info.min)));
			if (rebase) {
				const float normal = normalOf(held, info.min, info.max);
				shadow[k].store(held, std::memory_order_relaxed);
				publishSlot(k, true, normal);
				if (services.offers(&device::LeafServices::setOwnField)) {
					services.setOwnField(services.host, services.self, kFirstBank + k, normal);
				}
			}
			else if (moved) {
				publishSlot(k, true, kNaN);
			}
		}
		readList();
		mirroredMask = -1; // what takes a route may have changed
	}

	/// **WHAT THE DAW IS TOLD EACH SLOT IS CALLED**: "<plugin name>: <parameter name>" for a bound control (the plugin named as the caption's product, so no device
	/// name goes in front), so a host's parameter list reads as the plugin's own and not as the bank's "A01". Sent when it changed (a binding, a rename, a rescan); an unbound control has no caption, and the declared one returns.
	void reportSlotCaptions() {
		if (!services.offers(&device::LeafServices::setSlotCaptions)) {
			return;
		}
		std::vector<device::HostSlotCaption> next;
		if (hosted != nullptr) {
			const std::string plugin = hosted->displayName().empty() ? hosted->pluginId() : hosted->displayName();
			for (size_t k = 0; k < boundCount && k < table.size(); ++k) {
				if (!dead[k] && !table[k].name.empty()) {
					next.push_back(device::HostSlotCaption { .control = kFirstBank + k, .name = table[k].name, .product = plugin });
				}
			}
		}
		if (next == sentCaptions) {
			return;
		}
		sentCaptions = next;
		services.setSlotCaptions(services.host, services.self, std::span<const device::HostSlotCaption>(next));
	}

	/// WHICH BOUND CONTROLS THE PLUGIN LETS A HOST MODULATE, as the bit mask the row mirrors (and `routeRefusal` reads). A binding to a parameter the
	/// plugin does not mark modulatable, or one the backend cannot modulate without moving, has no bit. The placeholder keeps what its body says.
	[[nodiscard]] int modMask() const {
		int mask = 0;
		for (size_t k = 0; k < boundCount && k < table.size(); ++k) {
			// A ROUTE THAT STANDS IS NEVER TAKEN AWAY because the plugin changed its mind: it goes quiet.
			const bool takes = hosted == nullptr ? table[k].modulatable : (!dead[k] && takesBy[k] != Road::None);
			if (takes || routed(k)) {
				mask |= 1 << k;
			}
		}
		return mask;
	}

	/// THE ROW'S MIRRORS OF THE BODY — how many controls are bound, and which take a route — written through the host (never inside provisioning, so
	/// here, on the beat). The mask goes first: a control that becomes bound must not be refused for the beat between the two writes. The host
	/// drops any route the row then no longer admits (`AudioOps::routeRefusal`) and says so.
	void mirrorBank() {
		if (!services.offers(&device::LeafServices::setOwnField)) {
			return;
		}
		const int mask = modMask();
		if (mask != mirroredMask) {
			services.setOwnField(services.host, services.self, kModMaskControl, static_cast<float>(mask));
			mirroredMask = mask;
		}
		const int desired = static_cast<int>(boundCount);
		if (desired != mirroredBound) {
			services.setOwnField(services.host, services.self, kBoundControl, static_cast<float>(desired));
			mirroredBound = desired;
		}
	}

	/// TELL THE PLUGIN WHICH OF ITS PARAMETERS WE DRIVE, and which a route is moving, when that changed (its window may mark them).
	void announce() {
		if (hosted == nullptr) {
			return;
		}
		const uint32_t moving = modulatedBits.load(std::memory_order_relaxed);
		for (size_t k = 0; k < kBankSize; ++k) {
			const bool mapped = inUse(k) && !dead[k];
			const uint32_t id = mapped ? table[k].id : kNoParam;
			const bool modulated = mapped && ((moving >> k) & 1u) != 0u;
			const int8_t state = !mapped ? 0 : (modulated ? 2 : 1);
			if (id == indicatedId[k] && state == indicated[k]) {
				continue;
			}
			if (indicatedId[k] != kNoParam && indicatedId[k] != id && indicated[k] != 0) {
				hosted->setParamIndication(indicatedId[k], false, false, nullptr);
			}
			if (mapped) {
				hosted->setParamIndication(id, true, modulated, "Feathers");
			}
			indicatedId[k] = id;
			indicated[k] = state;
		}
	}

	// ---------------------------------------------------------------------------------------------
	// THE BANK, AUDIO THREAD
	// ---------------------------------------------------------------------------------------------

	/// TAKE THE LATEST WHOLE COPY OF THE BINDINGS; a control bound afresh starts its bookkeeping again.
	void refreshSnapshot() {
		const uint32_t before = seq.load(std::memory_order_acquire);
		if (before == snapSeq || (before & 1u) != 0u) {
			return;
		}
		std::array<SlotCopy, kBankSize> copy;
		for (size_t k = 0; k < kBankSize; ++k) {
			const SharedSlot& s = shared[k];
			copy[k] = SlotCopy { s.id.load(std::memory_order_relaxed), s.min.load(std::memory_order_relaxed),
				                 s.max.load(std::memory_order_relaxed), s.stepped.load(std::memory_order_relaxed),
				                 s.road.load(std::memory_order_relaxed),
				                 s.adopt.load(std::memory_order_relaxed), s.epoch.load(std::memory_order_relaxed) };
		}
		std::atomic_thread_fence(std::memory_order_acquire);
		if (seq.load(std::memory_order_relaxed) != before) {
			return; // it moved under the read: the last whole copy stands, and the next block tries again
		}
		for (size_t k = 0; k < kBankSize; ++k) {
			if (copy[k].epoch != snap[k].epoch || copy[k].id != snap[k].id) {
				// A BINDING CHANGED UNDER A MOVING OFFSET: the parameter it leaves is handed an offset of 0, so it does not hang at the last one.
				if (lastMod[k] != 0.0 && snap[k].id != kNoParam) {
					hosted->queueParamMod(snap[k].id, 0.0);
				}
				// A CONTROL TAKEN FOR ANOTHER PARAMETER while a route held the old one off its base by value: the old one is given its base back.
				if (snap[k].road == Road::Value && byValue[k].offset && copy[k].id != kNoParam && copy[k].id != snap[k].id) {
					hosted->queueParamValue(snap[k].id, byValue[k].baseValue);
				}
				lastMod[k] = 0.0;
				quietPieces[k] = 0;
				// A touch's binding already holds its value in the plugin: the base seen now is the stale one, and what the row arrives at is not news.
				const bool taken = !std::isnan(copy[k].adopt);
				seenBase[k] = taken && k + 1 < baseCount ? base[k + 1] : kNaN;
				sentNormal[k] = copy[k].adopt;
				byValue[k] = ValueState {};
				if (taken && k + 1 < baseCount) {
					byValue[k].remember(valueOf(copy[k].adopt, copy[k].min, copy[k].max, copy[k].stepped));
					byValue[k].awaiting = copy[k].adopt;
					byValue[k].awaitingFrom = base[k + 1];
				}
			}
		}
		snap = copy;
		snapSeq = before;
	}

	/// A BASE THAT CHANGED SINCE LAST BLOCK, AND IS NOT THE PLUGIN'S OWN DOING, GOES TO THE PLUGIN AT TIME 0 in its own units.
	void sendBases() {
		for (size_t k = 0; k < kBankSize; ++k) {
			const SlotCopy& s = snap[k];
			if (s.id == kNoParam || s.road == Road::Value || k + 1 >= baseCount) {
				continue; // the value road sends base and offset as one (`sendValues`)
			}
			const float b = base[k + 1];
			if (!std::isfinite(b) || b == seenBase[k]) {
				continue;
			}
			seenBase[k] = b;
			if (b == sentNormal[k]) {
				continue; // the plugin moved there itself (or was told already): never send a value back to where it came from
			}
			sentNormal[k] = b;
			const double plain = valueOf(b, s.min, s.max, s.stepped);
			shadow[k].store(plain, std::memory_order_relaxed);
			hosted->queueParamValue(s.id, plain);
		}
	}

	/// A BIT PER CONTROL A ROUTE IS MOVING: set at once, cleared after `kQuietPieces` pieces of none.
	void markMoving(uint32_t& bits, size_t k, bool moving) {
		if (moving) {
			quietPieces[k] = 0;
			bits |= 1u << k;
		}
		else if (quietPieces[k] < kQuietPieces && ++quietPieces[k] == kQuietPieces) {
			bits &= ~(1u << k);
		}
	}

	/// **THE VALUE ROAD**, for a parameter the plugin lets a host automate and not modulate: the base plus what the routes add, quantised to its steps and held
	/// to its range, sent AS THE VALUE once per piece and only when it differs from what the plugin holds. The base stays the row's: a route removed or at no
	/// depth sends the base itself. Nothing is sent while a hand is on the parameter in the plugin, while the row has yet to show what the plugin last said, or
	/// while a change of declarations waits to be read.
	void sendValues() {
		if (hosted->paramsRescanPending(nullptr)) {
			return;
		}
		uint32_t bits = modulatedBits.load(std::memory_order_relaxed);
		const uint32_t before = bits;
		for (size_t k = 0; k < kBankSize; ++k) {
			const SlotCopy& s = snap[k];
			if (s.id == kNoParam || s.road != Road::Value || k + 1 >= baseCount) {
				continue;
			}
			ValueState& v = byValue[k];
			const float b = base[k + 1];
			const float r = k + 1 < resolvedCount ? resolved[k + 1] : b;
			if (!std::isfinite(b) || !std::isfinite(r)) {
				continue;
			}
			if (!std::isnan(v.awaiting)) {
				// THE ROW SHOWS IT, or somebody else has moved the base since, or it is never coming.
				if (b != v.awaiting && b == v.awaitingFrom && ++v.held < kAwaitPieces) {
					continue;
				}
				v.awaiting = kNaN;
			}
			if (v.gesture) {
				continue;
			}
			const double to = valueOf(r, s.min, s.max, s.stepped);
			v.baseValue = valueOf(b, s.min, s.max, s.stepped);
			v.offset = to != v.baseValue;
			if (to != v.sent) {
				v.remember(to);
				shadow[k].store(to, std::memory_order_relaxed);
				hosted->queueParamValue(s.id, to);
			}
			markMoving(bits, k, v.offset);
		}
		if (bits != before) {
			modulatedBits.store(bits, std::memory_order_relaxed);
		}
	}

	/// **WHETHER A VALUE THE PLUGIN PUT OUT IS OURS COMING BACK**: one of the last we sent, within half a percent of the span (a plugin that keeps coarse steps
	/// answers near what it was given), or the same step. Taken for a hand's it would become the base, and the offset would pile on itself.
	[[nodiscard]] static bool echoes(const ValueState& v, double seen, const SlotCopy& s) {
		const double reach = s.stepped ? 0.5 : 0.005 * std::abs(s.max - s.min); // (not "near": a macro on one platform)
		return std::any_of(v.recent.begin(), v.recent.end(), [&](double sent) { return std::abs(sent - seen) < reach; });
	}

	/// What the plugin did with a parameter on the value road. False: it is an echo, and nobody else hears of it.
	bool takeValueEvent(size_t k, const hosting::HostedPlugin::GuestEvent& e) {
		using Kind = hosting::HostedPlugin::GuestEvent::Kind;
		ValueState& v = byValue[k];
		if (e.kind != Kind::Value) {
			v.gesture = e.kind == Kind::GestureBegin;
			return true;
		}
		if (!v.gesture && echoes(v, e.value, snap[k])) {
			return false;
		}
		// THE PLUGIN'S OWN MOVE: the base to be, once the row shows it; the offset goes on top of it then.
		v.remember(e.value);
		shadow[k].store(e.value, std::memory_order_relaxed);
		v.awaiting = normalOf(e.value, snap[k].min, snap[k].max);
		v.awaitingFrom = k + 1 < baseCount ? base[k + 1] : kNaN;
		v.held = 0;
		sentNormal[k] = v.awaiting;
		return true;
	}

	/// WHAT THE ROUTES ADD TO A BOUND, MODULATABLE CONTROL GOES TO THE PLUGIN AS `param_mod`, in its own units, once per piece: the offset is the
	/// resolved control (clamped to its range) less the base, over the parameter's span, so `param_value + param_mod` is what the control shows.
	/// An offset that did not change is not sent again; one that returns to 0 IS sent, so the plugin does not hang at the last offset.
	void sendMods() {
		uint32_t bits = modulatedBits.load(std::memory_order_relaxed);
		const uint32_t before = bits;
		for (size_t k = 0; k < kBankSize; ++k) {
			const SlotCopy& s = snap[k];
			if (s.id == kNoParam || s.road != Road::Offset || k + 1 >= baseCount || k + 1 >= resolvedCount) {
				continue;
			}
			const float b = base[k + 1];
			const float r = resolved[k + 1];
			if (!std::isfinite(b) || !std::isfinite(r)) {
				continue;
			}
			const double amount = static_cast<double>(std::clamp(r, 0.0f, 1.0f) - std::clamp(b, 0.0f, 1.0f)) * (s.max - s.min);
			if (amount != lastMod[k]) {
				lastMod[k] = amount;
				hosted->queueParamMod(s.id, amount);
			}
			markMoving(bits, k, amount != 0.0);
		}
		if (bits != before) {
			modulatedBits.store(bits, std::memory_order_relaxed);
		}
	}

	[[nodiscard]] static int64_t nowNanos() { return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

	/// THE PLUGIN ASKED TO BE PROCESSED (any thread): the DAW is asked once, and the main thread visited, until a block or the main thread's exchange answers it.
	void askForProcessing() {
		if (wakeAsked.exchange(true, std::memory_order_acq_rel)) {
			return;
		}
		wakeAskedAt.store(nowNanos(), std::memory_order_release);
		if (services.offers(&device::LeafServices::requestProcess)) {
			services.requestProcess(services.host, services.self);
		}
		if (services.offers(&device::LeafServices::requestCallback)) {
			services.requestCallback(services.host, services.self);
		}
	}

	/// THE MAIN THREAD'S HALF: a request no block has answered in time is answered here. A timer of the host's brings us back for it.
	void serveWake() {
		const bool asked = wakeAsked.load(std::memory_order_acquire);
		if (asked && active && hosted != nullptr
		    && nowNanos() - wakeAskedAt.load(std::memory_order_acquire) >= std::chrono::duration_cast<std::chrono::nanoseconds>(kFlushAfter).count()
		    && !guestBusy.exchange(true, std::memory_order_acq_rel)) {
			if (wakeAsked.exchange(false, std::memory_order_acq_rel)) {
				takeWrites();
				hosted->flushParams();
				takeGuestEvents();
			}
			guestBusy.store(false, std::memory_order_release);
		}
		const bool waiting = wakeAsked.load(std::memory_order_acquire);
		if (waiting && wakeTimer == 0 && services.offers(&device::LeafServices::registerTimer)) {
			wakeTimer = services.registerTimer(services.host, services.self, static_cast<uint32_t>(kFlushAfter.count()) + 20u);
		}
		else if (!waiting) {
			stopWakeTimer();
		}
	}

	void stopWakeTimer() {
		if (wakeTimer != 0 && services.offers(&device::LeafServices::unregisterTimer)) {
			services.unregisterTimer(services.host, services.self, wakeTimer);
		}
		wakeTimer = 0;
	}

	/// WHAT THE PLUGIN DID IN THE BLOCK JUST RUN (or the exchange just made), FOR THE MESSAGE THREAD.
	void takeGuestEvents() {
		std::array<hosting::HostedPlugin::GuestEvent, 16> events;
		const size_t n = hosted->takeEvents(events.data(), events.size());
		bool pushed = false;
		for (size_t i = 0; i < n; ++i) {
			const hosting::HostedPlugin::GuestEvent& e = events[i];
			bool echo = false;
			for (size_t k = 0; k < kBankSize; ++k) {
				if (snap[k].id == e.id) {
					if (snap[k].road == Road::Value) {
						echo = !takeValueEvent(k, e);
					}
					else if (e.kind == hosting::HostedPlugin::GuestEvent::Kind::Value) {
						// THE PLUGIN'S OWN MOVE: remembered as already sent, so the base that follows it is not sent back.
						sentNormal[k] = normalOf(e.value, snap[k].min, snap[k].max);
						shadow[k].store(e.value, std::memory_order_relaxed);
					}
					break;
				}
			}
			// A GESTURE'S BEGINNING OR A VALUE MAY BE A TOUCH: the message thread, which knows whether this plugin begins gestures, decides.
			if (!echo && e.kind != hosting::HostedPlugin::GuestEvent::Kind::GestureEnd && ring.push(e)) {
				pushed = true;
			}
		}
		if (pushed && services.offers(&device::LeafServices::requestCallback)) {
			services.requestCallback(services.host, services.self);
		}
	}

	void processBlock(float* left, float* right, int frames) {
		takeWrites();
		refreshSnapshot();
		sendBases();
		sendMods();
		sendValues();
		// THE HOST'S TRANSPORT, every block: the clock the engine handed this piece, in the plugin's terms (a tempo the host has not given is 0, a position it has not given is NaN).
		hosting::HostTransport t;
		t.tempoBpm = clock.haveTempo() ? 60.0 / clock.secondsPerBeat : 0.0;
		t.signatureNumerator = clock.timeSignatureNumerator;
		t.signatureDenominator = clock.timeSignatureDenominator;
		t.songBeats = clock.songPositionBeats;
		t.songSeconds = clock.songPositionSeconds;
		t.playing = clock.playing;
		t.recording = clock.recording;
		t.looping = clock.looping;
		hosted->setTransport(t);
		// THE INPUT'S LAST SOUND, for the tail (before the plugin rewrites the buffers in place).
		bool heard = false;
		for (int i = 0; i < frames && !heard; ++i) {
			heard = left[i] != 0.0f || right[i] != 0.0f;
		}
		samplesSinceInput = heard ? 0 : std::min(kNeverHeard, samplesSinceInput + static_cast<uint64_t>(frames));
		(void)hosted->processStereo(left, right, frames);
		takeGuestEvents();
	}

	// ---------------------------------------------------------------------------------------------
	// FINDING THE PLUGIN
	// ---------------------------------------------------------------------------------------------

	/// WHAT THE HOSTED PLUGIN MAY ASK OF ITS HOST, answered through this device's services (`device::LeafServices`): each is passed on only if the host offered it.
	[[nodiscard]] hosting::HostRoads roads() {
		hosting::HostRoads r;
		r.ctx = this;
		r.requestProcess = [](void* c) { static_cast<OpsPlugin*>(c)->askForProcessing(); };
		r.requestMainThread = [](void* c) {
			auto* s = static_cast<OpsPlugin*>(c);
			if (s->services.offers(&device::LeafServices::requestCallback)) {
				s->services.requestCallback(s->services.host, s->services.self);
			}
		};
		r.requestRestart = [](void* c) {
			auto* s = static_cast<OpsPlugin*>(c);
			if (s->services.offers(&device::LeafServices::requestRestart)) {
				s->services.requestRestart(s->services.host, s->services.self);
			}
		};
		r.markDirty = [](void* c) {
			auto* s = static_cast<OpsPlugin*>(c);
			if (s->services.offers(&device::LeafServices::markDirty)) {
				s->services.markDirty(s->services.host, s->services.self);
			}
		};
		r.registerTimer = [](void* c, uint32_t periodMs) -> uint32_t {
			auto* s = static_cast<OpsPlugin*>(c);
			return s->services.offers(&device::LeafServices::registerTimer) ? s->services.registerTimer(s->services.host, s->services.self, periodMs) : 0u;
		};
		r.unregisterTimer = [](void* c, uint32_t id) {
			auto* s = static_cast<OpsPlugin*>(c);
			if (s->services.offers(&device::LeafServices::unregisterTimer)) {
				s->services.unregisterTimer(s->services.host, s->services.self, id);
			}
		};
		r.registerFd = [](void* c, int fd, uint32_t flags) -> bool {
			auto* s = static_cast<OpsPlugin*>(c);
			return s->services.offers(&device::LeafServices::registerFd) && s->services.registerFd(s->services.host, s->services.self, fd, flags);
		};
		r.unregisterFd = [](void* c, int fd) {
			auto* s = static_cast<OpsPlugin*>(c);
			if (s->services.offers(&device::LeafServices::unregisterFd)) {
				s->services.unregisterFd(s->services.host, s->services.self, fd);
			}
		};
		r.guiRequestResize = [](void* c, uint32_t w, uint32_t h) -> bool {
			auto* s = static_cast<OpsPlugin*>(c);
			if (s->frame == nullptr) {
				return false;
			}
			s->frame->setContentSize(w, h);
			return true;
		};
		r.guiRequestShow = [](void* c) {
			auto* s = static_cast<OpsPlugin*>(c);
			if (s->frame != nullptr) {
				s->frame->show();
			}
		};
		r.guiRequestHide = [](void* c) {
			auto* s = static_cast<OpsPlugin*>(c);
			if (s->frame != nullptr) {
				s->frame->hide();
			}
		};
		r.guiClosed = [](void* c, bool) { static_cast<OpsPlugin*>(c)->closeWanted = true; };
		return r;
	}

	/// OFF THE AUDIO THREAD: find the plugin and make it ready. **A PATCH NEVER CHOOSES WHICH FILE IS LOADED** (that would be code execution from a patch): the path a body
	/// carries is kept for display and diagnosis and is never opened. A body names a plugin by FORMAT AND ID, and the plugin is loaded from a file a SCAN found in the search paths
	/// that offers that id (`hosting::pluginDirectory().filesOffering`: by search path in the order listed, then by path, bytewise; the first that opens). A diagnostic build (or a
	/// test) may instead name the file by `FEATHERS_GUEST_PATH`, which then is the only file looked at.
	void open() {
		stateRefused = false;
		missing = false;
		blockedNotice.clear();
		const char* env = envOverrideAllowed() ? std::getenv(kPathVariable) : nullptr;
		const std::string envPath = env != nullptr ? env : "";
		const std::string where = envPath.empty() ? "the scanned plugin files" : envPath;
		std::string why = "no plugin was chosen";
		if (!hosting::hostingEnabled()) {
			why = "third-party plugins are turned off: turn them on in Settings (Host third-party plugins)";
		}
		else if (hasBody && body.format != kFormatClap) {
			why = "a plugin format this build cannot host (" + body.format + ")";
		}
		else if (!envPath.empty()) {
			const char* idEnv = std::getenv(kIdVariable);
			const std::string wanted = hasBody ? body.id : (idEnv != nullptr ? std::string(idEnv) : std::string {});
			hosting::OpenResult r = hosting::openHostedPlugin(envPath, wanted, roads());
			if (r.plugin != nullptr) {
				hosted = std::move(r.plugin);
			}
			else {
				why = r.error.empty() ? "the plugin did not open" : r.error;
			}
		}
		else if (hasBody) {
			const std::vector<std::string> files = hosting::pluginDirectory().filesOffering(body.id);
			why = files.empty() ? "no plugin file the scan found offers it" : "none of the files that offer it would open";
			// A FILE THE PATCH WAS SAVED FROM THAT IS NOW BLOCKLISTED IS NEVER LOADED, and the placeholder says so and where to undo it. (The path is compared, never opened.)
			if (files.empty()) {
				if (const std::string blocked = hosting::pluginDirectory().blockedReasonFor(body.path); !blocked.empty()) {
					why = "its file is on the plugin blocklist (" + blocked + "); clear it with Retry on the Plugin Locations page in Settings";
					blockedNotice = std::filesystem::path(body.path).filename().string() + ": " + blocked + ". Clear it in Settings, Plugin Locations.";
				}
			}
			for (const std::string& file : files) {
				hosting::OpenResult r = hosting::openHostedPlugin(file, body.id, roads());
				if (r.plugin != nullptr) {
					hosted = std::move(r.plugin);
					break;
				}
				why = r.error.empty() ? why : r.error;
			}
		}
		else if (envOverrideAllowed()) {
			why = std::string(kPathVariable) + " is not set";
		}
		if (hosted == nullptr) {
			missing = hasBody;
			error = hasBody ? "Plugin missing: " + body.id + " (looked in " + where + ": " + why + "; saved from " + body.path + ")" : why;
			applyBindings();
			return;
		}
		guiKind = hosted->guiKind();
		restoreBlob();
		applyBindings();
		activateIfPrepared();
	}

	/// OFF THE AUDIO THREAD (`prepare` is only called there).
	void prepare(double sampleRate, int frames) {
		rate = sampleRate;
		maxFrames = frames;
		prepared = true;
		if (hosted == nullptr) {
			open();
		}
		else {
			activateIfPrepared();
		}
	}

	/// TAKE A SAVED BODY (message thread, all or nothing: bytes this build cannot read leave the device as it was).
	bool load(const uint8_t* data, size_t bytes) {
		Body b;
		if (!parseBody(data, bytes, &b)) {
			return false;
		}
		held.assign(data, data + bytes);
		body = std::move(b);
		hasBody = true;
		if (hosted != nullptr && hosted->format() == body.format && hosted->pluginId() == body.id) {
			restoreBlob();
			applyBindings();
			return true;
		}
		drop();
		open();
		return true;
	}

	/// WRITE THE BODY (message thread): the running plugin's own state when it is running, the held bytes verbatim when it is not.
	bool save(const device::ByteSink& sink) {
		if (hosted != nullptr && !stateRefused) {
			Body b;
			b.format = hosted->format();
			b.id = hosted->pluginId();
			b.path = hosted->path();
			b.bindings.assign(table.begin(), table.begin() + static_cast<std::ptrdiff_t>(std::min(boundCount, table.size())));
			std::vector<uint8_t> bytes;
			if (!hosted->saveState(b.blob) || !encodeBody(b, &bytes)) {
				return false;
			}
			sink(bytes.data(), bytes.size());
			return true;
		}
		if (hasBody) {
			sink(held.data(), held.size());
			return true;
		}
		return true; // nothing held: an empty body
	}
};

OpsPlugin& asPlugin(void* storage) { return *static_cast<OpsPlugin*>(storage); }
const OpsPlugin& asPlugin(const void* storage) { return *static_cast<const OpsPlugin*>(storage); }

} // namespace

Status statusForTest(const void* storage) {
	const OpsPlugin& s = asPlugin(storage);
	return Status { s.active, s.missing, s.stateRefused, s.boundCount, s.error };
}

const hosting::HostedPlugin* hostedForTest(const void* storage) { return asPlugin(storage).hosted.get(); }

size_t paramCount(const void* storage) { return asPlugin(storage).listed.size(); }

const ParamRow* paramRow(const void* storage, size_t index) {
	const OpsPlugin& s = asPlugin(storage);
	return index < s.listed.size() ? &s.listed[index] : nullptr;
}

uint32_t listGeneration(const void* storage) { return asPlugin(storage).listGeneration; }

int controlOf(const void* storage, uint32_t id) { return asPlugin(storage).slotOfId(id); }

int acquireControl(void* storage, uint32_t id) { return asPlugin(storage).acquire(id); }

double paramValueOf(void* storage, uint32_t id) { return asPlugin(storage).paramValue(id); }

std::string paramTextOf(void* storage, uint32_t id, double value) {
	OpsPlugin& s = asPlugin(storage);
	std::string text;
	if (s.hosted != nullptr && s.hosted->valueText(id, value, &text)) {
		return text;
	}
	char number[32];
	std::snprintf(number, sizeof(number), "%.2f", value);
	return number;
}

void setParamValue(void* storage, uint32_t id, double value) { asPlugin(storage).writeParam(id, value); }

void noteTouched(void* storage, uint32_t id) { asPlugin(storage).touch(id); }

std::shared_ptr<void> holdAssign(void* storage) {
	OpsPlugin& s = asPlugin(storage);
	++s.assignHolds;
	s.glowEscaped = false;
	s.syncGlow();
	return std::shared_ptr<void>(static_cast<void*>(nullptr), [device = std::weak_ptr<OpsPlugin*>(s.alive)](void*) {
		if (const std::shared_ptr<OpsPlugin*> stands = device.lock()) {
			--(*stands)->assignHolds;
			(*stands)->syncGlow();
		}
	});
}

void pressEscapeForTest(void* storage) { asPlugin(storage).escapePressed(); }



uint32_t useOfControl(const void* storage, size_t bankControl) { return bankControl < kBankSize ? asPlugin(storage).useOf(bankControl) : 0u; }



bool bindingOf(const void* storage, size_t bankControl, Binding* out) {
	const OpsPlugin& s = asPlugin(storage);
	if (bankControl >= s.boundCount || bankControl >= s.table.size()) {
		return false;
	}
	*out = s.table[bankControl];
	return true;
}

const device::AudioOps kAudioOps {
    .stateBytes = sizeof(OpsPlugin),
    .stateAlign = alignof(OpsPlugin),
    .construct = [](void* storage) { new (storage) OpsPlugin(); },
    // DEACTIVATE AND DESTROY the plugin: the holder's thread, never the audio thread.
    .destruct =
        [](void* storage) {
	        asPlugin(storage).drop();
	        asPlugin(storage).~OpsPlugin();
        },
    .prepare = [](void* storage, double sampleRate, int maxFrames) { asPlugin(storage).prepare(sampleRate, maxFrames); },
    // BACK FROM BYPASS (the engine resets a device it switched off before it runs again): the plugin's own state, tails and buffers, is cleared, so it does not sound what it held when it was switched off.
    .reset = [](void* storage) {
	        OpsPlugin& s = asPlugin(storage);
	        s.resetOwed.store(true, std::memory_order_release); // done by the next block, which has the guest to itself
        },
    // THE RESOLVED ROW (base plus routes) is kept for `sendMods`; the bases arrive separately through `setBase`.
    .setFields =
        [](void* storage, const float* fields, size_t n) {
	        OpsPlugin& s = asPlugin(storage);
	        s.resolvedCount = std::min(n, s.resolved.size());
	        for (size_t i = 0; i < s.resolvedCount; ++i) {
		        s.resolved[i] = fields[i];
	        }
        },
    .setTransportClock = [](void* storage, const device::TransportClock& clock) { asPlugin(storage).clock = clock; },
    .processStereo =
        [](void* storage, float* left, float* right, int frames) {
	        OpsPlugin& s = asPlugin(storage);
	        // A REFUSED BLOCK LEAVES THE BUFFERS AS THEY ARRIVED (`HostedPlugin::processStereo`): dry. So does a placeholder.
	        // THE GUEST IS ONE THREAD'S AT A TIME: while the main thread exchanges events with a plugin nobody was processing (`serveWake`), this block passes dry.
	        if (s.active && !s.guestBusy.exchange(true, std::memory_order_acq_rel)) {
		        s.wakeAsked.store(false, std::memory_order_release); // this block answers whatever the plugin asked to be processed for
		        if (s.resetOwed.exchange(false, std::memory_order_acq_rel)) {
			        s.hosted->resetPlugin();
		        }
		        s.processBlock(left, right, frames);
		        s.guestBusy.store(false, std::memory_order_release);
	        }
        },
    .processMono = nullptr,
    .latencySamples = [](const void* storage, const float*, size_t, double) -> uint32_t { return asPlugin(storage).latency.load(std::memory_order_acquire); },
    // TAKEN, NOT COPIED WHOLE: a host built against an older header offers a shorter table, and what it did not write is absent (`LeafServices::offers`).
    .holdsTail = [](const void* storage) { return asPlugin(storage).holdsTail(); },
    // THE SERVICES ARE WITHDRAWN (an empty table) WHEN THE DEVICE LEAVES THE CHAIN OR IS REPLACED, on the message thread and before the instance is freed (which waits for the audio thread and a later beat): the editor and the
    // frame, the descriptor and the timers registered for them, go NOW, so a user is never left with a window for a device that is gone. The plugin itself is deactivated and destroyed later, with the instance.
    .setHost =
        [](void* storage, const device::LeafServices& services) {
	        OpsPlugin& s = asPlugin(storage);
	        const device::LeafServices next = device::LeafServices::taken(services);
	        if (next.host == nullptr && s.services.host != nullptr) {
		        s.closeEditor(); // asks the host to unregister the frame's descriptor: the services it still holds
		        s.stopWakeTimer();
	        }
	        s.services = next;
        },
    .service = [](void* storage) { asPlugin(storage).service(); },
    .setBase =
        [](void* storage, const float* base, size_t n) {
	        OpsPlugin& s = asPlugin(storage);
	        s.baseCount = std::min(n, s.base.size());
	        for (size_t i = 0; i < s.baseCount; ++i) {
		        s.base[i] = base[i];
	        }
        },
    .routeRefusal = routeRefusal,
    .onTimer =
        [](void* storage, uint32_t timerId) {
	        OpsPlugin& s = asPlugin(storage);
	        if (s.wakeTimer != 0 && timerId == s.wakeTimer) {
		        s.service(); // the unanswered request's own beat
	        }
	        else if (s.hosted != nullptr) {
		        s.hosted->onTimer(timerId);
	        }
        },
    .onFd =
        [](void* storage, int fd, uint32_t flags) {
	        OpsPlugin& s = asPlugin(storage);
	        if (s.frame != nullptr && fd == s.frameFd) {
		        s.pumpEditor(); // our frame's own connection
	        }
	        else if (s.hosted != nullptr) {
		        s.hosted->onFd(fd, flags);
	        }
        },
    .slotRefusal = slotRefusal,
};

const device::BodyOps kBodyOps {
    .saveState = [](const void* storage, const device::ByteSink& sink) { return const_cast<OpsPlugin*>(&asPlugin(storage))->save(sink); },
    .loadState = [](void* storage, const uint8_t* data, size_t bytes) { return asPlugin(storage).load(data, bytes); },
    .maxBodyBytes = kMaxBodyBytes,
};

} // namespace feathers::fx::plugin

namespace feathers::fx::plugin {

EditorInfo editorInfo(const void* storage) {
	const OpsPlugin& s = asPlugin(storage);
	EditorInfo info;
	info.available = s.hosted != nullptr && s.guiKind != hosting::HostedPlugin::GuiKind::None;
	info.open = s.frame != nullptr || (s.hosted != nullptr && s.hosted->guiOpen());
	info.floatingOnly = s.guiKind == hosting::HostedPlugin::GuiKind::FloatingOnly;
	info.note = s.editorNote;
	return info;
}

bool openEditor(void* storage, uint64_t transientFor, double scale, const hosting::PluginFrameMaker& maker) { return asPlugin(storage).openEditor(transientFor, scale, maker); }

void setEditorScale(void* storage, double scale) { asPlugin(storage).setEditorScale(scale); }

void closeEditor(void* storage) { asPlugin(storage).closeEditor(); }

void setEditorGlowColor(void* storage, uint32_t rgb) {
	asPlugin(storage).glowRgb = rgb & 0xFFFFFFu;
	asPlugin(storage).syncGlow();
}

const hosting::PluginFrame* frameForTest(const void* storage) { return asPlugin(storage).frame.get(); }

} // namespace feathers::fx::plugin

namespace feathers::fx::plugin {

FaceInfo faceInfo(const void* storage) {
	const OpsPlugin& s = asPlugin(storage);
	FaceInfo f;
	f.missing = s.missing;
	f.bound = s.boundCount;
	f.lastTouched = s.lastTouched;
	f.touches = s.touches;
	f.refusals = s.refusals;
	f.escapes = s.escapes;
	for (size_t k = 0; k < s.boundCount && k < s.table.size(); ++k) {
		f.boundNames.push_back(s.table[k].name);
	}
	if (s.hosted != nullptr) {
		f.name = s.hosted->displayName().empty() ? s.hosted->pluginId() : s.hosted->displayName();
	}
	else if (s.hasBody && !s.body.id.empty()) {
		f.name = s.body.id;
	}
	else {
		f.name = "Plugin";
	}
	if (s.full) {
		f.status = kBankFullMessage;
	}
	else if (s.hosted == nullptr) {
		f.status = s.missing ? (s.blockedNotice.empty() ? "plugin missing: " : "plugin blocked: ") + s.body.id : s.error;
		f.notice = s.blockedNotice;
	}
	else if (!s.editorNote.empty()) {
		f.status = s.editorNote;
	}
	else if (s.guiKind == hosting::HostedPlugin::GuiKind::None) {
		f.status = "this plugin has no editor";
	}
	else if (s.guiKind == hosting::HostedPlugin::GuiKind::FloatingOnly) {
		f.status = "its editor floats in a window of its own";
	}
	else if (s.stateRefused) {
		f.status = "the plugin refused its saved state";
	}
	return f;
}

} // namespace feathers::fx::plugin

namespace feathers::fx::plugin {

namespace {
#ifdef FEATHERS_DIAGNOSTIC
std::atomic<bool> gEnvOverride { true };
#else
std::atomic<bool> gEnvOverride { false };
#endif
} // namespace

bool envOverrideAllowed() noexcept { return gEnvOverride.load(); }
void setEnvOverrideAllowed(bool allowed) noexcept { gEnvOverride.store(allowed); }

} // namespace feathers::fx::plugin
