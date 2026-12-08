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

#include "plugin/ui/fm_source_card.h"

#include "plugin/ui/theme.h"

#include <algorithm>
#include <cmath>

namespace feathers::ui {

namespace fsrc = fx::fmsource;

namespace {
constexpr std::array<fsrc::Param, 4> kPitch { fsrc::Param::PitchOct, fsrc::Param::PitchSemi, fsrc::Param::Coarse, fsrc::Param::Fine };
constexpr std::array<const char*, 4> kPitchLabels { "Oct", "Semi", "Coarse", "Fine" };
} // namespace

FmSourceCard::FmSourceCard(backplane::DeviceHost& host, WidgetRegistry& registry, DeviceInstanceId id, Notifier* notifier)
    : host_(host), device_(id), notifier_(notifier) {
	controls_.resize(static_cast<size_t>(fsrc::Param::kCount));
	kind_ = std::make_unique<ValueBox>(control(fsrc::Param::Kind), "");
	kind_->setCompact(true);
	addChild(kind_.get());
	picture_ = std::make_unique<FmWavePicture>(std::array<device::Modulatable*, 4> { &control(fsrc::Param::Sine), &control(fsrc::Param::Triangle), &control(fsrc::Param::Saw), &control(fsrc::Param::Square) }, notifier_);
	addChild(picture_.get());
	for (size_t i = 0; i < kPitch.size(); ++i) {
		pitch_[i] = std::make_unique<ValueBox>(control(kPitch[i]), kPitchLabels[i]);
		addChild(pitch_[i].get());
	}
	const auto makeKnob = [&](fsrc::Param p, const char* caption) {
		auto knob = std::make_unique<Knob>(control(p), caption, notifier_);
		knob->setFaceDiameter(kKnobDiameter);
		addChild(knob.get());
		return knob;
	};
	level_ = makeKnob(fsrc::Param::Level, "Level");
	phase_ = makeKnob(fsrc::Param::Phase, "Phase");
	color_ = makeKnob(fsrc::Param::Color, "Color");
	octave_ = std::make_unique<SegmentedControl>(control(fsrc::Param::Octave), registry, std::span<const char* const>(fsrc::kOctaveNames), notifier_);
	addChild(octave_.get());

	// THE HEAD'S OCCUPANTS — `BalanceCard`'s, word for word.
	onMouseDown() = [this](const visage::MouseEvent& e) {
		noteCardPress(e);
		if (slotMenuAt(e.position)) {
			pressSlotMenu();
		}
		else if (const auto nowOn = enablePressAt(e.position)) {
			if (notifier_ != nullptr) {
				notifier_->say(*nowOn ? "Oscillator on" : "Oscillator off");
			}
		}
	};
}

DeviceControl& FmSourceCard::control(fsrc::Param p) const {
	const size_t i = static_cast<size_t>(p);
	if (controls_[i] == nullptr) {
		controls_[i] = std::make_unique<DeviceControl>(host_, device_, fsrc::kDescriptor, i, mod_, history_);
	}
	return *controls_[i];
}

device::Modulatable* FmSourceCard::enableModulatable() { return &control(fsrc::Param::Enabled); }

bool FmSourceCard::headEnabled() const { return control(fsrc::Param::Enabled).value() >= 0.5; }

int FmSourceCard::kindNow() const {
	return std::clamp(static_cast<int>(std::lround(host_.fieldAt(device_, static_cast<size_t>(fsrc::Param::Kind)))), 0, 2);
}

void FmSourceCard::setModulation(ModState* mod, EditHistory* history) {
	mod_ = mod;
	history_ = history;
	for (std::unique_ptr<Knob>* knob : { &level_, &phase_, &color_ }) {
		(*knob)->setModulation(mod, history);
	}
	for (size_t i = 0; i < static_cast<size_t>(fsrc::Param::kCount); ++i) {
		control(static_cast<fsrc::Param>(i)).setModulation(mod, history);
	}
}

float FmSourceCard::openHeight(int kind) {
	const float head = kSlotHeadHeight + 4.0f + kKindHeight + kRowGap;
	switch (kind) {
	case 1: return head + kCellHeight + kPad; // Noise: Color, Level
	case 2: return head + kCellHeight + kRowGap + kSwitchHeight + kPad; // Sub: Level and the octave switch
	default: return head + kPictureHeight + kRowGap + 2.0f * kBoxHeight + kBoxGap + kRowGap + kCellHeight + kPad;
	}
}

float FmSourceCard::laneHeightAt(float) const { return folded() ? foldedHeight() : openHeight(kindNow()); }

float FmSourceCard::laneExtent(float cross) const {
	if (folded()) {
		return kCardHeadHeight;
	}
	return FxCard::laneExtent(cross);
}

void FmSourceCard::resized() { layOut(); }
void FmSourceCard::foldedChanged() { layOut(); }

void FmSourceCard::layOut() {
	const bool open = !folded();
	const int kind = kindNow();
	laidOutKind_ = kind;
	const float left = bodyLeft() + kPad;
	const float width = std::max(0.0f, bodyWidth() - 2.0f * kPad);
	// UNDER A HEAD ONLY WHERE THERE IS ONE: in a row of cards the head is down the side, and the content starts at the top.
	float y = bodyTopEdge() + kTopPad;
	// `setBounds` unconditionally (CLAUDE.md's DPI rule).
	kind_->setBounds(left, y, width, kKindHeight);
	kind_->setVisible(open);
	y += kKindHeight + kRowGap;
	const float cell = width / 2.0f;
	const auto place = [&](Knob& knob, int column, float rowY, bool show) {
		knob.setBounds(left + cell * static_cast<float>(column), rowY, cell, kCellHeight);
		knob.setVisible(open && show);
	};
	const bool basic = kind == 0;
	picture_->setVisible(open && basic);
	for (std::unique_ptr<ValueBox>& box : pitch_) {
		box->setVisible(open && basic);
	}
	octave_->setVisible(open && kind == 2);
	color_->setVisible(false);
	if (basic) {
		picture_->setBounds(left, y, width, kPictureHeight);
		y += kPictureHeight + kRowGap;
		const float each = std::floor((width - kBoxGap) / 2.0f);
		for (size_t i = 0; i < pitch_.size(); ++i) {
			pitch_[i]->setBounds(left + static_cast<float>(i % 2) * (each + kBoxGap), y + static_cast<float>(i / 2) * (kBoxHeight + kBoxGap), each, kBoxHeight);
		}
		y += 2.0f * kBoxHeight + kBoxGap + kRowGap;
		place(*level_, 0, y, true);
		place(*phase_, 1, y, true);
	}
	else if (kind == 1) {
		place(*color_, 0, y, true);
		place(*level_, 1, y, true);
		phase_->setVisible(false);
	}
	else {
		place(*level_, 0, y, true);
		phase_->setVisible(false);
		octave_->setBounds(left, y + kCellHeight + kRowGap, width, kSwitchHeight);
	}
}

bool FmSourceCard::updateContent() {
	bool changed = false;
	if (kindNow() != laidOutKind_) {
		layOut();
		changed = true;
	}
	if (picture_->refresh()) {
		changed = true;
	}
	if (changed) {
		redraw();
	}
	return changed;
}

void FmSourceCard::drawHeadExtras(visage::Canvas& canvas) { drawSlotMenu(canvas, kMuted); }

void FmSourceCard::drawContent(visage::Canvas&) {}

std::vector<fsrc::Param> FmSourceCard::addressedParamsForTest() const {
	return { fsrc::Param::Enabled, fsrc::Param::Kind, fsrc::Param::Sine, fsrc::Param::Triangle, fsrc::Param::Saw, fsrc::Param::Square, fsrc::Param::PitchOct, fsrc::Param::PitchSemi,
		     fsrc::Param::Coarse, fsrc::Param::Fine, fsrc::Param::Level, fsrc::Param::Phase, fsrc::Param::Color, fsrc::Param::Octave };
}

visage::Frame* FmSourceCard::widgetForTest(fsrc::Param p) const {
	for (size_t i = 0; i < kPitch.size(); ++i) {
		if (kPitch[i] == p) {
			return pitch_[i].get();
		}
	}
	switch (p) {
	case fsrc::Param::Kind: return kind_.get();
	case fsrc::Param::Sine:
	case fsrc::Param::Triangle:
	case fsrc::Param::Saw:
	case fsrc::Param::Square: return picture_.get();
	case fsrc::Param::Level: return level_.get();
	case fsrc::Param::Phase: return phase_.get();
	case fsrc::Param::Color: return color_.get();
	case fsrc::Param::Octave: return octave_.get();
	default: return nullptr;
	}
}

} // namespace feathers::ui