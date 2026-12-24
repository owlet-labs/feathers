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

#include "plugin/ui/candle_card.h"

#include "plugin/ui/theme.h"

#include <algorithm>
#include <cmath>

namespace feathers::ui {

namespace cdl = fx::candle;

bool candleLightFires(const backplane::DeviceHost& host, DeviceInstanceId id, uint32_t& fires) {
	if (host.readingCountAt(id) < static_cast<size_t>(cdl::Reading::kCount)) {
		return false;
	}
	const float v = host.readingAt(id, static_cast<size_t>(cdl::Reading::LightSeq));
	fires = std::isfinite(v) && v >= 0.0f ? static_cast<uint32_t>(std::lround(v)) : 0u;
	return true;
}

std::unique_ptr<ValueBox> candleBox(DeviceControl& control, std::string label) {
	auto box = std::make_unique<ValueBox>(control, std::move(label));
	const DeviceControl* adapter = &control;
	box->setReadoutFormatter([adapter](double at) { return adapter->textAt(at); });
	return box;
}

CandleCard::CandleCard(backplane::DeviceHost& host, WidgetRegistry& registry, DeviceInstanceId id, Notifier* notifier)
    : host_(host), device_(id), notifier_(notifier) {
	controls_.resize(static_cast<size_t>(cdl::Param::kCount));
	wick_ = std::make_unique<SegmentedControl>(control(cdl::Param::Wick), registry, cdl::kWickNames, notifier_);
	wax_ = candleBox(control(cdl::Param::Wax), "Burn");
	stopTime_ = candleBox(control(cdl::Param::StopTime), "Stop");
	view_ = std::make_unique<CandleView>(host_, device_, control(cdl::Param::Heat), control(cdl::Param::Pool));
	const auto knob = [&](cdl::Param p, const char* caption) {
		auto k = std::make_unique<Knob>(control(p), caption, notifier_);
		k->setFaceDiameter(kKnobDiameter);
		return k;
	};
	drip_ = knob(cdl::Param::Drip, "Drip");
	blobs_ = knob(cdl::Param::Blobs, "Blobs");
	halo_ = knob(cdl::Param::Halo, "Halo");
	mix_ = knob(cdl::Param::Mix, "Mix");
	trig_ = std::make_unique<TrigPad>(control(cdl::Param::Trig),
	                                  [&host, id](uint32_t& fires) { return candleLightFires(host, id, fires); });
	hits_ = std::make_unique<SwitchChip>(control(cdl::Param::FeedHits), "Hits");
	notes_ = std::make_unique<SwitchChip>(control(cdl::Param::FeedNotes), "Notes");
	catch_ = candleBox(control(cdl::Param::Catch), "Catch");
	splat_ = candleBox(control(cdl::Param::Splat), "Splat");
	restart_ = candleBox(control(cdl::Param::Restart), "Restart");
	for (visage::Frame* f : std::initializer_list<visage::Frame*> { wick_.get(), wax_.get(), stopTime_.get(), view_.get(), drip_.get(),
	                                                                blobs_.get(), halo_.get(), mix_.get(), trig_.get(),
	                                                                hits_.get(), notes_.get(), catch_.get(), splat_.get(), restart_.get() }) {
		addChild(f);
	}

	// THE HEAD'S OCCUPANTS — `ClipCard`'s, word for word.
	onMouseDown() = [this](const visage::MouseEvent& e) {
		noteCardPress(e);
		if (slotMenuAt(e.position)) {
			pressSlotMenu();
		}
		else if (const auto nowOn = enablePressAt(e.position)) {
			if (notifier_ != nullptr) {
				notifier_->say(*nowOn ? "Wax on" : "Wax off");
			}
		}
	};
}

DeviceControl& CandleCard::control(cdl::Param p) const {
	const size_t i = static_cast<size_t>(p);
	if (controls_[i] == nullptr) {
		controls_[i] = std::make_unique<DeviceControl>(host_, device_, cdl::kDescriptor, i, mod_, history_);
	}
	return *controls_[i];
}

device::Modulatable* CandleCard::enableModulatable() {
	return &control(cdl::Param::Enabled);
}

bool CandleCard::headEnabled() const {
	return control(cdl::Param::Enabled).value() >= 0.5;
}

int CandleCard::wick() const {
	return static_cast<int>(std::lround(host_.fieldAt(device_, static_cast<size_t>(cdl::Param::Wick))));
}

void CandleCard::setModulation(ModState* mod, EditHistory* history) {
	mod_ = mod;
	history_ = history;
	for (Knob* k : { drip_.get(), blobs_.get(), halo_.get(), mix_.get() }) {
		k->setModulation(mod, history);
	}
	for (size_t i = 0; i < static_cast<size_t>(cdl::Param::kCount); ++i) {
		control(static_cast<cdl::Param>(i)).setModulation(mod, history);
	}
	view_->refreshWatch(); // after the adapters: the picture finds the state through them
}

float CandleCard::laneHeightAt(float) const {
	return folded() ? foldedHeight() : openHeight();
}

float CandleCard::laneExtent(float cross) const {
	if (folded()) {
		return kCardHeadHeight;
	}
	return FxCard::laneExtent(cross);
}

void CandleCard::resized() { layOut(); }
void CandleCard::foldedChanged() { layOut(); }

void CandleCard::layOut() {
	const bool open = !folded();
	laidOutWick_ = wick();
	const float left = bodyLeft() + kPad;
	const float width = std::max(0.0f, bodyWidth() - 2.0f * kPad);

	// ROW 1 — the wick, and Wax at the row's end. `setBounds` unconditionally (CLAUDE.md's DPI rule).
	float y = kSlotHeadHeight + 4.0f;
	wick_->setBounds(left, y + 0.5f * (ValueBox::kHeight - kSegmentHeight), std::max(0.0f, width - kWaxWidth - kRowGap),
	                 kSegmentHeight);
	// THE TOP ROW's BOX BY WICK: Burn in Freeze and Melt, Stop Time (gated Stop) in Stop, in the same place.
	const bool stop = laidOutWick_ == static_cast<int>(cdl::Wick::Stop);
	wax_->setBounds(left + width - kWaxWidth, y, kWaxWidth, ValueBox::kHeight);
	stopTime_->setBounds(left + width - kWaxWidth, y, kWaxWidth, ValueBox::kHeight);
	wax_->setVisible(open && !stop);
	stopTime_->setVisible(open && stop);
	y += ValueBox::kHeight + kRowGap;

	// THE ROWS UNDER THE HERO, from the bottom up: what lights the candle and the wick's own control, then the knobs. The
	// picture takes everything between.
	const float bottom = ownFrame().body.bottom() - kPad;
	const float lightsY = bottom - ValueBox::kHeight;
	const float knobsY = lightsY - kRowGap - kCellHeight;
	view_->setBounds(left, y, width, std::max(0.0f, knobsY - kRowGap - y));
	const float cell = width / static_cast<float>(kCells);
	Knob* row[kCells] = { drip_.get(), blobs_.get(), halo_.get(), mix_.get() };
	for (size_t i = 0; i < kCells; ++i) {
		row[i]->setBounds(left + cell * static_cast<float>(i), knobsY, cell, kCellHeight);
		row[i]->setVisible(open);
	}

	// THE LIGHTS: the Trig's pad (lit on each light), Hits, and the box for the wick's own control — only the one its
	// wick has, the others hidden (each is gated on the wick, or on the card belongs with it: the honesty rule).
	trig_->setBounds(left + 0.5f * (kPadCell - TrigPad::kDiameter), lightsY + 0.5f * (ValueBox::kHeight - TrigPad::kDiameter),
	                 TrigPad::kDiameter, TrigPad::kDiameter);
	// MARBLE RUN's FEEDS beside it: Hits and Notes (the Clock, its Rate and Poisson are the window's: the card has room
	// for two beside the wick's box).
	const float chipsY = lightsY + 0.5f * (ValueBox::kHeight - SwitchChip::kHeight);
	SwitchChip* feeds[] = { hits_.get(), notes_.get() };
	for (size_t i = 0; i < 2; ++i) {
		feeds[i]->setBounds(left + kPadCell + 4.0f + static_cast<float>(i) * (kFeedChipWidth + 4.0f), chipsY, kFeedChipWidth,
		                    SwitchChip::kHeight);
	}
	const int w = laidOutWick_;
	ValueBox* boxes[] = { catch_.get(), splat_.get(), restart_.get() };
	const int wicks[] = { static_cast<int>(cdl::Wick::Freeze), static_cast<int>(cdl::Wick::Melt), static_cast<int>(cdl::Wick::Stop) };
	for (size_t i = 0; i < 3; ++i) {
		boxes[i]->setBounds(left + width - kModeWidth, lightsY, kModeWidth, ValueBox::kHeight);
		boxes[i]->setVisible(open && w == wicks[i]);
	}
	for (visage::Frame* f : std::initializer_list<visage::Frame*> { wick_.get(), view_.get(), trig_.get(), hits_.get(),
	                                                                notes_.get() }) {
		f->setVisible(open);
	}
}

bool CandleCard::updateContent() {
	bool changed = false;
	if (wick() != laidOutWick_) {
		layOut();
		changed = true;
	}
	if (trig_->poll()) {
		changed = true;
	}
	if (view_->refresh()) {
		view_->redraw();
		changed = true;
	}
	// **ASK FOR THE FRAME HERE — returning true is the report, not the delivery** (`InjectCard::updateContent`).
	if (changed) {
		redraw();
	}
	return changed;
}

void CandleCard::drawHeadExtras(visage::Canvas& canvas) {
	drawSlotMenu(canvas, kMuted);
}

void CandleCard::drawContent(visage::Canvas&) {}

visage::Frame* CandleCard::widgetForTest(cdl::Param p) const {
	switch (p) {
	case cdl::Param::Wick: return wick_.get();
	case cdl::Param::Wax: return wax_.get();
	case cdl::Param::StopTime: return stopTime_.get();
	case cdl::Param::Heat:
	case cdl::Param::Pool: return view_.get();
	case cdl::Param::Drip: return drip_.get();
	case cdl::Param::Blobs: return blobs_.get();
	case cdl::Param::Halo: return halo_.get();
	case cdl::Param::Mix: return mix_.get();
	case cdl::Param::Trig: return trig_.get();
	case cdl::Param::FeedHits: return hits_.get();
	case cdl::Param::FeedNotes: return notes_.get();
	case cdl::Param::Catch: return catch_.get();
	case cdl::Param::Splat: return splat_.get();
	case cdl::Param::Restart: return restart_.get();
	default: return nullptr;
	}
}

} // namespace feathers::ui
