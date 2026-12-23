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

#include "backplane/device_host.h"
#include "fx/pond/pond_types.h"
#include "plugin/ui/controls.h"
#include "plugin/ui/device_control.h"
#include "plugin/ui/expanded_overlay.h"
#include "plugin/ui/knob.h"
#include "plugin/ui/pond_view.h"
#include "plugin/ui/switch_chip.h"
#include "plugin/ui/value_box.h"
#include "plugin/ui/wet_highpass_control.h"
#include "plugin/ui/widget_registry.h"

#include <memory>
#include <string>
#include <vector>

// POND'S WINDOW — its own layout, not the card stretched (`docs/design/device-ui.md`): the pond large with the same
// handles, then the controls in labelled groups, and the master strip along the bottom with Mix last.
//
//   ┌─────────────────────────────────────────────────────────┐
//   │  the pond, large — the stone ● and the floats L R        │
//   └─────────────────────────────────────────────────────────┘
//   WATER
//   [Size] [Key] [Square | Round] (◯)Length (◯)Surface [Decay] (◯)Murk     (Semis in Size's cell while Key is on;
//   STONE                     FLOATS                                       Length hidden for a Round pond)
//   (◯)Throw (◯)Splash (◯)Rain  (◯)Bob (◯)Rate    [Seed]
//   ─────────────────────────────────────────────────────────
//   [Still]                              (◯)HP Wet [Sub Thru]   (◯)Mix
//
// Every control the card offers is here (the stone and floats as the same handles), and the rest besides. The window is
// clamped, not scrolled: its minimum size holds every control.

namespace feathers::ui {

class PondExpanded final : public ExpandedView {
public:
	PondExpanded(backplane::DeviceHost& host, WidgetRegistry& registry, DeviceInstanceId id, Notifier* notifier = nullptr);
	PondExpanded(backplane::DeviceHost&, WidgetRegistry&, size_t, Notifier* = nullptr) = delete;

	void draw(visage::Canvas& canvas) override;
	void resized() override;
	bool updateContent() override;
	visage::Point minimumSize() const override;
	visage::Point maximumSize() const override;
	std::string title() const override;
	void modulationBound(ModState* mod, EditHistory* history) override;

	static constexpr float kPad = 14.0f;
	static constexpr float kRowGap = 10.0f;
	static constexpr float kKnobDiameter = Knob::kEngineRailDiameter;
	static constexpr float kCellHeight = Knob::columnHeight(kKnobDiameter);
	static constexpr float kCell = 60.0f;
	static constexpr float kGroupGap = 24.0f;
	static constexpr float kLabelHeight = 12.0f;
	static constexpr float kChipWidth = 64.0f;
	static constexpr float kPictureHeight = 260.0f;
	/// THE WIDEST ROW, Water's: Size, Key, Shore (two cells), Length, Surface, Decay, Murk.
	static constexpr float kContentWidth = 8.0f * kCell;

	//-- test seams ---------------------------------------------------------------------------------//
	[[nodiscard]] visage::Frame* widgetForTest(fx::pond::Param p) const;
	[[nodiscard]] PondView* viewForTest() const { return view_.get(); }

private:
	[[nodiscard]] DeviceControl& control(fx::pond::Param p) const;
	[[nodiscard]] bool isLive(fx::pond::Param p) const;
	void layOut();
	void refreshHp();

	backplane::DeviceHost& host_;
	DeviceInstanceId device_ = kNoInstance;
	Notifier* notifier_ = nullptr;
	int laidOutKey_ = -1;
	int laidOutShore_ = -1;
	float waterY_ = 0.0f;  ///< where the group labels sit, for `draw`
	float stoneY_ = 0.0f;
	float floatsX_ = 0.0f;
	float stripY_ = 0.0f;

	mutable std::vector<std::unique_ptr<DeviceControl>> controls_;
	std::unique_ptr<PondView> view_;
	std::unique_ptr<ValueBox> size_;
	std::unique_ptr<ValueBox> semis_;
	std::unique_ptr<SwitchChip> key_;
	std::unique_ptr<SegmentedControl> shore_;
	std::unique_ptr<Knob> length_;
	std::unique_ptr<Knob> surface_;
	std::unique_ptr<ValueBox> decay_;
	std::unique_ptr<Knob> murk_;
	std::unique_ptr<Knob> throw_;
	std::unique_ptr<Knob> splash_;
	std::unique_ptr<Knob> rain_;
	std::unique_ptr<Knob> bob_;
	std::unique_ptr<Knob> bobRate_;
	std::unique_ptr<ValueBox> seed_;
	std::unique_ptr<SwitchChip> still_;
	std::unique_ptr<WetHighpassControl> hp_; ///< HP Wet and Sub Thru, the house element
	std::unique_ptr<Knob> mix_;
};

} // namespace feathers::ui
