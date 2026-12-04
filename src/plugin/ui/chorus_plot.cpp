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

#include "plugin/ui/chorus_plot.h"

#include "plugin/ui/knob.h"
#include "plugin/ui/theme.h"
#include "plugin/ui/value_announce.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace feathers::ui {

namespace ch = fx::chorus;

namespace {

constexpr float kHandleReach = 9.0f;
constexpr float kFineFactor = 0.1f;
constexpr size_t kFoldPoints = 256;

} // namespace

ch::Settings chorusSettingsAt(const backplane::DeviceHost& host, DeviceInstanceId id, bool modulated) {
	ch::Row row {};
	const size_t take = std::min(host.fieldsPresentAt(id), row.size());
	for (size_t i = 0; i < take; ++i) {
		row[i] = modulated ? host.modulatedFieldAt(id, i) : host.fieldAt(id, i);
	}
	return ch::stateOf(row, take);
}

ChorusPlot::ChorusPlot(backplane::DeviceHost& host, DeviceInstanceId id, bool large) : host_(host), device_(id), large_(large) {
	controls_.resize(ch::kParamCount);
	foldDb_.assign(kFoldPoints, 0.0);

	// A 2-D HANDLE PAIR: the circle is Delay, the square is Depth, both relative to the press (`valueForDrag`); a press writes nothing and a gesture opens on the
	// first real change. With a source ARMED the drag is the control's route amount instead, vertical, as the Phaser's and the Disperser's plots do it.
	onMouseDown() = [this](const visage::MouseEvent& e) {
		drag_ = {};
		const Handle handle = handleAt(e.position);
		if (handle == Handle::None) {
			return;
		}
		DeviceControl& ctrl = control(handle == Handle::Delay ? ch::Param::Delay : ch::Param::Depth);
		drag_.active = true;
		drag_.handle = handle;
		drag_.startY = e.position.y;
		drag_.startValue = ctrl.value();
		drag_.fine = e.isShiftDown();
		const double delayMs = std::exp2(static_cast<double>(host_.fieldAt(device_, static_cast<size_t>(ch::Param::Delay)))) * 1000.0;
		const double depth = static_cast<double>(host_.fieldAt(device_, static_cast<size_t>(ch::Param::Depth)));
		drag_.startMs = handle == Handle::Delay ? delayMs : delayMs * (1.0 + 0.5 * depth);
		if (!e.isAltDown() && ctrl.display().routable) {
			drag_.route = true;
			const float before = ctrl.display().amount;
			drag_.anchor = before != 0.0f ? before : Knob::kRouteSeedAmount;
			ctrl.beginAmountGesture();
			ctrl.setAmount(drag_.anchor);
		}
		update();
	};
	onMouseDrag() = [this](const visage::MouseEvent& e) {
		if (!drag_.active) {
			return;
		}
		DeviceControl& ctrl = control(drag_.handle == Handle::Delay ? ch::Param::Delay : ch::Param::Depth);
		if (drag_.route) {
			const float travel = (drag_.startY - e.position.y) / Knob::kRouteDragRange;
			ctrl.setAmount(std::clamp(drag_.anchor + travel, -device::kMaxAmount, device::kMaxAmount));
			update();
			return;
		}
		if (e.isShiftDown() != drag_.fine) {
			// RE-ANCHOR: the modifier changes the rate from here on, not the distance already travelled.
			drag_.fine = e.isShiftDown();
			drag_.startY = e.position.y;
			drag_.startValue = ctrl.value();
			const double delayMs = std::exp2(static_cast<double>(host_.fieldAt(device_, static_cast<size_t>(ch::Param::Delay)))) * 1000.0;
			const double depth = static_cast<double>(host_.fieldAt(device_, static_cast<size_t>(ch::Param::Depth)));
			drag_.startMs = drag_.handle == Handle::Delay ? delayMs : delayMs * (1.0 + 0.5 * depth);
			return;
		}
		const double v = valueForDrag(e.position.y);
		if (drag_.open || v != ctrl.value()) {
			if (!drag_.open) {
				drag_.open = true;
				ctrl.beginGesture();
			}
			ctrl.setValue(v);
		}
		update();
	};
	onMouseUp() = [this](const visage::MouseEvent&) {
		if (!drag_.active) {
			return;
		}
		DeviceControl& ctrl = control(drag_.handle == Handle::Delay ? ch::Param::Delay : ch::Param::Depth);
		if (drag_.route) {
			const float amount = ctrl.display().amount;
			if (std::abs(amount) < 0.05f && amount != 0.0f) {
				ctrl.setAmount(0.0f);
			}
			ctrl.endAmountGesture();
		}
		else if (drag_.open) {
			ctrl.endGesture();
			announceControl(*this, ctrl);
		}
		drag_ = {};
	};
	// THE HOVER ROAD, LAST (`tooltip.h`).
	installTooltipHover(*this, *this);
}

