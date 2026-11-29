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

#include "plugin/ui/chain_column.h"
#include "plugin/ui/fx_lane.h" // FxLane::kWidth — the width a card is designed for
#include "plugin/ui/tooltip.h"

#include <functional>
#include <memory>

namespace feathers::rack {
class InnerChain;
}

namespace feathers::ui {

/// **A CONTAINER'S MODULATOR LANE, AS A COLUMN IN ITS EDITOR.** The lane is a chain of its own (`rack::InnerChain`) that a Rack or a Chain builds the
/// first time a device is put in it; this frame is the editor's view of it. While there is none it draws one line, "+ Modulator", and the press builds
/// the lane and opens the add menu; once there is one it is a `ChainColumn` over the lane's bridge (cards, routes among them, the (+)), narrowed by
/// `admit` to what the lane can run. Nothing here builds the lane unasked, so a container nobody puts a modulator in stays as it was.
///
/// **THE HANDLE IS COMPARED, NEVER DEREFERENCED FROM MEMORY** (`FxLaneRail::follow`'s rule): `surface` is the holder's answer this tick, and a changed
/// answer drops the column before the instance behind it can have been replaced under it. Message thread.
class ModLaneColumn final : public visage::Frame, public TooltipSource {
public:
	struct Provider {
		/// The holder's handle this tick (`DeviceHost::containerSurfaceOf`), or null.
		std::function<void*()> surface;
		/// The lane behind a handle: null if there is none and `create` is false; built when `create` is true.
		std::function<rack::InnerChain*(void* surface, bool create)> lane;
		/// What the lane may seat.
		std::function<bool(const device::Descriptor&)> admit;
		/// Told when the column takes a lane's bridge: the holder's window installs and removes the bound Macros 8's access to its
		/// own Macro parameters there (`RackBridge::setBoundMacroAccess`). Optional.
		std::function<void(rack::RackBridge&)> bind;
		/// **THE HOLDER'S OWN CONTROLS THIS LANE STANDS FOR**: the bound Macros 8's knobs are the container's Macro1..8, so a window that shows the lane offers
		/// those controls by it (the window offers everything its card does). Optional.
		std::function<void(std::vector<const device::Modulatable*>&)> offers;
	};

	static constexpr float kHeadHeight = 20.0f;
	/// THE WIDTH A BUILT LANE NEEDS: the standard lane column's, since a card is laid out for it (narrower, its controls are clipped). Before a lane exists
	/// the line "+ Modulator" fits whatever the pane gives it, so the pane widens when the lane is built and not before.
	/// **THE SYNTH'S OWN MODULATOR LANE IS THE SPEC** (`ModPanel::kWidth`): a card `kModCardWidth` wide with `ChainColumn::kPadX` either side, and the pane holds nothing
	/// else around it. `mod_lane_column.cpp` asserts it equals `ModPanel::kWidth`.
	static constexpr float kBuiltWidth = kModCardWidth + 2.0f * ChainColumn::kPadX;

	ModLaneColumn(Provider provider, WidgetRegistry& registry, ModState& mod, EditHistory& history, Notifier* notifier);
	~ModLaneColumn() override;

	void draw(visage::Canvas& canvas) override;
	void resized() override;
	void mouseDown(const visage::MouseEvent& e) override;

	/// Once a tick: follow the holder's handle, sync the cards. True when something moved and wants a repaint.
	bool update();
	/// The column, or null while the lane does not exist.
	[[nodiscard]] ChainColumn* column() const noexcept { return column_.get(); }
	[[nodiscard]] rack::RackBridge* bridge() const noexcept { return bridge_; }
	[[nodiscard]] bool built() const noexcept { return column_ != nullptr; }
	/// Told after the column is built or dropped, so the pane that holds this frame can take the width a lane needs.
	void onBuiltChanged(std::function<void()> f) { builtChanged_ = std::move(f); }
	/// Press "+ Modulator", as a hand does: builds the lane. Returns false if it could not.
	bool createForTest() { return create(); }
	[[nodiscard]] visage::Bounds buttonBounds() const;

	/// **THE DRAWN "+ Modulator" LINE SAYS WHAT PRESSING IT DOES** — it is an action (it builds the lane), not view state. Once the lane is built the
	/// cards are the ChainColumn's own frames and answer for themselves, so this answers only over the line, and only while it is drawn.
	[[nodiscard]] const char* tooltipAt(visage::Point local) const override;
	/// It offers what the holder says the lane stands for (`Provider::offers`: the bound Macros 8's knobs are the container's Macro1..8) and nothing else:
	/// pressing the line edits the chain's structure, not a control.
	void offeredControls(std::vector<Offered>& out) const override;

	void setPresentedOn(SurfaceLayers* host);
	void setNest(DeviceNest nest);

private:
	bool create();
	void rebuild(void* surface);
	void dropColumn();

	Provider provider_;
	WidgetRegistry& registry_;
	ModState& mod_;
	EditHistory& history_;
	Notifier* notifier_;
	void* surface_ = nullptr;
	rack::RackBridge* bridge_ = nullptr;
	SurfaceLayers* presenter_ = nullptr;
	DeviceNest nest_ {};
	std::unique_ptr<ChainColumn> column_;
	std::function<void()> builtChanged_;
};

} // namespace feathers::ui
