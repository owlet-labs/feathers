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
 */

#include "plugin/ui/fm_stage.h"

#include "dsp/basic_shapes.h"
#include "fx/fmrack/fm_rack_types.h"
#include "fx/fmsource/fm_source_types.h"
#include "rack/inner_chain.h"
#include "rack/rack_bridge.h"
#include "plugin/ui/rack_views.h"
#include "plugin/ui/theme.h"

#include <algorithm>
#include <cmath>

namespace feathers::ui {

namespace fmrack = feathers::fx::fmrack;
namespace fmsource = feathers::fx::fmsource;

namespace {

constexpr float kCornerRadius = 6.0f;
constexpr float kTitleHeight = 22.0f;

} // namespace

// ---- THE STAGE -------------------------------------------------------------------------------------------------------

namespace {

constexpr char kSlotLetter[4] = { 'A', 'B', 'C', 'D' };
constexpr int kOff = 0;
constexpr int kNoise = 2;

size_t indexOf(fmsource::Param p) { return static_cast<size_t>(p); }
size_t indexOf(fmrack::Param p) { return static_cast<size_t>(p); }

} // namespace

DeviceControl& FmStage::bind(backplane::DeviceHost& host, DeviceInstanceId device, const device::Descriptor& desc, size_t index, ModState* own) {
	devControls_.push_back(std::make_unique<DeviceControl>(host, device, desc, index, own != nullptr ? own : mod_, history_));
	controlOwn_.push_back(own);
	return *devControls_.back();
}

Knob* FmStage::addKnob(DeviceControl& control, const std::string& key, const std::string& label, ModState* own) {
	labels_.push_back(label);
	auto knob = std::make_unique<Knob>(control, labels_.back().c_str(), notifier_);
	knob->setFaceDiameter(kFace);
	knob->setModulation(own != nullptr ? own : mod_, history_);
	knobOwn_.push_back(own);
	Knob* raw = knob.get();
	addChild(raw);
	knobs_.push_back(std::move(knob));
	keys_.push_back(key);
	frames_.push_back(raw);
	return raw;
}

SegmentedControl* FmStage::addSegmented(DeviceControl& control, const std::string& key, std::span<const char* const> names) {
	auto seg = std::make_unique<SegmentedControl>(control, registry_, names, notifier_);
	SegmentedControl* raw = seg.get();
	addChild(raw);
	segments_.push_back(std::move(seg));
	keys_.push_back(key);
	frames_.push_back(raw);
	return raw;
}

/// THE FOUR OSCILLATORS AS A RACK'S CHAINS, for the rack's own tab bar: each exists (a lane with no source is still a lane), is named by its letter, and is viewed by the stage. Nothing here is played or paged:
/// the engine plays all four.
class FmSlotsModel final : public RackViewModel {
public:
	FmSlotsModel(const int& selected, std::function<void(int)> view) : selected_(selected), view_(std::move(view)) {}
	RackViewKind view() const override { return RackViewKind::Tabs; }
	RackRoutingKind routing() const override { return RackRoutingKind::Parallel; }
	size_t chainSlots() const override { return 4; }
	RackChainView chain(size_t slot) const override { return { true, std::string(1, static_cast<char>('A' + slot)), kChainAnyKey, 0 }; }
	size_t viewedChain() const override { return static_cast<size_t>(selected_); }
	void viewChain(size_t slot) override { view_(static_cast<int>(slot)); }
	size_t playingChain() const override { return 0; }
	void setPlayingChain(size_t) override {}
	device::Modulatable* playingControl() override { return nullptr; }
	int page() const override { return 0; }
	void setPage(int) override {}
	bool expanded(size_t) const override { return false; }
	void setExpanded(size_t, bool) override {}
	bool macrosOpen() const override { return false; }
	void setMacrosOpen(bool) override {}
	RackKeyMask takeStruck() override { return {}; }
	device::Modulatable* kitLevel() override { return nullptr; }

private:
	const int& selected_;
	std::function<void(int)> view_;
};

FmStage::FmStage(ParamBridge& bridge, WidgetRegistry& registry, Notifier* notifier) : bridge_(bridge), registry_(registry), notifier_(notifier), headHost_(bridge) {
	model_ = std::make_unique<FmSlotsModel>(selected_, [this](int slot) { selectSlot(slot); });
	bar_ = std::make_unique<RackTabBar>(*model_, RackFlow::LeftRight);
	addChild(bar_.get());
	build();
}

FmStage::~FmStage() {
	tearDown();
	removeChild(bar_.get());
}

void FmStage::selectSlot(int slot) {
	selected_ = std::clamp(slot, 0, 3);
	layoutAll();
}

void FmStage::setModulation(ModState* state, EditHistory* history) {
	mod_ = state;
	history_ = history;
	// A LANE'S OWN CONTROLS ARE ROUTED INSIDE ITS HOST by the lane's own state (a lone node: the editor's armed source is spelled for the lane the stage sits in, which the lane's host does not hold); the head's are the editor's.
	for (size_t i = 0; i < knobs_.size(); ++i) {
		knobs_[i]->setModulation(knobOwn_[i] != nullptr ? knobOwn_[i] : state, history);
	}
	for (size_t i = 0; i < devControls_.size(); ++i) {
		devControls_[i]->setModulation(controlOwn_[i] != nullptr ? controlOwn_[i] : state, history);
	}
}

void FmStage::tearDown() {
	for (std::unique_ptr<ChainColumn>& column : columns_) {
		if (column != nullptr) {
			removeChild(column.get());
			column.reset();
		}
	}
	for (visage::Frame* frame : frames_) {
		removeChild(frame);
	}
	// THE FRAMES FIRST, the controls they borrow after them
	knobs_.clear();
	segments_.clear();
	devControls_.clear();
	knobOwn_.clear();
	controlOwn_.clear();
	frames_.clear();
	keys_.clear();
	labels_.clear();
	cells_.clear();
	slot_ = {};
	master_ = nullptr;
	width_ = nullptr;
	snap_ = nullptr;
	laneHost_ = {};
	source_ = {};
	seated_ = false;
	head_ = kNoInstance;
	surface_ = nullptr;
}

/// WHAT THE STAGE IS BUILT FROM: the head's identity and running instance, and each lane's first source and its host. Zero for no head.
uint64_t FmStage::structure() const {
	const rack::ChainRecord& record = bridge_.chainRecord();
	const DeviceInstanceId head = bridge_.rootDevice();
	if (head == kNoInstance) {
		return 0;
	}
	const rack::DeviceState& row = record.rowOf(head);
	if (!row.live() || !device::sameTag(row.tag.data(), fmrack::kTraits.tag)) {
		return 0;
	}
	void* surface = bridge_.fxBodies().surfaceOf(head);
	if (surface == nullptr) {
		return 0;
	}
	uint64_t h = 1469598103934665603ull;
	const auto mixIn = [&](uint64_t v) { h = (h ^ v) * 1099511628211ull; };
	mixIn(head);
	mixIn(reinterpret_cast<uintptr_t>(surface));
	for (size_t lane = 0; lane < fmrack::kLaneCount; ++lane) {
		rack::InnerChain* chain = fmrack::laneOf(surface, lane);
		rack::RackBridge* host = chain != nullptr ? chain->bridge() : nullptr;
		mixIn(reinterpret_cast<uintptr_t>(host));
		if (host == nullptr) {
			continue;
		}
		for (size_t position = 0; position < host->chainLength(); ++position) {
			const DeviceInstanceId id = host->deviceAtPosition(position);
			if (id != kNoInstance && device::sameTag(host->heldTagOf(id).data(), fmsource::kTraits.tag)) {
				mixIn(id);
				break;
			}
		}
	}
	return h;
}

void FmStage::build() {
	builtStructure_ = structure();
	++rebuilds_;
	if (builtStructure_ == 0) {
		return;
	}
	head_ = bridge_.rootDevice();
	surface_ = bridge_.fxBodies().surfaceOf(head_);
	seated_ = true;
	for (int s = 0; s < 4; ++s) {
		const size_t lane = static_cast<size_t>(s);
		rack::InnerChain* chain = fmrack::laneOf(surface_, lane);
		rack::RackBridge* host = chain != nullptr ? chain->bridge() : nullptr;
		laneHost_[lane] = host;
		if (host == nullptr) {
			continue;
		}
		for (size_t position = 0; position < host->chainLength(); ++position) {
			const DeviceInstanceId id = host->deviceAtPosition(position);
			if (id != kNoInstance && device::sameTag(host->heldTagOf(id).data(), fmsource::kTraits.tag)) {
				source_[lane] = id;
				break;
			}
		}
		if (source_[lane] == kNoInstance) {
			continue;
		}
		Slot& slot = slot_[lane];
		slot.present = true;
		// THE OSCILLATOR'S OWN CONTROLS ARE ITS CARD'S (a normal card in the chain beside the tabs): the stage keeps only the two it reads, the source's kind and its on switch, to grey a route the engine zeroes.
		const device::Descriptor& desc = fmsource::kDescriptor;
		slot.kindControl = &bind(*host, source_[lane], desc, indexOf(fmsource::Param::Kind), &laneMod_[lane]);
		slot.enabledControl = &bind(*host, source_[lane], desc, indexOf(fmsource::Param::Enabled), &laneMod_[lane]);
	}
	static constexpr const char* kAmount[3] = { "FM", "AM", "Ring" };
	const device::Descriptor& rackDesc = fmrack::kDescriptor;
	for (size_t pair = 0; pair < fmrack::kPairCount; ++pair) {
		const int to = static_cast<int>(fmrack::kPairs[pair].to);
		const int from = static_cast<int>(fmrack::kPairs[pair].from);
		for (int which = 0; which < 3; ++which) {
			const fmrack::Param p = fmrack::routeParam(pair, static_cast<size_t>(which));
			const std::string label = std::string(1, kSlotLetter[from]) + ">" + kSlotLetter[to] + " " + kAmount[which];
			Cell cell;
			cell.knob = addKnob(bind(headHost_, head_, rackDesc, indexOf(p)), rackDesc.params[indexOf(p)].key, label);
			cell.to = to;
			cell.from = from;
			cell.which = which;
			cell.fullLabel = labels_.back().c_str();
			// THE NARROW STAGE'S SEVEN COLUMNS cannot say "Ring": ring modulation is "RM" there
			labels_.push_back(std::string(1, kSlotLetter[from]) + ">" + kSlotLetter[to] + " " + (which == 2 ? "RM" : kAmount[which]));
			cell.shortLabel = labels_.back().c_str();
			cells_.push_back(cell);
		}
	}
	master_ = addKnob(bind(headHost_, head_, rackDesc, indexOf(fmrack::Param::Master)), rackDesc.params[indexOf(fmrack::Param::Master)].key, "Master");
	width_ = addKnob(bind(headHost_, head_, rackDesc, indexOf(fmrack::Param::Width)), rackDesc.params[indexOf(fmrack::Param::Width)].key, "Width");
	snap_ = addSegmented(bind(headHost_, head_, rackDesc, indexOf(fmrack::Param::Snap)), rackDesc.params[indexOf(fmrack::Param::Snap)].key, std::span<const char* const>(fmrack::kOffOnNames));
}

int FmStage::kindOf(int slot) const {
	const Slot& s = slot_[static_cast<size_t>(slot)];
	if (!s.present || s.enabledControl->value() < 0.5) {
		return kOff;
	}
	return 1 + std::clamp(static_cast<int>(std::lround(s.kindControl->value())), 0, 2);
}

uint32_t FmStage::signature() const {
	uint32_t out = 0;
	for (int s = 0; s < 4; ++s) {
		out |= static_cast<uint32_t>(kindOf(s)) << (2 * s);
	}
	out |= static_cast<uint32_t>(selected_) << 8;
	out |= static_cast<uint32_t>(seated_) << 10;
	return out;
}

void FmStage::update() {
	if (structure() != builtStructure_) {
		tearDown();
		build();
		laidSignature_ = ~0u;
	}
	if (signature() != laidSignature_) {
		layoutAll();
	}
}

bool FmStage::routeLiveForTest(int to, int from, int which) const {
	const int kt = kindOf(to);
	const int kf = kindOf(from);
	return kt != kOff && kf != kOff && !(which == 0 && kt == kNoise);
}

void FmStage::place(visage::Frame* frame, float x, float y, float w, float h) {
	frame->setVisible(true);
	frame->setBounds(x, y, w, h);
}

void FmStage::resized() { layoutAll(); }

void FmStage::layoutAll() {
	// ONE CHAIN VIEW, as a rack's h-flow chain view, at every width: the chain tabs (A..D, the rack's own bar) down the left, and beside them the oscillator in front as its chain: the source's own CARD first, then the devices after it, a
	// row of cards as tall as a lane's (what does not fit the width scrolls in the chain); the routing and master block BELOW. Nothing is hidden.
	for (visage::Frame* frame : frames_) {
		frame->setVisible(false);
	}
	for (std::unique_ptr<ChainColumn>& column : columns_) {
		if (column != nullptr) {
			column->setVisible(false);
		}
	}
	captions_.clear();
	const float w = width();
	const float h = height();
	compact_ = w < 700.0f;
	const float face = compact_ ? kCompactFace : kFace;
	for (std::unique_ptr<Knob>& knob : knobs_) {
		knob->setFaceDiameter(face);
	}
	const float rowHeight = Knob::columnHeight(face);
	const float pad = compact_ ? kCompactPad : kPad;
	const float gap = compact_ ? 6.0f : kGap;
	const float barWidth = RackTabBar::kThickness;
	const float matrixHeight = compact_ ? 18.0f + 3.0f * rowHeight + 6.0f : kTitleHeight + 8.0f + 2.0f * rowHeight + 4.0f + 10.0f;
	matrixBounds_ = { pad, h - pad - matrixHeight, w - 2.0f * pad, matrixHeight };
	const float bodyHeight = std::max(matrixBounds_.y() - gap - pad, 0.0f);
	const float bodyX = pad + barWidth + 4.0f;
	const float bodyWidth = std::max(w - pad - bodyX, 0.0f);
	chainBounds_ = { bodyX, pad, bodyWidth, bodyHeight };
	bar_->setVisible(seated_);
	bar_->setBounds(pad, pad, barWidth, bodyHeight);
	bar_->refresh();
	if (seated_) {
		layoutChain();
		layoutMatrix(matrixBounds_);
	}
	laidSignature_ = signature();
	redraw();
}

void FmStage::layoutChain() {
	const size_t s = static_cast<size_t>(selected_);
	std::unique_ptr<ChainColumn>& column = columns_[s];
	if (column == nullptr && laneHost_[s] != nullptr && mod_ != nullptr && history_ != nullptr) {
		column = std::make_unique<ChainColumn>(*laneHost_[s], registry_, laneMod_[s], *history_, notifier_);
		column->setHorizontal(true);
		// ONE OSCILLATOR A LANE (the engine renders one): a lane that holds one offers and accepts no other, by the (+) or by a drop.
		column->setAdmit([host = laneHost_[s]](const device::Descriptor& d) {
			if (!device::sameTag(d.traits.tag, fmsource::kTraits.tag)) {
				return true;
			}
			for (size_t position = 0; position < host->chainLength(); ++position) {
				const DeviceInstanceId id = host->deviceAtPosition(position);
				if (id != kNoInstance && device::sameTag(host->heldTagOf(id).data(), fmsource::kTraits.tag)) {
					return false;
				}
			}
			return true;
		});
		addChild(column.get());
	}
	if (column != nullptr) {
		column->setCardCross(kCardUnitHeight);           // a lane's card height, whatever the room
		place(column.get(), chainBounds_.x() + 2.0f, chainBounds_.y() + 2.0f, std::max(chainBounds_.width() - 4.0f, 0.0f), std::max(chainBounds_.height() - 4.0f, 0.0f));
	}
}

void FmStage::layoutMatrix(const visage::Bounds& m) {
	const float face = compact_ ? kCompactFace : kFace;
	const float rowHeight = Knob::columnHeight(face);
	std::array<int, 4> kinds {};
	for (int s = 0; s < 4; ++s) {
		kinds[static_cast<size_t>(s)] = kindOf(s);
	}
	const float inner = compact_ ? kCompactPad : kPad;
	const float columns = compact_ ? 7.0f : 12.0f;
	// WHOLE PIXELS, so neighbouring cells meet exactly rather than overlapping by a rounding error
	const float each = std::floor((m.width() - 2.0f * inner) / columns);
	const float top = m.y() + (compact_ ? 18.0f : kTitleHeight + 8.0f);
	// WHERE THE n'th CELL SITS: wide, the routes of A in the first row and the other three pairs in the second (nine columns), the master controls in the first row's last three;
	// narrow, all twenty-one in rows of seven.
	const auto at = [&](size_t n) -> visage::Point {
		if (compact_) {
			return { m.x() + inner + static_cast<float>(n % 7) * each, top + static_cast<float>(n / 7) * rowHeight };
		}
		if (n >= 18) {
			return { m.x() + inner + static_cast<float>(9 + (n - 18)) * each, top };
		}
		const size_t pair = n / 3;
		const size_t col = (pair % 3) * 3 + n % 3;
		return { m.x() + inner + static_cast<float>(col) * each, top + (pair < 3 ? 0.0f : rowHeight + 4.0f) };
	};
	for (size_t n = 0; n < cells_.size(); ++n) {
		const Cell& cell = cells_[n];
		cell.knob->setLabel(compact_ ? cell.shortLabel : cell.fullLabel);
		const visage::Point p = at(n);
		place(cell.knob, p.x, p.y, each, rowHeight);
		const int kt = kinds[static_cast<size_t>(cell.to)];
		const int kf = kinds[static_cast<size_t>(cell.from)];
		cell.knob->setEnabled(kt != kOff && kf != kOff && !(cell.which == 0 && kt == kNoise));
	}
	if (master_ == nullptr) {
		return;
	}
	visage::Point p = at(18);
	place(master_, p.x, p.y, each, rowHeight);
	p = at(19);
	place(width_, p.x, p.y, each, rowHeight);
	p = at(20);
	const float segHeight = 22.0f;
	const float segY = p.y + (face - segHeight) * 0.5f;
	place(snap_, p.x + 2.0f, segY, each - 4.0f, segHeight);
	captions_.push_back({ { p.x + 2.0f, segY, each - 4.0f, segHeight }, "Snap" });
}

Knob* FmStage::knobForTest(const std::string& key) const {
	for (size_t i = 0; i < keys_.size(); ++i) {
		if (keys_[i] == key) {
			return dynamic_cast<Knob*>(frames_[i]);
		}
	}
	return nullptr;
}

visage::Frame* FmStage::frameForTest(const std::string& key) const {
	for (size_t i = 0; i < keys_.size(); ++i) {
		if (keys_[i] == key) {
			return frames_[i];
		}
	}
	return nullptr;
}

std::vector<std::string> FmStage::visibleKeysForTest() const {
	std::vector<std::string> out;
	for (size_t i = 0; i < keys_.size(); ++i) {
		if (frames_[i]->isVisible()) {
			out.push_back(keys_[i]);
		}
	}
	return out;
}

std::vector<visage::Bounds> FmStage::visibleBoundsForTest() const {
	std::vector<visage::Bounds> out;
	for (size_t i = 0; i < keys_.size(); ++i) {
		if (frames_[i]->isVisible()) {
			out.push_back(frames_[i]->bounds());
		}
	}
	return out;
}

void FmStage::draw(visage::Canvas& canvas) {
	const auto panel = [&](const visage::Bounds& b) {
		canvas.setColor(kSurface);
		canvas.roundedRectangle(b.x(), b.y(), b.width(), b.height(), kCornerRadius);
		canvas.setColor(kLine);
		canvas.roundedRectangleBorder(b.x(), b.y(), b.width(), b.height(), kCornerRadius, 1.0f);
	};
	panel(chainBounds_);
	panel(matrixBounds_);
	const visage::Font& face = font(kKnobLabelSize);
	canvas.setColor(kMuted);
	drawTracked(canvas, upper("Routing and mix"), face, kKnobLabelTracking, matrixBounds_.x() + (compact_ ? kCompactPad : kPad), matrixBounds_.y() + (compact_ ? 3.0f : 6.0f),
	            Knob::kLabelHeight);
	// A SEGMENTED CONTROL'S NAME, on the line under it, as a knob's caption sits under its face.
	for (const Caption& caption : captions_) {
		const std::string text = upper(caption.text.c_str());
		const float tw = trackedWidth(face, text, kKnobLabelTracking);
		drawTracked(canvas, text, face, kKnobLabelTracking, caption.under.x() + (caption.under.width() - tw) * 0.5f, caption.under.bottom() + Knob::kGap, Knob::kLabelHeight);
	}
}

} // namespace feathers::ui