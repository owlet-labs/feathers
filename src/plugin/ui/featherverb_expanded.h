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

#include "plugin/ui/device_preset_provider.h"
#include "plugin/ui/featherverb_meter.h"
#include "plugin/ui/file_dialog.h"
#include "plugin/ui/generic_expanded.h"
#include "fx/conv/ir_browse.h"
#include "plugin/ui/ir_view.h"
#include "plugin/ui/featherverb_cloud_view.h"
#include "plugin/ui/item_stepper.h"
#include "plugin/ui/master_strip.h"
#include "plugin/ui/preset_browser.h"

#include <memory>

namespace feathers::fx::featherverb {
class Featherverb;
}

namespace feathers::ui {

class Knob;
class OwnedControl;
class SwitchChip;

//--------------------------------------------------------------------------------------------------//
// FEATHERVERB'S WINDOW (the story is `fx/featherverb/CONCEPT.md`): pick an engine, set its length, darken or brighten
// it, set Mix. Top to bottom:                                                                        //
//   - the ENGINE dropdown and what it is;                                                            //
//   - the WET CLOUD (`FeatherverbCloud`), High pass and Low pass on it, the meter beside it;         //
//   - SPACE (Size, Room, Predelay, Matrix, Character) and TONE (Decay, Damping);                     //
//   - the CONVOLUTION strip, always there: mode, impulse browser, Lite, the impulse (`IrView`), and  //
//     Blend, Predelay, Feedback, Stretch;                                                            //
//   - the master strip (HP Wet, Sub Thru, Width, Balance, Dub, Mix), Oversample and Input beside it.             //
// The cells are `GenericExpanded`'s own, seated here (`drawnBySubclass` names them all), so binding,  //
// modulation and printing are the grid's. Stretch and Lite are not parameters (they rebuild the IR). //
//--------------------------------------------------------------------------------------------------//
//
// The device is reached through `DeviceHost::containerSurfaceOf`, asked afresh every time: a leaf with a
// body is filed there (`device::BodyOps`), and the instance is replaced whole by a patch load.
class FeatherverbExpanded final : public GenericExpanded {
public:
	FeatherverbExpanded(backplane::DeviceHost& host, WidgetRegistry& registry, DeviceInstanceId id,
	                    const device::Descriptor& desc, Notifier* notifier = nullptr);
	~FeatherverbExpanded() override;

	void draw(visage::Canvas& canvas) override;
	void resized() override;
	[[nodiscard]] visage::Point minimumSize() const override;
	/// THE WIDTH IS OPEN, THE HEIGHT IS NOT: the cloud and the impulse are drawn across it.
	[[nodiscard]] visage::Point maximumSize() const override;
	bool updateContent() override;


	/// **THE IMPULSE BROWSER** (forward/back arrows):
	/// step to the previous or next IR in the current file's folder (`conv::irFilesBeside`, wrapping, skipping any
	/// that will not load), or list them all from the name. Nothing to browse on the generated room.
	[[nodiscard]] bool canBrowse() const;
	bool stepIr(int step);
	bool showIrList();
	/// The list's rows, the current one marked "X" — what `showIrList` shows.
	[[nodiscard]] std::vector<std::string> irListForTest() const;
	/// A choice as the list prints it: "Generated · Plate", or the file's name.
	static std::string labelOf(const fx::conv::IrChoice& choice);
	/// The browser (`ItemStepper`), for a case pressing its arrows; the arrows' x in ITS coordinates.
	[[nodiscard]] ItemStepper& stepperForTest() const;
	static float prevArrowXForTest();
	static float nextArrowXForTest();

	/// **CHOOSE A FOLDER**: the list ends in "Choose
	/// folder...", which opens a menu that walks the disk a level at a time (`conv::folderRows`) — at the next tick, because
	/// the list's own menu is still closing when it is chosen. "Use this folder" loads the folder's first impulse that
	/// loads, and the arrows then walk that folder.
	static constexpr int kChooseFolderAction = 0;
	/// **THE OS'S OWN DIALOGS**: "Load IR..." picks one
	/// audio file, "Choose folder..." a folder (`ui::FileDialog`, async; the answer arrives on the message thread). Where
	/// no dialog can be shown (`FileDialog::available`), Load IR... is greyed and Choose folder... falls back to the menu.
	static constexpr int kLoadIrAction = 1;
	void loadIrFromDialog();
	void chooseFolderFromDialog();
	[[nodiscard]] FileDialog& fileDialogForTest() { return irDialog_; }

	/// **THE PRESETS: FEATHERS' OWN BROWSER, THIS DEVICE'S BANK** (the reverb reuses the preset browser
	/// rather than growing its own) — the one SKLITTER's panel holds, in the title row. A preset carries the controls AND the body: the
	/// IR by name, its markers, stretch, envelope and Lite (`device_preset.cpp` carries a leaf's body). "Init" is the
	/// declared defaults and the generated Room.
	[[nodiscard]] visage::Frame* titleAccessory() const override { return presets_.get(); }
	[[nodiscard]] PresetBrowser& presetBrowserForTest() const { return *presets_; }
	/// The folder the browser walks: the loaded file's, else the last browsed, else the fixed one.
	[[nodiscard]] std::string browseFolder() const;
	/// Browse `folder`. False, with a note in the strip, when nothing in it will load.
	bool useFolder(const std::string& folder);
	/// The folder a menu will open at on the next tick; empty when none waits.
	[[nodiscard]] const std::string& pendingFolderMenuForTest() const { return pendingFolderMenu_; }