DeviceControl& ChorusPlot::control(ch::Param p) const {
	const size_t i = static_cast<size_t>(p);
	if (controls_[i] == nullptr) {
		controls_[i] = std::make_unique<DeviceControl>(host_, device_, ch::kDescriptor, i, mod_, history_);
	}
	return *controls_[i];
}

void ChorusPlot::offeredControls(std::vector<Offered>& out) const {
	// SIDE ROADS: the circle writes Delay, the square Depth.
	out.push_back({ &control(ch::Param::Delay), Road::Gesture });
	out.push_back({ &control(ch::Param::Depth), Road::Gesture });
}

void ChorusPlot::setModulation(ModState* mod, EditHistory* history) {
	mod_ = mod;
	history_ = history;
	for (size_t i = 0; i < controls_.size(); ++i) {
		control(static_cast<ch::Param>(i)).setModulation(mod, history);
	}
}

//----------------------------------------------------------------------------------------------//
// GEOMETRY.                                                                                       //
//----------------------------------------------------------------------------------------------//

float ChorusPlot::foldHeight() const noexcept { return large_ ? 64.0f : 34.0f; }
float ChorusPlot::tapsTop() const noexcept { return kInset + kCaptionHeight; }
float ChorusPlot::foldBottom() const noexcept { return static_cast<float>(height()) - kInset; }
float ChorusPlot::foldTop() const noexcept { return foldBottom() - foldHeight(); }
float ChorusPlot::tapsBottom() const noexcept { return std::max(tapsTop() + 20.0f, foldTop() - kCaptionHeight - 3.0f); }

float ChorusPlot::msToY(double ms) const noexcept {
	const double s = std::sqrt(std::clamp(ms / kTopMs, 0.0, 1.0));
	return tapsBottom() - static_cast<float>(s) * (tapsBottom() - tapsTop());
}

double ChorusPlot::yToMs(float y) const noexcept {
	const double span = static_cast<double>(tapsBottom() - tapsTop());
	const double s = std::clamp(static_cast<double>(tapsBottom() - y) / std::max(span, 1.0), 0.0, 1.0);
	return kTopMs * s * s;
}

float ChorusPlot::hzToX(double hz) const noexcept {
	const float x0 = kInset;
	const float x1 = static_cast<float>(width()) - kInset;
	const double u = std::log(std::max(hz, kFoldLowHz) / kFoldLowHz) / std::log(kFoldHighHz / kFoldLowHz);
	return x0 + static_cast<float>(std::clamp(u, 0.0, 1.0)) * (x1 - x0);
}

double ChorusPlot::foldHzForTest(size_t i) const noexcept {
	return kFoldLowHz * std::pow(kFoldHighHz / kFoldLowHz, static_cast<double>(i) / static_cast<double>(kFoldPoints - 1));
}

float ChorusPlot::dbToFoldY(double db) const noexcept {
	const double u = std::clamp((db - static_cast<double>(kFoldBottomDb)) / static_cast<double>(kFoldTopDb - kFoldBottomDb), 0.0, 1.0);
	return foldBottom() - static_cast<float>(u) * (foldBottom() - foldTop());
}

