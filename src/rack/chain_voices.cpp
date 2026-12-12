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

#include "rack/chain_voices.h"

#include "sst/voicemanager/voicemanager.h"

#include <algorithm>
#include <cmath>
#include <functional>

namespace feathers::rack {

namespace {

constexpr int16_t kPort = 0;
constexpr uint64_t kGroup = 0;

bool playableChannel(int16_t c) noexcept { return c >= 0 && c < 16; }
bool playableKey(int16_t k) noexcept { return k >= 0 && k < 128; }

/// WHETHER `v` IS ONE OF THE NOTES AN EVENT NAMES, CLAP's wildcards (-1) included.
bool names(const ChainVoices::Voice& v, const device::NoteEvent& e) noexcept {
	return (e.noteId == -1 || v.noteId == e.noteId) && (e.channel < 0 || v.channel == e.channel)
	       && (e.key < 0 || v.key == e.key);
}

} // namespace

struct ChainVoices::Impl {
	struct Cfg {
		using voice_t = ChainVoices::Voice;
		static constexpr size_t maxVoiceCount = ChainVoices::kMaxVoices;
	};

	/// THE MANAGER'S VOICE-LEVEL HALF. Called from inside a note event, on the audio thread.
	struct Responder {
		Impl* impl = nullptr;

		void setVoiceEndCallback(std::function<void(Voice*)> callback) { impl->ended = std::move(callback); }
		int32_t beginVoiceCreationTransaction(typename sst::voicemanager::VoiceBeginBufferEntry<Cfg>::buffer_t& buffer,
		                                      uint16_t, uint16_t, uint16_t, int32_t, float) {
			buffer[0].polyphonyGroup = kGroup; // one voice per note
			return 1;
		}
		int32_t initializeMultipleVoices(int32_t voices,
		                                 const typename sst::voicemanager::VoiceInitInstructionsEntry<Cfg>::buffer_t& instructions,
		                                 typename sst::voicemanager::VoiceInitBufferEntry<Cfg>::buffer_t& working, uint16_t,
		                                 uint16_t channel, uint16_t key, int32_t noteId, float velocity, float) {
			int32_t created = 0;
			for (int32_t i = 0; i < voices; ++i) {
				const auto index = static_cast<size_t>(i);
				working[index].voice = nullptr;
				if (instructions[index].instruction
				    == sst::voicemanager::VoiceInitInstructionsEntry<Cfg>::Instruction::SKIP) {
					continue;
				}
				Voice* v = impl->owner->claimFree();
				if (v == nullptr) {
					continue; // every slot busy, spares included: the note does not sound
				}
				v->sounding = true;
				v->gated = true;
				v->started = true;
				v->ending = false;
				v->noteId = noteId;
				v->channel = static_cast<int16_t>(channel);
				v->key = static_cast<int16_t>(key);
				v->velocity = velocity;
				v->tuning = 0.0f;
				v->serial = ++impl->owner->serial_;
				working[index].voice = v;
				++created;
			}
			return created;
		}
		void endVoiceCreationTransaction(uint16_t, uint16_t, uint16_t, int32_t, float) {}
		/// A STEAL OR A CUT: the voice ends here, and the manager is told at once so it does not count it.
		void terminateVoice(Voice* v) {
			if (v != nullptr && v->sounding) {
				++impl->owner->steals_;
				impl->owner->end(*v);
			}
		}
		/// A RELEASE: freed once the manager's call returns (`finishEnding`), so it is never told inside its own walk.
		void releaseVoice(Voice* v, float) {
			if (v != nullptr && v->sounding) {
				v->gated = false;
				v->ending = true;
			}
		}
		void retriggerVoiceWithNewNoteID(Voice* v, int32_t noteId, float) {
			if (v != nullptr) {
				v->noteId = noteId;
				v->gated = true;
				v->ending = false;
			}
		}
		void moveVoice(Voice* v, uint16_t, uint16_t channel, uint16_t key, float) {
			if (v != nullptr) {
				v->channel = static_cast<int16_t>(channel);
				v->key = static_cast<int16_t>(key);
			}
		}
		void moveAndRetriggerVoice(Voice* v, uint16_t port, uint16_t channel, uint16_t key, float velocity) {
			moveVoice(v, port, channel, key, velocity);
			if (v != nullptr) {
				v->gated = true;
				v->ending = false;
				v->started = true;
			}
		}
		void discardHostVoice(int32_t) {}
		void setNoteExpression(Voice*, int32_t, double) {}
		void setVoicePolyphonicParameterModulation(Voice*, uint32_t, double) {}
		void setVoiceMonophonicParameterModulation(Voice*, uint32_t, double) {}
		void setPolyphonicAftertouch(Voice*, int8_t) {}
		void setVoiceMIDIMPEChannelPitchBend(Voice*, uint16_t) {}
		void setVoiceMIDIMPEChannelPressure(Voice*, int8_t) {}
		void setVoiceMIDIMPETimbre(Voice*, int8_t) {}
	};
	struct MonoResponder {
		void setMIDIPitchBend(int16_t, int16_t) {}
		void setMIDI1CC(int16_t, int16_t, int8_t) {}
		void setMIDIChannelPressure(int16_t, int16_t) {}
	};
	using Manager = sst::voicemanager::VoiceManager<Cfg, Responder, MonoResponder>;

