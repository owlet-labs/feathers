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
#include <cmath>

namespace feathers::ui {

namespace mur = fx::murmuration;

MurmurationCard::MurmurationCard(backplane::DeviceHost& host, WidgetRegistry& registry, DeviceInstanceId id, Notifier* notifier)
    : host_(host), device_(id), notifier_(notifier) {
	controls_.resize(static_cast<size_t>(mur::Param::kCount));
	mode_ = std::make_unique<SegmentedControl>(control(mur::Param::Mode), registry, mur::kModeNames, notifier_);
	roost_ = std::make_unique<SwitchChip>(control(mur::Param::Roost), "Roost");
	view_ = std::make_unique<FlockView>(host_, device_, control(mur::Param::Wingspan), control(mur::Param::Altitude),
	                                    control(mur::Param::Reaction));
	const auto knob = [&](mur::Param p, const char* caption) {
		auto k = std::make_unique<Knob>(control(p), caption, notifier_);
		k->setFaceDiameter(kKnobDiameter);
		return k;
	};
	cohesion_ = knob(mur::Param::Cohesion, "Cohesion");
	depth_ = knob(mur::Param::Depth, "Depth");
	linger_ = knob(mur::Param::Linger, "Linger");
	mix_ = knob(mur::Param::Mix, "Mix");
	regen_ = knob(mur::Param::Regen, "Regen");
	regroup_ = std::make_unique<ValueBox>(control(mur::Param::Regroup), "Regroup");
	grain_ = std::make_unique<ValueBox>(control(mur::Param::GrainSize), "Grain");
	for (visage::Frame* f : std::initializer_list<visage::Frame*> { mode_.get(), roost_.get(), view_.get(), cohesion_.get(),
	                                                                depth_.get(), linger_.get(), mix_.get(), regroup_.get(),
	                                                                grain_.get(), regen_.get() }) {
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

bool MurmurationCard::isLive(mur::Param p) const {
	const device::ParamDesc& d = mur::kParamDescs[static_cast<size_t>(p)];
	if (d.gateControl < 0) {
		return true;
	}
	return device::relevantFor(d, host_.fieldAt(device_, static_cast<size_t>(d.gateControl)));
}

void MurmurationCard::setModulation(ModState* mod, EditHistory* history) {
	mod_ = mod;
	history_ = history;
	for (Knob* k : { cohesion_.get(), depth_.get(), linger_.get(), mix_.get(), regen_.get() }) {
		k->setModulation(mod, history);
	}
	for (size_t i = 0; i < static_cast<size_t>(mur::Param::kCount); ++i) {
		control(static_cast<mur::Param>(i)).setModulation(mod, history);
	}
	view_->refreshWatch(); // after the adapters: the picture finds the state through them
}

float MurmurationCard::openHeight() {
	// THE CARD UNIT: the picture takes what the rows leave (`layOut`), so the card is its full height in every mode.
	return kCardUnitHeight;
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
	laidOutMode_ = static_cast<int>(std::lround(host_.fieldAt(device_, static_cast<size_t>(mur::Param::Mode))));
	const bool grains = isLive(mur::Param::GrainSize);
	const float left = bodyLeft() + kPad;
	const float width = std::max(0.0f, bodyWidth() - 2.0f * kPad);
	const float cell = width / static_cast<float>(kCells);

	// ROW 1 — the mode on the left, Roost at the row's end. `setBounds` unconditionally (CLAUDE.md's DPI rule).
	float y = kSlotHeadHeight + 4.0f;
	mode_->setBounds(left, y, std::max(0.0f, width - kChipWidth - kRowGap), kSwitchHeight);
	roost_->setBounds(left + width - kChipWidth, y + (kSwitchHeight - SwitchChip::kHeight) * 0.5f, kChipWidth,
	                  SwitchChip::kHeight);
	y += kSwitchHeight + kRowGap;

	// THE ROWS UNDER THE HERO, from the bottom up: the times row (as tall as a knob: Regen is in it in both modes), then
	// the knobs. The picture takes everything between.
	const float timesHeight = kCellHeight;
	const float bottom = ownFrame().body.bottom() - kPad;
	const float timesY = bottom - timesHeight;
	const float knobsY = timesY - kRowGap - kCellHeight;
	const float pictureHeight = std::max(0.0f, knobsY - kRowGap - y);
	view_->setBounds(left, y, width, pictureHeight);
	view_->setAltitudeLive(isLive(mur::Param::Altitude));

	// THE KNOBS: what the flock does, how far back it plays, how long it lives, how much of it.
	// THE COLUMNS ARE UNEQUAL BECAUSE THE CAPTIONS ARE (`kKnobShare`): COHESION needs more than a quarter of the body,
	// and Mix, the short word, gives it up. The last column takes what is left, so the row fits the body to the pixel.
	Knob* row[] = { cohesion_.get(), depth_.get(), linger_.get(), mix_.get() };
	float x = left;
	float mixX = left;
	float mixWidth = cell;
	for (size_t i = 0; i < 4; ++i) {
		const float w = i < 3 ? width * kKnobShare[i] : std::max(0.0f, left + width - x);
		row[i]->setBounds(x, knobsY, w, kCellHeight);
		row[i]->setVisible(open);
		mixX = x;
		mixWidth = w;
		x += w;
	}
	// THE TIMES AND THE ECHO: Regroup and Regen always; Grain Size only in Grains — hidden, not greyed.
	const float boxY = timesY + (timesHeight - ValueBox::kHeight) * 0.5f;
	regroup_->setBounds(left, boxY, cell * 1.5f - 4.0f, ValueBox::kHeight);
	grain_->setBounds(left + cell * 1.5f, boxY, cell * 1.5f - 4.0f, ValueBox::kHeight);
	regen_->setBounds(mixX, timesY, mixWidth, kCellHeight); // under Mix, in its column
	regroup_->setVisible(open);
	grain_->setVisible(open && grains);
	regen_->setVisible(open);
	for (visage::Frame* f : std::initializer_list<visage::Frame*> { mode_.get(), roost_.get(), view_.get() }) {
		f->setVisible(open);
	}
}

bool MurmurationCard::updateContent() {
	bool changed = false;
	if (static_cast<int>(std::lround(host_.fieldAt(device_, static_cast<size_t>(mur::Param::Mode)))) != laidOutMode_) {
		layOut();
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

void MurmurationCard::drawHeadExtras(visage::Canvas& canvas) {
	drawSlotMenu(canvas, kMuted);
}

void MurmurationCard::drawContent(visage::Canvas&) {}

visage::Frame* MurmurationCard::widgetForTest(mur::Param p) const {
	switch (p) {
	case mur::Param::Mode: return mode_.get();
	case mur::Param::Roost: return roost_.get();
	case mur::Param::Wingspan:
	case mur::Param::Altitude:
	case mur::Param::Reaction: return view_.get();
	case mur::Param::Cohesion: return cohesion_.get();
	case mur::Param::Depth: return depth_.get();
	case mur::Param::Linger: return linger_.get();
	case mur::Param::Mix: return mix_.get();
	case mur::Param::Regroup: return regroup_.get();
	case mur::Param::GrainSize: return grain_.get();
	case mur::Param::Regen: return regen_.get();
	default: return nullptr;
	}
}

} // namespace feathers::ui
