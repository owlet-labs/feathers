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

#include "backplane/device_host.h"
#include "plugin/ui/device_control.h"
#include "plugin/ui/rack_view_model.h"
#include "rack/parallel_rack.h"

#include <string>
#include <vector>

// THE RACK VIEW MODEL OVER A REAL RACK (the widgets of rack_views.h read the rack through this).
//
// What it reads and where it writes:
//  - the VIEW, the viewed chain and the pads' page are the rack's patch state (`Param::View`, `ViewedChain`, `PadsPage`), written straight to
//    the host (no undo step: a window's layout is not an edit);
//  - the PLAYING chain is the rack's real parameter (`Param::Playing`, a `DeviceControl` the owner holds), so a change is undoable and
//    reaches the host as a gesture; the chain the Position names answers while it is 0;
//  - a chain's open flag is the rack's own (`Rack::open`), and the macro row's is editor-only (held here);
//  - the strike mask is the engine's (`Rack::takeStrikeMask`): ONE consumer takes it, so each surface holding one of these takes its own
//    look; a note posted from the editor goes through the host's note road (`DeviceHost::postNote`), and `canTrigger` says whether there is one;
//  - the kit level is the rack's Gain.
// The rack is asked through the host afresh at every call (its handle is contemporaneous, never kept).

namespace feathers::ui {

/// **THE VIEW CHOICE WITHOUT TABS** (a rack of more than eight chains cannot be tabbed, so the choice that is offered is Strips | Pads | List):
/// the rack's `View` control seen through three segments, 0 = Strips, 1 = Pads and 2 = List (the control's 0, 2 and 3). It is the same
/// control (the same descriptor entry, gestures and undo), only narrower, so a surface shows it where Tabs is not on offer and the four-way
/// where it is.
class RackViewPairControl final : public device::Modulatable {
public:
	static constexpr const char* kNames[] = { "Strips", "Pads", "List" };
	explicit RackViewPairControl(device::Modulatable& view) : view_(view) {}
	const device::ParamDesc& desc() const override { return view_.desc(); }
	static double toView(double v) { return v >= 1.5 ? 3.0 : (v >= 0.5 ? 2.0 : 0.0); }
	double value() const override { return view_.value() >= 2.5 ? 2.0 : (view_.value() >= 1.5 ? 1.0 : 0.0); }
	void setValue(double v) override { view_.setValue(toView(v)); }
	void releaseValue(double v) override { view_.releaseValue(toView(v)); }
	device::ModDisplay display() const override { return view_.display(); }
	void setAmount(float amount) override { view_.setAmount(amount); }
	void beginGesture() override { view_.beginGesture(); }
	void endGesture() override { view_.endGesture(); }
	std::string text() const override { return kNames[static_cast<size_t>(value())]; }

private:
	device::Modulatable& view_;
};

class RackViewAdapter final : public RackViewModel {
public:
	/// The controls are the owner's and outlive the adapter; `gain` is the kit level, `playing` and `mode` the rack's own.
	struct Controls {
		DeviceControl* playing = nullptr;
		DeviceControl* mode = nullptr;
		DeviceControl* position = nullptr;
		DeviceControl* gain = nullptr;
		/// Follow Played Note (the window's chip); null where the surface has none.
		DeviceControl* follow = nullptr;
	};
	RackViewAdapter(backplane::DeviceHost& host, DeviceInstanceId rack, Controls controls);

