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
#include "backplane/save_marks.h"

#include "fx/plugin/declared_device.h"
#include "fx/plugin/plugin_body.h"
#include "fx/plugin/wiggle.h"
#include "hosting/silence_gate.h"

#include <algorithm>
#include <set>
#include <array>
#include <atomic>
#include <bitset>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <limits>
#include <memory>
#include <mutex>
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
	if (((whole(kModMaskControl + maskOf(k)) >> maskBitOf(k)) & 1L) == 0L) {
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
	static constexpr size_t kSize = 256;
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
	/// Whether a control rests (`Binding::resting`), and the plugin's value it was last given (NaN: none yet). The parameters not yet given one are given
	/// theirs by the next beat (`assignDue`).
	std::array<bool, kBankSize> resting {};
	std::array<double, kBankSize> restSeen {};
	bool assignDue = false;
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
	/// A PATCH LOADED INTO THE SAME PLUGIN (`load`, message thread): the next block ends the notes it held and lets go of its pedals and bends (`HostedPlugin::releaseNotes`).
	std::atomic<bool> releaseOwed { false };

	// --- NOTES, for a plugin that takes them (an instrument): the device LISTENS (`kNoteOps`: every event leaves as it arrived) and hands what it heard to the plugin with the next block. ---
	/// WHETHER NOTES ARE WANTED: the plugin is active and declared a note input. The note road reads only this, never the plugin.
	std::atomic<bool> notesWanted { false };
	/// WHETHER THE PLUGIN ALSO READS THE HOST'S CONTROLLERS (`takesControllers`): set with `notesWanted`. A device that does not read them still passes them on down the chain: this only decides what the guest is handed.
	std::atomic<bool> controllersWanted { false };
	/// WHETHER THE ROW SAYS THE DEVICE IS ON (`kNoteOps.setFields`, before the notes of each block): a device switched off takes no note, and the plugin is reset when it returns.
	bool onNow = true;
	static constexpr size_t kNoteQueue = 256;
	/// The last `kNoteReserve` places are for ends.
	static constexpr size_t kNoteReserve = 64;
	/// A CONTROLLER IS TAKEN ONLY WHILE THE QUEUE IS BELOW THIS: a stream of bend or modulation never costs a note its place (a start stops at `kNoteQueue - kNoteReserve`, which is `kNoteReserve` above this).
	static constexpr size_t kControllerLimit = kNoteQueue - 2 * kNoteReserve;
	uint32_t controllersOverflowed = 0; ///< controllers not queued for want of room (the notes' own room is kept)
	std::array<device::NoteEvent, kNoteQueue> noteQ {};
	size_t noteQCount = 0;
	/// WHERE THE CALL ABOUT TO RUN STARTS IN ITS TICK (`NoteContext::tickPhase`), -1 when the host did not say; read and cleared by the block that delivers.
	int tickPhase = -1;
	uint32_t notesOverflowed = 0; ///< starts and expressions not queued for want of room
	uint32_t notesStale = 0;      ///< starts that were due before the block that came (a parked device): dropped, never played late

	/// THE HOST'S NOTES, as they pass (audio thread, no allocation). A steal the synth made of one of its own voices is not ours to hand on: the plugin has voices of its own.
	void takeNotes(const device::NoteEvent* in, size_t count) noexcept {
		if (!notesWanted.load(std::memory_order_relaxed) || !onNow) {
			return;
		}
		for (size_t i = 0; i < count; ++i) {
			const device::NoteEvent& e = in[i];
			if (e.fromSteal) {
				continue;
			}
			if (device::isControllerEvent(e)) {
				// the chain's copy goes on untouched either way: this is only what the guest is handed, and only a guest that reads controllers is handed one
				if (!controllersWanted.load(std::memory_order_relaxed)) {
					continue;
				}
				if (noteQCount >= kControllerLimit) {
					++controllersOverflowed;
					continue;
				}
				noteQ[noteQCount++] = e;
				continue;
			}
			const bool end = e.kind == device::NoteEvent::Kind::Off || e.kind == device::NoteEvent::Kind::Choke || (e.kind == device::NoteEvent::Kind::On && e.velocity <= 0.0);
			if (noteQCount >= (end ? kNoteQueue : kNoteQueue - kNoteReserve)) {
				++notesOverflowed;
				continue;
			}
			noteQ[noteQCount++] = e;
		}
	}

	/// WHAT WAS HEARD GOES TO THE PLUGIN, each event at its sample inside this block (audio thread, before the plugin's own call). A start that was due before this
	/// block is dropped; an end, or an expression, is placed at the first sample. What is due after this block waits for the next.
	void deliverNotes(int frames) noexcept {
		const bool known = tickPhase >= 0;
		const int base = known ? tickPhase : 0;
		tickPhase = -1;
		if (noteQCount == 0) {
			return;
		}
		size_t kept = 0;
		bool later = false;
		for (size_t i = 0; i < noteQCount; ++i) {
			device::NoteEvent e = noteQ[i];
			const int64_t rel = static_cast<int64_t>(e.timeSamples) - base;
			if (!later && rel < frames) {
				hosting::HostedPlugin::HostNote h;
				const bool end = e.kind == device::NoteEvent::Kind::Off || e.kind == device::NoteEvent::Kind::Choke || (e.kind == device::NoteEvent::Kind::On && e.velocity <= 0.0);
				if (rel < 0 && e.kind == device::NoteEvent::Kind::On && !end) {
					++notesStale;
					continue;
				}
				switch (e.kind) {
				case device::NoteEvent::Kind::On: h.kind = hosting::HostedPlugin::HostNote::Kind::On; break;
				case device::NoteEvent::Kind::Off: h.kind = hosting::HostedPlugin::HostNote::Kind::Off; break;
				case device::NoteEvent::Kind::Choke: h.kind = hosting::HostedPlugin::HostNote::Kind::Choke; break;
				case device::NoteEvent::Kind::Expression: h.kind = hosting::HostedPlugin::HostNote::Kind::Expression; break;
				case device::NoteEvent::Kind::Midi:
					h.kind = hosting::HostedPlugin::HostNote::Kind::Midi;
					h.midiStatus = e.midiStatus;
					h.midiData1 = e.midiData1;
					h.midiData2 = e.midiData2;
					break;
				}
				h.offset = rel < 0 ? 0u : static_cast<uint32_t>(rel);
				h.noteId = e.noteId;
				h.port = e.port;
				h.channel = e.channel;
				h.key = e.key;
				h.velocity = e.velocity;
				h.expressionId = e.expressionId;
				h.value = e.expressionValue;
				(void)hosted->queueNote(h);
				continue;
			}
			// THE REST WAITS, in order. A host that said nothing of the tick is read as "from the start of the next call".
			later = true;
			if (!known) {
				e.timeSamples -= std::min<uint32_t>(e.timeSamples, static_cast<uint32_t>(frames));
			}
			noteQ[kept++] = e;
		}
		noteQCount = kept;
	}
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
	std::array<float, device::kMaxDeviceFields> base {};
	size_t baseCount = 0;
	/// THE RESOLVED ROW (base plus what routes add), handed by `setFields` just after `setBase` in each piece.
	std::array<float, device::kMaxDeviceFields> resolved {};
	size_t resolvedCount = 0;
	/// A DECLARED DEVICE'S RIGHT EAR (`setFieldsR`): the resolved row as the right ear hears it, for the controls marked; every `setFields` forgets it.
	std::array<float, device::kMaxDeviceFields> resolvedR {};
	device::ControlMask rightLive {};
	/// Per control: the `param_mod` offset last handed to the plugin, in its own units (0: none), and how many pieces it has been 0 for.
	std::array<double, kBankSize> lastMod {};
	std::array<uint32_t, kBankSize> quietPieces {};
	/// A BIT PER CONTROL whose offset is moving (set at once, cleared after `kQuietPieces` pieces of none): what the plugin's indication is told.
	static constexpr size_t kRowWords = (kBankSize + 63) / 64;
	using RowBits = std::array<uint64_t, kRowWords>;
	std::array<std::atomic<uint64_t>, kRowWords> modulatedBits {};
	/// How many controls from the first the audio thread's copy has anything on: past them every one is unbound or rests, and costs a block nothing.
	size_t snapRows = 0;
	static constexpr uint32_t kQuietPieces = 2048;
	/// The value road (audio thread), what the plugin holds of each control as far as we know (read by the message thread), and which road each takes
	/// (message thread); the quiet controls the list was last made with.
	std::array<ValueState, kBankSize> byValue {};
	std::array<std::atomic<double>, kBankSize> shadow {};
	std::array<std::atomic<double>, kBankSize> shadowBase {};
	/// A bit per control the plugin said it draws from our base and has read a record with one of (`param_mod_display.h`, `draws_from_base`): a value we send
	/// moves nothing under a hand. Any thread sets it.
	mutable std::atomic<uint32_t> readsBase { 0 };
	std::array<Road, kBankSize> takesBy {};
	std::bitset<kBankSize> quietListed;
	/// How long a base the row is expected to show is waited for, in pieces.
	static constexpr uint32_t kAwaitPieces = 256;
	/// Message thread: what the plugin was last told about each control (id, mapped, modulated) and the `modmask` last written to the row.
	std::array<uint32_t, kBankSize> indicatedId {};
	std::array<int8_t, kBankSize> indicated {};
	/// The masks last written to the row (-1: not yet).
	std::array<int, kMaskControls> mirroredMask = unwritten();
	[[nodiscard]] static constexpr std::array<int, kMaskControls> unwritten() {
		std::array<int, kMaskControls> none {};
		for (int& word : none) {
			word = -1;
		}
		return none;
	}
	TouchRing ring;
	/// WHAT THE HAND MOVED IN THE PLUGIN'S OWN EDITOR WHILE A SOURCE WAS ARMED (see `wiggle.h`), and whether assigning was on at the last beat.
	WiggleTracker wiggle;
	bool wiggleArmed = false;
	/// THE HOST'S CLOCK for the block (`setTransportClock`, audio thread), handed to the plugin on every block; and the plugin's own latency, read after each activate.
	device::TransportClock clock {};
	std::atomic<uint32_t> latency { 0 };
	/// WHAT THE HOST WAS LAST TOLD ITS SLOTS ARE CALLED (`reportSlotCaptions`).
	std::vector<device::HostSlotCaption> sentCaptions;
	/// SAMPLES SINCE THE INPUT LAST CARRIED SOUND (saturating), kept by the audio thread for `holdsTail`. Starts "long ago": a device that has heard nothing holds nothing.
	uint64_t samplesSinceInput = kNeverHeard;
	/// A PLUGIN THAT TAKES NOTES AND DECLARED NO AUDIO INPUT (set at activate): its output is summed onto the bus, and its "input" is the notes held for it.
	bool isInstrument = false;
	/// AN INSTRUMENT WITH NO AUDIO INPUT: its output is summed onto the bus (the other kind is in series, as an effect is).
	bool layered = false;
	std::vector<float> dryL;
	std::vector<float> dryR;
	/// WHETHER THE PLUGIN'S OUTPUT IS WRITTEN AS EXACT ZEROS this block (`hosting/silence_gate.h`): audio thread only, beside `samplesSinceInput`.
	hosting::SilenceGate gate;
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

	// --- WHAT THE PLUGIN'S OWN EDITOR READS (param-mod-display): published on the message thread, read from any thread under `displayMutex`. ---
	/// THE TIMER THAT PUBLISHES WHILE THE EDITOR IS OPEN (0: none), and its period: a route edited anywhere reaches the editor within it.
	uint32_t displayTimer = 0;
	static constexpr uint32_t kDisplayPeriodMs = 33;
	struct DisplayEntry {
		uint32_t id = kNoParam;
		uint32_t flags = 0;
		double lo = 0.0;
		double hi = 0.0;
		double loNorm = 0.0;
		double hiNorm = 0.0;
		int32_t control = -1;
		/// Modulated by its value (`Road::Value`): the record then carries the base and the offset beside the reach.
		bool byValue = false;
		/// A stereo modulation reaches it: the record then carries each ear's offset.
		bool stereo = false;
		/// A declared control that is modulated: its modulation reaches the plugin by control events, so the record carries the offset now.
		bool toldOffset = false;
		friend bool operator==(const DisplayEntry&, const DisplayEntry&) = default;
	};
	mutable std::mutex displayMutex;
	/// THE PARAMETERS THE PLUGIN'S EDITOR HAS READ THE HOST'S RECORD OF (the opt-in): it draws their modulation, so assigning them is its own; guarded by `displayMutex`.
	mutable std::vector<uint32_t> readIds;
	/// One entry per bank control, or per control of a declared device that something stands on.
	std::vector<DisplayEntry> displayed;
	/// WHAT THE MESSAGE THREAD LAST PUBLISHED, its own copy (no lock): a publish that changes nothing compares against it and returns.
	std::vector<DisplayEntry> published;
	/// The message thread's scratch for the next publish.
	std::vector<DisplayEntry> nextEntries;
	bool publishedAssigning = false;
	bool publishedRoom = false;
	uint32_t publishedList = 0xFFFFFFFFu;
	std::array<uint32_t, 3> publishedColors { 0, 0, 0 };
	bool displayAssigning = false;
	/// Whether a pick could take a bank control now, and the parameters a pick would take one for (sorted ids: those listed that take modulation).
	bool displayRoom = false;
	std::vector<uint32_t> displayTakes;
	std::array<uint32_t, 3> displayColors { 0, 0, 0 }; ///< mapped, modulated, armed (0xRRGGBB)
	uint64_t displayGeneration = 1;
	/// THE EDITOR'S ASSIGN DRAGS, as they came (a run of moves kept as its last), for the card that holds the assign; under `displayMutex`.
	/// WHAT AN EDITOR POINTS AT: a parameter by its id, or (a declared control asked by key) `kByField` and the device's control.
	static constexpr uint64_t kByField = 1ull << 32;
	static constexpr uint64_t kNoTarget = ~0ull;
	struct GuestDrag {
		uint64_t target = kNoTarget;
		uint32_t phase = 0;
		double travel = 0.0;
	};
	std::array<GuestDrag, 32> drags {};
	size_t dragCount = 0;
	uint64_t dragging = kNoTarget; ///< what the drag the plugin is in points at
	/// THE DECLARED CONTROLS THE RUNNING PLUGIN HAS, by key (the text is the shape's, kept for the process's life), under `displayMutex`.
	struct ControlKey {
		const char* key = nullptr;
		uint32_t field = 0;
		bool modulatable = false;
	};
	std::vector<ControlKey> displayKeys;
	/// Who took the running drag's beginning, and the field it goes to. MESSAGE THREAD.
	const void* dragOwner = nullptr;
	size_t dragField = 0;
	/// THE PARAMETERS WHOSE CONTROLS THE PLUGIN SAID ITS EDITOR DRAWS FROM OUR BASE (`draws_from_base`), under `displayMutex`; the running plugin's own.
	std::vector<uint32_t> drawnFromBase;
	static constexpr size_t kMaxDrawnFromBase = 4096;
	/// A test's watch on what the editor reads and presses (`watchEditorForTest`).
	EditorWatch watch;
	/// The clicks the editor sent while assigning, taken on the next `service` (a touch, as a gesture would be).
	std::array<uint64_t, 16> clicks {};
	size_t clickCount = 0;
	/// THE HOST'S MAPPING COLOUR, the one `param-indication` sends (`ClapGuest::setParamIndication`).
	static constexpr uint32_t kMappedRgb = 0x2AB7A8;
	/// THE TWO EARS' COLOURS, those our own ring marks them in.
	static constexpr uint32_t kEarLeftRgb = 0x3FD0FF;
	static constexpr uint32_t kEarRightRgb = 0xFF5FD2;

	// --- THE EXPORT BANK (mod-outputs). Message-thread truth: which plugin output each export reads. ---
	std::vector<ExportBinding> exportTable;
	bool exportsSet = false;
	/// Per export, where its output's value sits in what the plugin hands after a process call (-1: unbound, gone, or no plugin): published to the audio thread.
	/// Room for the bank's exports, and for a declared device's sources (more of them).
	static constexpr size_t kOutputSlots = std::max<size_t>(kExportCount, device::kMaxDeviceOutputs);
	std::array<std::atomic<int>, kOutputSlots> exportOffset {};
	std::array<std::atomic<bool>, kOutputSlots> exportBipolar {};
	/// Whether its output is a pair, and the right ear's value (the left's, `exported`, for one that is not).
	std::array<std::atomic<bool>, kOutputSlots> exportStereo {};
	std::array<std::atomic<float>, kOutputSlots> exportedR {};
	/// Per export, its value after the last process call (the rest value, 0, when it has none): what `ModOps::outputAt` answers, a tick later.
	std::array<std::atomic<float>, kOutputSlots> exported {};
	/// THE VALUES THE PLUGIN HANDED, audio thread only.
	std::array<float, 4 * kOutputSlots> outputValues {};
	/// A BIT PER EXPORT THAT IS ON AND THAT A ROUTE READS (message thread writes on its beat; `holdsTail` reads): while any is, the plugin is kept running.
	std::atomic<uint64_t> routedExports { 0 };
	uint32_t mirroredOn = 0;
	uint32_t mirroredBi = 0;
	uint32_t mirroredStereo = 0;
	/// THE MIRRORS ARE WRITTEN WHOLE ON THE NEXT BEAT (a resolve, or a row the host may hold stale values in).
	bool exportMirrorDue = true;
	/// WHAT THE HOST WAS LAST TOLD THE EXPORTS AND THE DEVICE ARE CALLED (`LeafServices::setOutputCaptions`), and a restatement owed.
	std::vector<device::OutputCaption> captioned;
	bool captionsDue = true;
	/// THE BEAT THAT KEEPS `routedExports` TRUE while any export is on (0: none), and the plugin's own news that its outputs changed.
	uint32_t beatTimer = 0;
	static constexpr uint32_t kBeatPeriodMs = 33;
	std::atomic<bool> outputsChanged { false };

	// --- A DECLARED PLUGIN (level 3): the device's fields are the declared controls, then its own enable. ---
	bool declaredDevice = false;
	/// What the device is made of (the tag's shape), once a body names the plugin, and the name the body gave it.
	const hosting::DeclaredShape* shape = nullptr;
	std::string declaredName;
	/// Per field: where that control stands in the declaration the RUNNING plugin makes (-1: it has none, or none runs), and the parameter it is there.
	std::array<std::atomic<int32_t>, device::kMaxDeviceFields> liveControl {};
	std::array<std::atomic<uint32_t>, device::kMaxDeviceFields> liveParam {};
	/// Audio thread: the base and the offset the plugin was last told of each (a base of NaN: nothing yet), and a value of the plugin's own the row is
	/// expected to show, with what it showed when that was said and for how many pieces it has been waited for.
	std::array<float, device::kMaxDeviceFields> toldValue {};
	/// The value WE last said, which is what can come back as an echo: NaN once the plugin has moved by itself since.
	std::array<float, device::kMaxDeviceFields> saidValue {};
	std::array<float, device::kMaxDeviceFields> toldMod {};
	std::array<float, device::kMaxDeviceFields> toldModR {};
	std::array<float, device::kMaxDeviceFields> ownValue {};
	std::array<float, device::kMaxDeviceFields> ownFrom {};
	std::array<uint32_t, device::kMaxDeviceFields> ownHeld {};
	/// Whether the running plugin's declaration was read and taken when its controls were last matched. MESSAGE THREAD.
	bool declarationRead = false;
	/// Everything is to be said again (a plugin came, took a state or was activated): after its state, the host's bases are the truth.
	std::atomic<bool> sayAll { true };
	/// Per field: the base and the offset as last handed to the audio thread's sending (what the editor's display shows), whether a hand is on its
	/// parameter in the plugin (audio thread), and its span and steps in the running declaration.
	std::array<std::atomic<float>, device::kMaxDeviceFields> shownBase {};
	std::array<std::atomic<float>, device::kMaxDeviceFields> shownOffset {};
	std::array<std::atomic<float>, device::kMaxDeviceFields> shownOffsetR {};
	std::array<std::atomic<bool>, device::kMaxDeviceFields> shownStereo {};
	std::array<bool, device::kMaxDeviceFields> handOn {};
	/// **A HAND IN THE PLUGIN'S EDITOR ON A DECLARED CONTROL**, audio thread: its last value if the ring had no room for it (NaN: it did), and an end the ring
	/// had no room for, told on a later block. An end carries no other value: the row may have been given a newer one since. `dropHands` (message thread)
	/// lets every hand go: the editor or the plugin they were in has gone.
	std::array<float, device::kMaxDeviceFields> handValue {}; ///< only while the ring had no room for it, for the end to carry
	std::array<bool, device::kMaxDeviceFields> endOwed {};
	size_t endsOwed = 0;
	std::atomic<bool> dropHands { false };
	/// MESSAGE THREAD: the hands open now (the control, what it stood on when taken, what it was last given), each bracketed for the host's parameters,
	/// and those finished since a card last asked, for its undo.
	struct OpenHand {
		size_t field = 0;
		float before = 0.0f;
		float latest = 0.0f;
	};
	std::vector<OpenHand> openHands;
	std::vector<HandStep> handSteps;
	static constexpr size_t kMaxHandSteps = 64;
	std::array<std::atomic<float>, device::kMaxDeviceFields> fieldSpan {};
	std::array<std::atomic<bool>, device::kMaxDeviceFields> fieldStepped {};
	std::array<std::atomic<float>, device::kMaxDeviceFields> fieldMin {};
	/// AN UNDECLARED PARAMETER'S FIELD (`kPlainControl`) is reached by parameter events, by the road the plugin allows (`roadOf`): `liveControl` says
	/// `kPlainField` for one, `kNoField` for a field the running plugin has nothing for.
	static constexpr int32_t kNoField = -1;
	static constexpr int32_t kPlainField = -2;
	std::array<std::atomic<Road>, device::kMaxDeviceFields> fieldRoad {};
	/// What the plugin holds of a field on the value road, for its editor's record; and whether it draws it from our base and has been given one (then we
	/// send over its hand).
	std::array<std::atomic<float>, device::kMaxDeviceFields> shownHeld {};
	mutable std::array<std::atomic<bool>, device::kMaxDeviceFields> readsField {};
	/// A plain field whose value the patch does not hold takes the PLUGIN'S: pending until the message thread has read it, nothing being sent meanwhile;
	/// then handed to the audio thread as what the plugin holds.
	std::array<std::atomic<bool>, device::kMaxDeviceFields> adoptPending {};
	std::array<std::atomic<float>, device::kMaxDeviceFields> adoptValue {}; ///< NaN: none (set so at construction)
	/// The plain keys the body just loaded holds values under, while its first mapping is due.
	std::vector<std::string> savedPlain;
	bool adoptDue = false;
	/// Parameters the plugin offers a host that this device has no field for.
	size_t unoffered = 0;

	OpsPlugin() {
		for (auto& c : liveControl) {
			c.store(-1, std::memory_order_relaxed);
		}
		for (auto& v : adoptValue) {
			v.store(kNaN, std::memory_order_relaxed);
		}
		for (auto& o : exportOffset) {
			o.store(-1, std::memory_order_relaxed);
		}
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
			startDisplayTimer();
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
		hosted->guiFrameSized(width, height); // the frame is at the plugin's size now: a view that lays itself out from its window is told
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
		startDisplayTimer();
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
		uint32_t width = 0;
		uint32_t height = 0;
		if (hosted->guiRescale(scale, &width, &height)) {
			frame->setContentSize(width, height); // in the plugin's own units, as it says them: never the frame's pixels handed back
			hosted->guiFrameSized(width, height);
		}
	}

	/// **CLOSE IT: the plugin's editor first, then our frame, then the descriptor given back** — never the other way, and the plugin's window is not touched after.
	/// PUBLISH ON A TIMER OF THE HOST'S WHILE AN EDITOR IS OPEN, and once now.
	void startDisplayTimer() {
		publishDisplay();
		if (displayTimer == 0 && services.offers(&device::LeafServices::registerTimer)) {
			displayTimer = services.registerTimer(services.host, services.self, kDisplayPeriodMs);
		}
	}
	void stopDisplayTimer() {
		if (displayTimer != 0 && services.offers(&device::LeafServices::unregisterTimer)) {
			services.unregisterTimer(services.host, services.self, displayTimer);
		}
		displayTimer = 0;
	}

	void closeEditor() {
		endHands();
		stopDisplayTimer();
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
			closeByHand();
		}
	}

	/// THE EDITOR CLOSED WITH THE PLUGIN STAYING: what its hands did last is taken before they are let go.
	void closeByHand() {
		if (declaredDevice) {
			takeHands();
		}
		closeEditor();
	}

	/// **WHETHER THE PLUGIN STILL HOLDS SOUND THAT WILL COME OUT WITH NO NEW INPUT** (`AudioOps::holdsTail`), read from what the plugin says about its tail (CLAP's tail
	/// extension, asked each time: it may change). A FINITE TAIL holds for that many samples after the input last sounded, and the lane may sleep only once the output is also
	/// exactly silent (the host's own rule, which this does not replace). AN INFINITE TAIL (0xFFFFFFFF) holds for as long as the plugin is running, with no timeout: it
	/// never finishes by design. NO TAIL EXTENSION holds nothing: the plugin is judged by its output alone, as every device without this op is. AUDIO THREAD.
	/// **A ROUTED EXPORT KEEPS THE PLUGIN RUNNING** too, whatever its audio is doing: the export's values come from its process calls.
	[[nodiscard]] bool holdsTail() const {
		if (!active || hosted == nullptr) {
			return false;
		}
		if (routedExports.load(std::memory_order_acquire) != 0u) {
			return true;
		}
		uint32_t tail = 0;
		// A GUEST THAT HOLDS A NOTE (or a pedal over one) is not finished, however quiet it is just now and whatever it says of its tail: a release may be longer than any tail it reports,
		// and a note held with its output muted (a sustained note, a patch that is silent for a while) is still a sound that is coming.
		if (isInstrument && (hosted->heldNotes() != 0 || hosted->pedalsHeld())) {
			return true;
		}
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
		handSteps.clear(); // steps on a plugin that is going are nobody's
		stopWakeTimer();
		wakeAsked.store(false, std::memory_order_release);
		resetOwed.store(false, std::memory_order_release);
		gestures = false;
		wiggle.reset();
		wiggleArmed = false;
		{
			const std::lock_guard<std::mutex> lock(displayMutex);
			readIds.clear();
		}
		written.store(writes.load(std::memory_order_relaxed), std::memory_order_release); // values for the plugin going away are nobody's
		unapplied.clear();
		notesWanted.store(false, std::memory_order_release);
		controllersWanted.store(false, std::memory_order_release);
		isInstrument = false;
		layered = false;
		if (hosted != nullptr) {
			hosted->deactivate();
			hosted.reset();
		}
		noteQCount = 0;
		guiKind = hosting::HostedPlugin::GuiKind::None;
		latency.store(0, std::memory_order_release);
		active = false;
		declarationRead = false;
		// WHAT THAT PLUGIN SAID OF ITS EDITOR goes with it: the next one says its own.
		{
			const std::lock_guard<std::mutex> lock(displayMutex);
			drawnFromBase.clear();
		}
		readsBase.store(0, std::memory_order_relaxed);
		for (auto& field : readsField) {
			field.store(false, std::memory_order_relaxed);
		}
		for (size_t k = 0; k < exportOffset.size(); ++k) {
			exportOffset[k].store(-1, std::memory_order_relaxed);
			exported[k].store(0.0f, std::memory_order_relaxed);
			exportedR[k].store(0.0f, std::memory_order_relaxed);
		}
		routedExports.store(0, std::memory_order_release);
		stopBeat();
	}

	void activateIfPrepared() {
		active = false;
		notesWanted.store(false, std::memory_order_release);
		controllersWanted.store(false, std::memory_order_release);
		noteQCount = 0;
		if (hosted == nullptr || !prepared) {
			return;
		}
		if (!hosted->activate(rate, maxFrames)) {
			error = "the plugin refused to activate";
			return;
		}
		active = true;
		notesWanted.store(hosted->takesNotes(), std::memory_order_release);
		controllersWanted.store(hosted->takesNotes() && hosted->takesControllers(), std::memory_order_release);
		// AN INSTRUMENT: a guest that takes notes and either declares no audio input, or declares itself an instrument (the CLAP feature; a vocoder-style one has an input too).
		// WITHOUT AN AUDIO INPUT its output is LAYERED: added to the bus that passes by. WITH ONE it is IN SERIES, like an effect: the bus goes in and what the plugin makes of it
		// (its voices, and whatever it does with the input) is what continues.
		isInstrument = hosted->takesNotes() && (!hosted->hasAudioInput() || hosted->isInstrumentClass());
		layered = isInstrument && !hosted->hasAudioInput();
		dryL.assign(layered ? static_cast<size_t>(maxFrames) : 0u, 0.0f); // the bus kept beside a layered instrument's output: sized here, never on the audio thread
		dryR.assign(dryL.size(), 0.0f);
		gate.configure(rate);
		sayAll.store(true, std::memory_order_release);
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
		if (bound && !resting[k]) {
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
		if (declaredDevice) {
			mapDeclared();
			return;
		}
		table = hasBody ? body.bindings : std::vector<Binding> {};
		if (table.size() > kBankSize) {
			table.resize(kBankSize);
		}
		boundCount = table.size();
		dead.fill(false);
		resting.fill(false);
		for (size_t k = 0; k < boundCount; ++k) {
			resting[k] = table[k].resting;
		}
		restSeen.fill(std::numeric_limits<double>::quiet_NaN());
		assignDue = true;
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
			shadowBase[k].store(std::numeric_limits<double>::quiet_NaN(), std::memory_order_relaxed);
			readsBase.fetch_and(~(1u << k), std::memory_order_relaxed);
			publishSlot(k, k < boundCount && hosted != nullptr && !dead[k], kNaN);
		}
		readList();
		mirroredBound = -1;
		mirroredMask = unwritten();
		indicated.fill(0);
		indicatedId.fill(kNoParam);
		resolveExports();
		publishDisplay();
	}

	// ---------------------------------------------------------------------------------------------
	// THE EXPORT BANK, MESSAGE THREAD
	// ---------------------------------------------------------------------------------------------

	/// **THE EXPORTS AS THE BODY HAS THEM, AGAINST THE PLUGIN AS IT IS NOW.** A body that never set them (none, or one from before the bank) is PREFILLED with the
	/// plugin's first sixteen outputs in its own order. Each export then finds its output by id: an id the plugin no longer declares, or no plugin at all,
	/// leaves the export bound but OFF, publishing its rest value, with its routes standing. A declaration found refreshes the stored name and flags.
	void resolveExports() {
		exportTable = hasBody ? body.exports : std::vector<ExportBinding> {};
		exportsSet = hasBody && body.exportsSet;
		matchExports();
	}

	/// WHAT THE RUNNING PLUGIN DECLARES NOW, in its order.
	[[nodiscard]] std::vector<hosting::HostedPlugin::ModOutputInfo> declaredOutputs() const {
		std::vector<hosting::HostedPlugin::ModOutputInfo> declared;
		if (hosted != nullptr) {
			const size_t n = hosted->modOutputCount();
			for (size_t i = 0; i < n; ++i) {
				hosting::HostedPlugin::ModOutputInfo info;
				if (hosted->modOutputInfo(i, &info)) {
					declared.push_back(std::move(info));
				}
			}
		}
		return declared;
	}

	/// **THE EXPORT TABLE AS IT STANDS, AGAINST THE PLUGIN AS IT IS NOW** (prefilled first when it was never set): each export finds its output by id.
	void matchExports() {
		const std::vector<hosting::HostedPlugin::ModOutputInfo> declared = declaredOutputs();
		if (hosted != nullptr) {
			if (!exportsSet) {
				for (size_t i = 0; i < declared.size() && exportTable.size() < kExportCount; ++i) {
					exportTable.push_back(ExportBinding { declared[i].id, declared[i].name, declared[i].bipolar, declared[i].stereo });
				}
				exportsSet = true;
			}
		}
		for (size_t k = 0; k < kExportCount; ++k) {
			int offset = -1;
			bool bipolar = k < exportTable.size() && exportTable[k].bipolar;
			bool stereo = false;
			if (k < exportTable.size()) {
				int at = 0;
				for (const auto& d : declared) {
					if (d.id == exportTable[k].id) {
						offset = at;
						bipolar = d.bipolar;
						stereo = d.stereo;
						exportTable[k] = ExportBinding { d.id, d.name, d.bipolar, d.stereo };
						break;
					}
					at += d.stereo ? 2 : 1; // a stereo output takes two values, left then right
				}
			}
			exportOffset[k].store(offset, std::memory_order_relaxed);
			exportBipolar[k].store(bipolar, std::memory_order_relaxed);
			exportStereo[k].store(offset >= 0 && stereo, std::memory_order_relaxed);
			if (offset < 0) {
				exported[k].store(0.0f, std::memory_order_relaxed);
				exportedR[k].store(0.0f, std::memory_order_relaxed);
			}
		}
		std::atomic_thread_fence(std::memory_order_release);
		exportMirrorDue = true;
		captionsDue = true;
		ensureBeat();
	}

	[[nodiscard]] uint64_t exportsOn() const {
		uint64_t m = 0;
		for (size_t k = 0; k < exportOffset.size(); ++k) {
			m |= exportOffset[k].load(std::memory_order_relaxed) >= 0 ? uint64_t { 1 } << k : uint64_t { 0 };
		}
		return m;
	}

	/// WHICH EXPORTS A ROUTE READS, asked of the host that owns the routes: kept on the beat, so `holdsTail` (audio thread) reads a word.
	void refreshRouted() {
		uint64_t m = 0;
		const uint64_t on = exportsOn();
		if (services.offers(&device::LeafServices::outputRouted)) {
			for (size_t k = 0; k < exportOffset.size(); ++k) {
				if (((on >> k) & 1u) != 0u && services.outputRouted(services.host, services.self, k)) {
					m |= uint64_t { 1 } << k;
				}
			}
		}
		routedExports.store(m, std::memory_order_release);
	}

	/// A TIMER OF THE HOST'S WHILE ANY EXPORT IS ON (a route made anywhere must reach `routedExports` without a hand on this device), none otherwise.
	void ensureBeat() {
		const bool want = exportsOn() != 0u;
		if (want && beatTimer == 0 && services.offers(&device::LeafServices::registerTimer)) {
			beatTimer = services.registerTimer(services.host, services.self, kBeatPeriodMs);
		}
		else if (!want && beatTimer != 0) {
			stopBeat();
		}
	}
	void stopBeat() {
		if (beatTimer != 0 && services.offers(&device::LeafServices::unregisterTimer)) {
			services.unregisterTimer(services.host, services.self, beatTimer);
		}
		beatTimer = 0;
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
		resting[k] = false;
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
		publishDisplay();
		if (services.offers(&device::LeafServices::markDirty)) {
			services.markDirty(services.host, services.self);
		}
		return true;
	}

	/// A RESTING CONTROL TAKEN: from now on it drives its parameter, from where the plugin holds it, as one bound by a hand does.
	void take(size_t k) {
		if (k >= boundCount || !resting[k]) {
			return;
		}
		resting[k] = false;
		table[k].resting = false;
		if (hosted != nullptr && !dead[k]) {
			const float adopt = normalOf(paramValue(table[k].id), table[k].min, table[k].max);
			publishSlot(k, true, adopt);
			if (services.offers(&device::LeafServices::setOwnField)) {
				services.setOwnField(services.host, services.self, kFirstBank + k, adopt);
			}
		}
		mirrorBank();
		if (services.offers(&device::LeafServices::markDirty)) {
			services.markDirty(services.host, services.self);
		}
	}

	/// **EVERY PARAMETER THE LIST SHOWS IS GIVEN A CONTROL**, in the plugin's order, while there are controls: at the plugin's arrival, and for one it adds
	/// later. Each rests. Opening a patch this way is no edit of it.
	void assignRows() {
		if (!assignDue || hosted == nullptr || !services.offers(&device::LeafServices::setOwnField)) {
			return;
		}
		assignDue = false;
		std::vector<uint32_t> have;
		have.reserve(boundCount);
		for (size_t k = 0; k < boundCount && k < table.size(); ++k) {
			have.push_back(table[k].id);
		}
		std::sort(have.begin(), have.end());
		for (const ParamRow& p : listed) {
			if (boundCount >= kBankSize) {
				break;
			}
			hosting::HostedPlugin::ParamInfo info;
			if (p.unavailable || std::binary_search(have.begin(), have.end(), p.id) || !hosted->paramInfo(p.id, &info)) {
				continue;
			}
			const size_t k = boundCount;
			if (k >= table.size()) {
				table.resize(k + 1);
			}
			table[k] = Binding { p.id, info.name, info.min, info.max, info.stepped, info.modulatable, true };
			takesBy[k] = roadOf(info, hosted->nonDestructiveMod());
			dead[k] = false;
			resting[k] = true;
			restSeen[k] = std::numeric_limits<double>::quiet_NaN();
			boundCount = k + 1;
			publishSlot(k, false, kNaN);
		}
		mirrorBank();
	}

	/// A ROUTE OR A HOST PIN MADE ON A RESTING CONTROL TAKES IT. A host that cannot say what stands on a control takes none this way.
	void takeRouted() {
		if (!services.offers(&device::LeafServices::controlUse)) {
			return;
		}
		for (size_t k = 0; k < boundCount; ++k) {
			if (resting[k] && useOf(k) != 0u) {
				take(k);
			}
		}
	}

	/// A RESTING CONTROL SHOWS WHERE ITS PARAMETER IS, written when the plugin's value moved.
	void followResting() {
		if (hosted == nullptr || !services.offers(&device::LeafServices::setOwnField)) {
			return;
		}
		// THE RESTING CONTROLS' VALUES IN ONE CALL, the plugin's parameter extension looked up once and not once a control. While a write of ours is not yet applied
		// each is asked alone, as `paramValue` answers it: what is shown is what was written.
		if (written.load(std::memory_order_acquire) == writes.load(std::memory_order_relaxed)) {
			unapplied.clear();
		}
		const bool together = unapplied.empty();
		std::array<uint32_t, kBankSize> ids;
		std::array<double, kBankSize> values;
		std::array<uint8_t, kBankSize> got;
		size_t run = 0;
		for (size_t k = 0; together && k < boundCount; ++k) {
			if (resting[k] && !dead[k]) {
				ids[run++] = table[k].id;
			}
		}
		if (together) {
			hosted->paramValues(ids.data(), run, values.data(), got.data());
		}
		size_t at = 0;
		for (size_t k = 0; k < boundCount; ++k) {
			if (!resting[k] || dead[k]) {
				continue;
			}
			const double now = together && got[at] != 0u ? values[at] : paramValue(table[k].id); // one the plugin gave none for is asked as before: its default
			++at;
			if (now != restSeen[k]) {
				restSeen[k] = now;
				services.setOwnField(services.host, services.self, kFirstBank + k, normalOf(now, table[k].min, table[k].max));
			}
		}
	}

	/// WHAT STANDS ON CONTROL `k` OUTSIDE THE ROW. A host that cannot say is taken to have a route on it, so no control is ever taken back under it.
	[[nodiscard]] uint32_t useOf(size_t k) const { return usesFresh && k < uses.size() ? uses[k] : useOfField(kFirstBank + k); }
	/// WHAT STANDS ON THE WHOLE BANK, asked of the host once for a beat (`LeafServices::controlUses`), where a control at a time walks the host's routes and slots for each:
	/// `useOf` answers from it until the beat ends. A host that has no such entry is asked a control at a time, as before.
	mutable std::array<uint32_t, kBankSize> uses {};
	mutable bool usesFresh = false;
	void fetchUses() const {
		usesFresh = services.offers(&device::LeafServices::controlUses) && services.controlUses(services.host, services.self, kFirstBank, kBankSize, uses.data());
	}
	[[nodiscard]] uint32_t useOfField(size_t field) const {
		if (!services.offers(&device::LeafServices::controlUse)) {
			return device::kControlRouted;
		}
		return services.controlUse(services.host, services.self, field);
	}

	[[nodiscard]] bool inUse(size_t k) const { return k < boundCount && k < table.size() && useOf(k) != 0u; }

	/// THE CONTROL FOR A PARAMETER SOMETHING IS ABOUT TO STAND ON: its own when it has one; else the next never bound; else one that nothing stands on, which takes
	/// the new parameter (until then it keeps its old one, so an undone route removal finds it as it was). -1 when all sixteen are in use.
	int acquire(uint32_t id) {
		if (const int have = slotOfId(id); have >= 0) {
			full = false;
			take(static_cast<size_t>(have));
			return have;
		}
		size_t k = std::min(boundCount, kBankSize);
		// A FULL BANK GIVES UP A RESTING CONTROL FIRST, the last of them: the plugin's early parameters keep theirs.
		for (size_t i = kBankSize; k == kBankSize && i-- > 0;) {
			if (resting[i] && !inUse(i)) {
				k = i;
			}
		}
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
			if (quietListed.test(k)) {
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
	[[nodiscard]] std::bitset<kBankSize> quietMask() const {
		std::bitset<kBankSize> mask;
		for (size_t k = 0; hosted != nullptr && k < boundCount && k < table.size(); ++k) {
			if (takesBy[k] == Road::None && routed(k)) {
				mask.set(k);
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
		syncAssigning();
	}

	/// THE ASSIGN BEGAN OR ENDED: the frame's glow, and what the editor reads. **CALLS NOTHING OF THE HOST'S**: a hold may be dropped while the host is going.
	void syncAssigning() {
		syncGlow();
		if (assigning() == publishedAssigning) {
			return;
		}
		publishedAssigning = assigning();
		const std::lock_guard<std::mutex> lock(displayMutex);
		displayAssigning = publishedAssigning;
		++displayGeneration;
	}

	/// WHETHER A MODULATION ASSIGN IS RUNNING: an editor holds one, and Escape in the frame has not ended it.
	[[nodiscard]] bool assigning() const { return assignHolds > 0 && !glowEscaped; }

	/// WHETHER PARAMETER `id` IS LISTED AND TAKES A HOST'S MODULATION.
	[[nodiscard]] bool takesModulation(uint32_t id) const {
		return std::any_of(listed.begin(), listed.end(), [id](const ParamRow& p) { return p.id == id && p.modulatable; });
	}

	/// **A PICK IN THE PLUGIN'S EDITOR WHILE ASSIGNING** (param-mod-display's click): a parameter that takes modulation takes its bank control now, as a route
	/// dragged onto its row would, and is the last touched, so the card pins its row, ready for the amount. A click changes no binding that exists.
	void pickFromEditor(uint64_t target) {
		if (declaredDevice) {
			// A DECLARED CONTROL NEEDS NO BANK CONTROL TAKEN: the pick is its touch, which pins its row for the amount.
			if (const size_t k = fieldOfTarget(target); k != SIZE_MAX) {
				touchField(k);
				publishDisplay();
			}
			return;
		}
		const auto id = static_cast<uint32_t>(target);
		if (takesModulation(id)) {
			(void)acquire(id);
		}
		touch(id);
		publishDisplay();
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
			feedWiggle(e);
			gestures = gestures || e.kind != Kind::Value;
			if (e.kind == Kind::GestureBegin || (e.kind == Kind::Value && !gestures)) {
				touch(e.id);
			}
		}
	}

	/// WHETHER THE PLUGIN'S EDITOR READS THE HOST'S RECORD OF PARAMETER `id` (it is modulation-aware: assigning it is the plugin's own).
	[[nodiscard]] bool editorReads(uint32_t id) const {
		const std::lock_guard<std::mutex> lock(displayMutex);
		return std::find(readIds.begin(), readIds.end(), id) != readIds.end();
	}

	/// THE LISTED ROW OF PARAMETER `id`, or null.
	[[nodiscard]] const ParamRow* rowOf(uint32_t id) const {
		const auto it = std::find_if(listed.begin(), listed.end(), [id](const ParamRow& p) { return p.id == id; });
		return it == listed.end() ? nullptr : &*it;
	}

	/// WHAT THE PLUGIN DID, TO THE WIGGLE: only a continuous parameter nothing automates or pins is the hand's to wiggle, and what the device itself sent is not the hand's.
	void feedWiggle(const hosting::HostedPlugin::GuestEvent& e) {
		using Kind = hosting::HostedPlugin::GuestEvent::Kind;
		if (e.kind != Kind::Value && e.kind != Kind::GestureBegin && e.kind != Kind::GestureEnd) {
			return;
		}
		const ParamRow* row = rowOf(e.id);
		const int k = slotOfId(e.id);
		const bool held = k >= 0 && (useOf(static_cast<size_t>(k)) & (device::kControlHostPinned | device::kControlHostAutomated)) != 0u;
		const bool eligible = row != nullptr && !row->stepped && !row->unavailable && !held && !editorReads(e.id);
		if (row == nullptr) {
			return;
		}
		// WHAT THE DEVICE SENT COMING BACK is already left out on the audio thread (the value road's `echo`); what it put back itself is the tracker's own (`sent`).
		const double normal = e.kind == Kind::Value ? normalOf(e.value, row->min, row->max) : 0.0;
		const auto kind = e.kind == Kind::Value ? WiggleTracker::Kind::Value : e.kind == Kind::GestureBegin ? WiggleTracker::Kind::Begin : WiggleTracker::Kind::End;
		wiggle.hand(e.id, kind, normal, eligible, normalOf(paramValue(e.id), row->min, row->max));
	}

	/// THE WIGGLES OF THIS BEAT: when assigning ends or the armed source changes, each parameter the hand moved becomes a route from that source (its signed displacement), and goes back
	/// to where it started once the hand has let go. Escape ends assigning like any other exit (`st.cancels` moves with it and is no word to a wiggle): the routes are made, undo is the way back. A host that cannot say what is armed is one where nothing is assigning.
	void serviceWiggle() {
		if (hosted == nullptr || !services.offers(&device::LeafServices::assignState)) {
			return;
		}
		device::AssignState st {};
		if (!services.assignState(services.host, services.self, &st)) {
			st = device::AssignState {};
		}
		if (st.source != 0u && !wiggleArmed) {
			for (const ParamRow& p : listed) { // what each parameter holds as assigning begins is where a wiggle of it starts
				wiggle.prime(p.id, normalOf(paramValue(p.id), p.min, p.max));
			}
		}
		wiggleArmed = st.source != 0u;
		for (const WiggleTracker::Commit& c : wiggle.beat({ st.source, st.paused != 0u })) {
			bool ok = false;
			if (const ParamRow* row = rowOf(c.id); row != nullptr && services.offers(&device::LeafServices::assignRoute)) {
				if (const int k = acquire(c.id); k >= 0) { // a full bank is said on the card and skips this one
					ok = services.assignRoute(services.host, services.self, c.source, kFirstBank + static_cast<size_t>(k), static_cast<float>(c.depth));
				}
			}
			wiggle.committed(c.id, ok);
		}
		for (const WiggleTracker::Back& b : wiggle.takeBacks()) {
			const ParamRow* row = rowOf(b.id);
			if (row == nullptr) {
				continue;
			}
			const double plain = valueOf(static_cast<float>(b.value), row->min, row->max, false);
			if (const int k = slotOfId(b.id); k >= 0 && services.offers(&device::LeafServices::setOwnField)) {
				services.setOwnField(services.host, services.self, kFirstBank + static_cast<size_t>(k), static_cast<float>(b.value)); // the control's base, which the hand's moves took along
			}
			writeParam(b.id, plain);
			wiggle.sent(b.id, b.value);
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
		if (declaredDevice) {
			serviceDeclared();
			return;
		}
		fetchUses();
		const struct UsesEnd {
			OpsPlugin* self;
			~UsesEnd() { self->usesFresh = false; }
		} usesEnd { this };
		takeTouches();
		serviceWiggle();
		assignRows();
		takeRouted(); // before the masks and the captions below, which a taken control changes
		followResting();

		// A PARAMETER THE PLUGIN RENAMED OR RESCALED (`params.rescan`): the bound controls take its new declaration, and the DAW's slot names follow.
		if (bool valuesMoved = false; hosted != nullptr && hosted->paramsRescanPending(&valuesMoved)) {
			refreshBindingInfo(valuesMoved);
			hosted->paramsRescanHandled(); // after the bindings are published: the audio thread sends nothing in between
		}
		else if (quietMask() != quietListed) {
			readList();
		}
		takeClicks();
		// THE PLUGIN SAID ITS OUTPUTS CHANGED: read them again; each export keeps its id and finds it (or goes off).
		if (outputsChanged.exchange(false, std::memory_order_acq_rel)) {
			matchExports(); // the table stays the user's; each export finds its id again, or goes off
		}
		ensureBeat();
		refreshRouted();
		mirrorBank();
		captionOutputs();
		announce();
		reportSlotCaptions();
		publishDisplay();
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
		mirroredMask = unwritten(); // what takes a route may have changed
		restSeen.fill(std::numeric_limits<double>::quiet_NaN()); // a range may have changed under a resting control
		assignDue = true;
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
				if (!dead[k] && !resting[k] && !table[k].name.empty()) {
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

	/// **PUBLISH WHAT THE PLUGIN'S EDITOR READS** (message thread): each control something stands on, with its parameter and its reach in the parameter's own units
	/// (the provider's 0..1 reach times the parameter's span); whether an assign is running and what a pick would take; and the colours. A control nothing stands on is
	/// not published: the bank is not something the user manages. The generation moves only if any of it changed.
	/// A DECLARED DEVICE publishes the same records by the parameter under each control: one for each control something stands on.
	void publishDisplay() {
		std::vector<DisplayEntry>& next = nextEntries;
		next.assign(declaredDevice ? 0 : kBankSize, DisplayEntry {});
		const bool running = assigning();
		bool room = declaredDevice || boundCount < kBankSize;
		for (size_t k = 0; declaredDevice && shape != nullptr && k < shape->params.size() && k < liveParam.size(); ++k) {
			const uint32_t id = liveParam[k].load(std::memory_order_relaxed); // `kNoParam` for a control that is no parameter
			if (liveControl[k].load(std::memory_order_relaxed) == kNoField || useOfField(k) == 0u) {
				continue;
			}
			DisplayEntry e;
			e.id = id;
			e.control = static_cast<int32_t>(k);
			e.byValue = fieldRoad[k].load(std::memory_order_relaxed) == Road::Value;
			e.flags = OPTIN_PARAM_MOD_DISPLAY_MAPPED;
			float lo = 0.0f;
			float hi = 0.0f;
			if (services.offers(&device::LeafServices::routeReach) && services.routeReach(services.host, services.self, k, &lo, &hi)) {
				// THE REACH COMES AS A FRACTION OF THE CONTROL'S ROUTE SPAN, as an amount is; times that span, the parameter's own units.
				const double span = device::routeSpanOf(shape->params[k]);
				e.loNorm = static_cast<double>(lo);
				e.hiNorm = static_cast<double>(hi);
				e.lo = e.loNorm * span;
				e.hi = e.hiNorm * span;
			}
			if (e.lo != 0.0 || e.hi != 0.0) {
				e.flags |= OPTIN_PARAM_MOD_DISPLAY_MODULATED;
			}
			e.stereo = shownStereo[k].load(std::memory_order_relaxed);
			if (e.stereo) {
				e.flags |= OPTIN_PARAM_MOD_DISPLAY_STEREO;
			}
			e.toldOffset = liveControl[k].load(std::memory_order_relaxed) != kPlainField && (e.flags & OPTIN_PARAM_MOD_DISPLAY_MODULATED) != 0u;
			next.push_back(e);
		}
		for (size_t k = 0; !declaredDevice && k < kBankSize && k < boundCount && k < table.size(); ++k) {
			if (!inUse(k)) {
				room = true;
				continue;
			}
			if (dead[k] || takesBy[k] == Road::None) {
				continue; // no mark where nothing is sent
			}
			DisplayEntry& e = next[k];
			e.id = table[k].id;
			e.control = static_cast<int32_t>(k);
			e.byValue = takesBy[k] == Road::Value;
			e.flags = OPTIN_PARAM_MOD_DISPLAY_MAPPED;
			float lo = 0.0f;
			float hi = 0.0f;
			if (services.offers(&device::LeafServices::routeReach) && services.routeReach(services.host, services.self, kFirstBank + k, &lo, &hi)) {
				// THE BANK CONTROL IS THE PARAMETER'S RANGE AS 0..1, so the routes' reach in its units IS the fraction of that range; times the span, the
				// parameter's own units.
				const double span = table[k].max - table[k].min;
				e.loNorm = static_cast<double>(lo);
				e.hiNorm = static_cast<double>(hi);
				e.lo = e.loNorm * span;
				e.hi = e.hiNorm * span;
			}
			if (e.lo != 0.0 || e.hi != 0.0) {
				e.flags |= OPTIN_PARAM_MOD_DISPLAY_MODULATED;
			}
		}
		const std::array<uint32_t, 3> colors { kMappedRgb, glowRgb, glowRgb };
		// NOTHING CHANGED: compared against the message thread's own copy of what it last published, so the snapshot's lock is not taken and the
		// generation does not move (the beat costs the walk above and this compare, and readers never wait on it).
		const bool listMoved = publishedList != listGeneration;
		if (!listMoved && next == published && running == publishedAssigning && room == publishedRoom && colors == publishedColors) {
			return;
		}
		published = next;
		publishedAssigning = running;
		publishedRoom = room;
		publishedColors = colors;
		std::vector<uint32_t> takes;
		std::vector<ControlKey> keys;
		if (listMoved) {
			publishedList = listGeneration;
			for (size_t k = 0; declaredDevice && shape != nullptr && k < shape->params.size() && k < liveControl.size(); ++k) {
				if (liveControl[k].load(std::memory_order_relaxed) >= 0) {
					keys.push_back(ControlKey { shape->params[k].key, static_cast<uint32_t>(k), shape->params[k].modulatable });
				}
			}
			for (size_t k = 0; declaredDevice && shape != nullptr && k < shape->params.size() && k < liveParam.size(); ++k) {
				if (const uint32_t id = liveParam[k].load(std::memory_order_relaxed); id != OPTIN_NONE && shape->params[k].modulatable) {
					takes.push_back(id);
				}
			}
			for (size_t i = 0; !declaredDevice && i < listed.size(); ++i) {
				if (listed[i].modulatable) {
					takes.push_back(listed[i].id);
				}
			}
			std::sort(takes.begin(), takes.end());
		}
		const std::lock_guard<std::mutex> lock(displayMutex);
		if (listMoved) {
			displayTakes.swap(takes);
			displayKeys.swap(keys);
		}
		displayed = next;
		displayAssigning = running;
		displayRoom = room;
		displayColors = colors;
		++displayGeneration;
	}

	/// ONE RECORD FROM THE SNAPSHOT; the lock is held by the caller.
	void fillRecord(uint64_t target, optin_param_mod_display* out) const {
		const bool named = target != kNoTarget && (target & kByField) != 0u;
		const auto id = static_cast<uint32_t>(target);
		out->flags = 0;
		out->reach_lo = 0.0;
		out->reach_hi = 0.0;
		out->reach_lo_norm = 0.0;
		out->reach_hi_norm = 0.0;
		out->host_control = -1;
		out->value_flags = 0; // a host that modulates non-destructively leaves the optional base and live offset invalid
		out->base = 0.0;
		out->live_offset = 0.0;
		out->offset_left = 0.0;
		out->offset_right = 0.0;
		bool mapped = false;
		for (const DisplayEntry& e : displayed) {
			if (named ? e.control >= 0 && static_cast<uint32_t>(e.control) == id : e.id == id && e.id != kNoParam) {
				out->flags = e.flags;
				out->reach_lo = e.lo;
				out->reach_hi = e.hi;
				out->reach_lo_norm = e.loNorm;
				out->reach_hi_norm = e.hiNorm;
				out->host_control = -1; // reserved: a plugin does not show the host's own numbering
				if (e.stereo && e.control >= 0) {
					out->offset_left = static_cast<double>(shownOffset[static_cast<size_t>(e.control)].load(std::memory_order_relaxed));
					out->offset_right = static_cast<double>(shownOffsetR[static_cast<size_t>(e.control)].load(std::memory_order_relaxed));
				}
				// A DECLARED CONTROL'S OFFSET is told to the plugin's audio as events, which its editor does not hear: the record says what is added now. No
				// base: the plugin's own value is it.
				if (e.toldOffset && e.control >= 0) {
					out->value_flags = OPTIN_PARAM_MOD_DISPLAY_HAS_LIVE_OFFSET;
					out->live_offset = static_cast<double>(shownOffset[static_cast<size_t>(e.control)].load(std::memory_order_relaxed));
				}
				// WHERE THE VALUE ITSELF IS MOVED the plugin cannot tell base from modulated: both are given, read afresh each time.
				if (e.byValue && e.control >= 0) {
					const auto k = static_cast<size_t>(e.control);
					const double base = declaredDevice ? static_cast<double>(shownBase[k].load(std::memory_order_relaxed)) : shadowBase[k].load(std::memory_order_relaxed);
					const double held = declaredDevice ? static_cast<double>(shownHeld[k].load(std::memory_order_relaxed)) : shadow[k].load(std::memory_order_relaxed);
					if (std::isfinite(base) && std::isfinite(held)) {
						out->value_flags = OPTIN_PARAM_MOD_DISPLAY_HAS_BASE | OPTIN_PARAM_MOD_DISPLAY_HAS_LIVE_OFFSET;
						out->base = base;
						out->live_offset = held - base;
						// WHOEVER SAID IT DRAWS FROM OUR BASE, and has now been given one, may be sent values over its own hand.
						const bool draws = std::find(drawnFromBase.begin(), drawnFromBase.end(), e.id) != drawnFromBase.end();
						if (draws && declaredDevice) {
							readsField[k].store(true, std::memory_order_relaxed);
						}
						else if (draws) {
							readsBase.fetch_or(1u << k, std::memory_order_relaxed);
						}
					}
				}
				mapped = true;
				break;
			}
		}
		if (displayAssigning) {
			const ControlKey* asked = named ? keyOfField(id) : nullptr;
			const bool takes = named ? asked != nullptr && asked->modulatable : std::binary_search(displayTakes.begin(), displayTakes.end(), id);
			const bool pickable = !mapped && displayRoom && takes;
			out->flags |= OPTIN_PARAM_MOD_DISPLAY_ASSIGNING | (pickable ? OPTIN_PARAM_MOD_DISPLAY_ASSIGNABLE : 0u);
		}
	}

	/// ANY THREAD.
	void displayDrawsFromBase(uint32_t id) {
		const std::lock_guard<std::mutex> lock(displayMutex);
		if (drawnFromBase.size() < kMaxDrawnFromBase && std::find(drawnFromBase.begin(), drawnFromBase.end(), id) == drawnFromBase.end()) {
			drawnFromBase.push_back(id);
		}
	}

	/// THE EDITOR'S READS, ANY THREAD.
	bool displayGet(uint32_t id, optin_param_mod_display* out) const {
		const std::lock_guard<std::mutex> lock(displayMutex);
		fillRecord(id, out);
		sawRead(id, *out);
		return true;
	}
	void sawRead(uint32_t id, const optin_param_mod_display& record) const {
		if (std::find(readIds.begin(), readIds.end(), id) == readIds.end()) {
			readIds.push_back(id);
		}
		if (watch.read) {
			watch.read(id, record);
		}
	}
	void sawTaken(uint64_t target) const {
		if ((target & kByField) != 0u) {
			if (const ControlKey* c = keyOfField(static_cast<uint32_t>(target)); c != nullptr && watch.takenControl) {
				watch.takenControl(c->key);
			}
		}
		else if (watch.taken) {
			watch.taken(static_cast<uint32_t>(target));
		}
	}
	/// The lock is held by the caller of both.
	[[nodiscard]] const ControlKey* keyOfField(uint32_t field) const {
		const auto at = std::find_if(displayKeys.begin(), displayKeys.end(), [field](const ControlKey& c) { return c.field == field; });
		return at != displayKeys.end() ? &*at : nullptr;
	}
	[[nodiscard]] uint64_t targetOfKey(const char* key) const {
		const auto at = std::find_if(displayKeys.begin(), displayKeys.end(), [key](const ControlKey& c) { return std::strcmp(c.key, key) == 0; });
		return at != displayKeys.end() ? kByField | at->field : kNoTarget;
	}
	/// THE EDITOR'S CALLS ON A DECLARED CONTROL, ANY THREAD.
	bool displayGetControl(const char* key, optin_param_mod_display* out) const {
		const std::lock_guard<std::mutex> lock(displayMutex);
		const uint64_t target = targetOfKey(key);
		if (target == kNoTarget) {
			return false;
		}
		fillRecord(target, out);
		if (watch.readControl) {
			watch.readControl(key, *out);
		}
		return true;
	}
	[[nodiscard]] uint64_t targetOfKeyNow(const char* key) const {
		const std::lock_guard<std::mutex> lock(displayMutex);
		return targetOfKey(key);
	}
	/// MANY, FROM ONE SNAPSHOT: one lock for the call.
	bool displayGetMany(const uint32_t* ids, size_t n, optin_param_mod_display* out) const {
		const std::lock_guard<std::mutex> lock(displayMutex);
		for (size_t i = 0; i < n; ++i) {
			fillRecord(ids[i], &out[i]);
			sawRead(ids[i], out[i]);
		}
		return true;
	}
	/// A DRAG WHILE ASSIGNING, ANY THREAD: begun where a pick would be taken or something already stands, and then followed to its end whatever the assign
	/// does meanwhile.
	bool displayDrag(uint64_t target, uint32_t phase, double travel) {
		const std::lock_guard<std::mutex> lock(displayMutex);
		if (phase == OPTIN_PMD_DRAG_BEGIN) {
			optin_param_mod_display d {};
			fillRecord(target, &d);
			if ((d.flags & OPTIN_PARAM_MOD_DISPLAY_ASSIGNING) == 0u
			    || (d.flags & (OPTIN_PARAM_MOD_DISPLAY_ASSIGNABLE | OPTIN_PARAM_MOD_DISPLAY_MAPPED)) == 0u) {
				return false;
			}
			dragging = target;
			sawTaken(target);
			// A DRAG'S BEGINNING IS A PICK TOO, made on the next beat whoever follows the drag.
			if (clickCount < clicks.size()) {
				clicks[clickCount++] = target;
			}
			if (services.offers(&device::LeafServices::requestCallback)) {
				services.requestCallback(services.host, services.self);
			}
		}
		else if (target != dragging || phase > OPTIN_PMD_DRAG_END || !std::isfinite(travel)) {
			return false;
		}
		if (phase == OPTIN_PMD_DRAG_END) {
			dragging = kNoTarget;
		}
		const GuestDrag next { target, phase, std::isfinite(travel) ? travel : 0.0 };
		if (dragCount > 0 && phase == OPTIN_PMD_DRAG_MOVE && drags[dragCount - 1].phase == OPTIN_PMD_DRAG_MOVE) {
			drags[dragCount - 1] = next;
		}
		else if (dragCount < drags.size()) {
			drags[dragCount++] = next;
		}
		else if (phase == OPTIN_PMD_DRAG_END) {
			drags[dragCount - 1] = next; // an end is never lost
		}
		return true;
	}

	std::vector<AssignDrag> takeDrags(const void* owner) {
		std::array<GuestDrag, 32> taken {};
		size_t n = 0;
		{
			const std::lock_guard<std::mutex> lock(displayMutex);
			n = dragCount;
			taken = drags;
			dragCount = 0;
		}
		std::vector<AssignDrag> out;
		for (size_t i = 0; i < n; ++i) {
			const GuestDrag& d = taken[i];
			if (d.phase == OPTIN_PMD_DRAG_BEGIN) {
				// AS A PICK: the parameter takes its bank control (a declared one needs none) and is the last touched.
				pickFromEditor(d.target);
				const int bank = declaredDevice ? -1 : slotOfId(static_cast<uint32_t>(d.target));
				const size_t field = declaredDevice ? fieldOfTarget(d.target) : bank >= 0 ? kFirstBank + static_cast<size_t>(bank) : SIZE_MAX;
				dragOwner = field != SIZE_MAX ? owner : nullptr;
				dragField = field;			}
			if (dragOwner == owner && owner != nullptr) {
				out.push_back(AssignDrag { d.phase, dragField, d.travel });
			}
		}
		return out;
	}

	/// A CLICK WHILE ASSIGNING, ANY THREAD: the host's whenever it is assigning (the plugin starts no edit); a pick, queued for the message thread
	/// (`pickFromEditor`).
	bool displayClick(uint64_t target) {
		{
			const std::lock_guard<std::mutex> lock(displayMutex);
			if (!displayAssigning) {
				return false;
			}
			sawTaken(target);
			if (clickCount >= clicks.size()) {
				return true; // taken; a full queue drops the pick rather than letting an edit begin
			}
			clicks[clickCount++] = target;
		}
		if (services.offers(&device::LeafServices::requestCallback)) {
			services.requestCallback(services.host, services.self);
		}
		return true;
	}

	/// WHICH BOUND CONTROLS THE PLUGIN LETS A HOST MODULATE, as the bit mask the row mirrors (and `routeRefusal` reads). A binding to a parameter the
	/// plugin does not mark modulatable, or one the backend cannot modulate without moving, has no bit. The placeholder keeps what its body says.
	[[nodiscard]] std::array<int, kMaskControls> modMask() const {
		std::array<int, kMaskControls> mask {};
		for (size_t k = 0; k < boundCount && k < table.size(); ++k) {
			// A ROUTE THAT STANDS IS NEVER TAKEN AWAY because the plugin changed its mind: it goes quiet.
			const bool takes = hosted == nullptr ? table[k].modulatable : (!dead[k] && takesBy[k] != Road::None);
			if (takes || routed(k)) {
				mask[maskOf(k)] |= 1 << maskBitOf(k);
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
		const std::array<int, kMaskControls> mask = modMask();
		for (size_t m = 0; m < kMaskControls; ++m) {
			if (mask[m] != mirroredMask[m]) {
				services.setOwnField(services.host, services.self, kModMaskControl + m, static_cast<float>(mask[m]));
				mirroredMask[m] = mask[m];
			}
		}
		const int desired = static_cast<int>(boundCount);
		if (desired != mirroredBound) {
			services.setOwnField(services.host, services.self, kBoundControl, static_cast<float>(desired));
			mirroredBound = desired;
		}
		// THE EXPORTS' MIRRORS: on (an output the running plugin has) and its polarity, each written only when it moved.
		const auto on = static_cast<uint32_t>(exportsOn());
		uint32_t bi = 0;
		uint32_t pairs = 0;
		for (size_t k = 0; k < kExportCount; ++k) {
			bi |= exportBipolar[k].load(std::memory_order_relaxed) ? 1u << k : 0u;
			pairs |= exportStereo[k].load(std::memory_order_relaxed) ? 1u << k : 0u;
		}
		for (size_t k = 0; k < kExportCount; ++k) {
			if (exportMirrorDue || (((on ^ mirroredOn) >> k) & 1u) != 0u) {
				services.setOwnField(services.host, services.self, exportOnControl(k), static_cast<float>((on >> k) & 1u));
			}
			if (exportMirrorDue || (((bi ^ mirroredBi) >> k) & 1u) != 0u) {
				services.setOwnField(services.host, services.self, exportBipolarControl(k), static_cast<float>((bi >> k) & 1u));
			}
			if (exportMirrorDue || (((pairs ^ mirroredStereo) >> k) & 1u) != 0u) {
				services.setOwnField(services.host, services.self, exportStereoControl(k), static_cast<float>((pairs >> k) & 1u));
			}
		}
		mirroredOn = on;
		mirroredBi = bi;
		mirroredStereo = pairs;
		exportMirrorDue = false;
	}

	/// **THE NAMES THE HOST SHOWS: the plugin's own name for the device, each bound export's output name** (a missing plugin: none, so the declared names
	/// return). Told when they changed: a rebinding, the plugin's `changed`, a load.
	void captionOutputs() {
		if (!services.offers(&device::LeafServices::setOutputCaptions)) {
			return;
		}
		std::vector<device::OutputCaption> next;
		if (hosted != nullptr) {
			if (!hosted->displayName().empty()) {
				next.push_back(device::OutputCaption { device::kDeviceCaption, hosted->displayName() });
			}
			// A DECLARED DEVICE'S SOURCES GO BY THEIR DECLARED NAMES ALONE, as the Plugin device's exports do (no device name in front).
			for (size_t k = 0; declaredDevice && shape != nullptr && k < shape->outputs.size(); ++k) {
				next.push_back(device::OutputCaption { k, shape->outputs[k].name });
			}
			for (size_t k = 0; !declaredDevice && k < kExportCount && k < exportTable.size(); ++k) {
				if (exportOffset[k].load(std::memory_order_relaxed) >= 0 && !exportTable[k].name.empty()) {
					next.push_back(device::OutputCaption { k, exportTable[k].name });
				}
			}
		}
		if (!captionsDue && next == captioned) {
			return;
		}
		captioned = next;
		captionsDue = false;
		services.setOutputCaptions(services.host, services.self, captioned);
	}

	/// TELL THE PLUGIN WHICH OF ITS PARAMETERS WE DRIVE, and which a route is moving, when that changed (its window may mark them).
	void announce() {
		if (hosted == nullptr) {
			return;
		}
		const RowBits moving = movingBits();
		for (size_t k = 0; k < kBankSize; ++k) {
			const bool mapped = !resting[k] && inUse(k) && !dead[k];
			const uint32_t id = mapped ? table[k].id : kNoParam;
			const bool modulated = mapped && ((moving[k / 64] >> (k % 64)) & 1u) != 0u;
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
		snapRows = 0;
		for (size_t k = 0; k < kBankSize; ++k) {
			snapRows = snap[k].id != kNoParam ? k + 1 : snapRows;
		}
	}

	/// A BASE THAT CHANGED SINCE LAST BLOCK, AND IS NOT THE PLUGIN'S OWN DOING, GOES TO THE PLUGIN AT TIME 0 in its own units.
	void sendBases() {
		for (size_t k = 0; k < snapRows; ++k) {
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
	void markMoving(RowBits& bits, size_t k, bool moving) {
		if (moving) {
			quietPieces[k] = 0;
			bits[k / 64] |= uint64_t { 1 } << (k % 64);
		}
		else if (quietPieces[k] < kQuietPieces && ++quietPieces[k] == kQuietPieces) {
			bits[k / 64] &= ~(uint64_t { 1 } << (k % 64));
		}
	}
	[[nodiscard]] RowBits movingBits() const {
		RowBits bits {};
		for (size_t w = 0; w < kRowWords; ++w) {
			bits[w] = modulatedBits[w].load(std::memory_order_relaxed);
		}
		return bits;
	}
	void storeMoving(const RowBits& bits, const RowBits& before) {
		for (size_t w = 0; w < kRowWords; ++w) {
			if (bits[w] != before[w]) {
				modulatedBits[w].store(bits[w], std::memory_order_relaxed);
			}
		}
	}

	/// **THE VALUE ROAD**, for a parameter the plugin lets a host automate and not modulate: the base plus what the routes add, quantised to its steps and held
	/// to its range, sent AS THE VALUE once per piece and only when it differs from what the plugin holds. The base stays the row's: a route removed or at no
	/// depth sends the base itself. Nothing is sent while the row has yet to show what the plugin last said, or while a change of declarations waits to be
	/// read. UNDER A HAND on the parameter in the plugin it depends on the plugin: a BARE one draws its control from the value it holds, so nothing is sent
	/// over the hand and the offset returns on release; one that SAID IT DRAWS FROM OUR BASE (`readsBase`) does, so the sum goes on being sent, on the hand's
	/// value as it moves, and is heard.
	void sendValues() {
		if (hosted->paramsRescanPending(nullptr)) {
			return;
		}
		const RowBits before = movingBits();
		RowBits bits = before;
		for (size_t k = 0; k < snapRows; ++k) {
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
			const bool over = v.gesture && sendsOverHand(k);
			if (v.gesture && !over) {
				continue; // a bare plugin: nothing over the hand
			}
			bool rowBehind = false;
			if (!std::isnan(v.awaiting)) {
				// THE ROW SHOWS IT, or somebody else has moved the base since, or it is never coming.
				rowBehind = b != v.awaiting && b == v.awaitingFrom && ++v.held < kAwaitPieces;
				if (rowBehind && !over) {
					continue;
				}
				if (!rowBehind) {
					v.awaiting = kNaN;
				}
			}
			// WHILE THE ROW IS BEHIND A HAND we send over, the offset goes on the hand's own value.
			const double to = valueOf(rowBehind ? std::clamp(v.awaiting + (r - b), 0.0f, 1.0f) : r, s.min, s.max, s.stepped);
			if (!rowBehind) {
				v.baseValue = valueOf(b, s.min, s.max, s.stepped);
			}
			shadowBase[k].store(v.baseValue, std::memory_order_relaxed);
			v.offset = to != v.baseValue;
			if (to != v.sent) {
				v.remember(to);
				shadow[k].store(to, std::memory_order_relaxed);
				hosted->queueParamValue(s.id, to);
			}
			markMoving(bits, k, v.offset);
		}
		storeMoving(bits, before);
	}

	/// **WHETHER A VALUE THE PLUGIN PUT OUT IS OURS COMING BACK**: one of the last we sent, within half a percent of the span (a plugin that keeps coarse steps
	/// answers near what it was given), or the same step. Taken for a hand's it would become the base, and the offset would pile on itself.
	[[nodiscard]] bool sendsOverHand(size_t k) const { return ((readsBase.load(std::memory_order_relaxed) >> k) & 1u) != 0u; }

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
		// WHAT WE SENT OVER A HAND, handed straight back, is not the hand's: only the very value, a hand's own steps being as near as they please.
		if (v.gesture && sendsOverHand(k) && std::any_of(v.recent.begin(), v.recent.end(), [&](double sent) { return std::abs(sent - e.value) <= 1e-9 * std::abs(snap[k].max - snap[k].min); })) {
			return false;
		}
		// THE PLUGIN'S OWN MOVE: the base to be, once the row shows it; the offset goes on top of it then. IT IS THE BASE THE EDITOR IS TOLD AT ONCE: a plugin
		// that draws its control from that base would otherwise stand still under the hand. And it is not remembered among what we sent: only that can come
		// back as an echo, and a hand's next small step is none.
		v.sent = e.value;
		v.baseValue = e.value;
		shadowBase[k].store(e.value, std::memory_order_relaxed);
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
		const RowBits before = movingBits();
		RowBits bits = before;
		for (size_t k = 0; k < snapRows; ++k) {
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
		storeMoving(bits, before);
	}

	/// **THE EXPORTS' VALUES, RIGHT AFTER THE PLUGIN'S PROCESS CALL** (audio thread): each bound export reads its output's value as the plugin left it, clamped to
	/// its declared range (0..1, or -1..1 bipolar); one the plugin did not hand a value for keeps its last. `ModOps::outputAt` publishes them at the next tick.
	void takeExports() {
		// A DECLARED DEVICE'S SOURCES come through the declaration's own call; the bank's exports through the mod outputs'.
		const size_t n = declaredDevice ? hosted->declaredSourceValues(outputValues.data(), outputValues.size()) : hosted->modOutputValues(outputValues.data(), outputValues.size());
		for (size_t k = 0; k < exportOffset.size(); ++k) {
			const int at = exportOffset[k].load(std::memory_order_relaxed);
			if (at < 0 || static_cast<size_t>(at) >= n || !std::isfinite(outputValues[static_cast<size_t>(at)])) {
				continue;
			}
			const float lo = exportBipolar[k].load(std::memory_order_relaxed) ? -1.0f : 0.0f;
			const float left = std::clamp(outputValues[static_cast<size_t>(at)], lo, 1.0f);
			// A PAIR'S RIGHT is the value after its left; a mono output, and a pair the plugin cut short, says the left to both ears.
			const size_t next = static_cast<size_t>(at) + 1;
			const bool pair = exportStereo[k].load(std::memory_order_relaxed) && next < n && std::isfinite(outputValues[next]);
			exported[k].store(left, std::memory_order_relaxed);
			exportedR[k].store(pair ? std::clamp(outputValues[next], lo, 1.0f) : left, std::memory_order_relaxed);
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
				if (declaredDevice) {
					sendDeclared();
				}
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
		std::array<hosting::HostedPlugin::GuestEvent, hosting::HostedPlugin::kMaxGuestEvents> events;
		const size_t n = hosted->takeEvents(events.data(), events.size());
		bool pushed = false;
		for (size_t i = 0; i < n; ++i) {
			const hosting::HostedPlugin::GuestEvent& e = events[i];
			if (declaredDevice) {
				pushed = takeDeclaredEvent(e) || pushed;
				continue;
			}
			if (e.kind >= hosting::HostedPlugin::GuestEvent::Kind::ControlValue) {
				continue; // this device declares no control
			}
			bool echo = false;
			for (size_t k = 0; k < snapRows; ++k) {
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
			// A GESTURE'S BEGINNING OR A VALUE MAY BE A TOUCH, and its end says the hand let go (the wiggle's put-back): the message thread, which knows whether this plugin begins gestures, decides.
			if (!echo && ring.push(e)) {
				pushed = true;
			}
		}
		if (pushed && services.offers(&device::LeafServices::requestCallback)) {
			services.requestCallback(services.host, services.self);
		}
	}

	void processBlock(float* left, float* right, int frames) {
		takeWrites();
		if (declaredDevice) {
			sendDeclared();
		}
		else {
			refreshSnapshot();
			sendBases();
			sendMods();
			sendValues();
		}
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
		deliverNotes(frames);
		// **AN INSTRUMENT WITH NO AUDIO INPUT ADDS TO THE BUS** (what arrives is not its to rewrite): the bus is kept, the plugin runs, and its output is summed onto the kept bus below.
		// One WITH an audio input is in series, as an effect is: the bus is its input and its output is what continues (what it does with the input is its own business).
		// What the gate and the tail call "input" is, for an instrument, the notes it holds (a pedal's too), and for one in series the bus as well.
		const bool adds = layered && static_cast<size_t>(frames) <= dryL.size();
		if (adds) {
			std::copy(left, left + frames, dryL.begin());
			std::copy(right, right + frames, dryR.begin());
		}
		// THE INPUT'S LAST SOUND, for the tail (before the plugin rewrites the buffers in place).
		bool heard = false;
		if (isInstrument) {
			heard = hosted->heldNotes() != 0 || hosted->pedalsHeld();
		}
		if (!heard && !layered) {
			for (int i = 0; i < frames && !heard; ++i) {
				heard = left[i] != 0.0f || right[i] != 0.0f;
			}
		}
		samplesSinceInput = heard ? 0 : std::min(kNeverHeard, samplesSinceInput + static_cast<uint64_t>(frames));
		if (!hosted->processStereo(left, right, frames)) {
			// not processed: the bus is exactly as it came (a layered instrument's output is not added, an instrument in series passes what it was given)
		}
		else {
			// THE SILENCE GATE, decided after the plugin has run the block (so a block that opens it is passed whole, onset and all): a third-party plugin that rings on below
			// -130 dBFS, after its own tail and a second more, is written as exact zeros, which is what lets a rack that holds it sleep. The plugin keeps running.
			float peak = 0.0f;
			bool notANumber = false;
			for (int i = 0; i < frames; ++i) {
				const float a = std::fabs(left[i]);
				const float b = std::fabs(right[i]);
				peak = std::max(peak, std::max(a, b));
				notANumber |= (a != a) | (b != b);
			}
			if (notANumber) {
				peak = std::numeric_limits<float>::infinity();
			}
			const uint32_t events = hosted->eventsInLastBlock();
			uint32_t tail = 0;
			bool tailKnown = false;
			if (!heard && events == 0 && peak < hosting::kSilenceGateThreshold) {
				tailKnown = hosted->tailSamples(&tail);
			}
			if (gate.closes(heard, events != 0, peak, samplesSinceInput, tailKnown, tail, frames)) {
				std::fill(left, left + frames, 0.0f);
				std::fill(right, right + frames, 0.0f);
			}
			if (adds) {
				for (int i = 0; i < frames; ++i) {
					left[i] += dryL[static_cast<size_t>(i)];
					right[i] += dryR[static_cast<size_t>(i)];
				}
			}
		}
		takeExports();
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
		r.modDisplayGeneration = [](void* c) -> uint64_t {
			const auto* s = static_cast<const OpsPlugin*>(c);
			const std::lock_guard<std::mutex> lock(s->displayMutex);
			return s->displayGeneration;
		};
		r.modDisplayGet = [](void* c, uint32_t id, optin_param_mod_display* out) { return static_cast<const OpsPlugin*>(c)->displayGet(id, out); };
		r.modDisplayGetMany = [](void* c, const uint32_t* ids, size_t n, optin_param_mod_display* out) {
			return static_cast<const OpsPlugin*>(c)->displayGetMany(ids, n, out);
		};
		r.modDisplayColors = [](void* c, optin_param_mod_display_colors* out) {
			const auto* s = static_cast<const OpsPlugin*>(c);
			const std::lock_guard<std::mutex> lock(s->displayMutex);
			const auto rgb = [](uint32_t v) { return optin_rgb8 { static_cast<uint8_t>(v >> 16), static_cast<uint8_t>(v >> 8), static_cast<uint8_t>(v), 0 }; };
			out->mapped = rgb(s->displayColors[0]);
			out->modulated = rgb(s->displayColors[1]);
			out->armed = rgb(s->displayColors[2]);
			out->left = rgb(OpsPlugin::kEarLeftRgb);
			out->right = rgb(OpsPlugin::kEarRightRgb);
			return true;
		};
		r.modDisplayAssignClick = [](void* c, uint32_t id) { return static_cast<OpsPlugin*>(c)->displayClick(id); };
		r.modDisplayAssignDrag = [](void* c, uint32_t id, uint32_t phase, double travel) { return static_cast<OpsPlugin*>(c)->displayDrag(id, phase, travel); };
		r.modDisplayDrawsFromBase = [](void* c, uint32_t id) { static_cast<OpsPlugin*>(c)->displayDrawsFromBase(id); };
		r.modDisplayGetControl = [](void* c, const char* key, optin_param_mod_display* out) { return static_cast<const OpsPlugin*>(c)->displayGetControl(key, out); };
		r.modDisplayAssignClickControl = [](void* c, const char* key) {
			auto* s = static_cast<OpsPlugin*>(c);
			const uint64_t target = s->targetOfKeyNow(key);
			return target != OpsPlugin::kNoTarget && s->displayClick(target);
		};
		r.modDisplayAssignDragControl = [](void* c, const char* key, uint32_t phase, double travel) {
			auto* s = static_cast<OpsPlugin*>(c);
			const uint64_t target = s->targetOfKeyNow(key);
			return target != OpsPlugin::kNoTarget && s->displayDrag(target, phase, travel);
		};
		r.takesControlEdits = declaredDevice;
		r.modOutputsChanged = [](void* c) {
			auto* s = static_cast<OpsPlugin*>(c);
			s->outputsChanged.store(true, std::memory_order_release);
			if (s->services.offers(&device::LeafServices::requestCallback)) {
				s->services.requestCallback(s->services.host, s->services.self);
			}
		};
		return r;
	}

	/// OFF THE AUDIO THREAD: find the plugin and make it ready. **A PATCH NEVER CHOOSES WHICH FILE IS LOADED** (that would be code execution from a patch): the path a body
	/// carries is kept for display and diagnosis and is never opened. A body names a plugin by FORMAT AND ID, and the plugin is loaded from a file a SCAN found in the search paths
	/// that offers that id (`hosting::pluginDirectory().filesOffering`: by search path in the order listed, then by path, bytewise; the first that opens). A diagnostic build (or a
	/// test) may instead name the file by `FEATHERS_GUEST_PATH`, which then is the only file looked at.
	void open() {
		if (declaredDevice && !hasBody) {
			return; // a declared device is nobody until a body names its plugin
		}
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
		else if (hasBody && !hosting::formatHostable(body.format)) {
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
			const std::vector<std::string> files = hosting::pluginDirectory().filesOffering(body.format, body.id);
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
		if (declaredDevice) {
			return loadDeclared(data, bytes);
		}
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
			releaseOwed.store(true, std::memory_order_release);
			return true;
		}
		drop();
		open();
		return true;
	}

	bool loadDeclared(const uint8_t* data, size_t bytes) {
		declared::Body d;
		if (!declared::parseBody(data, bytes, &d)) {
			return false;
		}
		held.assign(data, data + bytes);
		shape = declared::shapeOf(d.pluginId);
		savedPlain.clear();
		for (const hosting::Declaration::Control& c : d.said.controls) {
			if ((c.flags & hosting::kPlainControl) != 0u) {
				savedPlain.push_back(c.key);
			}
		}
		adoptDue = true;
		body = Body {};
		body.format = kFormatClap;
		body.id = d.pluginId;
		body.path = d.path;
		body.blob = d.state;
		declaredName = d.name;
		hasBody = true;
		if (hosted != nullptr && hosted->pluginId() == body.id) {
			restoreBlob();
			applyBindings();
			releaseOwed.store(true, std::memory_order_release);
			return true;
		}
		drop();
		open();
		return true;
	}

	/// **WHICH OF THE DEVICE'S CONTROLS THE RUNNING PLUGIN HAS, BY KEY**: its declaration as it is now. A control kept only for the patch has none.
	void mapDeclared(bool valuesMoved = false) {
		for (size_t k = 0; k < liveControl.size(); ++k) {
			liveControl[k].store(kNoField, std::memory_order_relaxed);
			liveParam[k].store(OPTIN_NONE, std::memory_order_relaxed);
			fieldRoad[k].store(Road::None, std::memory_order_relaxed);
		}
		unoffered = 0;
		hosting::Declaration live;
		std::vector<uint32_t> places; // where each of its controls stands in the plugin's own table, which control events count by
		bool read = false;
		if (hosted != nullptr && shape != nullptr) {
			std::string why;
			if (hosted->declaration(&live, &why, &places) && hosting::admissionRefusal(live).empty()) {
				read = true;
				const std::vector<hosting::HostedPlugin::ParamInfo> running = hosted->params();
				std::vector<uint32_t> claimed;
				for (size_t k = 0; k < shape->said.controls.size() && k < liveControl.size(); ++k) {
					const hosting::Declaration::Control& c = shape->said.controls[k];
					if ((c.flags & hosting::kRetainedControl) != 0u) {
						continue;
					}
					if ((c.flags & hosting::kPlainControl) != 0u) {
						mapPlain(k, c, running, valuesMoved);
					}
					for (size_t i = 0; (c.flags & hosting::kPlainControl) == 0u && i < live.controls.size(); ++i) {
						if (live.controls[i].key == c.key) {
							liveParam[k].store(live.controls[i].paramId, std::memory_order_relaxed);
							fieldMin[k].store(shape->params[k].min, std::memory_order_relaxed);
							fieldSpan[k].store(shape->params[k].max - shape->params[k].min, std::memory_order_relaxed);
							fieldStepped[k].store(shape->params[k].stepped, std::memory_order_relaxed);
							liveControl[k].store(static_cast<int32_t>(places[i]), std::memory_order_release);
						}
					}
					if (const uint32_t id = liveParam[k].load(std::memory_order_relaxed); id != OPTIN_NONE) {
						claimed.push_back(id);
					}
				}
				// WHAT THE PLUGIN OFFERS A HOST AND NOTHING HERE STANDS FOR: more than a device holds, or come since it was made.
				for (const hosting::HostedPlugin::ParamInfo& p : running) {
					unoffered += roadOf(p, hosted->nonDestructiveMod()) != Road::None && p.automatable && std::find(claimed.begin(), claimed.end(), p.id) == claimed.end() ? 1u : 0u;
				}
				adoptDue = false;
			}
		}
		declarationRead = read;
		mapDeclaredSources(read ? live : hosting::Declaration {});
		++listGeneration; // what a pick takes may have changed
		sayAll.store(true, std::memory_order_release);
		adoptPlainValues();
	}

	/// AN UNDECLARED PARAMETER'S FIELD, where the running plugin has the parameter and takes something on it.
	void mapPlain(size_t k, const hosting::Declaration::Control& c, const std::vector<hosting::HostedPlugin::ParamInfo>& running, bool valuesMoved) {
		const auto p = std::find_if(running.begin(), running.end(), [&c](const hosting::HostedPlugin::ParamInfo& i) { return i.id == c.paramId; });
		const Road road = p != running.end() && p->automatable ? roadOf(*p, hosted->nonDestructiveMod()) : Road::None;
		if (road == Road::None) {
			return;
		}
		// THE PLUGIN'S VALUE INTO THE ROW where the patch holds none for it, or where the plugin says its values moved (a preset of its own).
		if (valuesMoved || (adoptDue && std::find(savedPlain.begin(), savedPlain.end(), c.key) == savedPlain.end())) {
			adoptPending[k].store(true, std::memory_order_release);
		}
		liveParam[k].store(c.paramId, std::memory_order_relaxed);
		fieldMin[k].store(static_cast<float>(p->min), std::memory_order_relaxed);
		fieldSpan[k].store(static_cast<float>(p->max - p->min), std::memory_order_relaxed);
		fieldStepped[k].store(p->stepped, std::memory_order_relaxed);
		fieldRoad[k].store(road, std::memory_order_relaxed);
		liveControl[k].store(kPlainField, std::memory_order_release);
	}

	/// THE PENDING VALUES READ FROM THE PLUGIN AND WRITTEN TO THE ROW (message thread), once the host takes a write.
	void adoptPlainValues() {
		for (size_t k = 0; hosted != nullptr && services.offers(&device::LeafServices::setOwnField) && k < adoptPending.size(); ++k) {
			if (!adoptPending[k].load(std::memory_order_acquire)) {
				continue;
			}
			double value = 0.0;
			const uint32_t id = liveParam[k].load(std::memory_order_relaxed);
			if (id != OPTIN_NONE && hosted->paramValue(id, &value) && std::isfinite(value)) {
				adoptValue[k].store(static_cast<float>(value), std::memory_order_release);
				services.setOwnField(services.host, services.self, k, static_cast<float>(value));
			}
			adoptPending[k].store(false, std::memory_order_release);
		}
	}

	/// **WHICH OF THE PLUGIN'S SOURCE VALUES EACH DECLARED SOURCE IS**: the plugin hands them in the order its live declaration lists the sources, two
	/// for a stereo one. A source the running plugin lacks rests.
	void mapDeclaredSources(const hosting::Declaration& live) {
		for (size_t k = 0; k < exportOffset.size(); ++k) {
			int offset = -1;
			bool bipolar = false;
			bool stereo = false;
			int next = 0;
			for (size_t j = 0; shape != nullptr && k < shape->said.sources.size() && j < live.sources.size(); ++j) {
				if (live.sources[j].key == shape->said.sources[k].key) {
					offset = next; // a stereo source's two values are left then right
					bipolar = (live.sources[j].flags & OPTIN_SOURCE_BIPOLAR) != 0u;
					stereo = (live.sources[j].flags & OPTIN_SOURCE_STEREO) != 0u;
				}
				next += (live.sources[j].flags & OPTIN_SOURCE_STEREO) != 0u ? 2 : 1;
			}
			exportOffset[k].store(offset, std::memory_order_relaxed);
			exportBipolar[k].store(bipolar, std::memory_order_relaxed);
			exportStereo[k].store(offset >= 0 && stereo, std::memory_order_relaxed);
			if (offset < 0) {
				exported[k].store(0.0f, std::memory_order_relaxed);
				exportedR[k].store(0.0f, std::memory_order_relaxed);
			}
		}
		ensureBeat();
	}

	/// THE DECLARED CONTROLS, TO THE PLUGIN (whoever holds the guest): each base that changed and is not the plugin's own doing, and each offset that
	/// changed, 0 taking it off. One the plugin could not be given yet is tried again.
	void sendDeclared() {
		if (sayAll.exchange(false, std::memory_order_acq_rel)) {
			toldValue.fill(kNaN);
			saidValue.fill(kNaN);
			toldMod.fill(0.0f);
			toldModR.fill(0.0f);
			ownValue.fill(kNaN);
		}
		if (dropHands.exchange(false, std::memory_order_acq_rel)) {
			handOn.fill(false);
			endOwed.fill(false);
			endsOwed = 0;
		}
		for (size_t k = 0; endsOwed > 0 && k < endOwed.size(); ++k) {
			if (endOwed[k] && pushHand(hosting::HostedPlugin::GuestEvent::Kind::GestureEnd, k, handValue[k])) {
				endOwed[k] = false;
				--endsOwed;
				if (services.offers(&device::LeafServices::requestCallback)) {
					services.requestCallback(services.host, services.self);
				}
			}
		}
		const bool rescanning = hosted->paramsRescanPending(nullptr);
		for (size_t k = 0; k < baseCount && k < liveControl.size(); ++k) {
			const int32_t at = liveControl[k].load(std::memory_order_acquire);
			const float b = base[k];
			if (at == kNoField || !std::isfinite(b)) {
				continue;
			}
			const bool plain = at == kPlainField;
			if (plain && (rescanning || adoptPending[k].load(std::memory_order_acquire))) {
				continue;
			}
			const uint32_t id = liveParam[k].load(std::memory_order_relaxed);
			if (const float held = adoptValue[k].exchange(kNaN, std::memory_order_acq_rel); std::isfinite(held)) {
				// THE PLUGIN'S OWN VALUE, on its way into the row.
				toldValue[k] = held;
				saidValue[k] = kNaN;
				ownValue[k] = held;
				ownFrom[k] = b;
				ownHeld[k] = 0;
				shownHeld[k].store(held, std::memory_order_relaxed);
			}
			const Road road = plain ? fieldRoad[k].load(std::memory_order_relaxed) : Road::None;
			const bool byValue = road == Road::Value;
			const float r = k < resolvedCount && std::isfinite(resolved[k]) ? resolved[k] : b;
			const float m = r - b;
			// THE RIGHT EAR is the left's unless a stereo modulation reaches this control.
			const bool ears = !plain && rightLive.test(k) && k < resolvedCount && std::isfinite(resolvedR[k]);
			const float mr = ears ? resolvedR[k] - b : m;
			shownOffset[k].store(m, std::memory_order_relaxed);
			shownOffsetR[k].store(mr, std::memory_order_relaxed);
			shownStereo[k].store(ears, std::memory_order_relaxed);
			// UNDER A HAND on the parameter in the plugin a value goes only to a plugin that draws from our base (the value road's rule, `sendValues`).
			const bool over = handOn[k] && byValue && readsField[k].load(std::memory_order_relaxed);
			bool behind = false;
			if (!std::isnan(ownValue[k])) {
				// THE ROW SHOWS IT, or somebody else has moved the base since, or it is never coming.
				behind = b != ownValue[k] && b == ownFrom[k] && ++ownHeld[k] < kAwaitPieces;
				if (!behind) {
					ownValue[k] = kNaN;
				}
			}
			shownBase[k].store(behind ? ownValue[k] : b, std::memory_order_relaxed);
			// THE OFFSET IS SAID WHATEVER THE BASE WAITS FOR: it is added to whatever the plugin holds.
			if (!plain && (m != toldMod[k] || mr != toldModR[k]) && hosted->queueControlMod(static_cast<uint32_t>(at), m, mr)) {
				toldMod[k] = m;
				toldModR[k] = mr;
			}
			else if (road == Road::Offset && m != toldMod[k]) {
				hosted->queueParamMod(id, m);
				toldMod[k] = m;
			}
			if ((behind || handOn[k]) && !over) {
				continue;
			}
			float to = behind ? ownValue[k] : b;
			if (byValue) {
				// THE SUM AS THE VALUE, on the parameter's steps and held to its range.
				const float lo = fieldMin[k].load(std::memory_order_relaxed);
				to = std::clamp(to + m, lo, lo + fieldSpan[k].load(std::memory_order_relaxed));
				to = fieldStepped[k].load(std::memory_order_relaxed) ? std::round(to) : to;
			}
			if (to == toldValue[k]) {
				continue;
			}
			if (plain) {
				hosted->queueParamValue(id, to);
			}
			else if (!hosted->queueControlValue(static_cast<uint32_t>(at), to)) {
				continue;
			}
			toldValue[k] = to;
			saidValue[k] = to;
			shownHeld[k].store(to, std::memory_order_relaxed);
		}
	}

	/// The field whose control is parameter `id` in the running declaration, or `SIZE_MAX`.
	[[nodiscard]] size_t fieldOfParam(uint32_t id) const {
		for (size_t k = 0; k < liveParam.size(); ++k) {
			if (liveControl[k].load(std::memory_order_acquire) != kNoField && liveParam[k].load(std::memory_order_relaxed) == id) {
				return k;
			}
		}
		return SIZE_MAX;
	}

	/// The declared control `key` names in the running declaration, or `SIZE_MAX`.
	[[nodiscard]] size_t fieldOfKey(const char* key) const {
		for (size_t k = 0; shape != nullptr && k < shape->params.size() && k < liveControl.size(); ++k) {
			if (liveControl[k].load(std::memory_order_acquire) >= 0 && std::strcmp(shape->params[k].key, key) == 0) {
				return k;
			}
		}
		return SIZE_MAX;
	}
	/// The field an editor's pick or drag points at, where the running plugin still has it.
	[[nodiscard]] size_t fieldOfTarget(uint64_t target) const {
		if ((target & kByField) == 0u) {
			return fieldOfParam(static_cast<uint32_t>(target));
		}
		const auto k = static_cast<size_t>(target & ~kByField);
		return k < liveControl.size() && liveControl[k].load(std::memory_order_acquire) >= 0 ? k : SIZE_MAX;
	}

	/// What the ring carries for a declared device: `id` is the control.
	bool pushHand(hosting::HostedPlugin::GuestEvent::Kind kind, size_t k, float value) {
		hosting::HostedPlugin::GuestEvent h;
		h.kind = kind;
		h.id = static_cast<uint32_t>(k);
		h.value = static_cast<double>(value);
		return ring.push(h);
	}

	/// WHAT THE PLUGIN DID TO A DECLARED CONTROL (audio thread), told by key or, for one that is a parameter, as the parameter: a hand on it or off it, a
	/// value of its own for the row to show, or our own value or sum coming back as a parameter's, which is neither. True when the message thread has
	/// something to hear.
	[[nodiscard]] bool takeDeclaredEvent(const hosting::HostedPlugin::GuestEvent& e) {
		using Kind = hosting::HostedPlugin::GuestEvent::Kind;
		const bool named = e.kind == Kind::ControlValue || e.kind == Kind::ControlBegin || e.kind == Kind::ControlEnd;
		const size_t k = named ? fieldOfKey(e.key.data()) : fieldOfParam(e.id);
		if (k == SIZE_MAX || k >= baseCount) {
			return false;
		}
		if (e.kind == Kind::GestureBegin || e.kind == Kind::ControlBegin) {
			if (handOn[k]) {
				return false;
			}
			handOn[k] = true;
			handValue[k] = kNaN;
			return pushHand(Kind::GestureBegin, k, std::isfinite(ownValue[k]) ? ownValue[k] : base[k]);
		}
		if (e.kind == Kind::GestureEnd || e.kind == Kind::ControlEnd) {
			if (!handOn[k]) {
				return false;
			}
			handOn[k] = false;
			if (pushHand(Kind::GestureEnd, k, handValue[k])) {
				return true;
			}
			endsOwed += endOwed[k] ? 0u : 1u;
			endOwed[k] = true;
			return false;
		}
		auto v = static_cast<float>(e.value);
		const float span = fieldSpan[k].load(std::memory_order_relaxed);
		if (named) {
			// A CONTROL'S OWN VALUE, held to its range and steps as the row will hold it.
			const float lo = fieldMin[k].load(std::memory_order_relaxed);
			v = std::clamp(v, lo, lo + span);
			v = fieldStepped[k].load(std::memory_order_relaxed) ? std::round(v) : v;
		}
		const float near = fieldStepped[k].load(std::memory_order_relaxed) ? 0.5f : 0.005f * span;
		// OUR OWN COMING BACK: the value we said (until the plugin moves by itself: its next small step is no echo), or the value it holds with its offset.
		// Under a hand nothing was said, unless we send over it: then only the very value we sent.
		const auto sum = [&](float offset) { return offset != 0.0f && std::abs(v - (toldValue[k] + offset)) <= near; };
		// A CONTROL EVENT IS NEVER OURS COMING BACK: a plugin puts out only what was set in it (`control_events.h`).
		if (!named && !handOn[k] && ((std::isfinite(saidValue[k]) && std::abs(v - saidValue[k]) <= near) || sum(toldMod[k]) || sum(toldModR[k]))) {
			return false;
		}
		if (!named && handOn[k] && fieldRoad[k].load(std::memory_order_relaxed) == Road::Value && readsField[k].load(std::memory_order_relaxed)
		    && std::isfinite(saidValue[k]) && std::abs(v - saidValue[k]) <= 1e-6f * span) {
			return false;
		}
		ownValue[k] = v;
		ownFrom[k] = base[k];
		ownHeld[k] = 0;
		saidValue[k] = kNaN;
		toldValue[k] = v;
		shownBase[k].store(v, std::memory_order_relaxed); // the base an editor draws from, at once
		shownHeld[k].store(v, std::memory_order_relaxed);
		const bool said = pushHand(Kind::Value, k, v);
		if (handOn[k]) {
			handValue[k] = said ? kNaN : v;
		}
		return said;
	}

	/// WHAT THE PLUGIN'S HANDS DID, FROM THE RING (message thread): each value into the row, each hand bracketed for the host's parameters and, once it
	/// lets go, kept for a card to record as one undo step.
	void takeHands() {
		using Kind = hosting::HostedPlugin::GuestEvent::Kind;
		hosting::HostedPlugin::GuestEvent e;
		while (ring.pop(&e)) {
			const size_t k = e.id;
			if (shape == nullptr || k >= shape->params.size()) {
				continue;
			}
			const auto v = static_cast<float>(e.value);
			if (e.kind == Kind::GestureBegin) {
				openHand(k, v);
			}
			else if (e.kind == Kind::GestureEnd) {
				closeHand(k, v);
			}
			else {
				writeHand(k, v);
			}
			gestures = gestures || e.kind != Kind::Value;
			if (e.kind == Kind::GestureBegin || (e.kind == Kind::Value && !gestures)) {
				touchField(k);
			}
		}
	}
	[[nodiscard]] std::vector<OpenHand>::iterator handOpenOn(size_t k) {
		return std::find_if(openHands.begin(), openHands.end(), [k](const OpenHand& h) { return h.field == k; });
	}
	void writeHand(size_t k, float v) {
		if (!std::isfinite(v)) {
			return; // a hand that set nothing
		}
		if (const auto open = handOpenOn(k); open != openHands.end()) {
			open->latest = v;
		}
		if (services.offers(&device::LeafServices::setOwnField)) {
			services.setOwnField(services.host, services.self, k, v);
		}
	}
	void openHand(size_t k, float before) {
		if (handOpenOn(k) != openHands.end()) {
			return;
		}
		openHands.push_back(OpenHand { k, before, before });
		if (services.offers(&device::LeafServices::ownControlGesture)) {
			services.ownControlGesture(services.host, services.self, k, true);
		}
	}
	void closeHand(size_t k, float last) {
		writeHand(k, last);
		if (const auto open = handOpenOn(k); open != openHands.end()) {
			const OpenHand done = *open;
			openHands.erase(open);
			finishHand(done);
		}
	}
	void finishHand(const OpenHand& h) {
		if (services.offers(&device::LeafServices::ownControlGesture)) {
			services.ownControlGesture(services.host, services.self, h.field, false);
		}
		if (h.latest != h.before) {
			if (handSteps.size() >= kMaxHandSteps) {
				handSteps.erase(handSteps.begin());
			}
			handSteps.push_back(HandStep { h.field, h.before, h.latest });
		}
	}
	/// **EVERY HAND IS LET GO**: where it was is going (the editor, the plugin, the device's place in the chain). What the ring still holds of them is
	/// dropped with them.
	void endHands() {
		if (!declaredDevice) {
			return;
		}
		dropHands.store(true, std::memory_order_release);
		hosting::HostedPlugin::GuestEvent e;
		while (ring.pop(&e)) {
		}
		for (const OpenHand& h : std::exchange(openHands, {})) {
			finishHand(h);
		}
	}

	/// THE LAST TOUCHED control of a declared device, which its card pins.
	void touchField(size_t k) {
		if (declaredDevice && shape != nullptr && k < shape->params.size()) {
			lastTouched = static_cast<int64_t>(k);
			++touches;
		}
	}

	/// THE MESSAGE THREAD'S BEAT of a declared device: what the plugin moved goes into the row.
	void serviceDeclared() {
		if (outputsChanged.exchange(false, std::memory_order_acq_rel)) {
			mapDeclared(); // the plugin's outputs changed: each source finds its value again
		}
		refreshRouted(); // which sources a route reads: those keep the plugin running
		takeHands();
		takeClicks();
		if (bool valuesMoved = false; hosted != nullptr && hosted->paramsRescanPending(&valuesMoved)) {
			mapDeclared(valuesMoved);
			hosted->paramsRescanHandled();
		}
		adoptPlainValues();
		captionOutputs();
		publishDisplay();
	}

	/// THE EDITOR'S ASSIGN CLICKS (param-mod-display): each a pick of that parameter.
	void takeClicks() {
		std::array<uint64_t, 16> taken {};
		size_t n = 0;
		{
			const std::lock_guard<std::mutex> lock(displayMutex);
			n = clickCount;
			taken = clicks;
			clickCount = 0;
		}
		for (size_t i = 0; i < n; ++i) {
			pickFromEditor(taken[i]);
		}
	}

	/// WRITE THE BODY (message thread): the running plugin's own state when it is running, the held bytes verbatim when it is not.
	bool save(const device::ByteSink& sink) {
		if (declaredDevice && hosted != nullptr && !stateRefused && shape != nullptr) {
			// THE DECLARATION AS THE DEVICE IS MADE NOW (the live one, with what only the patch knows kept beside it).
			declared::Body d;
			d.pluginId = hosted->pluginId();
			d.name = hosted->displayName().empty() ? declaredName : hosted->displayName();
			d.path = hosted->path();
			d.said = shape->said;
			std::vector<uint8_t> bytes;
			if (!hosted->saveState(d.state)) {
				if (hasBody) {
					return false; // the stored copy wins (see the plain road below)
				}
				d.state.clear(); // identity without state
				savemarks::markIdentityOnly(this);
			}
			if (!declared::encodeBody(d, &bytes)) {
				return false;
			}
			sink(bytes.data(), bytes.size());
			return true;
		}
		if (!declaredDevice && hosted != nullptr && !stateRefused) {
			Body b;
			b.format = hosted->format();
			b.id = hosted->pluginId();
			b.path = hosted->path();
			b.bindings.assign(table.begin(), table.begin() + static_cast<std::ptrdiff_t>(std::min(boundCount, table.size())));
			b.exports = exportTable;
			b.exportsSet = exportsSet;
			std::vector<uint8_t> bytes;
			if (!hosted->saveState(b.blob)) {
				// **THE PLUGIN COULD NOT SAVE ITS STATE.** One that was loaded from a body has a stored copy, which the host writes in its place (false: the stored bytes must not be overwritten by a
				// worse body). One made this session has none, and writing nothing would bring it back as no plugin at all: it is written as ITS IDENTITY WITHOUT STATE (format, id, path, bindings),
				// so it reloads as the same plugin at its defaults.
				if (hasBody) {
					return false;
				}
				b.blob.clear();
				savemarks::markIdentityOnly(this); // said to the save that asked: it wrote less than it should
			}
			if (!encodeBody(b, &bytes)) {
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

int controlOf(const void* storage, uint32_t id) {
	const OpsPlugin& s = asPlugin(storage);
	const int k = s.slotOfId(id);
	return k >= 0 && s.resting[static_cast<size_t>(k)] ? -1 : k;
}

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
std::vector<AssignDrag> takeAssignDrags(void* storage, const void* owner) { return asPlugin(storage).takeDrags(owner); }
void noteTouchedField(void* storage, size_t field) { asPlugin(storage).touchField(field); }
uint32_t useOfField(const void* storage, size_t field) { return asPlugin(storage).declaredDevice ? asPlugin(storage).useOfField(field) : 0u; }

std::shared_ptr<void> holdAssign(void* storage) {
	OpsPlugin& s = asPlugin(storage);
	++s.assignHolds;
	s.glowEscaped = false;
	s.publishDisplay(); // what a pick would take, as it stands now
	s.syncAssigning();
	return std::shared_ptr<void>(static_cast<void*>(nullptr), [device = std::weak_ptr<OpsPlugin*>(s.alive)](void*) {
		if (const std::shared_ptr<OpsPlugin*> stands = device.lock()) {
			--(*stands)->assignHolds;
			(*stands)->syncAssigning();
		}
	});
}

void pressEscapeForTest(void* storage) { asPlugin(storage).escapePressed(); }



uint32_t useOfControl(const void* storage, size_t bankControl) { return bankControl < kBankSize ? asPlugin(storage).useOf(bankControl) : 0u; }

void publishModDisplay(void* storage) { asPlugin(storage).publishDisplay(); }

void watchEditorForTest(void* storage, EditorWatch watch) {
	OpsPlugin& s = asPlugin(storage);
	const std::lock_guard<std::mutex> lock(s.displayMutex);
	s.watch = std::move(watch);
}

bool exportOf(const void* storage, size_t k, ExportBinding* out) {
	const OpsPlugin& s = asPlugin(storage);
	if (k >= s.exportTable.size()) {
		return false;
	}
	*out = s.exportTable[k];
	return true;
}

uint32_t exportsOnMask(const void* storage) { return static_cast<uint32_t>(asPlugin(storage).exportsOn()); }

bool bindExport(void* storage, size_t k, uint32_t outputId) {
	OpsPlugin& s = asPlugin(storage);
	if (k >= kExportCount || k > s.exportTable.size()) {
		return false;
	}
	for (const auto& d : s.declaredOutputs()) {
		if (d.id == outputId) {
			const ExportBinding b { d.id, d.name, d.bipolar, d.stereo };
			if (k == s.exportTable.size()) {
				s.exportTable.push_back(b);
			}
			else {
				s.exportTable[k] = b;
			}
			s.exportsSet = true;
			s.matchExports();
			s.mirrorBank();
			s.captionOutputs();
			if (s.services.offers(&device::LeafServices::markDirty)) {
				s.services.markDirty(s.services.host, s.services.self);
			}
			return true;
		}
	}
	return false;
}

float exportValueForTest(const void* storage, size_t k) { return k < kExportCount ? asPlugin(storage).exported[k].load(std::memory_order_relaxed) : 0.0f; }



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
	        s.rightLive = {}; // mono until `setFieldsR` says otherwise
	        s.resolvedCount = std::min(n, s.resolved.size());
	        for (size_t i = 0; i < s.resolvedCount; ++i) {
		        s.resolved[i] = fields[i];
	        }
        },
    .setNoteContext = [](void* storage, const device::NoteContext& note) { asPlugin(storage).tickPhase = note.tickPhase; },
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
			        s.hosted->releaseNotes(); // the voices it held were reset: the keys it was told were down are forgotten with them
			        s.gate.reset();
		        }
		        if (s.releaseOwed.exchange(false, std::memory_order_acq_rel)) {
			        s.hosted->releaseNotes(); // a patch was loaded into it: what it was told was down is let go
		        }
		        s.processBlock(left, right, frames);
		        s.guestBusy.store(false, std::memory_order_release);
	        }
        },
    .processMono = nullptr,
    .latencySamples = [](const void* storage, const float*, size_t, double) -> uint32_t { return asPlugin(storage).latency.load(std::memory_order_acquire); },
    .holdsTail = [](const void* storage) { return asPlugin(storage).holdsTail(); },
    // TAKEN, NOT COPIED WHOLE: a host built against an older header offers a shorter table, and what it did not write is absent (`LeafServices::offers`).
    // THE SERVICES ARE WITHDRAWN (an empty table) WHEN THE DEVICE LEAVES THE CHAIN OR IS REPLACED, on the message thread and before the instance is freed (which waits for the audio thread and a later beat): the editor and the
    // frame, the descriptor and the timers registered for them, go NOW, so a user is never left with a window for a device that is gone. The plugin itself is deactivated and destroyed later, with the instance.
    .setHost =
        [](void* storage, const device::LeafServices& services) {
	        OpsPlugin& s = asPlugin(storage);
	        const device::LeafServices next = device::LeafServices::taken(services);
	        if (next.host == nullptr && s.services.host != nullptr) {
		        s.closeEditor(); // asks the host to unregister the frame's descriptor: the services it still holds
		        s.stopWakeTimer();
		        s.stopBeat();
	        }
	        s.services = next;
	        s.ensureBeat();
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
	        if (timerId != 0 && timerId == s.wakeTimer) {
		        s.service(); // the unanswered request's own beat
	        }
	        else if (timerId != 0 && timerId == s.beatTimer) {
		        s.refreshRouted(); // our own: which exports a route reads
		        if (!s.declaredDevice) {
			        s.mirrorBank();
		        }
	        }
	        else if (timerId != 0 && timerId == s.displayTimer) {
		        s.publishDisplay(); // our own: what the editor reads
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

// THE NOTE ROAD: a LISTENER (every event leaves as it arrived), and a note device only while a plugin that takes notes is active (`active`), so a Plugin device holding an effect
// is no note device at all and the lanes treat it as before. One storage with the audio and the modulation tables.
const device::NoteOps kNoteOps {
    .stateBytes = sizeof(OpsPlugin),
    .stateAlign = alignof(OpsPlugin),
    .construct = [](void* storage) { kAudioOps.construct(storage); },
    .destruct = [](void* storage) { kAudioOps.destruct(storage); },
    .prepare = [](void*, double) {},
    // THE ROW'S ENABLE, read before the notes of each block: a device switched off hears nothing, and what it had waiting is forgotten (the plugin is reset when it returns).
    .setFields =
        [](void* storage, const float* fields, size_t n) {
	        OpsPlugin& s = asPlugin(storage);
	        const bool on = kEnableControl >= n || fields[kEnableControl] >= 0.5f;
	        if (s.onNow && !on) {
		        s.noteQCount = 0;
	        }
	        s.onNow = on;
        },
    .processNotes =
        [](void* storage, const device::NoteEvent* in, size_t inCount, device::NoteEvent* out, size_t outCapacity, size_t* outCount) {
	        const size_t n = std::min(inCount, outCapacity);
	        std::copy(in, in + n, out);
	        *outCount = n;
	        asPlugin(storage).takeNotes(in, n);
        },
    .listensOnly = true,
    .active = [](const void* storage) { return asPlugin(storage).notesWanted.load(std::memory_order_relaxed); },
};

const device::ModOps kModOps {
    .stateBytes = sizeof(OpsPlugin),
    .stateAlign = alignof(OpsPlugin),
    .construct = [](void* storage) { kAudioOps.construct(storage); },
    .destruct = [](void* storage) { kAudioOps.destruct(storage); },
    // THE AUDIO ROAD PREPARES THE PLUGIN; the mod road has nothing of its own to ready.
    .prepare = [](void*, double) {},
    .reset = [](void*) {},
    // THE ROW IS THE AUDIO ROAD'S (`setFields` there keeps the resolved bank); the exports read nothing from it.
    .setFields = [](void*, const float*, size_t) {},
    .blockSamples = 64,
    // NOTHING TO ADVANCE: the values are the plugin's, taken after its process call.
    .tick = [](void*, const device::ModTickContext&) {},
    .outputAt = [](const void* storage, size_t output) {
	    return output < OpsPlugin::kOutputSlots ? asPlugin(storage).exported[output].load(std::memory_order_relaxed) : 0.0f;
    },
    .playhead = nullptr,
    // Asked of an output that is a pair this block: a stereo output of the plugin's, or a declared stereo source.
    .outputPairAt = [](const void* storage, size_t output) {
	    if (output >= OpsPlugin::kOutputSlots) {
		    return device::EarPair {};
	    }
	    const OpsPlugin& s = asPlugin(storage);
	    return device::EarPair { s.exported[output].load(std::memory_order_relaxed), s.exportedR[output].load(std::memory_order_relaxed) };
    },
};

const device::BodyOps kBodyOps {
    .saveState = [](const void* storage, const device::ByteSink& sink) { return const_cast<OpsPlugin*>(&asPlugin(storage))->save(sink); },
    .loadState = [](void* storage, const uint8_t* data, size_t bytes) { return asPlugin(storage).load(data, bytes); },
    .maxBodyBytes = kMaxBodyBytes,
};

namespace declared {

namespace {
/// The plugin device's storage, made as a declared device: its fields are the declared controls, so none of the bank's rules are its.
void makeDeclared(void* storage) {
	kAudioOps.construct(storage);
	asPlugin(storage).declaredDevice = true;
}
} // namespace

const device::AudioOps& declaredAudioOps() {
	static const device::AudioOps ops = [] {
		device::AudioOps o = kAudioOps;
		o.construct = &makeDeclared;
		o.routeRefusal = nullptr;
		o.slotRefusal = nullptr;
		// A DECLARED CONTROL MAY BE STEREO; no control of the bank is.
		o.setFieldsR = [](void* storage, const float* fieldsR, size_t n, const device::ControlMask& live) {
			OpsPlugin& s = asPlugin(storage);
			std::copy_n(fieldsR, std::min(n, s.resolvedR.size()), s.resolvedR.begin());
			s.rightLive = live;
		};
		return o;
	}();
	return ops;
}

const device::ModOps& declaredModOps() {
	static const device::ModOps ops = [] {
		device::ModOps o = kModOps;
		o.construct = &makeDeclared;
		return o;
	}();
	return ops;
}

const device::BodyOps& declaredBodyOps() { return kBodyOps; }

bool liveDeclarationOf(const std::string& pluginId, hosting::Declaration* out) {
	if (!hosting::hostingEnabled()) {
		return false;
	}
	const char* env = envOverrideAllowed() ? std::getenv(kPathVariable) : nullptr;
	const std::vector<std::string> files = env != nullptr && *env != '\0' ? std::vector<std::string> { env } : hosting::pluginDirectory().filesOffering(pluginId);
	for (const std::string& file : files) {
		if (declarationIn(file, pluginId, out)) {
			return true;
		}
	}
	return false;
}

namespace {

/// A name as a declaration may carry it: cut to what it holds, never inside a character.
std::string declarable(const std::string& name, uint32_t id) {
	std::string out = name.substr(0, name.find('\0'));
	if (out.size() >= OPTIN_NAME_SIZE) {
		size_t cut = OPTIN_NAME_SIZE - 1;
		while (cut > 0 && (static_cast<unsigned char>(out[cut]) & 0xC0u) == 0x80u) {
			--cut;
		}
		out.resize(cut);
	}
	return out.empty() ? "Parameter " + std::to_string(id) : out;
}

/// EVERY PARAMETER THE PLUGIN OFFERS A HOST AND DECLARES NO CONTROL FOR, after the declared ones, in its own order, as many as a device holds: a declared
/// device offers all that the same plugin offers undeclared.
void offerPlain(hosting::Declaration& d, const std::vector<hosting::HostedPlugin::ParamInfo>& params) {
	std::set<uint32_t> claimed;
	for (const hosting::Declaration::Control& c : d.controls) {
		claimed.insert(c.paramId);
	}
	for (const hosting::HostedPlugin::ParamInfo& p : params) {
		if (d.controls.empty() || d.controls.size() >= hosting::kMaxDeclaredControls) {
			return;
		}
		if (!p.automatable || p.hidden || p.readOnly || p.id == OPTIN_NONE || !(std::isfinite(p.min) && std::isfinite(p.max) && p.min < p.max)
		    || !claimed.insert(p.id).second) {
			continue;
		}
		hosting::Declaration::Control c;
		c.key = hosting::plainKey(p.id);
		c.name = declarable(p.name, p.id);
		c.kind = OPTIN_CONTROL_NUMBER;
		c.flags = OPTIN_CONTROL_MODULATABLE | (p.stepped ? OPTIN_CONTROL_STEPPED : 0u) | hosting::kPlainControl;
		c.min = p.min;
		c.max = p.max;
		c.def = std::isfinite(p.def) ? std::clamp(p.def, p.min, p.max) : p.min;
		c.paramId = p.id;
		d.controls.push_back(std::move(c));
	}
}

} // namespace

bool declarationIn(const std::string& path, const std::string& pluginId, hosting::Declaration* out) {
	hosting::OpenResult r = hosting::openHostedPlugin(path, pluginId, hosting::HostRoads {});
	std::string why;
	if (r.plugin == nullptr || !r.plugin->declaration(out, &why)) {
		return false;
	}
	offerPlain(*out, r.plugin->params());
	return true;
}

} // namespace declared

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

void closeEditor(void* storage) { asPlugin(storage).closeByHand(); }

std::vector<HandStep> takeHandSteps(void* storage) { return std::exchange(asPlugin(storage).handSteps, {}); }

void setEditorGlowColor(void* storage, uint32_t rgb) {
	asPlugin(storage).glowRgb = rgb & 0xFFFFFFu;
	asPlugin(storage).syncGlow();
	asPlugin(storage).publishDisplay();
}

const hosting::PluginFrame* frameForTest(const void* storage) { return asPlugin(storage).frame.get(); }

} // namespace feathers::fx::plugin

namespace feathers::fx::plugin {

FaceInfo faceInfo(const void* storage) {
	const OpsPlugin& s = asPlugin(storage);
	FaceInfo f;
	f.missing = s.missing;
	f.deaf = s.declaredDevice && (s.hosted == nullptr || !s.declarationRead);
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
	else if (f.deaf) {
		f.status = kUnreadDeclarationMessage;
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
	else if (s.declaredDevice && s.unoffered > 0) {
		f.status = std::to_string(s.unoffered) + " more of the plugin's parameters have no control here";
	}
	if (s.hosted != nullptr && s.isInstrument) {
		f.instrument = true;
		f.heldNotes = s.hosted->heldNotesShown();
		// THE INSTRUMENT LINE LEADS, and whatever else the face says follows it (a full bank and a plugin that is not read keep the line to themselves).
		if (!s.full && !f.deaf) {
			f.status = f.status.empty() ? instrumentStatus(f.heldNotes) : instrumentStatus(f.heldNotes) + "; " + f.status;
		}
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