float ChorusPlot::delayHandleX() const noexcept { return static_cast<float>(width()) - kInset - 5.0f; }
float ChorusPlot::depthHandleX() const noexcept { return kInset + 8.0f; }
float ChorusPlot::delayHandleY() const noexcept { return msToY(std::exp2(static_cast<double>(drawn_.delayLog2)) * 1000.0); }
float ChorusPlot::depthHandleY() const noexcept {
	return msToY(std::exp2(static_cast<double>(drawn_.delayLog2)) * 1000.0 * (1.0 + 0.5 * static_cast<double>(drawn_.depth)));
}
float ChorusPlot::cursorX() const noexcept {
	const float x0 = kInset + 2.0f;
	const float x1 = delayHandleX() - 8.0f;
	return x0 + static_cast<float>(drawnPhase_ - std::floor(drawnPhase_)) * 0.5f * (x1 - x0);
}

double ChorusPlot::tapMs(int ear, int tap, double phase) const noexcept {
	return ch::tapDelaySeconds(drawn_, ear, tap, phase, host_.sampleRate() > 0.0 ? host_.sampleRate() : 48000.0) * 1000.0;
}

double ChorusPlot::trajectoryMsForTest(int ear, int tap, size_t i) const noexcept {
	const double u = 2.0 * static_cast<double>(i) / static_cast<double>(kTrajectoryPoints - 1);
	return tapMs(ear, tap, std::floor(drawnPhase_) + u);
}

ChorusPlot::Handle ChorusPlot::handleAt(visage::Point p) const noexcept {
	const auto near = [&](float x, float y) { return std::hypot(p.x - x, p.y - y) <= kHandleReach; };
	if (near(depthHandleX(), depthHandleY())) {
		return Handle::Depth;
	}
	if (near(delayHandleX(), delayHandleY())) {
		return Handle::Delay;
	}
	return p.y >= tapsTop() - 2.0f && p.y <= tapsBottom() + 2.0f && p.x >= 0.0f && p.x <= static_cast<float>(width()) ? Handle::Delay : Handle::None;
}

double ChorusPlot::valueForDrag(float y) const noexcept {
	const float dy = (y - drag_.startY) * (drag_.fine ? kFineFactor : 1.0f);
	const double ms = std::max(yToMs(msToY(drag_.startMs) + dy), 1.0e-3);
	if (drag_.handle == Handle::Delay) {
		return std::log2(ms / 1000.0);
	}
	const double delayMs = std::exp2(static_cast<double>(host_.fieldAt(device_, static_cast<size_t>(ch::Param::Delay)))) * 1000.0;
	return std::clamp(2.0 * (ms / delayMs - 1.0), 0.0, 1.0);
}

const char* ChorusPlot::tooltipAt(visage::Point local) const {
	return local.y >= foldTop() - kCaptionHeight - 1.0f ? kFoldTip : kTapsTip;
}

//----------------------------------------------------------------------------------------------//
// WHAT IS DRAWN.                                                                                  //
//----------------------------------------------------------------------------------------------//

bool ChorusPlot::update() {
	const ch::Settings s = chorusSettingsAt(host_, device_, true);
	double phase = 0.0;
	float correlation = 0.0f;
	bool heard = false;
	{
		const size_t present = host_.readingCountAt(device_);
		const auto at = [&](ch::Reading r) {
			const auto i = static_cast<size_t>(r);
			return i < present ? host_.readingAt(device_, i) : 0.0f;
		};
		phase = static_cast<double>(at(ch::Reading::BasePhase));
		correlation = at(ch::Reading::Correlation);
		heard = at(ch::Reading::Heard) >= 0.5f;
	}
	const double rate = host_.sampleRate() > 0.0 ? host_.sampleRate() : 48000.0;
	const device::ModDisplay shown = control(ch::Param::Delay).display();
	const bool armed = shown.armed && shown.isDestination;
	const float amount = armed ? shown.amount : 0.0f;
	bool changed = false;
	if (!computed_ || !(s == drawn_) || phase != drawnPhase_ || rate != drawnRate_ || correlation != drawnCorrelation_ || heard != drawnHeard_) {
		drawn_ = s;
		drawnPhase_ = phase;
		drawnRate_ = rate;
		drawnCorrelation_ = correlation;
		drawnHeard_ = heard;
		recompute();
		changed = true;
	}
	if (armed != drawnArmed_ || amount != drawnAmount_) {
		drawnArmed_ = armed;
		drawnAmount_ = amount;
		changed = true;
	}
	if (changed) {
		redraw();
	}
	return changed;
}

