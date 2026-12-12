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

#include "plugin/ui/fm_warp_box.h"
#include "plugin/ui/knob.h"
#include "plugin/ui/theme.h"
#include "plugin/ui/value_box.h"

#include <algorithm>
#include <vector>
#include <visage/ui.h>

// THE OSCILLATOR CARD'S TWO COMPOSED CELLS. Each is one outline around controls the card owns: the cell lays its children out and draws the frame, and a press goes to the child under it (the cell has no control of its own).

namespace feathers::ui {

/// **A ROW OF COMPACT VALUE BOXES READ AS ONE CONTROL**: the ratio "n : d" (a colon between two integer fields) or Stack | Detune | Spread (a hairline between the three). The boxes are the card's; each keeps its own drag, typed entry, modulation target and tooltip.
class FmJoinedCell : public visage::Frame {
public:
	enum class Look { Dividers, Colon };
	explicit FmJoinedCell(Look look) : look_(look) { setIgnoresMouseEvents(true, true); }
	/// A box of the row, left to right (it becomes the cell's child).
	void add(ValueBox& box) {
		boxes_.push_back(&box);
		addChild(&box);
	}
	[[nodiscard]] const std::vector<ValueBox*>& boxes() const noexcept { return boxes_; }
	/// The width the colon takes between the two fields of the ratio.
	static constexpr float kColonWidth = 9.0f;

	void resized() override {
		const float w = static_cast<float>(width()), h = static_cast<float>(height());
		const float colon = look_ == Look::Colon ? kColonWidth : 0.0f;
		const size_t n = boxes_.size();
		if (n == 0) {
			return;
		}
		const float each = (w - colon * static_cast<float>(n - 1)) / static_cast<float>(n);
		for (size_t i = 0; i < n; ++i) {
			boxes_[i]->setBounds(static_cast<float>(i) * (each + colon), 1.0f, each, h - 2.0f); // inside the outline
		}
	}
	void draw(visage::Canvas& canvas) override {
		const float w = static_cast<float>(width()), h = static_cast<float>(height());
		canvas.setColor(withAlpha(kSurface, 0.9f));
		canvas.roundedRectangle(0.0f, 0.0f, w, h, 4.0f);
		canvas.setColor(withAlpha(kMuted, 0.7f));
		canvas.roundedRectangleBorder(0.0f, 0.0f, w, h, 4.0f, 1.0f);
		const size_t n = boxes_.size();
		const float colon = look_ == Look::Colon ? kColonWidth : 0.0f;
		for (size_t i = 1; i < n; ++i) {
			const float each = (w - colon * static_cast<float>(n - 1)) / static_cast<float>(n);
			const float x = static_cast<float>(i) * (each + colon) - colon;
			if (look_ == Look::Colon) {
				canvas.setColor(kMuted);
				canvas.text(":", font(kKnobReadoutSize), visage::Font::kCenter, x, 0.0f, colon, h);
			}
			else {
				canvas.setColor(withAlpha(kMuted, 0.4f));
				canvas.fill(x, 3.0f, 1.0f, h - 6.0f);
			}
		}
	}

private:
	Look look_;
	std::vector<ValueBox*> boxes_;
};

/// **A WARP SLOT IN ONE CELL**: the type-and-source menu box on the left, then the Variation box (only for a warp that reads one, hidden otherwise), then the Amount knob (face left, name over reading) on the right.
class FmWarpCell : public visage::Frame {
public:
	FmWarpCell(FmWarpBox& box, ValueBox& variation, Knob& amount) : box_(box), variation_(variation), amount_(amount) {
		setIgnoresMouseEvents(true, true);
		amount_.setLabelPlacement(Knob::LabelPlacement::Right);
		amount_.setFaceDiameter(kFace);
		addChild(&box_);
		addChild(&variation_);
		addChild(&amount_);
		variation_.setVisible(false);
	}
	/// WHETHER THE SLOT'S WARP READS A VARIATION: the box is then shown and the menu gives up its width (hidden, not greyed, for a warp that has none).
	void setVariationShown(bool shown) {
		if (shown != variationShown_) {
			variationShown_ = shown;
			resized();
		}
		variation_.setVisible(shown);
	}
	[[nodiscard]] bool variationShown() const noexcept { return variationShown_; }
	static constexpr float kVariationWidth = 54.0f;
	static constexpr float kFace = 24.0f;
	static constexpr float kKnobWidth = 50.0f;

	void resized() override {
		const float w = static_cast<float>(width()), h = static_cast<float>(height());
		const float knob = std::min(kKnobWidth, w * 0.45f);
		const float boxH = std::min(h, 22.0f);
		const float variation = variationShown_ ? std::min(kVariationWidth, w * 0.28f) : 0.0f;
		const float menu = std::max(0.0f, w - knob - variation - (variationShown_ ? 4.0f : 2.0f));
		box_.setBounds(0.0f, (h - boxH) * 0.5f, menu, boxH);
		variation_.setBounds(menu + 2.0f, (h - 18.0f) * 0.5f, std::max(0.0f, variation), 18.0f);
		amount_.setBounds(w - knob, 0.0f, knob, h);
	}
	void draw(visage::Canvas& canvas) override {
		const float w = static_cast<float>(width()), h = static_cast<float>(height());
		canvas.setColor(withAlpha(kSurface, 0.9f));
		canvas.roundedRectangle(0.0f, 0.0f, w, h, 4.0f);
		canvas.setColor(withAlpha(kMuted, 0.7f));
		canvas.roundedRectangleBorder(0.0f, 0.0f, w, h, 4.0f, 1.0f);
	}

private:
	FmWarpBox& box_;
	ValueBox& variation_;
	Knob& amount_;
	bool variationShown_ = false;
};

} // namespace feathers::ui
