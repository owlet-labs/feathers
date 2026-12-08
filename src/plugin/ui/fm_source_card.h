/*
 * Copyright © 2026 Owlet Records
 *
 * This file is part of Feathers.
 *
 * Feathers is free software: you can redistribute it and/or modify it under the terms of the GNU
 * General Public License as published by the Free Software Foundation,
 * either version 3 of the License, or (at your option) any later version.
 *
 * Feathers is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 * without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with Feathers. If not, see
 * <https://www.gnu.org/licenses/>.
 */

#pragma once

#include "backplane/device_host.h"
#include "fx/fmsource/fm_source_types.h"
#include "plugin/ui/controls.h"
#include "plugin/ui/device_control.h"
#include "plugin/ui/fm_wave_picture.h"
#include "plugin/ui/fx_card.h"
#include "plugin/ui/knob.h"
#include "plugin/ui/value_box.h"
#include "plugin/ui/widget_registry.h"

#include <array>
#include <memory>
#include <vector>

// THE FM SOURCE'S CARD — an oscillator as an ordinary card in a chain. The wave is the picture and the control (four handles: Sine, Triangle, Saw, Square), the pitch is four value boxes (Oct, Semi, Coarse,
// Fine: whole numbers for the first two), and Level and Phase are knobs; Noise has Colour and Level, Sub has Level and an Octave switch. Which of them show follows the source's Kind (hidden, not greyed).
//
//   [ Basic Shapes v ]          the source's kind (a menu); its on switch is the card head's
//   ┌────────────────────────┐
//   │ the wave, four handles │
//   └────────────────────────┘
//   [Oct] [Semi]              pitch: two rows of two at a card's width
//   [Coarse] [Fine]
//   (Level) (Phase)

namespace feathers::ui {

class FmSourceCard final : public FxCard {
public:
	FmSourceCard(backplane::DeviceHost& host, WidgetRegistry& registry, DeviceInstanceId id, Notifier* notifier = nullptr);
	/// **A LANE OR A SLOT IS NOT AN ID** — see `GenericCard`.
	FmSourceCard(backplane::DeviceHost&, WidgetRegistry&, size_t, Notifier* = nullptr) = delete;

	void drawContent(visage::Canvas& canvas) override;
	void drawHeadExtras(visage::Canvas& canvas) override;
	bool headEnabled() const override;
	void resized() override;
	float laneHeightAt(float) const override;
	float laneExtent(float cross) const override;
	void setModulation(ModState* mod, EditHistory* history) override;
	void foldedChanged() override;
	bool updateContent() override;

	const device::Descriptor* descriptor() const override { return &fx::fmsource::kDescriptor; }
	const backplane::DeviceHost* deviceHost() const override { return &host_; }
	DeviceInstanceId device() const override { return device_; }

	static constexpr float kPad = 10.0f;
	static constexpr float kTopPad = 6.0f;
	static constexpr float kRowGap = 8.0f;
	static constexpr float kKindHeight = 22.0f;
	static constexpr float kPictureHeight = 74.0f;
	static constexpr float kBoxHeight = 34.0f;
	static constexpr float kBoxGap = 4.0f;
	static constexpr float kKnobDiameter = Knob::kEngineRailDiameter;
	static constexpr float kCellHeight = Knob::columnHeight(kKnobDiameter);
	static constexpr float kSwitchHeight = 22.0f;

	/// THE OPEN HEIGHT FOR A KIND (0 Basic Shapes, 1 Noise, 2 Sub): the head, the kind box, then what that kind shows.
	[[nodiscard]] static float openHeight(int kind);
	[[nodiscard]] static constexpr float foldedHeight() { return kSlotHeadHeight; }

	//-- test seams ---------------------------------------------------------------------------------//
	[[nodiscard]] std::vector<fx::fmsource::Param> addressedParamsForTest() const;
	/// THE FRAME THAT DRIVES A CONTROL, or null (the picture stands for the four shapes).
	[[nodiscard]] visage::Frame* widgetForTest(fx::fmsource::Param p) const;
	[[nodiscard]] FmWavePicture* pictureForTest() const { return picture_.get(); }

private:
	device::Modulatable* enableModulatable() override;
	[[nodiscard]] DeviceControl& control(fx::fmsource::Param p) const;
	[[nodiscard]] int kindNow() const;
	void layOut();

	backplane::DeviceHost& host_;
	DeviceInstanceId device_ = kNoInstance;
	Notifier* notifier_ = nullptr;
	int laidOutKind_ = -1;

	mutable std::vector<std::unique_ptr<DeviceControl>> controls_;
	std::unique_ptr<ValueBox> kind_;
	std::unique_ptr<FmWavePicture> picture_;
	/// OCT, SEMI, COARSE, FINE.
	std::array<std::unique_ptr<ValueBox>, 4> pitch_;
	std::unique_ptr<Knob> level_;
	std::unique_ptr<Knob> phase_;
	std::unique_ptr<Knob> color_;
	std::unique_ptr<SegmentedControl> octave_;
	ModState* mod_ = nullptr;
	EditHistory* history_ = nullptr;
};

} // namespace feathers::ui