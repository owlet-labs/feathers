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

#include "fx/fmrack/fm_rack_types.h"

#include "dsp/basic_shapes.h"
#include "fx/fmrack/native_oscillator.h"
#include "fx/fmsource/fm_source_slot.h"
#include "fx/wavetable/wavetable_user.h"

#include "backplane/axes.h"
#include "backplane/graph.h"
#include "rack/inner_chain.h"
#include "rack/inner_chain_bundle.h"
#include "rack/rack_axes.h"
#include "rack/rack_bridge.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <memory>
#include <new>
#include <vector>

namespace feathers::fx::fmrack {

namespace {

[[nodiscard]] float fieldOr(const Row& row, size_t fieldsPresent, Param p) {
	const size_t i = static_cast<size_t>(p);
	const float v = i < fieldsPresent ? row[i] : static_cast<float>(kParamDescs[i].def);
	return std::isfinite(v) ? v : static_cast<float>(kParamDescs[i].def);
}

[[nodiscard]] float rangedOr(const Row& row, size_t fieldsPresent, Param p) {
	const auto& d = kParamDescs[static_cast<size_t>(p)];
	return std::clamp(fieldOr(row, fieldsPresent, p), static_cast<float>(d.min), static_cast<float>(d.max));
}

} // namespace

Settings stateOf(const Row& row, size_t fieldsPresent) {
	Settings s;
	s.enabled = fieldOr(row, fieldsPresent, Param::Enabled) >= 0.5f;
	s.master = rangedOr(row, fieldsPresent, Param::Master);
	s.width = rangedOr(row, fieldsPresent, Param::Width);
	s.snap = fieldOr(row, fieldsPresent, Param::Snap) >= 0.5f;
	return s;
}

Row rowOf(const Settings& s) {
	Row row {};
	row[static_cast<size_t>(Param::Enabled)] = s.enabled ? 1.0f : 0.0f;
	row[static_cast<size_t>(Param::Master)] = s.master;
	row[static_cast<size_t>(Param::Width)] = s.width;
	row[static_cast<size_t>(Param::Snap)] = s.snap ? 1.0f : 0.0f;
	return row;
}

namespace {

/// **WHICH LANE IS WHICH IN THE SAVED BODY** — stable ids, never positions (`rack::BundleLane`).
constexpr uint16_t kLaneIds[kLaneCount] = { 0, 1, 2, 3 };
constexpr const char* kLaneNames[kLaneCount] = { "a", "b", "c", "d" };

class FmRack {
public:
	FmRack() : ids_(std::make_unique<backplane::InstanceCounter>()) {
		for (auto& w : sendClass_) {
			w.store(static_cast<uint8_t>(static_cast<unsigned>(SendPath::Refused) | (static_cast<unsigned>(SendRefusal::NoGenerator) << 4)), std::memory_order_relaxed);
		}
		// **ONE COUNTER FOR THE FOUR** (gap G3): the route verbs carry a device id and no lane, so an id must name one device across the lanes.
		for (size_t i = 0; i < kLaneCount; ++i) {
			lane_[i] = std::make_unique<rack::InnerChain>(rack::kRackAxes, ids_.get());
			lane_[i]->engine().setCostLane(kLaneNames[i]);
		}
	}

	[[nodiscard]] rack::InnerChain* lane(size_t i) noexcept { return i < kLaneCount ? lane_[i].get() : nullptr; }
	[[nodiscard]] const rack::InnerChain* lane(size_t i) const noexcept { return i < kLaneCount ? lane_[i].get() : nullptr; }

	template <class Fn>
	void forEachLane(Fn&& fn) {
		for (auto& c : lane_) {
			if (c != nullptr) {
				fn(*c);
			}
		}
	}

	[[nodiscard]] std::array<rack::BundleLane, kLaneCount> bundle() {
		std::array<rack::BundleLane, kLaneCount> out;
		for (size_t i = 0; i < kLaneCount; ++i) {
			static constexpr const char* kLabels[kLaneCount] = { "Lane A", "Lane B", "Lane C", "Lane D" };
			out[i] = rack::BundleLane { kLaneIds[i], lane_[i].get(), kLabels[i] };
		}
		return out;
	}

	[[nodiscard]] rack::InnerChain* laneHolding(DeviceInstanceId id) {
		for (auto& c : lane_) {
			if (c != nullptr && c->bridge() != nullptr && c->bridge()->descriptorOf(id) != nullptr) {
				return c.get();
			}
		}
		return nullptr;
	}

	/// THE FM VOICES, one per outer voice (the message thread sizes them when the host tells the holder its voice count).
	void setVoices(size_t voices) {
		joint_.resize(voices);
		startPending_.assign(voices, 1);
		gateHeld_.assign(voices, 0);
		forEachLane([&](rack::InnerChain& c) { c.setVoices(voices); });
	}
	void noteOn(size_t voice) {
		if (voice < startPending_.size()) {
			startPending_[voice] = 1;
		}
		// THE NOTE'S COST, from the counts as the last drain found them: what the note will run, before it has rendered a sample (the synth admits the next note against it).
		recordVoiceCost(voice);
	}

	/// SET ONCE THE LANES EXIST: their note latch waits for their tick (see `RackEngine::holdRetriggerForTick`).
	void prepareLanes() {
		forEachLane([](rack::InnerChain& c) { c.engine().holdRetriggerForTick(); });
	}

	/// **THE NOTES, HEARD BY EVERY LANE**: a lane's modulators keep a shape for each note and restart on a new one, as the strip's do. They only listen: the events go on unchanged.
	void hearNotes(const device::NoteEvent* in, size_t count) {
		bool struck = false;
		for (size_t i = 0; i < count; ++i) {
			struck = struck || (in[i].kind == device::NoteEvent::Kind::On && in[i].velocity > 0.0);
		}
		forEachLane([&](rack::InnerChain& c) {
			if (!c.engine().holdsNoteDevice()) {
				return;
			}
			(void)c.engine().processNotesNow(in, count, nullptr, 0);
			if (struck) {
				c.engine().retrigger(); // the gate comes with the note context, which cannot say that a second note struck under a held one
			}
		});
	}
	[[nodiscard]] bool anyLaneHears() const {
		for (size_t i = 0; i < kLaneCount; ++i) {
			if (lane(i) != nullptr && lane(i)->engine().holdsNoteDevice()) {
				return true;
			}
		}
		return false;
	}
	/// **WHICH NOTE A VOICE HOLDS**, told to every lane, and a new note's modulator values set at once (`state`: 0 none, 1 playing, 2 stolen and fading).
	void voiceNote(size_t voice, int32_t noteId, int16_t channel, int16_t key, int state) {
		if ((state == 0 || state == 2) && voice < voiceCost_.size()) {
			voiceCost_[voice].store(0, std::memory_order_relaxed); // a voice that ended or is fading out runs no budgeted note
		}
		forEachLane([&](rack::InnerChain& c) {
			rack::RackEngine& engine = c.engine();
			if (state == 0) {
				engine.clearVoiceNote(voice);
				return;
			}
			const bool fresh = engine.setVoiceNote(voice, noteId, channel, key);
			if (state == 2) {
				engine.freezeVoice(voice);
			}
			else if (fresh) {
				engine.startVoiceOutputs(voice);
			}
		});
	}

	[[nodiscard]] static bool hasTag(const device::Descriptor* d, const char* tag) {
		for (const char* t : d->traits.tags) {
			if (t != nullptr && device::sameTag(t, tag)) {
				return true;
			}
		}
		return false;
	}

