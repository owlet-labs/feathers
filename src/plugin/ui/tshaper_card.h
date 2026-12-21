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
#include "plugin/ui/widget_registry.h"

#include <memory>
#include <vector>

// THE TRANSIENT SHAPER'S CARD — the whole device, and its card is all there is: no expanded view exists for this
// device (`hasExpanded = false`), so every control lives here. Two rows of knobs beside the ENVELOPE GRAPH — the
// three TIMES on top (how fast each follower runs; log2 seconds, bottom of travel means instant), their AMOUNTS
// below (how hard each shapes) — with Mix spanning both rows as one knob of its own. The graph draws what the DSP
// runs (`fx::tshaper::gainOf`, the same function): a symmetric dB axis about unity so boost draws above the line and
// cut below, and ONE COMPOSITE WAVEFORM — the product of the three laws, which is exactly the gain the device
// applies per sample — over the three faint component traces. Attack and Sustain are bipolar around unity; Pump runs
// one way only (it takes gain away), so its curve leaves the unity line downward and no other.
//
// THE GRAPH IS A PICTURE OF THE LAWS, NOT A CONTROL: it offers no gestures of its own; every control is a knob on
// the card, and the enable is the square in the head, drawn by `FxCard`.

namespace feathers::ui {

/// THE ENVELOPE GRAPH — three gain laws over one envelope axis (0..1), drawn as lines. A frame, not a
/// `ControlFace`: it draws and offers nothing; the card's knobs are the controls.
class TshaperGraph final : public visage::Frame {
public:
	TshaperGraph() = default;

	void draw(visage::Canvas& canvas) override;

	/// WHAT THE GRAPH DRAWS — the three laws as point lists over one envelope axis (0..1). Set by the card from
	/// the device's current values every frame it updates; a test reads them back to assert the picture's numbers.
	struct Laws {
		std::vector<float> attack {};  ///< gainOf(fast, a) at fast = 0..1
		std::vector<float> pump {};    ///< gainOf(pumpEnv, p), same axis
		std::vector<float> sustain {}; ///< gainOf(slow, s), same axis
	};

	[[nodiscard]] const Laws& laws() const noexcept { return laws_; }
	void setLaws(Laws laws);

	/// THE PLOT'S RECTANGLE INSIDE THIS FRAME — asked by the drawing and by a case asserting it alike (the EQ
	/// graph's lesson: one number, not two that must agree).
	[[nodiscard]] visage::Bounds plotBounds() const;

	static constexpr size_t kCurvePoints = 64;

	/// **THE VERTICAL AXIS SPANS ±kAxisDb dB ABOUT UNITY**, the same travel as `tsh::kShapingOctaves` in dB: a
	/// shaping amount at its extreme takes or gives exactly that much, so a curve pinned to an end of the axis is
	/// saying "the knob is all the way over there", not being clipped arbitrarily. Unity sits at dead centre and
	/// boost draws above it — the old one-sided -60..0 dBFS axis made every boost invisible (it drew AT the top).
	static constexpr float kAxisDb = 12.0f;

private:
	Laws laws_;
	/// THE COMPOSITE'S BUFFER, ALLOCATED ONCE IN `setLaws` — drawing allocates nothing (`draw` runs per frame).
	std::vector<float> composite_;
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
	/// THE GRAPH'S COLUMN, on the right: wide enough for three curves and their caption to read.
	static constexpr float kGraphWidth = 96.0f;
	static constexpr float kGraphGap = 8.0f;

	[[nodiscard]] static float openHeight();
	[[nodiscard]] static constexpr float foldedHeight() { return kSlotHeadHeight; }

	[[nodiscard]] TshaperGraph& graph() const { return *graph_; }
	/// ONE KNOB BY PARAM, for a case that wants to drive or read one.
	[[nodiscard]] Knob* knobForTest(fx::tshaper::Param p) const;
	/// THE VALUES THE GRAPH WAS LAST DRAWN FROM — `updateContent`'s contract, and the picture's numbers.
	[[nodiscard]] const TshaperGraph::Laws& drawnLaws() const noexcept { return graph_->laws(); }

private:
	void layOut();
	[[nodiscard]] DeviceControl& control(fx::tshaper::Param p) const;
	void refreshGraph();

	backplane::DeviceHost& host_;
	DeviceInstanceId device_ = kNoInstance;
	Notifier* notifier_ = nullptr;

	mutable std::vector<std::unique_ptr<DeviceControl>> controls_;
	std::unique_ptr<Knob> attackTime_;
	std::unique_ptr<Knob> pumpTime_;
	std::unique_ptr<Knob> sustainTime_;
	std::unique_ptr<Knob> attack_;
	std::unique_ptr<Knob> pump_;
	std::unique_ptr<Knob> sustain_;
	std::unique_ptr<Knob> mix_;
	std::unique_ptr<TshaperGraph> graph_;
	ModState* mod_ = nullptr;
	EditHistory* history_ = nullptr;
};

} // namespace feathers::ui