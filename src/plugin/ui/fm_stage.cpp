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

/// THE SCOPE'S GROUND (the wave display's own), so the pictures read as the same family.
constexpr uint32_t kScopeGround = 0xff030509;
constexpr float kCornerRadius = 6.0f;
constexpr float kTitleHeight = 22.0f;
constexpr float kCompactCellWidth = 128.0f; ///< the narrow slot's cell: the wave over two columns of knobs, so the chain keeps a card's width beside it
constexpr float kCompactPictureHeight = 70.0f;
constexpr float kHeaderHeight = 22.0f;

} // namespace

// ---- THE WAVE PICTURE ------------------------------------------------------------------------------------------------

namespace {
constexpr float kHandleRadius = 5.0f;
constexpr float kHandleMargin = 8.0f;
constexpr const char* kHandleNames[4] = { "S", "T", "W", "Q" };
} // namespace

FmWavePicture::FmWavePicture(std::array<device::Modulatable*, 4> shapes) : shapes_(shapes) {
	warmShapeTables();
	drawn_ = mix();
	onMouseDown() = [this](const visage::MouseEvent& e) { grab(e.position); };
	onMouseDrag() = [this](const visage::MouseEvent& e) { drag(e.position); };
	onMouseUp() = [this](const visage::MouseEvent&) { release(); };
}

int FmWavePicture::handleAt(float x, float width) noexcept {
	return width <= 0.0f ? 0 : std::clamp(static_cast<int>(x / (width * 0.25f)), 0, 3);
}

double FmWavePicture::valueAt(float y, float height) noexcept {
	const float span = std::max(height - 2.0f * kHandleMargin, 1.0f);
	return std::clamp(1.0 - static_cast<double>((y - kHandleMargin) / span), 0.0, 1.0);
}

visage::Point FmWavePicture::handlePosition(int handle) const {
	const float span = std::max(height() - 2.0f * kHandleMargin, 1.0f);
	const double v = shapes_[static_cast<size_t>(handle)] != nullptr ? std::clamp(shapes_[static_cast<size_t>(handle)]->value(), 0.0, 1.0) : 0.0;
	return { width() * (0.25f * static_cast<float>(handle) + 0.125f), kHandleMargin + span * static_cast<float>(1.0 - v) };
}

void FmWavePicture::grab(visage::Point at) {
	held_ = handleAt(at.x, width());
	if (shapes_[static_cast<size_t>(held_)] != nullptr) {
		shapes_[static_cast<size_t>(held_)]->beginGesture();
	}
	drag(at);
}

void FmWavePicture::drag(visage::Point at) {
	if (held_ < 0 || shapes_[static_cast<size_t>(held_)] == nullptr) {
		return;
	}
	shapes_[static_cast<size_t>(held_)]->setValue(valueAt(at.y, height()));
	(void)refresh();
	redraw();
}

void FmWavePicture::release() {
	if (held_ >= 0 && shapes_[static_cast<size_t>(held_)] != nullptr) {
		shapes_[static_cast<size_t>(held_)]->endGesture();
	}
	held_ = -1;
	redraw();
}

ShapesMix FmWavePicture::mix() const {
	const auto at = [&](size_t i) { return shapes_[i] != nullptr ? static_cast<float>(shapes_[i]->value()) : 0.0f; };
	return { at(0), at(1), at(2), at(3) };
}

bool FmWavePicture::refresh() {
	const ShapesMix now = mix();
	if (now.sine == drawn_.sine && now.triangle == drawn_.triangle && now.saw == drawn_.saw && now.square == drawn_.square) {
		return false;
	}
	drawn_ = now;
	redraw();
	return true;
}

std::vector<float> FmWavePicture::samplesForTest(int count) const {
	const ShapesWeights weights = normaliseShapes(mix());
	// THE RICHEST LADDER THE PICTURE CAN SHOW: its points are the only resolution, so the mip is the rule's for a fundamental of one over the points per cycle.
	const int mip = shapesMipFor(1.0, static_cast<double>(count) * 0.25);
	std::vector<float> out(static_cast<size_t>(count));
	for (int i = 0; i < count; ++i) {
		out[static_cast<size_t>(i)] = evalShapes(weights, mip, 2.0 * static_cast<double>(i) / static_cast<double>(count));
	}
	return out;
}