	/// **WHAT A LANE CAN SEND** (see `CanSend`), from its devices as the engine holds them: the walk is the drain's, once a block, and the answer is cached for the audio road and the editor alike. The sound-maker
	/// is the Oscillator if the lane has one, else the first generator; effects after it never change the verdict, only the note. `generatorSlot` is the engine slot of that generator (for the tap), or `kNoSlot`.
	[[nodiscard]] CanSend classifyLane(size_t laneIndex, size_t* generatorSlot) const {
		*generatorSlot = rack::RackEngine::kNoSlot;
		const rack::InnerChain* c = lane(laneIndex);
		if (c == nullptr) {
			return { SendPath::Refused, SendRefusal::NoGenerator };
		}
		const rack::RackEngine& engine = c->engine();
		const size_t length = engine.chainLength();
		size_t oscPosition = length, genPosition = length, genSlot = rack::RackEngine::kNoSlot; // none
		for (size_t position = 0; position < length; ++position) {
			const size_t at = engine.deviceAtPosition(position);
			const device::Descriptor* d = at != rack::RackEngine::kNoSlot ? engine.slotAtLane(at).desc.load(std::memory_order_acquire) : nullptr;
			if (d == nullptr) {
				continue;
			}
			if (oscPosition == length && isNativeOscillator(d)) {
				oscPosition = position;
			}
			else if (genPosition == length && hasTag(d, "generator")) {
				genPosition = position;
				genSlot = at;
			}
		}
		const size_t maker = oscPosition != length ? oscPosition : genPosition;
		if (maker == length) {
			return { SendPath::Refused, SendRefusal::NoGenerator };
		}
		size_t after = 0;
		for (size_t position = maker + 1; position < length; ++position) {
			const size_t at = engine.deviceAtPosition(position);
			if (at != rack::RackEngine::kNoSlot && engine.slotAtLane(at).desc.load(std::memory_order_acquire) != nullptr) {
				++after;
			}
		}
		const SendNote note = after > 0 ? SendNote::BeforeDevices : SendNote::None;
		if (oscPosition != length) {
			return { SendPath::Native, SendRefusal::None, note, maker }; // the Oscillator's own output, ahead of everything in its lane
		}
		const device::Descriptor* d = engine.slotAtLane(genSlot).desc.load(std::memory_order_acquire);
		if (engine.slotAtLane(genSlot).polyThisBlock) {
			*generatorSlot = genSlot; // a per-voice generator is the lane's sound-maker for its effects too (`makerSlot`)
		}
		if (d->traits.latentPerVoice) { // first: an engine that does not admit a latent device per voice runs it on the bus, which would read as the other reason
			return { SendPath::Refused, SendRefusal::Latent, SendNote::None, maker };
		}
		if (!engine.slotAtLane(genSlot).polyThisBlock) {
			return { SendPath::Refused, SendRefusal::BusDevice, SendNote::None, maker };
		}
		return { SendPath::Post, SendRefusal::None, note, maker };
	}
	/// AT THE DRAIN (`beginPerVoiceBlock`, after the lanes have drained): every lane's class, as one word each that the editor reads.
	void refreshSendClasses() {
		for (size_t i = 0; i < kLaneCount; ++i) {
			size_t generator = rack::RackEngine::kNoSlot;
			const CanSend k = classifyLane(i, &generator);
			generatorSlot_[i] = generator;
			senderPosition_[i].store(static_cast<uint8_t>(std::min<size_t>(k.sender, 255)), std::memory_order_relaxed);
			sendClass_[i].store(static_cast<uint8_t>(static_cast<unsigned>(k.path) | (static_cast<unsigned>(k.reason) << 4) | (static_cast<unsigned>(k.note) << 6)), std::memory_order_relaxed);
		}
	}
	[[nodiscard]] CanSend sendClass(size_t laneIndex) const noexcept {
		if (laneIndex >= kLaneCount) {
			return { SendPath::Refused, SendRefusal::NoGenerator };
		}
		const unsigned w = sendClass_[laneIndex].load(std::memory_order_relaxed);
		return { static_cast<SendPath>(w & 0xFu), static_cast<SendRefusal>((w >> 4) & 0x3u), static_cast<SendNote>(w >> 6), senderPosition_[laneIndex].load(std::memory_order_relaxed) };
	}

	/// WHERE A LANE'S ENGINE KEEPS ITS FIRST OSCILLATOR, or `kNoSlot`: the slot's signal joins the lane's chain right after it.
	[[nodiscard]] size_t sourceSlot(size_t laneIndex) const {
		const rack::InnerChain* c = lane(laneIndex);
		if (c == nullptr) {
			return rack::RackEngine::kNoSlot;
		}
		const rack::RackEngine& engine = c->engine();
		for (size_t position = 0; position < engine.chainLength(); ++position) {
			const size_t at = engine.deviceAtPosition(position);
			if (at != rack::RackEngine::kNoSlot) {
				const device::Descriptor* d = engine.slotAtLane(at).desc.load(std::memory_order_acquire);
				if (isNativeOscillator(d)) {
					return at;
				}
			}
		}
		return rack::RackEngine::kNoSlot;
	}

	/// WHERE A LANE'S SOUND-MAKER IS, for the effects behind it: its first Oscillator, else its per-voice generator (found at the drain), else `kNoSlot` (a generator that runs on the bus is just a bus device).
	[[nodiscard]] size_t makerSlot(size_t laneIndex) const {
		const size_t oscillator = sourceSlot(laneIndex);
		return oscillator != rack::RackEngine::kNoSlot ? oscillator : generatorSlot_[laneIndex];
	}

	/// **EVERY OSCILLATOR IN A LANE IS THE HOLDER'S TO RENDER, SO NONE ADDS ANYTHING ITSELF**: the first is its slot's row; another (only a loaded state can put one there) is silent.
	void slaveSources(size_t laneIndex) {
		rack::InnerChain* c = lane(laneIndex);
		if (c == nullptr) {
			return;
		}
		const rack::RackEngine& engine = c->engine();
		for (size_t position = 0; position < engine.chainLength(); ++position) {
			const size_t at = engine.deviceAtPosition(position);
			if (at == rack::RackEngine::kNoSlot) {
				continue;
			}
			const rack::Slot& slot = engine.slotAtLane(at);
			const device::Descriptor* d = slot.desc.load(std::memory_order_acquire);
			if (!isNativeOscillator(d)) {
				continue;
			}
			const auto slave = [](void* storage) { fmsource::setSlaved(storage, true); };
			if (slot.storage != nullptr) {
				slave(slot.storage.get());
				// THE DRAIN IS WHERE A TABLE THE EDITOR IMPORTED IS TAKEN INTO USE: before any voice of this block renders, never inside one.
				// An Oscillator carries a table (its Wavetable kind reads it), whatever its kind now is.
				wavetable::adoptPending(slot.storage.get());
				fmsource::adoptSample(slot.storage.get()); // and a sample it was posted (its Sample kind reads it): taken here, the one it replaces parked for the message thread
			}
			for (const auto& voice : slot.voices) {
				slave(voice.get());
			}
		}
	}

	/// **THE ROW OF A LANE'S FIRST OSCILLATOR FOR `voice`, AS THE LANE'S ENGINE RESOLVES IT** — knob, modulation and switch together, which the device instance's own copy does not carry. A source of the strip is heard per voice; a
	/// modulator inside the lane at the lane's one value (`RackEngine::voiceRow`). False for a lane with no oscillator (that slot is Off).
	/// THE RIGHT EAR OF THE LANE OSCILLATOR'S CONTROLS for `voice`, for the ones a stereo route reaches (and only those: a control with no right ear of its own stays unset, which is the left's): its Level, and the controls that
	/// make a slot render once for each ear: a Basic oscillator's four shape controls, a Wavetable's Position, and the two warps' Amounts where the warp is a phase or edge warp (a routed warp's amount is the route's index,
	/// which is one value for both ears). One ask of the engine for all of them, and none while no stereo route reaches the slot.
	void rightEars(size_t laneIndex, size_t at, size_t voice, fmx::SlotControls& slot) {
		size_t countR = 0;
		device::ControlMask live;
		const float* right = lane(laneIndex)->engine().voiceRowR(at, voice, &countR, &live);
		if (right == nullptr) {
			return;
		}
		const auto liveAt = [&](size_t control) { return control < countR && live.test(control); };
		const auto valueAt = [&](size_t control) { return std::clamp(right[control], 0.0f, 1.0f); };
		const size_t level = static_cast<size_t>(fmsource::Param::Level);
		if (liveAt(level)) {
			slot.levelRight = valueAt(level);
		}
		if (slot.kind == fmx::Kind::Table) {
			// The Wavetable kind's Position.
			const size_t position = static_cast<size_t>(fmsource::Param::Position);
			if (liveAt(position)) {
				slot.right.position = valueAt(position);
			}
		}
		else if (slot.kind == fmx::Kind::Basic) {
			const std::array<size_t, 4> shape { static_cast<size_t>(fmsource::Param::Sine), static_cast<size_t>(fmsource::Param::Triangle), static_cast<size_t>(fmsource::Param::Saw), static_cast<size_t>(fmsource::Param::Square) };
			if (liveAt(shape[0]) || liveAt(shape[1]) || liveAt(shape[2]) || liveAt(shape[3])) {
				slot.right.shapesSet = true;
				slot.right.shapes = { valueAt(shape[0]), valueAt(shape[1]), valueAt(shape[2]), valueAt(shape[3]) };
			}
		}
		if (slot.kind == fmx::Kind::Noise) {
			return;
		}
		const std::array<size_t, 2> amount { static_cast<size_t>(fmsource::Param::Warp1Amount), static_cast<size_t>(fmsource::Param::Warp2Amount) };
		for (size_t w = 0; w < 2; ++w) {
			if (slot.warp[w].type != fmwarp::PhaseWarp::None && liveAt(amount[w])) {
				slot.right.warpAmount[w] = valueAt(amount[w]);
			}
		}
	}

