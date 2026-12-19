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

#include "fx/sampler/sample_file.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

// THE SAMPLE, AS THE AUDIO THREAD READS IT, AND HOW IT GETS THERE.
//
// **ONE `SampleData` PER LOADED FILE, IMMUTABLE ONCE POSTED.** Built on the message thread from a decoded file: each
// channel at the file's own rate, padded with zeros on both sides so a read never checks a bound, plus the octave
// levels a pitched-up read uses (each a 2:1 half-band decimation of the one before, so a read an octave or more up
// takes its samples from a level whose content already fits under the output's Nyquist). Its `serial` is stamped when
// it is built, from a process-wide counter, and is the identity a voice keys on: a pointer is not an identity under a
// reused allocation.
//
// **WHO OWNS WHAT, AND WHEN IT IS FREED** (the user wavetable's pattern, `wavetable::UserSlot`). The device's BUS
// instance holds a `SampleSlot`. The message thread posts a `SampleData` into `pending_` by an atomic exchange; the
// audio thread, at the drain (`adopt`, before any voice renders in the block), moves it into `running_` and parks the
// one it replaced in `retired_`. Voices read `running()` at the same drain (`AudioOps::pullHandBlocks`), so after the
// drain that parked a `SampleData` nobody reads it. The message thread frees what is parked at its next post or
// `collect`. The audio thread never allocates or frees.

namespace feathers::fx::sampler {

/// THE ZERO SAMPLES ON EACH SIDE OF EVERY CHANNEL: at least half the longest read kernel.
inline constexpr size_t kPad = 32;
/// THE MOST OCTAVE LEVELS BELOW THE FILE: a read up to 2^kMaxLevels times the file's rate is alias-free; beyond, the
/// top level is read and what lies over the Nyquist folds.
inline constexpr int kMaxLevels = 6;

struct SampleLevel {
	/// `frames` samples per channel at `kPad` .. `kPad + frames`, zeros outside. `ch[1]` is empty for mono.
	std::array<std::vector<float>, 2> ch;
	size_t frames = 0;
};

/// THE AUDIO ITSELF, immutable once built, and shared: two loads of one unchanged file (a rebuild of the chain, the same
/// file in two devices) share one copy (`cachedBuffers`). Freed on the message thread with its last `SampleData`.
struct SampleBuffers {
	double rate = 48000.0;
	unsigned channels = 1;
	size_t frames = 0;
	/// levels[0] is the file; levels[k] is it at rate / 2^k.
	std::vector<SampleLevel> levels;
	/// THE CARD'S PICTURE: peak magnitude per bucket over `frames` (max of the channels), `kPeakBuckets` of them.
	std::vector<float> peaks;
	/// THE FILE'S LARGEST MAGNITUDE over every frame and channel, stamped here at the build (message thread): 0 is an all-zero file, which a One-shot does not hold a voice for.
	float peak = 0.0f;
};
inline constexpr size_t kPeakBuckets = 1024;

/// ONE PUBLISH OF A SAMPLE: the buffers and the serial a voice keys on. An empty one (no buffers) is "no sample".
struct SampleData {
	uint64_t serial = 0;
	std::shared_ptr<const SampleBuffers> buffers;
	std::string name;
	[[nodiscard]] bool empty() const noexcept { return buffers == nullptr || buffers->frames == 0; }
};

/// BUILD THE BUFFERS FROM A DECODED FILE (message thread): the levels and the peaks. Null when `d` holds nothing.
[[nodiscard]] std::shared_ptr<const SampleBuffers> buildSampleBuffers(const Decoded& d);
/// A PUBLISH of `buffers` (null: "no sample"), with a fresh serial from a process-wide counter (message thread).
[[nodiscard]] SampleData* makeSampleData(std::shared_ptr<const SampleBuffers> buffers, const std::string& name);
/// FREE ONE (message thread).
void freeSampleData(SampleData* data) noexcept;

/// **THE BUFFERS ALREADY BUILT FOR A FILE**, by a key the caller makes from what identifies the file's content without
/// reading it (its resolved path, size and modification time) plus the hash it was verified against. Null when none is
/// alive. Thread-safe; message thread in practice.
[[nodiscard]] std::shared_ptr<const SampleBuffers> cachedBuffers(const std::string& key);
void rememberBuffers(const std::string& key, const std::shared_ptr<const SampleBuffers>& buffers);

/// TEST ONLY: how many `SampleData` and `SampleBuffers` exist now.
[[nodiscard]] long liveSampleDataForTest() noexcept;
[[nodiscard]] long liveSampleBuffersForTest() noexcept;

class SampleSlot {
public:
	SampleSlot() = default;
	~SampleSlot();
	SampleSlot(const SampleSlot&) = delete;
	SampleSlot& operator=(const SampleSlot&) = delete;

	/// MESSAGE THREAD. Take ownership of `d` and publish it; frees what was parked. A clear posts an EMPTY `SampleData`
	/// (no buffers), so it travels the same road as a load: null is "nothing posted", never "no sample".
	void post(SampleData* d);
	/// MESSAGE THREAD. Free what the audio thread has parked.
	void collect() noexcept;
	/// MESSAGE THREAD. The newest posted sample, or null (none, or an empty one).
	[[nodiscard]] const SampleData* current() const noexcept {
		return mirror_ != nullptr && !mirror_->empty() ? mirror_ : nullptr;
	}

	/// AUDIO THREAD, at the drain: take a pending sample into use, parking the one it replaces. Allocates nothing, frees
	/// nothing. If every parking place is full (the message thread has not collected for four posts), the pending one
	/// waits for a later drain.
	void adopt() noexcept;
	/// AUDIO THREAD: the sample in use, or null (none, or an empty one).
	[[nodiscard]] const SampleData* running() const noexcept {
		return running_ != nullptr && !running_->empty() ? running_ : nullptr;
	}

private:
	std::atomic<SampleData*> pending_ { nullptr };
	SampleData* running_ = nullptr; // the audio thread's
	std::array<std::atomic<SampleData*>, 4> retired_ {};
	SampleData* mirror_ = nullptr; // the message thread's: the newest posted (owned by pending_ or running_)
};

} // namespace feathers::fx::sampler
