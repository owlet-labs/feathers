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

#include "plugin/ui/plot_grid.h"
#include "plugin/ui/theme.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace feathers::ui {

namespace mur = fx::murmuration;

//--------------------------------------------------------------------------------------------------//
// THE FLOCK VIEW.                                                                                    //
//--------------------------------------------------------------------------------------------------//

visage::Bounds FlockView::plotBounds() const {
	const float inset = 2.0f;
	return { inset, inset, std::max(0.0f, width() - 2.0f * inset), std::max(0.0f, height() - 2.0f * inset) };
}

FlockView::Dot FlockView::dotOf(float across, float height, float depth) noexcept {
	// ACROSS IS PAN, UP IS PITCH, and depth is DISTANCE from the centre — the same |z| the engine delays by — so a bird
	// that is far back in time is far away in the picture.
	return { 0.5f * (std::clamp(across, -1.0f, 1.0f) + 1.0f), 0.5f * (std::clamp(height, -1.0f, 1.0f) + 1.0f),
		     std::fabs(std::clamp(depth, -1.0f, 1.0f)) };
}

bool FlockView::refresh() {
	const size_t count = host_.readingCountAt(device_);
	if (count < static_cast<size_t>(mur::Reading::kCount)) {
		// NOTHING PUBLISHED (the device is not running): no flock to draw, rather than a frozen one.
		const bool had = model_.birds != 0 || model_.flash != 0.0f;
		model_ = {};
		lastHitSeq_ = -1;
		return had;
	}
	const Model before = model_;
	const int birds = std::clamp(static_cast<int>(std::lround(host_.readingAt(device_, static_cast<size_t>(mur::Reading::Birds)))),
	                             0, mur::kMaxBirds);
	const int hitSeq = static_cast<int>(std::lround(host_.readingAt(device_, static_cast<size_t>(mur::Reading::HitSeq))));
	if (birds != model_.birds) {
		model_.filled = 0; // a new flock: no trails from birds that were never these
	}
	model_.birds = birds;
	for (int k = 0; k < birds; ++k) {
		auto& trail = model_.trails[static_cast<size_t>(k)];
		for (size_t age = kTrail - 1; age > 0; --age) {
			trail[age] = trail[age - 1];
		}
		trail[0] = dotOf(host_.readingAt(device_, mur::birdReading(static_cast<size_t>(k), 0)),
		                 host_.readingAt(device_, mur::birdReading(static_cast<size_t>(k), 1)),
		                 host_.readingAt(device_, mur::birdReading(static_cast<size_t>(k), 2)));
	}
	model_.filled = std::min(kTrail, model_.filled + 1);
	// A NEW HIT FLASHES; the flash fades by kFlashDecay a refresh and is put out once it cannot be seen.
	model_.flash *= kFlashDecay;
	if (model_.flash < 0.02f) {
		model_.flash = 0.0f;
	}
	if (lastHitSeq_ >= 0 && hitSeq != lastHitSeq_) {
		model_.flash = 1.0f;
	}
	lastHitSeq_ = hitSeq;

	bool moved = before.birds != model_.birds || before.flash != model_.flash;
	for (int k = 0; k < birds && !moved; ++k) {
		const Dot& a = before.trails[static_cast<size_t>(k)][0];
		const Dot& b = model_.trails[static_cast<size_t>(k)][0];
		moved = a.x != b.x || a.y != b.y || a.depth != b.depth;
	}
	return moved;
}

void FlockView::draw(visage::Canvas& canvas) {
	const visage::Bounds plot = plotBounds();
	if (plot.width() <= 0.0f || plot.height() <= 0.0f) {
		return;
	}
	canvas.setColor(kSurfaceRaised);
	canvas.roundedRectangle(plot.x(), plot.y(), plot.width(), plot.height(), 2.0f);
	// THE FLASH: the whole sky lights for a moment when the predator strikes.
	if (model_.flash > 0.0f) {
		canvas.setColor(withAlpha(kAccent, 0.18f * model_.flash));
		canvas.roundedRectangle(plot.x(), plot.y(), plot.width(), plot.height(), 2.0f);
	}
	// HOME: faint cross-hairs at the centre, where a gathered flock plays the input as it is.
	canvas.setColor(withAlpha(kLine, plot::kFineAlpha));
	const float cx = plot.x() + 0.5f * plot.width();
	const float cy = plot.y() + 0.5f * plot.height();
	canvas.segment(plot.x() + 1.0f, cy, plot.right() - 1.0f, cy, plot::kLineWidth, true);
	canvas.segment(cx, plot.y() + 1.0f, cx, plot.bottom() - 1.0f, plot::kLineWidth, true);

	const auto px = [&](const Dot& d) { return plot.x() + d.x * plot.width(); };
	const auto py = [&](const Dot& d) { return plot.bottom() - d.y * plot.height(); };
	for (int k = 0; k < model_.birds; ++k) {
		const auto& trail = model_.trails[static_cast<size_t>(k)];
		// THE TRAIL: where the bird has just been, fading with age.
		for (size_t age = 1; age < model_.filled; ++age) {
			const float fade = 0.35f * (1.0f - static_cast<float>(age) / static_cast<float>(kTrail));
			canvas.setColor(withAlpha(tokens::kValue, fade * (1.0f - 0.6f * trail[age].depth)));
			canvas.segment(px(trail[age - 1]), py(trail[age - 1]), px(trail[age]), py(trail[age]), 1.0f, true);
		}
		// THE BIRD: nearer in depth is larger and brighter.
		const Dot& d = trail[0];
		const float diameter = 6.0f - 3.5f * d.depth;
		canvas.setColor(withAlpha(tokens::kValue, 1.0f - 0.6f * d.depth));
		canvas.circle(px(d) - 0.5f * diameter, py(d) - 0.5f * diameter, diameter);
	}
}