void ChorusPlot::recompute() {
	computed_ = true;
	++recomputes_;
	const double sr = drawnRate_;
	// THE FOLD AT THE SWEEP'S PUBLISHED PHASE: the engine's tick-start phase plus one tick, which is where its delays have arrived.
	const double phase = drawnPhase_ + static_cast<double>(ch::kControlTick) * std::exp2(static_cast<double>(drawn_.rateLog2)) / sr;
	const ch::TapDelays d = ch::tapDelaysAt(drawn_, phase, sr);
	for (size_t i = 0; i < kFoldPoints; ++i) {
		foldDb_[i] = ch::monoFoldDb(drawn_, d, foldHzForTest(i), sr);
	}
}

void ChorusPlot::resized() { redraw(); }

void ChorusPlot::draw(visage::Canvas& canvas) {
	const float w = static_cast<float>(width());
	const float h = static_cast<float>(height());
	canvas.setColor(kSurface);
	canvas.roundedRectangle(0.0f, 0.0f, w, h, 5.0f);
	canvas.setColor(kLine);
	canvas.roundedRectangleBorder(0.0f, 0.0f, w, h, 5.0f, 1.0f);
	if (!computed_) {
		return;
	}
	const bool wide = drawn_.mode == ch::Mode::Wide;
	const float x0 = kInset + 2.0f;
	const float x1 = delayHandleX() - 8.0f;
	const float top = tapsTop();
	const float bottom = tapsBottom();

	// THE TAPS' STRIP: a few guide lines (10 and 30 ms on the root scale), then the band the sweep covers, then each tap's line.
	canvas.setColor(withAlpha(kLine, 0.5f));
	for (const double ms : { 10.0, 30.0 }) {
		canvas.fill(kInset, msToY(ms), w - 2.0f * kInset, 1.0f);
	}
	const double delayMs = std::exp2(static_cast<double>(drawn_.delayLog2)) * 1000.0;
	const float bandTop = depthHandleY();
	const float bandBottom = msToY(delayMs * (1.0 - 0.5 * static_cast<double>(drawn_.depth)));
	canvas.setColor(withAlpha(kModulation, 0.10f));
	canvas.fill(x0, bandTop, x1 - x0, std::max(1.0f, bandBottom - bandTop));
	const int ears = wide ? 1 : 2;
	const int taps = ch::tapCountFor(drawn_.mode, drawn_.voices);
	for (int ear = ears - 1; ear >= 0; --ear) {
		for (int tap = 0; tap < taps; ++tap) {
			canvas.setColor(withAlpha(wide ? kValue : (ear == 0 ? kModulationL : kModulationR), ear == 0 ? 0.95f : 0.7f));
			for (size_t i = 1; i < kTrajectoryPoints; ++i) {
				const float xa = x0 + (x1 - x0) * static_cast<float>(i - 1) / static_cast<float>(kTrajectoryPoints - 1);
				const float xb = x0 + (x1 - x0) * static_cast<float>(i) / static_cast<float>(kTrajectoryPoints - 1);
				canvas.segment(xa, msToY(trajectoryMsForTest(ear, tap, i - 1)), xb, msToY(trajectoryMsForTest(ear, tap, i)), 1.0f, true);
			}
		}
	}
	// THE CURSOR, at the sweep's published phase.
	canvas.setColor(withAlpha(kInk, 0.5f));
	canvas.fill(cursorX() - 0.5f, top, 1.0f, bottom - top);

	// THE MODULATION REACH on the centre delay, while a source is armed on it: a tick along the right edge.
	if (drawnArmed_ && drawnAmount_ != 0.0f) {
		const device::ModDisplay shown = control(ch::Param::Delay).display();
		const auto& desc = ch::kParamDescs[static_cast<size_t>(ch::Param::Delay)];
		const double octaves = static_cast<double>(shown.amount) * (desc.max - desc.min);
		const float yUp = msToY(delayMs * std::exp2(octaves));
		const float yDown = shown.bipolar ? msToY(delayMs * std::exp2(-octaves)) : delayHandleY();
		canvas.setColor(withAlpha(kModulation, 0.55f));
		canvas.fill(delayHandleX() + 6.0f, std::min(yUp, yDown), 3.0f, std::max(1.0f, std::abs(yUp - yDown)));
	}

	// THE HANDLES: the circle on the centre delay, the square on the band's top edge.
	canvas.setColor(kInk);
	canvas.circle(delayHandleX() - 4.0f, delayHandleY() - 4.0f, 8.0f);
	if (!wide || drawn_.depth > 0.0f) {
		canvas.setColor(kValue);
		canvas.fill(depthHandleX() - 3.0f, depthHandleY() - 3.0f, 6.0f, 6.0f);
	}

	// THE MONO FOLD.
	const float fTop = foldTop();
	const float fBottom = foldBottom();
	canvas.setColor(withAlpha(kLine, 0.45f));
	for (const double hz : { 1000.0 }) {
		canvas.fill(hzToX(hz), fTop, 1.0f, fBottom - fTop);
	}
	canvas.setColor(withAlpha(kLine, 0.9f));
	canvas.fill(kInset, dbToFoldY(0.0), w - 2.0f * kInset, 1.0f);
	canvas.setColor(withAlpha(kModulation, 0.08f));
	canvas.fill(kInset, fTop, w - 2.0f * kInset, std::max(0.0f, dbToFoldY(0.0) - fTop));
	canvas.setColor(kAccent);
	for (size_t i = 1; i < foldDb_.size(); ++i) {
		canvas.segment(hzToX(foldHzForTest(i - 1)), dbToFoldY(foldDb_[i - 1]), hzToX(foldHzForTest(i)), dbToFoldY(foldDb_[i]), 1.5f, true);
	}

	// THE CAPTIONS.
	canvas.setColor(kMuted);
	char text[64];
	std::snprintf(text, sizeof(text), "%s", wide ? "wide: one wet, in opposite polarity" : (large_ ? "taps: delay over two cycles, left cool, right warm" : "taps"));
	canvas.text(text, font(kKnobReadoutSize), visage::Font::kLeft, kInset + 2.0f, kInset - 1.0f, w * 0.75f, kCaptionHeight);
	std::snprintf(text, sizeof(text), "%.1f ms", delayMs);
	canvas.text(text, font(kKnobReadoutSize), visage::Font::kRight, w - kInset - 70.0f, kInset - 1.0f, 68.0f, kCaptionHeight);
	canvas.text("mono fold", font(kKnobReadoutSize), visage::Font::kLeft, kInset + 2.0f, fTop - kCaptionHeight - 1.0f, w * 0.5f, kCaptionHeight);
	if (drawnHeard_) {
		std::snprintf(text, sizeof(text), "mono %.2f", static_cast<double>(drawnCorrelation_));
	}
	else {
		std::snprintf(text, sizeof(text), "mono -");
	}
	canvas.text(text, font(kKnobReadoutSize), visage::Font::kRight, w - kInset - 80.0f, fTop - kCaptionHeight - 1.0f, 78.0f, kCaptionHeight);
	if (large_) {
		for (const double hz : { 100.0, 1000.0, 10000.0 }) {
			if (hz >= 1000.0) {
				std::snprintf(text, sizeof(text), "%.0fk", hz / 1000.0);
			}
			else {
				std::snprintf(text, sizeof(text), "%.0f", hz);
			}
			canvas.text(text, font(kKnobReadoutSize), visage::Font::kCenter, hzToX(hz) - 20.0f, fBottom - 11.0f, 40.0f, kCaptionHeight);
		}
	}
}

} // namespace feathers::ui
