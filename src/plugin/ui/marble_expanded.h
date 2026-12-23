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
#include "fx/marble/marble_types.h"
#include "plugin/ui/controls.h"
#include "plugin/ui/device_control.h"
#include "plugin/ui/expanded_overlay.h"
#include "plugin/ui/knob.h"
#include "plugin/ui/marble_view.h"
#include "plugin/ui/switch_chip.h"
#include "plugin/ui/trig_pad.h"
#include "plugin/ui/value_box.h"
#include "plugin/ui/wet_highpass_control.h"
#include "plugin/ui/widget_registry.h"
#include "plugin/ui/mode_value_cell.h"

#include <array>
#include <memory>
#include <string>
#include <vector>

// MARBLE RUN'S WINDOW — its own layout, not the card stretched (`docs/design/device-ui.md`): the run large with the same
// handles, then the controls in labelled groups, and the master strip along the bottom with Mix last.
//
//   ┌─────────────────────────────────────────────────────────┐
//   │  the run, large — the fall ◆ and the tilt ◆ as handles   │
//   └─────────────────────────────────────────────────────────┘
//   DROP
//   (◉) [Hits] [Clock] [Notes] [Rate] [Poisson] (◯)Size [Sync] [Height]          (Rate and Poisson while the clock
//   BOUNCE                                TRACK                                  drops; Height Beats in Height's cell
//   (◯)Bounce (◯)B.Var (◯)Spin (◯)Wobble  [Levels] (◯)Slope (◯)Rumble (◯)Width   while Sync is on)
//   CLACK                                 OBSTACLES              SPACE
//   (◯)Clack [Glass ▾] (◯)C.Var           [Gaps ▾] (◯)Amount     [Depth ▾] (◯)Amount
//   ─────────────────────────────────────────────────────────
//   [Seed]                               (◯)HP Wet [Sub Thru]   (◯)Mix
//
// Every control the card offers is here (Height and Slope as the same handles, Height also as a box), and the rest
// besides. The window is clamped, not scrolled: its minimum size holds every control.

namespace feathers::ui {

class MarbleExpanded final : public ExpandedView {
public:
	MarbleExpanded(backplane::DeviceHost& host, WidgetRegistry& registry, DeviceInstanceId id, Notifier* notifier = nullptr);
	MarbleExpanded(backplane::DeviceHost&, WidgetRegistry&, size_t, Notifier* = nullptr) = delete;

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
	static constexpr float kSegmentHeight = 18.0f;
	static constexpr float kPictureHeight = 240.0f;
	/// THE WIDEST ROW, Drop's: nine cells.
	static constexpr float kContentWidth = 9.0f * kCell;

	//-- test seams ---------------------------------------------------------------------------------//
	[[nodiscard]] visage::Frame* widgetForTest(fx::marble::Param p) const;
	[[nodiscard]] MarbleView* viewForTest() const { return view_.get(); }

private:
	[[nodiscard]] DeviceControl& control(fx::marble::Param p) const;
	[[nodiscard]] bool isLive(fx::marble::Param p) const;
	void layOut();
	void refreshHp();
	[[nodiscard]] int stateKey() const;

	backplane::DeviceHost& host_;
	DeviceInstanceId device_ = kNoInstance;
	Notifier* notifier_ = nullptr;
	int laidOutKey_ = -1;
	float dropY_ = 0.0f; ///< where the group labels sit, for `draw`
	float bounceY_ = 0.0f;
	float trackX_ = 0.0f;
	float clackY_ = 0.0f;
	float spaceX_ = 0.0f;
	float stripY_ = 0.0f;

	mutable std::vector<std::unique_ptr<DeviceControl>> controls_;
	std::unique_ptr<MarbleView> view_;
	std::unique_ptr<TrigPad> trig_;
	std::array<std::unique_ptr<SwitchChip>, 3> feeds_; ///< Hits, Clock, Notes: what drops a marble, each its own toggle
	std::unique_ptr<ValueBox> rate_;
	std::unique_ptr<SwitchChip> poisson_;
	std::unique_ptr<Knob> size_;
	std::unique_ptr<SwitchChip> sync_;
	std::unique_ptr<ValueBox> height_;
	std::unique_ptr<ValueBox> heightBeats_;
	std::unique_ptr<Knob> bounce_;
	std::unique_ptr<Knob> bounceVar_;
	std::unique_ptr<Knob> spin_;
	std::unique_ptr<Knob> wobble_;
	std::unique_ptr<ValueBox> levels_;
	std::unique_ptr<Knob> slope_;
	std::unique_ptr<Knob> rumble_;
	std::unique_ptr<Knob> width_;
	std::unique_ptr<Knob> clack_;
	std::unique_ptr<ModeValueCell> clackMaterial_; ///< the material, and each material's own value as a follower box
	std::unique_ptr<Knob> clackVar_;
	std::unique_ptr<ModeValueCell> obstacle_;
	std::unique_ptr<Knob> obstacleAmount_;
	std::unique_ptr<ModeValueCell> space_;
	std::unique_ptr<Knob> spaceAmount_;
	std::unique_ptr<ValueBox> seed_;
	std::unique_ptr<WetHighpassControl> hp_; ///< HP Wet and Sub Thru, the house element
	std::unique_ptr<Knob> mix_;
};

} // namespace feathers::ui
