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
#include "plugin/ui/fx_card.h"
#include "plugin/ui/knob.h"
#include "plugin/ui/switch_chip.h"
#include "plugin/ui/widget_registry.h"

#include <memory>
#include <vector>

// MURMURATION'S CARD — every control, and nothing else yet (the flock's picture is the next step: it needs the
// birds' positions published from the audio thread, which this version does not do).
//
//                                                [Roost]     freeze the buffer
//   (◯) FLOCK  (◯) COHESION  (◯) FEAR  (◯) REGROUP  (◯) MIX       the flock and how it behaves
//   (◯) ALTITUDE  (◯) WINGSPAN  (◯) DEPTH  (◯) SEED                where it plays: pitch, pan, delay
//
// WHAT REACHES WHAT, because the reachability guard takes this card's word: Roost — a chip; every other control a
// knob; Enabled — the square in the head, drawn by `FxCard` and answered here. There is no expanded view
// (`hasExpanded = false`), so the card is the whole device.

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

	const device::Descriptor* descriptor() const override { return &fx::murmuration::kDescriptor; }
	const backplane::DeviceHost* deviceHost() const override { return &host_; }
	DeviceInstanceId device() const override { return device_; }

	static constexpr float kPad = 10.0f;
	static constexpr float kRowGap = 8.0f;
	static constexpr float kKnobDiameter = Knob::kEngineRailDiameter;
	static constexpr float kCellHeight = Knob::columnHeight(kKnobDiameter);
	static constexpr float kSwitchHeight = 18.0f;
	static constexpr float kChipWidth = 58.0f;
	static constexpr size_t kKnobsPerRow = 5;

	[[nodiscard]] static float openHeight();
	[[nodiscard]] static constexpr float foldedHeight() { return kSlotHeadHeight; }

	//-- test seams ---------------------------------------------------------------------------------//
	[[nodiscard]] visage::Frame* widgetForTest(fx::murmuration::Param p) const;

private:
	device::Modulatable* enableModulatable() override;
	[[nodiscard]] DeviceControl& control(fx::murmuration::Param p) const;
	void layOut();

	backplane::DeviceHost& host_;
	DeviceInstanceId device_ = kNoInstance;
	Notifier* notifier_ = nullptr;

	mutable std::vector<std::unique_ptr<DeviceControl>> controls_;
	std::unique_ptr<SwitchChip> roost_;
	std::vector<std::unique_ptr<Knob>> knobs_;
	ModState* mod_ = nullptr;
	EditHistory* history_ = nullptr;
};

} // namespace feathers::ui
