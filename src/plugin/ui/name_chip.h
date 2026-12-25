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

#include "device/modulatable.h"
#include "plugin/ui/knob.h"
#include "plugin/ui/switch_chip.h"

#include <algorithm>
#include <memory>
#include <string>

// **A KNOB WHOSE NAME IS A SWITCH** (the UI guide's rule, `docs/design/device-ui.md`): where a knob prints its name, a
// `SwitchChip` with that name on it, lit while its switch is on — a mixer channel's on/off, a Mix knob's Dub. Saves a
// cell. The chip is the knob's child, over the caption line, so the knob keeps every drag on its face and the chip
// takes the press on its name. The knob is built with no caption of its own; a two-way choice with names (Mix/Dub)
// prints its live value, as every `SwitchChip` does.

namespace feathers::ui {

class NameChip {
public:
	/// THE CHIP over `toggle`, captioned `label`, made a child of `knob`. Keep it alive no longer than the knob: declare it
	/// after the knob, so it goes first.
	[[nodiscard]] static std::unique_ptr<SwitchChip> attach(Knob& knob, device::Modulatable& toggle, std::string label) {
		auto chip = std::make_unique<SwitchChip>(toggle, std::move(label));
		knob.addChild(chip.get());
		return chip;
	}
	/// OVER THE CAPTION LINE, at the knob's width less a little each side. Call after every `setBounds` of the knob.
	static void place(const Knob& knob, SwitchChip& chip) {
		const float top = knob.faceDiameter() + Knob::kGap + 0.5f * (Knob::kLabelHeight - SwitchChip::kHeight);
		chip.setBounds(kInset, top, std::max(0.0f, knob.width() - 2.0f * kInset), SwitchChip::kHeight);
	}
	static constexpr float kInset = 3.0f;
};

} // namespace feathers::ui
