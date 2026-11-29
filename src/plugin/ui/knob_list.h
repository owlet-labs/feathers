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

#include "device/modulatable.h"
#include "plugin/ui/knob.h"
#include "plugin/ui/scroll_column.h"
#include "plugin/ui/tooltip.h"

#include <visage/ui.h>

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

// A LIST OF TINY KNOBS, ONE A ROW, in a column of fixed size that scrolls: the body for a device with more controls than a card can seat. A row is the house knob in its
// list placement (the face, the name over the value to its right), so it takes an armed source's drag, offers the routes and "Expose to host" on its right-click and
// draws its ring and host mark as any knob does.
//
// THE ROWS ARE A POOL as large as the column shows, whatever the count: an item has widgets only while it is in view. The owner says what an item is through
// `KnobListSource`, and hands each slot of the pool one control that it points at the slot's item.

namespace feathers::ui {

class EditHistory;
class ModState;
class Notifier;

class KnobListSource {
public:
	virtual ~KnobListSource() = default;
	[[nodiscard]] virtual size_t count() const = 0;
	/// POINT SLOT `slot`'s CONTROL AT ITEM `item` and return it. The same slot always returns the same object. A control a hand holds keeps its item until let go
	/// (`held`).
	virtual device::Modulatable& bind(size_t slot, size_t item) = 0;
	[[nodiscard]] virtual bool held(size_t slot) const = 0;
	[[nodiscard]] virtual std::string name(size_t item) const = 0;
};

class KnobList final : public visage::Frame, public TooltipSource {
public:
	static constexpr float kKnobDiameter = 26.0f;
	static constexpr float kRowHeight = Knob::rowHeight(kKnobDiameter);
	static constexpr float kRowGap = 6.0f;
	static constexpr float kPitch = kRowHeight + kRowGap;
	static constexpr float kBarWidth = ScrollColumn::kBarWidth;
	static constexpr float kBarGrab = 10.0f; ///< the width at the right edge that takes a drag of the bar
	static constexpr size_t kNoItem = static_cast<size_t>(-1);

	/// `firstSlot` is the first of the source's slots this list uses (an owner may keep earlier ones for itself).
	KnobList(KnobListSource& source, size_t firstSlot, Notifier* notifier);
	~KnobList() override;

	/// The column drives no control itself: each row is a knob that declares its own.
	void offeredControls(std::vector<Offered>&) const override {}
	/// What the column says of itself between its rows and over its bar (a row says its own).
	[[nodiscard]] const char* tooltipAt(visage::Point) const override { return "Every parameter of the plugin: scroll with the wheel on the selected card, or drag the bar"; }
	void setModulation(ModState* mod, EditHistory* history);
	/// The items are other items now (another list at the same length): every row is pointed again at the next refresh.
	void reset();
	/// Re-read the source: rows made for the room there is, pointed at the items in view, named and repainted when their values moved. True when anything changed.
	bool refresh();
	void draw(visage::Canvas& canvas) override;
	void resized() override;
	bool mouseWheel(const visage::MouseEvent& e) override;
	void mouseDown(const visage::MouseEvent& e) override;
	void mouseDrag(const visage::MouseEvent& e) override;

	/// The row for item `item` when it is in view, else null; and that row's control.
	[[nodiscard]] Knob* rowFor(size_t item) const;
	[[nodiscard]] device::Modulatable* controlFor(size_t item) const;
	/// How many row widgets exist: never more than the column can show at once.
	[[nodiscard]] size_t rowWidgets() const noexcept { return rows_.size(); }
	[[nodiscard]] float scrollOffset() const noexcept { return scroll_.offset; }
	void scrollTo(float offset);
	[[nodiscard]] float contentHeight() const;

private:
	struct Row {
		std::unique_ptr<Knob> knob;
		size_t item = kNoItem;
		std::string name;
		std::string text;
		double shown = 0.0;
	};
	void ensureRows();
	void layOutRows();

	KnobListSource& source_;
	size_t firstSlot_ = 0;
	Notifier* notifier_ = nullptr;
	ModState* mod_ = nullptr;
	EditHistory* history_ = nullptr;
	std::vector<Row> rows_;
	ScrollColumn scroll_;
	size_t count_ = 0;
	bool draggingBar_ = false;
	float barGrab_ = 0.0f;
};

} // namespace feathers::ui
