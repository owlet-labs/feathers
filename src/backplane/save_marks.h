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

#include "backplane/device_instance_id.h"

#include <algorithm>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

// **WHAT A DEVICE'S SAVE CAN SAY BESIDES ITS BYTES.** A body saver answers true or false and writes bytes; a saver that succeeded by writing LESS than it should (a plugin that could not serialise its state and wrote who it
// is) has nowhere to say so. It marks its own storage here, on the message thread where every save runs, and the one reading the save (`patchDeviceOfRow`) clears the mark before it asks and takes it after. Header-only and
// free of every other layer, so a device and the record-to-patch road can share it without a dependency between them.
namespace feathers::savemarks {

/// **A DEVICE THAT COULD NOT SAVE ALL OF ITS BODY**, and what the save wrote in its place: `KeptStored` the stored body (what it was when last loaded or brought up to date; its live instance said false); `NoneStored` nothing (a
/// device made this session; its live instance said false); `IdentityOnly` the device itself said true and wrote who it is without its state. `where` is the path of containers it sits in ("Lane B: Chain"), empty at the top.
/// Here, not in the rack's header, so a container's save can hand its notes outward with no dependency (`rack::SaveNote` is this).
struct SaveNote {
	enum class Kind : uint8_t { KeptStored, NoneStored, IdentityOnly };
	DeviceInstanceId id = kNoInstance;
	std::string name; ///< the device's own name (`Traits::name`), else its tag
	Kind kind = Kind::KeptStored;
	std::string where;
	bool labelled = false; ///< `where` begins with a holder's own lane label ("Lane B"), which names the holder: the root holder does not put its name in front of that
};

/// **THE NOTES OF THE CONTAINERS A SAVE GOES THROUGH.** A save that asks a container device for its body (`patchDeviceOfRow`) opens a frame; every bridge that writes a patch of its own inside that call (`RackBridge::patch`)
/// deposits what its devices could not save, each note prefixed by the labels of the scopes open at the time (a holder names its lanes); the asker closes the frame and takes them. A deposit with no frame open is dropped:
/// no road that did not ask has any use for them.
struct Frame {
	std::vector<SaveNote> notes;
	size_t scopeDepth = 0; ///< how many scopes were open when the frame was, so a deposit is prefixed only by the scopes opened since: the ones outside belong to an outer frame's deposit
};
[[nodiscard]] inline std::vector<Frame>& frames() {
	thread_local std::vector<Frame> f;
	return f;
}
[[nodiscard]] inline std::vector<std::string>& scopeLabels() {
	thread_local std::vector<std::string> s;
	return s;
}
/// How many frames are open: 1 inside the first container a save asks, which is the root's (a top-level device's).
[[nodiscard]] inline size_t collectDepth() { return frames().size(); }
inline void beginCollect() { frames().push_back({ {}, scopeLabels().size() }); }
[[nodiscard]] inline std::vector<SaveNote> endCollect() {
	std::vector<SaveNote> out = std::move(frames().back().notes);
	frames().pop_back();
	return out;
}
inline void deposit(std::vector<SaveNote> notes) {
	if (frames().empty() || notes.empty()) {
		return;
	}
	std::string prefix;
	const std::vector<std::string>& labels = scopeLabels();
	for (size_t i = frames().back().scopeDepth; i < labels.size(); ++i) {
		prefix += prefix.empty() ? labels[i] : ": " + labels[i];
	}
	for (SaveNote& n : notes) {
		if (!prefix.empty()) {
			n.where = n.where.empty() ? prefix : prefix + ": " + n.where;
			n.labelled = true;
		}
		frames().back().notes.push_back(std::move(n));
	}
}
/// A NAMED SCOPE (a holder's lane) around the save of what sits in it; a null label is no scope.
class Scope {
public:
	explicit Scope(const char* label) : pushed_(label != nullptr) {
		if (pushed_) {
			scopeLabels().emplace_back(label);
		}
	}
	~Scope() {
		if (pushed_) {
			scopeLabels().pop_back();
		}
	}
	Scope(const Scope&) = delete;
	Scope& operator=(const Scope&) = delete;

private:
	bool pushed_;
};

[[nodiscard]] inline std::vector<const void*>& identityOnlyMarks() {
	thread_local std::vector<const void*> marks;
	return marks;
}

/// THE DEVICE AT `storage` WROTE ITS IDENTITY WITHOUT ITS STATE, this save.
inline void markIdentityOnly(const void* storage) {
	identityOnlyMarks().push_back(storage);
}

/// FORGET ANY MARK FOR `storage` (before asking it to save, so a mark left by another road cannot be read as this one's).
inline void clearIdentityOnly(const void* storage) {
	std::vector<const void*>& m = identityOnlyMarks();
	m.erase(std::remove(m.begin(), m.end(), storage), m.end());
}

/// WHETHER THE LAST SAVE OF `storage` WROTE ITS IDENTITY ONLY, and forget it.
[[nodiscard]] inline bool takeIdentityOnly(const void* storage) {
	std::vector<const void*>& m = identityOnlyMarks();
	const auto it = std::find(m.begin(), m.end(), storage);
	if (it == m.end()) {
		return false;
	}
	m.erase(it);
	return true;
}

} // namespace feathers::savemarks
