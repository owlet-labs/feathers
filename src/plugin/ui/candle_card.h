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
#include "plugin/ui/fx_card.h"
#include "plugin/ui/knob.h"
#include "plugin/ui/switch_chip.h"
#include "plugin/ui/trig_pad.h"
#include "plugin/ui/value_box.h"
#include "plugin/ui/widget_registry.h"

#include <memory>
#include <vector>

// CANDLE'S CARD — the candle is the hero (`CONCEPT.md`; layout A, picked 2026-12-24 after `docs/design/device-ui.md`).
//
//   [Freeze|Melt|Stop]   [ Burn ]       the wick, and how long the wax lasts (at its top, Hold); in Stop, Stop Time
//                                       (how long the tape takes to stop) in the same slot
//   ┌────────────────────────────┐
//   │       ◆ (flame: Heat)       │      THE HERO (`CandleView`): the candle as a wireframe cylinder drawn from the
//   │ 10k ┤ (‿‿‿)                 │      engine, a ring per band coloured rose to gold, the drips, the blobs, the pool
//   │  1k ┤ (‿‿‿) ┊◇              │      turning like a record; the flame (Heat) and the pool (Pool) are its handles,
//   │ 100 ┤ (‿‿‿)                 │      each a ModHandle, so they take modulation and need no knob beside them.
//   │   ((( ═══ )))  ◆ (Pool)     │
//   └────────────────────────────┘
//   (◦)DRIP  (◦)BLOBS  (◦)HALO  (◦)MIX  how the candle runs, how often it sheds, where around you, how much of it
//   (◉) [Hits]             [Catch]      what lights it, and the one control the wick has of its own: Catch in Freeze,
//                                       Splat in Melt (a light knocks a blob off there), Restart in Stop ("Cut" at 0)
//
// Every other control is the window's (`CandleExpanded`), which offers every control here and those.
//
// WHAT REACHES WHAT, because the reachability guard takes this card's word: Wick — a segmented control; Burn (Wax),
// Stop Time, Catch, Splat and Restart — value boxes; Hits — a switch chip; Trig — the pad; Heat and Pool — gestures on the picture (Freeze and Melt); the
// rest knobs; Enabled — the square in the head, drawn by `FxCard` and answered here.

namespace feathers::ui {

class CandleCard final : public FxCard {
public:
	CandleCard(backplane::DeviceHost& host, WidgetRegistry& registry, DeviceInstanceId id, Notifier* notifier = nullptr);
	CandleCard(backplane::DeviceHost&, WidgetRegistry&, size_t, Notifier* = nullptr) = delete;

	void drawContent(visage::Canvas& canvas) override;
	void drawHeadExtras(visage::Canvas& canvas) override;
	bool headEnabled() const override;
	void resized() override;
	float laneHeightAt(float) const override;
	float laneExtent(float cross) const override;
	void setModulation(ModState* mod, EditHistory* history) override;
	void foldedChanged() override;
	bool updateContent() override;

	const device::Descriptor* descriptor() const override { return &fx::candle::kDescriptor; }
	const backplane::DeviceHost* deviceHost() const override { return &host_; }
	DeviceInstanceId device() const override { return device_; }

	static constexpr float kPad = 10.0f;
	static constexpr float kRowGap = 8.0f;
	static constexpr float kKnobDiameter = 30.0f;
	static constexpr float kCellHeight = Knob::columnHeight(kKnobDiameter);
	static constexpr float kSegmentHeight = 18.0f;
	static constexpr float kWaxWidth = 46.0f;
	static constexpr float kPadCell = 22.0f;
	static constexpr float kChipWidth = 52.0f;
	static constexpr float kFeedChipWidth = 40.0f; ///< Hits and Notes, two beside the wick's box
	static constexpr float kModeWidth = 60.0f;
	static constexpr size_t kCells = 4;

	[[nodiscard]] static float openHeight() { return kCardUnitHeight; }
	[[nodiscard]] static constexpr float foldedHeight() { return kSlotHeadHeight; }

	//-- test seams ---------------------------------------------------------------------------------//
	[[nodiscard]] visage::Frame* widgetForTest(fx::candle::Param p) const;
	[[nodiscard]] CandleView* viewForTest() const { return view_.get(); }

private:
	device::Modulatable* enableModulatable() override;
	[[nodiscard]] DeviceControl& control(fx::candle::Param p) const;
	[[nodiscard]] int wick() const;
	void layOut();

	backplane::DeviceHost& host_;
	DeviceInstanceId device_ = kNoInstance;
	Notifier* notifier_ = nullptr;
	int laidOutWick_ = -1;

	mutable std::vector<std::unique_ptr<DeviceControl>> controls_;
	std::unique_ptr<SegmentedControl> wick_;
	std::unique_ptr<ValueBox> wax_;      ///< Burn, Freeze's and Melt's top-row box
	std::unique_ptr<ValueBox> stopTime_; ///< Stop's, in the same slot
	std::unique_ptr<CandleView> view_;
	std::unique_ptr<Knob> drip_;
	std::unique_ptr<Knob> blobs_;
	std::unique_ptr<Knob> halo_;
	std::unique_ptr<Knob> mix_;
	std::unique_ptr<TrigPad> trig_;
	std::unique_ptr<SwitchChip> hits_;
	std::unique_ptr<SwitchChip> notes_;
	std::unique_ptr<ValueBox> catch_;   ///< Freeze's
	std::unique_ptr<ValueBox> splat_;   ///< Melt's
	std::unique_ptr<ValueBox> restart_; ///< Stop's
	ModState* mod_ = nullptr;
	EditHistory* history_ = nullptr;
};

/// A CANDLE VALUE BOX, printing through the device's own text (`candle::kTextOps`: Wax's "Hold" at its top, Restart's
/// "Cut" at its bottom), on the card and in the window alike — a plain box prints by the unit alone.
[[nodiscard]] std::unique_ptr<ValueBox> candleBox(DeviceControl& control, std::string label);
/// THE TRIG PAD's FIRE COUNT for a Candle: every light the engine counts (`candle::Reading::LightSeq`).
[[nodiscard]] bool candleLightFires(const backplane::DeviceHost& host, DeviceInstanceId id, uint32_t& fires);

} // namespace feathers::ui