	[[nodiscard]] bool sourceControls(size_t laneIndex, size_t voice, fmx::Controls& c) {
		const size_t at = sourceSlot(laneIndex);
		if (at == rack::RackEngine::kNoSlot) {
			return false;
		}
		size_t count = 0;
		const float* resolved = lane(laneIndex)->engine().voiceRow(at, voice, &count);
		if (resolved == nullptr) {
			return false;
		}
		fmsource::Row row {};
		count = std::min(count, row.size());
		std::copy_n(resolved, count, row.begin());
		const fmsource::Settings s = fmsource::stateOf(row, count);
		if (!s.enabled) {
			return false;
		}
		const rack::Slot& heldOsc = lane(laneIndex)->engine().slotAtLane(at);
		// An Oscillator of kind Wavetable reads its table exactly as the Wavetable device does: the built-in, or what its holder adopted at the drain.
		c.slot[laneIndex] = fmsource::slotControlsOfOscillator(s, heldOsc.storage.get());
		rightEars(laneIndex, at, voice, c.slot[laneIndex]);
		if (!s.poly) {
			c.slot[laneIndex].parts = 1; // Poly off plays no stack
		}
		fmsource::addWarpRoutes(c, laneIndex, s);
		return true;
	}

	/// **WHAT A LANE'S OSCILLATOR STACKS**, as its engine resolved the row this block: the parts a note plays (0 for a lane that renders nothing: no oscillator, or switched off; a Poly-off one plays one), and whether its Spread can be above 0
	/// for some voice (the knob is up, or any modulation route reaches it: the route's value is per voice, so the base cannot say). Valid after the lane's drain.
	struct LaneStack {
		int parts = 0;
		bool spread = false;
		bool level = false; ///< a stereo route reaches its Level (one render, two gains)
		bool rr = false;    ///< a stereo route reaches a control that makes it render once for each ear
		std::array<fmsource::Warp, 2> warp {}; ///< its warps, to find what hears it
	};
	/// **THE COST OF ONE LANE'S OSCILLATOR IN ONE VOICE, in evaluations: the one place the cost of a voice is decided.** `parts` is what the voice runs in that lane (the lane's Count when its note started); `earsApart` is whether the
	/// slot renders once for each ear now (`laneSlotCost`). The sum over the lanes is what a voice costs: recorded for a voice at its note's start, refreshed at each drain from what it runs now (a stereo route that appears under
	/// a held note makes it render twice from that block), and published for the rail with the current Counts (`refreshStacks`); the synth admits notes against the live voices' sum.
	[[nodiscard]] static int laneCost(int parts, bool earsApart) noexcept { return laneSlotCost(parts, earsApart); }
	[[nodiscard]] LaneStack laneStack(size_t laneIndex) const {
		const size_t at = sourceSlot(laneIndex);
		if (at == rack::RackEngine::kNoSlot) {
			return {};
		}
		const rack::Slot& held = lane(laneIndex)->engine().slotAtLane(at);
		const device::Descriptor* d = held.desc.load(std::memory_order_acquire);
		if (d == nullptr || held.resolved.empty()) {
			return {};
		}
		const auto reaches = [&held](size_t control) { return control < held.inputs.size() && held.inputs[control].count > 0; };
		fmsource::Row row {};
		const size_t count = std::min(held.resolved.size(), row.size());
		std::copy_n(held.resolved.begin(), count, row.begin());
		const fmsource::Settings s = fmsource::stateOf(row, count);
		if (!s.enabled) {
			return {};
		}
		if (!s.poly) {
			return { 1, false };
		}
		LaneStack k { s.stackCount, s.stackSpread > 0.0f || reaches(static_cast<size_t>(fmsource::Param::StackSpread)) };
		k.warp = s.warp;
		k.level = held.stereoLive.test(static_cast<size_t>(fmsource::Param::Level));
		if (s.kind == static_cast<int>(fmsource::Kind::Wavetable)) {
			k.rr = k.rr || held.stereoLive.test(static_cast<size_t>(fmsource::Param::Position));
		}
		if (s.kind == static_cast<int>(fmsource::Kind::Basic)) {
			for (const fmsource::Param shape : { fmsource::Param::Sine, fmsource::Param::Triangle, fmsource::Param::Saw, fmsource::Param::Square }) {
				k.rr = k.rr || held.stereoLive.test(static_cast<size_t>(shape));
			}
		}
		for (size_t w = 0; s.kind != static_cast<int>(fmsource::Kind::Noise) && w < 2; ++w) {
			k.rr = k.rr || (fmsource::phaseWarpOf(s.warp[w]) != fmwarp::PhaseWarp::None && held.stereoLive.test(static_cast<size_t>(fmsource::Param::Warp1Amount) + 4 * w));
		}
		return k;
	}
	/// AT THE DRAIN: the parts a note costs across the lanes (the sum of every rendering lane's Count, at least 1), published for the synth's note limit; and whether any lane's stack may be heard in stereo.
	void refreshStacks() {
		std::array<LaneStack, kLaneCount> k {};
		bool wide = false;
		bool level = false;
		bool anyRr = false;
		for (size_t i = 0; i < kLaneCount; ++i) {
			k[i] = laneStack(i);
			wide = wide || (k[i].parts > 1 && k[i].spread);
			level = level || (k[i].parts > 0 && k[i].level);
			k[i].rr = k[i].rr && k[i].parts > 0;
			anyRr = anyRr || k[i].rr;
		}
		// WHAT RENDERS TWICE costs its parts twice: a lane with a stereo route on a control that makes it render once for each ear, and every lane that takes from one by FM, AM or ring (the receiver's ears
		// differ, so it renders twice too, down the chain of routes). A stereo Level alone is one render at two gains and costs nothing more.
		std::array<bool, kLaneCount> dep {};
		int sum = 0;
		for (int i = static_cast<int>(kLaneCount) - 1; i >= 0; --i) {
			const size_t li = static_cast<size_t>(i);
			dep[li] = k[li].rr;
			for (const fmsource::Warp& w : k[li].warp) {
				const int from = fmsource::warpActive(w, li) ? fmsource::warpSourceLane(w, li) : -1;
				if (from >= 0 && k[static_cast<size_t>(from)].parts > 0 && dep[static_cast<size_t>(from)]) {
					dep[li] = true;
				}
			}
			dep[li] = dep[li] && k[li].parts > 0;
			laneParts_[li] = k[li].parts;
			laneEarsApart_[li] = dep[li];
			sum += laneCost(k[li].parts, dep[li]);
		}
		partsPerNote_.store(std::max(sum, 1), std::memory_order_relaxed);
		stackWide_ = wide;
		levelStereoLive_ = level;
		rrStereoLive_ = anyRr;
		// EACH LIVE VOICE COSTS WHAT IT RUNS NOW: its own parts (as its note started) by the lanes that render twice at this drain, so a stereo route appearing under held notes doubles them, and one going away gives it back.
		for (size_t v = 0; v < kCostVoices; ++v) {
			if (voiceCost_[v].load(std::memory_order_relaxed) > 0) {
				voiceCost_[v].store(costOfVoice(v), std::memory_order_relaxed);
			}
		}
	}
	/// WHAT VOICE `voice` COSTS NOW: the parts it runs in each lane (recorded when its note started), through the one-lane cost with this drain's stereo-live bits. At least 1.
	[[nodiscard]] int costOfVoice(size_t voice) const noexcept {
		int sum = 0;
		for (size_t i = 0; i < kLaneCount; ++i) {
			sum += laneCost(voiceParts_[voice][i], laneEarsApart_[i]);
		}
		return std::max(sum, 1);
	}
	/// A VOICE'S NOTE STARTS (or the kernel takes its controls at a start): the parts each lane plays are what it runs from now, and its cost follows from them.
	void recordVoiceCost(size_t voice) noexcept {
		if (voice >= kCostVoices) {
			return;
		}
		for (size_t i = 0; i < kLaneCount; ++i) {
			voiceParts_[voice][i] = laneParts_[i];
		}
		voiceCost_[voice].store(costOfVoice(voice), std::memory_order_relaxed);
	}
	[[nodiscard]] int partsPerNote() const noexcept { return partsPerNote_.load(std::memory_order_relaxed); }
	[[nodiscard]] int voiceCost(size_t voice) const noexcept { return voice < voiceCost_.size() ? voiceCost_[voice].load(std::memory_order_relaxed) : 0; }

