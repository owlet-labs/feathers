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

#include "plugin/ui/marble_card.h"

#include "plugin/ui/generic_card.h"
#include "plugin/ui/theme.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace feathers::ui {

namespace mbl = fx::marble;

bool marbleTrigFires(const backplane::DeviceHost& host, DeviceInstanceId id, uint32_t& fires) {
	if (host.readingCountAt(id) < static_cast<size_t>(mbl::Reading::kCount)) {
		return false;
	}
	const float v = host.readingAt(id, static_cast<size_t>(mbl::Reading::TrigSeq));
	fires = std::isfinite(v) && v >= 0.0f ? static_cast<uint32_t>(std::lround(v)) : 0u;
	return true;
}

std::unique_ptr<ModeValueCell> marbleKindCell(device::Modulatable& kind, const char* caption,
                                              std::span<const char* const> names, std::span<const char* const> faces,
                                              mbl::Param firstValue, size_t count,
                                              const std::function<DeviceControl&(mbl::Param)>& controlOf,
                                              std::function<bool(size_t)> relevant, float faceDiameter) {
	std::vector<ZoneSelect::ZoneName> zones;
	for (size_t i = 0; i < names.size(); ++i) {
		zones.push_back({ names[i], {}, faces[i] });
	}
	auto cell = std::make_unique<ModeValueCell>(kind, caption, std::move(zones), std::move(relevant));
	// TWIST's BOX FIRST: under Twist every kind's value is live (it mixes them all), and the cell shows the first live
	// follower, so it is Twist's own value that is shown then; under any other kind Twist's is not live and that kind's is.
	for (size_t n = 0; n < count; ++n) {
		const size_t k = (n + count - 1) % count;
		const auto p = static_cast<mbl::Param>(static_cast<int>(firstValue) + static_cast<int>(k));
		auto box = std::make_unique<ValueBox>(controlOf(p), "");
		box->setCompact(true);
		box->setAccelerated(true);
		box->setNearestDigitPress(true);
		cell->addFollower(static_cast<size_t>(p), std::move(box));
	}
	cell->setFaceDiameter(faceDiameter);
	(void)cell->refresh();
	return cell;
}

std::unique_ptr<ModeValueCell> marbleMaterialCell(device::Modulatable& material,
                                                  const std::function<DeviceControl&(mbl::Param)>& controlOf,
                                                  std::function<bool(size_t)> relevant, float faceDiameter) {
	return marbleKindCell(material, "Material", mbl::kClackKindNames, mbl::kClackKindNames, mbl::Param::ClackGlass,
	                      mbl::kClackKindCount, controlOf, std::move(relevant), faceDiameter);
}

std::string marblePercent(double value) {
	char text[16];
	std::snprintf(text, sizeof(text), "%.0f", 100.0 * value);
	return text;
}

MarbleCard::MarbleCard(backplane::DeviceHost& host, WidgetRegistry& /*registry*/, DeviceInstanceId id, Notifier* notifier)
    : host_(host), device_(id), notifier_(notifier) {
	controls_.resize(static_cast<size_t>(mbl::Param::kCount));
	trig_ = std::make_unique<TrigPad>(control(mbl::Param::Trig),
	                                  [&host, id](uint32_t& fires) { return marbleTrigFires(host, id, fires); });
	feeds_ = { std::make_unique<SwitchChip>(control(mbl::Param::FeedHits), "Hits"),
		       std::make_unique<SwitchChip>(control(mbl::Param::FeedClock), "Clock"),
		       std::make_unique<SwitchChip>(control(mbl::Param::FeedNotes), "Notes") };
	levels_ = std::make_unique<ValueBox>(control(mbl::Param::Levels), "Levels");
	view_ = std::make_unique<MarbleView>(host_, device_, control(mbl::Param::Height), control(mbl::Param::Slope));
	bounce_ = std::make_unique<VerticalFader>(control(mbl::Param::Bounce), "Bounce");
	bounce_->setReadoutFormatter(&marblePercent);
	const auto knob = [&](mbl::Param p, const char* caption) {
		auto k = std::make_unique<Knob>(control(p), caption, notifier_);
		k->setFaceDiameter(kKnobDiameter);
		return k;
	};
	spin_ = knob(mbl::Param::Spin, "Spin");
	wobble_ = knob(mbl::Param::Wobble, "Wobble");
	bounceVar_ = knob(mbl::Param::BounceVar, "B. Var");
	rumble_ = knob(mbl::Param::Rumble, "Rumble");
	clack_ = knob(mbl::Param::Clack, "Clack");
	clackMaterial_ = marbleMaterialCell(
	    control(mbl::Param::ClackMaterial), [this](mbl::Param p) -> DeviceControl& { return control(p); },
	    [this](size_t param) {
		    const device::ParamDesc& d = mbl::kParamDescs[param];
		    return d.gateControl < 0 || device::relevantFor(d, host_.fieldAt(device_, static_cast<size_t>(d.gateControl)));
	    },
	    kKnobDiameter);
	clackVar_ = knob(mbl::Param::ClackVar, "C. Var");
	mix_ = knob(mbl::Param::Mix, "Mix");
	for (visage::Frame* f : std::initializer_list<visage::Frame*> {
	         trig_.get(), feeds_[0].get(), feeds_[1].get(), feeds_[2].get(), levels_.get(), view_.get(), bounce_.get(),
	         spin_.get(), wobble_.get(), bounceVar_.get(),
	         rumble_.get(), clack_.get(), clackMaterial_.get(), clackVar_.get(), mix_.get() }) {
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
				notifier_->say(*nowOn ? "Marble Run on" : "Marble Run off");
			}
		}
	};
}

