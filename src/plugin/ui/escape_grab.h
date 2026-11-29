/*
 * Copyright © 2026 Owlet Records
 *
 * This file is part of Feathers.
 *
 * Feathers is free software: you can redistribute it and/or modify it under the terms of the GNU
 * General Public License as published by the Free Software Foundation, either version 3 of the
 * License, or (at your option) any later version.
 *
 * Feathers is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without
 * even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with Feathers. If not,
 * see <https://www.gnu.org/licenses/>.
 */
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

// **ESCAPE REACHES US WHILE A MODE IS OPEN**, whichever Feathers window the pointer is over: a hosted plugin's window or a panel of our own that never
// takes the keyboard. For the life of the mode only, Escape alone (with any lock key on) is grabbed on the host's top-level window and on ours, never on
// the root, over a connection of our own; every other key stays the host's. A press that cancels nothing is handed on to whoever would have had it, and
// so is one made while the editor's own window has the keyboard, which answers it as it always does. Somebody else already holding the key means no
// Escape from outside for that mode. X11 only: elsewhere, and with no X11 editor window, nothing is grabbed.

namespace visage {
class ApplicationWindow;
}

namespace feathers::ui {

class EscapeGrab {
public:
	EscapeGrab();
	~EscapeGrab();
	EscapeGrab(const EscapeGrab&) = delete;
	EscapeGrab& operator=(const EscapeGrab&) = delete;

	/// **A BEAT.** `mode` says a mode is open, `editor` is the editor's window (null or unshown: nothing is held), `own` the windows of ours beside it,
	/// and `cancel` closes the mode, answering whether it closed anything.
	void sync(bool mode, const visage::ApplicationWindow* editor, const std::vector<uint64_t>& own, const std::function<bool()>& cancel);
	/// THE HOST'S WORD ON THE EDITOR: hidden or destroyed (false), shown or given a parent (true). Either lets go at once, since the editor may sit in
	/// another host window now, and nothing is taken while it is hidden. A press still waiting is handed on.
	void editorShown(bool shown);
	[[nodiscard]] bool held() const noexcept;

private:
	struct Impl;
	std::unique_ptr<Impl> impl_;
};

} // namespace feathers::ui