	/// **EACH OSCILLATOR'S METER**: the device adds nothing itself, so its lane's engine is told what this voice's slot reached.
	void meterSources(fmsource::GroupedVoice& gv) {
		for (size_t i = 0; i < kLaneCount; ++i) {
			const float peak = gv.takeSlotPeak(static_cast<int>(i));
			if (const size_t at = sourceSlot(i); at != rack::RackEngine::kNoSlot) {
				lane(i)->engine().noteOutputPeak(at, peak);
			}
		}
	}

	/// **ONE OUTER VOICE'S FM, RENDERED JOINTLY**: the four slots as one `fmx::Voice`, so a slot can take FM, AM and ring from a later one, added to the voice. A lane's source device is its slot's row and adds nothing itself.
	void renderJoint(size_t voice, float* left, float* right, int frames, const device::NoteContext& note) {
		flushPending(nullptr, 0); // a voice whose gain was never reported is heard at unity, not lost
		splitLane_.fill(false);
		if (voice >= joint_.size()) {
			return;
		}
		fmx::Controls c;
		bool any = false;
		for (size_t i = 0; i < kLaneCount; ++i) {
			c.slot[i] = fmsource::offSlot();
			if (sourceControls(i, voice, c)) {
				any = true;
			}
		}
		// A PER-VOICE GENERATOR'S LANE WITH DEVICES BEHIND IT takes the road an Oscillator's lane takes: a slot of its own that adds nothing (the generator makes the sound), so the lane's voices are kept apart and, behind them,
		// the lane's bus devices are fed their sum.
		for (size_t i = 0; i < kLaneCount; ++i) {
			if (c.slot[i].kind == fmx::Kind::Off && generatorSlot_[i] != rack::RackEngine::kNoSlot && postDeviceCount(i) > 0) {
				c.slot[i] = fmx::SlotControls {};
				c.slot[i].kind = fmx::Kind::Basic;
				c.slot[i].level = 0.0f;
				any = true;
			}
		}
		fmsource::GroupedVoice& gv = joint_[voice];
		if (!any && !gv.started()) {
			splitLane_.fill(false);
			return;
		}
		// WHAT EACH LANE SENDS to the lanes before it: a lane that sends its own Oscillator natively is the kernel's; one with devices (or a generator) is POST, its signal after them handed over at the host rate
		// (the kernel renders its slot apart, the holder runs the lane's devices on it between the slots); one that cannot send has its routes taken out, so the receivers hear nothing from it, never stale data.
		uint8_t senders = 0;
		for (size_t i = 1; i < kLaneCount; ++i) {
			bool taken = false;
			for (size_t to = 0; to < i; ++to) {
				const fmx::Route& r = c.route[static_cast<size_t>(fmx::routeIndex(static_cast<int>(to), static_cast<int>(i)))];
				taken = taken || r.fm != 0.0f || r.am != 0.0f || r.ring != 0.0f;
			}
			const CanSend k = sendClass(i);
			if (!taken || k.path == SendPath::Native) {
				continue;
			}
			if (k.path == SendPath::Refused) {
				for (size_t to = 0; to < i; ++to) {
					c.route[static_cast<size_t>(fmx::routeIndex(static_cast<int>(to), static_cast<int>(i)))] = {};
				}
				continue;
			}
			if (c.slot[i].kind == fmx::Kind::Off) { // a generator lane, or an Oscillator that is switched off: a slot of its own that adds nothing, to be routed from
				c.slot[i] = fmx::SlotControls {};
				c.slot[i].kind = fmx::Kind::Basic;
				c.slot[i].level = 0.0f;
			}
			senders = static_cast<uint8_t>(senders | (1u << i));
		}
		// A LANE WITH DEVICES AFTER ITS SOURCE has its slot decimated apart, so those devices process that slot alone before it is summed; a lane with only a source stays in the mix (one decimator).
		uint8_t split = 0;
		for (size_t i = 0; i < kLaneCount; ++i) {
			splitLane_[i] = c.slot[i].kind != fmx::Kind::Off && (postDeviceCount(i) > 0 || ((senders >> i) & 1u) != 0);
			split = static_cast<uint8_t>(split | (splitLane_[i] ? (1u << i) : 0u));
		}
		c.master = state.master;
		c.width = state.width;
		c.snap = state.snap;
		const double hz = 440.0 * std::exp2((static_cast<double>(note.pitchSemitones) - 69.0) / 12.0);
		// A KEY STRUCK ON A VOICE WHOSE KEY WAS UP IS A NEW NOTE, though no note-on reached this holder (`resetVoice` is the new voice's; a mono move that retriggers a voice no longer gated, or a re-used id, reaches
		// only the voice manager's own roads): the gate rising after a block that saw it fall begins the voice again, so a One-shot (or a Gated sample whose release is latched) starts from the play point
		// and does not run on, released, until it has run off the file. A key held throughout (a legato move, a glide) is no edge.
		if (startPending_[voice] == 0 && gv.started() && gateHeld_[voice] == 0 && note.gate) {
			startPending_[voice] = 1;
		}
		if (startPending_[voice] != 0 || !gv.started()) {
			gv.begin(c, rate_, hz, fmsource::noiseSeedFor(voice, note.pitchSemitones));
			recordVoiceCost(voice); // what the kernel took at this start
			startPending_[voice] = 0;
			gateHeld_[voice] = 1; // a note begins with its key down: a key already up releases it below, before it renders
		}
		else {
			gv.setControls(c);
			gv.setFrequency(hz);
		}
		// THE KEY'S FALL RELEASES THIS VOICE'S SAMPLE SLOTS, once per note (a One-shot's loop holds only while the key is down). A retrigger begins the voice again, which clears it; a fall and
		// a new note within one block arrive as the note-on, so the new note is not released. Audio thread; nothing allocated.
		if (gateHeld_[voice] != 0 && !note.gate) {
			gv.release();
		}
		gateHeld_[voice] = note.gate ? 1 : 0;
		gv.setSplit(split);
		// THE KERNEL RENDERS TWO EARS while Width is up and through the hangover after it (the ramp that brings them together), so a Width taken to zero meets at the left ear's value instead of stepping to it.
		const bool stereo = right != nullptr && (state.width > 0.0f || stackWide_ || stereoNeeded_ || stereoHangover_ > 0);
		if (split == 0) {
			gv.renderAdd(left, right, frames, stereo);
			meterSources(gv);
			return;
		}
		int done = 0;
		while (done < frames) {
			const int n = std::min(frames - done, maxFrames_);
			std::array<float*, kLaneCount> sl {}, sr {};
			for (size_t i = 0; i < kLaneCount; ++i) {
				if (splitLane_[i]) {
					std::fill_n(slotL_[i].data(), n, 0.0f);
					std::fill_n(slotR_[i].data(), n, 0.0f);
					sl[i] = slotL_[i].data();
					sr[i] = right != nullptr ? slotR_[i].data() : nullptr;
				}
			}
			if (senders == 0) {
				gv.renderSplitAdd(left + done, right != nullptr ? right + done : nullptr, sl.data(), sr.data(), n, stereo);
			}
			else {
				// THE POST LANES' DEVICES RUN INSIDE THE CALL, between the slots: a lane's finished signal modulates the slots before it, and is the lane's output all the same.
				gv.renderSplitStagedAdd(left + done, right != nullptr ? right + done : nullptr, sl.data(), sr.data(), n, stereo, right != nullptr, senders, [&](int slot, int m, float* l, float* r) {
					// THE LANE RUNS WHOLE (its effects shape what is heard), and its modulator is the generator's own signal taken right after it, before any device behind it.
					const size_t si = static_cast<size_t>(slot);
					std::fill_n(tapBuf_.data(), m, 0.0f);
					if (perVoice[si] && lane(si) != nullptr) {
						rack::RackEngine& engine = lane(si)->engine();
						engine.setVoiceTap(generatorSlot_[si], tapBuf_.data());
						lane(si)->processVoice(voice, l, r, m, note);
						engine.setVoiceTap(rack::RackEngine::kNoSlot, nullptr);
					}
					tapped_[si] += m;
					return static_cast<const float*>(tapBuf_.data());
				});
			}
			// EACH SLOT APART THROUGH ITS LANE'S DEVICES, then into the voice (its level and the master are already in the slot's signal).
			for (size_t i = 0; i < kLaneCount; ++i) {
				if (!splitLane_[i]) {
					continue;
				}
				// THE SLOT'S SIGNAL ENTERS THE LANE'S CHAIN AT THE OSCILLATOR'S OWN PLACE: the devices before it are handed silence.
				if (perVoice[i] && ((senders >> i) & 1u) == 0) {
					std::copy_n(sl[i], n, feedL_.data());
					std::fill_n(sl[i], n, 0.0f);
					if (sr[i] != nullptr) {
						std::copy_n(sr[i], n, feedR_.data());
						std::fill_n(sr[i], n, 0.0f);
					}
					lane(i)->engine().setInjection(sourceSlot(i), feedL_.data(), sr[i] != nullptr ? feedR_.data() : nullptr);
					lane(i)->processVoice(voice, sl[i], sr[i], n, note);
					lane(i)->engine().setInjection(rack::RackEngine::kNoSlot, nullptr, nullptr);
				}
				// A LANE WITH BUS DEVICES (no Poly road, or Poly off) takes the slot's signal, after its per-voice devices, into the slot's own bus: all voices' slot sum, which the bus stage runs through those devices.
				// ... HELD, NOT SUMMED YET: the host applies the voice's own gain (its level, its attack and release edge, its steal fade) after this call and reports it (`voiceApplied`), and the slot's signal joins the bus at that gain, as the rest of the voice does.
				if (slotBus_[i] && static_cast<size_t>(done + n) <= pendL_[i].size()) {
					for (int k = 0; k < n; ++k) {
						pendL_[i][static_cast<size_t>(done + k)] = sl[i][k];
						pendR_[i][static_cast<size_t>(done + k)] = sr[i] != nullptr ? sr[i][k] : sl[i][k];
					}
					pendFrames_[i] = done + n;
					pendVoice_ = voice;
					continue;
				}
				for (int k = 0; k < n; ++k) {
					left[done + k] += sl[i][k];
					if (right != nullptr) {
						right[done + k] += sr[i][k];
					}
				}
			}
			done += n;
		}
		meterSources(gv);
	}

