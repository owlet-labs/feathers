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
#include <string>
#include <cmath>
#include <cstdio>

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

	// **THE VERTICAL AXIS IS LOGARITHMIC — dB, SYMMETRIC ABOUT UNITY, NORMALISED TO THE CURVE** (`axisDbFor`): a BOOST
	// draws above the unity line and a CUT below it, on equal travel, and the range is the smallest step that holds
	// the curve, so the shape always fills the plot. The range is printed in the corner: the picture is honest about
	// its own scale.
	const float axisDb = axisDbFor(laws_.composite);
	const auto yOf = [&](float gain) {
		const float db = gain > 0.0f ? 20.0f * std::log10(gain) : -axisDb;
		const float t = (db + axisDb) / (2.0f * axisDb); // 0 at -axisDb, 0.5 at unity, 1 at +axisDb
		return plot.bottom() - std::clamp(t, 0.0f, 1.0f) * plot.height();
	};

	// THE GRID: faint lines at half the range either way — the house plot discipline (`plot_grid.h`: one pixel wide,
	// alpha carries the faintness). The unity line is the bright one.
	canvas.setColor(withAlpha(kLine, plot::kFineAlpha));
	for (const float db : { -0.5f * axisDb, 0.5f * axisDb }) {
		const float y = yOf(std::pow(10.0f, db / 20.0f));
		canvas.segment(plot.x() + 1.0f, y, plot.right() - 1.0f, y, plot::kLineWidth, true);
	}

	canvas.setColor(kDisabled);
	const float unityY = yOf(1.0f);
	canvas.segment(plot.x(), unityY, plot.right(), unityY, 1.0f, true);

	// THE TIME GRID: LINEAR from the hit's first sample to the fitted window's end, a faint vertical at every
	// 1-2-5 step (`tickStepFor`), each labelled in the caption row under the plot — so a curve that fills the width
	// is read against real milliseconds, not mistaken for a fixed span.
	const double window = laws_.windowSeconds > 0.0f ? static_cast<double>(laws_.windowSeconds) : 1.0;
	const auto xOfSeconds = [&](double seconds) {
		return plot.x() + static_cast<float>(std::clamp(seconds / window, 0.0, 1.0)) * plot.width();
	};
	const double step = tickStepFor(window);
	const visage::Font caption = font(dyn_meter::kCaptionSize);
	constexpr float kTickLabelWidth = 40.0f;
	for (int k = 1; k * step < window * 0.999; ++k) {
		const double seconds = k * step;
		const float x = xOfSeconds(seconds);
		canvas.setColor(withAlpha(kLine, plot::kFineAlpha));
		canvas.segment(x, plot.y() + 1.0f, x, plot.bottom() - 1.0f, plot::kLineWidth, true);
		char label[16];
		if (seconds >= 1.0 - 1e-9) {
			std::snprintf(label, sizeof(label), "%g s", seconds);
		}
		else {
			std::snprintf(label, sizeof(label), "%g ms", std::round(seconds * 1e4) / 10.0);
		}
		canvas.setColor(kDisabled);
		canvas.text(label, caption, visage::Font::kCenter, x - 0.5f * kTickLabelWidth, plot.bottom() + 1.0f,
		            kTickLabelWidth, dyn_meter::kCaptionHeight);
	}
	canvas.setColor(kDisabled);
	// THE RANGE, top-left inside the plot and its mirror bottom-left.
	const std::string top = "+" + std::to_string(static_cast<int>(axisDb)) + " dB";
	const std::string bottom = "-" + std::to_string(static_cast<int>(axisDb)) + " dB";
	canvas.text(top, caption, visage::Font::kTopLeft, plot.x() + 3.0f, plot.y() + 2.0f, kTickLabelWidth,
	            dyn_meter::kCaptionHeight);
	canvas.text(bottom, caption, visage::Font::kBottomLeft, plot.x() + 3.0f,
	            plot.bottom() - 2.0f - dyn_meter::kCaptionHeight, kTickLabelWidth, dyn_meter::kCaptionHeight);

	// **ONE CURVE — THE GAIN OVER A HIT.** The card fills `composite` from the engine itself run over the reference
	// hit, so this line is what the device applies at each moment of a hit: onset at the left, early and late tail
	// to the right, unity wherever no phase is acting.
	const std::vector<float>& curve = laws_.composite;
	if (curve.size() >= 2) {
		canvas.setColor(tokens::kValue);
		for (size_t i = 1; i < curve.size(); ++i) {
			const float x0 = xOfSeconds(tsh::plotTimeAt(i - 1, curve.size(), window));
			const float x1 = xOfSeconds(tsh::plotTimeAt(i, curve.size(), window));
			canvas.segment(x0, yOf(curve[i - 1]), x1, yOf(curve[i]), 2.0f, true);
		}
	}

}

double TshaperGraph::tickStepFor(double windowSeconds) noexcept {
	if (!(windowSeconds > 0.0)) {
		return 1.0;
	}
	const double raw = windowSeconds / static_cast<double>(kMaxTimeTicks);
	const double decade = std::pow(10.0, std::ceil(std::log10(raw)) - 1.0);
	for (const double m : { 1.0, 2.0, 5.0, 10.0 }) {
		if (m * decade >= raw) {
			return m * decade;
		}
	}
	return 10.0 * decade;
}