void FmWavePicture::draw(visage::Canvas& canvas) {
	const float w = width();
	const float h = height();
	canvas.setColor(kScopeGround);
	canvas.roundedRectangle(0.0f, 0.0f, w, h, kCornerRadius);
	canvas.setColor(kLine);
	canvas.roundedRectangleBorder(0.0f, 0.0f, w, h, kCornerRadius, 1.0f);
	canvas.setColor(withAlpha(kMuted, 0.15f));
	canvas.fill(0.0f, h * 0.5f, w, 1.0f);
	const int points = std::max(2, static_cast<int>(w));
	const std::vector<float> y = samplesForTest(points);
	canvas.setColor(kAccent);
	const float amplitude = h * 0.5f - 4.0f;
	for (int i = 1; i < points; ++i) {
		canvas.segment(static_cast<float>(i - 1), h * 0.5f - amplitude * y[static_cast<size_t>(i - 1)], static_cast<float>(i),
		               h * 0.5f - amplitude * y[static_cast<size_t>(i)], 1.5f, true);
	}
	// THE HANDLES: a stem from the floor of each quarter to its handle, a dot, and the shape's initial; the quarters' edges are hairlines.
	const visage::Font& face = font(kKnobLabelSize);
	for (int i = 0; i < 4; ++i) {
		const visage::Point p = handlePosition(i);
		if (i > 0) {
			canvas.setColor(withAlpha(kMuted, 0.18f));
			canvas.fill(w * 0.25f * static_cast<float>(i), 4.0f, 1.0f, h - 8.0f);
		}
		const bool held = held_ == i;
		canvas.setColor(withAlpha(kAccent, held ? 0.9f : 0.45f));
		canvas.fill(p.x - 0.5f, p.y, 1.0f, h - 4.0f - p.y);
		canvas.circle(p.x - kHandleRadius, p.y - kHandleRadius, 2.0f * kHandleRadius);
		canvas.setColor(withAlpha(kMuted, 0.9f));
		drawTracked(canvas, kHandleNames[i], face, kKnobLabelTracking, w * (0.25f * static_cast<float>(i)) + 4.0f, 2.0f, 12.0f);
	}
}

// ---- THE STAGE -------------------------------------------------------------------------------------------------------

