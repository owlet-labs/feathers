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
#include "plugin/ui/file_dialog.h"
#include "plugin/ui/fm_joined_cell.h"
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

/// THE SAMPLE KIND'S LOAD CHIP: a press opens the file dialog; its tooltip says what it loads and, when the oscillator is silent, why.
class FmSampleChip : public visage::Frame, public TooltipSource {
public:
	explicit FmSampleChip(std::function<void()> press);
	void setAvailable(bool available) {
		available_ = available;
		redraw();
	}
	[[nodiscard]] bool available() const noexcept { return available_; }
	/// WHAT THE TOOLTIP ADDS: the file's name, or why there is no sound.
	void setSays(std::string says) { says_ = std::move(says); }
	const char* tooltipAt(visage::Point) const override;
	void offeredControls(std::vector<Offered>&) const override {}
	void draw(visage::Canvas& canvas) override;
	/// PAINT AT (x, y) in `canvas`'s own coordinates, as the plot does under the markers; the frame then paints nothing itself.
	void paintAt(visage::Canvas& canvas, float x, float y) const;
	void setPaintedByPlot(bool on) noexcept { paintedByPlot_ = on; }
	static constexpr float kWidth = 36.0f;
	static constexpr float kHeight = 13.0f;

private:
	std::function<void()> press_;
	bool available_ = true;
	bool paintedByPlot_ = false;
	std::string says_;
	mutable std::string tip_;
};

class SampleStrip;
class SwitchChip;

/// **A FRAME A SAMPLE FILE IS DROPPED ON**: the first dropped file whose name is audio (`fx::sampler::kAudioDropRegex`, the rule the open plot takes
/// one by) goes to `load` (the card's `loadSampleFile`, the picker's own road). The Sample kind's name line and its folded mini wave are both one, so
/// every state of the card has a drop target.
class FmSampleDropFrame : public visage::Frame {
public:
	explicit FmSampleDropFrame(std::function<void(const std::string&)> load) : load_(std::move(load)) {}
	bool receivesDragDropFiles() override { return true; }
	std::string dragDropFileExtensionRegex() override;
	void dropFiles(const std::vector<std::string>& paths) override;

private:
	std::function<void(const std::string&)> load_;
};

/// **THE SAMPLE KIND'S LINE**: the file's name, or (until the next good load) "Not loaded: <reason> (<path>)", or why the oscillator is silent;
/// a file dropped on it is loaded (`FmSampleDropFrame`).
class FmSampleLine : public FmSampleDropFrame, public TooltipSource {
public:
	explicit FmSampleLine(std::function<void(const std::string&)> load);
	void setLine(std::string line, bool plays) {
		if (line != line_ || plays != plays_) {
			line_ = std::move(line);
			plays_ = plays;
			redraw();
		}
	}
	[[nodiscard]] const std::string& line() const noexcept { return line_; }
	[[nodiscard]] bool plays() const noexcept { return plays_; }
	/// THE LINE AS DRAWN: whole if it fits, else cut from its START with an ellipsis ("...sample-1091581.wav") so the name's end, which carries
	/// the extension and what tells two numbered files apart, stays readable. The tooltip carries the whole line.
	[[nodiscard]] std::string shownForTest() const;
	/// THE WIDTH THE WHOLE LINE WANTS (its text and the padding either side): the card sizes the frame to it, up to what the plot has room for.
	[[nodiscard]] float wantedWidth() const;
	static constexpr float kHeight = 13.0f;
	void draw(visage::Canvas& canvas) override;
	/// PAINT AT (x, y) in `canvas`'s own coordinates, as the plot does under the markers; the frame then paints nothing itself.
	void paintAt(visage::Canvas& canvas, float x, float y) const;
	void setPaintedByPlot(bool on) noexcept { paintedByPlot_ = on; }
	const char* tooltipAt(visage::Point) const override { return line_.c_str(); }
	void offeredControls(std::vector<Offered>&) const override {}

private:
	std::string line_;
	bool plays_ = false;
	bool paintedByPlot_ = false;
};