	RackViewKind view() const override;
	RackRoutingKind routing() const override;
	size_t chainSlots() const override;
	RackChainView chain(size_t slot) const override;
	size_t viewedChain() const override;
	void viewChain(size_t slot) override;
	size_t playingChain() const override;
	void setPlayingChain(size_t slot) override;
	device::Modulatable* playingControl() override { return controls_.playing; }
	int page() const override;
	void setPage(int page) override;
	bool expanded(size_t slot) const override;
	void setExpanded(size_t slot, bool expanded) override;
	/// THE PADS' CHAIN IN FRONT in three steps: 0 closed (the pads alone), 1 first (the first card), 2 whole (the chain). Editor-only (it
	/// folds a view and writes nothing the sound or a patch holds, so it carries no key; the rack's own open flag is Tabs' and keeps its
	/// meaning), per rack, and First by default. Tabs never reads it.
	[[nodiscard]] int padsFront() const noexcept { return padsFront_; }
	void setPadsFront(int state) noexcept { padsFront_ = state < 0 ? 0 : (state > 2 ? 2 : state); }
	bool macrosOpen() const override { return macrosOpen_; }
	void setMacrosOpen(bool open) override { macrosOpen_ = open; }
	RackKeyMask takeStruck() override;
	RackStrikeKey strikeKey() const override;
	bool followPlayed() const override;
	device::Modulatable* followControl() override { return controls_.follow; }
	/// A PAD'S KEY ENTERS AT THIS RACK (`Rack::postPadNote`), not at the plugin's front: only what follows the rack hears it.
	bool canTrigger() const override { return rack() != nullptr; }
	bool trigger(int key, bool on, float velocity) override {
		rack::parallel::Rack* r = rack();
		return r != nullptr && r->postPadNote(key, on, velocity);
	}
	device::Modulatable* kitLevel() override { return controls_.gain; }

	/// How many chains the rack holds (the Tabs choice is offered only up to `kMaxRackTabs`).
	[[nodiscard]] size_t chainCount() const;
	/// ADD A CHAIN ANSWERING `key` (one undo step through `history`, which may be null): an empty keyed chain with a Drum device in it set to
	/// Any Key where the chain's bridge takes one. Returns its index, or `kNoChain`.
	size_t addKeyedChain(int key, EditHistory* history);
	/// **THE SAME WITH A DEVICE OF THE HAND'S CHOOSING** (a pad's "+" menu): the chain on `key` holds `tag`, or is not made at all when the chain
	/// refuses the device (the nesting bound) — a refused pick leaves the rack as it was. A Drum is set to Any Key, as above.
	size_t addKeyedChain(int key, const char* tag, EditHistory* history, const std::vector<uint8_t>* body = nullptr);
	/// A field of the first device of chain `slot` (a shortcut's two settings), written through the chain's own bridge.
	void setFirstDeviceField(size_t slot, size_t control, float value);
	/// What a chain made now could hold, in the table's order (the rack's own catalogue, so a menu can offer before the chain exists).
	[[nodiscard]] std::vector<const device::Descriptor*> addableDevices() const;
	/// **THE ONE LABEL OF CHAIN `slot`** (`Rack::chainLabel`), and the rename: one undo step through `history` (may be null); false when nothing changed.
	[[nodiscard]] std::string chainLabel(size_t slot) const;
	bool renameChain(size_t slot, std::string_view name, EditHistory* history);
	/// A chain's stable id and where that id stands now (`kNoChain` if it has gone): an open rename keeps the id, never the place.
	[[nodiscard]] uint16_t chainIdAt(size_t slot) const;
	[[nodiscard]] size_t slotOfChainId(uint16_t id) const;
	/// The user's own name for chain `slot` (empty: none).
	[[nodiscard]] std::string chainUserName(size_t slot) const;
	/// The name a chain's first device gives it, or empty (kept for the cases that read it).
	[[nodiscard]] std::string chainTitle(size_t slot) const;
	/// The names of the devices a chain holds, in chain order.
	[[nodiscard]] std::vector<std::string> deviceNames(size_t slot) const;

private:
	[[nodiscard]] rack::parallel::Rack* rack() const;
	[[nodiscard]] int fieldInt(rack::parallel::Param p) const;
	void writeField(rack::parallel::Param p, int value);

	backplane::DeviceHost& host_;
	DeviceInstanceId id_;
	Controls controls_;
	bool macrosOpen_ = false;
	int padsFront_ = 1;
};

} // namespace feathers::ui
