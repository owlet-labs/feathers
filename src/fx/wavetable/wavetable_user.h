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
 */

#pragma once

#include "device/device.h"
#include "dsp/wavetable.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

// THE WAVETABLE'S USER TABLE: a table imported from a WAV file (or handed in as frames) on the message thread, built there, published to the audio thread by an exchange, and saved in the patch as
// its source frames so a reload is bit-identical.
//
// **WHO OWNS WHAT, AND WHEN IT IS FREED** (the convolution kernel's pattern). A `Data` is made on the message thread and posted into `pending_` by an atomic exchange. The audio thread, at the
// holder's drain (never inside a voice's block), takes it into `running_` and parks what it replaced in `retired_`. The message thread frees what is parked, at its next post or collect: a
// `Data` the audio thread has ever read is freed only after a drain has moved off it, and one it never took (replaced while still pending) is freed by the exchange that found it. `mirror_` is the
// message thread's own pointer to the newest `Data`, which is owned by `pending_` or `running_` until a later post replaces it: it is read only for saving and for the editor's questions.

namespace feathers::fx::wavetable {

inline constexpr int kUserMaxFrames = TableSet::kMaxFrames;
inline constexpr int kUserNameBytes = 64;

/// What an import did, for the editor to say.
struct ImportResult {
	bool ok = false;
	std::string message; ///< a plain sentence, with no path in it; empty when nothing needs saying
	int frames = 0;
	bool tookLeft = false;   ///< a stereo file: its left channel was taken
	bool scaledDown = false; ///< the table peaked above 1 and was scaled down as a whole
};

class UserSlot {
public:
	/// ONE IMPORTED TABLE: its source frames (after the DC is removed and the scale applied: what a save writes) and the set built from them.
	struct Data {
		Data();
		~Data();
		Data(const Data&) = delete;
		Data& operator=(const Data&) = delete;
		std::vector<float> source;
		std::array<char, kUserNameBytes> name {};
		std::shared_ptr<const TableSet> set; ///< null for an empty record (a clear)
		int frames = 0;
	};

	UserSlot() = default;
	~UserSlot();
	UserSlot(const UserSlot&) = delete;
	UserSlot& operator=(const UserSlot&) = delete;

	/// MESSAGE THREAD. Take ownership of `d` and publish it (an empty `Data` publishes "no table").
	void post(Data* d);
	/// MESSAGE THREAD. Free what the audio thread has parked.
	void collect() noexcept;
	/// MESSAGE THREAD. The newest posted `Data`, or null before the first.
	[[nodiscard]] const Data* current() const noexcept { return mirror_; }
	/// AUDIO THREAD, at the drain: take a pending `Data` into use, parking the one it replaces. Allocation free, free free.
	void adopt() noexcept;
	/// AUDIO THREAD: the set in use, or null (none posted, or the posted record was empty).
	[[nodiscard]] const TableSet* running() const noexcept { return running_ != nullptr ? running_->set.get() : nullptr; }

	/// MESSAGE THREAD: why the table is not there, for a body that was refused ("" when nothing was).
	std::string refusal;
	/// TEST ONLY: make this device's `saveState` report failure, as a save refused over the size cap does.
	bool saveFailsForTest = false;

	/// TEST ONLY: how many `Data` exist now and how many have been freed since the process began.
	static long liveForTest() noexcept;
	static long freedForTest() noexcept;

private:
	std::atomic<Data*> pending_ { nullptr };
	Data* running_ = nullptr; // the audio thread's
	std::array<std::atomic<Data*>, 4> retired_ {};
	Data* mirror_ = nullptr; // the message thread's
};

/// WHAT A DEVICE INSTANCE HOLDS TO CARRY AN IMPORTED TABLE: the slot, as the FIRST base of the instance's state, so the editor's API below (which takes the device's own storage) serves every device that derives from it
/// (the Wavetable device and the Oscillator's Wavetable kind) with one body.
struct UserHolder {
	UserSlot user;
};

// THE EDITOR'S API, all on the MESSAGE THREAD, all taking the device's own storage (a lane device's `Slot::storage`). A refusal leaves the current table as it was.

/// Import a WAV file. The size is checked before the file is read and before anything is decoded.
ImportResult importFile(void* storage, const char* path);
/// Import `n` (1..256) frames of 2048 floats: the DC is removed per frame and the whole table scaled down only if its peak exceeds 1.
ImportResult importFrames(void* storage, const float* frames, int n, const char* name);
/// Import a WAV already in memory (what `importFile` reads), named `name`.
ImportResult importWavBytes(void* storage, const uint8_t* data, size_t bytes, const char* name);
/// The imported table's name ("" when none), whether there is one, and removing it.
[[nodiscard]] const char* importedName(const void* storage);
[[nodiscard]] bool hasImported(const void* storage);
/// The imported table itself, for a picture of it, or null. Read it at once and keep no pointer: the next import or clear frees it.
[[nodiscard]] const TableSet* importedSet(const void* storage);
/// THE SAME TABLE, HELD: a copy of the owner's reference, for an editor that draws it and cannot know when the next import comes. MESSAGE THREAD. The set stays readable until this pointer is let go, whatever is
/// imported or cleared meanwhile, and is freed on the message thread when the last holder lets go. The audio road reads the set through the raw pointer `running()` and never touches a reference count.
[[nodiscard]] std::shared_ptr<const TableSet> importedSetHeld(const void* storage);
void clearImported(void* storage);
/// WHY "Imported" WOULD BE SILENT, for the card: "" when the table is there, else a sentence (nothing imported yet, or the saved table could not be read).
[[nodiscard]] std::string unavailableReason(const void* storage);
/// TEST ONLY: the device's body save fails (true) or works (false).
void setSaveFailsForTest(void* storage, bool fails);
/// WHY Position DOES NOTHING when the table has a single frame ("" otherwise).
[[nodiscard]] std::string positionReason(const void* storage, int table);

/// THE AUDIO THREAD'S: take a pending table into use (call it at the drain, before any voice renders); and the table in use.
void adoptPending(void* storage) noexcept;
[[nodiscard]] const TableSet* adoptedTable(const void* storage) noexcept;

/// THE IMPORTED TABLE'S BODY (see above): nothing when there is none. The Oscillator's descriptor carries it.
extern const device::BodyOps kBodyOps;

/// THE LARGEST FILE AN IMPORT READS: 256 frames of 2048 stereo float samples, and slack for the headers.
inline constexpr size_t kMaxImportFileBytes = static_cast<size_t>(kUserMaxFrames) * TableSet::kSourceLength * 2 * 4 + 64 * 1024;
/// THE BODY: a header (magic, version, frame count, frame size, a 64-byte name) and the source frames as float32 little endian.
inline constexpr size_t kBodyHeaderBytes = 16 + kUserNameBytes;
inline constexpr size_t kMaxBodyBytes = kBodyHeaderBytes + static_cast<size_t>(kUserMaxFrames) * TableSet::kSourceLength * 4;

/// TEST ONLY.
[[nodiscard]] const std::vector<float>* importedSourceForTest(const void* storage);
[[nodiscard]] const TableSet* importedSetForTest(const void* storage);
[[nodiscard]] long wavDecodesForTest() noexcept;

} // namespace feathers::fx::wavetable
