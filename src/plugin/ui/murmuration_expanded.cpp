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

#include "plugin/ui/murmuration_expanded.h"

#include "plugin/ui/generic_card.h"
#include "plugin/ui/plot_grid.h"
#include "plugin/ui/theme.h"

#include <algorithm>
#include <span>
#include <cmath>

namespace feathers::ui {

namespace mur = fx::murmuration;

MurmurationExpanded::MurmurationExpanded(backplane::DeviceHost& host, WidgetRegistry& registry, DeviceInstanceId id,
                                         Notifier* notifier)
    : host_(host), device_(id), notifier_(notifier) {
	controls_.resize(static_cast<size_t>(mur::Param::kCount));
	mode_ = std::make_unique<SegmentedControl>(control(mur::Param::Mode), registry, mur::kModeNames, notifier_);
	view_ = std::make_unique<FlockView>(host_, device_, control(mur::Param::Wingspan), control(mur::Param::Altitude),
	                                    control(mur::Param::Reaction));
	const auto knob = [&](mur::Param p, const char* caption) {
		auto k = std::make_unique<Knob>(control(p), caption, notifier_);
		k->setFaceDiameter(kKnobDiameter);
		return k;
	};
	flock_ = std::make_unique<ValueBox>(control(mur::Param::Flock), "Flock");
	cohesion_ = knob(mur::Param::Cohesion, "Cohesion");
	regroup_ = std::make_unique<ValueBox>(control(mur::Param::Regroup), "Regroup");
	seed_ = std::make_unique<ValueBox>(control(mur::Param::Seed), "Seed");
	depth_ = knob(mur::Param::Depth, "Depth");
	distance_ = knob(mur::Param::Distance, "Distance");
	grain_ = std::make_unique<ValueBox>(control(mur::Param::GrainSize), "Grain Size");
	envelope_ = knob(mur::Param::Envelope, "Envelope");
	steps_ = std::make_unique<ValueBox>(control(mur::Param::Steps), "Steps");
	reverse_ = knob(mur::Param::Reverse, "Reverse");
	harmonics_ = knob(mur::Param::Harmonics, "Harmonics");
	swoop_ = knob(mur::Param::Swoop, "Swoop");
	ratchet_ = knob(mur::Param::Ratchet, "Ratchet");
	regen_ = knob(mur::Param::Regen, "Regen");
	tone_ = knob(mur::Param::Tone, "Tone");
	startle_ = std::make_unique<SwitchChip>(control(mur::Param::Startle), "Startle");
	motionRate_ = knob(mur::Param::MotionRate, "Rate");
	motionDepth_ = knob(mur::Param::MotionDepth, "Depth");
	twin_ = knob(mur::Param::Twin, "Twin");
	twinPitch_ = knob(mur::Param::TwinPitch, "Pitch");
	twinSpread_ = knob(mur::Param::TwinSpread, "Spread");
	twinVar_ = knob(mur::Param::TwinVar, "Var");
	twinSemis_ = knob(mur::Param::TwinSemis, "Semis");
	twinKey_ = std::make_unique<SwitchChip>(control(mur::Param::TwinKey), "Key");
	grainVar_ = knob(mur::Param::GrainVar, "Size Var");
	roost_ = std::make_unique<SwitchChip>(control(mur::Param::Roost), "Roost");
	trig_ = std::make_unique<TrigPad>(control(mur::Param::Trig), [&host, id](uint32_t& fires) {
		if (host.readingCountAt(id) < static_cast<size_t>(mur::Reading::kCount)) {
			return false;
		}
		const float v = host.readingAt(id, static_cast<size_t>(mur::Reading::TrigSeq));
		fires = std::isfinite(v) && v >= 0.0f ? static_cast<uint32_t>(std::lround(v)) : 0u;
		return true;
	});
	notes_ = std::make_unique<SwitchChip>(control(mur::Param::Notes), "Notes");
	linger_ = knob(mur::Param::Linger, "Linger");
	// ARP AND MOTION: A KIND, AND EACH KIND ITS OWN VALUE — mode cells (Shaper's Colour), the dropdown printing the short
	// names on the face (the Eroder's Type menu) and the full ones in the menu and tooltip.
	const auto modeCell = [&](mur::Param mode, const char* caption, std::span<const char* const> names,
	                          std::span<const char* const> faces, std::span<const mur::Param> followers) {
		std::vector<ZoneSelect::ZoneName> zones;
		for (size_t i = 0; i < names.size(); ++i) {
			zones.push_back({ names[i], {}, faces[i] });
		}
		auto cell = std::make_unique<ModeValueCell>(control(mode), caption, std::move(zones),
		                                            [this](size_t param) { return isLive(static_cast<mur::Param>(param)); });
		for (const mur::Param p : followers) {
			auto box = std::make_unique<ValueBox>(control(p), "");
			box->setCompact(true);
			box->setAccelerated(true);
			box->setNearestDigitPress(true);
			cell->addFollower(static_cast<size_t>(p), std::move(box));
		}
		cell->setFaceDiameter(kKnobDiameter);
		(void)cell->refresh();
		return cell;
	};
	arp_ = modeCell(mur::Param::ArpKind, "Arp", mur::kArpKindNames, mur::kArpKindFaceNames, mur::kArpValueParams);
	motion_ = modeCell(mur::Param::MotionKind, "Motion", mur::kMotionKindNames, mur::kMotionKindFaceNames,
	                   mur::kMotionValueParams);
	sync_ = std::make_unique<ValueBox>(control(mur::Param::Sync), "Sync");
	rate_ = knob(mur::Param::Rate, "Rate");
	mix_ = knob(mur::Param::Mix, "Mix");
	hp_ = std::make_unique<WetHighpassControl>(control(mur::Param::HpWet), nullptr, control(mur::Param::SubThru), notifier_,
	                                           kKnobDiameter);
	for (visage::Frame* f : std::initializer_list<visage::Frame*> { mode_.get(), view_.get(), flock_.get(), cohesion_.get(),
	                                                                regroup_.get(), seed_.get(), depth_.get(), distance_.get(), grain_.get(),
	                                                                envelope_.get(), steps_.get(), reverse_.get(), harmonics_.get(), swoop_.get(), ratchet_.get(), regen_.get(), tone_.get(), startle_.get(), motion_.get(), motionRate_.get(), motionDepth_.get(), twin_.get(), twinPitch_.get(), twinSpread_.get(), twinVar_.get(), twinSemis_.get(), twinKey_.get(), grainVar_.get(), roost_.get(), trig_.get(), notes_.get(), linger_.get(), arp_.get(), sync_.get(), rate_.get(),
	                                                                mix_.get() }) {
		addChild(f);
	}
	hp_->addTo(*this);
}

DeviceControl& MurmurationExpanded::control(mur::Param p) const {
	const size_t i = static_cast<size_t>(p);
	if (controls_[i] == nullptr) {
		controls_[i] = std::make_unique<DeviceControl>(host_, device_, mur::kDescriptor, i, nullptr, nullptr);
	}
	return *controls_[i];
}

bool MurmurationExpanded::isLive(mur::Param p) const {
	const device::ParamDesc& d = mur::kParamDescs[static_cast<size_t>(p)];
	if (d.gateControl < 0) {
		return true;
	}
	return device::relevantFor(d, host_.fieldAt(device_, static_cast<size_t>(d.gateControl)));
}

void MurmurationExpanded::modulationBound(ModState* mod, EditHistory* history) {
	for (Knob* k : { cohesion_.get(), depth_.get(), distance_.get(), envelope_.get(), reverse_.get(), harmonics_.get(), swoop_.get(), ratchet_.get(), linger_.get(),
	                 rate_.get(), regen_.get(), tone_.get(), motionRate_.get(), motionDepth_.get(), twin_.get(), twinPitch_.get(), twinSpread_.get(), twinVar_.get(), twinSemis_.get(), grainVar_.get(), mix_.get() }) {
		k->setModulation(mod, history);
	}
	hp_->setModulation(mod, history);
	for (size_t i = 0; i < static_cast<size_t>(mur::Param::kCount); ++i) {
		control(static_cast<mur::Param>(i)).setModulation(mod, history);
	}
	view_->refreshWatch(); // after the adapters: the picture finds the state through them
}

visage::Point MurmurationExpanded::minimumSize() const {
	const float h = kPad + kSwitchHeight + kRowGap + kPictureHeight + kRowGap + 3.0f * (kLabelHeight + kCellHeight + kRowGap) +
	                kCellHeight + kPad;
	return { kPad * 2.0f + kContentWidth, h };
}

visage::Point MurmurationExpanded::maximumSize() const {
	const visage::Point natural = minimumSize();
	return { natural.x + 2.0f * kPad, natural.y + 2.0f * kPad };
}

std::string MurmurationExpanded::title() const {
	return mur::kTraits.name;
}

void MurmurationExpanded::resized() { layOut(); }

void MurmurationExpanded::layOut() {
	laidOutMode_ = static_cast<int>(std::lround(host_.fieldAt(device_, static_cast<size_t>(mur::Param::Mode))));
	laidOutSync_ = static_cast<int>(std::lround(host_.fieldAt(device_, static_cast<size_t>(mur::Param::Sync))));
	grainsShown_ = isLive(mur::Param::GrainSize);
	const float left = kPad;
	const float width = std::max(kContentWidth, visage::Frame::width() - 2.0f * kPad);
	float y = kPad;
	mode_->setBounds(left, y, 150.0f, kSwitchHeight);
	y += kSwitchHeight + kRowGap;

	// THE HERO, as wide as the window and as tall as the rows below leave it.
	const float below = kRowGap + 3.0f * (kLabelHeight + kCellHeight + kRowGap) + kCellHeight + kPad;
	const float pictureHeight = std::max(kPictureHeight, height() - y - below);
	view_->setBounds(left, y, width, pictureHeight);
	view_->setAltitudeLive(isLive(mur::Param::Altitude));
	y += pictureHeight + kRowGap;

	// THE GROUPS, labelled: Flock, Space, Grains (the last hidden in Taps, Harmonics with it).
	groupsY_ = y;
	y += kLabelHeight;
	const float boxY = y + (kCellHeight - ValueBox::kHeight) * 0.5f;
	float x = left;
	flock_->setBounds(x, boxY, kCell - 6.0f, ValueBox::kHeight);
	cohesion_->setBounds(x + kCell, y, kCell, kCellHeight);
	regroup_->setBounds(x + 2.0f * kCell, boxY, kCell - 6.0f, ValueBox::kHeight);
	seed_->setBounds(x + 3.0f * kCell, boxY, kCell - 6.0f, ValueBox::kHeight);
	x += 4.0f * kCell + kGroupGap;
	depth_->setBounds(x, y, kCell, kCellHeight);
	distance_->setBounds(x + kCell, y, kCell, kCellHeight);
	x += 2.0f * kCell + kGroupGap;
	grain_->setBounds(x, boxY, kCell - 6.0f, ValueBox::kHeight);
	envelope_->setBounds(x + kCell, y, kCell, kCellHeight);
	steps_->setBounds(x + 2.0f * kCell, boxY, kCell - 6.0f, ValueBox::kHeight);
	reverse_->setBounds(x + 3.0f * kCell, y, kCell, kCellHeight);
	harmonics_->setBounds(x + 4.0f * kCell, y, kHarmonicsCell, kCellHeight);
	for (visage::Frame* f : std::initializer_list<visage::Frame*> { grain_.get(), envelope_.get(), steps_.get(), reverse_.get(),
	                                                                harmonics_.get() }) {
		f->setVisible(grainsShown_);
	}
	y += kCellHeight + kRowGap;

	// THE LINGER GROUP: how long the cloud lives on, what each pass round the loop does to its pitch, and the pass's
	// length — Sync's division, or Rate in Free (hidden otherwise).
	lingerY_ = y;
	y += kLabelHeight;
	const float lingerBoxY = y + (kCellHeight - ValueBox::kHeight) * 0.5f;
	linger_->setBounds(left, y, kCell, kCellHeight);
	arp_->setBounds(left + kCell, y, kCell, kCellHeight);
	sync_->setBounds(left + 2.0f * kCell, lingerBoxY, kCell - 6.0f, ValueBox::kHeight);
	rate_->setBounds(left + 3.0f * kCell, y, kCell, kCellHeight);
	rate_->setVisible(isLive(mur::Param::Rate));
	regenX_ = left + 4.0f * kCell + kGroupGap;
	regen_->setBounds(regenX_, y, kCell, kCellHeight);
	tone_->setBounds(regenX_ + kCell, y, kCell, kCellHeight);
	startle_->setBounds(regenX_ + 2.0f * kCell + 4.0f, y + (kCellHeight - SwitchChip::kHeight) * 0.5f, kChipWidth,
	                    SwitchChip::kHeight);
	motionX_ = regenX_ + 3.0f * kCell + kGroupGap;
	motion_->setBounds(motionX_, y, kCell, kCellHeight);
	motionRate_->setBounds(motionX_ + kCell, y, kCell, kCellHeight);
	motionDepth_->setBounds(motionX_ + 2.0f * kCell, y, kCell, kCellHeight);
	y += kCellHeight + kRowGap;

	// THE TWIN GROUP: how much of each bird's twin is heard, the note the twins ring at, and how far apart they are.
	twinY_ = y;
	y += kLabelHeight;
	twin_->setBounds(left, y, kCell, kCellHeight);
	// PITCH OR SEMIS IN ONE CELL: with Key on the played note sets the twins, and Semis is the distance from it (the
	// honesty rule: the one that means nothing is hidden, not greyed). Then the Key chip.
	const bool keyed = !isLive(mur::Param::TwinPitch);
	twinPitch_->setBounds(left + kCell, y, kCell, kCellHeight);
	twinSemis_->setBounds(left + kCell, y, kCell, kCellHeight);
	twinPitch_->setVisible(!keyed);
	twinSemis_->setVisible(keyed);
	twinKey_->setBounds(left + 2.0f * kCell + 4.0f, y + (kCellHeight - SwitchChip::kHeight) * 0.5f, kCell - 8.0f,
	                    SwitchChip::kHeight);
	laidOutTwinKey_ = keyed ? 1 : 0;
	twinSpread_->setBounds(left + 3.0f * kCell, y, kCell, kCellHeight);
	twinVar_->setBounds(left + 4.0f * kCell, y, kCell, kCellHeight); // each grain's retuning: Grains only
	twinVar_->setVisible(grainsShown_);
	// THE SWARM GROUP, beside it: how each grain differs and travels — its length strayed, its pitch bending, its first
	// slice stuttering. Grains only.
	swarmX_ = left + 5.0f * kCell + kGroupGap;
	grainVar_->setBounds(swarmX_, y, kCell, kCellHeight);
	swoop_->setBounds(swarmX_ + kCell, y, kCell, kCellHeight);
	ratchet_->setBounds(swarmX_ + 2.0f * kCell, y, kCell, kCellHeight);
	for (visage::Frame* f : std::initializer_list<visage::Frame*> { grainVar_.get(), swoop_.get(), ratchet_.get() }) {
		f->setVisible(grainsShown_);
	}
	y += kCellHeight + kRowGap;

	// THE MASTER STRIP: Roost on the left, then what else startles the flock — the Trig's pad and Notes; Mix — the one
	// reached for most — last.
	stripY_ = y - 0.5f * kRowGap;
	roost_->setBounds(left, y + (kCellHeight - SwitchChip::kHeight) * 0.5f, kChipWidth, SwitchChip::kHeight);
	const float trigX = left + kChipWidth + kRowGap;
	trig_->setBounds(trigX, y + 0.5f * (kCellHeight - TrigPad::kDiameter), TrigPad::kDiameter, TrigPad::kDiameter);
	notes_->setBounds(trigX + TrigPad::kDiameter + kRowGap, y + (kCellHeight - SwitchChip::kHeight) * 0.5f, kChipWidth,
	                  SwitchChip::kHeight);
	mix_->setBounds(left + width - kCell, y, kCell, kCellHeight);
	// HP WET AND SUB THRU beside Mix: the filter is inside the mix, after the flock.
	const float hpX = left + width - 3.0f * kCell - kChipWidth - kRowGap;
	hp_->hertz()->setBounds(hpX, y, kCell, kCellHeight);
	hp_->subThru()->setBounds(hpX + kCell + kRowGap, y + (kCellHeight - SwitchChip::kHeight) * 0.5f, kChipWidth,
	                          SwitchChip::kHeight);
	hp_->showFaces(true, false);
	refreshHp();
}

void MurmurationExpanded::refreshHp() {
	hp_->refresh(host_.fieldAt(device_, static_cast<size_t>(mur::Param::HpWet)) > static_cast<float>(fx::kWetHighpassLog2Min),
	             host_.fieldAt(device_, static_cast<size_t>(mur::Param::Mix)) > 0.0f);
}

bool MurmurationExpanded::updateContent() {
	if (static_cast<int>(std::lround(host_.fieldAt(device_, static_cast<size_t>(mur::Param::Mode)))) != laidOutMode_ ||
	    static_cast<int>(std::lround(host_.fieldAt(device_, static_cast<size_t>(mur::Param::Sync)))) != laidOutSync_ ||
	    (isLive(mur::Param::TwinPitch) ? 0 : 1) != laidOutTwinKey_) {
		layOut();
		redraw();
	}
	if (!isVisible()) {
		return false;
	}
	refreshHp(); // Sub Thru greyed while there is no filter or no dry
	// THE MODE CELLS SHOW THE CHOSEN KIND'S OWN BOX.
	const bool arpShown = arp_->refresh();
	const bool kinds = motion_->refresh() || arpShown; // both refreshed, every time
	if (kinds) {
		redraw();
	}
	const bool changed = view_->refresh() || kinds;
	if (changed) {
		view_->redraw();
		redraw();
	}
	return changed;
}

void MurmurationExpanded::draw(visage::Canvas& canvas) {
	// THE GROUP LABELS over their cells, and the rule over the master strip.
	canvas.setColor(kMuted);
	const visage::Font label = font(kKnobLabelSize);
	float x = kPad;
	canvas.text("FLOCK", label, visage::Font::kLeft, x, groupsY_, 4.0f * kCell, kLabelHeight);
	x += 4.0f * kCell + kGroupGap;
	canvas.text("SPACE", label, visage::Font::kLeft, x, groupsY_, 2.0f * kCell, kLabelHeight);
	x += 2.0f * kCell + kGroupGap;
	if (grainsShown_) {
		canvas.text("GRAINS", label, visage::Font::kLeft, x, groupsY_, 4.0f * kCell + kHarmonicsCell, kLabelHeight);
	}
	canvas.text("LINGER", label, visage::Font::kLeft, kPad, lingerY_, 4.0f * kCell, kLabelHeight);
	canvas.text("REGEN", label, visage::Font::kLeft, regenX_, lingerY_, 3.0f * kCell, kLabelHeight);
	canvas.text("MOTION", label, visage::Font::kLeft, motionX_, lingerY_, 3.0f * kCell, kLabelHeight);
	canvas.text("TWIN", label, visage::Font::kLeft, kPad, twinY_, 5.0f * kCell, kLabelHeight);
	if (grainsShown_) {
		canvas.text("SWARM", label, visage::Font::kLeft, swarmX_, twinY_, 3.0f * kCell, kLabelHeight);
	}
	canvas.setColor(withAlpha(kLine, plot::kCoarseAlpha));
	canvas.segment(kPad, stripY_, width() - kPad, stripY_, plot::kLineWidth, true);
}

visage::Frame* MurmurationExpanded::widgetForTest(mur::Param p) const {
	switch (p) {
	case mur::Param::Mode: return mode_.get();
	case mur::Param::Wingspan:
	case mur::Param::Altitude:
	case mur::Param::Reaction: return view_.get();
	case mur::Param::Flock: return flock_.get();
	case mur::Param::Cohesion: return cohesion_.get();
	case mur::Param::Regroup: return regroup_.get();
	case mur::Param::Seed: return seed_.get();
	case mur::Param::Depth: return depth_.get();
	case mur::Param::Distance: return distance_.get();
	case mur::Param::GrainSize: return grain_.get();
	case mur::Param::Envelope: return envelope_.get();
	case mur::Param::Steps: return steps_.get();
	case mur::Param::Reverse: return reverse_.get();
	case mur::Param::Harmonics: return harmonics_.get();
	case mur::Param::Swoop: return swoop_.get();
	case mur::Param::Ratchet: return ratchet_.get();
	case mur::Param::Regen: return regen_.get();
	case mur::Param::Tone: return tone_.get();
	case mur::Param::Startle: return startle_.get();
	case mur::Param::MotionKind:
	case mur::Param::Tremolo:
	case mur::Param::Vibrato:
	case mur::Param::Swirl:
	case mur::Param::Flutter:
	case mur::Param::Glint: return motion_.get();
	case mur::Param::MotionRate: return motionRate_.get();
	case mur::Param::MotionDepth: return motionDepth_.get();
	case mur::Param::Twin: return twin_.get();
	case mur::Param::TwinPitch: return twinPitch_.get();
	case mur::Param::TwinSpread: return twinSpread_.get();
	case mur::Param::TwinVar: return twinVar_.get();
	case mur::Param::TwinKey: return twinKey_.get();
	case mur::Param::TwinSemis: return twinSemis_.get();
	case mur::Param::GrainVar: return grainVar_.get();
	case mur::Param::Roost: return roost_.get();
	case mur::Param::Trig: return trig_.get();
	case mur::Param::Notes: return notes_.get();
	case mur::Param::Linger: return linger_.get();
	case mur::Param::ArpKind:
	case mur::Param::Shimmer:
	case mur::Param::ArpOctaves:
	case mur::Param::ArpFifths:
	case mur::Param::ArpMajor:
	case mur::Param::ArpMinor: return arp_.get();
	case mur::Param::Sync: return sync_.get();
	case mur::Param::Rate: return rate_.get();
	case mur::Param::HpWet: return hp_->hertz();
	case mur::Param::SubThru: return hp_->subThru();
	case mur::Param::Mix: return mix_.get();
	default: return nullptr;
	}
}

} // namespace feathers::ui
