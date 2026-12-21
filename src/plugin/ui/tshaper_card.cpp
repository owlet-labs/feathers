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

#include "plugin/ui/tshaper_card.h"

#include "plugin/ui/dyn_meter.h"
#include "plugin/ui/theme.h"

#include <algorithm>
#include <cmath>

namespace feathers::ui {

namespace tsh = fx::tshaper;

//--------------------------------------------------------------------------------------------------//
// THE GRAPH.                                                                                         //
//--------------------------------------------------------------------------------------------------//

void TshaperGraph::setLaws(Laws laws) {
	const bool same = laws.attack == laws_.attack && laws.pump == laws_.pump && laws.sustain == laws_.sustain;
	laws_ = std::move(laws);
	if (!same) {
		redraw();
	}
}

visage::Bounds TshaperGraph::plotBounds() const {
	// A small inset for the caption under the plot; the frame's own bounds are the column's.
	const float inset = 2.0f;
	return { inset, inset, std::max(0.0f, width() - 2.0f * inset), std::max(0.0f, height() - inset - dyn_meter::kCaptionHeight) };
}

void TshaperGraph::draw(visage::Canvas& canvas) {
	const visage::Bounds plot = plotBounds();
	if (plot.width() <= 0.0f || plot.height() <= 0.0f) {
		return;
	}
	// THE GROUND, then the unity line — the neutral patch's exact gain of 1, drawn so a hand can see what "centre"
	// looks like and where each curve parts from it. The vertical span is dB, the same mapping the dynamics
	// cards' bars use (`dyn_meter`): -60 dB at the bottom, 0 dBFS at the top of the travel, and a gain above
	// unity draws above the line, clipped to the plot.
	canvas.setColor(kSurfaceRaised);
	canvas.roundedRectangle(plot.x(), plot.y(), plot.width(), plot.height(), 2.0f);

	const auto yOf = [&](float gain) {
		const float db = gain > 0.0f ? 20.0f * std::log10(gain) : dyn_meter::kFloorDb;
		const float t = (db - dyn_meter::kFloorDb) / (0.0f - dyn_meter::kFloorDb);
		return plot.bottom() - std::clamp(t, 0.0f, 1.0f) * plot.height();
	};

	canvas.setColor(kDisabled);
	const float unityY = yOf(1.0f);
	canvas.segment(plot.x(), unityY, plot.right(), unityY, 1.0f, true);

	const auto drawCurve = [&](const std::vector<float>& curve, uint32_t colour) {
		if (curve.size() < 2) {
			return;
		}
		canvas.setColor(colour);
		for (size_t i = 1; i < curve.size(); ++i) {
			const float x0 = plot.x() + static_cast<float>(i - 1) / static_cast<float>(curve.size() - 1) * plot.width();
			const float x1 = plot.x() + static_cast<float>(i) / static_cast<float>(curve.size() - 1) * plot.width();
			canvas.segment(x0, yOf(curve[i - 1]), x1, yOf(curve[i]), 1.5f, true);
		}
	};
	drawCurve(laws_.sustain, kMuted);
	drawCurve(laws_.pump, tokens::kModR);
	drawCurve(laws_.attack, tokens::kAccent);

	canvas.setColor(kDisabled);
	canvas.text("envelope", font(dyn_meter::kCaptionSize), visage::Font::kCenter, plot.x(), plot.bottom() + 1.0f,
	            plot.width(), dyn_meter::kCaptionHeight);
}

//--------------------------------------------------------------------------------------------------//
// THE CARD.                                                                                             //
//--------------------------------------------------------------------------------------------------//

TshaperCard::TshaperCard(backplane::DeviceHost& host, WidgetRegistry&, DeviceInstanceId id, Notifier* notifier)
    : host_(host), device_(id), notifier_(notifier) {
	controls_.resize(static_cast<size_t>(tsh::Param::kCount));
	attack_ = std::make_unique<Knob>(control(tsh::Param::Attack), "Attack", notifier_);
	pump_ = std::make_unique<Knob>(control(tsh::Param::Pump), "Pump", notifier_);
	sustain_ = std::make_unique<Knob>(control(tsh::Param::Sustain), "Sustain", notifier_);
	mix_ = std::make_unique<Knob>(control(tsh::Param::Mix), "Mix", notifier_);
	for (Knob* knob : { attack_.get(), pump_.get(), sustain_.get(), mix_.get() }) {
		knob->setFaceDiameter(kKnobDiameter);
		addChild(knob);
	}
	graph_ = std::make_unique<TshaperGraph>();
	addChild(graph_.get());
	onMouseDown() = [this](const visage::MouseEvent& e) {
		noteCardPress(e);
		if (slotMenuAt(e.position)) {
			pressSlotMenu();
		}
		else if (enablePressAt(e.position)) {
			if (notifier_ != nullptr) {
				notifier_->say(control(tsh::Param::Enabled).value() >= 0.5 ? "Transient Shaper on"
				                                                            : "Transient Shaper off");
			}
		}
	};
	refreshGraph();
}

DeviceControl& TshaperCard::control(tsh::Param p) const {
	const size_t i = static_cast<size_t>(p);
	if (controls_[i] == nullptr) {
		controls_[i] = std::make_unique<DeviceControl>(host_, device_, tsh::kDescriptor, i, mod_, history_);
	}
	return *controls_[i];
}

bool TshaperCard::headEnabled() const {
	return control(tsh::Param::Enabled).value() >= 0.5;
}

device::Modulatable* TshaperCard::enableModulatable() {
	return &control(tsh::Param::Enabled);
}

void TshaperCard::setModulation(ModState* mod, EditHistory* history) {
	mod_ = mod;
	history_ = history;
	for (Knob* knob : { attack_.get(), pump_.get(), sustain_.get(), mix_.get() }) {
		knob->setModulation(mod, history);
	}
	for (size_t i = 0; i < static_cast<size_t>(tsh::Param::kCount); ++i) {
		control(static_cast<tsh::Param>(i)).setModulation(mod, history);
	}
}

float TshaperCard::openHeight() {
	return kSlotHeadHeight + 4.0f + kCellHeight + kPad;
}

float TshaperCard::laneHeightAt(float) const {
	return folded() ? foldedHeight() : openHeight();
}

float TshaperCard::laneExtent(float cross) const {
	if (folded()) {
		return kCardHeadHeight;
	}
	return FxCard::laneExtent(cross);
}

void TshaperCard::resized() { layOut(); }

void TshaperCard::layOut() {
	const bool open = !folded();
	const float left = bodyLeft() + kPad;
	const float width = std::max(0.0f, bodyWidth() - 2.0f * kPad);
	const float graphW = open ? std::min(kGraphWidth, width) : 0.0f;
	const float knobsW = std::max(0.0f, width - graphW - (open ? kGraphGap : 0.0f));
	const float y = kSlotHeadHeight + 4.0f;
	// `setBounds` UNCONDITIONALLY, so a scale change reaches every widget (CLAUDE.md's DPI rule).
	const float cell = knobsW * 0.25f;
	attack_->setBounds(left, y, cell, kCellHeight);
	pump_->setBounds(left + cell, y, cell, kCellHeight);
	sustain_->setBounds(left + 2.0f * cell, y, cell, kCellHeight);
	mix_->setBounds(left + 3.0f * cell, y, cell, kCellHeight);
	for (Knob* knob : { attack_.get(), pump_.get(), sustain_.get(), mix_.get() }) {
		knob->setVisible(open);
	}
	graph_->setBounds(bodyLeft() + bodyWidth() - kPad - graphW, y, graphW, kCellHeight);
	graph_->setVisible(open);
}

void TshaperCard::foldedChanged() { layOut(); }

void TshaperCard::refreshGraph() {
	if (graph_ == nullptr) {
		return;
	}
	TshaperGraph::Laws laws;
	laws.attack.resize(TshaperGraph::kCurvePoints);
	laws.pump.resize(TshaperGraph::kCurvePoints);
	laws.sustain.resize(TshaperGraph::kCurvePoints);
	const double a = tsh::bipolarExponent(control(tsh::Param::Attack).value());
	const double p = tsh::pumpExponent(control(tsh::Param::Pump).value());
	const double s = tsh::bipolarExponent(control(tsh::Param::Sustain).value());
	for (size_t i = 0; i < TshaperGraph::kCurvePoints; ++i) {
		const float env = static_cast<float>(i) / static_cast<float>(TshaperGraph::kCurvePoints - 1);
		laws.attack[i] = tsh::gainOf(env, a);
		laws.pump[i] = tsh::gainOf(env, p);
		laws.sustain[i] = tsh::gainOf(env, s);
	}
	graph_->setLaws(std::move(laws));
}

bool TshaperCard::updateContent() {
	const auto before = drawnLaws();
	refreshGraph();
	const auto after = drawnLaws();
	// **ASK FOR THE FRAME HERE — returning true is the report, not the delivery** (`InjectCard::updateContent`).
	const bool changed = before.attack != after.attack || before.pump != after.pump || before.sustain != after.sustain;
	if (changed) {
		redraw();
	}
	return changed;
}

void TshaperCard::drawHeadExtras(visage::Canvas& canvas) {
	drawSlotMenu(canvas, kMuted);
}

void TshaperCard::drawContent(visage::Canvas&) {}

Knob* TshaperCard::knobForTest(tsh::Param p) const {
	switch (p) {
	case tsh::Param::Attack: return attack_.get();
	case tsh::Param::Pump: return pump_.get();
	case tsh::Param::Sustain: return sustain_.get();
	case tsh::Param::Mix: return mix_.get();
	default: return nullptr;
	}
}

} // namespace feathers::ui