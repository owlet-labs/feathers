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

#include "plugin/ui/edit_history.h"
#include "plugin/ui/tooltip.h"

#include <array>
#include <functional>
#include <vector>
#include <visage/ui.h>

// THE TERRAIN CLUSTER (docs/design/device-ui.md, shared control surfaces): the heading with Undo and Redo, the terrain pad with Rotate
// inside it (Zoom is the pad's own), the place boxes (Zone, Offset, Gamma) under it, and a last row for the likes' verbs and the travel. One
// component, so a device's terrain reads the same everywhere. A device that needs less leaves a part null. It places; the owner keeps the widgets.

namespace feathers::ui {

/// UNDO OR REDO, on the history the window was handed; dimmed when there is nothing to walk to.
class HistoryButton final : public visage::Frame, public TooltipSource {
public:
	explicit HistoryButton(bool redo);
	void setHistory(EditHistory* history) {
		history_ = history;
		redraw();
	}
	[[nodiscard]] bool available() const { return history_ != nullptr && (redo_ ? history_->canRedo() : history_->canUndo()); }
	/// The press's act: one step, false if there is none.
	bool press();
	/// Redraws when what `available` answers has moved.
	void refresh();
	void draw(visage::Canvas& canvas) override;
	const char* tooltipAt(visage::Point) const override;
	/// It walks the history, not a device's control.
	void offeredControls(std::vector<Offered>&) const override {}

private:
	bool redo_;
	bool shown_ = false;
	EditHistory* history_ = nullptr;
};

class TerrainCluster final : public visage::Frame {
public:
	/// A part of the last row and the width it takes.
	struct RowPart {
		visage::Frame* frame = nullptr;
		float width = 0.0f;
		float height = 0.0f;
	};
	struct Parts {
		visage::Frame* pad = nullptr;
		visage::Frame* rotate = nullptr;               ///< drawn over the pad's top right
		float rotateHeight = 0.0f;
		std::array<visage::Frame*, 3> place {};        ///< Zone, Offset, Gamma
		std::vector<RowPart> verbs;                    ///< Like and Mutate, then the travel
		float padHeight = 160.0f;                      ///< a device with room may give the map more
	};
	static constexpr float kWidth = 300.0f;
	static constexpr float kPadHeight = 160.0f;
	static constexpr float kBoxHeight = 18.0f;
	static constexpr float kRowHeight = 22.0f;
	static constexpr float kHeaderHeight = 20.0f;
	static constexpr float kGap = 4.0f;
	static constexpr float kRotateWidth = 96.0f;
	static constexpr float kInset = 6.0f;
	/// The height for a pad `padHeight` tall.
	static constexpr float heightFor(float padHeight) { return kHeaderHeight + padHeight + kGap + kBoxHeight + kGap + kRowHeight; }
	static constexpr float kHeight = kHeaderHeight + kPadHeight + kGap + kBoxHeight + kGap + kRowHeight;

	explicit TerrainCluster(Parts parts);
	/// Lets the old parts go and takes these, for an owner that rebuilds them (a device with a tab per terrain). The old
	/// frames must still be alive; the owner destroys them afterwards.
	void rebind(Parts parts);
	void resized() override;
	void draw(visage::Canvas& canvas) override;
	void setHistory(EditHistory* history);
	void refresh();
	/// The box drawn over the pad, in the pad's own coordinates (the pad keeps its marks clear of it).
	std::function<void(visage::Bounds)> onInset;

	[[nodiscard]] HistoryButton& undoForTest() { return undo_; }
	[[nodiscard]] HistoryButton& redoForTest() { return redo_; }

private:
	void adopt();
	Parts parts_;
	HistoryButton undo_ { false };
	HistoryButton redo_ { true };
};

} // namespace feathers::ui
