/*
 * Copyright © 2026 Owlet Records
 *
 * This file is part of Feathers.
 *
 * Feathers is free software: you can redistribute it and/or modify it under the terms of the GNU
 * General Public License as published by the Free Software Foundation, either version 3 of the
 * License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even
 * the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with Feathers. If not, see
 * <https://www.gnu.org/licenses/>.
 */

#include "plugin/ui/drum_device_expanded.h"
#include "plugin/ui/gamma_box.h"

#include "fx/drum/drum.h"
#include "plugin/ui/theme.h"
#include "plugin/ui/type_in.h"

#include <algorithm>
#include <cmath>
#include <span>

namespace feathers::ui {

namespace {

constexpr float kGap = 6.0f;
constexpr float kColumnGap = 14.0f;
constexpr float kSelectorY = 6.0f;
constexpr float kSelectorH = ValueBox::kHeight;
constexpr float kPillH = 22.0f;
constexpr float kKnobFace = 30.0f;
constexpr float kKnobH = 59.0f;    ///< a knob with that face: face, caption, number
constexpr float kKnobW = 75.0f;   ///< four across a column
constexpr float kVelocityW = 60.0f; ///< five across a column
constexpr float kHitLabelW = 30.0f; ///< the strike row's heading, inline
constexpr float kStrikeW = 92.0f;
constexpr float kLinkW = 110.0f;

/// A ROW-WRAPPING FLOW: items in a line, each centred in a row `rowHeight` tall, wrapping when the next would pass the right edge.
struct Flow {
	float x0, xMax, y, rowHeight, gap;
	float x = x0;
	bool used = false;
	void place(visage::Frame* f, float width, float height) {
		if (x > x0 && x + width > xMax + 0.5f) {
			x = x0;
			y += rowHeight + 2.0f;
		}
		f->setBounds(x, y + std::floor((rowHeight - height) * 0.5f), width, height);
		x += width + gap;
		used = true;
	}
	[[nodiscard]] float bottom() const { return used ? y + rowHeight : y; }
};

/// The controls drawn as a box (a typed or dragged number, or a choice menu).
bool isBox(dd::Param p) {
	switch (p) {
	case dd::Param::Kind: case dd::Param::Note: case dd::Param::Seed: case dd::Param::Zone: case dd::Param::ZoneOffset:
	case dd::Param::TravelX: case dd::Param::TravelY: case dd::Param::Claps: case dd::Param::SweepSync: case dd::Param::Stroke:
	case dd::Param::FmRatio: case dd::Param::HighPass: case dd::Param::DriveCurve: return true;
	default: return false;
	}
}
bool isSegmented(dd::Param p) {
	return p == dd::Param::Trigger || p == dd::Param::Keys || p == dd::Param::Voices || p == dd::Param::PitchMode || p == dd::Param::WireContour
	       || p == dd::Param::BellLink;
}
constexpr std::array<dd::Param, 7> kTraitParams { dd::Param::FieldPitch, dd::Param::FieldLength, dd::Param::FieldSweep, dd::Param::FieldTone,
	                                             dd::Param::FieldNoise, dd::Param::FieldSnap, dd::Param::FieldMetal };
/// The pills: the strike row, the traits and the snare's bells; every other amount is a knob.
bool isPill(dd::Param p) {
	switch (p) {
	case dd::Param::Tune: case dd::Param::Decay: case dd::Param::Release: case dd::Param::Bend: case dd::Param::Delay:
	case dd::Param::BellStart: case dd::Param::BellEnd: case dd::Param::BellTime: case dd::Param::Bell2Hz: case dd::Param::Bell2Time:
	case dd::Param::Bell1Level: case dd::Param::Bell2Level: case dd::Param::BellQ: return true;
	default: return std::find(kTraitParams.begin(), kTraitParams.end(), p) != kTraitParams.end();
	}
}
/// A knob's caption, where the declared name says more than its group heading needs or is wider than the knob.
const char* knobCaption(dd::Param p, const device::ParamDesc& d) {
	switch (p) {
	case dd::Param::VelLevel: return "Level";
	case dd::Param::VelTone: return "Tone";
	case dd::Param::VelSnap: return "Snap";
	case dd::Param::VelTension: return "Tension";
	case dd::Param::VelocityNoise: return "Noise";
	case dd::Param::DriveTone: return "Tone";
	case dd::Param::Grain: return "Grain";
	case dd::Param::FmIndexTime: return "Idx decay";
	case dd::Param::WireThreshold: return "Threshold";
	case dd::Param::WireGate: return "Wire gate";
	case dd::Param::ClickSweep: return "Click";
	case dd::Param::ClickSweepTime: return "Click time";
	case dd::Param::StartPhase: return "Phase";
	case dd::Param::ClapHighPass: return "High pass";
	default: return d.shortName != nullptr ? d.shortName : d.name;
	}
}

/// THE KIND'S OWN GROUP, under the terrain at the left.
constexpr dd::Param kBodyParams[] = { dd::Param::Density,    dd::Param::Grain,       dd::Param::Pressure,      dd::Param::Speed,
	                                  dd::Param::Rate,       dd::Param::Rise,        dd::Param::Flow,          dd::Param::Splash,
	                                  dd::Param::SweepRange, dd::Param::SweepTime,   dd::Param::SweepDir,      dd::Param::SweepSync,
	                                  dd::Param::Claps,      dd::Param::Spread,      dd::Param::ClapQ,         dd::Param::ClapHighPass,
	                                  dd::Param::ClickDecay, dd::Param::WireDecay,   dd::Param::WireBuzz,      dd::Param::WireThreshold,
	                                  dd::Param::WireGate,   dd::Param::BodyGate,    dd::Param::WireContour,   dd::Param::KickHold,
	                                  dd::Param::KickDip,    dd::Param::KickDipTime, dd::Param::ClickSweep,    dd::Param::ClickSweepTime,
	                                  dd::Param::StartPhase, dd::Param::Stroke,      dd::Param::BendDir,       dd::Param::Shell,
	                                  dd::Param::Pot,        dd::Param::FmRatio,     dd::Param::FmFine,        dd::Param::FmIndex,
	                                  dd::Param::FmIndexTime, dd::Param::FmFeedback };
constexpr dd::Param kBellParams[] = { dd::Param::Bell1Level, dd::Param::Bell2Level, dd::Param::BellQ,    dd::Param::BellStart, dd::Param::BellEnd,
	                                  dd::Param::BellTime,   dd::Param::Bell2Hz,    dd::Param::Bell2Time };

const char* bodyTitle(feathers::drum::Kind kind) {
	using K = feathers::drum::Kind;
	switch (kind) {
	case K::Kick: return "BODY AND CLICK";
	case K::Snare: return "WIRES AND CLICK";
	case K::Clap: return "CLAPS";
	case K::Particle: return "GRAINS";
	case K::Friction: return "BOW";
	case K::Water: return "WATER";
	case K::Sweep: return "SWEEP";
	case K::Hand: return "STROKE AND SHELL";
	case K::FM: return "FM";
	default: return "BODY";
	}
}

} // namespace

DrumDeviceExpanded::DrumDeviceExpanded(backplane::DeviceHost& host, WidgetRegistry& registry, DeviceInstanceId id, Notifier* notifier)
    : model_(host, id) {
	picture_.setModHandles(true); // every handle whose control is a destination is a modulation target
	addChild(&picture_);
	for (size_t i = 0; i < widgets_.size(); ++i) {
		const auto p = static_cast<dd::Param>(i);
		DeviceControl& control = model_.control(p);
		const device::ParamDesc& d = dd::kParamDescs[i];
		std::unique_ptr<visage::Frame> w;
		if (p == dd::Param::Enabled) {
			continue; // THE HEADER CHIP IS THE ONLY DEVICE-ENABLE (a window body carries none of its own)
		}
		else if (p == dd::Param::Trig) {
			continue; // THE TRIG PAD below is its face
		}
		else if (isSegmented(p)) {
			// THE TRIGGER'S PLAIN FACE IS TWO-WAY (One-shot | Gate): Drone is offered only on a kind that can be held, by the three-way one beside it.
			w = std::make_unique<SegmentedControl>(control, registry, p == dd::Param::Trigger ? std::span<const char* const>(dd::kTriggerNamesNoDrone) : d.names, notifier);
			if (p == dd::Param::Trigger) {
				triggerDrone_ = std::make_unique<SegmentedControl>(control, registry, d.names, notifier);
				addChild(triggerDrone_.get());
			}
		}
		else if (p == dd::Param::Rotate || p == dd::Param::Gamma) {
			// AS AUTOMOD'S MINI TERRAIN: Gamma and Rotate are unbounded, so boxes (`GammaBox`), never knobs; one unit of rotate per drag.
			auto box = std::make_unique<GammaBox>(control, d.name);
			if (p == dd::Param::Rotate) {
				box->setDragSpan(1.0);
			}
			box->setCompact(true);
			w = std::move(box);
		}
		else if (p == dd::Param::BendDir) {
			w = std::make_unique<SwitchChip>(control, "Up"); // lit: the bend rises onto the pitch; unlit: it falls onto it
		}
		else if (p == dd::Param::SweepDir) {
			w = std::make_unique<SwitchChip>(control, "Down"); // lit: sweeping down; unlit: up
		}
		else if (isBox(p)) {
			auto box = std::make_unique<ValueBox>(control, p == dd::Param::HighPass ? "High pass" : d.shortName != nullptr ? d.shortName : d.name);
			box->setCompact(p == dd::Param::Seed || p == dd::Param::Zone || p == dd::Param::ZoneOffset || p == dd::Param::TravelX || p == dd::Param::TravelY);
			w = std::move(box);
		}
		else if (isPill(p)) {
			auto pill = std::make_unique<FaderPill>(control, d.shortName != nullptr ? d.shortName : d.name);
			if (p == dd::Param::Tune) {
				pill->setWholeSteps(true); // semitones; Shift fine
			}
			w = std::move(pill);
		}
		else {
			auto knob = std::make_unique<Knob>(control, knobCaption(p, d), notifier);
			knob->setFaceDiameter(kKnobFace);
			w = std::move(knob);
		}
		widgets_[i] = std::move(w);
	}
	// THE TERRAIN PAD over Travel X and Y (unbounded: the view follows the star, no edge), turned by Rotate as the other pads are.
	pad_ = std::make_unique<DrumDevicePad>(
	    [this](size_t index, float value) { model_.control(index == 0 ? dd::Param::TravelX : dd::Param::TravelY).setValue(static_cast<double>(value)); },
	    [this](size_t field) { return static_cast<float>(model_.control(field == 0 ? dd::Param::TravelX : dd::Param::TravelY).value()); },
	    model_.control(dd::Param::Rotate));
	pad_->context = [this]() -> const DrumPadContext& { return padContext_; };
	pad_->onHoldBegan = [this] {
		padGroup_ = historyOf(model_.control(dd::Param::TravelX));
		if (padGroup_ != nullptr) {
			padGroup_->beginGroup("Move drum");
		}
		model_.control(dd::Param::TravelX).beginGesture();
		model_.control(dd::Param::TravelY).beginGesture();
	};
	pad_->onHoldEnded = [this] {
		model_.control(dd::Param::TravelX).endGesture();
		model_.control(dd::Param::TravelY).endGesture();
		if (padGroup_ != nullptr) {
			padGroup_->endGroup();
			padGroup_ = nullptr;
		}
	};
	pad_->setTravelControls(&model_.control(dd::Param::TravelX), &model_.control(dd::Param::TravelY));
	installTooltipHover(*pad_, *pad_); // after the pad's own press handlers
	// THE HEART AND MUTATE: the likes' verbs, the warp the pad is drawn through.
	likes_ = std::make_unique<DrumLikeBar>(model_, *pad_, notifier);
	installTooltipHover(*likes_, *likes_);

	const auto at = [this](dd::Param p) { return widgets_[static_cast<size_t>(p)].get(); };
	TerrainCluster::Parts parts;
	parts.pad = pad_.get();
	parts.rotate = at(dd::Param::Rotate);
	parts.rotateHeight = static_cast<GammaBox*>(parts.rotate)->naturalHeight();
	parts.place = { at(dd::Param::Zone), at(dd::Param::ZoneOffset), at(dd::Param::Gamma) };
	parts.verbs = { { likes_.get(), DrumLikeBar::kHeartWidth + DrumLikeBar::kGap + DrumLikeBar::kMutateWidth, DrumLikeBar::kHeight },
		            { at(dd::Param::TravelX), 95.0f, ValueBox::kCompactHeight },
		            { at(dd::Param::TravelY), 95.0f, ValueBox::kCompactHeight } };
	cluster_ = std::make_unique<TerrainCluster>(std::move(parts));
	cluster_->onInset = [this](visage::Bounds inset) { pad_->setInset(inset); };
	addChild(cluster_.get());

	master_ = std::make_unique<MasterStrip>();
	master_->setSlots({ { at(dd::Param::HighPass), 100.0f, ValueBox::kHeight },
	                    { at(dd::Param::Width), kKnobW, kKnobH },
	                    { at(dd::Param::Pan), kKnobW, kKnobH },
	                    { at(dd::Param::Level), kKnobW, kKnobH } });
	addChild(master_.get());
	for (size_t i = 0; i < widgets_.size(); ++i) {
		visage::Frame* f = widgets_[i].get();
		if (f != nullptr && f->parent() == nullptr) {
			addChild(f);
		}
	}
	// THE SETTLED PITCH: typed note or Hz sets Tune, refused where there is no one pitch.
	settledControl_ = std::make_unique<SettledPitchControl>(model_.control(dd::Param::Tune), [this] { return model_.settled(); });
	readout_ = std::make_unique<PitchReadout>(*settledControl_);
	addChild(readout_.get());
	trigPad_ = std::make_unique<TrigPad>(model_.control(dd::Param::Trig), [&host, id](uint32_t& fires) { return host.trigFiresAt(id, fires); });
	addChild(trigPad_.get());
	(void)likes_->refresh();
	padContext_.settings = model_.settings();
	padContext_.likes = likes_->state();
	layOut();
}

std::string DrumDeviceExpanded::headerTitle() const {
	const auto k = static_cast<size_t>(model_.kind());
	return std::string("Drum \xc2\xb7 ") + dd::kKindLabels[std::min(k, std::size(dd::kKindLabels) - 1)];
}

void DrumDeviceExpanded::modulationBound(ModState* mod, EditHistory* history) {
	model_.setModulation(mod, history);
	for (const auto& w : widgets_) {
		if (auto* knob = dynamic_cast<Knob*>(w.get())) {
			knob->setModulation(mod, history);
		}
	}
	cluster_->setHistory(history);
}

void DrumDeviceExpanded::resized() {
	shownKind_ = feathers::drum::Kind::kCount; // lay out again at the new size
	layOut();
}

void DrumDeviceExpanded::layOut() {
	const float w = width() > 0.0f ? width() : kWidth;
	const float h = height() > 0.0f ? height() : kMinimumHeight;
	const float xMax = w - kPad;
	const feathers::drum::Kind kind = model_.kind();
	shownKind_ = kind;
	shownGate_ = model_.settings().index(dd::Param::Trigger) == 1;
	shownKeys_ = model_.settings().index(dd::Param::Keys);
	const feathers::drum::SettledPitch settled = model_.settled();
	shownSettled_ = settled.defined;
	headings_.clear();
	const auto widget = [&](dd::Param p) { return widgets_[static_cast<size_t>(p)].get(); };
	const auto show = [&](dd::Param p, bool shown) {
		visage::Frame* f = widget(p);
		if (f != nullptr && f->isVisible() != shown) {
			f->setVisible(shown);
		}
		return f;
	};
	// A SECTION'S FLOW: each listed control is seated if the Kind reads it (and hidden, not greyed, if not).
	const auto seat = [&](Flow& flow, dd::Param p, float width, float height) {
		visage::Frame* f = show(p, model_.relevant(p));
		if (model_.relevant(p)) {
			flow.place(f, width, height);
		}
	};

	// THE SELECTORS: what the drum answers and how it is struck.
	Flow selectors { kPad, xMax, kSelectorY, kSelectorH, kGap };
	seat(selectors, dd::Param::Kind, 80.0f, ValueBox::kHeight);
	seat(selectors, dd::Param::Keys, 150.0f, kPillH);
	seat(selectors, dd::Param::Note, 48.0f, ValueBox::kHeight);
	// A DRONE TAKES NO TRIGGER: hidden, not greyed, while it is on.
	const bool drone = model_.droneOn();
	trigPad_->setVisible(!drone);
	if (!drone) {
		selectors.place(trigPad_.get(), 30.0f, kPillH);
	}
	// ONE OF THE TWO TRIGGER FACES: with Drone on a kind that can hold it, else the plain two-way (the engine's `kindSustains`).
	const bool sustains = feathers::drum::kindSustains(kind);
	triggerDrone_->setVisible(sustains);
	if (sustains) {
		show(dd::Param::Trigger, false);
		selectors.place(triggerDrone_.get(), 184.0f, kPillH);
	}
	else {
		seat(selectors, dd::Param::Trigger, 120.0f, kPillH);
	}
	seat(selectors, dd::Param::Voices, 78.0f, kPillH);

	picture_.setBounds(kPad, kPictureY, w - 2.0f * kPad, kPictureHeight);
	// THE STRIKE ROW: the hit's own timing and pitch, under the picture that draws them.
	const float strikeY = kPictureY + kPictureHeight + 4.0f;
	headings_.push_back({ "HIT", kPad, strikeY + 2.0f, kHitLabelW - kGap });
	Flow strike { kPad + kHitLabelW, xMax, strikeY, kPillH, kGap };
	for (const dd::Param p : { dd::Param::Tune, dd::Param::Decay, dd::Param::Release, dd::Param::Bend, dd::Param::Delay }) {
		seat(strike, p, kStrikeW, kPillH);
	}
	seat(strike, dd::Param::Seed, kStrikeW, ValueBox::kCompactHeight);

	// THE TERRAIN AT THE LEFT, ITS TRAITS AT THE RIGHT.
	const float terrainY = strike.bottom() + 6.0f;
	cluster_->setBounds(kPad, terrainY, TerrainCluster::kWidth, TerrainCluster::kHeight);
	const float rightX = kPad + TerrainCluster::kWidth + kColumnGap;
	const float rightW = xMax - rightX;
	headings_.push_back({ "TERRAIN TRAITS", rightX, terrainY + 2.0f, rightW });
	// VELOCITY ENDS WHERE THE CLUSTER ENDS, the pitch row stands on it, and the traits share what is left above: no empty row.
	const float velocityY = terrainY + TerrainCluster::kHeight - kSectionHeadingHeight - kKnobH;
	const float pitchY = velocityY - 4.0f - kPillH;
	const float traitW = std::floor((rightW - 2.0f * 4.0f) / 3.0f);
	const auto traitCount = std::count_if(kTraitParams.begin(), kTraitParams.end(), [&](dd::Param p) { return model_.relevant(p); });
	const auto traitRows = static_cast<float>(std::max<ptrdiff_t>(1, (traitCount + 2) / 3));
	const float traitsY = terrainY + TerrainCluster::kHeaderHeight;
	const float traitH = std::floor((pitchY - 4.0f - traitsY - 2.0f * (traitRows - 1.0f)) / traitRows);
	Flow traits { rightX, rightX + rightW, traitsY, traitH, 4.0f };
	for (const dd::Param p : kTraitParams) {
		seat(traits, p, traitW, traitH);
	}
	// TERRAIN PITCH AND THE SETTLED READOUT, under the traits that move it.
	Flow pitch { rightX, rightX + rightW, pitchY, kPillH, 6.0f };
	seat(pitch, dd::Param::PitchMode, 190.0f, kPillH);
	readout_->setVisible(settled.defined);
	if (settled.defined) {
		pitch.place(readout_.get(), rightW - 190.0f - 6.0f, kPillH);
	}
	// VELOCITY: ONE ROW OF DEPTHS, velocity to each destination the hit has. Each stops at its end: nothing wraps into another mode.
	headings_.push_back({ "VELOCITY", rightX, velocityY, rightW });
	Flow velocity { rightX, rightX + rightW, velocityY + kSectionHeadingHeight, kKnobH, 0.0f };
	for (const dd::Param p : { dd::Param::VelLevel, dd::Param::VelTone, dd::Param::VelSnap, dd::Param::VelTension, dd::Param::VelocityNoise }) {
		seat(velocity, p, kVelocityW, kKnobH);
	}

	// THE KIND'S OWN GROUP at the left, Drive (and a snare's bells) at the right.
	const float groupsY = terrainY + TerrainCluster::kHeight + 4.0f;
	Flow body { kPad, kPad + TerrainCluster::kWidth, groupsY + kSectionHeadingHeight, kKnobH, 0.0f };
	for (const dd::Param p : kBodyParams) {
		switch (p) {
		case dd::Param::WireContour: seat(body, p, 150.0f, kPillH); break;
		case dd::Param::SweepSync: seat(body, p, 100.0f, ValueBox::kHeight); break;
		case dd::Param::Stroke: seat(body, p, 90.0f, ValueBox::kHeight); break;
		case dd::Param::Claps:
		case dd::Param::FmRatio: seat(body, p, kKnobW, ValueBox::kHeight); break;
		case dd::Param::SweepDir:
		case dd::Param::BendDir: seat(body, p, 56.0f, kPillH); break;
		default: seat(body, p, kKnobW, kKnobH); break;
		}
	}
	if (body.used) {
		headings_.push_back({ bodyTitle(kind), kPad, groupsY, TerrainCluster::kWidth });
	}
	headings_.push_back({ "DRIVE", rightX, groupsY, rightW });
	Flow drive { rightX, rightX + rightW, groupsY + kSectionHeadingHeight, kKnobH, 0.0f };
	seat(drive, dd::Param::Drive, kKnobW, kKnobH);
	seat(drive, dd::Param::DriveTone, kKnobW, kKnobH);
	drive.x += 8.0f;
	seat(drive, dd::Param::DriveCurve, 110.0f, ValueBox::kHeight);
	// A SNARE'S BELLS: eight amounts four across, and Link (one choice for the group) on the heading's line.
	const float bellY = drive.bottom();
	const float bellW = std::floor((rightW - 3.0f * 4.0f) / 4.0f);
	Flow bells { rightX, rightX + rightW, bellY + kSectionHeadingHeight, kPillH, 4.0f };
	for (const dd::Param p : kBellParams) {
		seat(bells, p, bellW, kPillH);
	}
	visage::Frame* link = show(dd::Param::BellLink, model_.relevant(dd::Param::BellLink));
	if (bells.used) {
		headings_.push_back({ "BELLS", rightX, bellY, rightW - kLinkW - kGap });
		link->setBounds(rightX + rightW - kLinkW, bellY, kLinkW, kSectionHeadingHeight - 1.0f);
	}
	// THE MASTER STRIP, along the bottom. A device shows only what it has; a hidden slot leaves its place.
	for (const dd::Param p : { dd::Param::HighPass, dd::Param::Width, dd::Param::Pan, dd::Param::Level }) {
		(void)show(p, model_.relevant(p));
	}
	master_->setBounds(0.0f, h - MasterStrip::kHeight, w, MasterStrip::kHeight);
	redraw();
}

bool DrumDeviceExpanded::updateContent() {
	follow();
	const feathers::drum::Kind kind = model_.kind();
	const bool gate = model_.settings().index(dd::Param::Trigger) == 1;
	const bool settled = model_.settled().defined;
	const int keys = model_.settings().index(dd::Param::Keys);
	bool moved = false;
	const bool trigStale = trigPad_ != nullptr && trigPad_->isVisible() == model_.droneOn(); // the Trig button follows the Drone mode
	if (kind != shownKind_ || gate != shownGate_ || settled != shownSettled_ || keys != shownKeys_ || trigStale) {
		layOut();
		moved = true;
	}
	return moved;
}

void DrumDeviceExpanded::follow() {
	model_.refreshTooltips();
	// THE WINDOW'S PICTURE CARRIES FEW HANDLES: Tune, Sweep, Decay, Level, Click, and a Snare's wires and bell or a Clap's spread and band.
	// Every one left off has its own control below.
	HitPicture::Controls handles = model_.handles();
	handles.drive = handles.driveTone = handles.startPhase = handles.hold = handles.dip = handles.dipTime = nullptr;
	handles.bellStart = handles.bell2 = handles.bell2Time = nullptr;
	picture_.show(model_.kind(), model_.laws(), model_.decaySeconds(), model_.levelDb(), handles);
	// EACH TRAIT MARKS WHAT THE TERRAIN ITSELF SAYS HERE.
	const feathers::drum::Fields raw = dd::rawFieldsOf(model_.settings());
	const std::array<float, kTraitParams.size()> terrain { raw.pitch, raw.length, raw.sweep, raw.tone, raw.noise, raw.snap, raw.metal };
	for (size_t i = 0; i < terrain.size(); ++i) {
		static_cast<FaderPill*>(widgets_[static_cast<size_t>(kTraitParams[i])].get())->setTerrain(terrain[i]);
	}
	(void)likes_->refresh();
	padContext_.settings = model_.settings();
	padContext_.likes = likes_->state();
	readout_->refresh(drum_pitch::readoutText(model_.settled()));
	cluster_->refresh();
}

void DrumDeviceExpanded::draw(visage::Canvas& canvas) {
	canvas.setColor(kSurface);
	canvas.fill(0.0f, 0.0f, width(), height());
	for (const Heading& heading : headings_) {
		drawSectionHeading(canvas, heading.title, heading.x, heading.y, heading.width);
	}
}

} // namespace feathers::ui
