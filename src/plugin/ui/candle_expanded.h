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
#include "fx/candle/candle_types.h"
#include "plugin/ui/candle_view.h"
#include "plugin/ui/controls.h"
#include "plugin/ui/device_control.h"
#include "plugin/ui/expanded_overlay.h"
#include "plugin/ui/fader_pill.h"
#include "plugin/ui/knob.h"
#include "plugin/ui/mode_value_cell.h"
#include "plugin/ui/name_chip.h"
#include "plugin/ui/pill_stack.h"
#include "plugin/ui/switch_chip.h"
#include "plugin/ui/trig_pad.h"
#include "plugin/ui/value_box.h"
#include "plugin/ui/wet_highpass_control.h"
#include "plugin/ui/widget_registry.h"

#include <bitset>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

// CANDLE'S WINDOW — its own layout, not the card stretched (`docs/design/device-ui.md`): the candle large with the same
// handles, then the controls in labelled groups, and the master strip along the bottom with Mix last.
//
//   ┌──────────────────────────────────────────────────────────────────────────┐
//   │  the candle, large — the flame ◆ (Heat) and the pool ◆ (Pool)             │
//   └──────────────────────────────────────────────────────────────────────────┘
//   WICK                                                     HEAD
//   [Freeze|Melt|Stop] (◉) [Hits] [Catch|Restart] [Stop Time] [Back]  (◯)Halo   Catch: Freeze; Restart, Stop Time, Back: Stop
//   MELT                             BLOBS                          POOL & SMOKE
//   (◯)Heat [Burn] (◯)Drip (◯)Smear   (◯)Blobs (◯)Blob Size (◯)Splat   [Pool] (◯)Smoke    Heat, Smear, Blob Size, Pool, Smoke:
//   FLAME & RECORD                                 NOISE TONE          DUBPLATE           Freeze and Melt
//   (◯)Flicker (◯)Noise [Play] [Kind ▾] [Shape ▾]   [Filter ▾] [Grit ▾]  (◯)Cut (◯)Wear (◯)Wow   (Wear: Freeze, Melt)
//   ──────────────────────────────────────────────────────────────────────────
//   [Seed]                                        (◯)HP Wet [Sub Thru]   (◯)Mix
//
// Every control the card offers is here (Heat and Pool as the same handles, and as a knob and a box), and the rest
// besides. A control whose gate is closed is hidden, not greyed (the honesty rule). Noise Kind, the noise's Shape, its
// Filter and its Grit are each a kind with a value per kind (Marble Run's Clack Material; the UI guide's rule), so each a
// `ModeValueCell`. The window is clamped, not scrolled.

namespace feathers::ui {

class CandleExpanded final : public ExpandedView {
public:
	CandleExpanded(backplane::DeviceHost& host, WidgetRegistry& registry, DeviceInstanceId id, Notifier* notifier = nullptr);
	CandleExpanded(backplane::DeviceHost&, WidgetRegistry&, size_t, Notifier* = nullptr) = delete;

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
	static constexpr float kStackGap = 6.0f; ///< two in one cell: between them
	static constexpr float kPillHeight = 18.0f; ///< a fader pill alone in a cell
	static constexpr float kChipWidth = 64.0f;
	static constexpr float kSegmentHeight = 18.0f;
	static constexpr float kPictureHeight = 260.0f;
	/// THE WIDEST ROW, the third: ten cells in three groups.
	static constexpr float kContentWidth = 10.0f * kCell + 2.0f * kGroupGap;

	//-- test seams ---------------------------------------------------------------------------------//
	[[nodiscard]] visage::Frame* widgetForTest(fx::candle::Param p) const;
	[[nodiscard]] CandleView* viewForTest() const { return view_.get(); }

private:
	[[nodiscard]] DeviceControl& control(fx::candle::Param p) const;
	[[nodiscard]] bool isLive(fx::candle::Param p) const;
	/// A KIND CELL: the kind's dropdown (`names`) and a follower box for each kind's own value, from `firstValue` on.
	[[nodiscard]] std::unique_ptr<ModeValueCell> kindCell(fx::candle::Param kind, const char* caption,
	                                                      std::span<const char* const> names, fx::candle::Param firstValue);
	void layOut();
	void refreshHp();
	void refreshChannels();
	void refreshClock();
	/// WHICH GATED CONTROLS ARE LIVE, a bit a control: what the layout shows and hides by.
	using StateKey = std::bitset<static_cast<size_t>(fx::candle::Param::kCount)>;
	[[nodiscard]] StateKey stateKey() const;