/// **THE SAMPLE KIND'S PICTURE**, read-only: the file's peaks (the Sampler's picture), the part Start and End play brighter, their two markers,
/// and the span shaded while Loop is on. It edits nothing (the knobs beside it do), so it offers no control. The folded card's only picture of the
/// sample, so a file dropped on it is loaded (`FmSampleDropFrame`): the folded card shows no name line to drop on.
class FmSamplePicture : public FmSampleDropFrame, public TooltipSource {
public:
	FmSamplePicture(std::function<std::vector<float>()> peaks, DeviceControl& start, DeviceControl& end, DeviceControl& loop,
	                std::function<void(const std::string&)> load);
	void draw(visage::Canvas& canvas) override;
	const char* tooltipAt(visage::Point) const override;
	void offeredControls(std::vector<Offered>&) const override {}
	/// THE PEAKS IT DRAWS NOW (a copy), for a case.
	[[nodiscard]] std::vector<float> peaksForTest() const { return peaks_ ? peaks_() : std::vector<float> {}; }
	static constexpr float kHeight = 40.0f;

private:
	std::function<std::vector<float>()> peaks_;
	DeviceControl* start_;
	DeviceControl* end_;
	DeviceControl* loop_;
};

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
	static constexpr float kRowGap = 4.0f;       ///< between one group of controls and the next
	static constexpr float kBoxGap = 3.0f;       ///< between rows of boxes, and between boxes
	static constexpr float kBottomPad = 6.0f;
	static constexpr float kKindHeight = 18.0f;
	static constexpr float kPictureHeight = 74.0f;
	static constexpr float kTableHeight = 96.0f;      // the Wavetable's surface needs depth as well as height; the warps stand under the controls and the card holds the unit's 336
	static constexpr float kBoxHeight = 18.0f;        // a compact value box: caption and number on one row
	static constexpr float kChipHeight = 18.0f;
	static constexpr float kWarpCellHeight = 30.0f;   // a warp slot: the type-and-source menu and the Amount knob in one cell
	/// THE WIDTH THE CARD ASKS OF A RACK LANE: the side head (24) and the 216 of body the rows of three compact cells are drawn in.
	static constexpr float kRackWidth = 240.0f;
	static constexpr float kKnobDiameter = Knob::kEngineRailDiameter;
	static constexpr float kCellHeight = Knob::columnHeight(kKnobDiameter);
	static constexpr float kSwitchHeight = 22.0f;

	/// THE OPEN HEIGHT FOR A KIND (0 Basic Shapes, 1 Noise, 2 Sub, 3 Wavetable, 4 Sample): the kind box, then what that kind shows, and the two warp cells under it (one form in an FM lane and in the rack).
	[[nodiscard]] float openHeightFor(int kind) const;
	[[nodiscard]] float pictureHeight() const { return kindNow() == 3 ? kTableHeight : kPictureHeight; }
	[[nodiscard]] static constexpr float foldedHeight() { return kSlotHeadHeight; }

	/// **WHERE THE OSCILLATOR STANDS**: its FM lane (0..3), or -1 for none; `sends`: what each lane can send to the ones before it.
	void setPlace(int lane, const FmLaneSends& sends);
	[[nodiscard]] int laneForTest() const noexcept { return lane_; }
	[[nodiscard]] FmWarpBox* warpBoxForTest(size_t slot) const { return warpBox_[slot].get(); }
	[[nodiscard]] Knob* warpAmountForTest(size_t slot) const { return warpAmount_[slot].get(); }
	/// THE CELL THAT HOLDS A WARP SLOT'S MENU BOX AND AMOUNT.
	[[nodiscard]] visage::Frame* warpCellForTest(size_t slot) const { return warpCell_[slot].get(); }
	/// A WARP SLOT'S VARIATION BOX (in the cell, shown only for a warp that reads one).
	[[nodiscard]] ValueBox* warpVariationForTest(size_t slot) const { return warpVar_[slot].get(); }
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
	/// A PITCH BOX (0 Oct, 1 Semi, 2 Coarse, 3 Fine): the boxes sit in two outlined cells, so the frame `widgetForTest` returns for a pitch control is the cell.
	[[nodiscard]] ValueBox* pitchBoxForTest(size_t i) const { return pitch_[i].get(); }
	/// THE RATIO CELL'S TWO FIELDS: the numerator (0) and the denominator (1).
	[[nodiscard]] ValueBox* ratioBoxForTest(size_t i) const { return ratio_[i].get(); }
	[[nodiscard]] Knob* positionKnobForTest() const { return position_.get(); }
	/// **LOAD THE FILE AT `path`** as this oscillator's sample (what the dialog's answer does): the patch is dirty on success; either way the notice says what happened. Whether it took.
	bool loadSampleFile(const std::string& path);
	/// A FILE DROPPED ON THE CARD (its name line, its mini wave, its plot): loaded by `loadSampleFile`, the outcome said in the drag trace.
	void loadDroppedSample(const std::string& path);
	[[nodiscard]] FmSampleChip* loadChipForTest() const { return load_.get(); }
	[[nodiscard]] ValueBox* sampleStartForTest() const { return sampleStart_.get(); }
	[[nodiscard]] ValueBox* sampleEndForTest() const { return sampleEnd_.get(); }
	/// THE SAMPLE KIND'S PLOT (the file with Start, End and the loop's two handles on it) and its boxes, by the control each drives.
	[[nodiscard]] SampleStrip* sampleStripForTest() const { return sampleStrip_.get(); }
	[[nodiscard]] visage::Frame* sampleBoxForTest(fx::fmsource::Param p) const;
	[[nodiscard]] ValueBox* sampleValueBoxForTest(fx::fmsource::Param p) const { return dynamic_cast<ValueBox*>(sampleBoxForTest(p)); }
	[[nodiscard]] ValueBox* sampleRootForTest() const { return sampleRoot_.get(); }
	[[nodiscard]] ValueBox* sampleLoopForTest() const { return sampleLoop_.get(); }
	/// WHAT THE SAMPLE LINE READS: the file's name, or why there is no sound.
	[[nodiscard]] const std::string& sampleLineForTest() const noexcept { return sampleLine_; }
	[[nodiscard]] FmSampleLine* sampleLineFrameForTest() const { return sampleLineFrame_.get(); }
	/// HOW MANY TIMES THE PLOT WAS REPAINTED FOR ITS NAME AND LOAD (a repaint cannot be seen headlessly: the line that delivers it counts).
	[[nodiscard]] size_t sampleOverlayToldForTest() const noexcept { return sampleOverlayTold_; }
	[[nodiscard]] FmSamplePicture* samplePictureForTest() const { return samplePicture_.get(); }
	/// WHAT THE SAMPLE PICTURES LAST DREW, and how many times the card told each to repaint (the repaint rule: the code that delivers a repaint reports it). The serial is
	/// the sample in use's (0 with none); the pictures are redrawn when the serial, the line or a control they draw moves.
	[[nodiscard]] uint64_t drawnSampleSerialForTest() const noexcept { return drawnSample_.serial; }
	[[nodiscard]] size_t samplePictureToldForTest() const noexcept { return samplePictureTold_; }
	[[nodiscard]] size_t sampleStripToldForTest() const noexcept { return sampleStripTold_; }
	/// WHAT THE FILE DIALOG'S ANSWER DOES (`chooseSample`'s callback), for a case that cannot open a dialog.
	void sampleDialogAnsweredForTest(const FileDialogResult& r);
	/// THE FRAME THAT DRIVES THE DEVICE'S CONTROL `index`, on either card, or null.
	[[nodiscard]] visage::Frame* frameOfForTest(size_t index) const;
	[[nodiscard]] SegmentedControl* sampleStyleForTest() const { return sampleStyle_.get(); }

