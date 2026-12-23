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

#include "plugin/ui/pond_card.h"

#include "plugin/ui/theme.h"

#include <algorithm>
#include <cmath>

namespace feathers::ui {

namespace pnd = fx::pond;

PondCard::PondCard(backplane::DeviceHost& host, WidgetRegistry&, DeviceInstanceId id, Notifier* notifier)
    : host_(host), device_(id), notifier_(notifier) {
	controls_.resize(static_cast<size_t>(pnd::Param::kCount));
	size_ = std::make_unique<ValueBox>(control(pnd::Param::Size), "Size");
	semis_ = std::make_unique<ValueBox>(control(pnd::Param::Semis), "Semis");
	decay_ = std::make_unique<ValueBox>(control(pnd::Param::Decay), "Decay");
	still_ = std::make_unique<SwitchChip>(control(pnd::Param::Still), "Still");
	view_ = std::make_unique<PondView>(host_, device_, control(pnd::Param::StoneX), control(pnd::Param::StoneY),
	                                   control(pnd::Param::LeftX), control(pnd::Param::LeftY), control(pnd::Param::RightX),
	                                   control(pnd::Param::RightY));
	const auto knob = [&](pnd::Param p, const char* caption) {
		auto k = std::make_unique<Knob>(control(p), caption, notifier_);
		k->setFaceDiameter(kKnobDiameter);
		return k;
	};
	surface_ = knob(pnd::Param::Surface, "Surface");
	murk_ = knob(pnd::Param::Murk, "Murk");
	rain_ = knob(pnd::Param::Rain, "Rain");
	mix_ = knob(pnd::Param::Mix, "Mix");
	for (visage::Frame* f : std::initializer_list<visage::Frame*> { size_.get(), semis_.get(), decay_.get(), still_.get(), view_.get(),
	                                                                surface_.get(), murk_.get(), rain_.get(), mix_.get() }) {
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
				notifier_->say(*nowOn ? "Pond on" : "Pond off");
			}
		}
	};
}

DeviceControl& PondCard::control(pnd::Param p) const {
	const size_t i = static_cast<size_t>(p);
	if (controls_[i] == nullptr) {
		controls_[i] = std::make_unique<DeviceControl>(host_, device_, pnd::kDescriptor, i, mod_, history_);
	}
	return *controls_[i];
}

device::Modulatable* PondCard::enableModulatable() {
	return &control(pnd::Param::Enabled);
}

bool PondCard::headEnabled() const {
	return control(pnd::Param::Enabled).value() >= 0.5;
}

bool PondCard::isLive(pnd::Param p) const {
	const device::ParamDesc& d = pnd::kParamDescs[static_cast<size_t>(p)];
	if (d.gateControl < 0) {
		return true;
	}
	return device::relevantFor(d, host_.fieldAt(device_, static_cast<size_t>(d.gateControl)));
}

void PondCard::setModulation(ModState* mod, EditHistory* history) {
	mod_ = mod;
	history_ = history;
	for (Knob* k : { surface_.get(), murk_.get(), rain_.get(), mix_.get() }) {
		k->setModulation(mod, history);
	}
	for (size_t i = 0; i < static_cast<size_t>(pnd::Param::kCount); ++i) {
		control(static_cast<pnd::Param>(i)).setModulation(mod, history);
	}
	view_->refreshWatch(); // after the adapters: the picture finds the state through them
}

float PondCard::laneHeightAt(float) const {
	return folded() ? foldedHeight() : openHeight();
}

float PondCard::laneExtent(float cross) const {
	if (folded()) {
		return kCardHeadHeight;
	}
	return FxCard::laneExtent(cross);
}

void PondCard::resized() { layOut(); }
void PondCard::foldedChanged() { layOut(); }

void PondCard::layOut() {
	const bool open = !folded();
	const bool keyed = !isLive(pnd::Param::Size);
	laidOutKey_ = keyed ? 1 : 0;
	laidOutShore_ = static_cast<int>(std::lround(host_.fieldAt(device_, static_cast<size_t>(pnd::Param::Shore))));
	const float left = bodyLeft() + kPad;
	const float width = std::max(0.0f, bodyWidth() - 2.0f * kPad);
	const float cell = width / static_cast<float>(kCells);

	// ROW 1 — the pond's note (Semis in Size's place while Key is on: the honesty rule hides the one that means
	// nothing), how long it rings, and Still at the row's end. `setBounds` unconditionally (CLAUDE.md's DPI rule).
	float y = kSlotHeadHeight + 4.0f;
	const float boxWidth = std::max(0.0f, 0.5f * (width - kChipWidth - 2.0f * kRowGap));
	size_->setBounds(left, y, boxWidth, ValueBox::kHeight);
	semis_->setBounds(left, y, boxWidth, ValueBox::kHeight);
	decay_->setBounds(left + boxWidth + kRowGap, y, boxWidth, ValueBox::kHeight);
	still_->setBounds(left + width - kChipWidth, y + (ValueBox::kHeight - SwitchChip::kHeight) * 0.5f, kChipWidth,
	                  SwitchChip::kHeight);
	y += ValueBox::kHeight + kRowGap;

	// THE KNOBS at the bottom; the picture takes everything between.
	const float bottom = ownFrame().body.bottom() - kPad;
	const float knobsY = bottom - kCellHeight;
	view_->setBounds(left, y, width, std::max(0.0f, knobsY - kRowGap - y));
	Knob* row[] = { surface_.get(), murk_.get(), rain_.get(), mix_.get() };
	for (size_t i = 0; i < kCells; ++i) {
		row[i]->setBounds(left + cell * static_cast<float>(i), knobsY, cell, kCellHeight);
		row[i]->setVisible(open);
	}
	size_->setVisible(open && !keyed);
	semis_->setVisible(open && keyed);
	for (visage::Frame* f : std::initializer_list<visage::Frame*> { decay_.get(), still_.get(), view_.get() }) {
		f->setVisible(open);
	}
}

bool PondCard::updateContent() {
	bool changed = false;
	if ((isLive(pnd::Param::Size) ? 0 : 1) != laidOutKey_ ||
	    static_cast<int>(std::lround(host_.fieldAt(device_, static_cast<size_t>(pnd::Param::Shore)))) != laidOutShore_) {
		layOut();
		changed = true;
	}
	if (view_->refresh() || changed) {
		view_->redraw();
		changed = true;
	}
	// **ASK FOR THE FRAME HERE — returning true is the report, not the delivery** (`InjectCard::updateContent`).
	if (changed) {
		redraw();
	}
	return changed;
}

void PondCard::drawHeadExtras(visage::Canvas& canvas) {
	drawSlotMenu(canvas, kMuted);
}

void PondCard::drawContent(visage::Canvas&) {}

visage::Frame* PondCard::widgetForTest(pnd::Param p) const {
	switch (p) {
	case pnd::Param::Size: return size_.get();
	case pnd::Param::Semis: return semis_.get();
	case pnd::Param::Decay: return decay_.get();
	case pnd::Param::Still: return still_.get();
	case pnd::Param::StoneX:
	case pnd::Param::StoneY:
	case pnd::Param::LeftX:
	case pnd::Param::LeftY:
	case pnd::Param::RightX:
	case pnd::Param::RightY: return view_.get();
	case pnd::Param::Surface: return surface_.get();
	case pnd::Param::Murk: return murk_.get();
	case pnd::Param::Rain: return rain_.get();
	case pnd::Param::Mix: return mix_.get();
	default: return nullptr;
	}
}

} // namespace feathers::ui
