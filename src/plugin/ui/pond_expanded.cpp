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

#include "plugin/ui/pond_expanded.h"

#include "plugin/ui/plot_grid.h"
#include "plugin/ui/theme.h"

#include <algorithm>
#include <cmath>

namespace feathers::ui {

namespace pnd = fx::pond;

PondExpanded::PondExpanded(backplane::DeviceHost& host, WidgetRegistry& registry, DeviceInstanceId id, Notifier* notifier)
    : host_(host), device_(id), notifier_(notifier) {
	controls_.resize(static_cast<size_t>(pnd::Param::kCount));
	view_ = std::make_unique<PondView>(host_, device_, control(pnd::Param::StoneX), control(pnd::Param::StoneY),
	                                   control(pnd::Param::LeftX), control(pnd::Param::LeftY), control(pnd::Param::RightX),
	                                   control(pnd::Param::RightY));
	const auto knob = [&](pnd::Param p, const char* caption) {
		auto k = std::make_unique<Knob>(control(p), caption, notifier_);
		k->setFaceDiameter(kKnobDiameter);
		return k;
	};
	size_ = std::make_unique<ValueBox>(control(pnd::Param::Size), "Size");
	semis_ = std::make_unique<ValueBox>(control(pnd::Param::Semis), "Semis");
	key_ = std::make_unique<SwitchChip>(control(pnd::Param::Key), "Key");
	shore_ = std::make_unique<SegmentedControl>(control(pnd::Param::Shore), registry, pnd::kShoreNames, notifier_);
	length_ = knob(pnd::Param::Length, "Length");
	surface_ = knob(pnd::Param::Surface, "Surface");
	decay_ = std::make_unique<ValueBox>(control(pnd::Param::Decay), "Decay");
	murk_ = knob(pnd::Param::Murk, "Murk");
	throw_ = knob(pnd::Param::Throw, "Throw");
	splash_ = knob(pnd::Param::Splash, "Splash");
	rain_ = knob(pnd::Param::Rain, "Rain");
	bob_ = knob(pnd::Param::Bob, "Bob");
	bobRate_ = knob(pnd::Param::BobRate, "Rate");
	seed_ = std::make_unique<ValueBox>(control(pnd::Param::Seed), "Seed");
	still_ = std::make_unique<SwitchChip>(control(pnd::Param::Still), "Still");
	mix_ = knob(pnd::Param::Mix, "Mix");
	hp_ = std::make_unique<WetHighpassControl>(control(pnd::Param::HpWet), nullptr, control(pnd::Param::SubThru), notifier_,
	                                           kKnobDiameter);
	for (visage::Frame* f : std::initializer_list<visage::Frame*> { view_.get(), size_.get(), semis_.get(), key_.get(), shore_.get(),
	                                                                length_.get(), surface_.get(), decay_.get(), murk_.get(),
	                                                                throw_.get(), splash_.get(), rain_.get(), bob_.get(),
	                                                                bobRate_.get(), seed_.get(), still_.get(), mix_.get() }) {
		addChild(f);
	}
	hp_->addTo(*this);
}

DeviceControl& PondExpanded::control(pnd::Param p) const {
	const size_t i = static_cast<size_t>(p);
	if (controls_[i] == nullptr) {
		controls_[i] = std::make_unique<DeviceControl>(host_, device_, pnd::kDescriptor, i, nullptr, nullptr);
	}
	return *controls_[i];
}

bool PondExpanded::isLive(pnd::Param p) const {
	const device::ParamDesc& d = pnd::kParamDescs[static_cast<size_t>(p)];
	if (d.gateControl < 0) {
		return true;
	}
	return device::relevantFor(d, host_.fieldAt(device_, static_cast<size_t>(d.gateControl)));
}

void PondExpanded::modulationBound(ModState* mod, EditHistory* history) {
	for (Knob* k : { length_.get(), surface_.get(), murk_.get(), throw_.get(), splash_.get(), rain_.get(), bob_.get(),
	                 bobRate_.get(), mix_.get() }) {
		k->setModulation(mod, history);
	}
	hp_->setModulation(mod, history);
	for (size_t i = 0; i < static_cast<size_t>(pnd::Param::kCount); ++i) {
		control(static_cast<pnd::Param>(i)).setModulation(mod, history);
	}
	view_->refreshWatch(); // after the adapters: the picture finds the state through them
}

visage::Point PondExpanded::minimumSize() const {
	const float h = kPad + kPictureHeight + kRowGap + 2.0f * (kLabelHeight + kCellHeight + kRowGap) + kCellHeight + kPad;
	return { kPad * 2.0f + kContentWidth, h };
}

visage::Point PondExpanded::maximumSize() const {
	const visage::Point natural = minimumSize();
	return { natural.x + 240.0f, natural.y + 160.0f };
}

std::string PondExpanded::title() const {
	return pnd::kTraits.name;
}

void PondExpanded::resized() { layOut(); }

void PondExpanded::layOut() {
	const bool keyed = !isLive(pnd::Param::Size);
	laidOutKey_ = keyed ? 1 : 0;
	laidOutShore_ = static_cast<int>(std::lround(host_.fieldAt(device_, static_cast<size_t>(pnd::Param::Shore))));
	const float left = kPad;
	const float width = std::max(kContentWidth, visage::Frame::width() - 2.0f * kPad);
	float y = kPad;

	// THE HERO, as wide as the window and as tall as the rows below leave it.
	const float below = kRowGap + 2.0f * (kLabelHeight + kCellHeight + kRowGap) + kCellHeight + kPad;
	const float pictureHeight = std::max(kPictureHeight, height() - y - below);
	view_->setBounds(left, y, width, pictureHeight);
	y += pictureHeight + kRowGap;

	// WATER: the pond's note (or Semis from the played one), Key, the shore and its length, what it is made of, how long
	// it rings and how dark its tail.
	waterY_ = y;
	y += kLabelHeight;
	const float boxY = y + (kCellHeight - ValueBox::kHeight) * 0.5f;
	const float chipY = y + (kCellHeight - SwitchChip::kHeight) * 0.5f;
	size_->setBounds(left, boxY, kCell - 6.0f, ValueBox::kHeight);
	semis_->setBounds(left, boxY, kCell - 6.0f, ValueBox::kHeight);
	size_->setVisible(!keyed);
	semis_->setVisible(keyed);
	key_->setBounds(left + kCell + 4.0f, chipY, kCell - 8.0f, SwitchChip::kHeight);
	shore_->setBounds(left + 2.0f * kCell, y + (kCellHeight - 18.0f) * 0.5f, 2.0f * kCell - 6.0f, 18.0f);
	length_->setBounds(left + 4.0f * kCell, y, kCell, kCellHeight);
	length_->setVisible(isLive(pnd::Param::Length));
	surface_->setBounds(left + 5.0f * kCell, y, kCell, kCellHeight);
	decay_->setBounds(left + 6.0f * kCell, boxY, kCell - 6.0f, ValueBox::kHeight);
	murk_->setBounds(left + 7.0f * kCell, y, kCell, kCellHeight);
	y += kCellHeight + kRowGap;

	// STONE: what each hit does (Throw, Splash) and the weather (Rain). FLOATS: how far and how fast they drift. Seed.
	stoneY_ = y;
	y += kLabelHeight;
	const float rowBoxY = y + (kCellHeight - ValueBox::kHeight) * 0.5f;
	throw_->setBounds(left, y, kCell, kCellHeight);
	splash_->setBounds(left + kCell, y, kCell, kCellHeight);
	rain_->setBounds(left + 2.0f * kCell, y, kCell, kCellHeight);
	floatsX_ = left + 3.0f * kCell + kGroupGap;
	bob_->setBounds(floatsX_, y, kCell, kCellHeight);
	bobRate_->setBounds(floatsX_ + kCell, y, kCell, kCellHeight);
	seed_->setBounds(floatsX_ + 2.0f * kCell + kGroupGap, rowBoxY, kCell - 6.0f, ValueBox::kHeight);
	y += kCellHeight + kRowGap;

	// THE MASTER STRIP: Still on the left; Mix — the one reached for most — last; HP Wet and Sub Thru beside it.
	stripY_ = y - 0.5f * kRowGap;
	still_->setBounds(left, y + (kCellHeight - SwitchChip::kHeight) * 0.5f, kChipWidth, SwitchChip::kHeight);
	mix_->setBounds(left + width - kCell, y, kCell, kCellHeight);
	const float hpX = left + width - 3.0f * kCell - kChipWidth - kRowGap;
	hp_->hertz()->setBounds(hpX, y, kCell, kCellHeight);
	hp_->subThru()->setBounds(hpX + kCell + kRowGap, y + (kCellHeight - SwitchChip::kHeight) * 0.5f, kChipWidth,
	                          SwitchChip::kHeight);
	hp_->showFaces(true, false);
	refreshHp();
}

void PondExpanded::refreshHp() {
	hp_->refresh(host_.fieldAt(device_, static_cast<size_t>(pnd::Param::HpWet)) > static_cast<float>(fx::kWetHighpassLog2Min),
	             host_.fieldAt(device_, static_cast<size_t>(pnd::Param::Mix)) > 0.0f);
}

bool PondExpanded::updateContent() {
	bool relaid = false;
	if ((isLive(pnd::Param::Size) ? 0 : 1) != laidOutKey_ ||
	    static_cast<int>(std::lround(host_.fieldAt(device_, static_cast<size_t>(pnd::Param::Shore)))) != laidOutShore_) {
		layOut();
		redraw();
		relaid = true;
	}
	if (!isVisible()) {
		return false;
	}
	refreshHp(); // Sub Thru greyed while there is no filter or no dry
	const bool changed = view_->refresh() || relaid;
	if (changed) {
		view_->redraw();
		redraw();
	}
	return changed;
}

void PondExpanded::draw(visage::Canvas& canvas) {
	canvas.setColor(kMuted);
	const visage::Font label = font(kKnobLabelSize);
	canvas.text("WATER", label, visage::Font::kLeft, kPad, waterY_, 8.0f * kCell, kLabelHeight);
	canvas.text("STONE", label, visage::Font::kLeft, kPad, stoneY_, 3.0f * kCell, kLabelHeight);
	canvas.text("FLOATS", label, visage::Font::kLeft, floatsX_, stoneY_, 2.0f * kCell, kLabelHeight);
	canvas.setColor(withAlpha(kLine, plot::kCoarseAlpha));
	canvas.segment(kPad, stripY_, width() - kPad, stripY_, plot::kLineWidth, true);
}

visage::Frame* PondExpanded::widgetForTest(pnd::Param p) const {
	switch (p) {
	case pnd::Param::Size: return size_.get();
	case pnd::Param::Key: return key_.get();
	case pnd::Param::Semis: return semis_.get();
	case pnd::Param::Shore: return shore_.get();
	case pnd::Param::Length: return length_.get();
	case pnd::Param::Surface: return surface_.get();
	case pnd::Param::Decay: return decay_.get();
	case pnd::Param::Murk: return murk_.get();
	case pnd::Param::StoneX:
	case pnd::Param::StoneY:
	case pnd::Param::LeftX:
	case pnd::Param::LeftY:
	case pnd::Param::RightX:
	case pnd::Param::RightY: return view_.get();
	case pnd::Param::Throw: return throw_.get();
	case pnd::Param::Splash: return splash_.get();
	case pnd::Param::Rain: return rain_.get();
	case pnd::Param::Bob: return bob_.get();
	case pnd::Param::BobRate: return bobRate_.get();
	case pnd::Param::Seed: return seed_.get();
	case pnd::Param::Still: return still_.get();
	case pnd::Param::HpWet: return hp_->hertz();
	case pnd::Param::SubThru: return hp_->subThru();
	case pnd::Param::Mix: return mix_.get();
	default: return nullptr;
	}
}

} // namespace feathers::ui