DeviceControl& MarbleCard::control(mbl::Param p) const {
	const size_t i = static_cast<size_t>(p);
	if (controls_[i] == nullptr) {
		controls_[i] = std::make_unique<DeviceControl>(host_, device_, mbl::kDescriptor, i, mod_, history_);
	}
	return *controls_[i];
}

device::Modulatable* MarbleCard::enableModulatable() {
	return &control(mbl::Param::Enabled);
}

bool MarbleCard::headEnabled() const {
	return control(mbl::Param::Enabled).value() >= 0.5;
}

void MarbleCard::setModulation(ModState* mod, EditHistory* history) {
	mod_ = mod;
	history_ = history;
	for (Knob* k : { spin_.get(), wobble_.get(), bounceVar_.get(), rumble_.get(), clack_.get(), clackVar_.get(), mix_.get() }) {
		k->setModulation(mod, history);
	}
	for (size_t i = 0; i < static_cast<size_t>(mbl::Param::kCount); ++i) {
		control(static_cast<mbl::Param>(i)).setModulation(mod, history);
	}
	view_->refreshWatch(); // after the adapters: the picture finds the state through them
}

float MarbleCard::laneHeightAt(float) const {
	return folded() ? foldedHeight() : openHeight();
}

float MarbleCard::laneExtent(float cross) const {
	if (folded()) {
		return kCardHeadHeight;
	}
	return FxCard::laneExtent(cross);
}

void MarbleCard::resized() { layOut(); }
void MarbleCard::foldedChanged() { layOut(); }

void MarbleCard::layOut() {
	const bool open = !folded();
	const float left = bodyLeft() + kPad;
	const float width = std::max(0.0f, bodyWidth() - 2.0f * kPad);

	// ROW 1 — the Trig's pad at the run's top-left corner, where the marbles drop; the three feeds; Levels at the row's end.
	// `setBounds` unconditionally (CLAUDE.md's DPI rule).
	float y = kSlotHeadHeight + 4.0f;
	trig_->setBounds(left + 0.5f * (kPadCell - TrigPad::kDiameter), y + 0.5f * (ValueBox::kHeight - TrigPad::kDiameter),
	                 TrigPad::kDiameter, TrigPad::kDiameter);
	const float feedWidth = std::max(0.0f, width - kPadCell - kLevelsWidth - kRowGap);
	const float chipGap = 4.0f;
	const float chipWidth = std::max(0.0f, (feedWidth - 2.0f * chipGap) / 3.0f);
	for (size_t i = 0; i < feeds_.size(); ++i) {
		feeds_[i]->setBounds(left + kPadCell + static_cast<float>(i) * (chipWidth + chipGap),
		                     y + 0.5f * (ValueBox::kHeight - SwitchChip::kHeight), chipWidth, SwitchChip::kHeight);
	}
	levels_->setBounds(left + width - kLevelsWidth, y, kLevelsWidth, ValueBox::kHeight);
	y += ValueBox::kHeight + kRowGap;

	// THE KNOBS, two rows at the bottom; the picture and Bounce's fader take everything between.
	const float bottom = ownFrame().body.bottom() - kPad;
	const float row2 = bottom - kCellHeight;
	const float row1 = row2 - kRowGap - kCellHeight;
	const float pictureHeight = std::max(0.0f, row1 - kRowGap - y);
	view_->setBounds(left, y, std::max(0.0f, width - kFaderWidth - kRowGap), pictureHeight);
	bounce_->setBounds(left + width - kFaderWidth, y, kFaderWidth, pictureHeight);
	const float cell = width / static_cast<float>(kCells);
	visage::Frame* rows[2][kCells] = { { spin_.get(), wobble_.get(), bounceVar_.get(), rumble_.get() },
		                               { clack_.get(), clackMaterial_.get(), clackVar_.get(), mix_.get() } };
	for (size_t r = 0; r < 2; ++r) {
		for (size_t i = 0; i < kCells; ++i) {
			rows[r][i]->setBounds(left + cell * static_cast<float>(i), r == 0 ? row1 : row2, cell, kCellHeight);
			rows[r][i]->setVisible(open);
		}
	}
	for (visage::Frame* f : std::initializer_list<visage::Frame*> { trig_.get(), feeds_[0].get(), feeds_[1].get(), feeds_[2].get(), levels_.get(), view_.get(),
	                                                                bounce_.get() }) {
		f->setVisible(open);
	}
}

bool MarbleCard::updateContent() {
	bool changed = clackMaterial_->refresh(); // the chosen material's value box shown, the others hidden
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

void MarbleCard::drawHeadExtras(visage::Canvas& canvas) {
	drawSlotMenu(canvas, kMuted);
}

void MarbleCard::drawContent(visage::Canvas&) {}

visage::Frame* MarbleCard::widgetForTest(mbl::Param p) const {
	switch (p) {
	case mbl::Param::FeedHits: return feeds_[0].get();
	case mbl::Param::FeedClock: return feeds_[1].get();
	case mbl::Param::FeedNotes: return feeds_[2].get();
	case mbl::Param::Trig: return trig_.get();
	case mbl::Param::Levels: return levels_.get();
	case mbl::Param::Height:
	case mbl::Param::Slope: return view_.get();
	case mbl::Param::Bounce: return bounce_.get();
	case mbl::Param::Spin: return spin_.get();
	case mbl::Param::Wobble: return wobble_.get();
	case mbl::Param::BounceVar: return bounceVar_.get();
	case mbl::Param::Rumble: return rumble_.get();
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
	case mbl::Param::ClackVar: return clackVar_.get();
	case mbl::Param::Mix: return mix_.get();
	default: return nullptr;
	}
}

} // namespace feathers::ui
