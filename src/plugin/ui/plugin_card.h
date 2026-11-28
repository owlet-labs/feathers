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
#include "fx/plugin/plugin_types.h"
#include "plugin/ui/controls.h"
#include "plugin/ui/device_control.h"
#include "plugin/ui/fx_card.h"
#include "plugin/ui/knob.h"
#include "plugin/ui/widget_registry.h"

#include <array>
#include <functional>
#include <memory>
#include <string>
#include <vector>

// THE HOSTED PLUGIN'S CARD — what a plugin that wrote nothing for us looks like (rung 0 of the native face: the bank card). Not a knob list: a HEADER that says whose
// plugin this is and one line of status (missing, no editor, floating only, or what the armed assign wants), an OPEN EDITOR control beside it, and under them the BOUND
// controls, each a knob with its ring and, beneath it, its assign tag. The next unbound slot is offered as "+ assign". Nothing else is drawn: an unbound control changes
// no sound (the honesty rule), so it is not on the card.
//
// ARMING IS THE MACRO ASSIGN IDIOM, and reuses its glow and its cancel: a click on a tag arms that control (a second click disarms it, as arming a source twice does), the
// armed cell takes the armed ground (`kArmGlowAlpha` of `kModulation`), and the frame around the plugin's own editor takes the same colour for as long as it is armed. A touch of a
// parameter in the plugin binds it and disarms; Escape in the frame disarms too. A placeholder for a blocklisted plugin also says, under the status line, why and where to clear it.
//
// WHAT REACHES WHAT, because the reachability guard takes this card's word: every bound control is a knob. The open-editor control and the tags are not parameters.

namespace feathers::ui {

class PluginButton;

class PluginCard final : public FxCard {
public:
	PluginCard(backplane::DeviceHost& host, WidgetRegistry& registry, DeviceInstanceId id, Notifier* notifier = nullptr);
	/// **A LANE OR A SLOT IS NOT AN ID** — see `GenericCard`.
	PluginCard(backplane::DeviceHost&, WidgetRegistry&, size_t, Notifier* = nullptr) = delete;
	~PluginCard() override;

	void drawContent(visage::Canvas& canvas) override;
	bool headEnabled() const override { return true; }
	void resized() override;
	float laneHeightAt(float) const override;
	float laneExtent(float cross) const override;
	void setModulation(ModState* mod, EditHistory* history) override;
	void foldedChanged() override;
	bool updateContent() override;
	std::string headName() const override;

	const device::Descriptor* descriptor() const override { return &fx::plugin::kDescriptor; }
	const backplane::DeviceHost* deviceHost() const override { return &host_; }
	DeviceInstanceId device() const override { return device_; }

	static constexpr float kPad = 10.0f;
	static constexpr float kRowGap = 6.0f;
	static constexpr float kHeaderHeight = 22.0f;
	static constexpr float kTagHeight = 12.0f;
	static constexpr float kKnobDiameter = 26.0f;
	static constexpr size_t kColumns = 4;
	static constexpr size_t kMaxRows = 4;
	static constexpr float kCellHeight = Knob::columnHeight(kKnobDiameter) + kTagHeight + 2.0f;

	/// THE ROOM FOR A BLOCKLISTED PLUGIN'S REASON, between the status line and the cells: none otherwise.
	static constexpr float kNoticeLine = 11.0f;
	static constexpr size_t kNoticeLines = 4;
	[[nodiscard]] float noticeHeight() const { return face_.notice.empty() ? 0.0f : static_cast<float>(kNoticeLines) * kNoticeLine + kRowGap; }

	/// THE CARD'S HEIGHT FOR `rows` ROWS OF CELLS; it grows as controls are bound (one row to start, four at most: sixteen controls).
	[[nodiscard]] static float heightForRows(size_t rows);
	[[nodiscard]] static float maxHeight() { return heightForRows(kMaxRows); }
	[[nodiscard]] size_t rowsNeeded() const;
	[[nodiscard]] static constexpr float foldedHeight() { return kSlotHeadHeight; }

	/// WHAT THE CARD SHOWS, by name, for the cases: the plugin's name and status line, which cell is armed, how many knobs are on the face.
	[[nodiscard]] const std::string& nameShown() const noexcept { return face_.name; }
	[[nodiscard]] const std::string& statusShown() const noexcept { return face_.status; }
	[[nodiscard]] const std::string& noticeShown() const noexcept { return face_.notice; }
	[[nodiscard]] int armedShown() const noexcept { return face_.armed; }
	[[nodiscard]] size_t knobsShown() const;
	[[nodiscard]] bool openButtonShown() const;
	[[nodiscard]] visage::Bounds cellBounds(size_t cell) const;
	/// THE GESTURES, as a hand makes them: press the open-editor control, and press a cell's tag.
	void pressOpenForTest() { toggleEditor(); }
	void pressTagForTest(size_t cell) { toggleArm(cell); }
	[[nodiscard]] Knob* knobForTest(size_t k) const { return k < knobs_.size() ? knobs_[k].get() : nullptr; }

private:
	/// THE HEAD'S ENABLE SQUARE is the device's enable (a bypass), through the shared head like every card's.
	device::Modulatable* enableModulatable() override;
	/// THE SHARED EXPAND MARK IS THIS DEVICE'S "OPEN THE EDITOR": offered when the plugin has an editor, the same verb as the old body button.
	bool expandIsOwn() const override { return true; }
	bool ownExpandAvailable() const override { return editor_.available; }
	void ownExpandPressed() override { toggleEditor(); }
	[[nodiscard]] DeviceControl& control(size_t k) const;
	[[nodiscard]] void* surface() const;
	[[nodiscard]] visage::Point cellOrigin(size_t cell) const;
	void layOut();
	void refreshFace();
	void toggleEditor();
	void toggleArm(size_t cell);
	[[nodiscard]] visage::Bounds tagBounds(size_t cell) const;

	backplane::DeviceHost& host_;
	DeviceInstanceId device_ = kNoInstance;
	Notifier* notifier_ = nullptr;

	fx::plugin::FaceInfo face_ {};
	fx::plugin::EditorInfo editor_ {};
	/// WHAT THE SCREEN WAS LAST DRAWN FROM — `updateContent`'s contract.
	bool drawnValid_ = false;
	std::string drawnName_;
	std::string drawnStatus_;
	std::string drawnNotice_;
	size_t drawnBound_ = 0;
	size_t drawnRows_ = 1;
	int drawnArmed_ = -1;
	bool drawnEditorOpen_ = false;
	bool drawnEditorAvailable_ = false;
	uint32_t glowGiven_ = 0;

	mutable std::vector<std::unique_ptr<DeviceControl>> controls_;
	std::vector<std::unique_ptr<Knob>> knobs_;
	std::vector<std::string> labels_;
	mutable std::unique_ptr<DeviceControl> enable_;
	ModState* mod_ = nullptr;
	EditHistory* history_ = nullptr;
};

} // namespace feathers::ui
