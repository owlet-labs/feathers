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

#include "fx/tshaper/tshaper.h"

#include "plugin/ui/dyn_meter.h"
#include "plugin/ui/plot_grid.h"
#include "plugin/ui/theme.h"

#include <algorithm>
#include <cmath>

namespace feathers::ui {

namespace tsh = fx::tshaper;

//--------------------------------------------------------------------------------------------------//
// THE GRAPH.                                                                                         //
//--------------------------------------------------------------------------------------------------//

void TshaperGraph::setLaws(Laws laws) {
	laws_ = std::move(laws);
	redraw();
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
	canvas.setColor(kSurfaceRaised);
	canvas.roundedRectangle(plot.x(), plot.y(), plot.width(), plot.height(), 2.0f);

	// **THE VERTICAL AXIS IS LOGARITHMIC — dB, SYMMETRIC ABOUT UNITY.** The axis spans ±kAxisDb dB (±12 dB at the
	// defaults' extremes), so a BOOST draws above the unity line and a CUT below it, on equal travel: doubling is
	// always the same number of pixels, which is what makes the curve read as gain rather than as a shape. The old
	// linear-amplitude axis made every boost look small and every cut look dramatic — the same decibels drew
	// differently at different levels. Gain is clamped to the axis, not to zero: a graph that lies about how far a
	// knob travels is worse than no graph.
	const auto yOf = [&](float gain) {
		const float db = gain > 0.0f ? 20.0f * std::log10(gain) : -kAxisDb;
		const float t = (db + kAxisDb) / (2.0f * kAxisDb); // 0 at -kAxisDb, 0.5 at unity, 1 at +kAxisDb
		return plot.bottom() - std::clamp(t, 0.0f, 1.0f) * plot.height();
	};

	// THE GRID: a line every 6 dB (half the axis's half-range), fainter between — the house plot discipline
	// (`plot_grid.h`: one pixel wide, alpha carries the faintness). The unity line is the bright one; the gridlines
	// are where a hand reads "+6 dB" without counting pixels.
	canvas.setColor(withAlpha(kLine, plot::kFineAlpha));
	for (float db = -kAxisDb + 6.0f; db < kAxisDb; db += 6.0f) {
		if (std::fabs(db) < 1e-3f) {
			continue; // unity gets the bright line below, not a faint one here
		}
		const float y = yOf(std::pow(10.0f, db / 20.0f));
		canvas.segment(plot.x() + 1.0f, y, plot.right() - 1.0f, y, plot::kLineWidth, true);
	}

	canvas.setColor(kDisabled);
	const float unityY = yOf(1.0f);
	canvas.segment(plot.x(), unityY, plot.right(), unityY, 1.0f, true);

	// THE TIME GRID: faint verticals at 1, 10 and 100 ms on the log axis, so a hand can tell the onset (left of
	// 10 ms) from the tails without counting pixels.
	const auto xOfSeconds = [&](double seconds) {
		const double t = std::log(seconds / tsh::kPlotStartSeconds) / std::log(tsh::kPlotEndSeconds / tsh::kPlotStartSeconds);
		return plot.x() + static_cast<float>(std::clamp(t, 0.0, 1.0)) * plot.width();
	};
	canvas.setColor(withAlpha(kLine, plot::kFineAlpha));
	for (const double seconds : { 0.001, 0.010, 0.100 }) {
		const float x = xOfSeconds(seconds);
		canvas.segment(x, plot.y() + 1.0f, x, plot.bottom() - 1.0f, plot::kLineWidth, true);
	}

	// **ONE CURVE — THE GAIN OVER A HIT.** The card fills `composite` from the engine itself run over the reference
	// hit, so this line is what the device applies at each moment of a hit: onset at the left, early and late tail
	// to the right, unity wherever no phase is acting.
	const std::vector<float>& curve = laws_.composite;
	if (curve.size() >= 2) {
		canvas.setColor(tokens::kValue);
		for (size_t i = 1; i < curve.size(); ++i) {
			const float x0 = xOfSeconds(tsh::plotTimeAt(i - 1, curve.size()));
			const float x1 = xOfSeconds(tsh::plotTimeAt(i, curve.size()));
			canvas.segment(x0, yOf(curve[i - 1]), x1, yOf(curve[i]), 2.0f, true);
		}
	}

	canvas.setColor(kDisabled);
	canvas.text("time after the hit", font(dyn_meter::kCaptionSize), visage::Font::kCenter, plot.x(), plot.bottom() + 1.0f,
	            plot.width(), dyn_meter::kCaptionHeight);
}

//--------------------------------------------------------------------------------------------------//
// THE CARD.                                                                                             //
//--------------------------------------------------------------------------------------------------//

TshaperCard::TshaperCard(backplane::DeviceHost& host, WidgetRegistry&, DeviceInstanceId id, Notifier* notifier)
    : host_(host), device_(id), notifier_(notifier) {
	controls_.resize(static_cast<size_t>(tsh::Param::kCount));
	amount_ = std::make_unique<Knob>(control(tsh::Param::Amount), "Amount", notifier_);
	attackTime_ = std::make_unique<Knob>(control(tsh::Param::AttackTime), "Attack Time", notifier_);
	pumpTime_ = std::make_unique<Knob>(control(tsh::Param::PumpTime), "Pump Time", notifier_);
	sustainTime_ = std::make_unique<Knob>(control(tsh::Param::SustainTime), "Sustain Time", notifier_);
	attack_ = std::make_unique<Knob>(control(tsh::Param::Attack), "Attack", notifier_);
	pump_ = std::make_unique<Knob>(control(tsh::Param::Pump), "Pump", notifier_);
	sustain_ = std::make_unique<Knob>(control(tsh::Param::Sustain), "Sustain", notifier_);
	mix_ = std::make_unique<Knob>(control(tsh::Param::Mix), "Mix", notifier_);
	for (Knob* knob : { amount_.get(), attackTime_.get(), pumpTime_.get(), sustainTime_.get(), attack_.get(),
	                    pump_.get(), sustain_.get(), mix_.get() }) {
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
	for (Knob* knob : { amount_.get(), attackTime_.get(), pumpTime_.get(), sustainTime_.get(), attack_.get(),
	                    pump_.get(), sustain_.get(), mix_.get() }) {
		knob->setModulation(mod, history);
	}
	for (size_t i = 0; i < static_cast<size_t>(tsh::Param::kCount); ++i) {
		control(static_cast<tsh::Param>(i)).setModulation(mod, history);
	}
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
	// THE GRAPH SPANS THE FULL WIDTH AS THE TOP ROW — a picture of the laws above every knob that draws it, so
	// the eye moves down from the claim to the controls. Below it: one row of AMOUNTS (Amount first, then the
	// three phases), and under them the three TIMES aligned with their amounts' columns.
	const float y = kSlotHeadHeight + 4.0f;
	const float graphH = open ? std::max(0.0f, kGraphRowHeight) : 0.0f;
	graph_->setBounds(left, y, width, graphH);
	graph_->setVisible(open);
	const float knobsY = y + (open ? graphH + kRowGap : 0.0f);
	// FIVE equal cells — Amount, Attack, Pump, Sustain, Mix — each exactly width/5 so the row fits the body to the
	// pixel (the four-cell layout overflowed the card's right edge by a cell, which test_rack_editor's bounds sweep
	// caught: a child whose right() passed the card's width).
	const float cell = std::max(1.0f, width / 5.0f);
	amount_->setBounds(left, knobsY, cell, kCellHeight);
	attack_->setBounds(left + cell, knobsY, cell, kCellHeight);
	pump_->setBounds(left + 2.0f * cell, knobsY, cell, kCellHeight);
	sustain_->setBounds(left + 3.0f * cell, knobsY, cell, kCellHeight);
	mix_->setBounds(left + 4.0f * cell, knobsY, cell, kCellHeight);
	const float timesY = knobsY + (open ? kCellHeight + kRowGap : 0.0f);
	attackTime_->setBounds(left, timesY, cell, kCellHeight);
	pumpTime_->setBounds(left + cell, timesY, cell, kCellHeight);
	sustainTime_->setBounds(left + 2.0f * cell, timesY, cell, kCellHeight);
	for (Knob* knob : { amount_.get(), attackTime_.get(), pumpTime_.get(), sustainTime_.get(), attack_.get(),
	                    pump_.get(), sustain_.get(), mix_.get() }) {
		knob->setVisible(open);
	}
}

float TshaperCard::openHeight() {
	return kSlotHeadHeight + 4.0f + kGraphRowHeight + kRowGap + 2.0f * kCellHeight + kRowGap + kPad;
}

void TshaperCard::foldedChanged() { layOut(); }

tsh::Settings TshaperCard::currentSettings() const {
	tsh::Row row {};
	for (size_t i = 0; i < row.size(); ++i) {
		row[i] = static_cast<float>(control(static_cast<tsh::Param>(i)).value());
	}
	return tsh::stateOf(row, row.size()).settings;
}

void TshaperCard::refreshGraph() {
	if (graph_ == nullptr) {
		return;
	}
	const tsh::Settings s = currentSettings();
	if (drawnFrom_ == s) {
		return;
	}
	drawnFrom_ = s;
	TshaperGraph::Laws laws;
	laws.composite.resize(TshaperGraph::kCurvePoints);
	tsh::gainOverReferenceHit(s, laws.composite);
	graph_->setLaws(std::move(laws));
}

bool TshaperCard::updateContent() {
	const auto before = drawnLaws();
	refreshGraph();
	const auto after = drawnLaws();
	// **ASK FOR THE FRAME HERE — returning true is the report, not the delivery** (`InjectCard::updateContent`).
	const bool changed = before.composite != after.composite;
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
	case tsh::Param::Amount: return amount_.get();
	case tsh::Param::AttackTime: return attackTime_.get();
	case tsh::Param::PumpTime: return pumpTime_.get();
	case tsh::Param::SustainTime: return sustainTime_.get();
	case tsh::Param::Attack: return attack_.get();
	case tsh::Param::Pump: return pump_.get();
	case tsh::Param::Sustain: return sustain_.get();
	case tsh::Param::Mix: return mix_.get();
	default: return nullptr;
	}
}

} // namespace feathers::ui