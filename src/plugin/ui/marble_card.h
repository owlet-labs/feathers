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
#include "plugin/ui/fx_card.h"
#include "plugin/ui/knob.h"
#include "plugin/ui/marble_view.h"
#include "plugin/ui/trig_pad.h"
#include "plugin/ui/value_box.h"
#include "plugin/ui/vertical_fader.h"
#include "plugin/ui/widget_registry.h"
#include "plugin/ui/zone_coord_cell.h"

#include <memory>
#include <vector>

// MARBLE RUN'S CARD — the track is the hero, Bounce a fader beside it (`CONCEPT.md`; layout picked 2026-12-23 from three
// after `docs/design/device-ui.md`: "track + bounce fader").
//
//   (◉) [Hits|Clock|Both|Trig]  [Levels]    the Trig's pad (lit on each fire), what drops a marble, how many ramps
//   ┌────────────────────────┐ ┃
//   │ ◆ ●                    │ ┃B           THE HERO (`MarbleView`): the run from the side, the marbles where the
//   │ ══════╲                │ ┃O           engine has them; the fall (Height) and the tilt (Slope) are its handles,
//   │        ╲═══════◆       │ ┃U           each a ModHandle, so they take modulation and need no knob beside them.
//   │   ●╱═══════            │ ┃N           BOUNCE: how springy, standing beside the bouncing it sets
//   └────────────────────────┘ ┃CE
//   (◦)SPIN  (◦)WOBBLE [B.VAR] (◦)RUMBLE    how each train bends, how even it is, how alike the marbles are, the roll
//   (◦)CLACK [ZONE·Glass] (◦)C.VAR (◦)MIX   the pile-ups: how loud, what they are made of, how alike, how much of it
//
// Rate, Poisson, Size, Sync, Height Beats, Width, HP Wet, Sub Thru and Seed are the window's (`MarbleExpanded`), which
// offers every control here and those. Clack Zone is the house's zoned coordinate, so a `ZoneCoordCell`: a box for the
// number and its zone's name as the dropdown.
//
// WHAT REACHES WHAT, because the reachability guard takes this card's word: Feed — a segmented control; Trig — the pad;
// Levels — a value box; Height and Slope — gestures on the picture; Bounce — the fader; Clack Zone — a coordinate cell;
// the rest knobs; Enabled — the square in the head, drawn by `FxCard` and answered here.

namespace feathers::ui {

class MarbleCard final : public FxCard {
public:
	MarbleCard(backplane::DeviceHost& host, WidgetRegistry& registry, DeviceInstanceId id, Notifier* notifier = nullptr);
	MarbleCard(backplane::DeviceHost&, WidgetRegistry&, size_t, Notifier* = nullptr) = delete;

	void drawContent(visage::Canvas& canvas) override;
	void drawHeadExtras(visage::Canvas& canvas) override;
	bool headEnabled() const override;
	void resized() override;
	float laneHeightAt(float) const override;
	float laneExtent(float cross) const override;
	void setModulation(ModState* mod, EditHistory* history) override;
	void foldedChanged() override;
	bool updateContent() override;

	const device::Descriptor* descriptor() const override { return &fx::marble::kDescriptor; }
	const backplane::DeviceHost* deviceHost() const override { return &host_; }
	DeviceInstanceId device() const override { return device_; }

	static constexpr float kPad = 10.0f;
	static constexpr float kRowGap = 8.0f;
	static constexpr float kKnobDiameter = 30.0f;
	static constexpr float kCellHeight = Knob::columnHeight(kKnobDiameter);
	static constexpr float kFaderWidth = 24.0f;
	static constexpr float kPadCell = 22.0f;
	static constexpr float kLevelsWidth = 46.0f;
	static constexpr float kSegmentHeight = 18.0f;
	static constexpr size_t kCells = 4;

	[[nodiscard]] static float openHeight() { return kCardUnitHeight; }
	[[nodiscard]] static constexpr float foldedHeight() { return kSlotHeadHeight; }

	//-- test seams ---------------------------------------------------------------------------------//
	[[nodiscard]] visage::Frame* widgetForTest(fx::marble::Param p) const;
	[[nodiscard]] MarbleView* viewForTest() const { return view_.get(); }

private:
	device::Modulatable* enableModulatable() override;
	[[nodiscard]] DeviceControl& control(fx::marble::Param p) const;
	void layOut();

	backplane::DeviceHost& host_;
	DeviceInstanceId device_ = kNoInstance;
	Notifier* notifier_ = nullptr;

	mutable std::vector<std::unique_ptr<DeviceControl>> controls_;
	std::unique_ptr<TrigPad> trig_;
	std::unique_ptr<SegmentedControl> feed_;
	std::unique_ptr<ValueBox> levels_;
	std::unique_ptr<MarbleView> view_;
	std::unique_ptr<VerticalFader> bounce_;
	std::unique_ptr<Knob> spin_;
	std::unique_ptr<Knob> wobble_;
	std::unique_ptr<Knob> bounceVar_;
	std::unique_ptr<Knob> rumble_;
	std::unique_ptr<Knob> clack_;
	std::unique_ptr<ZoneCoordCell> clackZone_;
	std::unique_ptr<Knob> clackVar_;
	std::unique_ptr<Knob> mix_;
	ModState* mod_ = nullptr;
	EditHistory* history_ = nullptr;
};

/// THE TRIG PAD's FIRE COUNT for a Marble Run: the engine publishes it among its readings (`marble::Reading::TrigSeq`).
[[nodiscard]] bool marbleTrigFires(const backplane::DeviceHost& host, DeviceInstanceId id, uint32_t& fires);
/// A PERCENT AS THE FADER PRINTS IT, signed off: "62".
[[nodiscard]] std::string marblePercent(double value);

} // namespace feathers::ui
