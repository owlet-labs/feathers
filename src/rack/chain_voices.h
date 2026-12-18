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
/// **A VOICE IS GATED BY ITS OWN AMPLITUDE EDGE**, the Synth's de-click: it rises over `kAttackSeconds` at its note's start
/// and falls over `kReleaseSeconds` at its release; a steal or a choke hands the manager the voice at once and fades it over
/// `kFadeSeconds` on a slot of its own (the spares), so the note taking its place is never handed a voice still sounding.
/// The edge is linear, applied per sample to what the voice stage made before it joins the bus (`gains`).
///
/// **A VOICE OUTLIVES ITS NOTE WHILE SOMETHING SHAPING IT STILL PLAYS** (the `Tail`): when per-voice modulation reaches the voice
/// stage, a released voice keeps its full edge while any per-note modulator in the chain or its lane still has something to play
/// for its note (`ModOps::notePlaying`: an envelope's release still running), at most `kTailCapSeconds`; then its edge falls over
/// `kReleaseSeconds`. Decided by the output too: a tail whose stage has put out `kSilentSamples` of exact zero in a row is freed at
/// once (it adds nothing, so its edge has nothing to fade). With no per-voice modulation in the stage a release is the 2 ms edge.
///
/// **A VOICE IS FREED WHEN ITS EDGE REACHES EXACT ZERO** (`reap`), decided by the output: what the voice adds to the bus is its
/// stage's output times its edge, so from that sample on it adds exactly nothing, whatever a device inside it still holds.
/// Waiting for the devices' own silence instead would keep an ungated Oscillator's voice for ever. A freed voice is not run.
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
	/// THE EDGE: 2 ms each way, the Synth's own (`kVoiceEdgeSeconds`, `kStealFadeSeconds`), so a voice starts and ends in
	/// this chain as it does in the Synth's lane. Long enough that a full-scale sine moves by at most 1/96 of its peak per
	/// sample from the edge at 48 kHz; short enough to be a de-click, not a shape (a shape is a Poly envelope's job).
	static constexpr double kAttackSeconds = 0.002;
	static constexpr double kReleaseSeconds = 0.002;
	static constexpr double kFadeSeconds = 0.002;
	/// THE LONGEST A RELEASED VOICE WAITS ON WHAT SHAPES IT: the longest stage an envelope offers (10 s) and 2 s more for its
	/// smoothing to arrive. A voice that reaches it falls over its edge like any release.
	static constexpr double kTailCapSeconds = 12.0;
	/// EXACT SILENCE THIS LONG FROM A TAIL'S STAGE FREES IT: one control tick.
	static constexpr int kSilentSamples = 64;

	/// Where a voice is in its life. `Fading` is a steal's or a choke's: the manager no longer counts it.
	enum class Stage : uint8_t { Idle, Attack, Held, Tail, Release, Fading };

	/// ONE SLOT OF THE POOL. The manager holds pointers to these, so the pool never moves.
	struct Voice {
		uint8_t slot = 0;
		Stage stage = Stage::Idle;
		/// Whether it is not Idle: it is run, and it adds to the sum.
		bool sounding = false;
		/// Whether its note is held: the gate a per-voice device is handed.
		bool gated = false;
		/// Whether the manager still counts it (told at its end).
		bool managed = false;
		/// Set when the slot takes a note; the engine resets the slot's instances and clears it (`takeStarted`).
		bool started = false;
		/// The edge, 0..1, as of its last sample.
		float gain = 0.0f;
		int32_t noteId = -1;
		int16_t channel = -1;
		int16_t key = -1;
		float velocity = 0.0f;
		float tuning = 0.0f;
		/// Which note-on started it, counted from 1 (0: never sounded).
		uint64_t serial = 0;
		/// SAMPLES SPENT IN THE TAIL, and the run of exact zeros its stage has put out up to its last sample.
		uint64_t tailAge = 0;
		uint32_t zeroRun = 0;
		/// A DEVICE STILL PLAYS ITS TAIL (`holdTail`): an edge the release caught in its rise goes on rising to 1.
		bool tailRises = false;
	};

	ChainVoices();
	~ChainVoices();
	ChainVoices(const ChainVoices&) = delete;
	ChainVoices& operator=(const ChainVoices&) = delete;

	/// THE EDGE'S LENGTHS AT THIS RATE. MESSAGE THREAD, no block running (an activate); every voice ends.
	void prepare(double sampleRate) noexcept;
	/// ONE EVENT AS IT LEFT THE NOTE CHAIN: an On starts a voice (stealing the oldest over the limit), an Off releases the
	/// voices it names (wildcards included), a Choke fades them, a tuning Expression retunes them.
	void apply(const device::NoteEvent& e) noexcept;
	/// EVERY VOICE ENDS NOW, with no fade (a reset, an activate: what follows does not continue the sound).
	void allSoundsOff() noexcept;
	/// How many notes may sound at once, 1..kMaxVoices. Lowering it steals at once.
	void setLimit(int limit) noexcept;
	[[nodiscard]] int limit() const noexcept { return limit_; }

	/// **THE NEXT `n` SAMPLES OF SLOT `slot`'S EDGE**, into `out` (or only advanced, `out` null), the voice moved on by them.
	void gains(size_t slot, float* out, int n) noexcept;
	/// THE VOICES WHOSE EDGE HAS REACHED EXACT ZERO ARE FREED (the manager told, for one it still counts).
	void reap() noexcept;
	/// WHETHER A RELEASE FROM NOW WAITS IN THE TAIL (per-voice modulation reaches the stage). False also sends every tail to its
	/// release edge: nothing shapes it any more.
	void setTails(bool tails) noexcept;
	/// SLOT `slot`'S TAIL HAS NOTHING LEFT SHAPING IT: its edge falls from here. Nothing for a voice not in its tail.
	void endTail(size_t slot) noexcept;
	/// SLOT `slot`'S TAIL IS STILL BEING PLAYED BY A DEVICE OF ITS OWN (`AudioOps::voicePlaying`, a one-shot sample): its age goes back
	/// to zero, so `kTailCapSeconds` (the bound on what an envelope can still shape) never cuts a sound the device ends by itself,
	/// and an edge the release caught in its rise finishes rising. Nothing for a voice not in its tail.
	void holdTail(size_t slot) noexcept;
	/// WHAT SLOT `slot`'S STAGE PUT OUT OVER ITS LAST `n` SAMPLES: `trailingZeros` of them exact zero at the end (`n` all).
	/// A tail that has been exactly silent `kSilentSamples` in a row is freed.
	void heard(size_t slot, int n, int trailingZeros) noexcept;

	[[nodiscard]] const Voice& voice(size_t slot) const noexcept { return pool_[slot]; }
	/// WHETHER SLOT `slot` TOOK A NOTE SINCE THE LAST ASK, cleared by asking.
	[[nodiscard]] bool takeStarted(size_t slot) noexcept;
	/// THE NOTE A SOUNDING VOICE IS HANDED: its key and its tuning expression, gated while its note is held.
	[[nodiscard]] device::NoteContext noteOf(size_t slot) const noexcept;
	[[nodiscard]] size_t soundingCount() const noexcept;
	/// The edge's lengths in samples at the prepared rate.
	[[nodiscard]] int attackSamples() const noexcept { return attack_; }
	[[nodiscard]] int releaseSamples() const noexcept { return release_; }
	[[nodiscard]] int fadeSamples() const noexcept { return fade_; }

	/// TEST ONLY: voices taken from a note by a newer one (a steal, or the limit lowered).
	[[nodiscard]] uint64_t stealsForTest() const noexcept { return steals_; }

	struct Impl;

private:
	friend struct Impl;
	Voice* claimFree() noexcept;
	/// The manager is told the voice is gone (once), while it still names its note.
	void tellEnded(Voice& v) noexcept;
	/// A steal or a choke: told now, faded on its own slot.
	void fadeOut(Voice& v) noexcept;
	void free(Voice& v) noexcept;

	std::array<Voice, kSlots> pool_ {};
	std::unique_ptr<Impl> impl_;
	uint64_t serial_ = 0;
	uint64_t steals_ = 0;
	int limit_ = kDefaultLimit;
	int attack_ = 96;
	int release_ = 96;
	int fade_ = 96;
	uint64_t tailCap_ = 576000;
	bool tails_ = false;
};

} // namespace feathers::rack
