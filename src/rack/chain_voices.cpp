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
				v->stage = ChainVoices::Stage::Attack;
				v->sounding = true;
				v->gated = true;
				v->managed = true;
				v->started = true;
				v->gain = 0.0f;
				v->tailAge = 0;
				v->zeroRun = 0;
				v->tailRises = false;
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
		/// A STEAL OR A CUT: the manager is told at once, so it does not count the voice against the note taking its place,
		/// and the voice fades on its own slot (`kFadeSeconds`).
		void terminateVoice(Voice* v) {
			if (v != nullptr && v->managed) {
				++impl->owner->steals_;
				impl->owner->fadeOut(*v);
			}
		}
		/// A RELEASE: the edge falls over `kReleaseSeconds`; the manager is told when it reaches zero (`reap`).
		void releaseVoice(Voice* v, float) {
			if (v != nullptr && v->managed && v->stage != ChainVoices::Stage::Release && v->stage != ChainVoices::Stage::Tail) {
				v->gated = false;
				v->tailAge = 0;
				v->zeroRun = 0;
				v->stage = impl->owner->tails_ ? ChainVoices::Stage::Tail : ChainVoices::Stage::Release;
			}
		}
		void retriggerVoiceWithNewNoteID(Voice* v, int32_t noteId, float) {
			if (v != nullptr && v->managed) {
				v->noteId = noteId;
				v->gated = true;
				v->stage = ChainVoices::Stage::Attack; // from where its edge stands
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
			if (v != nullptr && v->managed) {
				v->gated = true;
				v->stage = ChainVoices::Stage::Attack;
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
	// AN IDLE SLOT ONLY: a fading one still sounds the note it was taken from.
	for (Voice& v : pool_) {
		if (v.stage == Stage::Idle) {
			return &v;
		}
	}
	return nullptr;
}

void ChainVoices::tellEnded(Voice& v) noexcept {
	if (v.managed) {
		v.managed = false;
		if (impl_->ended) {
			impl_->ended(&v);
		}
	}
}

void ChainVoices::fadeOut(Voice& v) noexcept {
	tellEnded(v);
	v.gated = false;
	v.noteId = -1;
	v.stage = Stage::Fading;
}

void ChainVoices::free(Voice& v) noexcept {
	tellEnded(v);
	v.stage = Stage::Idle;
	v.sounding = false;
	v.gated = false;
	v.gain = 0.0f;
	v.noteId = -1;
}

void ChainVoices::prepare(double sampleRate) noexcept {
	const auto samples = [&](double seconds) { return std::max(1, static_cast<int>(std::lround(seconds * std::max(sampleRate, 1.0)))); };
	attack_ = samples(kAttackSeconds);
	release_ = samples(kReleaseSeconds);
	fade_ = samples(kFadeSeconds);
	tailCap_ = static_cast<uint64_t>(std::llround(kTailCapSeconds * std::max(sampleRate, 1.0)));
	allSoundsOff();
}

void ChainVoices::gains(size_t slot, float* out, int n) noexcept {
	Voice& v = pool_[slot];
	int i = 0;
	while (i < n) {
		switch (v.stage) {
		case Stage::Held:
			if (out != nullptr) {
				std::fill(out + i, out + n, 1.0f);
			}
			return;
		case Stage::Tail: {
			// A TAIL A DEVICE STILL PLAYS FINISHES ITS ATTACK (`holdTail`): a note shorter than the edge's rise is heard at full
			// level, as the device's own sound is, not at wherever the key left the rise.
			if (v.tailRises && v.gain < 1.0f) {
				const float step = 1.0f / static_cast<float>(attack_);
				while (i < n && v.gain < 1.0f) {
					v.gain = std::min(1.0f, v.gain + step);
					if (out != nullptr) {
						out[i] = v.gain;
					}
					++i;
				}
				break;
			}
			// THE EDGE HOLDS WHERE IT STANDS (1, or where a release in the attack caught it) until the tail ends or reaches its cap.
			const uint64_t left = v.tailAge < tailCap_ ? tailCap_ - v.tailAge : 0;
			const int hold = static_cast<int>(std::min<uint64_t>(left, static_cast<uint64_t>(n - i)));
			if (out != nullptr) {
				std::fill(out + i, out + i + hold, v.gain);
			}
			v.tailAge += static_cast<uint64_t>(hold);
			i += hold;
			if (v.tailAge >= tailCap_) {
				v.stage = Stage::Release;
			}
			break;
		}
		case Stage::Idle:
			if (out != nullptr) {
				std::fill(out + i, out + n, 0.0f);
			}
			return;
		case Stage::Attack: {
			const float step = 1.0f / static_cast<float>(attack_);
			for (; i < n && v.stage == Stage::Attack; ++i) {
				v.gain += step;
				if (v.gain >= 1.0f) {
					v.gain = 1.0f;
					v.stage = Stage::Held;
				}
				if (out != nullptr) {
					out[i] = v.gain;
				}
			}
			break;
		}
		case Stage::Release:
		case Stage::Fading: {
			// FROM WHERE THE EDGE STANDS, AT THE STAGE'S OWN SLOPE, TO EXACT ZERO, where it stays until `reap` frees it.
			const float step = 1.0f / static_cast<float>(v.stage == Stage::Release ? release_ : fade_);
			for (; i < n; ++i) {
				v.gain = std::max(0.0f, v.gain - step);
				if (out != nullptr) {
					out[i] = v.gain;
				}
			}
			return;
		}
		}
	}
}

void ChainVoices::setTails(bool tails) noexcept {
	tails_ = tails;
	if (!tails) {
		for (Voice& v : pool_) {
			if (v.stage == Stage::Tail) {
				v.stage = Stage::Release;
			}
		}
	}
}

void ChainVoices::endTail(size_t slot) noexcept {
	if (slot < pool_.size() && pool_[slot].stage == Stage::Tail) {
		pool_[slot].stage = Stage::Release;
	}
}

void ChainVoices::holdTail(size_t slot) noexcept {
	if (slot < pool_.size() && pool_[slot].stage == Stage::Tail) {
		pool_[slot].tailAge = 0;
		pool_[slot].tailRises = true;
	}
}

void ChainVoices::heard(size_t slot, int n, int trailingZeros) noexcept {
	if (slot >= pool_.size() || n <= 0) {
		return;
	}
	Voice& v = pool_[slot];
	v.zeroRun = trailingZeros >= n ? v.zeroRun + static_cast<uint32_t>(n) : static_cast<uint32_t>(trailingZeros);
	if (v.stage == Stage::Tail && v.zeroRun >= static_cast<uint32_t>(kSilentSamples)) {
		v.gain = 0.0f; // its stage adds exact silence: nothing to fade, so it is freed at the reap
		v.stage = Stage::Release;
	}
}

void ChainVoices::reap() noexcept {
	for (Voice& v : pool_) {
		if ((v.stage == Stage::Release || v.stage == Stage::Fading) && v.gain == 0.0f) {
			free(v);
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
			if (v.managed && v.gated && names(v, e)) {
				m.manager->processNoteOffEvent(kPort, v.channel, v.key, v.noteId, static_cast<float>(e.velocity));
			}
		}
		break;
	case device::NoteEvent::Kind::Choke:
		// THE MANAGER HAS NO CHOKE: the voices it names fade as a steal does, the manager told at once.
		for (Voice& v : pool_) {
			if (v.managed && names(v, e)) {
				fadeOut(v);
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
	case device::NoteEvent::Kind::Midi:
		break; // a controller starts, ends and retunes no voice
	}
}

void ChainVoices::allSoundsOff() noexcept {
	for (Voice& v : pool_) {
		if (v.sounding) {
			free(v);
		}
		v.started = false;
	}
}

void ChainVoices::setLimit(int limit) noexcept {
	limit_ = std::clamp(limit, 1, static_cast<int>(kMaxVoices));
	impl_->manager->setPolyphonyGroupVoiceLimit(kGroup, limit_);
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