//--------------------------------------------------------------------------------------------------//
// THE CARD.                                                                                           //
//--------------------------------------------------------------------------------------------------//

namespace {

/// THE KNOBS IN FLOW ORDER: the flock and its grains, how it behaves, then where it plays.
constexpr std::array<mur::Param, 12> kKnobs { mur::Param::Flock,    mur::Param::GrainSize, mur::Param::Envelope,
	                                          mur::Param::Cohesion, mur::Param::Fear,      mur::Param::Regroup,
	                                          mur::Param::Altitude, mur::Param::Wingspan,  mur::Param::Depth,
	                                          mur::Param::Linger,   mur::Param::Mix,       mur::Param::Seed };
constexpr std::array<const char*, 12> kCaptions { "Flock",    "Grain",    "Envelope", "Cohesion", "Fear", "Regroup",
	                                              "Altitude", "Wingspan", "Depth",    "Linger",   "Mix",  "Seed" };
/// THE NAME A SHORTENED CAPTION STANDS FOR (empty: the caption is the name).
constexpr std::array<const char*, 12> kFullNames { "", "Grain Size", "", "", "", "", "", "", "", "", "", "" };

} // namespace

MurmurationCard::MurmurationCard(backplane::DeviceHost& host, WidgetRegistry& registry, DeviceInstanceId id, Notifier* notifier)
    : host_(host), device_(id), notifier_(notifier) {
	controls_.resize(static_cast<size_t>(mur::Param::kCount));
	mode_ = std::make_unique<SegmentedControl>(control(mur::Param::Mode), registry, mur::kModeNames, notifier_);
	addChild(mode_.get());
	roost_ = std::make_unique<SwitchChip>(control(mur::Param::Roost), "Roost");
	addChild(roost_.get());
	view_ = std::make_unique<FlockView>(host_, device_);
	addChild(view_.get());
	for (size_t i = 0; i < kKnobs.size(); ++i) {
		auto knob = std::make_unique<Knob>(control(kKnobs[i]), kCaptions[i], notifier_);
		knob->setFaceDiameter(kKnobDiameter);
		if (kFullNames[i][0] != '\0') {
			knob->setFullName(kFullNames[i]);
		}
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
	for (auto& knob : knobs_) {
		knob->setModulation(mod, history);
	}
	for (size_t i = 0; i < static_cast<size_t>(mur::Param::kCount); ++i) {
		control(static_cast<mur::Param>(i)).setModulation(mod, history);
	}
}

float MurmurationCard::openHeight() {
	return kSlotHeadHeight + 4.0f + kSwitchHeight + kRowGap + kPictureHeight + kRowGap + 2.0f * kCellHeight + kRowGap + kPad;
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
	const float left = bodyLeft() + kPad;
	const float width = std::max(0.0f, bodyWidth() - 2.0f * kPad);
	const float cell = width / static_cast<float>(kKnobsPerRow);

	// ROW 1 — the mode on the left, Roost at the row's end. `setBounds` unconditionally (CLAUDE.md's DPI rule).
	float y = kSlotHeadHeight + 4.0f;
	mode_->setBounds(left, y, std::max(0.0f, std::min(width - kChipWidth - kRowGap, kModeWidth)), kSwitchHeight);
	roost_->setBounds(left + width - kChipWidth, y + (kSwitchHeight - SwitchChip::kHeight) * 0.5f, kChipWidth,
	                  SwitchChip::kHeight);
	y += kSwitchHeight + kRowGap;

	// THE PICTURE — the one row that gives way when the card is shorter than its open height (`SmoothCard`'s rule).
	const float below = kRowGap + 2.0f * kCellHeight + kRowGap + kPad;
	const float room = ownFrame().body.bottom() - y - below;
	const float pictureHeight = std::clamp(room, 0.0f, kPictureHeight);
	view_->setBounds(left, y, width, pictureHeight);
	y += pictureHeight + kRowGap;

	// THE KNOBS, CLOSED UP: a hidden one takes no cell.
	size_t at = 0;
	for (size_t i = 0; i < kKnobs.size(); ++i) {
		const bool live = isLive(kKnobs[i]);
		const float row = static_cast<float>(at / kKnobsPerRow);
		const float col = static_cast<float>(at % kKnobsPerRow);
		knobs_[i]->setBounds(left + cell * col, y + row * (kCellHeight + kRowGap), cell, kCellHeight);
		knobs_[i]->setVisible(open && live);
		if (live) {
			++at;
		}
	}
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
	for (size_t i = 0; i < kKnobs.size(); ++i) {
		if (kKnobs[i] == p) {
			return knobs_[i].get();
		}
	}
	switch (p) {
	case mur::Param::Mode: return mode_.get();
	case mur::Param::Roost: return roost_.get();
	default: return nullptr;
	}
}

} // namespace feathers::ui
