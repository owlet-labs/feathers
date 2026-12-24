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
#include "fx/murmuration/murmuration_types.h"
#include "plugin/ui/controls.h"
#include "plugin/ui/device_control.h"
#include "plugin/ui/expanded_overlay.h"
#include "plugin/ui/flock_view.h"
#include "plugin/ui/knob.h"
#include "plugin/ui/mode_value_cell.h"
#include "plugin/ui/switch_chip.h"
#include "plugin/ui/trig_pad.h"
#include "plugin/ui/value_box.h"
#include "plugin/ui/wet_highpass_control.h"
#include "plugin/ui/widget_registry.h"

#include <memory>
#include <string>
#include <vector>

// MURMURATION'S WINDOW — its own layout, not the card stretched (`docs/design/device-ui.md`): the flock large with the
// same handles, then the controls in labelled groups, and the master strip along the bottom with Mix last.
//
//   [ Grains | Taps ]
//   ┌───────────────────────────────────────────────────────────────┐
//   │  the flock, large — Wingspan ◀ ▶, Altitude ▲ ▼, Reaction ○        │
//   └───────────────────────────────────────────────────────────────┘
//   FLOCK                                 SPACE                  GRAINS
//   [Flock] (◯)Cohesion [Regroup] [Seed]   (◯)Depth (◯)Distance   [Grain] (◯)Envelope [Steps ▾] (◯)Reverse (◯)Harmonics
//   LINGER                                  REGEN                        MOTION
//   (◯)Linger [Arp ▾] [Sync ▾] (◯)Rate      (◯)Regen (◯)Tone [Startle]   [Motion ▾] (◯)Rate (◯)Depth
//   TWIN                                     SWARM
//   (◯)Twin (◯)Pitch [Key] (◯)Spread (◯)Var   (◯)Size Var (◯)Swoop (◯)Ratchet   (Var and Swarm hidden in Taps;
//   with Key on, Semis takes Pitch's cell)
//   (Linger's Rate in Free only. Arp and Motion are mode cells: the dropdown is the kind, and each kind keeps a value of
//   its own — an arp's -1..1, a motion's unbounded coordinate.)
//   ─────────────────────────────────────────────────────────────────
//   [Roost] (◉) [Notes]                       (◯)HP Wet [Sub Thru]   (◯)Mix   (the Trig's pad and Notes: what else
//                                                                           startles the flock, besides a hit)
//
// Every control the card offers is here (Wingspan, Altitude and Reaction as the same handles), and Flock and Seed besides.
// The grain group is hidden in Taps. The window is clamped, not scrolled: its minimum size holds every control.

namespace feathers::ui {

class MurmurationExpanded final : public ExpandedView {
public:
	MurmurationExpanded(backplane::DeviceHost& host, WidgetRegistry& registry, DeviceInstanceId id, Notifier* notifier = nullptr);
	MurmurationExpanded(backplane::DeviceHost&, WidgetRegistry&, size_t, Notifier* = nullptr) = delete;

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
	static constexpr float kSwitchHeight = 18.0f;
	static constexpr float kChipWidth = 64.0f;
	static constexpr float kPictureHeight = 240.0f;
	/// THE GROUPS' CELLS: Flock 4 (Flock, Cohesion, Regroup, Seed), Space 2 (Depth, Distance), Grains 5 (Grain Size,
	/// Envelope, Steps, Reverse, Harmonics) — eleven cells and two gaps, the widest row; under them Linger 4 (Linger, Arp,
	/// Sync, Rate), Regen 3 (Regen, Tone, Startle) and Motion 3 (Motion, Rate, Depth); under those Twin 3 (Twin, Pitch,
	/// Spread).
	/// HARMONICS' CELL, the last of the first row: HARMONICS is the one caption a 60 px cell cuts (it needs 69 at the
	/// caption's size and tracking), so its cell is wider and the row with it.
	static constexpr float kHarmonicsCell = 70.0f;
	static constexpr float kContentWidth = 10.0f * kCell + kHarmonicsCell + 2.0f * kGroupGap; // the first row, the widest

	//-- test seams ---------------------------------------------------------------------------------//
	[[nodiscard]] visage::Frame* widgetForTest(fx::murmuration::Param p) const;
	[[nodiscard]] FlockView* viewForTest() const { return view_.get(); }

private:
	[[nodiscard]] DeviceControl& control(fx::murmuration::Param p) const;
	[[nodiscard]] bool isLive(fx::murmuration::Param p) const;
	void layOut();
	void refreshHp();

	backplane::DeviceHost& host_;
	DeviceInstanceId device_ = kNoInstance;
	Notifier* notifier_ = nullptr;
	int laidOutMode_ = -1;
	float groupsY_ = 0.0f;  ///< where the group labels sit, for `draw`
	float stripY_ = 0.0f;   ///< where the master strip's rule is drawn
	bool grainsShown_ = true;
	int laidOutSync_ = -1;

	mutable std::vector<std::unique_ptr<DeviceControl>> controls_;
	std::unique_ptr<SegmentedControl> mode_;
	std::unique_ptr<FlockView> view_;
	std::unique_ptr<ValueBox> flock_;
	std::unique_ptr<Knob> cohesion_;
	std::unique_ptr<ValueBox> regroup_;
	std::unique_ptr<ValueBox> seed_;
	std::unique_ptr<Knob> depth_;
	std::unique_ptr<Knob> distance_;
	std::unique_ptr<ValueBox> grain_;
	std::unique_ptr<Knob> envelope_;
	std::unique_ptr<ValueBox> steps_;
	std::unique_ptr<Knob> reverse_;
	std::unique_ptr<Knob> harmonics_;
	std::unique_ptr<Knob> swoop_;
	std::unique_ptr<Knob> ratchet_;
	float swarmX_ = 0.0f; ///< where the Swarm group starts
	std::unique_ptr<Knob> regen_;
	std::unique_ptr<Knob> tone_;
	std::unique_ptr<SwitchChip> startle_;
	std::unique_ptr<ModeValueCell> motion_;
	std::unique_ptr<Knob> motionRate_;
	std::unique_ptr<Knob> motionDepth_;
	float motionX_ = 0.0f; ///< where the Motion group starts
	std::unique_ptr<Knob> twin_;
	std::unique_ptr<Knob> twinPitch_;
	std::unique_ptr<Knob> twinSpread_;
	std::unique_ptr<Knob> twinVar_;
	std::unique_ptr<Knob> twinSemis_;
	std::unique_ptr<SwitchChip> twinKey_;
	int laidOutTwinKey_ = -1;
	std::unique_ptr<Knob> grainVar_;
	float twinY_ = 0.0f; ///< where the Twin group's label sits
	std::unique_ptr<SwitchChip> roost_;
	std::unique_ptr<TrigPad> trig_;      ///< the Trig's pad: a press, or a route, startles the flock
	std::unique_ptr<SwitchChip> notes_; ///< Notes: a played note startles it
	std::unique_ptr<Knob> linger_;
	std::unique_ptr<ModeValueCell> arp_;
	std::unique_ptr<ValueBox> sync_;
	std::unique_ptr<Knob> rate_;
	std::unique_ptr<WetHighpassControl> hp_; ///< HP Wet and Sub Thru, the house element
	std::unique_ptr<Knob> mix_;
	float lingerY_ = 0.0f; ///< where the Linger group's label sits
	float regenX_ = 0.0f;  ///< where the Regen group starts
};

} // namespace feathers::ui
