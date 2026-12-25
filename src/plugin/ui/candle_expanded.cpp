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

#include "plugin/ui/candle_expanded.h"

#include "plugin/ui/candle_card.h"
#include "plugin/ui/plot_grid.h"
#include "plugin/ui/theme.h"

#include <algorithm>
#include <cmath>

namespace feathers::ui {

namespace cdl = fx::candle;

CandleExpanded::CandleExpanded(backplane::DeviceHost& host, WidgetRegistry& registry, DeviceInstanceId id, Notifier* notifier)
    : host_(host), device_(id), notifier_(notifier) {
	controls_.resize(static_cast<size_t>(cdl::Param::kCount));
	view_ = std::make_unique<CandleView>(host_, device_, control(cdl::Param::Heat), control(cdl::Param::Pool));
	const auto knob = [&](cdl::Param p, const char* caption) {
		auto k = std::make_unique<Knob>(control(p), caption, notifier_);
		k->setFaceDiameter(kKnobDiameter);
		return k;
	};
	wick_ = std::make_unique<SegmentedControl>(control(cdl::Param::Wick), registry, cdl::kWickNames, notifier_);
	trig_ = std::make_unique<TrigPad>(control(cdl::Param::Trig),
	                                  [&host, id](uint32_t& fires) { return candleLightFires(host, id, fires); });
	hits_ = std::make_unique<SwitchChip>(control(cdl::Param::FeedHits), "Hits");
	notes_ = std::make_unique<SwitchChip>(control(cdl::Param::FeedNotes), "Notes");
	clock_ = std::make_unique<SwitchChip>(control(cdl::Param::FeedClock), "Clock");
	poisson_ = std::make_unique<SwitchChip>(control(cdl::Param::Poisson), "Poisson");
	rate_ = std::make_unique<ValueBox>(control(cdl::Param::Rate), "Clock");
	catch_ = candleBox(control(cdl::Param::Catch), "Catch");
	soak_ = knob(cdl::Param::Soak, "Soak");
	restart_ = candleBox(control(cdl::Param::Restart), "Restart");
	stopTime_ = candleBox(control(cdl::Param::StopTime), "Stop Time");
	back_ = std::make_unique<SwitchChip>(control(cdl::Param::Back), "Back");
	halo_ = knob(cdl::Param::Halo, "Halo");
	heat_ = knob(cdl::Param::Heat, "Heat");
	wax_ = candleBox(control(cdl::Param::Wax), "Burn");
	drip_ = knob(cdl::Param::Drip, "Drip");
	smear_ = knob(cdl::Param::Smear, "Smear");
	blobs_ = knob(cdl::Param::Blobs, "Blobs");
	blobSize_ = knob(cdl::Param::BlobSize, "Blob Size");
	splat_ = knob(cdl::Param::Splat, "Splat");
	pool_ = candleBox(control(cdl::Param::Pool), "Pool");
	poolTrack_ = std::make_unique<SwitchChip>(control(cdl::Param::PoolTrack), "Track");
	smoke_ = knob(cdl::Param::Smoke, "Smoke");
	flicker_ = knob(cdl::Param::Flicker, "Flicker");
	dryLevel_ = knob(cdl::Param::DryLevel, "");
	waxLevel_ = knob(cdl::Param::WaxLevel, "");
	blobLevel_ = knob(cdl::Param::BlobLevel, "");
	smokeLevel_ = knob(cdl::Param::SmokeLevel, "");
	noise_ = knob(cdl::Param::Noise, "");
	play_ = std::make_unique<SwitchChip>(control(cdl::Param::Play), "Play");
	// THE RECORD's ENVELOPE: how it follows the candle, Attack and Decay two pills, and Play under them in the third
	// pill's place (a child of the cell, so the three read as one).
	env_ = std::make_unique<PillStack>(
	    std::array<PillStack::Spec, 2> { PillStack::Spec { &control(cdl::Param::NoiseAttack), nullptr, "Attack" },
	                                     PillStack::Spec { &control(cdl::Param::NoiseDecay), nullptr, "Decay" } },
	    "Envelope");
	env_->addChild(play_.get());
	// THE KINDS, each a kind with a value per kind (Marble Run's Clack Material cell; the UI guide's rule): what the noise
	// is, its filter, its grit.
	noiseKind_ = kindCell(cdl::Param::NoiseKind, "Kind", cdl::kNoiseKindNames, cdl::Param::NoiseCrackle);
	noiseFilter_ = kindCell(cdl::Param::NoiseFilterKind, "Filter", cdl::kNoiseFilterNames, cdl::Param::NoiseFilterLow);
	grit_ = kindCell(cdl::Param::GritKind, "Grit", cdl::kGritNames, cdl::Param::GritWarm);
	toneOn_ = std::make_unique<ValueBox>(control(cdl::Param::ToneOn), "On");
	// THE NOISE's SHAPE: three pills in one cell, each its own control (Spectral's stacks).
	shape_ = std::make_unique<PillStack>(
	    std::array<PillStack::Spec, PillStack::kCount> {
	        PillStack::Spec { &control(cdl::Param::NoiseDensity), nullptr, "Density" },
	        PillStack::Spec { &control(cdl::Param::NoiseSize), nullptr, "Size" },
	        PillStack::Spec { &control(cdl::Param::NoiseAmbient), nullptr, "Ambient" } },
	    "Shape");
	cut_ = knob(cdl::Param::Cut, "Cut");
	wear_ = knob(cdl::Param::Wear, "Wear");
	wow_ = knob(cdl::Param::Wow, "Wow");
	seed_ = candleBox(control(cdl::Param::Seed), "Seed");
	mix_ = knob(cdl::Param::Mix, "");
	// HP WET AND SUB THRU IN ONE CELL (the UI guide's rule): the corner a fader pill with its hertz at its end, the chip
	// under it.
	hpWet_ = std::make_unique<FaderPill>(control(cdl::Param::HpWet), "HP"); // short, so the corner is not cut
	subThru_ = std::make_unique<SwitchChip>(control(cdl::Param::SubThru), "Sub Thru");
	splatLevel_ = knob(cdl::Param::SplatLevel, "");
	// THE MIXER's CHANNELS AND MIX: each knob's name a switch (`NameChip`) — a channel on or off, Mix or Dub.
	{
		const std::pair<Knob*, std::pair<cdl::Param, const char*>> named[] = {
			{ dryLevel_.get(), { cdl::Param::DryOn, "Dry" } },       { waxLevel_.get(), { cdl::Param::WaxOn, "Wax" } },
			{ blobLevel_.get(), { cdl::Param::BlobsOn, "Blobs" } }, { splatLevel_.get(), { cdl::Param::SplatOn, "Splat" } },
			{ smokeLevel_.get(), { cdl::Param::SmokeOn, "Smoke" } }, { noise_.get(), { cdl::Param::NoiseOn, "Noise" } },
			{ mix_.get(), { cdl::Param::Dub, "Mix" } },
		};
		for (size_t i = 0; i < std::size(named); ++i) {
			nameChips_[i] = NameChip::attach(*named[i].first, control(named[i].second.first), named[i].second.second);
			namedKnobs_[i] = named[i].first;
			namedParams_[i] = named[i].second.first;
		}
	}
	for (visage::Frame* f : std::initializer_list<visage::Frame*> {
	         view_.get(), wick_.get(), trig_.get(), hits_.get(), catch_.get(), restart_.get(), stopTime_.get(), back_.get(), halo_.get(),
	         heat_.get(), wax_.get(), drip_.get(), smear_.get(), blobs_.get(), blobSize_.get(), splat_.get(), pool_.get(),
	         smoke_.get(), flicker_.get(), noise_.get(), env_.get(), noiseKind_.get(), shape_.get(), noiseFilter_.get(),
	         grit_.get(), cut_.get(), wear_.get(), wow_.get(),
	         seed_.get(), mix_.get(), waxLevel_.get(), blobLevel_.get(), smokeLevel_.get(), notes_.get(), clock_.get(),
	         poisson_.get(), rate_.get(), soak_.get(), poolTrack_.get(), toneOn_.get(), hpWet_.get(), subThru_.get(), splatLevel_.get(), dryLevel_.get() }) {
		addChild(f);
	}
}

std::unique_ptr<ModeValueCell> CandleExpanded::kindCell(cdl::Param kind, const char* caption,
                                                       std::span<const char* const> names, cdl::Param firstValue) {
	std::vector<ZoneSelect::ZoneName> zones;
	for (const char* name : names) {
		zones.push_back({ name, {}, name });
	}
	auto cell = std::make_unique<ModeValueCell>(control(kind), caption, std::move(zones),
	                                            [this](size_t param) { return isLive(static_cast<cdl::Param>(param)); });
	// A KIND WITH NO VALUE (the Filter's Open) has no follower: on it the cell shows the next one muted, no drag there
	// changing the sound (`ModeValueCell`).
	const size_t valueless = kind == cdl::Param::NoiseFilterKind ? 1 : 0;
	for (size_t k = 0; k + valueless < names.size(); ++k) {
		const auto p = static_cast<cdl::Param>(static_cast<int>(firstValue) + static_cast<int>(k));
		auto box = std::make_unique<ValueBox>(control(p), "");
		box->setCompact(true);
		box->setAccelerated(true);
		box->setNearestDigitPress(true);
		cell->addFollower(static_cast<size_t>(p), std::move(box));
	}
	cell->setFaceDiameter(kKnobDiameter);
	(void)cell->refresh();
	return cell;
}

DeviceControl& CandleExpanded::control(cdl::Param p) const {
	const size_t i = static_cast<size_t>(p);
	if (controls_[i] == nullptr) {
		controls_[i] = std::make_unique<DeviceControl>(host_, device_, cdl::kDescriptor, i, nullptr, nullptr);
	}
	return *controls_[i];
}

bool CandleExpanded::isLive(cdl::Param p) const {
	const device::ParamDesc& d = cdl::kParamDescs[static_cast<size_t>(p)];
	if (d.gateControl < 0) {
		return true;
	}
	return device::relevantFor(d, host_.fieldAt(device_, static_cast<size_t>(d.gateControl)));
}

CandleExpanded::StateKey CandleExpanded::stateKey() const {
	// EVERY GATED CONTROL, bit by bit, asked by the one rule the layout shows and hides by (`isLive`): a gate move that
	// changes what is live relays the window, whichever gate it was. A hand-kept list of the wick's controls left out
	// the ones other gates hide (Poisson, by the Clock feed), so a gate move and a resize disagreed about them.
	StateKey key;
	for (size_t i = 0; i < key.size(); ++i) {
		key[i] = cdl::kParamDescs[i].gateControl >= 0 && isLive(static_cast<cdl::Param>(i));
	}
	return key;
}

void CandleExpanded::modulationBound(ModState* mod, EditHistory* history) {
	for (Knob* k : { halo_.get(), heat_.get(), drip_.get(), smear_.get(), blobs_.get(), blobSize_.get(), splat_.get(),
	                 smoke_.get(), flicker_.get(), noise_.get(), cut_.get(), wear_.get(), wow_.get(), mix_.get(),
	                 dryLevel_.get(), waxLevel_.get(), blobLevel_.get(), splatLevel_.get(), smokeLevel_.get(), soak_.get() }) {
		k->setModulation(mod, history);
	}
	for (size_t i = 0; i < static_cast<size_t>(cdl::Param::kCount); ++i) {
		control(static_cast<cdl::Param>(i)).setModulation(mod, history);
	}
	view_->refreshWatch(); // after the adapters: the picture finds the state through them
}

visage::Point CandleExpanded::minimumSize() const {
	const float h = kPad + kPictureHeight + kRowGap + 3.0f * (kLabelHeight + kCellHeight + kRowGap) + kLabelHeight + kCellHeight + kPad;
	return { kPad * 2.0f + kContentWidth, h };
}

visage::Point CandleExpanded::maximumSize() const {
	const visage::Point natural = minimumSize();
	return { natural.x + 240.0f, natural.y + 160.0f };
}

std::string CandleExpanded::title() const {
	return cdl::kTraits.name;
}

void CandleExpanded::resized() { layOut(); }

void CandleExpanded::layOut() {
	laidOutKey_ = stateKey();
	const float left = kPad;
	const float width = std::max(kContentWidth, visage::Frame::width() - 2.0f * kPad);
	float y = kPad;

	// THE HERO, as wide as the window and as tall as the rows below leave it.
	const float below = kRowGap + 3.0f * (kLabelHeight + kCellHeight + kRowGap) + kLabelHeight + kCellHeight + kPad;
	const float pictureHeight = std::max(kPictureHeight, height() - y - below);
	view_->setBounds(left, y, width, pictureHeight);
	y += pictureHeight + kRowGap;

	// WICK: what becomes wax and the wick's own controls (Catch in Freeze; Restart, Stop Time and Back in Stop, Restart in
	// Catch's cell, Back under Stop Time). LIGHT: what lights it — the Trig, Marble Run's feeds (Hits and Notes in one
	// cell, Clock and its Poisson in the next); the Clock's step is the master strip's. HEAD: where around you.
	wickY_ = y;
	y += kLabelHeight;
	const float boxY = y + (kCellHeight - ValueBox::kHeight) * 0.5f;
	// TWO IN A CELL: the upper above the middle and the lower below it, kStackGap apart.
	const float pairTop = y + 0.5f * kCellHeight - 0.5f * kStackGap - SwitchChip::kHeight;
	const float pairLow = y + 0.5f * kCellHeight + 0.5f * kStackGap;
	wick_->setBounds(left + 4.0f, y + (kCellHeight - kSegmentHeight) * 0.5f, 3.0f * kCell - 8.0f, kSegmentHeight);
	catch_->setBounds(left + 3.0f * kCell, boxY, kCell - 6.0f, ValueBox::kHeight);
	restart_->setBounds(left + 3.0f * kCell, boxY, kCell - 6.0f, ValueBox::kHeight);
	const float boxTop = y + 0.5f * (kCellHeight - ValueBox::kHeight - kStackGap - SwitchChip::kHeight);
	stopTime_->setBounds(left + 4.0f * kCell, boxTop, kCell - 6.0f, ValueBox::kHeight);
	back_->setBounds(left + 4.0f * kCell + 4.0f, boxTop + ValueBox::kHeight + kStackGap, kCell - 8.0f, SwitchChip::kHeight);
	// SOAK in Stop Time's cell: Freeze's, as that is Stop's.
	soak_->setBounds(left + 4.0f * kCell, y, kCell, kCellHeight);
	soak_->setVisible(isLive(cdl::Param::Soak));
	catch_->setVisible(isLive(cdl::Param::Catch));
	restart_->setVisible(isLive(cdl::Param::Restart));
	stopTime_->setVisible(isLive(cdl::Param::StopTime));
	back_->setVisible(isLive(cdl::Param::Back));
	lightX_ = left + 5.0f * kCell + kGroupGap;
	trig_->setBounds(lightX_ + 0.5f * (kCell - TrigPad::kDiameter), y + 0.5f * (kCellHeight - TrigPad::kDiameter),
	                 TrigPad::kDiameter, TrigPad::kDiameter);
	hits_->setBounds(lightX_ + kCell + 4.0f, pairTop, kCell - 8.0f, SwitchChip::kHeight);
	notes_->setBounds(lightX_ + kCell + 4.0f, pairLow, kCell - 8.0f, SwitchChip::kHeight);
	clock_->setBounds(lightX_ + 2.0f * kCell + 4.0f, pairTop, kCell - 8.0f, SwitchChip::kHeight);
	poisson_->setBounds(lightX_ + 2.0f * kCell + 4.0f, pairLow, kCell - 8.0f, SwitchChip::kHeight);
	poisson_->setVisible(isLive(cdl::Param::Poisson));
	headX_ = lightX_ + 3.0f * kCell + kGroupGap;
	halo_->setBounds(headX_, y, kCell, kCellHeight);
	y += kCellHeight + kRowGap;

	// MELT: how fast the wax runs, how long it lasts, how differently each height runs, how it blurs. BLOBS: how often a
	// clump breaks off, how wide, how hard it lands.
	meltY_ = y;
	y += kLabelHeight;
	const float meltBoxY = y + (kCellHeight - ValueBox::kHeight) * 0.5f;
	heat_->setBounds(left, y, kCell, kCellHeight);
	heat_->setVisible(isLive(cdl::Param::Heat)); // every wick: in Stop, the stop's curve
	wax_->setBounds(left + kCell, meltBoxY, kCell - 6.0f, ValueBox::kHeight);
	// IN STOP BURN IS THE HOLD: how long a hit, a note or the Clock keeps the tape stopped.
	wax_->setLabel(static_cast<int>(std::lround(host_.fieldAt(device_, static_cast<size_t>(cdl::Param::Wick))))
	                       == static_cast<int>(cdl::Wick::Stop)
	                   ? "Hold"
	                   : "Burn");
	drip_->setBounds(left + 2.0f * kCell, y, kCell, kCellHeight);
	smear_->setBounds(left + 3.0f * kCell, y, kCell, kCellHeight);
	smear_->setVisible(isLive(cdl::Param::Smear));
	blobsX_ = left + 4.0f * kCell + kGroupGap;
	blobs_->setBounds(blobsX_, y, kCell, kCellHeight);
	blobSize_->setBounds(blobsX_ + kCell, y, kCell, kCellHeight);
	blobSize_->setVisible(isLive(cdl::Param::BlobSize));
	splat_->setBounds(blobsX_ + 2.0f * kCell, y, kCell, kCellHeight);
	// POOL & SMOKE: where the drips gather, how much rises.
	poolX_ = blobsX_ + 3.0f * kCell + kGroupGap;
	// POOL AND ITS TRACK, in one cell: the box, and the chip that sends the pool to the played note under it.
	{
		const float top = y + 0.5f * (kCellHeight - ValueBox::kHeight - kStackGap - SwitchChip::kHeight);
		pool_->setBounds(poolX_, top, kCell - 6.0f, ValueBox::kHeight);
		poolTrack_->setBounds(poolX_ + 4.0f, top + ValueBox::kHeight + kStackGap, kCell - 8.0f, SwitchChip::kHeight);
	}
	pool_->setVisible(isLive(cdl::Param::Pool));
	poolTrack_->setVisible(isLive(cdl::Param::PoolTrack));
	smoke_->setBounds(poolX_ + kCell, y, kCell, kCellHeight);
	smoke_->setVisible(isLive(cdl::Param::Smoke));
	y += kCellHeight + kRowGap;

	// FLAME & RECORD: the flicker, whether the record plays all the time, what it is, and its shape (how often it
	// crackles, how big each crackle is, its bed). Its level is the mixer's.
	// TONE: its filter and its grit, and what they shape (the noise, or all the wet). DUBPLATE: the cut, the wear, the wow.
	recordY_ = y;
	y += kLabelHeight;
	flicker_->setBounds(left, y, kCell, kCellHeight);
	env_->setBounds(left + kCell, y, kCell, kCellHeight);
	{
		const visage::Bounds slot = env_->pillBounds(2);
		play_->setBounds(slot.x() + 4.0f, slot.y() + 0.5f * (slot.height() - SwitchChip::kHeight), slot.width() - 8.0f,
		                 SwitchChip::kHeight);
	}
	noiseKind_->setBounds(left + 2.0f * kCell, y, kCell, kCellHeight);
	shape_->setBounds(left + 3.0f * kCell, y, kCell, kCellHeight);
	toneX_ = left + 4.0f * kCell + kGroupGap;
	noiseFilter_->setBounds(toneX_, y, kCell, kCellHeight);
	grit_->setBounds(toneX_ + kCell, y, kCell, kCellHeight);
	// WHAT THE TONE SHAPES: the noise alone, or all of the wet.
	toneOn_->setBounds(toneX_ + 2.0f * kCell, y + (kCellHeight - ValueBox::kHeight) * 0.5f, kCell - 6.0f, ValueBox::kHeight);
	dubX_ = toneX_ + 3.0f * kCell + kGroupGap;
	cut_->setBounds(dubX_, y, kCell, kCellHeight);
	wear_->setBounds(dubX_ + kCell, y, kCell, kCellHeight);
	wear_->setVisible(isLive(cdl::Param::Wear));
	wow_->setBounds(dubX_ + 2.0f * kCell, y, kCell, kCellHeight);
	y += kCellHeight + kRowGap;

	// THE MASTER STRIP: Seed on the left, then the MIXER — each generator's level: the wax, the blobs, their splats, the
	// smoke, the noise — and Mix, the one reached for most, last, HP Wet and Sub Thru in one cell beside it.
	stripY_ = y - 0.5f * kRowGap;
	mixerY_ = y;
	y += kLabelHeight;
	mixerX_ = left + kCell + kGroupGap;
	dryLevel_->setBounds(mixerX_, y, kCell, kCellHeight);
	waxLevel_->setBounds(mixerX_ + kCell, y, kCell, kCellHeight);
	blobLevel_->setBounds(mixerX_ + 2.0f * kCell, y, kCell, kCellHeight);
	splatLevel_->setBounds(mixerX_ + 3.0f * kCell, y, kCell, kCellHeight);
	smokeLevel_->setBounds(mixerX_ + 4.0f * kCell, y, kCell, kCellHeight);
	smokeLevel_->setVisible(isLive(cdl::Param::SmokeLevel));
	noise_->setBounds(mixerX_ + 5.0f * kCell, y, kCell, kCellHeight);
	// SEED AND THE CLOCK, two boxes in one cell: the Clock is the song's grid step, for the lights and for Burn's top,
	// so it sits with the device's own settings, not in LIGHT.
	{
		const float top = y + 0.5f * (kCellHeight - 2.0f * ValueBox::kHeight - kStackGap);
		seed_->setBounds(left, top, kCell - 6.0f, ValueBox::kHeight);
		rate_->setBounds(left, top + ValueBox::kHeight + kStackGap, kCell - 6.0f, ValueBox::kHeight);
	}
	mix_->setBounds(left + width - kCell, y, kCell, kCellHeight);
	const float hpX = left + width - 2.0f * kCell - kGroupGap;
	const float hpTop = y + 0.5f * (kCellHeight - kPillHeight - kStackGap - SwitchChip::kHeight);
	hpWet_->setBounds(hpX + 2.0f, hpTop, kCell - 4.0f, kPillHeight);
	for (size_t i = 0; i < nameChips_.size(); ++i) {
		NameChip::place(*namedKnobs_[i], *nameChips_[i]);
		nameChips_[i]->setVisible(isLive(namedParams_[i])); // Smoke's in Stop: gated with its knob
	}
	refreshChannels();
	refreshClock();
	subThru_->setBounds(hpX + 4.0f, hpTop + kPillHeight + kStackGap, kCell - 8.0f, SwitchChip::kHeight);
	refreshHp();
}

void CandleExpanded::refreshClock() {
	// THE CLOCK IS HEARD while the Clock lights it or Burn is at its top (the Clock): else greyed.
	const bool clocking = host_.fieldAt(device_, static_cast<size_t>(cdl::Param::FeedClock)) >= 0.5f
	                      || cdl::waxClocked(host_.fieldAt(device_, static_cast<size_t>(cdl::Param::Wax)));
	rate_->setEnabled(clocking);
}

void CandleExpanded::refreshChannels() {
	// A CHANNEL SWITCHED OFF greys its level (not in the sound); Mix is never off — its chip is Dub.
	for (size_t i = 0; i < nameChips_.size(); ++i) {
		if (namedParams_[i] != cdl::Param::Dub) {
			namedKnobs_[i]->setActive(host_.fieldAt(device_, static_cast<size_t>(namedParams_[i])) >= 0.5f);
		}
	}
}

void CandleExpanded::refreshHp() {
	// SUB THRU HONESTY (`WetHighpassControl::refresh`'s rule): it gives back what the filter took of a dry that was turned
	// down, so with no filter, or no dry taken, it is greyed. The pill prints the corner.
	const bool filtering = host_.fieldAt(device_, static_cast<size_t>(cdl::Param::HpWet)) > static_cast<float>(fx::kWetHighpassLog2Min);
	subThru_->setEnabled(filtering && host_.fieldAt(device_, static_cast<size_t>(cdl::Param::Mix)) > 0.0f);
	hpWet_->setReadout(control(cdl::Param::HpWet).text());
}

bool CandleExpanded::updateContent() {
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
	refreshChannels();
	refreshClock();
	const bool kinds = noiseKind_->refresh();
	const bool filters = noiseFilter_->refresh();
	const bool grits = grit_->refresh();
	bool changed = kinds || filters || grits || relaid; // every kind cell refreshed, every time // the chosen kinds' value boxes shown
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

void CandleExpanded::draw(visage::Canvas& canvas) {
	canvas.setColor(kMuted);
	const visage::Font label = font(kKnobLabelSize);
	canvas.text("WICK", label, visage::Font::kLeft, kPad, wickY_, 5.0f * kCell, kLabelHeight);
	canvas.text("LIGHT", label, visage::Font::kLeft, lightX_, wickY_, 3.0f * kCell, kLabelHeight);
	canvas.text("HEAD", label, visage::Font::kLeft, headX_, wickY_, kCell, kLabelHeight);
	canvas.text("MELT", label, visage::Font::kLeft, kPad, meltY_, 4.0f * kCell, kLabelHeight);
	canvas.text("BLOBS", label, visage::Font::kLeft, blobsX_, meltY_, 3.0f * kCell, kLabelHeight);
	canvas.text("POOL & SMOKE", label, visage::Font::kLeft, poolX_, meltY_, 2.0f * kCell, kLabelHeight);
	canvas.text("FLAME & RECORD", label, visage::Font::kLeft, kPad, recordY_, 5.0f * kCell, kLabelHeight);
	canvas.text("TONE", label, visage::Font::kLeft, toneX_, recordY_, 3.0f * kCell, kLabelHeight);
	canvas.text("DUBPLATE", label, visage::Font::kLeft, dubX_, recordY_, 3.0f * kCell, kLabelHeight);
	canvas.text("MIXER", label, visage::Font::kLeft, mixerX_, mixerY_, 6.0f * kCell, kLabelHeight);
	canvas.setColor(withAlpha(kLine, plot::kCoarseAlpha));
	canvas.segment(kPad, stripY_, width() - kPad, stripY_, plot::kLineWidth, true);
}

visage::Frame* CandleExpanded::widgetForTest(cdl::Param p) const {
	switch (p) {
	case cdl::Param::Wick: return wick_.get();
	case cdl::Param::FeedHits: return hits_.get();
	case cdl::Param::FeedNotes: return notes_.get();
	case cdl::Param::FeedClock: return clock_.get();
	case cdl::Param::Poisson: return poisson_.get();
	case cdl::Param::Rate: return rate_.get();
	case cdl::Param::Trig: return trig_.get();
	case cdl::Param::Catch: return catch_.get();
	case cdl::Param::Soak: return soak_.get();
	case cdl::Param::Restart: return restart_.get();
	case cdl::Param::StopTime: return stopTime_.get();
	case cdl::Param::Back: return back_.get();
	case cdl::Param::Halo: return halo_.get();
	case cdl::Param::Heat: return heat_.get();
	case cdl::Param::Wax: return wax_.get();
	case cdl::Param::Drip: return drip_.get();
	case cdl::Param::Smear: return smear_.get();
	case cdl::Param::Blobs: return blobs_.get();
	case cdl::Param::BlobSize: return blobSize_.get();
	case cdl::Param::Splat: return splat_.get();
	case cdl::Param::Pool: return pool_.get();
	case cdl::Param::PoolTrack: return poolTrack_.get();
	case cdl::Param::Smoke: return smoke_.get();
	case cdl::Param::Flicker: return flicker_.get();
	case cdl::Param::Noise: return noise_.get();
	case cdl::Param::WaxLevel: return waxLevel_.get();
	case cdl::Param::BlobLevel: return blobLevel_.get();
	case cdl::Param::SmokeLevel: return smokeLevel_.get();
	case cdl::Param::Play: return play_.get();
	case cdl::Param::NoiseAttack:
	case cdl::Param::NoiseDecay: return env_.get();
	case cdl::Param::NoiseKind:
	case cdl::Param::NoiseCrackle:
	case cdl::Param::NoiseDigicrack:
	case cdl::Param::NoiseHiss:
	case cdl::Param::NoiseRumble:
	case cdl::Param::NoiseSputter:
	case cdl::Param::NoiseRecord: return noiseKind_.get();
	case cdl::Param::NoiseFilterKind:
	case cdl::Param::NoiseFilterLow:
	case cdl::Param::NoiseFilterBand:
	case cdl::Param::NoiseFilterHigh:
	case cdl::Param::NoiseFilterPhone: return noiseFilter_.get();
	case cdl::Param::GritKind:
	case cdl::Param::GritWarm:
	case cdl::Param::GritFuzz:
	case cdl::Param::GritCrush:
	case cdl::Param::GritDecimate: return grit_.get();
	case cdl::Param::ToneOn: return toneOn_.get();
	case cdl::Param::NoiseDensity:
	case cdl::Param::NoiseSize:
	case cdl::Param::NoiseAmbient: return shape_.get();
	case cdl::Param::Cut: return cut_.get();
	case cdl::Param::Wear: return wear_.get();
	case cdl::Param::Wow: return wow_.get();
	case cdl::Param::HpWet: return hpWet_.get();
	case cdl::Param::SubThru: return subThru_.get();
	case cdl::Param::SplatLevel: return splatLevel_.get();
	case cdl::Param::DryLevel: return dryLevel_.get();
	case cdl::Param::DryOn: return nameChips_[0].get();
	case cdl::Param::WaxOn: return nameChips_[1].get();
	case cdl::Param::BlobsOn: return nameChips_[2].get();
	case cdl::Param::SplatOn: return nameChips_[3].get();
	case cdl::Param::SmokeOn: return nameChips_[4].get();
	case cdl::Param::NoiseOn: return nameChips_[5].get();
	case cdl::Param::Dub: return nameChips_[6].get();
	case cdl::Param::Mix: return mix_.get();
	case cdl::Param::Seed: return seed_.get();
	default: return nullptr;
	}
}

} // namespace feathers::ui