	/// HOW MANY OF A LANE'S DEVICES AFTER ITS SOURCE RUN ON THE BUS THIS BLOCK (not per voice): a device with no Poly road, or Poly off. Valid after the lane's `beginPerVoiceBlock`.
	[[nodiscard]] size_t busDeviceCount(size_t laneIndex) const {
		const rack::InnerChain* c = lane(laneIndex);
		if (c == nullptr) {
			return 0;
		}
		const rack::RackEngine& engine = c->engine();
		const size_t length = engine.chainLength();
		const size_t maker = makerSlot(laneIndex);
		bool source = false;
		size_t bus = 0;
		for (size_t position = 0; position < length; ++position) {
			const size_t at = engine.deviceAtPosition(position);
			if (at == rack::RackEngine::kNoSlot) {
				continue;
			}
			const rack::Slot& slot = engine.slotAtLane(at);
			const device::Descriptor* d = slot.desc.load(std::memory_order_acquire);
			if (!source && at == maker) {
				source = true;
			}
			else if (source && d != nullptr && !slot.polyThisBlock) { // after the sound-maker: one before it is handed silence on the plain road
				++bus;
			}
		}
		return source ? bus : 0;
	}

	/// **THE HELD SLOT SIGNALS JOIN THE BUS** at the gain the host heard the voice at (per sample; null = unity). The slot's own level and the master are already in the signal.
	void flushPending(const float* gains, int frames) {
		for (size_t i = 0; i < kLaneCount; ++i) {
			const int held = pendFrames_[i];
			if (held <= 0) {
				continue;
			}
			const int n = gains != nullptr ? std::min(held, frames) : held;
			for (int k = 0; k < n; ++k) {
				const float g = gains != nullptr ? gains[k] : 1.0f;
				busL_[i][static_cast<size_t>(k)] += pendL_[i][static_cast<size_t>(k)] * g;
				busR_[i][static_cast<size_t>(k)] += pendR_[i][static_cast<size_t>(k)] * g;
			}
			pendFrames_[i] = 0;
		}
	}

	/// THE BLOCK'S SLOT BUSES: which lanes run devices on their slot's own sum (a slot that is Off has none to run, but its devices still tick and ring), and the sums cleared.
	void beginSlotBuses() {
		pendFrames_.fill(0);
		for (size_t i = 0; i < kLaneCount; ++i) {
			slotBus_[i] = state.enabled && busDeviceCount(i) > 0 && busL_[i].size() == busR_[i].size() && !busL_[i].empty();
			if (slotBus_[i]) {
				std::fill(busL_[i].begin(), busL_[i].end(), 0.0f);
				std::fill(busR_[i].begin(), busR_[i].end(), 0.0f);
			}
		}
	}

	/// HOW MANY DEVICES A LANE HOLDS AFTER ITS SOURCE (the first oscillator in it).
	[[nodiscard]] size_t postDeviceCount(size_t laneIndex) const {
		const rack::InnerChain* c = lane(laneIndex);
		if (c == nullptr) {
			return 0;
		}
		const rack::RackEngine& engine = c->engine();
		const size_t length = engine.chainLength();
		const size_t maker = makerSlot(laneIndex);
		bool source = false;
		size_t others = 0;
		for (size_t position = 0; position < length; ++position) {
			const size_t at = engine.deviceAtPosition(position);
			if (at == rack::RackEngine::kNoSlot) {
				continue;
			}
			const device::Descriptor* d = engine.slotAtLane(at).desc.load(std::memory_order_acquire);
			if (!source && d != nullptr && at == maker) {
				source = true;
			}
			else if (source) {
				++others;
			}
		}
		return source ? others : 0;
	}

	void prepare(double sampleRate, int maxFrames) {
		warmShapeTables(); // the shape tables are built once, here on the message thread, never lazily on the audio thread
		rate_ = sampleRate;
		maxFrames_ = std::max(maxFrames, 1);
		scratchL_.assign(static_cast<size_t>(maxFrames_), 0.0f);
		scratchR_.assign(static_cast<size_t>(maxFrames_), 0.0f);
		tapBuf_.assign(static_cast<size_t>(std::max(maxFrames_, fmx::kMaxHost)), 0.0f);
		feedL_.assign(static_cast<size_t>(std::max(maxFrames_, fmx::kMaxHost)), 0.0f);
		feedR_.assign(static_cast<size_t>(std::max(maxFrames_, fmx::kMaxHost)), 0.0f);
		for (size_t i = 0; i < kLaneCount; ++i) {
			slotL_[i].assign(static_cast<size_t>(maxFrames_), 0.0f);
			slotR_[i].assign(static_cast<size_t>(maxFrames_), 0.0f);
			busL_[i].assign(static_cast<size_t>(maxFrames_), 0.0f);
			busR_[i].assign(static_cast<size_t>(maxFrames_), 0.0f);
			pendL_[i].assign(static_cast<size_t>(maxFrames_), 0.0f);
			pendR_[i].assign(static_cast<size_t>(maxFrames_), 0.0f);
		}
		forEachLane([&](rack::InnerChain& c) { c.prepare(sampleRate, maxFrames); });
	}

