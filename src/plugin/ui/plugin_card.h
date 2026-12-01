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
#include "plugin/ui/knob_list.h"
#include "plugin/ui/switch_chip.h"
#include "plugin/ui/widget_registry.h"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

// THE HOSTED PLUGIN'S CARD — what a plugin that wrote nothing for us looks like. A HEADER that says whose plugin this is (its expand mark opens the plugin's own
// editor), then:
// - THE PARAMETER LAST TOUCHED, in the plugin's editor or in the list, PINNED at the top in the list's own row;
// - EVERY PARAMETER OF THE PLUGIN (automatable, not hidden, in its order) as a list of tiny knobs that scrolls (`KnobList`), in a card of one size in either flow.
// An "In use" switch on the head leaves in the list only the rows something stands on (a route, a host pin or automation), in the same order; the pinned row is
// not filtered. It is a view: nothing of it is saved.
// A line above the pinned row says what is wrong (missing, no editor, a full bank), and is not there otherwise.
//
// A ROW IS A CONTROL LIKE ANY OF OURS. While nothing stands on its parameter it reads and sets the plugin directly. A route dragged onto it, or "Expose to host",
// takes one of the device's bank controls (`fx::plugin::acquireControl`), and the row is that control from then on, with its ring, its route menu and its host mark.
// The user never sees the bank. While a source is armed the frame around the plugin's editor glows; Escape there ends the assign.
//
// WHAT REACHES WHAT, because the reachability guard takes this card's word: every row on the face is a knob over a parameter of the hosted plugin, and drives a
// bank control of this device once it has one. The device has no window of its own (the plugin's editor is the plugin's).

namespace feathers::ui {

using PluginWindowMenu = std::function<void(const SlotMenuOrigin&)>; // `hosted_window.h`

class PluginRowControl;

class PluginCard final : public FxCard, private KnobListSource {
public:
	PluginCard(backplane::DeviceHost& host, WidgetRegistry& registry, DeviceInstanceId id, Notifier* notifier = nullptr);
	/// **A LANE OR A SLOT IS NOT AN ID** — see `GenericCard`.
	PluginCard(backplane::DeviceHost&, WidgetRegistry&, size_t, Notifier* = nullptr) = delete;
	~PluginCard() override;

	void drawContent(visage::Canvas& canvas) override;
	void resized() override;
	float laneHeightAt(float width) const override;
	/// A PLUGIN MAY PUBLISH ANY NUMBER OF OUTPUTS: the strip shows five rows of them at most, and in a lane that runs across, where the card's height is given,
	/// only as many as leave the list its `kListRows` rows.
	static constexpr size_t kOutputRows = 5;
	size_t outputRowCap() const override;
	float laneExtent(float cross) const override;
	void setModulation(ModState* mod, EditHistory* history) override;
	void foldedChanged() override;
	bool updateContent() override;
	std::string headName() const override;

	const device::Descriptor* descriptor() const override { return declared_ != nullptr ? declared_ : &fx::plugin::kDescriptor; }
	const backplane::DeviceHost* deviceHost() const override { return &host_; }
	DeviceInstanceId device() const override { return device_; }

	static constexpr float kPad = 10.0f;
	/// THE ROWS THE LIST SHOWS AT MOST WHERE THE CARD CHOOSES ITS HEIGHT (a lane that runs downward); the rest are scrolled to.
	static constexpr size_t kListRows = 5;
	static constexpr float kRowGap = 6.0f;
	static constexpr float kStatusHeight = 14.0f;
	/// THE ROOM FOR WHAT DOES NOT FIT THE STATUS LINE (a blocklisted plugin's reason, the full bank's message).
	static constexpr float kNoticeLine = 11.0f;
	static constexpr size_t kNoticeLines = 4;

	[[nodiscard]] static constexpr float foldedHeight() { return kSlotHeadHeight; }

	/// WHAT THE CARD SHOWS, by name, for the cases.
	[[nodiscard]] const std::string& nameShown() const noexcept { return face_.name; }
	[[nodiscard]] const std::string& statusShown() const noexcept { return face_.status; }
	[[nodiscard]] const std::string& noticeShown() const noexcept {
		return face_.notice.empty() && face_.status == fx::plugin::kBankFullMessage ? face_.status : face_.notice;
	}
	[[nodiscard]] bool openButtonShown() const;
	/// The pinned row, or null while nothing has been touched.
	[[nodiscard]] Knob* pinnedForTest() const { return pinned_ != nullptr && pinned_->isVisible() ? pinned_.get() : nullptr; }
	[[nodiscard]] float pinnedTop() const;
	[[nodiscard]] KnobList& listForTest() const { return *list_; }
	/// The head's "In use" switch, or null while the card has no parameters to filter.
	[[nodiscard]] SwitchChip* inUseForTest() const { return inUseChip_ != nullptr && inUseChip_->isVisible() ? inUseChip_.get() : nullptr; }
	[[nodiscard]] visage::Bounds headChipBounds() const override;
	void pressOpenForTest() { toggleEditor(); }

private:
	friend class PluginRowControl;
	/// THE HEAD SWITCH'S CONTROL: a view choice the card owns.
	class InUseControl final : public device::Modulatable {
	public:
		explicit InUseControl(PluginCard& card) : card_(card) {}
		const device::ParamDesc& desc() const override;
		double value() const override { return card_.inUseOnly_ ? 1.0 : 0.0; }
		void setValue(double value) override { card_.showInUseOnly(value > 0.5); }
		device::ModDisplay display() const override { return {}; }
		void setAmount(float) override {}
		void beginGesture() override {}
		void endGesture() override {}
		std::string text() const override { return card_.inUseOnly_ ? "On" : "Off"; }

