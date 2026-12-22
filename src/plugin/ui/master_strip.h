/*
 * Copyright © 2026 Owlet Records
 *
 * This file is part of Feathers.
 *
 * Feathers is free software: you can redistribute it and/or modify it under the terms of the GNU
 * General Public License as published by the Free Software Foundation, either version 3 of the
 * License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even
 * the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with Feathers. If not, see
 * <https://www.gnu.org/licenses/>.
 */

#pragma once

#include <utility>
#include <vector>
#include <visage/ui.h>

// THE MASTER STRIP every window ends in (docs/design/device-ui.md): an "Output" caption and the slots in their fixed order, anchored from
// the RIGHT, so the last (Level or Mix) is always in the same place and a slot a device or mode hides leaves its place empty rather than
// moving the others. The strip places its widgets; their owner keeps them.

namespace feathers::ui {

class MasterStrip final : public visage::Frame {
public:
	/// One slot's widget and the room it takes. Left to right: High pass, (Sub Thru), Width, Pan or Wet gain, Level or Mix.
	struct Slot {
		visage::Frame* frame = nullptr;
		float width = 0.0f;
		float height = 0.0f;
	};
	static constexpr float kHeight = 60.0f; ///< as tall as a knob
	static constexpr float kPad = 12.0f;
	static constexpr float kGap = 14.0f;

	MasterStrip() { setIgnoresMouseEvents(true, true); } // the ground between the controls is nobody's: only they take a hand
	void setSlots(std::vector<Slot> slots) {
		slots_ = std::move(slots);
		for (const Slot& s : slots_) {
			addChild(s.frame);
		}
		layOut();
	}
	void resized() override { layOut(); }
	void draw(visage::Canvas& canvas) override;

private:
	void layOut() {
		float right = width() - kPad;
		for (auto it = slots_.rbegin(); it != slots_.rend(); ++it) {
			right -= it->width;
			it->frame->setBounds(right, (height() - it->height) * 0.5f, it->width, it->height);
			right -= kGap;
		}
	}
	std::vector<Slot> slots_;
};

} // namespace feathers::ui
