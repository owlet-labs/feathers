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
#include "plugin/ui/device_control.h"
#include "plugin/ui/fx_card.h"
#include "plugin/ui/knob.h"
#include "plugin/ui/pond_view.h"
#include "plugin/ui/switch_chip.h"
#include "plugin/ui/value_box.h"
#include "plugin/ui/widget_registry.h"

#include <memory>
#include <vector>

// POND'S CARD — the pond is the hero, as large as the card lets it be (`CONCEPT.md`; layout picked 2026-12-23 from
// three after `docs/design/device-ui.md`: "big pond, one row").
//
//   [Size 110 Hz] [Decay 1.5 s] [Still]     the pond's note (Semis in its place while Key is on), how long it rings,
//   ┌──────────────────────────────────┐    and the freeze
//   │  ░▒▓▒░   ● stone    ░▒░          │    THE HERO (`PondView`): the water as the engine's modes move it; the stone and
//   │ ◁L      ░▒▓▓▒░        R▷         │    the two floats are its handles — each a two-axis ModHandle, so it takes
//   │    ░▒░          ░▒▓▒░            │    modulation and needs no knob beside it
//   └──────────────────────────────────┘
//   (◯) SURFACE (◯) MURK (◯) RAIN (◯) MIX   what the water is, how dark its tail, the weather, how much of it
//
// Shore, Length, Key, Throw, Splash, Bob and its Rate, HP Wet, Sub Thru and Seed are the window's (`PondExpanded`),
// which offers every control here and those.
//
// WHAT REACHES WHAT, because the reachability guard takes this card's word: Size, Semis and Decay — value boxes;
// Still — a chip; the stone's and floats' X and Y — gestures on the picture; the rest knobs; Enabled — the square in
// the head, drawn by `FxCard` and answered here.

namespace feathers::ui {

class PondCard final : public FxCard {
public:
	PondCard(backplane::DeviceHost& host, WidgetRegistry& registry, DeviceInstanceId id, Notifier* notifier = nullptr);
	PondCard(backplane::DeviceHost&, WidgetRegistry&, size_t, Notifier* = nullptr) = delete;

	void drawContent(visage::Canvas& canvas) override;
	void drawHeadExtras(visage::Canvas& canvas) override;
	bool headEnabled() const override;
	void resized() override;
	float laneHeightAt(float) const override;
	float laneExtent(float cross) const override;
	void setModulation(ModState* mod, EditHistory* history) override;
	void foldedChanged() override;
	bool updateContent() override;

	const device::Descriptor* descriptor() const override { return &fx::pond::kDescriptor; }
	const backplane::DeviceHost* deviceHost() const override { return &host_; }
	DeviceInstanceId device() const override { return device_; }

	static constexpr float kPad = 10.0f;
	static constexpr float kRowGap = 8.0f;
	static constexpr float kKnobDiameter = Knob::kEngineRailDiameter;
	static constexpr float kCellHeight = Knob::columnHeight(kKnobDiameter);
	static constexpr float kChipWidth = 50.0f;
	static constexpr size_t kCells = 4;

	[[nodiscard]] static float openHeight() { return kCardUnitHeight; }
	[[nodiscard]] static constexpr float foldedHeight() { return kSlotHeadHeight; }

	//-- test seams ---------------------------------------------------------------------------------//
	[[nodiscard]] visage::Frame* widgetForTest(fx::pond::Param p) const;
	[[nodiscard]] PondView* viewForTest() const { return view_.get(); }

private:
	device::Modulatable* enableModulatable() override;
	[[nodiscard]] DeviceControl& control(fx::pond::Param p) const;
	[[nodiscard]] bool isLive(fx::pond::Param p) const;
	void layOut();

	backplane::DeviceHost& host_;
	DeviceInstanceId device_ = kNoInstance;
	Notifier* notifier_ = nullptr;
	int laidOutKey_ = -1;
	int laidOutShore_ = -1;

	mutable std::vector<std::unique_ptr<DeviceControl>> controls_;
	std::unique_ptr<ValueBox> size_;
	std::unique_ptr<ValueBox> semis_;
	std::unique_ptr<ValueBox> decay_;
	std::unique_ptr<SwitchChip> still_;
	std::unique_ptr<PondView> view_;
	std::unique_ptr<Knob> surface_;
	std::unique_ptr<Knob> murk_;
	std::unique_ptr<Knob> rain_;
	std::unique_ptr<Knob> mix_;
	ModState* mod_ = nullptr;
	EditHistory* history_ = nullptr;
};

} // namespace feathers::ui