	private:
		PluginCard& card_;
	};
	static constexpr float kChipWidth = 44.0f;
	static constexpr float kChipHeight = 14.0f;
	void showInUseOnly(bool only);
	/// The listed parameters something stands on, read again; true when they are other ones than before.
	bool syncInUse();
	/// The list's item `item` as a row of the device's list.
	[[nodiscard]] size_t rowOfItem(size_t item) const { return inUseOnly_ ? shownRows_[item] : item; }

	/// THE HEAD'S ENABLE SQUARE is the device's enable (a bypass), through the shared head like every card's.
	device::Modulatable* enableModulatable() override;
	/// THE HEAD'S "..." MARK, which every card paints for itself over the shared frame.
	void drawHeadExtras(visage::Canvas& canvas) override;
	/// THE SHARED EXPAND MARK IS THIS DEVICE'S "OPEN THE EDITOR": offered when the plugin has an editor.
	bool expandIsOwn() const override { return true; }
	bool ownExpandAvailable() const override { return editor_.available; }
	void ownExpandPressed() override { toggleEditor(); }
	// the list's source: the plugin's parameters
	[[nodiscard]] size_t count() const override;
	device::Modulatable& bind(size_t slot, size_t item) override;
	[[nodiscard]] bool held(size_t slot) const override;
	[[nodiscard]] std::string name(size_t item) const override;

	[[nodiscard]] DeviceControl& control(size_t k) const;
	[[nodiscard]] PluginRowControl& row(size_t slot) const;
	[[nodiscard]] void* surface() const;
	void layOut();
	/// Where the list starts: under the pinned row and the rule below it.
	[[nodiscard]] float listTop() const;
	/// The height that fits the rows there are: the head, any line of status, the pinned row, up to `kListRows` rows (the line saying nothing is in use
	/// where that view is empty) and the outputs' strip.
	[[nodiscard]] float fittedHeight(float width) const;
	/// Tells the lane when that height has changed.
	void syncExtent();
	void refreshFace();
	void toggleEditor();
	/// This card's answer to the head of its plugin's window (empty while the lane gave it no menu): it goes with the card.
	const std::shared_ptr<PluginWindowMenu>& windowMenu();
	/// WHAT THE EDITOR AND THE DEVICE OWE EACH OTHER, on the card's beat: the running assign to the device, an Escape in the plugin's frame as the assign's end, and a
	/// full bank said aloud.
	void syncAssign();
	/// The drags made on controls in the plugin's own editor while assigning, applied to our controls as a hand on our knob would.
	void takeGuestDrags();
	void endGuestDrag();
	/// The hands the plugin's own editor put on a declared control, each recorded as an undo step.
	void takeGuestHands();
	/// The control a drag in the plugin's editor is on, and the amount it began from.
	DeviceControl* guestDrag_ = nullptr;
	float guestAnchor_ = 0.0f;
	bool syncPinned();

	backplane::DeviceHost& host_;
	DeviceInstanceId device_ = kNoInstance;
	/// A DECLARED PLUGIN'S DESCRIPTOR (level 3; null for the Plugin device): the list, the pinned row and "In use" are then over its own controls, the ones the
	/// running plugin has.
	const device::Descriptor* declared_ = nullptr;
	std::vector<size_t> shownDeclared_;
	mutable std::vector<std::unique_ptr<DeviceControl>> declaredControls_;
	[[nodiscard]] DeviceControl& declaredControl(size_t k) const;
	/// The parameter's id where field `field` of a declared device is one the plugin does not declare.
	[[nodiscard]] std::optional<uint32_t> plainParamOf(size_t field) const;
	Notifier* notifier_ = nullptr;

	fx::plugin::FaceInfo face_ {};
	fx::plugin::EditorInfo editor_ {};
	/// WHAT THE SCREEN WAS LAST DRAWN FROM — `updateContent`'s contract.
	bool drawnValid_ = false;
	uint64_t drawnOutputs_ = 0;
	std::string drawnName_;
	std::string drawnStatus_;
	std::string drawnNotice_;
	bool drawnEditorAvailable_ = false;
	bool drawnDeaf_ = false;
	/// A declared device's rows reach nothing now (`FaceInfo::deaf`).
	[[nodiscard]] bool deaf() const { return face_.deaf; }
	uint32_t listSeen_ = 0;
	uint32_t refusalsSeen_ = 0;
	uint32_t escapesSeen_ = 0;
	std::string pinnedName_;
	std::string pinnedText_;
	uint32_t glowGiven_ = 0;
	/// The running assign as this card holds it, and the instance it holds it on.
	std::shared_ptr<PluginWindowMenu> windowMenu_;
	std::shared_ptr<void> assignHold_;
	const void* assignOn_ = nullptr;
	/// The "In use" view: whether it is on, the ids it shows and their rows of the device's list (in the list's order), and the list they were found in.
	bool inUseOnly_ = false;
	/// The fitted height the lane was last told of.
	float toldHeight_ = 0.0f;
	std::vector<uint32_t> inUseIds_;
	std::vector<size_t> shownRows_;
	uint32_t inUseList_ = 0;
	InUseControl inUse_ { *this };
	std::unique_ptr<SwitchChip> inUseChip_;

	mutable std::array<std::unique_ptr<DeviceControl>, fx::plugin::kBankSize> controls_;
	/// One control per row widget: slot 0 is the pinned row's, the list's follow.
	mutable std::vector<std::unique_ptr<PluginRowControl>> rows_;
	std::unique_ptr<Knob> pinned_;
	std::unique_ptr<KnobList> list_;
	mutable std::unique_ptr<DeviceControl> enable_;
	ModState* mod_ = nullptr;
	EditHistory* history_ = nullptr;
};

} // namespace feathers::ui
