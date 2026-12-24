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
#include "visage_windowing/windowing.h"

#include "plugin/ui/theme.h"

#include "device/utf8_path.h"
#include "fx/sampler/sample_file.h"
#include "fx/wavetable/wavetable_user.h"
#include "plugin/ui/document_portal.h"
#include "plugin/ui/sampler_card.h"
#include "plugin/ui/fm_joined_cell.h"

#include <algorithm>
#include <cmath>
#include <string_view>

namespace feathers::ui {

namespace fsrc = fx::fmsource;

namespace {
namespace wt = fx::wavetable;
constexpr std::array<fsrc::Param, 4> kPitch { fsrc::Param::PitchOct, fsrc::Param::PitchSemi, fsrc::Param::Coarse, fsrc::Param::Fine };
constexpr std::array<const char*, 4> kPitchLabels { "Oct", "Semi", "Coarse", "Fine" };
constexpr int kSampleKind = static_cast<int>(fsrc::Kind::Sample);

} // namespace

FmSourceCard::FmSourceCard(backplane::DeviceHost& host, WidgetRegistry& registry, DeviceInstanceId id, Notifier* notifier)
    : host_(host), device_(id), notifier_(notifier) {
	desc_ = &fsrc::kDescriptor;
	enabledAt_ = static_cast<size_t>(desc_->traits.enableControl);
	// THE WAVETABLE KIND'S OWN CONTROLS, found by key: the table, Position, and the two switches.
	for (size_t p = 0; p < desc_->params.size(); ++p) {
		const std::string key = desc_->params[p].key;
		const std::string prefix = "fmsrc_";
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
	levelAt_ = static_cast<size_t>(fsrc::Param::Level);
	warpAt_ = static_cast<size_t>(fsrc::Param::Warp1Type);
	for (size_t i = 0; i < pitchAt_.size(); ++i) {
		pitchAt_[i] = static_cast<size_t>(kPitch[i]);
	}
	controls_.resize(desc_->params.size());
	// THE BOX AT THE TOP says what the oscillator is: its kind.
	kind_ = std::make_unique<ValueBox>(controlAt(static_cast<size_t>(fsrc::Param::Kind)), "");
	kind_->setCompact(true);
	addChild(kind_.get());
	for (size_t i = 0; i < pitchAt_.size(); ++i) {
		pitch_[i] = std::make_unique<ValueBox>(controlAt(pitchAt_[i]), kPitchLabels[i]);
		pitch_[i]->setCompact(true);
	}
	// THE PITCH IN TWO OUTLINED CELLS, as the ratio and the stack are: [Oct | Semi] and [Coarse | Fine]. One outline rule for every box of the card.
	for (size_t c = 0; c < pitchCell_.size(); ++c) {
		pitchCell_[c] = std::make_unique<FmJoinedCell>(FmJoinedCell::Look::Dividers);
		pitchCell_[c]->add(*pitch_[2 * c]);
		pitchCell_[c]->add(*pitch_[2 * c + 1]);
		addChild(pitchCell_[c].get());
	}
	const auto makeKnob = [&](size_t at, const char* caption) {
		auto knob = std::make_unique<Knob>(controlAt(at), caption, notifier_);
		knob->setFaceDiameter(kKnobDiameter);
		addChild(knob.get());
		return knob;
	};
	// THE HARMONIC RATIO, where the device has its keys: two integer boxes under the pitch row.
	for (size_t i = 0; i < ratioAt_.size(); ++i) {
		const char* key = i == 0 ? "fmsrc_ratio_num" : "fmsrc_ratio_den";
		for (size_t p = 0; p < desc_->params.size(); ++p) {
			if (std::string_view(desc_->params[p].key) == key) {
				ratioAt_[i] = p;
			}
		}
	}
	if (ratioAt_[0] != npos && ratioAt_[1] != npos) {
		// ONE CELL "n : d": two integer fields (drag or typed entry, 1 to 32), no captions (the tooltips name them).
		ratioCell_ = std::make_unique<FmJoinedCell>(FmJoinedCell::Look::Colon);
		for (size_t i = 0; i < ratio_.size(); ++i) {
			ratio_[i] = std::make_unique<ValueBox>(controlAt(ratioAt_[i]), "");
			ratio_[i]->setCompact(true);
			ratioCell_->add(*ratio_[i]);
		}
		addChild(ratioCell_.get());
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
	const std::string prefix = "fmsrc_";
	polyAt_ = indexOfKey(prefix + "poly");
	static constexpr std::array<const char*, 3> kStackKeys { "stack_count", "stack_detune", "stack_spread" };
	static constexpr std::array<const char*, 3> kStackLabels { "Stack", "Detune", "Spread" };
	for (size_t i = 0; i < stackAt_.size(); ++i) {
		stackAt_[i] = indexOfKey(prefix + kStackKeys[i]);
	}
	if (stackAt_[0] != npos && stackAt_[1] != npos && stackAt_[2] != npos) {
		stackCell_ = std::make_unique<FmJoinedCell>(FmJoinedCell::Look::Dividers);
		for (size_t i = 0; i < stack_.size(); ++i) {
			stack_[i] = std::make_unique<ValueBox>(controlAt(stackAt_[i]), kStackLabels[i]);
			stack_[i]->setCompact(true);
			stackCell_->add(*stack_[i]);
		}
		addChild(stackCell_.get());
	}
	level_ = makeKnob(levelAt_, "Level");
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
	remove_ = std::make_unique<SwitchChip>(controlAt(removeAt_), "No fund."); // the full name is the tooltip's
	addChild(remove_.get());
	normAt_ = indexOfKey("fmsrc_frame_norm");
	normalize_ = std::make_unique<SwitchChip>(controlAt(normAt_), "Normalize");
	addChild(normalize_.get());
	position_ = makeKnob(positionAt_, "Position");
	// THE SAMPLE KIND (kind 4): the Load chip beside Kind, the file's name under it, Start and End beside Level, the root key and Loop on the chip row. Hidden in the other kinds.
	smpRootAt_ = indexOfKey(prefix + "smp_root");
	smpStartAt_ = indexOfKey(prefix + "smp_start");
	smpEndAt_ = indexOfKey(prefix + "smp_end");
	smpLoopAt_ = indexOfKey(prefix + "smp_loop");
	if (smpRootAt_ != npos && smpStartAt_ != npos && smpEndAt_ != npos && smpLoopAt_ != npos) {
		samplePicture_ = std::make_unique<FmSamplePicture>(
		    [this] {
			    const void* s = tableStorage();
			    return s != nullptr ? fsrc::samplePeaks(s) : std::vector<float> {};
		    },
		    controlAt(smpStartAt_), controlAt(smpEndAt_), controlAt(smpLoopAt_), [this](const std::string& path) { loadDroppedSample(path); });
		addChild(samplePicture_.get());
		portal::installHostPathMapper();
		// THE PLOT: the file, Start and End, and the loop's two handles (shares of the live Start .. End) while Loop is on; a drop or a click away from the handles is the file road.
		SampleStrip::Roads roads;
		roads.peaks = [this] {
			const void* s = tableStorage();
			return s != nullptr ? fsrc::samplePeaks(s) : std::vector<float> {};
		};
		roads.label = [] { return std::string(); }; // the file's name is a frame of the card's, drawn over the wave
		roads.labelOverWave = true;
		roads.endAfterStart = true;
		// THE FADES AS RAMPS AND THE PLOT ZOOMED: the controls the dots edit, the file's length (a fade's width is its time over it), and the span's own peaks.
		roads.fadeIn = &control(fsrc::Param::SampleFadeIn);
		roads.fadeOut = &control(fsrc::Param::SampleFadeOut);
		roads.crossfade = &control(fsrc::Param::SampleCrossfade);
		roads.seconds = [this] {
			const void* s = tableStorage();
			return s != nullptr ? fsrc::sampleSeconds(s) : 0.0;
		};
		roads.peaksIn = [this](double lo, double hi, int columns) {
			const void* s = tableStorage();
			return s != nullptr ? fsrc::samplePeaksSpan(s, lo, hi, columns) : std::vector<float> {};
		};
		roads.serial = [this] {
			const void* s = tableStorage();
			return s != nullptr ? fsrc::sampleSerial(s) : uint64_t { 0 };
		};
		roads.zoomable = true;
		roads.offset = &control(fsrc::Param::SampleOffset);
		roads.shiftOf = [](double start, double end, double offset) { return fsrc::sampleOffsetShift(start, end, offset); };
		roads.paintOverlay = [this](visage::Canvas& canvas) {
			if (sampleLineFrame_ == nullptr || load_ == nullptr || sampleStrip_ == nullptr || !sampleLineFrame_->isVisible()) {
				return;
			}
			// AT WHOLE NATIVE PIXELS: the offset from the plot's origin is a fraction of a pixel at a scale like 1.75, and text drawn there is soft; the frames each had a pixel-aligned origin of their own.
			const float scale = std::max(1.0f, static_cast<float>(sampleStrip_->dpiScale()));
			const auto snap = [scale](float v) { return std::round(v * scale) / scale; };
			sampleLineFrame_->paintAt(canvas, snap(sampleLineFrame_->x() - sampleStrip_->x()), snap(sampleLineFrame_->y() - sampleStrip_->y()));
			load_->paintAt(canvas, snap(load_->x() - sampleStrip_->x()), snap(load_->y() - sampleStrip_->y()));
		};
		roads.hint = [this] { return load_ != nullptr ? std::string(load_->tooltipAt(visage::Point {})) : std::string(); };
		roads.load = [this](const std::string& path) { loadDroppedSample(path); };
		roads.open = [this] { chooseSample(); };
		roads.loopOfRegion = true;
		roads.pointsNeedFile = true;
		roads.seam = [this] {
			const int loop = static_cast<int>(std::lround(control(fsrc::Param::SampleLoop).value()));
			return loop == 1 ? control(fsrc::Param::SampleCrossfade).value() : 0.0; // a Forward loop's seam; Ping-pong has none
		};
		sampleStrip_ = std::make_unique<SampleStrip>(std::move(roads), control(fsrc::Param::SampleStart), control(fsrc::Param::SampleEnd), control(fsrc::Param::SampleLoopStart),
		                                             control(fsrc::Param::SampleLoopEnd), control(fsrc::Param::SampleLoop));
		addChild(sampleStrip_.get());
		// THE FILE'S NAME AND LOAD, drawn OVER THE PLOT (added after it, so they paint on it) and TRANSPARENT TO THE MOUSE: a press anywhere on the plot is the plot's, so a marker under either is still grabbed
		// (`SampleStrip::markerAt` goes by x alone) and a click that catches no marker opens the file dialog, which is what Load does.
		load_ = std::make_unique<FmSampleChip>([this] { chooseSample(); });
		load_->setIgnoresMouseEvents(true, false);
		load_->setPaintedByPlot(true);
		addChild(load_.get());
		sampleLineFrame_ = std::make_unique<FmSampleLine>([this](const std::string& path) { loadDroppedSample(path); }); // the picker's own road
		sampleLineFrame_->setIgnoresMouseEvents(true, false);
		sampleLineFrame_->setPaintedByPlot(true);
		addChild(sampleLineFrame_.get());
		const auto box = [this](fsrc::Param p, const char* label) {
			auto b = std::make_unique<ValueBox>(control(p), label);
			b->setCompact(true);
			addChild(b.get());
			return b;
		};
		// SHORT CAPTIONS, so the quarter-width boxes hold caption and value whole in a rack's row (the tooltip and the caption's own hover name each in full).
		sampleStart_ = box(fsrc::Param::SampleStart, "S");
		sampleLoopStart_ = box(fsrc::Param::SampleLoopStart, "LS");
		sampleLoopEnd_ = box(fsrc::Param::SampleLoopEnd, "LE");
		sampleEnd_ = box(fsrc::Param::SampleEnd, "E");
		sampleFadeIn_ = box(fsrc::Param::SampleFadeIn, "FI");
		sampleXfade_ = box(fsrc::Param::SampleCrossfade, "XF");
		sampleFadeOut_ = box(fsrc::Param::SampleFadeOut, "FO");
		sampleSpeed_ = box(fsrc::Param::SampleSpeed, "Speed");
		sampleKeyFollow_ = box(fsrc::Param::SampleKeyFollow, "Key");
		samplePlay_ = std::make_unique<SwitchChip>(control(fsrc::Param::SamplePlay), "One-shot"); // two states: lit is One-shot, dark is Gated
		addChild(samplePlay_.get());
		sampleReverse_ = std::make_unique<SwitchChip>(control(fsrc::Param::SampleReverse), "Reverse");
		addChild(sampleReverse_.get());
		sampleRoot_ = std::make_unique<ValueBox>(controlAt(smpRootAt_), "Root");
		sampleRoot_->setCompact(true);
		addChild(sampleRoot_.get());
		sampleLoop_ = std::make_unique<ValueBox>(controlAt(smpLoopAt_), "Loop");
		sampleLoop_->setCompact(true);
		addChild(sampleLoop_.get());
		sampleStyle_ = std::make_unique<SegmentedControl>(control(fsrc::Param::SamplePlayStyle), registry, std::span<const char* const>(fsrc::kSamplePlayStyleNames), notifier_);
		addChild(sampleStyle_.get());
	}
	if (polyAt_ != npos) {
		poly_ = std::make_unique<SwitchChip>(controlAt(polyAt_), "Poly");
		addChild(poly_.get());
	}
	for (size_t w = 0; w < fsrc::kWarpSlots; ++w) {
		const size_t at = warpAt_ + 4 * w;
		warpBox_[w] = std::make_unique<FmWarpBox>(controlAt(at), controlAt(at + 2), notifier_);
		warpAmount_[w] = std::make_unique<Knob>(controlAt(at + 1), "Amt", notifier_); // the cell is narrow; the tooltip names it whole
		// THE VARIATION, a compact box in the cell for the warps that read one (fold bias, clip knee, hard sync reset phase, sync window length): shown by the slot's type, a modulation target like the Amount.
		warpVar_[w] = std::make_unique<ValueBox>(controlAt(at + 3), "Var");
		warpVar_[w]->setCompact(true);
		warpCell_[w] = std::make_unique<FmWarpCell>(*warpBox_[w], *warpVar_[w], *warpAmount_[w]);
		addChild(warpCell_[w].get());
	}

	// A SCALE CHANGE MOVES NOTHING LOGICAL: the card lays itself out again (every `setBounds` in `layOut` is unconditional), so every frame takes its native size at the new scale.
	onDpiChange() += [this] { layOut(); };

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
		const std::string* says = first ? &amountSays_[0] : i == warpAt_ + 5 ? &amountSays_[1] : i == warpAt_ + 3 ? &varSays_[0] : i == warpAt_ + 7 ? &varSays_[1] : i == positionAt_ ? &positionSays_ : nullptr;
		controls_[i] = says != nullptr ? std::make_unique<WarpAmountControl>(host_, device_, *desc_, i, mod_, history_, *says)
		                               : std::make_unique<DeviceControl>(host_, device_, *desc_, i, mod_, history_);
	}
	return *controls_[i];
}

device::Modulatable* FmSourceCard::enableModulatable() { return &controlAt(enabledAt_); }

bool FmSourceCard::headEnabled() const { return controlAt(enabledAt_).value() >= 0.5; }

int FmSourceCard::kindNow() const {
	return std::clamp(static_cast<int>(std::lround(host_.fieldAt(device_, static_cast<size_t>(fsrc::Param::Kind)))), 0, static_cast<int>(fsrc::Kind::kCount) - 1);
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

float FmSourceCard::laneHeightAt(float) const {
	if (folded()) {
		// A FOLDED SAMPLE CARD STILL SHOWS ITS SAMPLE: a mini wave under the head.
		return foldedHeight() + (kindNow() == kSampleKind && samplePicture_ != nullptr ? kMiniWaveHeight + kMiniWaveGap : 0.0f);
	}
	return openHeightFor(kindNow()); // one form everywhere: the warps stand under the controls
}

float FmSourceCard::laneExtent(float cross) const {
	if (folded()) {
		return kCardHeadHeight;
	}
	// OUT OF AN FM LANE (in the rack) the warps stand under the controls, so the card is as wide as its rows of three compact cells need and as tall as the unit.
	if (laneAxis() == LaneAxis::Horizontal) {
		return std::max(FxCard::laneExtent(cross), kRackWidth);
	}
	return FxCard::laneExtent(cross);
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
	for (size_t w = 0; w < fsrc::kWarpSlots; ++w) { // a shaping warp bends the read in the rack too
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

void FmSourceCard::layOutWarps(bool open, float rackY) {
	const int kind = kindNow();
	const bool inLane = lane_ >= 0; // only for what the warps can hear: a routed type needs a later lane
	const float rackX = bodyLeft() + kPad;
	const float rackW = std::max(0.0f, bodyWidth() - 2.0f * kPad);
	float y = rackY;
	laidWarps_ = warpSignature();
	for (size_t w = 0; w < fsrc::kWarpSlots; ++w) {
		const auto at = warpAt_ + 4 * w;
		const int type = std::clamp(static_cast<int>(std::lround(host_.fieldAt(device_, at))), 0, fsrc::kWarpTypeCount - 1);
		const int input = static_cast<int>(std::lround(host_.fieldAt(device_, at + 2)));
		warpBox_[w]->setPlace(lane_, kind != 1, kind != kSampleKind); // a Sample's read is no cycle to bend: its box offers the routes alone
		// THE VARIATION IS SHOWN WHERE THE SLOT'S WARP READS ONE, and says what it does for that warp (a hidden control, not a greyed one: which types read it is the engine's).
		const char* help = fsrc::warpVariationHelp(type);
		varSays_[w] = help != nullptr ? std::string(help) + " " + desc_->params[at + 3].tooltip : std::string();
		// ON A SAMPLE A PHASE WARP IS INERT AND DRAWN OFF: its Variation is not drawn, nor, while the box reads Off, the Amount (hidden, not greyed).
		const bool drawnOff = type == 0 || (kind == kSampleKind && fsrc::kWarpTypes[type].route == fsrc::WarpRoute::Phase);
		warpCell_[w]->setVariationShown(help != nullptr && !drawnOff);
		warpAmount_[w]->setVisible(!(kind == kSampleKind && drawnOff));
		warpCell_[w]->setBounds(rackX, y, rackW, kWarpCellHeight);
		warpCell_[w]->setVisible(open);
		y += kWarpCellHeight + kBoxGap;
		// AN AMOUNT IS LIVE ONLY WHERE THE ENGINE HEARS IT: a shaping warp bends the oscillator's own read, in a lane or in the rack, and only where there is a phase (not a Noise); a routed one needs a later lane that can send, and not PM into a Noise.
		const int from = inLane ? fsrc::warpSourceLane({ type, 0.0f, input, 0.0f }, static_cast<size_t>(lane_)) : -1;
		const FmLaneSend* send = type != 0 && from >= 0 ? &sends_[static_cast<size_t>(from)] : nullptr;
		const bool bends = fsrc::kWarpTypes[type].route == fsrc::WarpRoute::Phase;
		if (bends) {
			send = nullptr; // a phase warp hears no lane
		}
		amountLive_[w] = bends ? kind != 1 && kind != kSampleKind // a phase warp bends a cycle: Noise has none, and a Sample's read is not one
		                       : send != nullptr && send->state == FmLaneSend::State::Sends && !(kind == 1 && fsrc::kWarpTypes[type].route == fsrc::WarpRoute::Pm);
		// WHAT ITS TOOLTIP ADDS. First, because a short tooltip stops at the first full stop.
		amountSays_[w].clear();
		if (type == 0) {
			amountSays_[w] = std::string("Pick a warp type for this slot to use its Amount. ") + desc_->params[at + 1].tooltip; // first, because a short tooltip stops at the first full stop
		}
		else if (send != nullptr && send->state != FmLaneSend::State::Sends) {
			amountSays_[w] = refusalOf(*send, from);
		}
		else if (send != nullptr && send->before) {
			amountSays_[w] = "Modulation is taken from " + send->device + ", before the lane's effects. " + desc_->params[at + 1].tooltip;
		}
		warpAmount_[w]->setEnabled(amountLive_[w]);
	}
}

void FmSourceCard::resized() { layOut(); }

void FmSourceCard::placeSampleBoxes() {
	if (sampleStrip_ == nullptr || !sampleStrip_->isVisible()) {
		return;
	}
	// EACH BOX UNDER ITS HANDLE'S X, its width the row's equal share, clamped in order so none overlaps another or leaves the plot's span (a forward pass pushes right, a backward
	// pass pulls left). The fades' row stands under the points they belong to: Fade In under Start, the Crossfade under the loop's end (its seam), Fade Out under End.
	const visage::Bounds plot = sampleStrip_->bounds();
	const float left = plot.x();
	const float right = plot.x() + plot.width();
	const auto place = [&](std::initializer_list<std::pair<ValueBox*, int>> boxes, float y) {
		const float n = static_cast<float>(boxes.size());
		const float w = std::floor((plot.width() - 3.0f * kBoxGap) / 4.0f); // a quarter of the row whatever the row's count: the fades' boxes as wide as the points'
		std::vector<float> xs;
		for (const auto& [b, marker] : boxes) {
			(void)b;
			xs.push_back(left + sampleStrip_->xOf(sampleStrip_->markerFraction(marker)) - 0.5f * w);
		}
		float lo = left;
		for (float& x : xs) {
			x = std::max(x, lo);
			lo = x + w + kBoxGap;
		}
		float hi = right - w;
		for (size_t i = xs.size(); i-- > 0;) {
			xs[i] = std::min(xs[i], hi);
			hi = xs[i] - w - kBoxGap;
		}
		size_t i = 0;
		for (const auto& [b, marker] : boxes) {
			(void)marker;
			b->setBounds(xs[i++], y, w, kBoxHeight);
		}
		(void)n;
	};
	place({ { sampleStart_.get(), 0 }, { sampleLoopStart_.get(), 2 }, { sampleLoopEnd_.get(), 3 }, { sampleEnd_.get(), 1 } }, sampleRowsY_);
	place({ { sampleFadeIn_.get(), 0 }, { sampleXfade_.get(), 3 }, { sampleFadeOut_.get(), 1 } }, sampleRowsY_ + kBoxHeight + kRowGap);
}
void FmSourceCard::foldedChanged() { layOut(); }


float FmSourceCard::openHeightFor(int kind) const {
	const bool surface = kind == 0 || kind == 3;
	float h = bodyTopEdge() + kTopPad + kKindHeight + kRowGap;
	if (surface) {
		h += pictureHeight() + kRowGap;
	}
	h += kCellHeight; // the knobs, and the chips beside them
	if (surface) {
		h += kRowGap + 3.0f * kBoxHeight + 2.0f * kBoxGap; // [Oct | Semi | n : d], [Coarse | Fine], [Stack | Detune | Spread]
	}
	else if (kind == 2) {
		h += kRowGap + kSwitchHeight; // the octave switch
	}
	else if (kind == kSampleKind) {
		h += samplePlotHeight() + kRowGap;                          // the plot
		h += 2.0f * (kBoxHeight + kRowGap);                         // [Start | Loop Start | Loop End | End], [Fade In | Crossfade | Fade Out]
		h += kRowGap + kBoxHeight;                                  // [Root | Loop | Poly]
		h += kRowGap + 3.0f * kBoxHeight + 2.0f * kBoxGap;          // [Oct | Semi | n : d], [Coarse | Fine], [Stack | Detune | Spread]
	}
	{
		h += kRowGap + static_cast<float>(fsrc::kWarpSlots) * kWarpCellHeight + static_cast<float>(fsrc::kWarpSlots - 1) * kBoxGap; // the warps, under the controls
	}
	return h + kBottomPad;
}

void FmSourceCard::layOut() {
	const bool open = !folded();
	const int kind = kindNow();
	laidOutKind_ = kind;
	const bool table = kind == 3;
	const bool sample = kind == kSampleKind && load_ != nullptr;
	const bool surface = kind == 0 || table; // the kinds with a picture and a pitch
	const float left = bodyLeft() + kPad;
	const float width = std::max(0.0f, bodyWidth() - 2.0f * kPad);
	// UNDER A HEAD ONLY WHERE THERE IS ONE: in a row of cards the head is down the side, and the content starts at the top.
	float y = bodyTopEdge() + kTopPad;
	// `setBounds` unconditionally (CLAUDE.md's DPI rule).
	// THE TOP ROW: Kind, or in the Wavetable kind Kind, its Table box and Import.
	const float chip = table ? FmImportChip::kWidth + kBoxGap : 0.0f;
	if (table) {
		const float room = std::max(0.0f, width - chip - kBoxGap);
		const float kindWidth = std::min(std::floor(room * 0.45f), 64.0f); // "Wavetable" and its caret; the table's names are the longer
		kind_->setBounds(left, y, kindWidth, kKindHeight);
		table_->setBounds(left + kindWidth + kBoxGap, y, std::max(0.0f, room - kindWidth), kKindHeight);
	}
	else if (sample) {
		// THE SAMPLE'S KIND ROW: [Kind | Keyed Fixed Raw]. The play style is a mode of this kind, so it stands beside the Kind box that made it the Sample kind; the file's name and Load are
		// drawn over the plot below (`placeSampleOverlay`).
		const float kindWidth = std::min(std::floor(width * 0.28f), 56.0f);
		kind_->setBounds(left, y, kindWidth, kKindHeight);
		table_->setBounds(left, y, 0.0f, kKindHeight);
		if (sampleStyle_ != nullptr) {
			sampleStyle_->setBounds(left + kindWidth + kBoxGap, y, std::max(0.0f, width - kindWidth - kBoxGap), kKindHeight);
		}
	}
	else {
		kind_->setBounds(left, y, width, kKindHeight);
		table_->setBounds(left, y, 0.0f, kKindHeight);
	}
	kind_->setVisible(open);
	table_->setVisible(open && table);
	import_->setBounds(left + width - FmImportChip::kWidth, y, FmImportChip::kWidth, kKindHeight);
	import_->setVisible(open && table);
	y += kKindHeight + kRowGap;
	picture_->setBounds(left, y, width, pictureHeight());
	tablePicture_->setBounds(left, y, width, pictureHeight());
	picture_->setVisible(open && kind == 0);
	tablePicture_->setVisible(open && table);
	if (surface) {
		y += pictureHeight() + kRowGap;
	}
	// THE PLOT: the file with its four handles, the file's name and Load drawn over it (`placeSampleOverlay`); under it the four points' boxes, then the three fades' (each a modulation target: a handle is not one).
	if (samplePicture_ != nullptr) {
		// THE FOLDED CARD'S MINI WAVE, under the head (the open card has the plot); every state shows a picture.
		samplePicture_->setBounds(left, foldedHeight() + 0.5f * kMiniWaveGap, width, kMiniWaveHeight);
		samplePicture_->setVisible(!open && sample);
	}
	if (sampleStrip_ != nullptr) {
		sampleStrip_->setBounds(left, y, width, samplePlotHeight());
		sampleStrip_->setVisible(open && sample);
		placeSampleOverlay();
		if (sample) {
			y += samplePlotHeight() + kRowGap;
		}
		const auto row = [&](std::initializer_list<ValueBox*> boxes) {
			const float n = static_cast<float>(boxes.size());
			const float each = std::floor((width - (n - 1.0f) * kBoxGap) / n);
			float x = left;
			for (ValueBox* b : boxes) {
				b->setBounds(x, y, each, kBoxHeight);
				b->setVisible(open && sample);
				x += each + kBoxGap;
			}
			if (sample) {
				y += kBoxHeight + kRowGap;
			}
		};
		sampleRowsY_ = y;
		row({ sampleStart_.get(), sampleLoopStart_.get(), sampleLoopEnd_.get(), sampleEnd_.get() });
		row({ sampleFadeIn_.get(), sampleXfade_.get(), sampleFadeOut_.get() });
		placeSampleBoxes();
	}
	// THE KNOB ROW: three columns. Level and the kind's second knob, then the chips stacked (Remove fundamental and Normalize for the table, and Poly for every kind).
	const float third = width / 3.0f;
	const auto place = [&](Knob& knob, int column, bool show) {
		knob.setBounds(left + third * static_cast<float>(column), y, third, kCellHeight);
		knob.setVisible(open && show);
	};
	place(*level_, kind == 1 ? 1 : 0, true);
	place(*phase_, 1, kind == 0);
	place(*position_, 1, table);
	place(*color_, 0, kind == 1);
	if (sampleSpeed_ != nullptr) {
		// A SAMPLE'S READ AND PLAY beside Level: Speed over Key Follow, then Play over Reverse, each a compact row's height, the pair centred in the knob's column.
		const float top0 = y + std::max(0.0f, std::floor((kCellHeight - 2.0f * kBoxHeight - kBoxGap) * 0.5f));
		const auto stack = [&](visage::Frame& top, visage::Frame& bottom, int column) {
			const float x = left + third * static_cast<float>(column) + 2.0f;
			top.setBounds(x, top0, third - 4.0f, kBoxHeight);
			bottom.setBounds(x, top0 + kBoxHeight + kBoxGap, third - 4.0f, kBoxHeight);
			top.setVisible(open && sample);
			bottom.setVisible(open && sample);
		};
		stack(*sampleSpeed_, *sampleKeyFollow_, 1);
		stack(*samplePlay_, *sampleReverse_, 2);
	}
	{
		std::vector<visage::Frame*> chips;
		if (table) {
			chips = { remove_.get(), normalize_.get() };
		}
		if (poly_ != nullptr && !sample) { // a Sample's Poly sits on its own row, beside Root and Loop
			chips.push_back(poly_.get());
		}
		for (visage::Frame* f : { static_cast<visage::Frame*>(remove_.get()), static_cast<visage::Frame*>(normalize_.get()), static_cast<visage::Frame*>(poly_.get()) }) {
			if (f != nullptr) {
				f->setVisible(false);
			}
		}
		const float stackH = static_cast<float>(chips.size()) * kChipHeight + static_cast<float>(std::max<size_t>(chips.size(), 1) - 1) * kBoxGap;
		float cy = y + std::max(0.0f, (kCellHeight - stackH) * 0.5f);
		for (visage::Frame* f : chips) {
			f->setBounds(left + 2.0f * third + 2.0f, cy, third - 2.0f, kChipHeight);
			f->setVisible(open);
			cy += kChipHeight + kBoxGap;
		}
	}
	y += kCellHeight + kRowGap;
	// THE SAMPLE'S ROW: [Root | Loop | Poly].
	if (sampleRoot_ != nullptr) {
		sampleRoot_->setVisible(open && sample);
		sampleLoop_->setVisible(open && sample);
		if (sample) {
			// LOOP THE WIDEST: its longest value ("Ping-pong") beside its caption.
			const float root = std::floor((width - 2.0f * kBoxGap) * 0.28f);
			const float loop = std::floor((width - 2.0f * kBoxGap) * 0.44f);
			sampleRoot_->setBounds(left, y, root, kBoxHeight);
			sampleLoop_->setBounds(left + root + kBoxGap, y, loop, kBoxHeight);
			if (poly_ != nullptr) {
				poly_->setBounds(left + root + loop + 2.0f * kBoxGap, y, width - root - loop - 2.0f * kBoxGap, kBoxHeight);
				poly_->setVisible(open);
			}
			y += kBoxHeight + kRowGap;
		}
	}
	// THE PITCH, THE RATIO AND THE STACK: three rows of compact cells (a Sample has them all: its parts read the file at their own detuned speeds).
	for (std::unique_ptr<FmJoinedCell>& cell : pitchCell_) {
		cell->setVisible(open && (surface || sample));
	}
	if (ratioCell_ != nullptr) {
		ratioCell_->setVisible(open && (surface || sample));
	}
	if (stackCell_ != nullptr) {
		stackCell_->setVisible(open && (surface || sample));
	}
	octave_->setVisible(open && kind == 2);
	if (sampleStyle_ != nullptr) {
		sampleStyle_->setVisible(open && sample);
	}
	if (surface) {
		const float each = std::floor((width - 2.0f * kBoxGap) / 3.0f);
		pitchCell_[0]->setBounds(left, y, 2.0f * each + kBoxGap, kBoxHeight);
		if (ratioCell_ != nullptr) {
			ratioCell_->setBounds(left + 2.0f * (each + kBoxGap), y, width - 2.0f * (each + kBoxGap), kBoxHeight);
		}
		y += kBoxHeight + kBoxGap;
		pitchCell_[1]->setBounds(left, y, width, kBoxHeight);
		y += kBoxHeight + kBoxGap;
		if (stackCell_ != nullptr) {
			stackCell_->setBounds(left, y, width, kBoxHeight);
		}
		y += kBoxHeight;
	}
	else if (kind == 2) {
		octave_->setBounds(left, y, width, kSwitchHeight);
		y += kSwitchHeight;
	}
	else if (sample) {
		const float each = std::floor((width - 2.0f * kBoxGap) / 3.0f);
		pitchCell_[0]->setBounds(left, y, 2.0f * each + kBoxGap, kBoxHeight);
		if (ratioCell_ != nullptr) {
			ratioCell_->setBounds(left + 2.0f * (each + kBoxGap), y, width - 2.0f * (each + kBoxGap), kBoxHeight);
		}
		y += kBoxHeight + kBoxGap;
		pitchCell_[1]->setBounds(left, y, width, kBoxHeight);
		y += kBoxHeight + kBoxGap;
		if (stackCell_ != nullptr) {
			stackCell_->setBounds(left, y, width, kBoxHeight);
		}
		y += kBoxHeight;
	}
	layOutWarps(open, y + kRowGap);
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
		for (const fsrc::Param p : { fsrc::Param::Sine, fsrc::Param::Triangle, fsrc::Param::Saw, fsrc::Param::Square }) {
			controlAt(static_cast<size_t>(p)).setStereoAllowed(ears);
		}
		// A WARP'S AMOUNT HAS TWO EARS ONLY AS A SHAPING WARP (a phase or edge warp, rendered once an ear); a routed type (PM, AM, RM) takes ONE depth for both ears, so the gate also asks the slot's type.
		for (size_t w = 0; w < fsrc::kWarpSlots; ++w) {
			const int type = static_cast<int>(controlAt(warpAt_ + 4 * w).value());
			const bool shaping = type > 0 && type < fsrc::kWarpTypeCount && fsrc::kWarpTypes[type].route == fsrc::WarpRoute::Phase;
			controlAt(warpAt_ + 4 * w + 1).setStereoAllowed(ears && shaping);
		}
	}
	// THE LOOP'S OWN CONTROLS ARE LIVE WITH THE LOOP (a sibling's state, so greyed, not hidden): Loop Start and Loop End while Loop is on (their handles show exactly then), the Crossfade
	// only for a Forward loop (a Ping-pong turns round at its ends: no seam). The boxes follow their handles as they move.
	if (sampleLoopStart_ != nullptr) {
		const int loop = static_cast<int>(std::lround(control(fsrc::Param::SampleLoop).value()));
		static constexpr const char* kLoopOff = "Loop is Off: the loop's points are used once Loop is Forward or Ping-pong.";
		static constexpr const char* kNoSeam = "A Ping-pong loop turns round at its ends and has no seam to fade: the crossfade is for a Forward loop.";
		for (ValueBox* b : { sampleLoopStart_.get(), sampleLoopEnd_.get() }) {
			b->setEnabled(loop != 0);
			b->setDisabledReason(kLoopOff);
		}
		sampleXfade_->setEnabled(loop == 1);
		sampleXfade_->setDisabledReason(loop == 0 ? kLoopOff : kNoSeam);
		placeSampleBoxes();
	}
	// THE SAMPLE'S PLAY STYLE GREYS WHAT IT DOES NOT USE (greyed, not hidden, and saying why): Key Follow is the note's amount, so only Keyed uses it; Raw plays the file with no pitch at all, so the
	// pitch cells (Octave, Semitones, the ratio, Coarse, Fine) are idle there. Fixed keeps them: they still move it.
	if (sampleStyle_ != nullptr && sampleKeyFollow_ != nullptr) {
		const int style = static_cast<int>(std::lround(control(fsrc::Param::SamplePlayStyle).value()));
		const bool sampleKind = kindNow() == kSampleKind;
		sampleKeyFollow_->setEnabled(style == 0);
		sampleKeyFollow_->setDisabledReason(style == 1 ? "Fixed ignores the key: every key plays at the same pitch, so there is no amount of it to follow."
		                                               : "Raw plays the file as it is, with no pitch: Key Follow has nothing to follow.");
		const bool pitchLive = !(sampleKind && style == 2);
		for (std::unique_ptr<ValueBox>& b : pitch_) {
			if (b != nullptr) {
				b->setEnabled(pitchLive);
				b->setDisabledReason("Raw plays the file as it is, with no pitch: choose Keyed or Fixed to pitch it.");
			}
		}
		for (std::unique_ptr<ValueBox>& b : ratio_) {
			if (b != nullptr) {
				b->setEnabled(pitchLive);
				b->setDisabledReason("Raw plays the file as it is, with no pitch: choose Keyed or Fixed to pitch it.");
			}
		}
	}
	// THE STACK IS PLAYED WITH POLY ON OR OFF (the lane renders it in the voice kernel either way), so the three boxes are live.
	// A RAW SAMPLE PLAYS ONE PART (the file as it is): the whole stack greys, whatever is stored.
	if (stack_[0] != nullptr) {
		const bool raw = kindNow() == kSampleKind && controlAt(static_cast<size_t>(fsrc::Param::SamplePlayStyle)).value() >= 1.5;
		for (std::unique_ptr<ValueBox>& b : stack_) {
			b->setEnabled(!raw);
			b->setDisabledReason("Raw plays the file as it is: one part, with no stack.");
		}
	}
	if (kindNow() != laidOutKind_ || warpSignature() != laidWarps_) {
		const bool kindChanged = kindNow() != laidOutKind_;
		layOut();
		if (kindChanged) {
			extentChanged(); // a kind needs another height: the lane (either axis) must measure and place the card now, not at its next scroll
		}
		changed = true;
	}
	// THE STACK'S PARTS ARE DRAWN ON THE PICTURE (faint copies, none for one part).
	{
		const int parts = stackAt_[0] != npos ? std::max(1, static_cast<int>(std::lround(host_.fieldAt(device_, stackAt_[0])))) : 1;
		const double cents = stackAt_[1] != npos ? static_cast<double>(host_.fieldAt(device_, stackAt_[1])) : 0.0;
		const int shown = parts;
		picture_->setStack(shown, cents);
		tablePicture_->setStack(shown, cents);
	}
	if (kindNow() == kSampleKind && load_ != nullptr) {
		const std::string before = sampleLine_;
		tellSample();
		// BOTH PICTURES, whenever what they draw moved (the Sampler card's shape): a new sample (its serial, 0 with none), a new word about it, or a control they show.
		if (const DrawnSample now = drawnSampleNow(); now != drawnSample_) {
			drawnSample_ = now;
			if (samplePicture_ != nullptr) {
				samplePicture_->redraw();
				++samplePictureTold_;
			}
			if (sampleStrip_ != nullptr) {
				sampleStrip_->redraw();
				++sampleStripTold_;
			}
		}
		changed = (sampleStrip_ != nullptr && sampleStrip_->refresh()) || changed; // a marker's modulation alone repaints the plot
		changed = changed || sampleLine_ != before;
	}
	if (kindNow() == 3) {
		tellTable();
		tablePicture_->setWarps(pictureWarps());
		{
			std::array<::feathers::wavetable::CycleWarp, 2> cycle {};
			for (size_t w = 0; w < fsrc::kWarpSlots; ++w) {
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

FmSourceCard::DrawnSample FmSourceCard::drawnSampleNow() const {
	DrawnSample out;
	out.line = sampleLine_;
	if (const void* storage = tableStorage(); storage != nullptr) {
		uint64_t serial = 0;
		(void)fsrc::adoptedSample(storage, &serial);
		out.serial = serial;
	}
	out.loop = control(fsrc::Param::SampleLoop).value();
	out.start = control(fsrc::Param::SampleStart).value();
	out.end = control(fsrc::Param::SampleEnd).value();
	out.loopStart = control(fsrc::Param::SampleLoopStart).value();
	out.loopEnd = control(fsrc::Param::SampleLoopEnd).value();
	out.crossfade = control(fsrc::Param::SampleCrossfade).value();
	return out;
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
	position_->setEnabled(movable);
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

FmSamplePicture::FmSamplePicture(std::function<std::vector<float>()> peaks, DeviceControl& start, DeviceControl& end, DeviceControl& loop,
                                 std::function<void(const std::string&)> load)
    : FmSampleDropFrame(std::move(load)), peaks_(std::move(peaks)), start_(&start), end_(&end), loop_(&loop) {
	installTooltipHover(*this, *this);
}

const char* FmSamplePicture::tooltipAt(visage::Point) const {
	return "The sample: the part Start and End play is bright, shaded while Loop is on. Drop a WAV, AIFF or FLAC file here, or press Load.";
}

void FmSamplePicture::draw(visage::Canvas& canvas) {
	const auto w = static_cast<float>(width());
	const auto h = static_cast<float>(height());
	canvas.setColor(withAlpha(kVoid, 0.6f));
	canvas.roundedRectangle(0.0f, 0.0f, w, h, 3.0f);
	constexpr float kInset = 3.0f;
	const float span = std::max(1.0f, w - 2.0f * kInset);
	const auto xOf = [&](double f) { return kInset + static_cast<float>(std::clamp(f, 0.0, 1.0)) * span; };
	const double a = start_->value();
	const double b = end_->value() > a ? end_->value() : 1.0; // an end at or before the start plays to the file's end
	const float x0 = xOf(a);
	const float x1 = xOf(b);
	const std::vector<float> peaks = peaks_ ? peaks_() : std::vector<float> {};
	const float wave = std::max(1.0f, h - 2.0f * kInset);
	const float mid = 0.5f * h;
	if (peaks.empty()) {
		canvas.setColor(withAlpha(kMuted, 0.9f));
		canvas.text("no sample", font(kKnobReadoutSize), visage::Font::kCenter, 0.0f, 0.0f, w, h);
		return;
	}
	if (loop_->value() >= 0.5) {
		canvas.setColor(withAlpha(kAccent, 0.12f));
		canvas.rectangle(x0, kInset, std::max(1.0f, x1 - x0), wave);
	}
	drawSamplePeaks(canvas, peaks, kInset, span, mid, wave, x0, x1);
	canvas.setColor(kAccent);
	for (const float x : { x0, x1 }) {
		canvas.segment(x, kInset, x, kInset + wave, 1.2f, true);
	}
}

std::string FmSampleDropFrame::dragDropFileExtensionRegex() { return fx::sampler::kAudioDropRegex; }

void FmSampleDropFrame::dropFiles(const std::vector<std::string>& paths) {
	if (!paths.empty() && load_) {
		load_(paths.front());
	}
}

FmSampleLine::FmSampleLine(std::function<void(const std::string&)> load) : FmSampleDropFrame(std::move(load)) { installTooltipHover(*this, *this); }

float FmSampleLine::wantedWidth() const { return textWidth(line_, font(kKnobReadoutSize)) + 8.0f; }

std::string FmSampleLine::shownForTest() const {
	const visage::Font& face = font(kKnobReadoutSize);
	const float room = std::max(0.0f, width() - 8.0f);
	if (textWidth(line_, face) <= room) {
		return line_;
	}
	// THE LONGEST SUFFIX THAT FITS BEHIND ITS DOTS, on a character boundary (a continuation byte is 10xxxxxx).
	for (size_t from = 1; from < line_.size(); ++from) {
		if ((static_cast<unsigned char>(line_[from]) & 0xC0) == 0x80) {
			continue;
		}
		const std::string cut = "..." + line_.substr(from);
		if (textWidth(cut, face) <= room) {
			return cut;
		}
	}
	return textWidth("...", face) <= room ? "..." : std::string {};
}

void FmSampleLine::draw(visage::Canvas& canvas) {
	if (!paintedByPlot_) {
		paintAt(canvas, 0.0f, 0.0f);
	}
}

void FmSampleLine::paintAt(visage::Canvas& canvas, float x, float y) const {
	// THE SAMPLE'S LINE: the file's name in ink; a failure, or why there is no sound, muted. ON A BACKING OF ITS OWN, so it reads over the wave under it.
	canvas.setColor(withAlpha(kVoid, 0.8f));
	canvas.roundedRectangle(x, y, width(), height(), 3.0f);
	canvas.setColor(plays_ ? kInk : kMuted);
	canvas.text(shownForTest(), font(kKnobReadoutSize), visage::Font::kLeft, x + 4.0f, y, std::max(0.0f, width() - 8.0f), height());
}


FmSampleChip::FmSampleChip(std::function<void()> press) : press_(std::move(press)) {
	onMouseDown() = [this](const visage::MouseEvent&) {
		if (available_ && press_) {
			press_();
		}
	};
	installTooltipHover(*this, *this);
}

const char* FmSampleChip::tooltipAt(visage::Point) const {
	if (!available_) {
		return "No file dialog available here; drop a file onto the plot.";
	}
	tip_ = "Load a sample: a WAV, AIFF or FLAC file the oscillator plays a period of per cycle at its root key. The patch keeps a pointer to the file, not its audio.";
	if (!says_.empty()) {
		tip_ += " " + says_;
	}
	return tip_.c_str();
}

void FmSampleChip::draw(visage::Canvas& canvas) {
	if (!paintedByPlot_) {
		paintAt(canvas, 0.0f, 0.0f);
	}
}

void FmSampleChip::paintAt(visage::Canvas& canvas, float x, float y) const {
	canvas.setColor(kSurface);
	canvas.roundedRectangle(x, y, width(), height(), 3.0f);
	canvas.setColor(available_ ? kInk : withAlpha(kMuted, 0.5f));
	canvas.text("Load", font(kKnobReadoutSize), visage::Font::kCenter, x, y, width(), height());
}

void FmSourceCard::placeSampleOverlay() {
	// THE NAME AT THE PLOT'S TOP LEFT AND LOAD AT ITS TOP RIGHT, over the wave: the name takes what it wants of the room Load leaves.
	if (sampleStrip_ == nullptr || load_ == nullptr || sampleLineFrame_ == nullptr) {
		return;
	}
	const bool show = sampleStrip_->isVisible();
	const float x = sampleStrip_->x();
	const float y = sampleStrip_->y() + 2.0f;
	const float w = sampleStrip_->width();
	load_->setBounds(x + w - FmSampleChip::kWidth - 2.0f, y, FmSampleChip::kWidth, FmSampleChip::kHeight);
	load_->setVisible(show);
	const float room = std::max(0.0f, w - FmSampleChip::kWidth - 8.0f);
	sampleLineFrame_->setBounds(x + 2.0f, y, std::min(sampleLineFrame_->wantedWidth(), room), FmSampleLine::kHeight);
	sampleLineFrame_->setVisible(show);
}

void FmSourceCard::tellSample() {
	const void* storage = tableStorage();
	std::string line;
	if (storage == nullptr) {
		line = "No sample loaded";
	}
	else if (std::string failed = fsrc::sampleLoadFailure(storage); !failed.empty()) {
		line = std::move(failed); // until the next good load: what was handed over and why it was not taken
	}
	else if (const std::string why = fsrc::sampleUnavailableReason(storage); !why.empty()) {
		line = fsrc::sampleName(storage).empty() ? why : fsrc::sampleName(storage) + ": " + why;
	}
	else {
		line = fsrc::sampleName(storage);
		if (const std::string note = fsrc::sampleSessionNote(storage); !note.empty()) {
			line += " · " + note;
		}
	}
	sampleLine_ = line;
	const bool plays = storage != nullptr && fsrc::hasSample(storage) && fsrc::sampleUnavailableReason(storage).empty() && fsrc::sampleLoadFailure(storage).empty();
	const bool available = storage != nullptr && FileDialog::available(); // live wherever a file dialog can be opened, with a file or without; elsewhere a drop on the plot loads
	// THE PLOT PAINTS THE NAME AND LOAD, so it is told only when one of them changed: this runs every tick, and a plot repainted every tick costs a repaint of the editor under a full-redraw build.
	bool changed = false;
	if (sampleLineFrame_ != nullptr) {
		changed = line != sampleLineFrame_->line() || plays != sampleLineFrame_->plays();
		sampleLineFrame_->setLine(line, plays);
		placeSampleOverlay();
	}
	changed = changed || available != load_->available();
	load_->setSays(line);
	load_->setAvailable(available);
	if (changed && sampleStrip_ != nullptr) {
		sampleStrip_->redraw();
		++sampleOverlayTold_;
	}
}

void FmSourceCard::loadDroppedSample(const std::string& path) {
	const bool loaded = loadSampleFile(path);
	// THE DROP'S OUTCOME IN THE DRAG TRACE (the event log while an editor is open): the path as decoded from the drag's URI, and whether the
	// slot took it, with the reason when it did not, so a drop that lands but does not load says why.
	std::string line = "xdnd dropped file " + path + ": ";
	if (loaded) {
		line += "loaded";
	}
	else {
		const void* storage = tableStorage();
		line += "not loaded: " + (storage != nullptr ? fsrc::sampleLoadFailure(storage) : std::string("no sample slot"));
	}
	visage::traceDragDrop(line.c_str());
}

bool FmSourceCard::loadSampleFile(const std::string& path) {
	void* storage = tableStorage();
	if (storage == nullptr) {
		return false;
	}
	const fsrc::SampleLoad result = fsrc::loadSample(storage, path);
	if (!result.ok) {
		if (notifier_ != nullptr) {
			notifier_->say("Not loaded: " + result.reason);
		}
		(void)updateContent(); // the line shows what was handed over and why, at once
		redraw();
		return false;
	}
	host_.bodyEdited(device_);
	if (notifier_ != nullptr) {
		notifier_->say("Loaded " + fsrc::sampleName(storage));
	}
	(void)updateContent();
	redraw();
	return true;
}

void FmSourceCard::chooseSample() {
	FileDialogOptions o;
	o.mode = FileDialogOptions::Mode::OpenFile;
	o.title = "Load sample";
	o.filters = { { "Audio", { "wav", "aif", "aiff", "flac" } } };
	o.parent = nativeWindowOf(this);
	(void)dialog_.open(o, [this](const FileDialogResult& r) { sampleDialogAnsweredForTest(r); });
}

void FmSourceCard::sampleDialogAnsweredForTest(const FileDialogResult& r) {
	if (r.chosen()) {
		(void)loadSampleFile(feathers::utf8Of(r.path));
		return;
	}
	if (r.status != FileDialogResult::Status::Failed) {
		return; // a cancel is not a failure
	}
	// THE DIALOG ROAD FAILED (no portal answer, no dialog, not a local file, closed without an answer): the line says so, with the URI where there was one.
	if (void* storage = tableStorage(); storage != nullptr) {
		fsrc::noteSampleLoadFailure(storage, fx::sampler::notLoadedLine(r.error, {}));
	}
	if (notifier_ != nullptr) {
		notifier_->say(r.error);
	}
	(void)updateContent();
	redraw();
}

std::vector<fsrc::Param> FmSourceCard::addressedParamsForTest() const {
	return { fsrc::Param::Enabled, fsrc::Param::Kind, fsrc::Param::Sine, fsrc::Param::Triangle, fsrc::Param::Saw, fsrc::Param::Square, fsrc::Param::PitchOct, fsrc::Param::PitchSemi,
		     fsrc::Param::Coarse, fsrc::Param::Fine, fsrc::Param::Level, fsrc::Param::Phase, fsrc::Param::Color, fsrc::Param::Octave, fsrc::Param::Warp1Type, fsrc::Param::Warp1Amount, fsrc::Param::Warp1Var, fsrc::Param::Warp1In, fsrc::Param::Warp2Type, fsrc::Param::Warp2Var, fsrc::Param::Warp2Amount, fsrc::Param::Warp2In, fsrc::Param::RatioNum, fsrc::Param::RatioDen, fsrc::Param::StackCount, fsrc::Param::StackDetune, fsrc::Param::StackSpread, fsrc::Param::Table, fsrc::Param::Position, fsrc::Param::RemoveFund, fsrc::Param::FrameNorm, fsrc::Param::Poly,
		     fsrc::Param::SampleRoot, fsrc::Param::SampleStart, fsrc::Param::SampleEnd, fsrc::Param::SampleLoop, fsrc::Param::SamplePlay, fsrc::Param::SampleLoopStart, fsrc::Param::SampleLoopEnd,
		     fsrc::Param::SampleCrossfade, fsrc::Param::SampleFadeIn, fsrc::Param::SampleFadeOut, fsrc::Param::SampleSpeed, fsrc::Param::SampleReverse, fsrc::Param::SampleKeyFollow, fsrc::Param::SamplePlayStyle, fsrc::Param::SampleOffset };
}

visage::Frame* FmSourceCard::frameOfForTest(size_t index) const {
	const auto drives = [&](const std::unique_ptr<Knob>& k) { return k != nullptr && index < controls_.size() && k->control() == controls_[index].get(); };
	for (size_t i = 0; i < pitchAt_.size(); ++i) {
		if (pitchAt_[i] == index) {
			return pitchCell_[i / 2].get();
		}
	}
	if (index == tableAt_) {
		return table_.get();
	}
	for (size_t i = 0; i < ratioAt_.size(); ++i) {
		if (ratioAt_[i] == index && ratioCell_ != nullptr) {
			return ratioCell_.get();
		}
	}
	if (index == removeAt_) {
		return remove_.get();
	}
	for (size_t i = 0; i < stackAt_.size(); ++i) {
		if (stackAt_[i] == index && stackCell_ != nullptr) {
			return stackCell_.get();
		}
	}
	if (index == polyAt_ && poly_ != nullptr) {
		return poly_.get();
	}
	if (normAt_ != npos && index == normAt_) {
		return normalize_.get();
	}
	if (index == smpRootAt_ && sampleRoot_ != nullptr) {
		return sampleRoot_.get();
	}
	if (index == smpLoopAt_ && sampleLoop_ != nullptr) {
		return sampleLoop_.get();
	}
	for (size_t w = 0; w < fsrc::kWarpSlots; ++w) {
		if (index >= warpAt_ + 4 * w && index <= warpAt_ + 4 * w + 3) {
			return warpCell_[w].get(); // the type, the Amount, the input and the variation: one cell
		}
	}
	for (const fsrc::Param p : { fsrc::Param::SampleStart, fsrc::Param::SampleEnd, fsrc::Param::SamplePlay, fsrc::Param::SampleLoopStart, fsrc::Param::SampleLoopEnd, fsrc::Param::SampleCrossfade,
	                             fsrc::Param::SampleFadeIn, fsrc::Param::SampleFadeOut, fsrc::Param::SampleSpeed, fsrc::Param::SampleReverse, fsrc::Param::SampleKeyFollow }) {
		if (index == static_cast<size_t>(p) && sampleBoxForTest(p) != nullptr) {
			return sampleBoxForTest(p);
		}
	}
	if (index == static_cast<size_t>(fsrc::Param::SampleOffset) && sampleStrip_ != nullptr) {
		return sampleStrip_.get(); // the bar along the plot's bottom edge
	}
	if (index == static_cast<size_t>(fsrc::Param::SamplePlayStyle) && sampleStyle_ != nullptr) {
		return sampleStyle_.get();
	}
	for (const std::unique_ptr<Knob>* k : { &level_, &phase_, &color_, &position_ }) {
		if (drives(*k)) {
			return k->get();
		}
	}
	return nullptr;
}

visage::Frame* FmSourceCard::sampleBoxForTest(fsrc::Param p) const {
	switch (p) {
	case fsrc::Param::SampleStart: return sampleStart_.get();
	case fsrc::Param::SampleEnd: return sampleEnd_.get();
	case fsrc::Param::SamplePlay: return samplePlay_.get();
	case fsrc::Param::SampleLoopStart: return sampleLoopStart_.get();
	case fsrc::Param::SampleLoopEnd: return sampleLoopEnd_.get();
	case fsrc::Param::SampleCrossfade: return sampleXfade_.get();
	case fsrc::Param::SampleFadeIn: return sampleFadeIn_.get();
	case fsrc::Param::SampleFadeOut: return sampleFadeOut_.get();
	case fsrc::Param::SampleSpeed: return sampleSpeed_.get();
	case fsrc::Param::SampleReverse: return sampleReverse_.get();
	case fsrc::Param::SampleKeyFollow: return sampleKeyFollow_.get();
	default: return nullptr;
	}
}

visage::Frame* FmSourceCard::widgetForTest(fsrc::Param p) const {
	for (size_t i = 0; i < kPitch.size(); ++i) {
		if (kPitch[i] == p) {
			return pitchCell_[i / 2].get();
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
	case fsrc::Param::RatioNum:
	case fsrc::Param::RatioDen: return ratioCell_.get();
	case fsrc::Param::StackCount:
	case fsrc::Param::StackDetune:
	case fsrc::Param::StackSpread: return stackCell_.get();
	case fsrc::Param::Poly: return poly_.get();
	case fsrc::Param::SampleRoot: return sampleRoot_.get();
	case fsrc::Param::SampleStart: return sampleStart_.get();
	case fsrc::Param::SampleEnd: return sampleEnd_.get();
	case fsrc::Param::SamplePlay: return samplePlay_.get();
	case fsrc::Param::SampleLoopStart: return sampleLoopStart_.get();
	case fsrc::Param::SampleLoopEnd: return sampleLoopEnd_.get();
	case fsrc::Param::SampleCrossfade: return sampleXfade_.get();
	case fsrc::Param::SampleFadeIn: return sampleFadeIn_.get();
	case fsrc::Param::SampleFadeOut: return sampleFadeOut_.get();
	case fsrc::Param::SampleSpeed: return sampleSpeed_.get();
	case fsrc::Param::SampleReverse: return sampleReverse_.get();
	case fsrc::Param::SampleKeyFollow: return sampleKeyFollow_.get();
	case fsrc::Param::SampleLoop: return sampleLoop_.get();
	case fsrc::Param::SamplePlayStyle: return sampleStyle_.get();
	case fsrc::Param::SampleOffset: return sampleStrip_.get();
	case fsrc::Param::Warp1Type:
	case fsrc::Param::Warp1Var:
	case fsrc::Param::Warp1In:
	case fsrc::Param::Warp1Amount: return warpCell_[0].get();
	case fsrc::Param::Warp2Type:
	case fsrc::Param::Warp2Var:
	case fsrc::Param::Warp2In:
	case fsrc::Param::Warp2Amount: return warpCell_[1].get();
	default: return nullptr;
	}
}

} // namespace feathers::ui