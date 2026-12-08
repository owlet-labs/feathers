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

#include "plugin/ui/chorus_face.h"

#include <algorithm>
#include <string>

namespace feathers::ui {

namespace ch = fx::chorus;
using P = ch::Param;

namespace {

struct KnobSpec {
	P param;
	const char* caption;
};
constexpr KnobSpec kCardKnobs[] = { { P::Delay, "Delay" }, { P::Depth, "Depth" }, { P::Rate, "Rate" }, { P::Width, "Width" }, { P::Mix, "Mix" } };
constexpr KnobSpec kWindowKnobs[] = { { P::Delay, "Delay" }, { P::Depth, "Depth" },   { P::Rate, "Rate" }, { P::Width, "Width" }, { P::Offset, "Offset" },
	                                  { P::Feedback, "Feedback" }, { P::Hp, "HP" }, { P::Lp, "LP" },     { P::Mix, "Mix" } };

} // namespace

ChorusFace::ChorusFace(Surface surface, backplane::DeviceHost& host, DeviceInstanceId id, WidgetRegistry& registry, Notifier* notifier, visage::Frame& parent)
    : surface_(surface), host_(host), device_(id) {
	const bool window = surface == Surface::Window;
	plot_ = std::make_unique<ChorusPlot>(host, id, window);
	parent.addChild(plot_.get());
	mode_ = std::make_unique<SegmentedControl>(control(P::Mode), registry, ch::kModeNames, notifier);
	parent.addChild(mode_.get());
	voices_ = std::make_unique<SegmentedControl>(control(P::Voices), registry, ch::kVoiceNames, notifier);
	parent.addChild(voices_.get());
	sync_ = std::make_unique<ValueBox>(control(P::Sync), "Sync");
	parent.addChild(sync_.get());
	retrig_ = std::make_unique<ValueBox>(control(P::Retrig), "Retrig");
	parent.addChild(retrig_.get());
	monoSafe_ = std::make_unique<FaderPill>(control(P::MonoSafe), control(P::MonoSafeOn), "Mono safe");
	parent.addChild(monoSafe_.get());
	poly_ = std::make_unique<SwitchChip>(control(P::Poly), "Poly");
	parent.addChild(poly_.get());
	if (window) {
		shape_ = std::make_unique<SegmentedControl>(control(P::Shape), registry, ch::kShapeNames, notifier);
		parent.addChild(shape_.get());
		seed_ = std::make_unique<ValueBox>(control(P::Seed), "Seed");
		parent.addChild(seed_.get());
		for (const KnobSpec& k : kWindowKnobs) {
			addKnob(k.param, k.caption, kWindowKnobDiameter, notifier, parent);
		}
	}
	else {
		for (const KnobSpec& k : kCardKnobs) {
			addKnob(k.param, k.caption, kCardKnobDiameter, notifier, parent);
		}
	}
	applyGates();
}

void ChorusFace::addKnob(P p, const char* caption, float diameter, Notifier* notifier, visage::Frame& parent) {
	auto k = std::make_unique<Knob>(control(p), caption, notifier);
	k->setFaceDiameter(diameter);
	parent.addChild(k.get());
	knobs_.push_back({ p, std::move(k) });
}

Knob* ChorusFace::knobFor(P p) const {
	for (const KnobSlot& k : knobs_) {
		if (k.param == p) {
			return k.knob.get();
		}
	}
	return nullptr;
}

DeviceControl& ChorusFace::control(P p) const {
	const size_t i = static_cast<size_t>(p);
	if (controls_[i] == nullptr) {
		controls_[i] = std::make_unique<DeviceControl>(host_, device_, ch::kDescriptor, i, mod_, history_);
	}
	return *controls_[i];
}

void ChorusFace::setModulation(ModState* mod, EditHistory* history) {
	mod_ = mod;
	history_ = history;
	for (KnobSlot& k : knobs_) {
		k.knob->setModulation(mod, history);
	}
	plot_->setModulation(mod, history);
	for (size_t i = 0; i < ch::kParamCount; ++i) {
		control(static_cast<P>(i)).setModulation(mod, history);
	}
}

ch::Retrig ChorusFace::currentRetrig() const {
	return static_cast<ch::Retrig>(std::clamp(static_cast<int>(std::lround(host_.fieldAt(device_, static_cast<size_t>(P::Retrig)))), 0, static_cast<int>(ch::Retrig::kCount) - 1));
}

bool ChorusFace::rateLive() const { return isLive(P::Rate) && currentRetrig() != ch::Retrig::Off; }

bool ChorusFace::syncLive() const { return currentRetrig() != ch::Retrig::Off; }

bool ChorusFace::isLive(P p) const {
	const device::ParamDesc& d = ch::kParamDescs[static_cast<size_t>(p)];
	return d.gateControl < 0 || device::relevantFor(d, host_.fieldAt(device_, static_cast<size_t>(d.gateControl)));
}

void ChorusFace::applyGates() {
	voices_->setEnabled(isLive(P::Voices));
	sync_->setEnabled(syncLive());
	if (Knob* k = knobFor(P::Rate)) {
		k->setEnabled(rateLive());
	}
	if (Knob* k = knobFor(P::Width)) {
		k->setEnabled(isLive(P::Width));
	}
	if (Knob* k = knobFor(P::Offset)) {
		k->setEnabled(isLive(P::Offset));
	}
	monoSafe_->setActive(isLive(P::MonoSafe));
	if (seed_ != nullptr) {
		seed_->setEnabled(isLive(P::Seed));
	}
	// A GREYED CONTROL SAYS WHY: its tooltip is the declared one and the reason its gate is closed, restored when it opens.
	const auto say = [&](P p, const char* reason) {
		const char* declared = ch::kParamDescs[static_cast<size_t>(p)].tooltip;
		control(p).setTooltipOverride(isLive(p) ? std::string {} : std::string(declared != nullptr ? declared : "") + " Greyed: " + reason);
	};
	say(P::Voices, "only Ensemble has a choice of taps, the other modes have two.");
	// RATE AND SYNC: the sweep runs in Free, Retrigger and Once; Off holds it still. A tempo division replaces Rate.
	const auto sayHeld = [&](P p, const char* heldReason, const char* otherReason) {
		const bool held = currentRetrig() == ch::Retrig::Off;
		const bool live = p == P::Rate ? rateLive() : syncLive();
		const char* declared = ch::kParamDescs[static_cast<size_t>(p)].tooltip;
		control(p).setTooltipOverride(live ? std::string {} : std::string(declared != nullptr ? declared : "") + " Greyed: " + (held ? heldReason : otherReason));
	};
	sayHeld(P::Rate, "Retrig is Off, so the sweep is held still.", "a tempo division sets the rate (Sync).");
	sayHeld(P::Sync, "Retrig is Off, so the sweep is held still.", "");
	for (const P p : { P::Width, P::Offset, P::MonoSafe, P::MonoSafeOn }) {
		say(p, "Wide is one wet signal that sums to nothing in mono, so there is nothing for this to act on.");
	}
	say(P::Seed, "only the Drift shape reads the Seed.");
}

ChorusFace::Changes ChorusFace::refresh() {
	Changes c;
	const int mode = static_cast<int>(std::lround(host_.fieldAt(device_, static_cast<size_t>(P::Mode))));
	const int sync = static_cast<int>(std::lround(host_.fieldAt(device_, static_cast<size_t>(P::Sync))));
	const int shape = static_cast<int>(std::lround(host_.fieldAt(device_, static_cast<size_t>(P::Shape))));
	const int retrig = static_cast<int>(std::lround(host_.fieldAt(device_, static_cast<size_t>(P::Retrig))));
	if (mode != drawnMode_ || (sync == 0) != (drawnSync_ == 0) || shape != drawnShape_ || retrig != drawnRetrig_) {
		applyGates();
		c.gates = true;
	}
	drawnMode_ = mode;
	drawnSync_ = sync;
	drawnShape_ = shape;
	drawnRetrig_ = retrig;
	c.picture = plot_->update();
	return c;
}

//--------//
// Layout //
//--------//

float ChorusFace::cardHeight() {
	return kCardPlotHeight + kRowGap + 2.0f * kSegmentHeight + kRowGap + kRowGap + kCardKnobHeight + kRowGap + 2.0f * std::max(ValueBox::kHeight, kPillHeight) + kRowGap;
}

void ChorusFace::placeKnobs(const std::vector<Knob*>& knobs, float left, float y, float width, float height, bool visible) {
	const float cell = width / static_cast<float>(std::max<size_t>(knobs.size(), 1));
	for (size_t i = 0; i < knobs.size(); ++i) {
		// EVERY `setBounds` UNCONDITIONAL — a scale change moves nothing logical.
		knobs[i]->setBounds(left + cell * static_cast<float>(i), y, cell, height);
		knobs[i]->setVisible(visible);
	}
}

float ChorusFace::layOutCard(float left, float top, float width, bool visible) {
	float y = top;
	plot_->setBounds(left, y, width, kCardPlotHeight);
	plot_->setVisible(visible);
	y += kCardPlotHeight + kRowGap;
	mode_->setBounds(left, y, width, kSegmentHeight);
	mode_->setVisible(visible);
	y += kSegmentHeight + kRowGap;
	voices_->setBounds(left, y, width, kSegmentHeight);
	voices_->setVisible(visible);
	y += kSegmentHeight + kRowGap;
	std::vector<Knob*> row;
	for (const KnobSpec& k : kCardKnobs) {
		row.push_back(knobFor(k.param));
	}
	placeKnobs(row, left, y, width, kCardKnobHeight, visible);
	y += kCardKnobHeight + kRowGap;
	const float rowH = std::max(ValueBox::kHeight, kPillHeight);
	const float half = std::floor((width - kCellGap) * 0.5f);
	sync_->setBounds(left, y + (rowH - ValueBox::kHeight) * 0.5f, half, ValueBox::kHeight);
	sync_->setVisible(visible);
	retrig_->setBounds(left + half + kCellGap, y + (rowH - ValueBox::kHeight) * 0.5f, std::max(0.0f, width - half - kCellGap), ValueBox::kHeight);
	retrig_->setVisible(visible);
	y += rowH + kRowGap;
	poly_->setBounds(left, y + (rowH - SwitchChip::kHeight) * 0.5f, kPolyWidth, SwitchChip::kHeight);
	poly_->setVisible(visible);
	const float pillLeft = left + kPolyWidth + kCellGap;
	monoSafe_->setBounds(pillLeft, y + (rowH - kPillHeight) * 0.5f, std::max(0.0f, left + width - pillLeft), kPillHeight);
	monoSafe_->setVisible(visible);
	return y + rowH;
}

visage::Point ChorusFace::windowMinimum() {
	return { 9.0f * 62.0f, kWindowPlotMinHeight + kRowGap + kSegmentHeight + kRowGap + kWindowKnobHeight + kRowGap + std::max(ValueBox::kHeight, kPillHeight) };
}

void ChorusFace::layOutWindow(visage::Bounds area) {
	const float left = area.x();
	const float width = area.width();
	const float rowH = std::max(ValueBox::kHeight, kPillHeight);
	const float rows = kSegmentHeight + kRowGap + kWindowKnobHeight + kRowGap + rowH + kRowGap;
	const float plotH = std::max(kWindowPlotMinHeight, area.height() - rows);
	float y = area.y();
	plot_->setBounds(left, y, width, plotH);
	plot_->setVisible(true);
	y += plotH + kRowGap;
	const float third = std::floor((width - 2.0f * kCellGap) / 3.0f);
	mode_->setBounds(left, y, third, kSegmentHeight);
	mode_->setVisible(true);
	voices_->setBounds(left + third + kCellGap, y, third, kSegmentHeight);
	voices_->setVisible(true);
	shape_->setBounds(left + 2.0f * (third + kCellGap), y, third, kSegmentHeight);
	shape_->setVisible(true);
	y += kSegmentHeight + kRowGap;
	std::vector<Knob*> row;
	for (const KnobSpec& k : kWindowKnobs) {
		row.push_back(knobFor(k.param));
	}
	placeKnobs(row, left, y, width, kWindowKnobHeight, true);
	y += kWindowKnobHeight + kRowGap;
	const float boxW = std::floor(width * 0.17f);
	sync_->setBounds(left, y + (rowH - ValueBox::kHeight) * 0.5f, boxW, ValueBox::kHeight);
	sync_->setVisible(true);
	retrig_->setBounds(left + boxW + kCellGap, y + (rowH - ValueBox::kHeight) * 0.5f, boxW, ValueBox::kHeight);
	retrig_->setVisible(true);
	seed_->setBounds(left + 2.0f * (boxW + kCellGap), y + (rowH - ValueBox::kHeight) * 0.5f, boxW, ValueBox::kHeight);
	seed_->setVisible(true);
	poly_->setBounds(left + 3.0f * (boxW + kCellGap), y + (rowH - SwitchChip::kHeight) * 0.5f, kPolyWidth, SwitchChip::kHeight);
	poly_->setVisible(true);
	const float pillLeft = left + 3.0f * (boxW + kCellGap) + kPolyWidth + kCellGap;
	monoSafe_->setBounds(pillLeft, y + (rowH - kPillHeight) * 0.5f, std::max(0.0f, left + width - pillLeft), kPillHeight);
	monoSafe_->setVisible(true);
}

//-----------//
// For tests //
//-----------//

std::vector<P> ChorusFace::addressedParams() const {
	std::vector<P> out { P::Mode, P::Voices, P::Sync, P::Retrig, P::MonoSafe, P::MonoSafeOn, P::Poly, P::Delay, P::Depth };
	for (const KnobSlot& k : knobs_) {
		if (std::find(out.begin(), out.end(), k.param) == out.end()) {
			out.push_back(k.param);
		}
	}
	if (surface_ == Surface::Window) {
		out.push_back(P::Shape);
		out.push_back(P::Seed);
	}
	return out;
}

visage::Frame* ChorusFace::widgetFor(P p) const {
	switch (p) {
	case P::Mode:
		return mode_.get();
	case P::Voices:
		return voices_.get();
	case P::Shape:
		return shape_.get();
	case P::Sync:
		return sync_.get();
	case P::Retrig:
		return retrig_.get();
	case P::Seed:
		return seed_.get();
	case P::Poly:
		return poly_.get();
	case P::MonoSafe:
	case P::MonoSafeOn:
		return monoSafe_.get();
	default:
		return knobFor(p);
	}
}

} // namespace feathers::ui
