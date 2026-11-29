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
#include "plugin/ui/menu_anchor.h"

#include <array>
#include <functional>
#include <memory>
#include <string>
#include <vector>

// THE HOSTED PLUGIN'S CARD — what a plugin that wrote nothing for us looks like (rung 0 of the native face). Not a knob list: a HEADER that says whose plugin this is, one
// line of status with a "+" at its end, and under them the PARAMETERS IN USE, each a knob with its ring and menu: added by the user, taken by a running assign, or with a
// route or a host pin on it. The user never manages the device's bank of controls (`fx::plugin::Intent`):
// - A MODULATION ASSIGN is the editor's own: while a source is armed, a parameter the user takes hold of in the plugin's editor appears here, lit, and the amount is
//   dragged on its knob as on any other.
// - "+" opens the plugin's editor and offers "Add to card" or "Expose to host"; the next touch does it. A second press cancels.
// - A knob's right-click offers what every control's does (routes, expose to host) and "Remove from card".
// The frame around the plugin's editor glows while a touch is wanted; Escape there cancels, an assign included. A touch with nothing wanted lights the control the
// parameter already has. A full bank says so under the status line. A placeholder for a blocklisted plugin says, in the same room, why and where to clear it.
//
// WHAT REACHES WHAT, because the reachability guard takes this card's word: every control on the card is a knob. The "+" is not a parameter.

namespace feathers::ui {

class PluginButton;

class PluginCard final : public FxCard {
public:
	PluginCard(backplane::DeviceHost& host, WidgetRegistry& registry, DeviceInstanceId id, Notifier* notifier = nullptr);
	/// **A LANE OR A SLOT IS NOT AN ID** — see `GenericCard`.
	PluginCard(backplane::DeviceHost&, WidgetRegistry&, size_t, Notifier* = nullptr) = delete;
	~PluginCard() override;

	void drawContent(visage::Canvas& canvas) override;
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
	static constexpr float kKnobDiameter = 26.0f;
	static constexpr float kAddWidth = 22.0f;
	static constexpr size_t kColumns = 4;
	static constexpr size_t kMaxRows = 4;
	static constexpr float kCellHeight = Knob::columnHeight(kKnobDiameter) + 4.0f;
	static constexpr size_t kNoCell = static_cast<size_t>(-1);

	/// THE ROOM FOR A BLOCKLISTED PLUGIN'S REASON, between the status line and the cells: none otherwise.
	static constexpr float kNoticeLine = 11.0f;
	static constexpr size_t kNoticeLines = 4;
	[[nodiscard]] float noticeHeight() const { return noticeShown().empty() ? 0.0f : static_cast<float>(kNoticeLines) * kNoticeLine + kRowGap; }

	/// THE CARD'S HEIGHT FOR `rows` ROWS OF CELLS; it grows as parameters come into use (one row to start, four at most: sixteen).
	[[nodiscard]] static float heightForRows(size_t rows);
	[[nodiscard]] static float maxHeight() { return heightForRows(kMaxRows); }
	[[nodiscard]] size_t rowsNeeded() const;
	[[nodiscard]] static constexpr float foldedHeight() { return kSlotHeadHeight; }

	/// WHAT THE CARD SHOWS, by name, for the cases: the plugin's name, the status line, the lines under it, how many knobs are on the face and where each control's is.
	[[nodiscard]] const std::string& nameShown() const noexcept { return face_.name; }
	[[nodiscard]] const std::string& statusShown() const noexcept { return face_.status; }
	/// The room under the status line: a blocklisted plugin's reason, or the full bank's message (too long for the line).
	[[nodiscard]] const std::string& noticeShown() const noexcept {
		return face_.notice.empty() && face_.status == fx::plugin::kBankFullMessage ? face_.status : face_.notice;
	}
	[[nodiscard]] size_t knobsShown() const;
	[[nodiscard]] bool openButtonShown() const;
	[[nodiscard]] visage::Bounds cellBounds(size_t cell) const;
	/// The cell bank control `k` sits in, or `kNoCell` when it is not on the card.
	[[nodiscard]] size_t cellOf(size_t k) const;
	[[nodiscard]] int selectedShown() const noexcept { return face_.selected; }
	/// Null when there is no "+" on the face.
	[[nodiscard]] visage::Frame* addButtonForTest() const;
	/// What a press on "+" opens, built and not shown.
	[[nodiscard]] visage::PopupMenu addMenu();
	static constexpr int kAddToCard = 1;
	static constexpr int kAddExposed = 2;
	/// THE GESTURES, as a hand makes them: press the open-editor control, and press "+".
	void pressOpenForTest() { toggleEditor(); }
	void pressAddForTest() { pressAdd(); }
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
	void pressAdd();
	/// A pick from the "+" menu: the editor opened if it is not, and the intent set.
	void want(fx::plugin::Intent intent);
	/// WHAT THE EDITOR AND THE DEVICE OWE EACH OTHER, on the card's beat: the assign as the device's intent, an Escape in the plugin's frame as the assign's end, a host
	/// pin the device asked for, and a full bank said aloud.
	void syncIntent();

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
	uint32_t drawnShown_ = 0;
	size_t drawnRows_ = 1;
	fx::plugin::Intent drawnIntent_ = fx::plugin::Intent::Idle;
	int drawnSelected_ = -1;
	uint32_t refusalsSeen_ = 0;
	uint32_t escapesSeen_ = 0;
	bool drawnEditorOpen_ = false;
	bool drawnEditorAvailable_ = false;
	uint32_t glowGiven_ = 0;

	mutable std::vector<std::unique_ptr<DeviceControl>> controls_;
	std::vector<std::unique_ptr<Knob>> knobs_;
	std::vector<std::string> labels_;
	std::unique_ptr<PluginButton> add_;
	std::shared_ptr<void> alive_ = std::make_shared<char>(0);
	mutable std::unique_ptr<DeviceControl> enable_;
	ModState* mod_ = nullptr;
	EditHistory* history_ = nullptr;
};

} // namespace feathers::ui