private:
	device::Modulatable* enableModulatable() override;
	[[nodiscard]] DeviceControl& control(fx::fmsource::Param p) const { return controlAt(static_cast<size_t>(p)); }
	[[nodiscard]] DeviceControl& controlAt(size_t index) const;
	[[nodiscard]] int kindNow() const;
	void layOut();
	/// THE FILE'S NAME AND LOAD, over the plot's top corners.
	void placeSampleOverlay();
	void layOutWarps(bool open, float rackY);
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

	FileDialog dialog_; ///< the card's own: gone with it, so an answer never reaches a card that has gone
	/// Why Position does nothing ("" when it does), its tooltip while greyed.
	std::string positionSays_;
	/// THE IMPORTED TABLE'S HOME: the instance's own storage, whatever the Oscillator's kind (a table is user data and is saved with it).
	[[nodiscard]] void* tableStorage() const { return host_.containerSurfaceOf(device_); }

	void chooseTable();
	void tellTable();
	void chooseSample();
	void tellSample();
	/// THE SAMPLE KIND'S CONTROLS: the Load chip, the name line (drawn in `drawContent`), Start and End, the root key and Loop; found by key, npos on a device without them.
	std::unique_ptr<FmSampleChip> load_;
	std::unique_ptr<ValueBox> sampleStart_, sampleEnd_;
	/// THE PLOT, and the rest of the Sample's controls: under the plot the four points (Start, Loop Start, Loop End, End) and the three fades (Fade In, Crossfade, Fade Out),
	/// each a box (the modulation target, as a handle is not one); beside Level the read (Speed, Key Follow) and the play (Play, Reverse).
	std::unique_ptr<SampleStrip> sampleStrip_;
	static constexpr float kSamplePlotHeight = 64.0f;
	/// IN A ROW OF CARDS the unit's 336 holds the whole card, the warps included: the plot takes what the rows above and below it leave (the knob column, eight rows of boxes and
	/// the two warp cells come to 302 px with the pads and gaps).
	static constexpr float kRackSamplePlotHeight = 32.0f;
	/// THE PLOT'S HEIGHT: shorter in a rack's row of cards (the unit's height holds the card).
	[[nodiscard]] float samplePlotHeight() const { return laneAxis() == LaneAxis::Horizontal ? kRackSamplePlotHeight : kSamplePlotHeight; }
	static constexpr float kMiniWaveHeight = 16.0f;
	static constexpr float kMiniWaveGap = 4.0f;
	float sampleRowsY_ = 0.0f;
	/// THE POINTS' AND FADES' BOXES UNDER THEIR HANDLES (re-placed as the handles move).
	void placeSampleBoxes();
	std::unique_ptr<ValueBox> sampleLoopStart_, sampleLoopEnd_, sampleFadeIn_, sampleXfade_, sampleFadeOut_, sampleSpeed_, sampleKeyFollow_;
	std::unique_ptr<SwitchChip> samplePlay_; ///< Gated / One-shot: two states, a switch
	std::unique_ptr<SwitchChip> sampleReverse_;
	std::unique_ptr<ValueBox> sampleRoot_;
	std::unique_ptr<ValueBox> sampleLoop_; ///< Off / Forward / Ping-pong: every choice shown before one is taken (its menu)
	size_t smpRootAt_ = static_cast<size_t>(-1), smpStartAt_ = static_cast<size_t>(-1), smpEndAt_ = static_cast<size_t>(-1), smpLoopAt_ = static_cast<size_t>(-1);
	std::string sampleLine_;
	/// **WHAT THE TWO SAMPLE PICTURES (the mini wave and the strip) LAST DREW**: compared, never assumed. A swap to another file of the same name leaves the line
	/// as it was, so the line alone cannot say the picture is stale; the sample in use's serial moves with every swap, and the controls the pictures draw
	/// (Loop, Start, End, the loop's points and the crossfade) are part of it too.
	struct DrawnSample {
		uint64_t serial = 0;
		std::string line;
		double loop = -1.0, start = -1.0, end = -1.0, loopStart = -1.0, loopEnd = -1.0, crossfade = -1.0;
		friend bool operator==(const DrawnSample&, const DrawnSample&) = default;
	};
	[[nodiscard]] DrawnSample drawnSampleNow() const;
	DrawnSample drawnSample_;
	size_t samplePictureTold_ = 0;
	size_t sampleStripTold_ = 0;
	std::unique_ptr<FmSampleLine> sampleLineFrame_;
	size_t sampleOverlayTold_ = 0;
	std::unique_ptr<FmSamplePicture> samplePicture_;
	/// THE OSCILLATOR'S DESCRIPTOR, and where its controls stand in its list.
	const device::Descriptor* desc_ = nullptr;
	size_t enabledAt_ = 0, levelAt_ = 0, warpAt_ = 0;
	std::array<size_t, 4> pitchAt_ {};
	/// OCT, SEMI, COARSE, FINE.
	std::array<std::unique_ptr<ValueBox>, 4> pitch_;
	std::array<std::unique_ptr<FmJoinedCell>, 2> pitchCell_; ///< [Oct | Semi] and [Coarse | Fine], one outline each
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
	static constexpr size_t npos = static_cast<size_t>(-1);
	std::unique_ptr<FmJoinedCell> ratioCell_, stackCell_; ///< the ratio "n : d" and Stack | Detune | Spread, each one cell round its boxes
	std::array<std::unique_ptr<FmWarpCell>, fx::fmsource::kWarpSlots> warpCell_; ///< a warp slot: its menu box and its Amount in one cell
	std::unique_ptr<SwitchChip> poly_; ///< the per-note switch, the third chip beside Level and Position
	std::unique_ptr<Knob> level_;
	std::unique_ptr<Knob> phase_;
	std::unique_ptr<Knob> color_;
	std::unique_ptr<SegmentedControl> octave_;
	/// THE SAMPLE'S PLAY STYLE (Keyed, Fixed, Raw): every choice on the face, under the pitch rows of the Sample kind.
	std::unique_ptr<SegmentedControl> sampleStyle_;
	std::array<std::unique_ptr<FmWarpBox>, fx::fmsource::kWarpSlots> warpBox_;
	std::array<std::unique_ptr<Knob>, fx::fmsource::kWarpSlots> warpAmount_;
	std::array<bool, fx::fmsource::kWarpSlots> amountLive_ {};
	int lane_ = -1;
	FmLaneSends sends_ {};
	/// The two Amounts' tooltips as their place has them (`WarpAmountControl`).
	std::array<std::string, fx::fmsource::kWarpSlots> amountSays_ {};
	std::array<std::string, fx::fmsource::kWarpSlots> varSays_ {}; ///< each Variation's tooltip: what it does for the slot's warp
	std::array<std::unique_ptr<ValueBox>, fx::fmsource::kWarpSlots> warpVar_;
	uint32_t laidWarps_ = 0;
	ModState* mod_ = nullptr;
	EditHistory* history_ = nullptr;
};

} // namespace feathers::ui