float TshaperGraph::axisDbFor(const std::vector<float>& curve) noexcept {
	float worst = 0.0f;
	for (const float gain : curve) {
		if (gain > 0.0f) {
			worst = std::max(worst, std::fabs(20.0f * std::log10(gain)));
		}
	}
	for (const float step : kAxisSteps) {
		if (worst <= step) {
			return step;
		}
	}
	return kAxisSteps[std::size(kAxisSteps) - 1]; // past the last step the curve clamps to the axis, as before
}

//--------------------------------------------------------------------------------------------------//
// THE CARD.                                                                                             //
//--------------------------------------------------------------------------------------------------//

TshaperCard::TshaperCard(backplane::DeviceHost& host, WidgetRegistry&, DeviceInstanceId id, Notifier* notifier)
    : host_(host), device_(id), notifier_(notifier) {
	controls_.resize(static_cast<size_t>(tsh::Param::kCount));
	amount_ = std::make_unique<Knob>(control(tsh::Param::Amount), "Amount", notifier_);
	// EACH TIME SITS UNDER ITS PHASE'S AMOUNT, so the column says whose time it is and the caption need not.
	attackTime_ = std::make_unique<Knob>(control(tsh::Param::AttackTime), "Time", notifier_);
	pumpTime_ = std::make_unique<Knob>(control(tsh::Param::PumpTime), "Time", notifier_);
	sustainTime_ = std::make_unique<Knob>(control(tsh::Param::SustainTime), "Time", notifier_);
	attack_ = std::make_unique<Knob>(control(tsh::Param::Attack), "Attack", notifier_);
	pump_ = std::make_unique<Knob>(control(tsh::Param::Pump), "Pump", notifier_);
	sustain_ = std::make_unique<Knob>(control(tsh::Param::Sustain), "Sustain", notifier_);
	mix_ = std::make_unique<Knob>(control(tsh::Param::Mix), "Mix", notifier_);
	for (Knob* knob : { amount_.get(), attackTime_.get(), pumpTime_.get(), sustainTime_.get(), attack_.get(),
	                    pump_.get(), sustain_.get(), mix_.get() }) {
		knob->setFaceDiameter(kKnobDiameter);
		addChild(knob);
	}
	// CLIP: an Off/On, so a chip (the shape rule) — the ceiling after the shaping, with the other whole-device controls.
	clip_ = std::make_unique<SwitchChip>(control(tsh::Param::Clip), "Clip");
	addChild(clip_.get());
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
	// the eye moves down from the claim to the controls. Below it, four columns (`kColumnShare`): the whole
	// device's (Amount, Mix under it, the Clip chip under that), then the three phases, each amount with its time
	// under it.
	const float y = kSlotHeadHeight + 4.0f;
	const float graphH = open ? std::max(0.0f, kGraphRowHeight) : 0.0f;
	graph_->setBounds(left, y, width, graphH);
	graph_->setVisible(open);
	const float knobsY = y + (open ? graphH + kRowGap : 0.0f);
	// THE COLUMNS' SHARES SUM TO ONE, so the rows fit the body to the pixel and no child's right() passes the card's
	// width (test_rack_editor's bounds sweep).
	float columnX[4];
	float columnWidth[4];
	float x = left;
	for (size_t i = 0; i < 4; ++i) {
		columnX[i] = x;
		columnWidth[i] = i < 3 ? width * kColumnShare[i] : std::max(0.0f, left + width - x); // the last takes what is left
		x += columnWidth[i];
	}
	const float timesY = knobsY + (open ? kCellHeight + kRowGap : 0.0f);
	amount_->setBounds(columnX[0], knobsY, columnWidth[0], kCellHeight);
	mix_->setBounds(columnX[0], timesY, columnWidth[0], kCellHeight);
	Knob* const amounts[] = { attack_.get(), pump_.get(), sustain_.get() };
	Knob* const times[] = { attackTime_.get(), pumpTime_.get(), sustainTime_.get() };
	for (size_t i = 0; i < 3; ++i) {
		amounts[i]->setBounds(columnX[i + 1], knobsY, columnWidth[i + 1], kCellHeight);
		times[i]->setBounds(columnX[i + 1], timesY, columnWidth[i + 1], kCellHeight);
	}
	// THE CLIP CHIP, centred under Mix in the device's own column.
	const float chipY = timesY + (open ? kCellHeight + kRowGap : 0.0f);
	const float chipWidth = std::min(kChipWidth, columnWidth[0]);
	clip_->setBounds(columnX[0] + (columnWidth[0] - chipWidth) * 0.5f, chipY, chipWidth, SwitchChip::kHeight);
	clip_->setVisible(open);
	for (Knob* knob : { amount_.get(), attackTime_.get(), pumpTime_.get(), sustainTime_.get(), attack_.get(),
	                    pump_.get(), sustain_.get(), mix_.get() }) {
		knob->setVisible(open);
	}
}

float TshaperCard::openHeight() {
	return kSlotHeadHeight + 4.0f + kGraphRowHeight + kRowGap + 2.0f * kCellHeight + kRowGap + kRowGap + SwitchChip::kHeight
	       + kPad;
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
	laws.windowSeconds = static_cast<float>(tsh::plotWindowSeconds(s));
	graph_->setLaws(std::move(laws));
}

bool TshaperCard::updateContent() {
	const auto before = drawnLaws();
	refreshGraph();
	const auto after = drawnLaws();
	// **ASK FOR THE FRAME HERE — returning true is the report, not the delivery** (`InjectCard::updateContent`).
	const bool changed = before != after;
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