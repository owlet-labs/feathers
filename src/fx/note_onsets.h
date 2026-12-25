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

#pragma once

#include "device/registry.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

// **NOTE-ONS AS TRIGGERS, EACH ON ITS OWN SAMPLE** — for an effect that a played note fires (Marble Run drops a marble on
// one), not one that plays the note. Drum's road, cut down to the onsets: `processNotes` hands the block's events over
// (the device is a listener, so it passes them on untouched), the note-ons are queued, and the audio call reads which of
// them fall on each of its samples.
//
// WHERE A NOTE LANDS: `NoteEvent::timeSamples` is an offset in the host's control tick, and a host that cuts its blocks
// on the tick says where the call about to run starts in it (`NoteContext::tickPhase`), so a note lands at
// `timeSamples - tickPhase`. A host that says nothing is read as "from the start of this call". A note before this
// call's start was queued for a call that never ran (a parked device): it is dropped, not fired late. One past this
// call's end waits for the next, rebased onto its start where the host gave no phase. A full queue drops the later
// notes (an onset, never an off, so nothing sticks).

namespace feathers::fx {

class NoteOnsets {
public:
	static constexpr size_t kCapacity = 64;

	void reset() noexcept {
		queued_ = 0;
		head_ = 0;
		phase_ = -1;
		base_ = 0;
		known_ = false;
	}

	/// FROM `AudioOps::setNoteContext`: where the call about to run starts in its tick, or -1.
	void setTickPhase(int phase) noexcept { phase_ = phase; }

	/// FROM `NoteOps::processNotes`: the block's note-ons (velocity above 0), in the host's order.
	void queue(const device::NoteEvent* in, size_t count) noexcept {
		for (size_t i = 0; i < count; ++i) {
			const device::NoteEvent& e = in[i];
			if (e.kind == device::NoteEvent::Kind::On && e.velocity > 0.0 && queued_ < kCapacity) {
				queue_[queued_++] = e;
			}
		}
	}

	/// AT THE CALL's START: the phase is this call's alone, and what is stale is dropped.
	void begin() noexcept {
		known_ = phase_ >= 0;
		base_ = known_ ? phase_ : 0;
		phase_ = -1;
		head_ = 0;
		while (head_ < queued_ && static_cast<int64_t>(queue_[head_].timeSamples) < base_) {
			++head_;
			++staleDropped_;
		}
	}

	/// HOW MANY NOTE-ONS FALL ON SAMPLE `pos` of this call (consumed as they are counted).
	[[nodiscard]] int dueAt(int pos) noexcept {
		int n = 0;
		while (head_ < queued_ && static_cast<int64_t>(queue_[head_].timeSamples) - base_ <= pos) {
			lastKey_ = queue_[head_].key;
			++head_;
			++n;
		}
		return n;
	}
	/// THE KEY OF THE LAST NOTE-ON `dueAt` COUNTED, -1 before any — for a device that follows the played note (Wax's
	/// Pool, tracked).
	[[nodiscard]] int lastKey() const noexcept { return lastKey_; }

	/// AT THE CALL's END: what is left waits for the next one.
	void end(int frames) noexcept {
		size_t kept = 0;
		for (size_t i = head_; i < queued_; ++i) {
			device::NoteEvent e = queue_[i];
			if (!known_) {
				e.timeSamples -= std::min<uint32_t>(e.timeSamples, static_cast<uint32_t>(frames));
			}
			queue_[kept++] = e;
		}
		queued_ = kept;
		head_ = 0;
	}

	[[nodiscard]] size_t queuedForTest() const noexcept { return queued_; }
	[[nodiscard]] uint64_t staleDroppedForTest() const noexcept { return staleDropped_; }

private:
	std::array<device::NoteEvent, kCapacity> queue_ {};
	size_t queued_ = 0;
	size_t head_ = 0;
	int phase_ = -1;
	int base_ = 0;
	bool known_ = false;
	int lastKey_ = -1;
	uint64_t staleDropped_ = 0;
};

} // namespace feathers::fx
