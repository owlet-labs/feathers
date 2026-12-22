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

#include "plugin/ui/murmuration_card.h"

#include "plugin/ui/theme.h"

#include <algorithm>
#include <array>

namespace feathers::ui {

namespace mur = fx::murmuration;

namespace {

/// THE KNOBS IN FLOW ORDER: the flock and how it behaves, then where it plays.
constexpr std::array<mur::Param, 9> kKnobs { mur::Param::Flock,    mur::Param::Cohesion, mur::Param::Fear,
	                                         mur::Param::Regroup,  mur::Param::Mix,      mur::Param::Altitude,
	                                         mur::Param::Wingspan, mur::Param::Depth,    mur::Param::Seed };
constexpr std::array<const char*, 9> kCaptions { "Flock",    "Cohesion", "Fear",  "Regroup", "Mix",
	                                             "Altitude", "Wingspan", "Depth", "Seed" };

} // namespace

MurmurationCard::MurmurationCard(backplane::DeviceHost& host, WidgetRegistry&, DeviceInstanceId id, Notifier* notifier)
    : host_(host), device_(id), notifier_(notifier) {
	controls_.resize(static_cast<size_t>(mur::Param::kCount));
	roost_ = std::make_unique<SwitchChip>(control(mur::Param::Roost), "Roost");
	addChild(roost_.get());
	for (size_t i = 0; i < kKnobs.size(); ++i) {
		auto knob = std::make_unique<Knob>(control(kKnobs[i]), kCaptions[i], notifier_);
		knob->setFaceDiameter(kKnobDiameter);
		addChild(knob.get());
		knobs_.push_back(std::move(knob));
	}

	// THE HEAD'S OCCUPANTS — `ClipCard`'s, word for word.
	onMouseDown() = [this](const visage::MouseEvent& e) {
		noteCardPress(e);
		if (slotMenuAt(e.position)) {
			pressSlotMenu();
		}
		else if (const auto nowOn = enablePressAt(e.position)) {
			if (notifier_ != nullptr) {
				notifier_->say(*nowOn ? "Murmuration on" : "Murmuration off");
			}
		}
	};
}

DeviceControl& MurmurationCard::control(mur::Param p) const {
	const size_t i = static_cast<size_t>(p);
	if (controls_[i] == nullptr) {
		controls_[i] = std::make_unique<DeviceControl>(host_, device_, mur::kDescriptor, i, mod_, history_);
	}
	return *controls_[i];
}

device::Modulatable* MurmurationCard::enableModulatable() {
	return &control(mur::Param::Enabled);
}

bool MurmurationCard::headEnabled() const {
	return control(mur::Param::Enabled).value() >= 0.5;
}

void MurmurationCard::setModulation(ModState* mod, EditHistory* history) {
	mod_ = mod;
	history_ = history;
	for (auto& knob : knobs_) {
		knob->setModulation(mod, history);
	}
	for (size_t i = 0; i < static_cast<size_t>(mur::Param::kCount); ++i) {
		control(static_cast<mur::Param>(i)).setModulation(mod, history);
	}
}

float MurmurationCard::openHeight() {
	return kSlotHeadHeight + 4.0f + kSwitchHeight + kRowGap + 2.0f * kCellHeight + kRowGap + kPad;
}

float MurmurationCard::laneHeightAt(float) const {
	return folded() ? foldedHeight() : openHeight();
}

float MurmurationCard::laneExtent(float cross) const {
	if (folded()) {
		return kCardHeadHeight;
	}
	return FxCard::laneExtent(cross);
}

void MurmurationCard::resized() { layOut(); }
void MurmurationCard::foldedChanged() { layOut(); }

void MurmurationCard::layOut() {
	const bool open = !folded();
	const float left = bodyLeft() + kPad;
	const float width = std::max(0.0f, bodyWidth() - 2.0f * kPad);
	const float cell = width / static_cast<float>(kKnobsPerRow);

	// ROW 1 — Roost at the row's end. `setBounds` unconditionally (CLAUDE.md's DPI rule).
	float y = kSlotHeadHeight + 4.0f;
	roost_->setBounds(left + width - kChipWidth, y + (kSwitchHeight - SwitchChip::kHeight) * 0.5f, kChipWidth,
	                  SwitchChip::kHeight);
	roost_->setVisible(open);
	y += kSwitchHeight + kRowGap;

	// THE KNOBS, five to a row.
	for (size_t i = 0; i < kKnobs.size(); ++i) {
		const float row = static_cast<float>(i / kKnobsPerRow);
		const float col = static_cast<float>(i % kKnobsPerRow);
		knobs_[i]->setBounds(left + cell * col, y + row * (kCellHeight + kRowGap), cell, kCellHeight);
		knobs_[i]->setVisible(open);
	}
}

void MurmurationCard::drawHeadExtras(visage::Canvas& canvas) {
	drawSlotMenu(canvas, kMuted);
}

void MurmurationCard::drawContent(visage::Canvas&) {}

visage::Frame* MurmurationCard::widgetForTest(mur::Param p) const {
	for (size_t i = 0; i < kKnobs.size(); ++i) {
		if (kKnobs[i] == p) {
			return knobs_[i].get();
		}
	}
	return p == mur::Param::Roost ? roost_.get() : nullptr;
}

} // namespace feathers::ui
