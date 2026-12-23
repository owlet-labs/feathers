/*
 * Copyright © 2026 Owlet Records
 *
 * This file is part of Feathers.
 *
 * Feathers is free software: you can redistribute it and/or modify it under the terms of the GNU General Public
 * License as published by the Free Software Foundation, either version 3 of the License, or (at your option) any
 * later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied
 * warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with Feathers. If not, see
 * <https://www.gnu.org/licenses/>.
 */

#pragma once

#include "backplane/device_host.h"
#include "plugin/ui/controls.h"
#include "fx/tshaper/tshaper_types.h"
#include "plugin/ui/device_control.h"
#include "plugin/ui/fx_card.h"
#include "plugin/ui/knob.h"
#include "plugin/ui/switch_chip.h"
#include "plugin/ui/widget_registry.h"

#include <memory>
#include <optional>
#include <vector>

// THE TRANSIENT SHAPER'S CARD — the whole device, and its card is all there is: no expanded view exists for this
// device (`hasExpanded = false`), so every control lives here. The GAIN GRAPH spans the full width as the top row;
// BELOW it sit FOUR COLUMNS. The first is the whole device's: Amount (the master scale on all three phases), Mix
// under it, and the Clip chip under that. The other three are the three PHASES, each its AMOUNT with its TIME under
// it — so a time knob is captioned "Time" and its column says whose. All three phase amounts read the same way: up
// boosts their phase, down cuts it, centre does nothing. The graph draws what the DSP runs — the engine itself, rendered over a reference hit
// (`fx::tshaper::gainOverReferenceHit`) — as ONE curve of gain over a log time axis, on a dB axis symmetric about
// unity so boost draws above the line and cut below.
//
// THE GRAPH IS A PICTURE OF THE DEVICE, NOT A CONTROL: it offers no gestures of its own and takes no pointer (a
// press on it is the card's, as a press on any other bare part of the body); every control is a knob or the chip on
// the card, and the enable is the square in the head, drawn by `FxCard`.
//
// WHAT REACHES WHAT, because the reachability guard takes this card's word: Clip — a chip; the other eight — knobs;
// Enabled — the square in the head, answered here.

namespace feathers::ui {

/// THE GAIN GRAPH — ONE curve: the gain the device applies over the course of a reference hit, on a LINEAR time
/// axis fitted to the time knobs (`fx::tshaper::plotWindowSeconds`), with labelled time ticks. A frame, not a `ControlFace`: it draws and offers nothing; the card's knobs are the
/// controls. One curve, as Kilohearts draws it: the picture of what the device DOES, onset at the left and the
/// tails to the right, so a knob visibly bends only its own stretch of the line.
class TshaperGraph final : public visage::Frame {
public:
	/// A PICTURE TAKES NO POINTER: the hit test passes through to the card (the level meters' rule), so a press on
	/// the plot selects the card and a hover there shows nothing — there is no one control it could speak for.
	TshaperGraph() { setIgnoresMouseEvents(true, false); }

	void draw(visage::Canvas& canvas) override;

	/// WHAT THE GRAPH DRAWS — ONE point list over the log time axis: the device's gain at each point of the reference
	/// hit. Set by the card from the device's current values when they change; a test reads it back to assert the
	/// picture's numbers.
	struct Laws {
		std::vector<float> composite {}; ///< the device's gain at plotTimeAt(i, kCurvePoints, windowSeconds) — the one curve drawn
		float windowSeconds = 0.0f;      ///< the time axis's length, from plotWindowSeconds
		friend bool operator==(const Laws&, const Laws&) = default;
	};

	[[nodiscard]] const Laws& laws() const noexcept { return laws_; }
	void setLaws(Laws laws);

	/// THE PLOT'S RECTANGLE INSIDE THIS FRAME — asked by the drawing and by a case asserting it alike (the EQ
	/// graph's lesson: one number, not two that must agree).
	[[nodiscard]] visage::Bounds plotBounds() const;

	static constexpr size_t kCurvePoints = 256;

	/// **THE VERTICAL AXIS IS NORMALISED TO THE CURVE**: it spans ±axisDbFor(curve) dB about unity, the smallest
	/// step of kAxisSteps that holds the curve's largest excursion either way. Unity stays at dead centre so boost
	/// still draws above the line and cut below it; a gentle setting fills the plot instead of drawing a ripple on
	/// a flat line, and a big one (two tail phases stacked reach +24 dB) is not clipped. The current range is printed
	/// in the plot's corner, so a curve that fills the plot is never mistaken for a large one.
	static constexpr float kAxisSteps[] = { 3.0f, 6.0f, 12.0f, 18.0f, 24.0f, 36.0f };
	[[nodiscard]] static float axisDbFor(const std::vector<float>& curve) noexcept;

