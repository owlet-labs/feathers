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
#include "plugin/ui/flock_view.h"
#include "plugin/ui/fx_card.h"
#include "plugin/ui/knob.h"
#include "plugin/ui/switch_chip.h"
#include "plugin/ui/value_box.h"
#include "plugin/ui/widget_registry.h"

#include <memory>
#include <vector>

// MURMURATION'S CARD — the flock is the hero; the card is what the main usage story reaches for (`CONCEPT.md`), laid
// out after `docs/design/device-ui.md` (picked: handles on the picture, and a window for the rest).
//
//   [ Grains | Taps ]               [Roost]    how the birds play, and the freeze
//   ┌──────────────▲─────────────────┐
//   ◀   · ·  ╭──○──╮   ·   ·         ▶          THE HERO (`FlockView`): Wingspan ◀ ▶, Altitude ▲ ▼ (Grains only) and
//   │  ·     │  +  │     ·           │          Reaction's circle ○ are handles on it — each a ModHandle, so it takes
//   └──────────────▼─────────────────┘          modulation and needs no knob beside it
//   (◯) COHESION (◯) DEPTH (◯) LINGER (◯) MIX   what the flock does, how far back it plays, how long it lives, how much
//   [Regroup 600ms] [Grain 60ms]  (◯) REGEN     the times you aim for as boxes (Grain Size Grains only), and the echo
//
// In Taps Grain Size hides (the honesty rule). Regen, not Envelope, has the row's knob: it is heard in both modes and
// is a usage-story step of its own (echoes), where Envelope is a grain's fine shape — the window's. Flock, Seed and
// Envelope are the window's (`MurmurationExpanded`), which offers every control here and those.
//
// WHAT REACHES WHAT, because the reachability guard takes this card's word: Mode — a segmented control; Roost — a
// chip; Wingspan, Altitude, Reaction — gestures on the picture; Regroup and Grain Size — value boxes; the rest knobs;
// Enabled — the square in the head, drawn by `FxCard` and answered here.

namespace feathers::ui {

class MurmurationCard final : public FxCard {
public:
	MurmurationCard(backplane::DeviceHost& host, WidgetRegistry& registry, DeviceInstanceId id, Notifier* notifier = nullptr);
	MurmurationCard(backplane::DeviceHost&, WidgetRegistry&, size_t, Notifier* = nullptr) = delete;

	void drawContent(visage::Canvas& canvas) override;
	void drawHeadExtras(visage::Canvas& canvas) override;
	bool headEnabled() const override;
	void resized() override;
	float laneHeightAt(float) const override;
	float laneExtent(float cross) const override;
	void setModulation(ModState* mod, EditHistory* history) override;
	void foldedChanged() override;
	bool updateContent() override;

	const device::Descriptor* descriptor() const override { return &fx::murmuration::kDescriptor; }
	const backplane::DeviceHost* deviceHost() const override { return &host_; }
	DeviceInstanceId device() const override { return device_; }

	static constexpr float kPad = 10.0f;
	static constexpr float kRowGap = 8.0f;
	static constexpr float kKnobDiameter = Knob::kEngineRailDiameter;
	static constexpr float kCellHeight = Knob::columnHeight(kKnobDiameter);
	static constexpr float kSwitchHeight = 18.0f;
	static constexpr float kChipWidth = 58.0f;
	static constexpr size_t kCells = 4;
	/// THE KNOB ROW'S COLUMNS, as shares of the body: four equal ones are 49 px on the card, and COHESION needs 60 at
	/// the caption's size and tracking. So Cohesion takes 62, Depth 44, Linger 46 and Mix (with Regen under it) the 44
	/// left.
	static constexpr float kKnobShare[4] = { 0.316f, 0.2245f, 0.2347f, 0.2248f };

	[[nodiscard]] static float openHeight();
	[[nodiscard]] static constexpr float foldedHeight() { return kSlotHeadHeight; }

	//-- test seams ---------------------------------------------------------------------------------//
	[[nodiscard]] visage::Frame* widgetForTest(fx::murmuration::Param p) const;
	[[nodiscard]] FlockView* viewForTest() const { return view_.get(); }

private:
	device::Modulatable* enableModulatable() override;
	[[nodiscard]] DeviceControl& control(fx::murmuration::Param p) const;
	[[nodiscard]] bool isLive(fx::murmuration::Param p) const;
	void layOut();

	backplane::DeviceHost& host_;
	DeviceInstanceId device_ = kNoInstance;
	Notifier* notifier_ = nullptr;
	int laidOutMode_ = -1;

	mutable std::vector<std::unique_ptr<DeviceControl>> controls_;
	std::unique_ptr<SegmentedControl> mode_;
	std::unique_ptr<SwitchChip> roost_;
	std::unique_ptr<FlockView> view_;
	std::unique_ptr<Knob> cohesion_;
	std::unique_ptr<Knob> depth_;
	std::unique_ptr<Knob> linger_;
	std::unique_ptr<Knob> mix_;
	std::unique_ptr<ValueBox> regroup_;
	std::unique_ptr<ValueBox> grain_;
	std::unique_ptr<Knob> regen_;
	ModState* mod_ = nullptr;
	EditHistory* history_ = nullptr;
};

} // namespace feathers::ui
