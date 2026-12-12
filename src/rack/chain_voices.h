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

#pragma once

#include "device/registry.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>

namespace feathers::rack {

/// **THE VOICES OF A CHAIN THAT OWNS NO SYNTH** — which note each voice slot holds, decided by sst-voicemanager on the
/// Synth's numbers: at most `kMaxVoices` notes at once, `kDefaultLimit` of them by default, the oldest stolen when a note
/// arrives over the limit, and `kStealSpares` slots beyond the limit, so the pool is `kSlots`.
///
/// IT HEARS THE NOTES THAT LEFT THE NOTE CHAIN, piece by piece (`RackEngine`'s voiced road), never the host's events:
/// a note device ahead of the voices (an Arp) decides what plays, exactly as the Synth's lane does before its manager.
/// It hears them whether or not a voice stage exists this piece, so a chord held while an Oscillator's Poly goes on
/// already has its voices.
///
/// A VOICE ENDS AT ITS NOTE'S END: a release, a steal or a choke frees it at that sample. There is no release fade yet;
/// the spares are sized for one.
///
/// CONSTRUCTED ON THE MESSAGE THREAD (the manager allocates there); every other call is AUDIO THREAD and allocates nothing.
class ChainVoices {
public:
	static constexpr size_t kMaxVoices = 16;
	static constexpr size_t kStealSpares = 4;
	static constexpr size_t kSlots = kMaxVoices + kStealSpares;
	static constexpr int kDefaultLimit = 8;
	/// CLAP's tuning expression id: a key's bend in semitones, folded into its voice's pitch.
	static constexpr int32_t kTuningExpression = 2;

	/// ONE SLOT OF THE POOL. The manager holds pointers to these, so the pool never moves.
	struct Voice {
		uint8_t slot = 0;
		bool sounding = false;
		bool gated = false;
		/// Set when the slot takes a note; the engine resets the slot's instances and clears it (`takeStarted`).
		bool started = false;
		/// Released by the manager inside the call that is running; freed when it returns.
		bool ending = false;
		int32_t noteId = -1;
		int16_t channel = -1;
		int16_t key = -1;
		float velocity = 0.0f;
		float tuning = 0.0f;
		/// Which note-on started it, counted from 1 (0: never sounded).
		uint64_t serial = 0;
	};

	ChainVoices();
	~ChainVoices();
	ChainVoices(const ChainVoices&) = delete;
	ChainVoices& operator=(const ChainVoices&) = delete;

	/// ONE EVENT AS IT LEFT THE NOTE CHAIN: an On starts a voice (stealing the oldest over the limit), an Off releases the
	/// voices it names (wildcards included), a Choke ends them, a tuning Expression retunes them.
	void apply(const device::NoteEvent& e) noexcept;
	/// EVERY VOICE ENDS NOW (a reset, an activate).
	void allSoundsOff() noexcept;
	/// How many notes may sound at once, 1..kMaxVoices. Lowering it steals at once.
	void setLimit(int limit) noexcept;
	[[nodiscard]] int limit() const noexcept { return limit_; }

	[[nodiscard]] const Voice& voice(size_t slot) const noexcept { return pool_[slot]; }
	/// WHETHER SLOT `slot` TOOK A NOTE SINCE THE LAST ASK, cleared by asking.
	[[nodiscard]] bool takeStarted(size_t slot) noexcept;
	/// THE NOTE A SOUNDING VOICE IS HANDED: its key and its tuning expression, gated while its note is held.
	[[nodiscard]] device::NoteContext noteOf(size_t slot) const noexcept;
	[[nodiscard]] size_t soundingCount() const noexcept;

	/// TEST ONLY: voices taken from a note by a newer one.
	[[nodiscard]] uint64_t stealsForTest() const noexcept { return steals_; }

	struct Impl;

private:
	friend struct Impl;
	Voice* claimFree() noexcept;
	void end(Voice& v) noexcept;
	void finishEnding() noexcept;

	std::array<Voice, kSlots> pool_ {};
	std::unique_ptr<Impl> impl_;
	uint64_t serial_ = 0;
	uint64_t steals_ = 0;
	int limit_ = kDefaultLimit;
};

} // namespace feathers::rack