	explicit Impl(ChainVoices* o) : owner(o) {
		responder.impl = this;
		manager = std::make_unique<Manager>(responder, mono);
		manager->guaranteePort(kPort);
		manager->guaranteeGroup(kGroup);
		manager->setPlaymode(kGroup, Manager::PlayMode::POLY_VOICES);
		manager->setStealingPriorityMode(kGroup, Manager::StealingPriorityMode::OLDEST);
		manager->setPolyphonyGroupVoiceLimit(kGroup, kDefaultLimit);
	}

	ChainVoices* owner = nullptr;
	Responder responder {};
	MonoResponder mono {};
	std::function<void(Voice*)> ended;
	std::unique_ptr<Manager> manager;
};

ChainVoices::ChainVoices() {
	for (size_t i = 0; i < pool_.size(); ++i) {
		pool_[i].slot = static_cast<uint8_t>(i);
	}
	impl_ = std::make_unique<Impl>(this);
}

ChainVoices::~ChainVoices() = default;

ChainVoices::Voice* ChainVoices::claimFree() noexcept {
	for (Voice& v : pool_) {
		if (!v.sounding) {
			return &v;
		}
	}
	return nullptr;
}

void ChainVoices::end(Voice& v) noexcept {
	// THE MANAGER IS TOLD FIRST, while the voice still names its note; then the slot is free.
	if (impl_->ended) {
		impl_->ended(&v);
	}
	v.sounding = false;
	v.gated = false;
	v.ending = false;
	v.noteId = -1;
}

void ChainVoices::finishEnding() noexcept {
	for (Voice& v : pool_) {
		if (v.sounding && v.ending) {
			end(v);
		}
	}
}

void ChainVoices::apply(const device::NoteEvent& e) noexcept {
	Impl& m = *impl_;
	switch (e.kind) {
	case device::NoteEvent::Kind::On:
		if (e.velocity > 0.0 && playableChannel(e.channel) && playableKey(e.key)) {
			m.manager->processNoteOnEvent(kPort, e.channel, e.key, e.noteId, static_cast<float>(e.velocity), 0.0f);
			break;
		}
		if (e.velocity > 0.0) {
			break; // a wildcard or out-of-range key starts nothing
		}
		[[fallthrough]]; // a note-on of velocity zero is an off
	case device::NoteEvent::Kind::Off:
		if (playableChannel(e.channel) && playableKey(e.key)) {
			m.manager->processNoteOffEvent(kPort, e.channel, e.key, e.noteId, static_cast<float>(e.velocity));
			break;
		}
		// A WILDCARD OFF, which CLAP allows: every voice it names, each by the channel and key it plays, so the manager
		// only ever sees concrete ones.
		for (Voice& v : pool_) {
			if (v.sounding && v.gated && names(v, e)) {
				m.manager->processNoteOffEvent(kPort, v.channel, v.key, v.noteId, static_cast<float>(e.velocity));
			}
		}
		break;
	case device::NoteEvent::Kind::Choke:
		// THE MANAGER HAS NO CHOKE: the voices it names end here, the manager told as for a steal.
		for (Voice& v : pool_) {
			if (v.sounding && names(v, e)) {
				end(v);
			}
		}
		break;
	case device::NoteEvent::Kind::Expression:
		if (e.expressionId == kTuningExpression && std::isfinite(e.expressionValue)) {
			for (Voice& v : pool_) {
				if (v.sounding && names(v, e)) {
					v.tuning = static_cast<float>(e.expressionValue);
				}
			}
		}
		break;
	}
	finishEnding();
}

void ChainVoices::allSoundsOff() noexcept {
	for (Voice& v : pool_) {
		if (v.sounding) {
			end(v);
		}
		v.started = false;
	}
}

void ChainVoices::setLimit(int limit) noexcept {
	limit_ = std::clamp(limit, 1, static_cast<int>(kMaxVoices));
	impl_->manager->setPolyphonyGroupVoiceLimit(kGroup, limit_);
	finishEnding();
}

bool ChainVoices::takeStarted(size_t slot) noexcept {
	if (slot >= pool_.size() || !pool_[slot].started) {
		return false;
	}
	pool_[slot].started = false;
	return true;
}

device::NoteContext ChainVoices::noteOf(size_t slot) const noexcept {
	device::NoteContext note;
	if (slot < pool_.size()) {
		const Voice& v = pool_[slot];
		note.pitchSemitones = static_cast<float>(v.key) + v.tuning;
		note.gate = v.gated;
	}
	return note;
}

size_t ChainVoices::soundingCount() const noexcept {
	return static_cast<size_t>(std::count_if(pool_.begin(), pool_.end(), [](const Voice& v) { return v.sounding; }));
}

} // namespace feathers::rack