	/// ONE LANE THROUGH A BUFFER PAIR, in pieces the scratch holds, the lane's own sum added at `master`.
	template <class Run>
	void addLane(float* left, float* right, int frames, Run&& run) {
		int done = 0;
		while (done < frames) {
			const int n = std::min(frames - done, maxFrames_);
			std::fill_n(scratchL_.data(), n, 0.0f);
			std::fill_n(scratchR_.data(), n, 0.0f);
			run(scratchL_.data(), right != nullptr ? scratchR_.data() : nullptr, n, done);
			for (int i = 0; i < n; ++i) {
				left[done + i] += state.master * scratchL_[static_cast<size_t>(i)];
				if (right != nullptr) {
					right[done + i] += state.master * scratchR_[static_cast<size_t>(i)];
				}
			}
			done += n;
		}
	}

	/// **THE BUS STAGE**: each lane's own bus pass (its modulators tick, its non-per-voice devices run) over silence, or — for a lane whose slot has bus devices — over the slot's own sum of the voices, added as it comes
	/// (the slot's level and the master are already in it).
	void busStage(float* left, float* right, int frames) {
		flushPending(nullptr, 0);
		if (state.width <= 0.0f && !stackWide_ && !stereoNeeded_ && stereoHangover_ > 0) {
			stereoHangover_ = std::max(0, stereoHangover_ - frames); // the hangover runs down only once Width is at rest
		}
		for (size_t i = 0; i < kLaneCount; ++i) {
			rack::InnerChain* c = lane(i);
			if (c == nullptr) {
				continue;
			}
			if (!slotBus_[i] || static_cast<size_t>(frames) > busL_[i].size()) {
				addLane(left, right, frames, [&](float* l, float* r, int n, int) { c->process(l, r != nullptr ? r : l, n); });
				continue;
			}
			int done = 0;
			while (done < frames) {
				const int n = std::min(frames - done, maxFrames_);
				// THE SLOT'S SUM ENTERS AT THE OSCILLATOR'S PLACE, as each voice's does.
				std::fill_n(scratchL_.data(), n, 0.0f);
				std::fill_n(scratchR_.data(), n, 0.0f);
				c->engine().setInjection(makerSlot(i), busL_[i].data() + done, busR_[i].data() + done);
				c->process(scratchL_.data(), scratchR_.data(), n);
				c->engine().setInjection(rack::RackEngine::kNoSlot, nullptr, nullptr);
				for (int k = 0; k < n; ++k) {
					left[done + k] += scratchL_[static_cast<size_t>(k)];
					if (right != nullptr) {
						right[done + k] += scratchR_[static_cast<size_t>(k)];
					}
				}
				done += n;
			}
			// CONSUMED, AND STILL ARMED: the host arms the buses once a block (`beginSlotBuses`) and runs its voice and bus stages once a CHUNK of it, so what was read is cleared for the next chunk's voices to sum into.
			std::fill_n(busL_[i].data(), frames, 0.0f);
			std::fill_n(busR_[i].data(), frames, 0.0f);
		}
	}

	/// **WHETHER THE VOICES NEED A RIGHT CHANNEL THIS BLOCK** (`AudioOps::wantsStereoVoices`): while Width is up, and for as long afterwards as the kernel's ramps need to bring the ears together (a width taken to
	/// zero is ramped over at most `kRampMaxHost` host samples, plus the group of samples a voice renders ahead). A chunk that went mono before the ears had met would step the right ear to the left's value.
	[[nodiscard]] bool wantsStereo() noexcept {
		if (!state.enabled) {
			stereoNeeded_ = false;
			return false;
		}
		// A STACK SPREAD IS A STEREO SOURCE TOO: a lane with more than one part whose Spread is up (or can be taken up per voice by a route) needs the right channel, and its ramps the same hangover. So does a stereo route
		// into a lane oscillator's Level: its ears are at different levels.
		stereoNeeded_ = state.width > 0.0f || stackWide_ || levelStereoLive_ || rrStereoLive_;
		if (stereoNeeded_) {
			stereoHangover_ = fmx::kRampMaxHost + fmx::kMaxHost;
			return true;
		}
		return stereoHangover_ > 0;
	}

	[[nodiscard]] size_t pendVoice() const noexcept { return pendVoice_; }
	[[nodiscard]] long tapped(size_t laneIndex) const noexcept { return laneIndex < kLaneCount ? tapped_[laneIndex] : 0; }
	void traceVoice(size_t voice, fmx::Probe what, int index, std::vector<float>* out) {
		if (voice < joint_.size()) {
			joint_[voice].traceForTest(what, index, out);
		}
	}
	[[nodiscard]] const fmx::Voice* jointVoiceForTest(size_t voice) const noexcept { return voice < joint_.size() ? &joint_[voice].voiceForTest() : nullptr; }

