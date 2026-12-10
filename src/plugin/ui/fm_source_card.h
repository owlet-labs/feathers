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
#include "fx/wavetable/wavetable_types.h"
#include "plugin/ui/controls.h"
#include "plugin/ui/device_control.h"
#include "plugin/ui/file_dialog.h"
#include "plugin/ui/fm_warp_box.h"
#include "plugin/ui/fm_table_picture.h"
#include "plugin/ui/fm_wave_picture.h"
#include "plugin/ui/fx_card.h"
#include "plugin/ui/knob.h"
#include "plugin/ui/switch_chip.h"
#include "plugin/ui/value_box.h"
#include "plugin/ui/widget_registry.h"

#include <array>
#include <memory>
#include <string>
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
//
// IN AN FM LANE (`setPlace`) a second column holds the two WARP SLOTS: each a box that picks the type and the lane heard ("PM from B"), and its Amount. Outside an FM lane there is nothing to hear, and the column is not there.

namespace feathers::ui {

/// WHETHER A LANE'S SOUND CAN BE ROUTED INTO AN EARLIER LANE'S OSCILLATOR, and where not, why: what a warp's Amount greys by and says.
struct FmLaneSend {
	enum class State : uint8_t {
		Sends,
		NothingThere,  ///< no oscillator and no device that makes sound
		OscillatorOff, ///< its Oscillator is switched off and nothing else makes sound
		NotPerNote,    ///< `device`, which makes the sound, does not run per note
		Latent,        ///< `device`, which makes the sound, delays it
	};
	State state = State::NothingThere;
	bool hasPoly = false; ///< `device` has a Poly switch that is off
	bool before = false;  ///< sends, and effects follow `device`: the modulation is taken ahead of them
	std::string device;   ///< what makes the lane's sound
	friend bool operator==(const FmLaneSend&, const FmLaneSend&) = default;
};
using FmLaneSends = std::array<FmLaneSend, 4>;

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

	const device::Descriptor* descriptor() const override { return desc_; }
	const backplane::DeviceHost* deviceHost() const override { return &host_; }
	DeviceInstanceId device() const override { return device_; }

	static constexpr float kPad = 10.0f;
	static constexpr float kTopPad = 6.0f;
	static constexpr float kRowGap = 8.0f;
	static constexpr float kKindHeight = 22.0f;
	static constexpr float kPictureHeight = 74.0f;
	static constexpr float kTableHeight = 104.0f; // the Wavetable's surface needs depth as well as height
	static constexpr float kBoxHeight = 34.0f;
	static constexpr float kBoxGap = 4.0f;
	static constexpr float kPolyWidth = 46.0f;
	/// THE WIDTH THE CARD ASKS OF A RACK LANE (no warp column there): the head (24), the card's two pads and four pitch boxes of `kMinPitchBox` with their gaps.
	static constexpr float kRackWidth = 24.0f + 2.0f * 10.0f + 4.0f * 46.0f + 3.0f * 4.0f;
	/// THE NARROWEST A PITCH BOX SHOWS ITS CAPTION AND VALUE IN: below it the four stand two by two.
	static constexpr float kMinPitchBox = 46.0f;
	static constexpr float kKnobDiameter = Knob::kEngineRailDiameter;
	static constexpr float kCellHeight = Knob::columnHeight(kKnobDiameter);
	static constexpr float kSwitchHeight = 22.0f;

	/// THE OPEN HEIGHT FOR A KIND (0 Basic Shapes, 1 Noise, 2 Sub, 3 Wavetable, laid out as Basic Shapes with a taller surface): the head, the kind box, then what that kind shows.
	[[nodiscard]] static float openHeight(int kind, float picture, float ratioRow);
	[[nodiscard]] float pictureHeight() const { return kindNow() == 3 ? kTableHeight : kPictureHeight; }
	[[nodiscard]] static constexpr float foldedHeight() { return kSlotHeadHeight; }
	static constexpr float kWarpWidth = 136.0f; // with the card's own column this still fits the narrow slot's chain (375 px)
	/// HOW TALL THE WARP COLUMN IS: two slots, each a box and an Amount.
	[[nodiscard]] static float warpColumnHeight() { return kSlotHeadHeight + kTopPad + static_cast<float>(fx::fmsource::kWarpSlots) * (kKindHeight + 4.0f + kCellHeight + kRowGap); }