namespace {

constexpr std::array<fmsource::Param, 9> kSlotKnobParams { fmsource::Param::Sine, fmsource::Param::Triangle, fmsource::Param::Saw, fmsource::Param::Square, fmsource::Param::Coarse,
	                                                         fmsource::Param::Fine, fmsource::Param::Level, fmsource::Param::Phase, fmsource::Param::Color };
constexpr const char* kKnobLabels[9] = { "Sine", "Triangle", "Saw", "Square", "Coarse", "Fine", "Level", "Phase", "Color" };

/// A PITCH BOX: its name above its number.
constexpr float kPitchBoxHeight = 34.0f;

constexpr char kSlotLetter[4] = { 'A', 'B', 'C', 'D' };
constexpr int kOff = 0;
constexpr int kBasic = 1;
constexpr int kNoise = 2;
constexpr int kSub = 3;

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
	for (std::unique_ptr<FmWavePicture>& picture : pictures_) {
		if (picture != nullptr) {
			removeChild(picture.get());
			picture.reset();
		}
	}
	// THE FRAMES FIRST, the controls they borrow after them
	knobs_.clear();
	segments_.clear();
	boxes_.clear();
	chips_.clear();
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
		const std::string prefix = std::string(1, static_cast<char>('a' + s)) + ".";
		const device::Descriptor& desc = fmsource::kDescriptor;
		const auto control = [&](fmsource::Param p) -> DeviceControl& { return bind(*host, source_[lane], desc, indexOf(p), &laneMod_[lane]); };
		const auto keyOf = [&](fmsource::Param p) { return prefix + desc.params[indexOf(p)].key; };
		DeviceControl& kind = control(fmsource::Param::Kind);
		slot.kindControl = &kind;
		boxes_.push_back(std::make_unique<ValueBox>(kind, ""));
		slot.kind = boxes_.back().get();
		slot.kind->setCompact(true);
		slot.kind->onValueChanged([this] { update(); });
		addChild(slot.kind);
		keys_.push_back(keyOf(fmsource::Param::Kind));
		frames_.push_back(slot.kind);
		DeviceControl& enabled = control(fmsource::Param::Enabled);
		slot.enabledControl = &enabled;
		chips_.push_back(std::make_unique<SwitchChip>(enabled, "On"));
		slot.enabled = chips_.back().get();
		addChild(slot.enabled);
		keys_.push_back(keyOf(fmsource::Param::Enabled));
		frames_.push_back(slot.enabled);
		for (size_t i = 0; i < kSlotKnobs; ++i) {
			if (kSlotKnobParams[i] == fmsource::Param::Coarse || kSlotKnobParams[i] == fmsource::Param::Fine) {
				continue; // value boxes below
			}
			slot.knob[i] = addKnob(control(kSlotKnobParams[i]), keyOf(kSlotKnobParams[i]), kKnobLabels[i], &laneMod_[lane]);
		}
		// THE FOUR PITCH BOXES, Serum's: octaves and semitones (whole numbers, they snap), then Coarse and Fine (continuous). Each is a value box over its own parameter: drag, wheel, type, and a modulation target with its ring.
		constexpr std::array<fmsource::Param, 4> kPitch { fmsource::Param::PitchOct, fmsource::Param::PitchSemi, fmsource::Param::Coarse, fmsource::Param::Fine };
		constexpr const char* kPitchLabels[4] = { "Oct", "Semi", "Coarse", "Fine" };
		for (size_t i = 0; i < kPitch.size(); ++i) {
			boxes_.push_back(std::make_unique<ValueBox>(control(kPitch[i]), kPitchLabels[i]));
			slot.pitch[i] = boxes_.back().get();
			addChild(slot.pitch[i]);
			keys_.push_back(keyOf(kPitch[i]));
			frames_.push_back(slot.pitch[i]);
		}
		slot.octave = addSegmented(control(fmsource::Param::Octave), keyOf(fmsource::Param::Octave), std::span<const char* const>(fmsource::kOctaveNames));
		for (size_t shape = 0; shape < 4; ++shape) {
			pictureKeys_[lane][shape] = keyOf(static_cast<fmsource::Param>(static_cast<size_t>(fmsource::Param::Sine) + shape));
		}
		pictures_[lane] = std::make_unique<FmWavePicture>(std::array<device::Modulatable*, 4> { &control(fmsource::Param::Sine), &control(fmsource::Param::Triangle), &control(fmsource::Param::Saw), &control(fmsource::Param::Square) });
		addChild(pictures_[lane].get());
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
	for (std::unique_ptr<FmWavePicture>& picture : pictures_) {
		if (picture != nullptr) {
			(void)picture->refresh();
		}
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
	// ONE CHAIN VIEW, as a rack's h-flow chain view, at every width: the chain tabs (A..D, the rack's own bar) down the left, and in ONE ROW beside them the oscillator in front (its cell) and its chain (the devices after
	// its source, a row of cards as tall as a lane's); the routing and master block BELOW. Where the editor's slot is narrow (about 375 px) the tabs stay and the cell narrows (the wave over two columns of knobs) so the
	// chain keeps a card's width beside it; what does not fit the chain's width scrolls in the chain. Nothing is hidden.
	for (visage::Frame* frame : frames_) {
		frame->setVisible(false);
	}
	for (std::unique_ptr<FmWavePicture>& picture : pictures_) {
		if (picture != nullptr) {
			picture->setVisible(false);
		}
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
	const float cellWidth = std::min(compact_ ? kCompactCellWidth : std::min(420.0f, std::max(300.0f, bodyWidth * 0.4f)), bodyWidth);
	cellBounds_ = { bodyX, pad, cellWidth, bodyHeight };
	chainBounds_ = { bodyX + cellWidth + gap, pad, std::max(bodyWidth - cellWidth - gap, 0.0f), bodyHeight };
	bar_->setVisible(seated_);
	bar_->setBounds(pad, pad, barWidth, bodyHeight);
	bar_->refresh();
	if (seated_) {
		layoutCell(selected_, cellBounds_);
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
		addChild(column.get());
	}
	if (column != nullptr) {
		column->setHiddenLead(slot_[s].present ? 1 : 0); // the source's card is the cell
		column->setCardCross(kCardUnitHeight);           // a lane's card height, whatever the room
		place(column.get(), chainBounds_.x() + 2.0f, chainBounds_.y() + 2.0f, std::max(chainBounds_.width() - 4.0f, 0.0f), std::max(chainBounds_.height() - 4.0f, 0.0f));
	}
}

void FmStage::layoutCell(int s, const visage::Bounds& p) {
	Slot& slot = slot_[static_cast<size_t>(s)];
	const int kind = kindOf(s);
	const float face = compact_ ? kCompactFace : kFace;
	const float rowHeight = Knob::columnHeight(face);
	const float inner = compact_ ? kCompactPad : 10.0f;
	const float top = p.y() + (compact_ ? 4.0f : 6.0f);
	const float x0 = p.x() + inner;
	const float inside = p.width() - 2.0f * inner;
	if (!slot.present) {
		// A LANE WITH NO FM SOURCE has nothing to edit: say where one goes (the lane's own chain, in the rack's window).
		captions_.push_back({ { x0, top, inside, kHeaderHeight }, std::string("Lane ") + kSlotLetter[s] + " has no FM Source" });
		return;
	}
	float right = p.right() - inner;
	if (p.y() < kCornerKeepOut && p.right() > width() - kCornerKeepOut - 4.0f) {
		right -= kCornerKeepOut; // the stage rail's collapse corner
	}
	// THE SOURCE'S ON SWITCH, then its kind: a lane's source that is off collapses the cell to this header.
	const float chipWidth = compact_ ? 38.0f : 44.0f;
	place(slot.enabled, x0, top, chipWidth, kHeaderHeight);
	const float kindX = x0 + chipWidth + (compact_ ? 4.0f : 6.0f);
	place(slot.kind, kindX, top, std::max(right - kindX, 20.0f), kHeaderHeight);
	// THE KNOBS IN COLUMNS: four across where the cell is wide, two where it is narrow.
	const float columns = compact_ ? 2.0f : 4.0f;
	const float each = std::floor(inside / columns);
	float y = top + kHeaderHeight + (compact_ ? 4.0f : 8.0f);
	const auto cell = [&](Knob* knob, int index, float rowY) { place(knob, x0 + static_cast<float>(index % static_cast<int>(columns)) * each, rowY + static_cast<float>(index / static_cast<int>(columns)) * rowHeight, each, rowHeight); };
	if (kind == kBasic) {
		// THE CELL: the wave with its four shape handles on the plot, over the knobs (coarse, fine, level, start phase). No knob list.
		FmWavePicture& picture = *pictures_[static_cast<size_t>(s)];
		// THE PITCH BOXES IN ONE ROW OF FOUR where the cell is wide, two rows of two where it is narrow (four boxes with their names and numbers do not fit 112 px; nothing is hidden), above the level and phase knobs.
		const int boxColumns = compact_ ? 2 : 4;
		const int boxRows = compact_ ? 2 : 1;
		const float boxGap = 4.0f;
		const float boxesHeight = static_cast<float>(boxRows) * kPitchBoxHeight + static_cast<float>(boxRows - 1) * boxGap;
		const float boxEach = std::floor(inside / static_cast<float>(boxColumns));
		const float knobY = p.bottom() - rowHeight - (compact_ ? 4.0f : 8.0f);
		const float boxesY = knobY - 6.0f - boxesHeight;
		const float pictureHeight = compact_ ? kCompactPictureHeight : std::max(30.0f, boxesY - y - 6.0f);
		place(&picture, x0, y, inside, pictureHeight);
		for (int i = 0; i < 4; ++i) {
			place(slot.pitch[static_cast<size_t>(i)], x0 + static_cast<float>(i % boxColumns) * boxEach, boxesY + static_cast<float>(i / boxColumns) * (kPitchBoxHeight + boxGap), boxEach - 4.0f, kPitchBoxHeight);
		}
		cell(slot.knob[6], 0, knobY); // level
		cell(slot.knob[7], 1, knobY); // phase
	}
	else if (kind == kNoise) {
		cell(slot.knob[8], 0, y); // colour
		cell(slot.knob[6], 1, y); // level
	}
	else if (kind == kSub) {
		cell(slot.knob[6], 0, y); // level
		const float segHeight = 22.0f;
		if (compact_) {
			const float segY = y + rowHeight + 4.0f;
			place(slot.octave, x0, segY, inside, segHeight);
			captions_.push_back({ { x0, segY, inside, segHeight }, "Octave" });
		}
		else {
			const float segY = y + (face - segHeight) * 0.5f;
			place(slot.octave, x0 + each, segY, 3.0f * each - 4.0f, segHeight);
			captions_.push_back({ { x0 + each, segY, 3.0f * each - 4.0f, segHeight }, "Octave" });
		}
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
	// A PICTURE'S HANDLES are its four shape controls, on the stage while the picture is.
	for (size_t lane = 0; lane < pictures_.size(); ++lane) {
		if (pictures_[lane] != nullptr && pictures_[lane]->isVisible()) {
			out.insert(out.end(), pictureKeys_[lane].begin(), pictureKeys_[lane].end());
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
	for (const std::unique_ptr<FmWavePicture>& picture : pictures_) {
		if (picture != nullptr && picture->isVisible()) {
			out.push_back(picture->bounds());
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
	panel(cellBounds_);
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