	Settings state {};
	std::array<bool, kLaneCount> perVoice {};
	/// WHICH LANES' SLOTS THE LAST `renderJoint` KEPT APART (their devices ran on the slot's own signal).
	std::array<bool, kLaneCount> splitLane_ {};
	/// WHETHER VOICE `voice`'S JOINT VOICE HAS A ONE-SHOT SAMPLE STILL SOUNDING (`fmx::Voice::sampleHolding`). AUDIO THREAD, reads only.
	[[nodiscard]] bool sampleHolding(size_t voice) const noexcept { return voice < joint_.size() && joint_[voice].sampleHolding(); }

private:
	std::unique_ptr<backplane::InstanceCounter> ids_;
	std::array<std::unique_ptr<rack::InnerChain>, kLaneCount> lane_ {};
	int maxFrames_ = device::kDefaultMaxFrames;
	double rate_ = 48000.0;
	std::vector<fmsource::GroupedVoice> joint_;
	/// HOST SAMPLES OF STEREO STILL OWED AFTER WIDTH WENT TO ZERO (see `wantsStereo`).
	int stereoHangover_ = 0;
	/// WHETHER THE LAST `wantsStereo` FOUND A REASON FOR TWO EARS BESIDE WIDTH AND THE STACK'S SPREAD (a stereo route into a lane oscillator's Level counts).
	bool stereoNeeded_ = false;
	/// WHETHER A STEREO ROUTE REACHES A LANE OSCILLATOR'S LEVEL, OR A CONTROL THAT MAKES IT RENDER ONCE FOR EACH EAR, as the last drain left it (`refreshStacks`).
	bool levelStereoLive_ = false;
	bool rrStereoLive_ = false;
	/// WHETHER ANY LANE'S STACK MAY BE HEARD IN STEREO this block, and the parts a note costs across the lanes (see `refreshStacks`): written at the drain, read by the voices and by the synth's note limit.
	bool stackWide_ = false;
	std::atomic<int> partsPerNote_ { 1 };
	/// WHAT EACH LIVE VOICE COSTS (its note's `partsPerNote_` at its start), 0 for a voice that is idle or fading: read by the synth to admit a new note. Fixed size, no allocation.
	static constexpr size_t kCostVoices = 64;
	std::array<std::atomic<int>, kCostVoices> voiceCost_ {};
	/// THE PARTS EACH LANE PLAYS AND WHETHER ITS EARS RENDER APART, as the last drain found them (audio thread only), and the parts each voice runs in each lane, recorded when its note started.
	std::array<int, kLaneCount> laneParts_ {};
	std::array<bool, kLaneCount> laneEarsApart_ {};
	std::array<std::array<int, kLaneCount>, kCostVoices> voiceParts_ {};
	std::array<std::vector<float>, kLaneCount> slotL_;
	std::array<std::vector<float>, kLaneCount> slotR_;
	/// EACH SLOT'S SUM OVER THE VOICES, for the lane's bus devices (see `beginSlotBuses`).
	std::array<std::vector<float>, kLaneCount> busL_;
	std::array<std::vector<float>, kLaneCount> busR_;
	/// THE VOICE BEING RENDERED'S SLOT SIGNALS HELD FOR THE BUS until the host reports the gain it heard the voice at.
	std::array<std::vector<float>, kLaneCount> pendL_;
	std::array<std::vector<float>, kLaneCount> pendR_;
	std::array<int, kLaneCount> pendFrames_ {};
	size_t pendVoice_ = 0;
	std::array<bool, kLaneCount> slotBus_ {};
	std::vector<uint8_t> startPending_;
	/// EACH OUTER VOICE'S KEY AS ITS LAST BLOCK SAID IT: its fall is the release (`renderJoint`).
	std::vector<uint8_t> gateHeld_;
	std::array<std::atomic<uint8_t>, kLaneCount> sendClass_ {}; ///< `CanSend` of each lane, packed (path, reason << 4), refreshed at the drain
	std::array<std::atomic<uint8_t>, kLaneCount> senderPosition_ {}; ///< the lane position of each lane's sound-maker
	std::array<size_t, kLaneCount> generatorSlot_ {};               ///< the engine slot of a post lane's generator (the tap follows it)
	std::vector<float> tapBuf_;                                     ///< the generator's signal for the call being rendered
	std::array<long, kLaneCount> tapped_ {};                    ///< host samples each lane's post tap has delivered
	std::vector<float> scratchL_;
	std::vector<float> scratchR_;
	/// A SLOT'S SIGNAL ON ITS WAY INTO ITS LANE'S CHAIN at the oscillator's place (`RackEngine::setInjection`).
	std::vector<float> feedL_;
	std::vector<float> feedR_;
};

FmRack& at(void* storage) { return *static_cast<FmRack*>(storage); }
const FmRack& at(const void* storage) { return *static_cast<const FmRack*>(storage); }

} // namespace

rack::InnerChain* laneOf(void* storage, size_t lane) noexcept { return storage != nullptr ? at(storage).lane(lane) : nullptr; }

CanSend canSend(const void* storage, size_t lane) noexcept {
	return storage != nullptr ? at(storage).sendClass(lane) : CanSend {};
}

int voiceCost(const void* storage, size_t voice) noexcept {
	return storage != nullptr ? at(storage).voiceCost(voice) : 0;
}

std::vector<std::string> takeLoadNotes(void* storage) {
	std::vector<std::string> out;
	if (storage == nullptr) {
		return out;
	}
	for (size_t i = 0; i < kLaneCount; ++i) {
		rack::InnerChain* chain = at(storage).lane(i);
		if (chain == nullptr) {
			continue;
		}
		const std::string line = rack::loadReportLine(chain->takeLoadNotes(), std::string {});
		if (!line.empty()) {
			out.push_back(std::string("Lane ") + static_cast<char>('A' + static_cast<int>(i)) + ": " + line);
		}
	}
	return out;
}

int partsPerNote(const void* storage) noexcept {
	return storage != nullptr ? at(storage).partsPerNote() : 1;
}

long postTapForTest(const void* storage, size_t lane) noexcept {
	return storage != nullptr ? at(storage).tapped(lane) : 0;
}

void traceForTest(void* storage, size_t voice, fmx::Probe what, int index, std::vector<float>* out) {
	at(storage).traceVoice(voice, what, index, out);
}

const fmx::Voice* jointVoiceForTest(const void* storage, size_t voice) noexcept { return storage != nullptr ? at(storage).jointVoiceForTest(voice) : nullptr; }

std::vector<uint8_t> defaultBody(const device::Catalogue& catalogue) {
	std::vector<uint8_t> body;
	const device::AudioOps& ops = kAudioOps;
	void* storage = ::operator new(ops.stateBytes, std::align_val_t(ops.stateAlign));
	ops.construct(storage);
	kContainerOps.adopt(storage, catalogue);
	bool ok = true;
	// AN OSCILLATOR IN EVERY LANE, a sine in each: A is up, so the init patch sounds; B to D are at Level 0, there to be routed from (a slot that is out of the mix and reaches
	// nothing is not rendered). Every lane is an ordinary lane from there.
	for (size_t lane = 0; lane < kLaneCount && ok; ++lane) {
		rack::RackBridge* bridge = laneOf(storage, lane) != nullptr ? laneOf(storage, lane)->bridge() : nullptr;
		const DeviceInstanceId id = bridge != nullptr ? bridge->addDevice(fmsource::kTraits.tag) : kNoInstance;
		if (id == kNoInstance) {
			ok = false;
			break;
		}
		fmsource::Settings s;
		s.level = lane == 0 ? 1.0f : 0.0f;
		const fmsource::Row row = fmsource::rowOf(s);
		for (size_t i = 0; i < row.size(); ++i) {
			bridge->setField(id, i, row[i]);
		}
		bridge->drain();
	}
	if (ok) {
		kContainerOps.saveState(storage, device::ByteSink { &body, [](void* ctx, const uint8_t* data, size_t bytes) {
			                                                    auto& out = *static_cast<std::vector<uint8_t>*>(ctx);
			                                                    out.insert(out.end(), data, data + bytes);
		                                                    } });
	}
	ops.destruct(storage);
	::operator delete(storage, std::align_val_t(ops.stateAlign));
	return body;
}

const device::AudioOps kAudioOps {
    .stateBytes = sizeof(FmRack),
    .stateAlign = alignof(FmRack),
    .construct = [](void* storage) { new (storage) FmRack(); },
    .destruct = [](void* storage) { at(storage).~FmRack(); },
    .prepare = [](void* storage, double sampleRate, int maxFrames) { at(storage).prepare(sampleRate, maxFrames); },
    .reset = [](void* storage) { at(storage).forEachLane([](rack::InnerChain& c) { c.reset(); }); },
    .setFields =
        [](void* storage, const float* fields, size_t fieldsPresent) {
	        Row row {};
	        const size_t take = std::min(fieldsPresent, row.size());
	        for (size_t i = 0; i < take; ++i) {
		        row[i] = fields[i];
	        }
	        at(storage).state = stateOf(row, take);
        },
    // THE NOTE REACHES EVERY LANE (a keytracking device inside needs the pitch), as the holders before it forward it.
    .setNoteContext = [](void* storage, const device::NoteContext& note) { at(storage).forEachLane([&](rack::InnerChain& c) { c.setNoteContext(note); }); },
    .setTransportClock = [](void* storage, const device::TransportClock& clock) { at(storage).forEachLane([&](rack::InnerChain& c) { c.setTransportClock(clock); }); },
    // THE BUS STAGE: each lane's own bus pass (its modulators tick here, and its non-per-voice devices run), the sum added to the bus.
    .processStereo =
        [](void* storage, float* left, float* right, int frames) {
	        FmRack& h = at(storage);
	        if (!h.state.enabled) {
		        return;
	        }
	        h.busStage(left, right, frames);
        },
    // THE HOST'S SOURCES, INTO EVERY LANE: without them a lane takes a route from outside and never hears it.
    .setOuterSources = [](void* storage, const device::OuterSources& outer) { at(storage).forEachLane([&](rack::InnerChain& c) { c.setOuterSources(outer); }); },
    // THE HOST'S PER-VOICE STAGE: each lane that has devices running per voice takes the voice's channels (the pass-through model, `rack::InnerChain::processVoice`), and its sum is added to the voice.
    .beginPerVoiceBlock =
        [](void* storage) {
	        FmRack& h = at(storage);
	        bool any = false;
	        for (size_t i = 0; i < kLaneCount; ++i) {
		        h.perVoice[i] = h.state.enabled && h.lane(i) != nullptr && h.lane(i)->beginPerVoiceBlock();
		        h.slaveSources(i); // after the lane's drain, so a device adopted this block is slaved before it can render
		        any = any || h.perVoice[i];
	        }
	        h.refreshSendClasses();
	        h.refreshStacks();
	        h.beginSlotBuses();
	        return any;
        },
    .processVoice =
        [](void* storage, size_t voice, float* left, float* right, int frames, const device::NoteContext& note) {
	        FmRack& h = at(storage);
	        // THE FOUR SLOTS AS ONE VOICE, then each lane's own per-voice devices (their sources add nothing: the voice has them).
	        if (h.state.enabled) {
		        h.renderJoint(voice, left, right, frames, note);
	        }
	        for (size_t i = 0; i < kLaneCount; ++i) {
		        if (!h.perVoice[i] || h.splitLane_[i]) {
			        continue;
		        }
		        rack::InnerChain& c = *h.lane(i);
		        h.addLane(left, right, frames, [&](float* l, float* r, int n, int) { c.processVoice(voice, l, r, n, note); });
	        }
        },
    // THE GAIN THE HOST HEARD THE VOICE AT: the slot signals held for the bus join it at that gain.
    .voiceApplied =
        [](void* storage, size_t voice, const float* gains, int frames) {
	        FmRack& h = at(storage);
	        if (voice == h.pendVoice()) {
		        h.flushPending(gains, frames);
	        }
        },
    .windowedControls = {},
    .setFieldWindows = nullptr,
    // THE NOTE-ON, forwarded to the devices inside that run per voice.
    .resetVoice =
        [](void* storage, size_t voice) {
	        at(storage).noteOn(voice);
	        at(storage).forEachLane([&](rack::InnerChain& c) { c.engine().resetVoice(voice); });
        },
    // IT GENERATES, SO IT HOLDS SOUND WHILE ANY LANE DOES.
    .holdsTail =
        [](const void* storage) {
	        const FmRack& h = at(storage);
	        bool any = false;
	        for (size_t i = 0; i < kLaneCount; ++i) {
		        any = any || (h.lane(i) != nullptr && h.lane(i)->holdsTail());
	        }
	        return h.state.enabled && any;
        },
    // WIDTH NEEDS TWO EARS: the host renders the voices in stereo while it is up (and through the hangover after it).
    .wantsStereoVoices = [](void* storage) { return at(storage).wantsStereo(); },
    // **A ONE-SHOT SAMPLE IN A LANE HOLDS THE OUTER VOICE** past the key until it has run off and its tail has rung out (`fmx::Voice::sampleHolding`), as a device at the top would
    // (`RackEngine::voicePlaying`). LIFETIME: this keeps a released voice alive. AUDIO THREAD; reads only, allocates nothing. Not while the holder is switched off.
    .voicePlaying =
        [](const void* storage, size_t voice) {
	        const FmRack& h = at(storage);
	        return h.state.enabled && h.sampleHolding(voice);
        },
};

//--------------------------------------------------------------------------------------------------//
// THE NOTE ROAD. The storage is the audio road's, so construct and destruct here never build it.      //
//--------------------------------------------------------------------------------------------------//

const device::NoteOps kNoteOps {
    .stateBytes = sizeof(FmRack),
    .stateAlign = alignof(FmRack),
    .construct = [](void* storage) { new (storage) FmRack(); },
    .destruct = [](void* storage) { at(storage).~FmRack(); },
    .prepare = [](void*, double) {},
    .setFields = [](void*, const float*, size_t) {},
    .processNotes =
        [](void* storage, const device::NoteEvent* in, size_t inCount, device::NoteEvent* out, size_t outCapacity, size_t* outCount) {
	        at(storage).hearNotes(in, inCount);
	        const size_t n = std::min(inCount, outCapacity);
	        std::copy_n(in, n, out);
	        if (outCount != nullptr) {
		        *outCount = n;
	        }
        },
    .listensOnly = true,
    .active = [](const void* storage) { return at(storage).anyLaneHears(); },
};

//--------------------------------------------------------------------------------------------------//
// `device::ContainerOps` — ONE-LINE FORWARDS to the four lanes, as every holder of inner chains writes them. //
//--------------------------------------------------------------------------------------------------//

const device::ContainerOps kContainerOps {
    .adopt =
        [](void* storage, const device::Catalogue& catalogue) {
	        at(storage).forEachLane([&](rack::InnerChain& c) { c.adopt(catalogue); });
	        at(storage).prepareLanes();
        },
    // THE FOUR LANES IN ONE BODY — gap G2's framing, by stable lane id.
    .saveState =
        [](const void* storage, const device::ByteSink& sink) {
	        const auto lanes = const_cast<FmRack&>(at(storage)).bundle();
	        return rack::writeChainBundle(lanes, sink);
        },
    .loadState =
        [](void* storage, const uint8_t* data, size_t bytes) {
	        const auto lanes = at(storage).bundle();
	        return rack::readChainBundle(lanes, data, bytes);
        },
    .maxBodyBytes = rack::bundleMaxBytes(kLaneCount),
    .setOuterGate = [](void* storage, const device::OuterGate& gate) { at(storage).forEachLane([&](rack::InnerChain& c) { c.setOuterGate(gate); }); },
    .setHostSlots =
        [](void* storage, const device::HostSlotLink& link) {
	        uint8_t lane = 0;
	        at(storage).forEachLane([&](rack::InnerChain& c) {
		        device::HostSlotLink stamped = link;
		        stamped.lane = lane++;
		        c.setHostSlots(stamped);
	        });
        },
    // THE FOUR `RouteDrop`S MERGED INTO ONE (gap G7): counts add, the first pair is the first lane's that dropped anything.
    .service =
        [](void* storage) {
	        device::RouteDrop merged {};
	        at(storage).forEachLane([&](rack::InnerChain& c) {
		        const device::RouteDrop one = c.service();
		        if (one.count == 0) {
			        return;
		        }
		        if (merged.count == 0) {
			        merged.firstSource = one.firstSource;
			        merged.firstDestination = one.firstDestination;
		        }
		        merged.count += one.count;
	        });
	        return merged;
        },
    .setVoices = [](void* storage, size_t voices) { at(storage).setVoices(voices); },
    .forEachRouteFrom =
        [](const void* storage, device::Source outer, void* ctx, void (*fn)(void* ctx, device::Destination inner, float amount)) {
	        const_cast<FmRack&>(at(storage)).forEachLane([&](rack::InnerChain& c) { c.forEachRouteFrom(outer, ctx, fn); });
        },
    .routeAmountFrom =
        [](const void* storage, device::Source outer, device::Destination inner) {
	        const auto* c = const_cast<FmRack&>(at(storage)).laneHolding(inner.device);
	        return c != nullptr ? c->routeAmountFrom(outer, inner) : 0.0f;
        },
    .setRouteFrom =
        [](void* storage, device::Source outer, device::Destination inner, float amount) {
	        auto* c = at(storage).laneHolding(inner.device);
	        return c != nullptr && c->setRouteFrom(outer, inner, amount);
        },
    .routeTransferFrom =
        [](const void* storage, device::Source outer, device::Destination inner) {
	        const auto* c = const_cast<FmRack&>(at(storage)).laneHolding(inner.device);
	        return c != nullptr ? c->routeTransferFrom(outer, inner) : device::Transfer::Lin;
        },
    .setRouteTransferFrom =
        [](void* storage, device::Source outer, device::Destination inner, device::Transfer t) {
	        auto* c = at(storage).laneHolding(inner.device);
	        return c != nullptr && c->setRouteTransferFrom(outer, inner, t);
        },
    .nameDestination =
        [](const void* storage, device::Destination inner, char* out, size_t capacity) {
	        const auto* c = const_cast<FmRack&>(at(storage)).laneHolding(inner.device);
	        return c != nullptr ? c->nameDestination(inner, out, capacity) : size_t { 0 };
        },
    .applyState =
        [](void* storage, const uint8_t* data, size_t bytes) {
	        const auto lanes = at(storage).bundle();
	        return rack::applyChainBundle(lanes, data, bytes);
        },
    .voiceNote = [](void* storage, size_t voice, int32_t noteId, int16_t channel, int16_t key, int state) { at(storage).voiceNote(voice, noteId, channel, key, state); },
    // THE HOST'S LEAF ROADS (timers, descriptors, callbacks), to every lane; a timer or descriptor the outer host fires is offered to each until one takes it.
    .setLeafHost =
        [](void* storage, const device::LeafServices& above) {
	        at(storage).forEachLane([&](rack::InnerChain& c) { c.setLeafHost(above); });
	        return device::LeafEvents { storage,
		                                [](void* ctx, uint32_t timerId) {
		                                    bool taken = false;
		                                    at(ctx).forEachLane([&](rack::InnerChain& c) { taken = taken || c.onOuterTimer(timerId); });
		                                },
		                                [](void* ctx, int fd, uint32_t flags) {
		                                    bool taken = false;
		                                    at(ctx).forEachLane([&](rack::InnerChain& c) { taken = taken || c.onOuterFd(fd, flags); });
		                                } };
        },
};

} // namespace feathers::fx::fmrack