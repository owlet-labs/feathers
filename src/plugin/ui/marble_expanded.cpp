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

#include "plugin/ui/marble_expanded.h"

#include "plugin/ui/generic_card.h"
#include "plugin/ui/marble_card.h"
#include "plugin/ui/plot_grid.h"
#include "plugin/ui/theme.h"

#include <algorithm>
#include <cmath>

namespace feathers::ui {

namespace mbl = fx::marble;

MarbleExpanded::MarbleExpanded(backplane::DeviceHost& host, WidgetRegistry& /*registry*/, DeviceInstanceId id, Notifier* notifier)
    : host_(host), device_(id), notifier_(notifier) {
	controls_.resize(static_cast<size_t>(mbl::Param::kCount));
	view_ = std::make_unique<MarbleView>(host_, device_, control(mbl::Param::Height), control(mbl::Param::Slope));
	const auto knob = [&](mbl::Param p, const char* caption) {
		auto k = std::make_unique<Knob>(control(p), caption, notifier_);
		k->setFaceDiameter(kKnobDiameter);
		return k;
	};
	trig_ = std::make_unique<TrigPad>(control(mbl::Param::Trig),
	                                  [&host, id](uint32_t& fires) { return marbleTrigFires(host, id, fires); });
	feeds_ = { std::make_unique<SwitchChip>(control(mbl::Param::FeedHits), "Hits"),
		       std::make_unique<SwitchChip>(control(mbl::Param::FeedClock), "Clock"),
		       std::make_unique<SwitchChip>(control(mbl::Param::FeedNotes), "Notes") };
	rate_ = std::make_unique<ValueBox>(control(mbl::Param::Rate), "Rate");
	poisson_ = std::make_unique<SwitchChip>(control(mbl::Param::Poisson), "Poisson");
	size_ = knob(mbl::Param::Size, "Size");
	sync_ = std::make_unique<SwitchChip>(control(mbl::Param::Sync), "Sync");
	height_ = std::make_unique<ValueBox>(control(mbl::Param::Height), "Height");
	heightBeats_ = std::make_unique<ValueBox>(control(mbl::Param::HeightBeats), "Height");
	bounce_ = knob(mbl::Param::Bounce, "Bounce");
	bounceVar_ = knob(mbl::Param::BounceVar, "B. Var");
	spin_ = knob(mbl::Param::Spin, "Spin");
	wobble_ = knob(mbl::Param::Wobble, "Wobble");
	levels_ = std::make_unique<ValueBox>(control(mbl::Param::Levels), "Levels");
	slope_ = knob(mbl::Param::Slope, "Slope");
	rumble_ = knob(mbl::Param::Rumble, "Rumble");
	width_ = knob(mbl::Param::Width, "Width");
	clack_ = knob(mbl::Param::Clack, "Clack");
	clackMaterial_ = marbleMaterialCell(
	    control(mbl::Param::ClackMaterial), [this](mbl::Param p) -> DeviceControl& { return control(p); },
	    [this](size_t param) {
		    const device::ParamDesc& d = mbl::kParamDescs[param];
		    return d.gateControl < 0 || device::relevantFor(d, host_.fieldAt(device_, static_cast<size_t>(d.gateControl)));
	    },
	    kKnobDiameter);
	clackVar_ = knob(mbl::Param::ClackVar, "C. Var");
	const auto relevant = [this](size_t param) { return isLive(static_cast<mbl::Param>(param)); };
	const auto controlOf = [this](mbl::Param p) -> DeviceControl& { return control(p); };
	obstacle_ = marbleKindCell(control(mbl::Param::ObstacleKind), "Obstacle", mbl::kObstacleKindNames,
	                           mbl::kObstacleKindFaceNames, mbl::Param::ObstacleGaps, mbl::kObstacleKinds, controlOf, relevant,
	                           kKnobDiameter);
	obstacleAmount_ = knob(mbl::Param::ObstacleAmount, "Amount");
	space_ = marbleKindCell(control(mbl::Param::SpaceKind), "Space", mbl::kSpaceKindNames, mbl::kSpaceKindFaceNames,
	                        mbl::Param::SpaceDepth, mbl::kSpaceKinds, controlOf, relevant, kKnobDiameter);
	spaceAmount_ = knob(mbl::Param::SpaceAmount, "Amount");
	seed_ = std::make_unique<ValueBox>(control(mbl::Param::Seed), "Seed");
	mix_ = knob(mbl::Param::Mix, "Mix");
	hp_ = std::make_unique<WetHighpassControl>(control(mbl::Param::HpWet), nullptr, control(mbl::Param::SubThru), notifier_,
	                                           kKnobDiameter);
	for (visage::Frame* f : std::initializer_list<visage::Frame*> {
	         view_.get(), trig_.get(), feeds_[0].get(), feeds_[1].get(), feeds_[2].get(), rate_.get(), poisson_.get(), size_.get(), sync_.get(), height_.get(),
	         heightBeats_.get(), bounce_.get(), bounceVar_.get(), spin_.get(), wobble_.get(), levels_.get(), slope_.get(),
	         rumble_.get(), width_.get(), clack_.get(), clackMaterial_.get(), clackVar_.get(), obstacle_.get(),
	         obstacleAmount_.get(), space_.get(), spaceAmount_.get(), seed_.get(), mix_.get() }) {
		addChild(f);
	}
	hp_->addTo(*this);
}

DeviceControl& MarbleExpanded::control(mbl::Param p) const {
	const size_t i = static_cast<size_t>(p);
	if (controls_[i] == nullptr) {
		controls_[i] = std::make_unique<DeviceControl>(host_, device_, mbl::kDescriptor, i, nullptr, nullptr);
	}
	return *controls_[i];
}

bool MarbleExpanded::isLive(mbl::Param p) const {
	const device::ParamDesc& d = mbl::kParamDescs[static_cast<size_t>(p)];
	if (d.gateControl < 0) {
		return true;
	}
	return device::relevantFor(d, host_.fieldAt(device_, static_cast<size_t>(d.gateControl)));
}

int MarbleExpanded::stateKey() const {
	return (isLive(mbl::Param::Rate) ? 1 : 0) | (isLive(mbl::Param::HeightBeats) ? 2 : 0);  // Poisson's gate is Rate's
}

void MarbleExpanded::modulationBound(ModState* mod, EditHistory* history) {
	for (Knob* k : { size_.get(), bounce_.get(), bounceVar_.get(), spin_.get(), wobble_.get(), slope_.get(), rumble_.get(),
	                 width_.get(), clack_.get(), clackVar_.get(), obstacleAmount_.get(), spaceAmount_.get(), mix_.get() }) {
		k->setModulation(mod, history);
	}
	hp_->setModulation(mod, history);
	for (size_t i = 0; i < static_cast<size_t>(mbl::Param::kCount); ++i) {
		control(static_cast<mbl::Param>(i)).setModulation(mod, history);
	}
	view_->refreshWatch(); // after the adapters: the picture finds the state through them
}

visage::Point MarbleExpanded::minimumSize() const {
	const float h = kPad + kPictureHeight + kRowGap + 3.0f * (kLabelHeight + kCellHeight + kRowGap) + kCellHeight + kPad;
	return { kPad * 2.0f + kContentWidth, h };
}

visage::Point MarbleExpanded::maximumSize() const {
	const visage::Point natural = minimumSize();
	return { natural.x + 240.0f, natural.y + 160.0f };
}

std::string MarbleExpanded::title() const {
	return mbl::kTraits.name;
}

void MarbleExpanded::resized() { layOut(); }

void MarbleExpanded::layOut() {
	laidOutKey_ = stateKey();
	const float left = kPad;
	const float width = std::max(kContentWidth, visage::Frame::width() - 2.0f * kPad);
	float y = kPad;

	// THE HERO, as wide as the window and as tall as the rows below leave it.
	const float below = kRowGap + 3.0f * (kLabelHeight + kCellHeight + kRowGap) + kCellHeight + kPad;
	const float pictureHeight = std::max(kPictureHeight, height() - y - below);
	view_->setBounds(left, y, width, pictureHeight);
	y += pictureHeight + kRowGap;

	// DROP: the Trig's pad, what drops a marble (and the clock's rate while it does), how long a slice each carries, and
	// the fall — a time, or with Sync a division in its cell.
	dropY_ = y;
	y += kLabelHeight;
	const float boxY = y + (kCellHeight - ValueBox::kHeight) * 0.5f;
	const float chipY = y + (kCellHeight - SwitchChip::kHeight) * 0.5f;
	trig_->setBounds(left + 0.5f * (kCell - TrigPad::kDiameter), y + 0.5f * (kCellHeight - TrigPad::kDiameter),
	                 TrigPad::kDiameter, TrigPad::kDiameter);
	for (size_t i = 0; i < feeds_.size(); ++i) {
		feeds_[i]->setBounds(left + static_cast<float>(i + 1) * kCell + 4.0f, chipY, kCell - 8.0f, SwitchChip::kHeight);
	}
	rate_->setBounds(left + 4.0f * kCell, boxY, kCell - 6.0f, ValueBox::kHeight);
	rate_->setVisible(isLive(mbl::Param::Rate));
	poisson_->setBounds(left + 5.0f * kCell + 4.0f, chipY, kCell - 8.0f, SwitchChip::kHeight);
	poisson_->setVisible(isLive(mbl::Param::Poisson));
	size_->setBounds(left + 6.0f * kCell, y, kCell, kCellHeight);
	sync_->setBounds(left + 7.0f * kCell + 4.0f, chipY, kCell - 8.0f, SwitchChip::kHeight);
	const bool synced = isLive(mbl::Param::HeightBeats);
	height_->setBounds(left + 8.0f * kCell, boxY, kCell - 6.0f, ValueBox::kHeight);
	heightBeats_->setBounds(left + 8.0f * kCell, boxY, kCell - 6.0f, ValueBox::kHeight);
	height_->setVisible(!synced);
	heightBeats_->setVisible(synced);
	y += kCellHeight + kRowGap;

	// BOUNCE: how springy, how each train bends, how even it is. TRACK: how many ramps, how steep, the roll's chatter,
	// the spread, the pile-ups.
	bounceY_ = y;
	y += kLabelHeight;
	const float rowBoxY = y + (kCellHeight - ValueBox::kHeight) * 0.5f;
	bounce_->setBounds(left, y, kCell, kCellHeight);
	bounceVar_->setBounds(left + kCell, y, kCell, kCellHeight);
	spin_->setBounds(left + 2.0f * kCell, y, kCell, kCellHeight);
	wobble_->setBounds(left + 3.0f * kCell, y, kCell, kCellHeight);
	trackX_ = left + 4.0f * kCell + kGroupGap;
	levels_->setBounds(trackX_, rowBoxY, kCell - 6.0f, ValueBox::kHeight);
	slope_->setBounds(trackX_ + kCell, y, kCell, kCellHeight);
	rumble_->setBounds(trackX_ + 2.0f * kCell, y, kCell, kCellHeight);
	width_->setBounds(trackX_ + 3.0f * kCell, y, kCell, kCellHeight);
	y += kCellHeight + kRowGap;

	// CLACK: how loud the meetings are, what the marbles are made of (the material, its parameter, the lap's colour), and
	// how alike their ticks are.
	clackY_ = y;
	y += kLabelHeight;
	clack_->setBounds(left, y, kCell, kCellHeight);
	clackMaterial_->setBounds(left + kCell, y, kCell, kCellHeight);
	clackVar_->setBounds(left + 2.0f * kCell, y, kCell, kCellHeight);
	// OBSTACLES AND SPACE, under TRACK: what is on the track and where the run is, each a kind with its value and Amount.
	obstacle_->setBounds(trackX_, y, kCell, kCellHeight);
	obstacleAmount_->setBounds(trackX_ + kCell, y, kCell, kCellHeight);
	spaceX_ = trackX_ + 2.0f * kCell;
	space_->setBounds(spaceX_, y, kCell, kCellHeight);
	spaceAmount_->setBounds(spaceX_ + kCell, y, kCell, kCellHeight);
	y += kCellHeight + kRowGap;

	// THE MASTER STRIP: Seed on the left; Mix — the one reached for most — last; HP Wet and Sub Thru beside it.
	stripY_ = y - 0.5f * kRowGap;
	seed_->setBounds(left, y + (kCellHeight - ValueBox::kHeight) * 0.5f, kCell - 6.0f, ValueBox::kHeight);
	mix_->setBounds(left + width - kCell, y, kCell, kCellHeight);
	const float hpX = left + width - 3.0f * kCell - kChipWidth - kRowGap;
	hp_->hertz()->setBounds(hpX, y, kCell, kCellHeight);
	hp_->subThru()->setBounds(hpX + kCell + kRowGap, y + (kCellHeight - SwitchChip::kHeight) * 0.5f, kChipWidth,
	                          SwitchChip::kHeight);
	hp_->showFaces(true, false);
	refreshHp();
}

void MarbleExpanded::refreshHp() {
	hp_->refresh(host_.fieldAt(device_, static_cast<size_t>(mbl::Param::HpWet)) > static_cast<float>(fx::kWetHighpassLog2Min),
	             host_.fieldAt(device_, static_cast<size_t>(mbl::Param::Mix)) > 0.0f);
}

bool MarbleExpanded::updateContent() {
	bool relaid = false;
	if (stateKey() != laidOutKey_) {
		layOut();
		redraw();
		relaid = true;
	}
	if (!isVisible()) {
		return false;
	}
	refreshHp(); // Sub Thru greyed while there is no filter or no dry
	const bool kinds = clackMaterial_->refresh();
	const bool obstacles = obstacle_->refresh();
	const bool spaces = space_->refresh(); // every kind cell refreshed, every time
	bool changed = kinds || obstacles || spaces || relaid; // the chosen kinds' value boxes shown
	if (trig_->poll()) {
		changed = true;
	}
	if (view_->refresh()) {
		view_->redraw();
		changed = true;
	}
	if (changed) {
		redraw();
	}
	return changed;
}

void MarbleExpanded::draw(visage::Canvas& canvas) {
	canvas.setColor(kMuted);
	const visage::Font label = font(kKnobLabelSize);
	canvas.text("DROP", label, visage::Font::kLeft, kPad, dropY_, 8.0f * kCell, kLabelHeight);
	canvas.text("BOUNCE", label, visage::Font::kLeft, kPad, bounceY_, 3.0f * kCell, kLabelHeight);
	canvas.text("TRACK", label, visage::Font::kLeft, trackX_, bounceY_, 4.0f * kCell, kLabelHeight);
	canvas.text("CLACK", label, visage::Font::kLeft, kPad, clackY_, 3.0f * kCell, kLabelHeight);
	canvas.text("OBSTACLES", label, visage::Font::kLeft, trackX_, clackY_, 2.0f * kCell, kLabelHeight);
	canvas.text("SPACE", label, visage::Font::kLeft, spaceX_, clackY_, 2.0f * kCell, kLabelHeight);
	canvas.setColor(withAlpha(kLine, plot::kCoarseAlpha));
	canvas.segment(kPad, stripY_, width() - kPad, stripY_, plot::kLineWidth, true);
}

visage::Frame* MarbleExpanded::widgetForTest(mbl::Param p) const {
	switch (p) {
	case mbl::Param::FeedHits: return feeds_[0].get();
	case mbl::Param::FeedClock: return feeds_[1].get();
	case mbl::Param::FeedNotes: return feeds_[2].get();
	case mbl::Param::Trig: return trig_.get();
	case mbl::Param::Rate: return rate_.get();
	case mbl::Param::Poisson: return poisson_.get();
	case mbl::Param::Size: return size_.get();
	case mbl::Param::Sync: return sync_.get();
	case mbl::Param::Height: return height_.get();
	case mbl::Param::HeightBeats: return heightBeats_.get();
	case mbl::Param::Bounce: return bounce_.get();
	case mbl::Param::BounceVar: return bounceVar_.get();
	case mbl::Param::Spin: return spin_.get();
	case mbl::Param::Wobble: return wobble_.get();
	case mbl::Param::Levels: return levels_.get();
	case mbl::Param::Slope: return slope_.get();
	case mbl::Param::Rumble: return rumble_.get();
	case mbl::Param::Width: return width_.get();
	case mbl::Param::Clack: return clack_.get();
	case mbl::Param::ClackMaterial:
	case mbl::Param::ClackGlass:
	case mbl::Param::ClackSteel:
	case mbl::Param::ClackWood:
	case mbl::Param::ClackBell:
	case mbl::Param::ClackClick:
	case mbl::Param::ClackChime:
	case mbl::Param::ClackStone:
	case mbl::Param::ClackTin:
	case mbl::Param::ClackTwist: return clackMaterial_.get();
	case mbl::Param::ObstacleKind:
	case mbl::Param::ObstacleGaps:
	case mbl::Param::ObstacleBumpers:
	case mbl::Param::ObstacleRampVar:
	case mbl::Param::ObstacleGravity:
	case mbl::Param::ObstacleTwist: return obstacle_.get();
	case mbl::Param::ObstacleAmount: return obstacleAmount_.get();
	case mbl::Param::SpaceKind:
	case mbl::Param::SpaceDepth:
	case mbl::Param::SpaceSpread:
	case mbl::Param::SpaceBinaural:
	case mbl::Param::SpaceEcho:
	case mbl::Param::SpaceTwist: return space_.get();
	case mbl::Param::SpaceAmount: return spaceAmount_.get();
	case mbl::Param::ClackVar: return clackVar_.get();
	case mbl::Param::HpWet: return hp_->hertz();
	case mbl::Param::SubThru: return hp_->subThru();
	case mbl::Param::Mix: return mix_.get();
	case mbl::Param::Seed: return seed_.get();
	default: return nullptr;
	}
}

} // namespace feathers::ui
