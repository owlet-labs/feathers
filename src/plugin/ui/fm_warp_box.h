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

#include "device/modulatable.h"
#include "plugin/ui/notify_tray.h"
#include "plugin/ui/tooltip.h"

#include <string>
#include <vector>
#include <visage/ui.h>

// ONE WARP SLOT'S MENU BOX: what the warp does and which lane it hears, chosen as one pick ("PM from B"). The menu offers Off, then each type with the lanes it can hear below it (only LATER lanes than this oscillator's; Normal is the next).
// It writes the slot's two stored controls, the type and the input.

namespace feathers::ui {

class FmWarpBox : public visage::Frame, public TooltipSource {
public:
	FmWarpBox(device::Modulatable& type, device::Modulatable& input, Notifier* notifier = nullptr);

	/// THE OSCILLATOR'S LANE (0..3), and whether it has a phase to modulate (a Noise oscillator has none, so PM is not offered). Lane D hears nobody: the box is dim and opens nothing.
	/// `bends`: the oscillator's read is a cycle a phase warp can bend (a Sample's is not): false offers the routes alone and draws a stored phase warp as Off (it is inert there), its value kept.
	void setPlace(int lane, bool hasPhase, bool bends = true);
	/// A box has something to offer: a later lane to hear, or a phase of its own to bend (the last lane's Noise has neither). In the rack (lane -1) there is no lane to hear, and the shaping warps bend the oscillator's own read.
	[[nodiscard]] bool live() const noexcept { return lane_ < 0 ? hasPhase_ && bends_ : (lane_ < 3 || (hasPhase_ && bends_)); }

	[[nodiscard]] std::string readout() const;
	[[nodiscard]] visage::PopupMenu menu();
	/// A PICK OF THE MENU: `id` is `type * kStride + input`.
	void pick(int id);
	static constexpr int kStride = 16;

	void draw(visage::Canvas& canvas) override;
	const char* tooltipAt(visage::Point) const override { return tooltipOf(&type_); }
	void offeredControls(std::vector<Offered>& out) const override {
		out.push_back({ &type_, Road::Face });
		out.push_back({ &input_, Road::Face });
	}

private:
	[[nodiscard]] int typeNow() const;
	[[nodiscard]] int inputNow() const;
	device::Modulatable& type_;
	device::Modulatable& input_;
	Notifier* notifier_ = nullptr;
	int lane_ = -1;
	bool hasPhase_ = true;
	bool bends_ = true;
};

} // namespace feathers::ui