	/// **WHERE THE OSCILLATOR STANDS**: its FM lane (0..3), or -1 for none; `sends`: what each lane can send to the ones before it.
	void setPlace(int lane, const FmLaneSends& sends);
	[[nodiscard]] int laneForTest() const noexcept { return lane_; }
	[[nodiscard]] FmWarpBox* warpBoxForTest(size_t slot) const { return warpBox_[slot].get(); }
	[[nodiscard]] Knob* warpAmountForTest(size_t slot) const { return warpAmount_[slot].get(); }
	/// WHETHER THE CONTROL AT THIS DEVICE PARAM INDEX IS NOW A STEREO DESTINATION (the flag and the card's gate together).
	[[nodiscard]] bool stereoDestinationForTest(size_t index) const { return controlAt(index).display().stereo; }
	[[nodiscard]] bool warpAmountLiveForTest(size_t slot) const { return amountLive_[slot]; }

	//-- test seams ---------------------------------------------------------------------------------//
	[[nodiscard]] std::vector<fx::fmsource::Param> addressedParamsForTest() const;
	/// THE FRAME THAT DRIVES A CONTROL, or null (the picture stands for the four shapes).
	[[nodiscard]] visage::Frame* widgetForTest(fx::fmsource::Param p) const;
	[[nodiscard]] FmWavePicture* pictureForTest() const { return picture_.get(); }
	/// A WAVETABLE'S PICTURE (null on an Oscillator's card, where the wave picture is null instead).
	[[nodiscard]] FmTablePicture* tablePictureForTest() const { return tablePicture_.get(); }
	/// **IMPORT THE WAV AT `path`** into this wavetable (what the dialog's answer does): on success the table is Imported and the patch is dirty; either way the notice says what happened. Whether it took.
	bool importTable(const std::string& path);
	[[nodiscard]] FmImportChip* importChipForTest() const { return import_.get(); }
	[[nodiscard]] SwitchChip* polyChipForTest() const { return poly_.get(); }
	[[nodiscard]] SwitchChip* removeFundChipForTest() const { return remove_.get(); }
	[[nodiscard]] SwitchChip* normalizeChipForTest() const { return normalize_.get(); }
	[[nodiscard]] ValueBox* stackBoxForTest(size_t i) const { return stack_[i].get(); }
	void mockForTest();
	[[nodiscard]] Knob* positionKnobForTest() const { return positionKnob(); }
	/// THE FRAME THAT DRIVES THE DEVICE'S CONTROL `index`, on either card, or null.
	[[nodiscard]] visage::Frame* frameOfForTest(size_t index) const;

private:
	device::Modulatable* enableModulatable() override;
	[[nodiscard]] DeviceControl& control(fx::fmsource::Param p) const { return controlAt(static_cast<size_t>(p)); }
	[[nodiscard]] DeviceControl& controlAt(size_t index) const;
	[[nodiscard]] int kindNow() const;
	void layOut();
	void layOutWarps(bool open);
	[[nodiscard]] uint32_t warpSignature() const;
	/// The phase warps the picture draws its cycle through, slot 1 then slot 2.
	[[nodiscard]] std::array<fmwarp::Prepared, 2> pictureWarps() const;

	backplane::DeviceHost& host_;
	DeviceInstanceId device_ = kNoInstance;
	Notifier* notifier_ = nullptr;
	int laidOutKind_ = -1;

	mutable std::vector<std::unique_ptr<DeviceControl>> controls_;
	std::unique_ptr<ValueBox> kind_;
	std::unique_ptr<FmWavePicture> picture_;
	std::unique_ptr<FmTablePicture> tablePicture_;
	std::unique_ptr<FmImportChip> import_;
	std::unique_ptr<SwitchChip> poly_; ///< the Wavetable's per-voice switch: a lane's Wavetable can send only when it is on

