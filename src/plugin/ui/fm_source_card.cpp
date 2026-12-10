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

#include "device/utf8_path.h"
#include "fx/wavetable/wavetable_user.h"

#include <algorithm>
#include <cmath>
#include <string_view>

namespace feathers::ui {

namespace fsrc = fx::fmsource;

namespace {
namespace wt = fx::wavetable;
constexpr std::array<fsrc::Param, 4> kPitch { fsrc::Param::PitchOct, fsrc::Param::PitchSemi, fsrc::Param::Coarse, fsrc::Param::Fine };
constexpr std::array<wt::Param, 4> kTablePitch { wt::Param::PitchOct, wt::Param::PitchSemi, wt::Param::Coarse, wt::Param::Fine };
constexpr std::array<const char*, 4> kPitchLabels { "Oct", "Semi", "Coarse", "Fine" };

/// A STAND-IN for a control whose key does not exist yet, drawn as the control will look (a value cell, a chip or a knob), so a layout can be looked at before it is built. Test-only: nothing in the editor makes one.
constexpr uint32_t kScopeInner = 0xff10080f;
class MockCell : public visage::Frame {
public:
	enum class Look { Box, Chip, Knob };
	MockCell(Look look, std::string label, std::string value) : look_(look), label_(std::move(label)), value_(std::move(value)) {}
	void draw(visage::Canvas& canvas) override {
		const float w = width(), h = height();
		if (look_ == Look::Knob) {
			const float d = FmSourceCard::kKnobDiameter;
			canvas.setColor(withAlpha(kMuted, 0.5f));
			canvas.circle((w - d) * 0.5f, 0.0f, d);
			canvas.setColor(kScopeInner);
			canvas.circle((w - d) * 0.5f + 2.0f, 2.0f, d - 4.0f);
			canvas.setColor(kAccent);
			canvas.fill(w * 0.5f - 1.0f, 2.0f, 2.0f, d * 0.35f);
			canvas.setColor(kMuted);
			canvas.text(label_, font(kKnobLabelSize), visage::Font::kCenter, 0.0f, d + 2.0f, w, 12.0f);
			canvas.setColor(kInk);
			canvas.text(value_, font(kKnobReadoutSize), visage::Font::kCenter, 0.0f, d + 13.0f, w, 12.0f);
			return;
		}
		canvas.setColor(look_ == Look::Chip ? kSurface : withAlpha(kSurface, 0.6f));
		canvas.roundedRectangle(0.0f, 0.0f, w, h, 4.0f);
		canvas.setColor(withAlpha(kMuted, 0.4f));
		canvas.roundedRectangleBorder(0.0f, 0.0f, w, h, 4.0f, 1.0f);
		if (look_ == Look::Chip) {
			canvas.setColor(kInk);
			canvas.text(label_, font(kKnobReadoutSize), visage::Font::kCenter, 0.0f, 0.0f, w, h);
		}
		else {
			canvas.setColor(kMuted);
			canvas.text(label_, font(kKnobLabelSize), visage::Font::kCenter, 0.0f, 2.0f, w, 10.0f);
			canvas.setColor(kInk);
			canvas.text(value_, font(kKnobReadoutSize), visage::Font::kCenter, 0.0f, 12.0f, w, h - 12.0f);
		}
	}

private:
	Look look_;
	std::string label_, value_;
};
} // namespace

/// TEST ONLY: the proposed layout of the Wavetable card with stand-ins for what has no key yet (Num, Den, Remove fundamental, Frame normalize, and the stack row), for a capture.
void FmSourceCard::mockForTest() {
	if (mock_) {
		return;
	}
	mock_ = true;
	const auto make = [&](MockCell::Look look, const char* label, const char* value) {
		mocks_.push_back(std::make_unique<MockCell>(look, label, value));
		addChild(mocks_.back().get());
	};
	if (ratio_[0] == nullptr) {
		make(MockCell::Look::Box, "Num", "1");
		make(MockCell::Look::Box, "Den", "1");
	}
	if (remove_ == nullptr) {
		make(MockCell::Look::Chip, "Remove fund.", "");
	}
	if (normalize_ == nullptr) {
		make(MockCell::Look::Chip, "Normalize", "");
	}
	if (stack_[0] == nullptr) {
		make(MockCell::Look::Knob, "Stack", "1");
		make(MockCell::Look::Knob, "Detune", "+0.0 cents");
		make(MockCell::Look::Knob, "Spread", "0.0 %");
		mockKnobs_ = 3;
	}
	layOut();
}

FmSourceCard::FmSourceCard(backplane::DeviceHost& host, WidgetRegistry& registry, DeviceInstanceId id, Notifier* notifier)
    : host_(host), device_(id), notifier_(notifier) {
	const device::Descriptor* held = host.descriptorOf(id);
	wavetable_ = held != nullptr && device::sameTag(held->traits.tag, wt::kTraits.tag);
	desc_ = wavetable_ ? &wt::kDescriptor : &fsrc::kDescriptor;
	enabledAt_ = static_cast<size_t>(desc_->traits.enableControl);
	// THE TABLE'S OWN CONTROLS, found by key (the Oscillator's kind 3 and the Wavetable device carry the same four): the table, Position, and the two switches.
	for (size_t p = 0; p < desc_->params.size(); ++p) {
		const std::string key = desc_->params[p].key;
		const std::string prefix = wavetable_ ? "wt_" : "fmsrc_";
		if (key == prefix + "table") {
			tableAt_ = p;
		}
		else if (key == prefix + "position") {
			positionAt_ = p;
		}
		else if (key == prefix + "remove_fund") {
			removeAt_ = p;
		}
	}
	levelAt_ = wavetable_ ? static_cast<size_t>(wt::Param::Level) : static_cast<size_t>(fsrc::Param::Level);
	warpAt_ = wavetable_ ? static_cast<size_t>(wt::Param::Warp1Type) : static_cast<size_t>(fsrc::Param::Warp1Type);
	for (size_t i = 0; i < pitchAt_.size(); ++i) {
		pitchAt_[i] = wavetable_ ? static_cast<size_t>(kTablePitch[i]) : static_cast<size_t>(kPitch[i]);
	}
	controls_.resize(desc_->params.size());
	// THE BOX AT THE TOP says what is read: the Oscillator's kind, or the wavetable's table.
	kind_ = std::make_unique<ValueBox>(controlAt(wavetable_ ? static_cast<size_t>(wt::Param::Table) : static_cast<size_t>(fsrc::Param::Kind)), "");
	kind_->setCompact(true);
	addChild(kind_.get());
	for (size_t i = 0; i < pitchAt_.size(); ++i) {
		pitch_[i] = std::make_unique<ValueBox>(controlAt(pitchAt_[i]), kPitchLabels[i]);
		addChild(pitch_[i].get());
	}
	const auto makeKnob = [&](size_t at, const char* caption) {
		auto knob = std::make_unique<Knob>(controlAt(at), caption, notifier_);
		knob->setFaceDiameter(kKnobDiameter);
		addChild(knob.get());
		return knob;
	};
	// THE HARMONIC RATIO, where the device has its keys: two integer boxes under the pitch row.
	for (size_t i = 0; i < ratioAt_.size(); ++i) {
		const char* key = wavetable_ ? (i == 0 ? "wt_ratio_num" : "wt_ratio_den") : (i == 0 ? "fmsrc_ratio_num" : "fmsrc_ratio_den");
		for (size_t p = 0; p < desc_->params.size(); ++p) {
			if (std::string_view(desc_->params[p].key) == key) {
				ratioAt_[i] = p;
			}
		}
	}
	if (ratioAt_[0] != npos && ratioAt_[1] != npos) {
		static constexpr std::array<const char*, 2> kRatioLabels { "Num", "Den" };
		for (size_t i = 0; i < ratio_.size(); ++i) {
			ratio_[i] = std::make_unique<ValueBox>(controlAt(ratioAt_[i]), kRatioLabels[i]);
			addChild(ratio_[i].get());
		}
	}
	// THE STACK AND THE FRAME NORMALIZE, where the device has their keys, found by key as the ratio is.
	const auto indexOfKey = [&](const std::string& key) {
		for (size_t p = 0; p < desc_->params.size(); ++p) {
			if (std::string_view(desc_->params[p].key) == key) {
				return p;
			}
		}
		return npos;
	};
	const std::string prefix = wavetable_ ? "wt_" : "fmsrc_";
	polyAt_ = indexOfKey(prefix + "poly");
	if (wavetable_) {
		polyAt_ = static_cast<size_t>(wt::Param::Poly);
	}
	static constexpr std::array<const char*, 3> kStackKeys { "stack_count", "stack_detune", "stack_spread" };
	static constexpr std::array<const char*, 3> kStackLabels { "Stack", "Detune", "Spread" };
	for (size_t i = 0; i < stackAt_.size(); ++i) {
		stackAt_[i] = indexOfKey(prefix + kStackKeys[i]);
	}
	if (stackAt_[0] != npos && stackAt_[1] != npos && stackAt_[2] != npos) {
		for (size_t i = 0; i < stack_.size(); ++i) {
			stack_[i] = std::make_unique<ValueBox>(controlAt(stackAt_[i]), kStackLabels[i]);
			addChild(stack_[i].get());
		}
	}
	level_ = makeKnob(levelAt_, "Level");
	if (wavetable_) {
		tablePicture_ = std::make_unique<FmTablePicture>(controlAt(static_cast<size_t>(wt::Param::Table)), controlAt(static_cast<size_t>(wt::Param::Position)), notifier_, [this]() -> std::shared_ptr<const TableSet> {
			void* storage = tableStorage();
			return storage != nullptr ? wt::importedSetHeld(storage) : nullptr;
		});
		addChild(tablePicture_.get());
		import_ = std::make_unique<FmImportChip>([this] { chooseTable(); });
		addChild(import_.get());
		poly_ = std::make_unique<SwitchChip>(controlAt(static_cast<size_t>(wt::Param::Poly)), "Poly");
		addChild(poly_.get());
		remove_ = std::make_unique<SwitchChip>(controlAt(static_cast<size_t>(wt::Param::RemoveFund)), "Remove fund.");
		addChild(remove_.get());
		normAt_ = indexOfKey("wt_frame_norm");
		if (normAt_ != npos) {
			normalize_ = std::make_unique<SwitchChip>(controlAt(normAt_), "Normalize");
			addChild(normalize_.get());
		}
		phase_ = makeKnob(static_cast<size_t>(wt::Param::Position), "Position"); // beside Level, where the Oscillator's Phase stands
	}
	else {
		picture_ = std::make_unique<FmWavePicture>(std::array<device::Modulatable*, 4> { &control(fsrc::Param::Sine), &control(fsrc::Param::Triangle), &control(fsrc::Param::Saw), &control(fsrc::Param::Square) }, notifier_);
		addChild(picture_.get());
		phase_ = makeKnob(static_cast<size_t>(fsrc::Param::Phase), "Phase");
		color_ = makeKnob(static_cast<size_t>(fsrc::Param::Color), "Color");
		octave_ = std::make_unique<SegmentedControl>(control(fsrc::Param::Octave), registry, std::span<const char* const>(fsrc::kOctaveNames), notifier_);
		addChild(octave_.get());
		// THE WAVETABLE KIND (kind 3): a Table box beside Kind, the surface, the Import chip, Position beside Level, and the two switches. Hidden in the other kinds.
		table_ = std::make_unique<ValueBox>(controlAt(tableAt_), "");
		table_->setCompact(true);
		addChild(table_.get());
		tablePicture_ = std::make_unique<FmTablePicture>(controlAt(tableAt_), controlAt(positionAt_), notifier_, [this]() -> std::shared_ptr<const TableSet> {
			void* storage = tableStorage();
			return storage != nullptr ? wt::importedSetHeld(storage) : nullptr;
		});
		addChild(tablePicture_.get());
		import_ = std::make_unique<FmImportChip>([this] { chooseTable(); });
		addChild(import_.get());
		remove_ = std::make_unique<SwitchChip>(controlAt(removeAt_), "Remove fund.");
		addChild(remove_.get());
		normAt_ = indexOfKey("fmsrc_frame_norm");
		normalize_ = std::make_unique<SwitchChip>(controlAt(normAt_), "Normalize");
		addChild(normalize_.get());
		position_ = makeKnob(positionAt_, "Position");
	}
	for (size_t w = 0; w < fsrc::kWarpSlots; ++w) {
		const size_t at = warpAt_ + 4 * w;
		warpBox_[w] = std::make_unique<FmWarpBox>(controlAt(at), controlAt(at + 2), notifier_);
		addChild(warpBox_[w].get());
		warpAmount_[w] = makeKnob(at + 1, "Amount");
	}

	// THE HEAD'S OCCUPANTS — `BalanceCard`'s, word for word.
	onMouseDown() = [this](const visage::MouseEvent& e) {
		noteCardPress(e);
		if (slotMenuAt(e.position)) {
			pressSlotMenu();
		}
		else if (const auto nowOn = enablePressAt(e.position)) {
			if (notifier_ != nullptr) {
				notifier_->say(std::string(desc_->traits.name) + (*nowOn ? " on" : " off"));
			}
		}
	};
}

namespace {

/// A WARP'S AMOUNT, whose tooltip says what its place adds: why it is greyed, or what the modulation is.
class WarpAmountControl : public DeviceControl {
public:
	WarpAmountControl(backplane::DeviceHost& host, DeviceInstanceId device, const device::Descriptor& desc, size_t control, ModState* mod, EditHistory* history, const std::string& says)
	    : DeviceControl(host, device, desc, control, mod, history), says_(says) {}
	[[nodiscard]] const char* tooltipOverride() const override { return says_.empty() ? nullptr : says_.c_str(); }

private:
	const std::string& says_;
};

/// WHY LANE `from` CANNOT BE A SOURCE, as something to do about it.
std::string refusalOf(const FmLaneSend& send, int from) {
	const std::string lane = std::string("lane ") + static_cast<char>('A' + from);
	switch (send.state) {
	case FmLaneSend::State::NothingThere: return lane + " has nothing that makes sound";
	case FmLaneSend::State::OscillatorOff: return "turn the " + send.device + " in " + lane + " on to use it as a source";
	case FmLaneSend::State::NotPerNote:
		return send.hasPoly ? "turn Poly on for " + send.device + " in " + lane + " to use it as a source"
		                    : send.device + " in " + lane + " cannot send: it does not run per note";
	case FmLaneSend::State::Latent: return send.device + " in " + lane + " cannot send: it delays its sound";
	case FmLaneSend::State::Sends: break;
	}
	return {};
}

} // namespace

DeviceControl& FmSourceCard::controlAt(size_t i) const {
	if (controls_[i] == nullptr) {
		const bool first = i == warpAt_ + 1;
		// THREE CONTROLS SAY MORE IN THIS PLACE than their declaration: the two warp Amounts, and a wavetable's Position.
		const std::string* says = first ? &amountSays_[0] : i == warpAt_ + 5 ? &amountSays_[1] : i == positionAt_ ? &positionSays_ : nullptr;
		controls_[i] = says != nullptr ? std::make_unique<WarpAmountControl>(host_, device_, *desc_, i, mod_, history_, *says)
		                               : std::make_unique<DeviceControl>(host_, device_, *desc_, i, mod_, history_);
	}
	return *controls_[i];
}

device::Modulatable* FmSourceCard::enableModulatable() { return &controlAt(enabledAt_); }

bool FmSourceCard::headEnabled() const { return controlAt(enabledAt_).value() >= 0.5; }

int FmSourceCard::kindNow() const {
	if (wavetable_) {
		return 3; // the Wavetable device is laid out as the Oscillator's Wavetable kind
	}
	return std::clamp(static_cast<int>(std::lround(host_.fieldAt(device_, static_cast<size_t>(fsrc::Param::Kind)))), 0, 3);
}

void FmSourceCard::setModulation(ModState* mod, EditHistory* history) {
	mod_ = mod;
	history_ = history;
	for (std::unique_ptr<Knob>* knob : { &level_, &phase_, &color_, &position_, &warpAmount_[0], &warpAmount_[1] }) {
		if (*knob != nullptr) {
			(*knob)->setModulation(mod, history);
		}
	}
	for (size_t i = 0; i < desc_->params.size(); ++i) {
		controlAt(i).setModulation(mod, history);
	}
}

float FmSourceCard::openHeight(int kind, float picture, float ratioRow) {
	const float head = kSlotHeadHeight + 4.0f + kKindHeight + kRowGap;
	switch (kind) {
	case 1: return head + kCellHeight + kPad; // Noise: Color, Level
	case 2: return head + kCellHeight + kRowGap + kSwitchHeight + kPad; // Sub: Level and the octave switch
	default: return head + picture + kRowGap + 2.0f * kBoxHeight + kBoxGap + ratioRow + kRowGap + kCellHeight + kPad;
	}
}
float FmSourceCard::laneHeightAt(float) const {
	if (folded()) {
		return foldedHeight();
	}
	if (lane_ < 0) {
		return openHeight(kindNow(), pictureHeight(), ratioRowHeight());
	}
	// In a lane: the warp column, and under it the pitch row of a Basic Shapes.
	return std::max(openHeight(kindNow(), pictureHeight(), ratioRowHeight()), warpColumnHeight() + (kindNow() == 0 || kindNow() == 3 ? kBoxHeight + kPad + ratioRowHeight() : 0.0f));
}

float FmSourceCard::laneExtent(float cross) const {
	if (folded()) {
		return kCardHeadHeight;
	}
	// OUT OF AN FM LANE (in the rack) the card has no warp column, and the Stack, ratio and pitch rows need a pitch row of four boxes that each show their caption and value: a little wider than the unit, so the card's rows stand one above another within `kCardUnitHeight`.
	if (lane_ < 0 && laneAxis() == LaneAxis::Horizontal) {
		return std::max(FxCard::laneExtent(cross), kRackWidth);
	}
	return FxCard::laneExtent(cross) + (lane_ >= 0 && laneAxis() == LaneAxis::Horizontal ? kWarpWidth : 0.0f);
}

void FmSourceCard::setPlace(int lane, const FmLaneSends& sends) {
	if (lane == lane_ && sends == sends_) {
		return;
	}
	lane_ = lane;
	sends_ = sends;
	layOut();
	redraw();
}

std::array<fmwarp::Prepared, fsrc::kWarpSlots> FmSourceCard::pictureWarps() const {
	std::array<fmwarp::Prepared, fsrc::kWarpSlots> out {};
	for (size_t w = 0; lane_ >= 0 && w < fsrc::kWarpSlots; ++w) { // outside an FM lane there are no warps
		const auto at = warpAt_ + 4 * w;
		const int type = std::clamp(static_cast<int>(std::lround(host_.fieldAt(device_, at))), 0, fsrc::kWarpTypeCount - 1);
		out[w] = fmwarp::prepare(fsrc::kWarpTypes[type].phase, host_.fieldAt(device_, at + 1), host_.fieldAt(device_, at + 3));
	}
	return out;
}

uint32_t FmSourceCard::warpSignature() const {
	uint32_t out = static_cast<uint32_t>(kindNow()) + 1u;
	for (size_t w = 0; w < fsrc::kWarpSlots; ++w) {
		const auto at = warpAt_ + 4 * w;
		out = out * 31u + static_cast<uint32_t>(std::lround(host_.fieldAt(device_, at)));
		out = out * 31u + static_cast<uint32_t>(std::lround(host_.fieldAt(device_, at + 2)));
	}
	return out;
}

void FmSourceCard::layOutWarps(bool open) {
	const bool shown = open && lane_ >= 0;
	const int kind = kindNow();
	const float x = bodyLeft() + std::max(0.0f, bodyWidth() - kWarpWidth);
	const float width = std::max(0.0f, std::min(kWarpWidth, bodyWidth()) - kPad);
	float y = bodyTopEdge() + kTopPad;
	laidWarps_ = warpSignature();
	for (size_t w = 0; w < fsrc::kWarpSlots; ++w) {
		const auto at = warpAt_ + 4 * w;
		const int type = std::clamp(static_cast<int>(std::lround(host_.fieldAt(device_, at))), 0, fsrc::kWarpTypeCount - 1);
		const int input = static_cast<int>(std::lround(host_.fieldAt(device_, at + 2)));
		warpBox_[w]->setPlace(lane_, kind != 1);
		warpBox_[w]->setBounds(x, y, width, kKindHeight);
		warpBox_[w]->setVisible(shown);
		y += kKindHeight + 4.0f;
		// AN AMOUNT IS LIVE ONLY WHERE THE ENGINE HEARS IT: a type, a later lane that can send, and not PM into a Noise (which has no phase).
		const int from = lane_ >= 0 ? fsrc::warpSourceLane({ type, 0.0f, input, 0.0f }, static_cast<size_t>(lane_)) : -1;
		const FmLaneSend* send = type != 0 && from >= 0 ? &sends_[static_cast<size_t>(from)] : nullptr;
		const bool bends = fsrc::kWarpTypes[type].route == fsrc::WarpRoute::Phase;
		if (bends) {
			send = nullptr; // a phase warp hears no lane
		}
		amountLive_[w] = bends ? lane_ >= 0 && kind != 1
		                       : send != nullptr && send->state == FmLaneSend::State::Sends && !(kind == 1 && fsrc::kWarpTypes[type].route == fsrc::WarpRoute::Pm);
		// WHAT ITS TOOLTIP ADDS. First, because a short tooltip stops at the first full stop.
		amountSays_[w].clear();
		if (send != nullptr && send->state != FmLaneSend::State::Sends) {
			amountSays_[w] = refusalOf(*send, from);
		}
		else if (send != nullptr && send->before) {
			amountSays_[w] = "Modulation is taken from " + send->device + ", before the lane's effects. " + desc_->params[at + 1].tooltip;
		}
		warpAmount_[w]->setBounds(x, y, width, kCellHeight);
		warpAmount_[w]->setVisible(shown);
		warpAmount_[w]->setEnabled(amountLive_[w]);
		y += kCellHeight + kRowGap;
	}
}

void FmSourceCard::resized() { layOut(); }
void FmSourceCard::foldedChanged() { layOut(); }

void FmSourceCard::layOut() {
	const bool open = !folded();
	const int kind = kindNow();
	laidOutKind_ = kind;
	const float left = bodyLeft() + kPad;
	const float width = std::max(0.0f, bodyWidth() - 2.0f * kPad - (lane_ >= 0 ? kWarpWidth - kPad : 0.0f));
	layOutWarps(open);
	// UNDER A HEAD ONLY WHERE THERE IS ONE: in a row of cards the head is down the side, and the content starts at the top.
	float y = bodyTopEdge() + kTopPad;
	// `setBounds` unconditionally (CLAUDE.md's DPI rule).
	const bool table = kind == 3;
	// THE TOP ROW: the device's table box and Poly chip beside Import, or the Oscillator's Kind, its Table box (kind 3 only) and Import.
	const float chip = wavetable_ ? FmImportChip::kWidth + kPolyWidth + 2.0f * kBoxGap : table ? FmImportChip::kWidth + kBoxGap : 0.0f;
	if (table_ != nullptr && table) {
		const float room = std::max(0.0f, width - chip - kBoxGap);
		const float kindWidth = std::floor(room * 0.45f);
		kind_->setBounds(left, y, kindWidth, kKindHeight);
		table_->setBounds(left + kindWidth + kBoxGap, y, std::max(0.0f, room - kindWidth), kKindHeight);
	}
	else {
		kind_->setBounds(left, y, std::max(0.0f, width - chip), kKindHeight);
		if (table_ != nullptr) {
			table_->setBounds(left, y, 0.0f, kKindHeight);
		}
	}
	kind_->setVisible(open);
	if (table_ != nullptr) {
		table_->setVisible(open && table);
	}
	if (import_ != nullptr) {
		import_->setBounds(left + width - FmImportChip::kWidth, y, FmImportChip::kWidth, kKindHeight);
		import_->setVisible(open && table);
		if (poly_ != nullptr) {
			poly_->setBounds(left + width - FmImportChip::kWidth - kBoxGap - kPolyWidth, y, kPolyWidth, kKindHeight);
			poly_->setVisible(open);
		}
	}
	y += kKindHeight + kRowGap;
	const float cell = width / 2.0f;
	const auto place = [&](Knob& knob, int column, float rowY, bool show) {
		knob.setBounds(left + cell * static_cast<float>(column), rowY, cell, kCellHeight);
		knob.setVisible(open && show);
	};
	const bool basic = kind == 0 || table; // the kinds with a picture and a pitch row
	visage::Frame& picture = table ? static_cast<visage::Frame&>(*tablePicture_) : *picture_;
	if (picture_ != nullptr) {
		picture_->setVisible(open && kind == 0);
	}
	if (tablePicture_ != nullptr) {
		tablePicture_->setVisible(open && table);
	}
	// THE SECOND KNOB BESIDE LEVEL: the Oscillator's Phase, or in the table kind its Position (the Wavetable device's own Position knob stands where Phase does).
	if (position_ != nullptr) {
		position_->setVisible(false);
	}
	if (table && position_ != nullptr) {
		phase_->setVisible(false);
	}
	Knob& second = table && position_ != nullptr ? *position_ : *phase_;
	for (std::unique_ptr<ValueBox>& box : pitch_) {
		box->setVisible(open && basic);
	}
	for (std::unique_ptr<ValueBox>& box : ratio_) {
		if (box != nullptr) {
			box->setVisible(open && basic);
		}
	}
	if (remove_ != nullptr) {
		remove_->setVisible(open && table);
	}
	if (normalize_ != nullptr) {
		normalize_->setVisible(open && table);
	}
	for (std::unique_ptr<ValueBox>& k : stack_) {
		if (k != nullptr) {
			k->setVisible(open && basic);
		}
	}
	if (!wavetable_) {
		octave_->setVisible(open && kind == 2);
		color_->setVisible(false);
	}
	// THE CONTROL ROWS UNDER THE PITCH from `rowY`: one row of four cells (the ratio's boxes, Remove fundamental, Frame Normalize, then any stand-ins), and under it the stack's three knobs.
	const auto placeRows = [&](float rowLeft, float rowY, float full) {
		const float q = std::floor((full - 3.0f * kBoxGap) / 4.0f);
		size_t cell = 0;
		const auto put = [&](visage::Frame& f) {
			f.setBounds(rowLeft + static_cast<float>(cell) * (q + kBoxGap), rowY, q, kBoxHeight);
			f.setVisible(open);
			++cell;
		};
		for (std::unique_ptr<ValueBox>& box : ratio_) {
			if (box != nullptr) {
				put(*box);
			}
		}
		if (remove_ != nullptr && table) {
			put(*remove_);
		}
		if (normalize_ != nullptr && table) {
			put(*normalize_);
		}
		for (size_t m = 0; m + mockKnobs_ < mocks_.size(); ++m) {
			put(*mocks_[m]);
		}
		const float stackY = rowY + (chipRowPresent() ? kBoxHeight + kBoxGap : 0.0f);
		const float third = std::floor((full - 2.0f * kBoxGap) / 3.0f);
		for (size_t i = 0; i < 3; ++i) {
			visage::Frame* f = stack_[i] != nullptr ? static_cast<visage::Frame*>(stack_[i].get()) : mockKnobs_ > 0 ? mocks_[mocks_.size() - mockKnobs_ + i].get() : nullptr;
			if (f != nullptr) {
				f->setBounds(rowLeft + static_cast<float>(i) * (third + kBoxGap), stackY, third, kBoxHeight);
				f->setVisible(open);
			}
		}
	};
	if (basic) {
		picture.setBounds(left, y, width, pictureHeight());
		y += pictureHeight() + kRowGap;
		// THE PITCH IS ONE ROW OF FOUR (Oct, Semi, Coarse, Fine) wherever a box of it can show its value; in an FM lane the row spans the card, under both columns. A narrower card (no warp column) makes it two rows of two.
		const float rowWidth = lane_ >= 0 ? std::max(0.0f, bodyWidth() - 2.0f * kPad) : width;
		const float quarter = std::floor((rowWidth - 3.0f * kBoxGap) / 4.0f);
		const bool oneRow = quarter >= kMinPitchBox;
		if (oneRow) {
			place(*level_, 0, y, true);
			place(second, 1, y, true);
			const float row = std::max(y + kCellHeight + kRowGap, lane_ >= 0 ? warpColumnHeight() - kSlotHeadHeight + bodyTopEdge() : 0.0f);
			for (size_t i = 0; i < pitch_.size(); ++i) {
				pitch_[i]->setBounds(left + static_cast<float>(i) * (quarter + kBoxGap), row, quarter, kBoxHeight);
			}
			placeRows(left, row + kBoxHeight + kBoxGap, rowWidth);
		}
		else {
			const float each = std::floor((width - kBoxGap) / 2.0f);
			for (size_t i = 0; i < pitch_.size(); ++i) {
				pitch_[i]->setBounds(left + static_cast<float>(i % 2) * (each + kBoxGap), y + static_cast<float>(i / 2) * (kBoxHeight + kBoxGap), each, kBoxHeight);
			}
			y += 2.0f * kBoxHeight + kBoxGap + kRowGap;
			placeRows(left, y, width);
			y += ratioRowHeight();
			place(*level_, 0, y, true);
			place(second, 1, y, true);
		}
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
	// A STEREO LEVEL NEEDS TWO VOICE ROWS: only an oscillator in a lane that plays per note has them.
	if (polyAt_ != npos) {
		const bool ears = lane_ >= 0 && controlAt(polyAt_).value() >= 0.5;
		controlAt(levelAt_).setStereoAllowed(ears);
		// THE SAME GATE FOR EVERY STEREO DESTINATION OF THE OSCILLATOR (the shape handles, the Wavetable's Position, both warp Amounts): an ear each needs two voice rows.
		if (positionAt_ != npos) {
			controlAt(positionAt_).setStereoAllowed(ears);
		}
		if (!wavetable_) {
			for (const fsrc::Param p : { fsrc::Param::Sine, fsrc::Param::Triangle, fsrc::Param::Saw, fsrc::Param::Square }) {
				controlAt(static_cast<size_t>(p)).setStereoAllowed(ears);
			}
		}
		// A WARP'S AMOUNT HAS TWO EARS ONLY AS A SHAPING WARP (a phase or edge warp, rendered once an ear); a routed type (PM, AM, RM) takes ONE depth for both ears, so the gate also asks the slot's type.
		for (size_t w = 0; w < fsrc::kWarpSlots; ++w) {
			const int type = static_cast<int>(controlAt(warpAt_ + 4 * w).value());
			const bool shaping = type > 0 && type < fsrc::kWarpTypeCount && fsrc::kWarpTypes[type].route == fsrc::WarpRoute::Phase;
			controlAt(warpAt_ + 4 * w + 1).setStereoAllowed(ears && shaping);
		}
	}
	// THE STACK IS PLAYED ONLY PER NOTE: with Poly off the voice plays one part, so the three knobs grey and say so.
	if (stack_[0] != nullptr && polyAt_ != npos) {
		const bool perNote = controlAt(polyAt_).value() >= 0.5;
		for (size_t i = 0; i < stack_.size(); ++i) {
			stack_[i]->setEnabled(perNote);
			stack_[i]->setDisabledReason("The stack is played per note: turn Poly on to use it.");
		}
	}
	if (kindNow() != laidOutKind_ || warpSignature() != laidWarps_) {
		layOut();
		changed = true;
	}
	if (kindNow() == 3) {
		tellTable();
		tablePicture_->setWarps(pictureWarps());
		{
			std::array<::feathers::wavetable::CycleWarp, 2> cycle {};
			for (size_t w = 0; lane_ >= 0 && w < fsrc::kWarpSlots; ++w) {
				const auto at = warpAt_ + 4 * w;
				const int type = std::clamp(static_cast<int>(std::lround(host_.fieldAt(device_, at))), 0, fsrc::kWarpTypeCount - 1);
				cycle[w] = { fsrc::kWarpTypes[type].phase, host_.fieldAt(device_, at + 1), host_.fieldAt(device_, at + 3) };
			}
			tablePicture_->setCycleWarps(cycle);
		}
		tablePicture_->setSwitches(controlAt(removeAt_).value() >= 0.5, normAt_ != npos && controlAt(normAt_).value() >= 0.5);
		changed = tablePicture_->refresh() || changed;
	}
	else if (picture_ != nullptr) {
		picture_->setWarps(pictureWarps());
		changed = picture_->refresh() || changed;
	}
	if (changed) {
		redraw();
	}
	return changed;
}

void FmSourceCard::tellTable() {
	const int table = static_cast<int>(std::lround(controlAt(tableAt_).value()));
	void* storage = tableStorage();
	std::string empty, why;
	positionSays_.clear();
	if (table == fsrc::kImportedTable && (storage == nullptr || !wt::hasImported(storage))) {
		empty = "No table imported";
		why = storage != nullptr ? wt::unavailableReason(storage) : std::string("No table has been imported.");
		positionSays_ = why;
	}
	else if (storage != nullptr) {
		positionSays_ = wt::positionReason(storage, table);
	}
	const bool movable = positionSays_.empty();
	positionKnob()->setEnabled(movable);
	tablePicture_->setState(std::move(empty), std::move(why), movable);
	import_->setAvailable(storage != nullptr && FileDialog::available());
}

bool FmSourceCard::importTable(const std::string& path) {
	void* storage = tableStorage();
	if (storage == nullptr) {
		return false;
	}
	const wt::ImportResult result = wt::importFile(storage, path.c_str());
	if (!result.ok) {
		if (notifier_ != nullptr) {
			notifier_->say(result.message);
		}
		return false;
	}
	host_.bodyEdited(device_);
	DeviceControl& table = controlAt(tableAt_);
	table.beginGesture();
	table.setValue(static_cast<double>(fsrc::kImportedTable));
	table.endGesture();
	if (notifier_ != nullptr) {
		const std::string took = std::string("Imported ") + wt::importedName(storage) + ": " + std::to_string(result.frames) + (result.frames == 1 ? " frame" : " frames");
		notifier_->say(result.message.empty() ? took : took + ". " + result.message);
	}
	(void)updateContent();
	redraw();
	return true;
}

void FmSourceCard::chooseTable() {
	FileDialogOptions o;
	o.mode = FileDialogOptions::Mode::OpenFile;
	o.title = "Import wavetable";
	o.filters = { { "WAV", { "wav" } } };
	o.parent = nativeWindowOf(this);
	(void)dialog_.open(o, [this](const FileDialogResult& r) {
		if (r.chosen()) {
			(void)importTable(feathers::utf8Of(r.path));
		}
		else if (r.status == FileDialogResult::Status::Failed && notifier_ != nullptr) {
			notifier_->say(r.error);
		}
	});
}

void FmSourceCard::drawHeadExtras(visage::Canvas& canvas) { drawSlotMenu(canvas, kMuted); }

void FmSourceCard::drawContent(visage::Canvas&) {}

std::vector<fsrc::Param> FmSourceCard::addressedParamsForTest() const {
	return { fsrc::Param::Enabled, fsrc::Param::Kind, fsrc::Param::Sine, fsrc::Param::Triangle, fsrc::Param::Saw, fsrc::Param::Square, fsrc::Param::PitchOct, fsrc::Param::PitchSemi,
		     fsrc::Param::Coarse, fsrc::Param::Fine, fsrc::Param::Level, fsrc::Param::Phase, fsrc::Param::Color, fsrc::Param::Octave, fsrc::Param::Warp1Type, fsrc::Param::Warp1Amount, fsrc::Param::Warp1In, fsrc::Param::Warp2Type, fsrc::Param::Warp2Amount, fsrc::Param::Warp2In, fsrc::Param::RatioNum, fsrc::Param::RatioDen, fsrc::Param::StackCount, fsrc::Param::StackDetune, fsrc::Param::StackSpread, fsrc::Param::Table, fsrc::Param::Position, fsrc::Param::RemoveFund, fsrc::Param::FrameNorm };
}

visage::Frame* FmSourceCard::frameOfForTest(size_t index) const {
	const auto drives = [&](const std::unique_ptr<Knob>& k) { return k != nullptr && index < controls_.size() && k->control() == controls_[index].get(); };
	for (size_t i = 0; i < pitchAt_.size(); ++i) {
		if (pitchAt_[i] == index) {
			return pitch_[i].get();
		}
	}
	if (index == tableAt_) {
		return wavetable_ ? kind_.get() : table_.get();
	}
	for (size_t i = 0; i < ratioAt_.size(); ++i) {
		if (ratioAt_[i] == index && ratio_[i] != nullptr) {
			return ratio_[i].get();
		}
	}
	if (wavetable_ && index == static_cast<size_t>(wt::Param::Poly)) {
		return poly_.get();
	}
	if (index == removeAt_) {
		return remove_.get();
	}
	for (size_t i = 0; i < stackAt_.size(); ++i) {
		if (stackAt_[i] == index && stack_[i] != nullptr) {
			return stack_[i].get();
		}
	}
	if (normAt_ != npos && index == normAt_) {
		return normalize_.get();
	}
	for (size_t w = 0; w < fsrc::kWarpSlots; ++w) {
		if (index == warpAt_ + 4 * w || index == warpAt_ + 4 * w + 2) {
			return warpBox_[w].get();
		}
	}
	for (const std::unique_ptr<Knob>* k : { &level_, &phase_, &color_, &position_, &warpAmount_[0], &warpAmount_[1] }) {
		if (drives(*k)) {
			return k->get();
		}
	}
	return nullptr;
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
	case fsrc::Param::Table: return table_.get();
	case fsrc::Param::Position: return position_.get();
	case fsrc::Param::RemoveFund: return remove_.get();
	case fsrc::Param::FrameNorm: return normalize_.get();
	case fsrc::Param::RatioNum: return ratio_[0].get();
	case fsrc::Param::RatioDen: return ratio_[1].get();
	case fsrc::Param::StackCount: return stack_[0].get();
	case fsrc::Param::StackDetune: return stack_[1].get();
	case fsrc::Param::StackSpread: return stack_[2].get();
	case fsrc::Param::Warp1Type:
	case fsrc::Param::Warp1In: return warpBox_[0].get();
	case fsrc::Param::Warp1Amount: return warpAmount_[0].get();
	case fsrc::Param::Warp2Type:
	case fsrc::Param::Warp2In: return warpBox_[1].get();
	case fsrc::Param::Warp2Amount: return warpAmount_[1].get();
	default: return nullptr;
	}
}

} // namespace feathers::ui