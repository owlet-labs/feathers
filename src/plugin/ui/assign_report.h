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

#include "plugin/ui/edit_history.h"
#include "plugin/ui/mod_state.h"
#include "plugin/ui/route_edit.h"

#include <memory>
#include <optional>

// THE EDITOR TELLS ITS HOST WHERE MODULATION ASSIGNING STANDS, AND GIVES IT THE HISTORY A DEVICE'S ROUTE IS RECORDED IN.
//
// A hosted device can watch which of its own controls the hand moves while a source is armed, and ask the host to route the
// source to each (`LeafServices::assignState`, `assignRoute`). The host owns the routes but not the arm, which is the editor's
// (`ModState`), nor the history, which is the editor's too. So the editor, once per beat, says which source its root state has
// armed and whether a held Alt pauses assigning (`sync`), says at the moment an Escape ended an assign (`cancelled`), and lends
// the host a recorder that puts a route the device made into the editor's one history as an ordinary `RouteEdit`.
//
// OVER EITHER BRIDGE (`ParamBridge`, `RackBridge`): both spell `board()`, `setAssignState` and the three route-gesture calls.
// Only the root state is reported: a nested chain's own arm is its host's business. Taken off in `detach` (and by the destructor),
// so the host never calls a recorder whose editor has gone.
namespace feathers::ui {

template <typename Bridge>
class AssignReport {
public:
	AssignReport() = default;
	~AssignReport() { detach(); }
	AssignReport(const AssignReport&) = delete;
	AssignReport& operator=(const AssignReport&) = delete;

	/// `root` must be the top of the follow-tree (the state `ArmEscape` is attached to). `history` is the editor's.
	void attach(Bridge& bridge, ModState& root, EditHistory& history) {
		detach();
		bridge_ = &bridge;
		mod_ = &root;
		history_ = &history;
		told_ = false;
		bridge.board().setRecorder([this](backplane::Source s, backplane::Destination d, float before, float after) {
			history_->record(std::make_unique<RouteEditOver<Bridge>>(*bridge_, *mod_, s, d, before, after));
			(void)mod_->touched(); // the route list and the knob rings draw this route now
		});
		(void)push(false);
	}
	void detach() {
		if (bridge_ != nullptr) {
			bridge_->board().setRecorder({});
			bridge_->setAssignState(std::nullopt, false, false);
		}
		bridge_ = nullptr;
		mod_ = nullptr;
		history_ = nullptr;
	}

	/// ONCE PER BEAT, after the Alt poll. Returns whether the host was told anything.
	bool sync() { return push(false); }
	/// AN ESCAPE JUST ENDED AN ASSIGN: counted at once, with where the state stands now.
	void cancelled() { (void)push(true); }

private:
	[[nodiscard]] std::optional<backplane::Source> armedNow() const {
		if (mod_ == nullptr || !mod_->armedLocally()) {
			return std::nullopt;
		}
		return mod_->source();
	}
	bool push(bool cancelled) {
		if (bridge_ == nullptr || mod_ == nullptr) {
			return false;
		}
		const std::optional<backplane::Source> armed = armedNow();
		const bool paused = mod_->bypassed();
		if (!cancelled && told_ && armed == armed_ && paused == paused_) {
			return false;
		}
		told_ = true;
		armed_ = armed;
		paused_ = paused;
		bridge_->setAssignState(armed, cancelled, paused);
		return true;
	}

	Bridge* bridge_ = nullptr;
	ModState* mod_ = nullptr;
	EditHistory* history_ = nullptr;
	bool told_ = false;
	std::optional<backplane::Source> armed_;
	bool paused_ = false;
};

} // namespace feathers::ui