	FileDialog dialog_; ///< the card's own: gone with it, so an answer never reaches a card that has gone
	/// Why Position does nothing ("" when it does), its tooltip while greyed.
	std::string positionSays_;
	/// THE IMPORTED TABLE'S HOME: the instance's own storage, whatever the Oscillator's kind (a table is user data and is saved with it).
	[[nodiscard]] void* tableStorage() const { return host_.containerSurfaceOf(device_); }
	/// THE POSITION KNOB: the Oscillator's own in kind 3, or the Wavetable device's, which stands where Phase does.
	[[nodiscard]] Knob* positionKnob() const { return wavetable_ ? phase_.get() : position_.get(); }
	void chooseTable();
	void tellTable();
	/// WHICH OSCILLATOR THIS IS THE CARD OF, and where the controls both kinds have stand in its list.
	const device::Descriptor* desc_ = nullptr;
	bool wavetable_ = false;
	size_t enabledAt_ = 0, levelAt_ = 0, warpAt_ = 0;
	std::array<size_t, 4> pitchAt_ {};
	/// OCT, SEMI, COARSE, FINE.
	std::array<std::unique_ptr<ValueBox>, 4> pitch_;
	std::array<std::unique_ptr<ValueBox>, 2> ratio_; ///< the harmonic ratio, numerator and denominator (none until the device has the keys)
	std::array<size_t, 2> ratioAt_ { npos, npos };
	std::unique_ptr<SwitchChip> remove_; ///< the Wavetable's Remove Fundamental switch, on the ratio row
	std::unique_ptr<SwitchChip> normalize_; ///< the Wavetable's Frame Normalize switch, beside it (none until the device has the key)
	size_t normAt_ = npos;
	size_t tableAt_ = npos, positionAt_ = npos, removeAt_ = npos; ///< the table box, Position and Remove Fundamental in the descriptor
	std::unique_ptr<ValueBox> table_; ///< the Oscillator's Table box, beside Kind in the Wavetable kind (the Wavetable device's own box is `kind_`)
	std::unique_ptr<Knob> position_;  ///< the Oscillator's Position knob (the Wavetable kind)
	/// THE OSCILLATOR'S OWN STACK: Count, Detune and Spread, a row of three boxes under the chips (none until the device has the keys).
	std::array<std::unique_ptr<ValueBox>, 3> stack_;
	std::array<size_t, 3> stackAt_ { npos, npos, npos };
	size_t polyAt_ = npos;
	size_t mockKnobs_ = 0;
	static constexpr size_t npos = static_cast<size_t>(-1);
	[[nodiscard]] bool chipRowPresent() const noexcept { return ratio_[0] != nullptr || remove_ != nullptr || normalize_ != nullptr || mocks_.size() > mockKnobs_; }
	[[nodiscard]] bool stackRowPresent() const noexcept { return stack_[0] != nullptr || mockKnobs_ > 0; }
	/// THE ROWS UNDER THE PITCH: the chips (the ratio's boxes, Remove fundamental, Frame Normalize) and the stack's three knobs, as the device has them.
	[[nodiscard]] float ratioRowHeight() const noexcept { return (chipRowPresent() ? kBoxHeight + kBoxGap : 0.0f) + (stackRowPresent() ? kBoxHeight + kBoxGap : 0.0f); }

	bool mock_ = false;
	std::vector<std::unique_ptr<visage::Frame>> mocks_;
	std::unique_ptr<Knob> level_;
	std::unique_ptr<Knob> phase_;
	std::unique_ptr<Knob> color_;
	std::unique_ptr<SegmentedControl> octave_;
	std::array<std::unique_ptr<FmWarpBox>, fx::fmsource::kWarpSlots> warpBox_;
	std::array<std::unique_ptr<Knob>, fx::fmsource::kWarpSlots> warpAmount_;
	std::array<bool, fx::fmsource::kWarpSlots> amountLive_ {};
	int lane_ = -1;
	FmLaneSends sends_ {};
	/// The two Amounts' tooltips as their place has them (`WarpAmountControl`).
	std::array<std::string, fx::fmsource::kWarpSlots> amountSays_ {};
	uint32_t laidWarps_ = 0;
	ModState* mod_ = nullptr;
	EditHistory* history_ = nullptr;
};

} // namespace feathers::ui