	/// TEST SEAMS.
	[[nodiscard]] IrView& irViewForTest() const { return *view_; }
	[[nodiscard]] Knob& stretchKnobForTest() const { return *stretch_; }
	[[nodiscard]] SwitchChip& liteChipForTest() const { return *lite_; }
	/// The words the strip shows.
	[[nodiscard]] std::string stripTextForTest() const { return stripText(); }
	/// THE METER BESIDE INPUT (backlog LA, `featherverb_meter.h`): where it sits, and what it draws.
	[[nodiscard]] visage::Bounds meterBoundsForTest() const { return meterBounds(); }
	[[nodiscard]] featherverb_meter::Fractions meterForTest() const { return featherverb_meter::read(ownHost(), deviceId()); }

	[[nodiscard]] FeatherverbCloud& cloudForTest() const { return *cloud_; }
	[[nodiscard]] MasterStrip& masterForTest() const { return *master_; }
	[[nodiscard]] visage::Frame* widgetForTest(fx::featherverb::Param p) const { return cellOf(static_cast<size_t>(p)); }
	/// The group headings the window paints itself, for the layout check.
	[[nodiscard]] std::vector<visage::Bounds> headingBoundsForTest() const;

	static constexpr float kWidth = 720.0f;
	static constexpr float kHeight = 644.0f;
	static constexpr float kCloudY = 38.0f;
	static constexpr float kCloudHeight = 306.0f;
	static constexpr float kMeterWidth = 52.0f;
	static constexpr float kHeadingY = 348.0f;
	static constexpr float kKnobY = 366.0f;
	static constexpr float kConvY = 448.0f;
	static constexpr float kViewY = 476.0f;
	static constexpr float kViewHeight = 82.0f;
	static constexpr float kViewWidth = 424.0f;
	/// The bottom row is taller than the strip's own height: its knobs are the window's.
	static constexpr float kMasterHeight = 72.0f;
	static constexpr float kMasterY = kHeight - kMasterHeight;
	static constexpr float kKnobDiameter = 40.0f;
	static constexpr float kConvKnobDiameter = 30.0f;
	static constexpr float kStepperWidth = 182.0f;
	static constexpr float kArrowW = 16.0f;
	static constexpr float kNameW = 150.0f;

protected:
	[[nodiscard]] bool drawnBySubclass(size_t index) const override;
	void drawBodyExtras(visage::Canvas& canvas) override;

private:
	/// Puts `fx::featherverb::tipFor` over the four controls whose text depends on a Choice, when a Choice moved (see the .cpp).
	void applyTips();
	int drawnTips_ = -1; // the key the tips were last put for; -1 until the first tick
	class IrSource;
	[[nodiscard]] fx::featherverb::Featherverb* verb() const;
	/// **THE BODY MOVED** — an IR loaded, chosen or reshaped here, through the surface, which no host verb
	/// carries; so the host is told (`DeviceHost::bodyEdited`, backlog JV). After an edit the device took.
	void bodyEdited() { ownHost().bodyEdited(deviceId()); }
	/// What the browser walks now, where it is in it, and a step onto one entry (false if it would not load).
	[[nodiscard]] std::vector<fx::conv::IrChoice> choices() const;
	[[nodiscard]] fx::conv::IrChoice currentChoice() const;
	bool apply(const fx::conv::IrChoice& choice);
	[[nodiscard]] std::string stripText() const;
	/// Grey what Conv Off leaves without effect; true if anything changed.
	bool applyEnables();
	[[nodiscard]] visage::Bounds meterBounds() const;
	featherverb_meter::Fractions shownMeter_ {};

	std::unique_ptr<IrSource> source_;
	std::unique_ptr<ItemStepper> stepper_;
	std::string shownIrKey_;
	std::unique_ptr<IrView> view_;
	std::unique_ptr<Knob> stretch_;
	std::unique_ptr<OwnedControl> liteControl_;
	std::unique_ptr<SwitchChip> lite_;
	std::string shownStrip_;
	int shownMode_ = -1;
	/// THE LAST FOLDER BROWSED (a file's), kept while a generated room runs — `choices`.
	mutable std::string lastFolder_;
	bool shownLite_ = false;
	/// The folder menu to open at the next `updateContent`, set by the list's action and by a step into a folder.
	std::string pendingFolderMenu_;
	void showFolderMenu(const std::string& folder);
	std::unique_ptr<FeatherverbCloud> cloud_;
	std::unique_ptr<MasterStrip> master_; // holds cells the base owns: emptied by the destructor
	int shownEngine_ = -1;
	/// Sub Thru, greyed by what HP Wet, Dub and Mix say. True if it moved.
	bool applySubThru();
	bool subThruLive_ = true;
	std::unique_ptr<DevicePresetProvider> presetProvider_;
	std::unique_ptr<PresetBrowser> presets_; // after its provider, so destroyed before it
	/// LAST, so it is destroyed FIRST: an open dialog is cancelled and its callback never reaches a panel half gone.
	FileDialog irDialog_;
};

} // namespace feathers::ui