	backplane::DeviceHost& host_;
	DeviceInstanceId device_ = kNoInstance;
	Notifier* notifier_ = nullptr;
	std::optional<StateKey> laidOutKey_; ///< none until the first layout
	float wickY_ = 0.0f; ///< where the group labels sit, for `draw`
	float headX_ = 0.0f;
	float lightX_ = 0.0f;
	float meltY_ = 0.0f;
	float blobsX_ = 0.0f;
	float poolX_ = 0.0f;
	float recordY_ = 0.0f;
	float toneX_ = 0.0f;
	float dubX_ = 0.0f;
	float stripY_ = 0.0f;
	float mixerX_ = 0.0f;
	float mixerY_ = 0.0f;

	mutable std::vector<std::unique_ptr<DeviceControl>> controls_;
	std::unique_ptr<CandleView> view_;
	std::unique_ptr<SegmentedControl> wick_;
	std::unique_ptr<TrigPad> trig_;
	std::unique_ptr<SwitchChip> hits_;
	std::unique_ptr<SwitchChip> notes_;
	std::unique_ptr<Knob> soak_;
	std::unique_ptr<SwitchChip> poolTrack_;
	std::unique_ptr<ValueBox> toneOn_;
	std::unique_ptr<SwitchChip> clock_;
	std::unique_ptr<SwitchChip> poisson_;
	std::unique_ptr<ValueBox> rate_;
	std::unique_ptr<ValueBox> catch_;
	std::unique_ptr<ValueBox> restart_;
	std::unique_ptr<ValueBox> stopTime_;
	std::unique_ptr<SwitchChip> back_;
	std::unique_ptr<Knob> halo_;
	std::unique_ptr<Knob> heat_;
	std::unique_ptr<ValueBox> wax_;
	std::unique_ptr<Knob> drip_;
	std::unique_ptr<Knob> smear_;
	std::unique_ptr<Knob> blobs_;
	std::unique_ptr<Knob> blobSize_;
	std::unique_ptr<Knob> splat_;
	std::unique_ptr<ValueBox> pool_;
	std::unique_ptr<Knob> smoke_;
	std::unique_ptr<Knob> flicker_;
	std::unique_ptr<Knob> noise_;
	std::unique_ptr<Knob> waxLevel_;
	std::unique_ptr<Knob> blobLevel_;
	std::unique_ptr<Knob> smokeLevel_;
	std::unique_ptr<PillStack> env_; ///< before play_, its child: play_ is destroyed first
	std::unique_ptr<SwitchChip> play_;
	std::unique_ptr<ModeValueCell> noiseKind_;   ///< the kind, and each kind's own value as a follower box
	std::unique_ptr<PillStack> shape_;           ///< the noise's shape: Density, Size and Ambient, three pills in one cell
	std::unique_ptr<ModeValueCell> noiseFilter_; ///< the noise's filter, each kind its own value
	std::unique_ptr<ModeValueCell> grit_;        ///< the noise's grit, each kind its own value
	std::unique_ptr<Knob> cut_;
	std::unique_ptr<Knob> wear_;
	std::unique_ptr<Knob> wow_;
	std::unique_ptr<ValueBox> seed_;
	std::unique_ptr<FaderPill> hpWet_;    ///< HP Wet and Sub Thru, one cell
	std::unique_ptr<SwitchChip> subThru_;
	std::unique_ptr<Knob> splatLevel_;
	std::unique_ptr<Knob> dryLevel_;
	std::unique_ptr<Knob> mix_;
	// THE NAME CHIPS, the knobs' children: declared after every knob, so they go first.
	std::array<std::unique_ptr<SwitchChip>, 7> nameChips_ {};
	std::array<Knob*, 7> namedKnobs_ {};
	std::array<fx::candle::Param, 7> namedParams_ {};
};

} // namespace feathers::ui