	/// THE TIME TICKS' SPACING for a window: the 1-2-5 step that gives at most kMaxTimeTicks ticks after zero.
	static constexpr int kMaxTimeTicks = 5;
	[[nodiscard]] static double tickStepFor(double windowSeconds) noexcept;

private:
	Laws laws_;
};

class TshaperCard final : public FxCard {
public:
	TshaperCard(backplane::DeviceHost& host, WidgetRegistry& registry, DeviceInstanceId id, Notifier* notifier = nullptr);
	/// **A LANE OR A SLOT IS NOT AN ID** — see `GenericCard`.
	TshaperCard(backplane::DeviceHost&, WidgetRegistry&, size_t, Notifier* = nullptr) = delete;

	void drawContent(visage::Canvas& canvas) override;
	bool headEnabled() const override;
	/// **THE CONTROL BEHIND THE ENABLE SQUARE** (`fx_card.h`: a card that declares an enable and hands
	/// back no control swallows the press — the square is drawn, so the base holds the press and nothing
	/// moves). ClipCard's line, verbatim.
	device::Modulatable* enableModulatable() override;
	void resized() override;
	float laneHeightAt(float) const override;
	float laneExtent(float cross) const override;
	void setModulation(ModState* mod, EditHistory* history) override;
	void foldedChanged() override;
	bool updateContent() override;
	void drawHeadExtras(visage::Canvas& canvas) override;

	const device::Descriptor* descriptor() const override { return &fx::tshaper::kDescriptor; }
	const backplane::DeviceHost* deviceHost() const override { return &host_; }
	DeviceInstanceId device() const override { return device_; }

	static constexpr float kPad = 10.0f;
	static constexpr float kRowGap = 8.0f;
	static constexpr float kKnobDiameter = Knob::kEngineRailDiameter;
	static constexpr float kCellHeight = Knob::columnHeight(kKnobDiameter);
	/// THE GRAPH'S ROW: the picture spans the full width above every knob, so its height is a design number of
	/// its own rather than a multiple of the knob cells.
	static constexpr float kGraphRowHeight = 84.0f;
	/// **THE FOUR COLUMNS' SHARES OF THE BODY — UNEQUAL, BECAUSE THE CAPTIONS ARE.** Four equal columns of the card's
	/// 196 px are 49 each. By the font's own advances AMOUNT needs 50.6 px of column and SUSTAIN 49.5 at the caption's
	/// size and tracking: at 1x they fit a 49 px column only by the rounding of the hinted advances, which a larger
	/// display scale does not promise. (Five across, the first layout, cut six of the eight captions outright.) So
	/// each column takes what its widest caption needs and Pump, the short word, gives up the difference: 52.5, 48,
	/// 43 and 52.5 px on the card.
	static constexpr float kColumnShare[4] = { 0.268f, 0.245f, 0.220f, 0.267f };
	static constexpr float kChipWidth = 44.0f;

	[[nodiscard]] static float openHeight();
	[[nodiscard]] static constexpr float foldedHeight() { return kSlotHeadHeight; }

	[[nodiscard]] TshaperGraph& graph() const { return *graph_; }
	/// ONE KNOB BY PARAM, for a case that wants to drive or read one.
	[[nodiscard]] Knob* knobForTest(fx::tshaper::Param p) const;
	[[nodiscard]] SwitchChip* clipForTest() const { return clip_.get(); }
	/// THE VALUES THE GRAPH WAS LAST DRAWN FROM — `updateContent`'s contract, and the picture's numbers.
	[[nodiscard]] const TshaperGraph::Laws& drawnLaws() const noexcept { return graph_->laws(); }

private:
	void layOut();
	[[nodiscard]] DeviceControl& control(fx::tshaper::Param p) const;
	/// RE-RENDERS THE REFERENCE HIT only when the settings it is drawn from changed (`drawnFrom_`): the render is
	/// a few thousand engine samples, cheap but not free every frame.
	void refreshGraph();
	[[nodiscard]] fx::tshaper::Settings currentSettings() const;

	backplane::DeviceHost& host_;
	DeviceInstanceId device_ = kNoInstance;
	Notifier* notifier_ = nullptr;

	mutable std::vector<std::unique_ptr<DeviceControl>> controls_;
	std::unique_ptr<Knob> amount_;
	std::unique_ptr<Knob> attackTime_;
	std::unique_ptr<Knob> pumpTime_;
	std::unique_ptr<Knob> sustainTime_;
	std::unique_ptr<Knob> attack_;
	std::unique_ptr<Knob> pump_;
	std::unique_ptr<Knob> sustain_;
	std::unique_ptr<Knob> mix_;
	std::unique_ptr<SwitchChip> clip_;
	std::unique_ptr<TshaperGraph> graph_;
	std::optional<fx::tshaper::Settings> drawnFrom_;
	ModState* mod_ = nullptr;
	EditHistory* history_ = nullptr;
};

} // namespace feathers::ui