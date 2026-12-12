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

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

// A BOUNDED QUEUE FOR MANY PRODUCER THREADS AND ONE CONSUMER (Vyukov's per-slot sequence numbers): `push` is lock-free and never allocates, from any thread; `pop` is for the one consumer.
// It carries what a hosted plugin's own threads do to their host (a VST3 controller tells its `IComponentHandler` from whichever thread its editor runs on) to the audio thread, which drains it each block.
// A full queue refuses a push (the caller drops the edit, as a full parameter queue is dropped); an empty one refuses a pop. `N` is a power of two.

namespace feathers::hosting {

template <class T, size_t N>
class MpscRing {
	static_assert(N >= 2 && (N & (N - 1)) == 0, "a power of two");

public:
	MpscRing() {
		for (size_t i = 0; i < N; ++i) {
			slots_[i].sequence.store(i, std::memory_order_relaxed);
		}
	}

	/// ANY THREAD. False when the queue is full.
	bool push(const T& value) noexcept {
		size_t pos = head_.load(std::memory_order_relaxed);
		for (;;) {
			Slot& slot = slots_[pos & (N - 1)];
			const size_t seq = slot.sequence.load(std::memory_order_acquire);
			const auto diff = static_cast<std::intptr_t>(seq) - static_cast<std::intptr_t>(pos);
			if (diff == 0) {
				if (head_.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed)) {
					slot.value = value;
					slot.sequence.store(pos + 1, std::memory_order_release);
					return true;
				}
			} else if (diff < 0) {
				return false; // the slot a lap behind is still unread: full
			} else {
				pos = head_.load(std::memory_order_relaxed);
			}
		}
	}

	/// THE ONE CONSUMER. False when nothing has been published.
	bool pop(T& out) noexcept {
		Slot& slot = slots_[tail_ & (N - 1)];
		const size_t seq = slot.sequence.load(std::memory_order_acquire);
		if (static_cast<std::intptr_t>(seq) - static_cast<std::intptr_t>(tail_ + 1) < 0) {
			return false;
		}
		out = slot.value;
		slot.sequence.store(tail_ + N, std::memory_order_release);
		++tail_;
		return true;
	}

private:
	struct Slot {
		std::atomic<size_t> sequence {0};
		T value {};
	};
	std::array<Slot, N> slots_ {};
	std::atomic<size_t> head_ {0};
	size_t tail_ = 0; // the consumer's alone
};

} // namespace feathers::hosting
